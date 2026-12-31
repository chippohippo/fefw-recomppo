// SPDX-License-Identifier: GPL-3.0-or-later
// The window, the ini and the Discord pipe for the optional PC features (include/nxrt/pcux.h). The decisions are in
// src/pcux/pcux_logic.cpp. Called from the play loop on the thread that owns the window, except keyboard_move_scale,
// toast_text, overlay_text, muted and pause_held, which are safe from other threads.
#include "nxrt/pcux.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/platform.h"

namespace nxrt::pcux {
namespace {

constexpr const char* kTag = "pc";
constexpr uint64_t kMs = 1000000ull;

std::mutex g_mu;
Session g_session;
uint64_t g_last_reload_ns = 0;
uint64_t g_now_ms = 0;
bool g_booted = false;

std::atomic<float> g_move_scale{1.f};
std::atomic<bool> g_toast_live{false};
std::atomic<bool> g_overlay_live{false};
std::string g_toast;
std::string g_overlay;

std::atomic<bool> g_muted{false};
bool g_mute_edge = false;
int g_volume_steps = 0;
bool g_fullscreen_edge = false;
bool g_prompt_edge = false;
int g_prompt_kind = -1;
std::string g_shot;
bool g_shot_ready = false;
uint64_t g_pointer_ns = 0;
bool g_left_down = false;
bool g_top_applied = false;
int g_last_x = kWindowUnset, g_last_y = kWindowUnset;
bool g_pos_dirty = false;
uint64_t g_pos_stable_ms = 0;
uint32_t g_active_pad = 0;
uint64_t g_rearm_ms = 0;

// Discord local IPC. A missing client keeps the game running; the pipe is tried again later.
HANDLE g_pipe = INVALID_HANDLE_VALUE;
bool g_discord_ready = false;
bool g_discord_logged_miss = false;
uint64_t g_discord_next_ms = 0;
uint64_t g_discord_sent_ms = 0;
uint64_t g_nonce = 1;
int64_t g_start_unix = 0;
std::string g_sent_details, g_sent_state, g_client_id;
std::vector<uint8_t> g_discord_buf;

int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void publish_locked() {
    g_move_scale.store(g_session.move_scale(), std::memory_order_relaxed);
    g_toast = g_session.toast();
    g_overlay = g_session.overlay_line();
    g_toast_live.store(!g_toast.empty(), std::memory_order_relaxed);
    g_overlay_live.store(!g_overlay.empty(), std::memory_order_relaxed);
}

FeatureFlags read_flags() {
    FeatureFlags f;
    f.shortcuts = config_get_bool("pc", "shortcuts", false);
    f.slow_walk = config_get_bool("pc", "slow_walk", false);
    f.slow_scale = static_cast<float>(config_get_double("pc", "slow_walk_scale", 0.45));
    f.mouse_keys = config_get_bool("pc", "mouse_keys", false);
    f.confirm_quit = config_get_bool("pc", "confirm_quit", false);
    f.borderless_drag = config_get_bool("pc", "borderless_drag", false);
    f.cursor_idle_ms = static_cast<int>(config_get_int("pc", "cursor_idle_s", 0)) * 1000;
    if (f.cursor_idle_ms > 60000) f.cursor_idle_ms = 60000;
    f.cursor_idle = f.cursor_idle_ms > 0;
    f.input_overlay = config_get_bool("pc", "input_overlay", false);
    f.pad_hotplug = config_get_bool("pc", "pad_hotplug", false);
    f.pause_on_unplug = config_get_bool("pc", "pause_on_unplug", false);
    f.pad_debounce_ms = static_cast<int>(config_get_int("pc", "pad_debounce_ms", 1500));
    f.prefer_guid = config_get_str("pc", "pad_prefer", "");
    f.remember_window = config_get_bool("pc", "remember_window", false);
    f.always_on_top = config_get_bool("pc", "always_on_top", false);
    f.discord = config_get_bool("pc", "discord", false);
    // Read even while Discord is off, so a saved id is not reported as an unused ini line.
    g_client_id = config_get_str("pc", "discord_client_id", "");
    config_get_str("pc", "discord_details", "");
    config_get_str("pc", "discord_state", "");
    config_get_int("pc", "window_x", kWindowUnset);
    config_get_int("pc", "window_y", kWindowUnset);
    return f;
}

void reload(bool force) {
    const uint64_t now = g_now_ms;
    if (!force && g_last_reload_ns != 0 && now - g_last_reload_ns < 500) return;
    g_last_reload_ns = now;
    const FeatureFlags before = g_session.flags();
    FeatureFlags f = read_flags();
    g_session.set_flags(f);
    const FeatureFlags& n = g_session.flags();
    if (!g_booted) return;
    if (n.shortcuts != before.shortcuts || n.slow_walk != before.slow_walk || n.mouse_keys != before.mouse_keys ||
        n.discord != before.discord || n.pad_hotplug != before.pad_hotplug || n.remember_window != before.remember_window ||
        n.borderless_drag != before.borderless_drag || n.confirm_quit != before.confirm_quit ||
        n.input_overlay != before.input_overlay || n.always_on_top != before.always_on_top || n.cursor_idle != before.cursor_idle)
        NXLOG_I(kTag, "shortcuts %d, slow walk %d, keypad mouse %d, discord %d, hotplug %d, remember window %d, borderless drag %d, "
                      "confirm quit %d, input line %d, on top %d, hide pointer %d",
                n.shortcuts ? 1 : 0, n.slow_walk ? 1 : 0, n.mouse_keys ? 1 : 0, n.discord ? 1 : 0, n.pad_hotplug ? 1 : 0,
                n.remember_window ? 1 : 0, n.borderless_drag ? 1 : 0, n.confirm_quit ? 1 : 0, n.input_overlay ? 1 : 0,
                n.always_on_top ? 1 : 0, n.cursor_idle ? 1 : 0);
}

void drain_actions() {
    switch (g_session.take_action()) {
        case Action::Screenshot: {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            char path[128];
            std::snprintf(path, sizeof path, "screenshots\\fefw-%04u%02u%02u-%02u%02u%02u.png", st.wYear, st.wMonth, st.wDay, st.wHour,
                          st.wMinute, st.wSecond);
            CreateDirectoryA("screenshots", nullptr);
            g_shot = path;
            g_shot_ready = true;
            g_session.set_toast("Saving a screenshot", g_now_ms);
            break;
        }
        case Action::Mute: {
            const bool now = !g_muted.load(std::memory_order_relaxed);
            g_muted.store(now, std::memory_order_relaxed);
            g_mute_edge = true;
            g_session.set_toast(now ? "Muted" : "Sound on", g_now_ms);
            break;
        }
        case Action::VolumeUp: g_volume_steps += 1; break;
        case Action::VolumeDown: g_volume_steps -= 1; break;
        case Action::Fullscreen:
            g_fullscreen_edge = true;
            break;
        case Action::PromptCycle:
            g_prompt_edge = true;
            break;
        case Action::None: break;
    }
}

void discord_close() {
    if (g_pipe == INVALID_HANDLE_VALUE) return;
    const std::string json = "{\"v\":1}";
    std::vector<uint8_t> frame;
    discord_frame(2, json, &frame);
    DWORD wrote = 0;
    WriteFile(g_pipe, frame.data(), static_cast<DWORD>(frame.size()), &wrote, nullptr);
    CloseHandle(g_pipe);
    g_pipe = INVALID_HANDLE_VALUE;
    g_discord_ready = false;
    g_discord_buf.clear();
}

bool discord_write(uint32_t opcode, const std::string& json) {
    if (g_pipe == INVALID_HANDLE_VALUE) return false;
    std::vector<uint8_t> frame;
    discord_frame(opcode, json, &frame);
    DWORD wrote = 0;
    if (!WriteFile(g_pipe, frame.data(), static_cast<DWORD>(frame.size()), &wrote, nullptr) || wrote != frame.size()) {
        discord_close();
        return false;
    }
    return true;
}

void discord_pump(const FeatureFlags& f) {
    if (!f.discord || g_client_id.empty()) {
        if (g_pipe != INVALID_HANDLE_VALUE) discord_close();
        return;
    }
    if (g_pipe == INVALID_HANDLE_VALUE) {
        if (g_now_ms < g_discord_next_ms) return;
        g_discord_next_ms = g_now_ms + 5000;
        HANDLE pipe = INVALID_HANDLE_VALUE;
        for (int i = 0; i < 10 && pipe == INVALID_HANDLE_VALUE; ++i) {
            char name[64];
            std::snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", i);
            HANDLE opened = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (opened == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
                WaitNamedPipeA(name, 0);
                opened = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            }
            if (opened != INVALID_HANDLE_VALUE) pipe = opened;
        }
        if (pipe == INVALID_HANDLE_VALUE) {
            if (!g_discord_logged_miss) {
                g_discord_logged_miss = true;
                NXLOG_I(kTag, "discord: no local client (the pipe is not there). Presence stays off until Discord is running.");
            }
            return;
        }
        g_pipe = pipe;
        g_discord_ready = false;
        g_discord_logged_miss = false;
        if (!discord_write(0, discord_handshake_json(g_client_id))) return;
        NXLOG_I(kTag, "discord: handshake sent");
    }
    DWORD avail = 0;
    if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr)) {
        discord_close();
        return;
    }
    if (avail > 0) {
        std::vector<uint8_t> got(avail);
        DWORD n = 0;
        if (!ReadFile(g_pipe, got.data(), avail, &n, nullptr)) {
            discord_close();
            return;
        }
        g_discord_buf.insert(g_discord_buf.end(), got.begin(), got.begin() + n);
    }
    uint32_t op = 0;
    std::string json;
    while (discord_take_frame(&g_discord_buf, &op, &json)) {
        if (op == 3) discord_write(4, json);   // ping -> pong
        else if (op == 2) {
            discord_close();
            return;
        } else if (op == 1) {
            g_discord_ready = true;
        }
    }
    if (!g_discord_ready) return;
    const std::string details_cfg = config_get_str("pc", "discord_details", "");
    const std::string state_cfg = config_get_str("pc", "discord_state", "");
    const std::string details = details_cfg.empty() ? "Fire Emblem: Fortune's Weave" : details_cfg;
    const std::string state = state_cfg.empty() ? g_session.context_line() : state_cfg;
    const bool changed = details != g_sent_details || state != g_sent_state;
    if (!changed && g_now_ms - g_discord_sent_ms < 20000) return;
    if (g_start_unix == 0) g_start_unix = unix_now();
    Presence p;
    p.client_id = g_client_id;
    p.details = details;
    p.state = state;
    p.start_unix = g_start_unix;
    p.pid = GetCurrentProcessId();
    p.nonce = g_nonce++;
    if (!discord_write(1, discord_activity_json(p))) return;
    g_sent_details = details;
    g_sent_state = state;
    g_discord_sent_ms = g_now_ms;
}

