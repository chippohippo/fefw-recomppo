// SPDX-License-Identifier: GPL-3.0-or-later
// Optional PC input and window features (stream 6). Every feature is off until its [pc] key in fefw.ini is set.
// The keys are read by name (config_get_*), so a later mod menu can switch the same keys without this code knowing
// about that menu. Nothing here is on unless the player turns it on (F1 > Controls > PC, or the ini).
//
// The types below are pure: no SDL, no window, no Discord pipe. The play loop and the F1 menu call the functions at
// the bottom, which live in src/gfx/play/pcux_host.cpp and apply this logic to the real window.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "nxrt/input.h"

namespace nxrt::pcux {

// SDL scancodes and keymods this code compares against. The values are SDL's (SDL_scancode.h, SDL_keycode.h).
constexpr int kScanUp = 82;
constexpr int kScanDown = 81;
constexpr int kScanF10 = 67;
constexpr int kScanF11 = 68;
constexpr int kScanF12 = 69;
constexpr int kScanKp1 = 89;
constexpr int kScanKp2 = 90;
constexpr int kScanKp3 = 91;
constexpr int kScanKp4 = 92;
constexpr int kScanKp5 = 93;
constexpr int kScanKp6 = 94;
constexpr int kScanKp7 = 95;
constexpr int kScanKp8 = 96;
constexpr int kScanKp9 = 97;
constexpr int kScanKp0 = 98;
constexpr int kScanLCtrl = 224;
constexpr int kScanLShift = 225;
constexpr int kScanLAlt = 226;
constexpr int kScanRCtrl = 228;
constexpr int kScanRShift = 229;
constexpr int kScanRAlt = 230;
constexpr uint16_t kModCtrl = 0x0040u | 0x0080u;
constexpr uint16_t kModShift = 0x0001u | 0x0002u;
constexpr uint16_t kModAlt = 0x0100u | 0x0200u;
constexpr int kWindowUnset = -100000;

// ---- rebinding --------------------------------------------------------------------------------------------------------------------------
struct BindSlot {
    std::string ctx;     // "all", "map", "menu", ...
    std::string input;   // "W", "Mouse1", "WheelUp"; empty = unbound
    std::string act;     // "btn_a", "move_forward", ...
};

enum class BindCode : uint8_t { Ok, Cleared, Reserved, Conflict };

struct BindVerdict {
    BindCode code = BindCode::Ok;
    int conflict = -1;   // another slot with the same input in the same context
};

// Puts `input` on slots[index]. Empty input clears it. A name in `reserved` is refused and the slot stays as it was.
// The same input in a different context is not a conflict (a map key can cover the one used everywhere).
// A conflict still takes the input: the caller warns, both bindings stay.
BindVerdict bind_try(std::vector<BindSlot>& slots, int index, const std::string& input, const std::vector<std::string>& reserved);

// ---- one play session of the optional features ----------------------------------------------------------------------------------------
struct FeatureFlags {
    bool shortcuts = false;          // [pc] shortcuts
    bool slow_walk = false;          // [pc] slow_walk
    float slow_scale = 0.45f;        // [pc] slow_walk_scale, 0.15..1
    bool mouse_keys = false;         // [pc] mouse_keys
    bool confirm_quit = false;       // [pc] confirm_quit
    int confirm_quit_ms = 2000;
    bool borderless_drag = false;    // [pc] borderless_drag
    bool cursor_idle = false;        // [pc] cursor_idle_s > 0
    int cursor_idle_ms = 0;
    bool input_overlay = false;      // [pc] input_overlay
    bool pad_hotplug = false;        // [pc] pad_hotplug
    bool pause_on_unplug = false;    // [pc] pause_on_unplug (only with pad_hotplug, and only when none remain)
    int pad_debounce_ms = 1500;
    std::string prefer_guid;         // [pc] pad_prefer
    bool remember_window = false;    // [pc] remember_window
    bool always_on_top = false;      // [pc] always_on_top
    bool discord = false;            // [pc] discord (also needs a client id before anything is sent)
};

struct KeyIn {
    int scancode = 0;
    bool down = false;
    bool repeat = false;
    uint16_t mods = 0;
};

enum class Action : uint8_t { None = 0, Screenshot, Mute, VolumeUp, VolumeDown, Fullscreen, PromptCycle };

struct PadSeen {
    uint32_t id = 0;
    std::string name;
    std::string guid;
    int kind = 0;   // input::PadKind: 0 other, 1 xbox, 2 playstation, 3 switch
};

// What a pad list change should show or do. `toast` is empty when nothing new happened.
struct PadNote {
    std::string toast;
    bool pause = false;
    int prompt_kind = -1;         // a remembered controller just came back: its PadKind, else -1
    std::string learned_guid;     // write [pc] pad_prefer when non-empty
};

class Session {
public:
    void set_flags(const FeatureFlags& f);
    const FeatureFlags& flags() const { return flags_; }