void save_place(int x, int y) {
    std::string err;
    if (!config_write("pc", "window_x", std::to_string(x), &err)) NXLOG_W(kTag, "cannot save window position: %s", err.c_str());
    if (!config_write("pc", "window_y", std::to_string(y), &err)) NXLOG_W(kTag, "cannot save window position: %s", err.c_str());
}

}  // namespace

void boot(bool restore_place) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_now_ms = 1;
    reload(true);
    g_booted = true;
    const FeatureFlags& f = g_session.flags();
    NXLOG_I(kTag, "pc features (all off until set): shortcuts %d, slow walk %d, keypad mouse %d, discord %d, hotplug %d, "
                  "remember window %d, borderless drag %d, confirm quit %d, input line %d, on top %d, hide pointer %d",
            f.shortcuts ? 1 : 0, f.slow_walk ? 1 : 0, f.mouse_keys ? 1 : 0, f.discord ? 1 : 0, f.pad_hotplug ? 1 : 0,
            f.remember_window ? 1 : 0, f.borderless_drag ? 1 : 0, f.confirm_quit ? 1 : 0, f.input_overlay ? 1 : 0,
            f.always_on_top ? 1 : 0, f.cursor_idle ? 1 : 0);
    if (f.discord && g_client_id.empty())
        NXLOG_I(kTag, "discord is on but [pc] discord_client_id is empty: nothing is sent until an application id is set");
    if (restore_place && f.remember_window) {
        const int x = static_cast<int>(config_get_int("pc", "window_x", kWindowUnset));
        const int y = static_cast<int>(config_get_int("pc", "window_y", kWindowUnset));
        if (window_pos_ok(x, y) && platform::set_window_position(x, y))
            NXLOG_I(kTag, "window restored to %d,%d", x, y);
    }
    if (f.always_on_top && platform::set_always_on_top(true)) g_top_applied = true;
    publish_locked();
}

void shutdown() {
    int x = kWindowUnset, y = kWindowUnset;
    bool save = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_pos_dirty && g_session.flags().remember_window && window_pos_ok(g_last_x, g_last_y)) {
            x = g_last_x;
            y = g_last_y;
            save = true;
            g_pos_dirty = false;
        }
        discord_close();
    }
    if (save) save_place(x, y);
}

bool handle_event(const input::Event& event, uint64_t now_ns, bool menu_open) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_now_ms = now_ns / kMs;
    reload(false);
    bool consume = false;
    using input::EventType;
    if (event.type == EventType::KeyDown || event.type == EventType::KeyUp) {
        KeyIn key;
        key.scancode = event.u.key.scancode;
        key.down = event.type == EventType::KeyDown;
        key.repeat = (event.flags & input::kFlagRepeat) != 0;
        key.mods = event.mods;
        if (g_session.on_key(key, g_now_ms, menu_open)) consume = true;
        drain_actions();
    } else if (event.type == EventType::MouseButtonDown || event.type == EventType::MouseButtonUp) {
        if (event.u.button.button == 1) g_left_down = event.type == EventType::MouseButtonDown;
        if (event.type == EventType::MouseButtonDown) g_session.clear_pause();
        g_session.note_pointer_moved();
    } else if (event.type == EventType::MouseMotion && (event.flags & input::kFlagRelative) == 0) {
        g_session.note_pointer_moved();
    }
    if (g_session.flags().borderless_drag &&
        (event.type == EventType::MouseButtonDown || event.type == EventType::MouseButtonUp || event.type == EventType::MouseMotion)) {
        const bool borderless = platform::fullscreen_mode() == platform::FullscreenMode::Borderless;
        int cx = 0, cy = 0, wx = 0, wy = 0;
        platform::cursor_screen(&cx, &cy);
        platform::window_position(&wx, &wy);
        int nx = wx, ny = wy;
        const Session::Drag drag = g_session.drag(g_left_down, borderless, cx, cy, wx, wy, &nx, &ny);
        if (drag == Session::Drag::Moved && (nx != wx || ny != wy)) platform::set_window_position(nx, ny);
        if (drag != Session::Drag::Ignore) consume = true;
    }
    publish_locked();
    return consume;
}