    // Updates held keys. Returns true when the event must not reach the game. `menu_open` still updates held keys
    // (so a key released while the F1 menu is up is not stuck) but never consumes and never fires a shortcut.
    bool on_key(const KeyIn& key, uint64_t now_ms, bool menu_open);

    Action take_action();
    float move_scale() const;   // 1, or slow_scale while Ctrl is held and slow walk is on

    // Pixels to add to the pointer this step, and a click edge. dt is clamped.
    void take_mouse_keys(float dt_s, float* dx, float* dy, bool* left_click, bool* right_click);

    // Close request. False = swallow it (the first press, while confirm is on). True = quit.
    bool accept_quit(uint64_t now_ms, std::string* toast);

    void note_pointer_moved();
    void cursor_tick(uint64_t now_ms);
    bool cursor_hidden() const { return cursor_hidden_; }

    // Alt + left drag of a borderless window, in screen pixels.
    enum class Drag { Ignore, Armed, Moved };
    Drag drag(bool left_down, bool borderless, int cursor_sx, int cursor_sy, int win_x, int win_y, int* out_x, int* out_y);

    // `active_id` is a pad that produced a button or a stick this step, or 0.
    PadNote on_pads(const std::vector<PadSeen>& pads, uint64_t now_ms, uint32_t active_id);
    bool pause_held() const { return pause_held_; }
    void clear_pause() { pause_held_ = false; }

    void note_pad_buttons(uint64_t bits);
    std::string overlay_line() const;
    std::string toast() const { return toast_; }
    void set_toast(std::string text, uint64_t now_ms, int ms = 3500);
    void tick_toast(uint64_t now_ms);

    void note_context(const char* ctx);
    const std::string& context_line() const { return context_line_; }

private:
    FeatureFlags flags_{};
    bool ctrl_down = false, shift_down = false, alt_down = false;
    std::vector<int> held_;
    bool kp_[11] = {};          // keypad 0..9, index 10 unused; index = digit
    bool kp_left_edge = false, kp_right_edge = false;
    Action pending_ = Action::None;
    uint64_t quit_at_ms_ = 0;
    uint64_t pointer_ms_ = 0;
    bool pointer_armed_ = false;
    bool pointer_moved_ = false;
    bool cursor_hidden_ = false;
    bool dragging_ = false;
    int drag_dx_ = 0, drag_dy_ = 0;
    struct Gone {
        std::string guid, name;
        uint64_t since_ms = 0;
        bool announced = false;
        int kind = 0;
    };
    std::vector<PadSeen> prev_pads_;
    std::vector<Gone> gone_;
    bool pads_primed_ = false;
    bool pause_held_ = false;
    uint64_t pad_buttons_ = 0;
    std::string toast_;
    uint64_t toast_until_ms_ = 0;
    std::string context_line_ = "Playing";
    bool key_held(int scancode) const;
    void set_held(int scancode, bool down);
    std::string key_label(int scancode) const;
};

// ---- Discord IPC frames (the local named pipe speaks this; no network) ----------------------------------------------------------------
struct Presence {
    std::string client_id;
    std::string details;
    std::string state;
    int64_t start_unix = 0;
    uint32_t pid = 0;
    uint64_t nonce = 1;
};

std::string discord_handshake_json(const std::string& client_id);
std::string discord_activity_json(const Presence& p);
void discord_frame(uint32_t opcode, const std::string& json, std::vector<uint8_t>* out);
// False when `frame` is shorter than one header plus its payload. On success, `rest` is the bytes after that frame.
bool discord_take_frame(std::vector<uint8_t>* buf, uint32_t* opcode, std::string* json);

// A saved window position is usable when both coordinates were actually written.
bool window_pos_ok(int x, int y);

// ---- host (window, ini, Discord pipe). Safe to call when no window exists. -----------------------------------------------------------
void boot(bool restore_place);
void shutdown();
// `menu_open`: the F1 menu or the on-screen keyboard has the event. Returns true when the game must not see it.
bool handle_event(const input::Event& event, uint64_t now_ns, bool menu_open);
void note_pad_buttons(uint64_t bits);
void note_pad_used(uint32_t id);
void after_pads(uint64_t now_ns);
void note_context(const char* ctx);
void frame(uint64_t now_ns, bool borderless, bool windowed);
bool pause_held();
float keyboard_move_scale();
bool accept_quit(uint64_t now_ns);
void announce(const char* text);
bool take_fullscreen();
bool take_mute_toggle();   // flips the runtime mute and returns true when it changed
bool muted();
int take_volume_steps();   // each step is one notch the caller applies to the volume
bool take_prompt_cycle();
int take_prompt_kind();    // PadKind a remembered controller just reconnected as, or -1
bool take_screenshot(char* path, int cap);
void take_pointer(uint64_t now_ns, float* dx, float* dy, bool* left_click, bool* right_click);
bool cursor_managed();
bool cursor_hidden();
std::string toast_text();
std::string overlay_text();

}  // namespace nxrt::pcux