void note_pad_buttons(uint64_t bits) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_session.note_pad_buttons(bits);
    publish_locked();
}

void note_pad_used(uint32_t id) {
    if (id == 0) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_active_pad = id;
    g_session.clear_pause();
}

void after_pads(uint64_t now_ns) {
    input::GamepadInfo infos[8];
    const size_t n = input::gamepad_list(infos, 8);
    std::vector<PadSeen> pads;
    pads.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        PadSeen p;
        p.id = infos[i].id;
        p.name = infos[i].name;
        p.kind = static_cast<int>(infos[i].kind);
        char guid[40] = {};
        if (platform::gamepad_guid(p.id, guid, static_cast<int>(sizeof guid))) p.guid = guid;
        pads.push_back(std::move(p));
    }
    std::string learned;
    int kind = -1;
    bool rearm = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_now_ms = now_ns / kMs;
        reload(false);
        const PadNote note = g_session.on_pads(pads, g_now_ms, g_active_pad);
        g_active_pad = 0;
        learned = note.learned_guid;
        kind = note.prompt_kind;
        if (kind >= 0) g_prompt_kind = kind;
        if (pads.empty() && g_session.flags().pad_hotplug && g_now_ms - g_rearm_ms > 3000) {
            g_rearm_ms = g_now_ms;
            rearm = true;
        }
        publish_locked();
    }
    if (rearm) platform::rearm_pad_rescan();
    if (!learned.empty()) {
        std::string err;
        if (!config_write("pc", "pad_prefer", learned, &err)) NXLOG_W(kTag, "cannot save [pc] pad_prefer: %s", err.c_str());
        else NXLOG_I(kTag, "remembered controller");
    }
}

void note_context(const char* ctx) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_session.note_context(ctx);
}

void frame(uint64_t now_ns, bool borderless, bool windowed) {
    (void)borderless;
    int save_x = kWindowUnset, save_y = kWindowUnset;
    bool do_save = false;
    bool want_top = false;
    bool top_changed = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_now_ms = now_ns / kMs;
        reload(false);
        g_session.cursor_tick(g_now_ms);
        g_session.tick_toast(g_now_ms);
        const FeatureFlags f = g_session.flags();
        if (f.always_on_top != g_top_applied) {
            want_top = f.always_on_top;
            top_changed = true;
            g_top_applied = f.always_on_top;
        }
        if (f.remember_window && windowed) {
            int x = 0, y = 0;
            if (platform::window_position(&x, &y) && window_pos_ok(x, y)) {
                if (x != g_last_x || y != g_last_y) {
                    g_last_x = x;
                    g_last_y = y;
                    g_pos_dirty = true;
                    g_pos_stable_ms = g_now_ms;
                } else if (g_pos_dirty && g_now_ms - g_pos_stable_ms > 1000) {
                    save_x = x;
                    save_y = y;
                    do_save = true;
                    g_pos_dirty = false;
                }
            }
        }
        discord_pump(f);
        publish_locked();
    }
    if (top_changed) platform::set_always_on_top(want_top);
    if (do_save) save_place(save_x, save_y);
}

bool pause_held() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_session.pause_held();
}

float keyboard_move_scale() { return g_move_scale.load(std::memory_order_relaxed); }

bool accept_quit(uint64_t now_ns) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_now_ms = now_ns / kMs;
    reload(false);
    std::string toast;
    const bool quit = g_session.accept_quit(g_now_ms, &toast);
    if (!toast.empty()) g_session.set_toast(toast, g_now_ms, 2000);
    publish_locked();
    return quit;
}

void announce(const char* text) {
    if (!text || !text[0]) return;
    std::lock_guard<std::mutex> lk(g_mu);
    g_session.set_toast(text, g_now_ms == 0 ? 1 : g_now_ms);
    publish_locked();
}

bool take_fullscreen() {
    std::lock_guard<std::mutex> lk(g_mu);
    const bool v = g_fullscreen_edge;
    g_fullscreen_edge = false;
    return v;
}

bool take_mute_toggle() {
    std::lock_guard<std::mutex> lk(g_mu);
    const bool v = g_mute_edge;
    g_mute_edge = false;
    return v;
}

bool muted() { return g_muted.load(std::memory_order_relaxed); }

int take_volume_steps() {
    std::lock_guard<std::mutex> lk(g_mu);
    const int n = g_volume_steps;
    g_volume_steps = 0;
    return n;
}

bool take_prompt_cycle() {
    std::lock_guard<std::mutex> lk(g_mu);
    const bool v = g_prompt_edge;
    g_prompt_edge = false;
    return v;
}

int take_prompt_kind() {
    std::lock_guard<std::mutex> lk(g_mu);
    const int k = g_prompt_kind;
    g_prompt_kind = -1;
    return k;
}

bool take_screenshot(char* path, int cap) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_shot_ready || !path || cap < 8) return false;
    std::snprintf(path, static_cast<size_t>(cap), "%s", g_shot.c_str());
    g_shot_ready = false;
    return true;
}

void take_pointer(uint64_t now_ns, float* dx, float* dy, bool* left_click, bool* right_click) {
    std::lock_guard<std::mutex> lk(g_mu);
    float dt = 0;
    if (g_pointer_ns != 0 && now_ns > g_pointer_ns) dt = static_cast<float>(now_ns - g_pointer_ns) / 1e9f;
    g_pointer_ns = now_ns;
    g_session.take_mouse_keys(dt, dx, dy, left_click, right_click);
}

bool cursor_managed() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_session.flags().cursor_idle;
}

bool cursor_hidden() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_session.cursor_hidden();
}

std::string toast_text() {
    if (!g_toast_live.load(std::memory_order_relaxed)) return {};
    std::lock_guard<std::mutex> lk(g_mu);
    return g_toast;
}

std::string overlay_text() {
    if (!g_overlay_live.load(std::memory_order_relaxed)) return {};
    std::lock_guard<std::mutex> lk(g_mu);
    return g_overlay;
}

}  // namespace nxrt::pcux
