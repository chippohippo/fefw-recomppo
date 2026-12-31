// SPDX-License-Identifier: GPL-3.0-or-later
// Experimental features (stream 7). Every one is off until its [experiment] key is set; a later mod menu can flip the same keys.
// Data edits go through the runtime file-edit path, the same one graphics detail uses, and they keep the file size. The HUD is an overlay
// callback (overlay.h set_hud) so it can draw while the F1 menu is closed. Nothing here hooks a guest function: the battle log takes lines
// from the console and from experiment-events.txt, and ironman watches the save files on disk.
// [experiment] combat_feed wraps the confirmed death-cry callback (fefw_combat.cpp) so deaths fill the log and the ironman ledger.
#include "fefw_game.h"

#include <windows.h>

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include <imgui.h>

#include "experiment/deaths.h"
#include "experiment/logic.h"
#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/overlay.h"
#include "nxrt/services.h"
#include "nxrt/services_api.h"

namespace nxrt::games::fefw {
namespace {

constexpr const char* kTag = "fefw.experiment";

namespace exp = experiment;

exp::Options g_opt;
uint64_t g_seed = 1;
bool g_installed = false;
std::string g_home = ".";
std::mutex g_mu;
exp::Session g_session;
std::vector<std::pair<std::string, exp::IronmanSlot>> g_slots;
exp::DeathLedger g_deaths;
std::string g_status = "ironman is off";
bool g_console_open = false;
std::string g_line;
std::vector<std::string> g_history;
std::string g_events_partial;
uint64_t g_events_pos = 0;
bool g_events_ready = false;
gfx::Overlay* g_overlay = nullptr;

std::filesystem::path fs_path(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}
std::string fs_utf8(const std::filesystem::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::string home_dir() {
    const std::string ini = config_file_path();
    if (ini.empty()) return ".";
    const std::filesystem::path parent = fs_path(ini).parent_path();
    if (parent.empty()) return ".";
    return fs_utf8(parent);
}

std::string join_home(const char* name) { return g_home + "/" + name; }

void write_text(const std::string& path, const std::string& text, bool append) {
    std::ofstream out(fs_path(path), append ? std::ios::app : std::ios::trunc);
    if (!out) {
        NXLOG_W(kTag, "could not write %s", path.c_str());
        return;
    }
    out << text;
    if (!text.empty() && text.back() != '\n') out << "\n";
}

uint64_t read_seed_file(const std::string& path) {
    std::ifstream in(fs_path(path));
    unsigned long long v = 0;
    if (in >> v) return static_cast<uint64_t>(v);
    return 0;
}

uint64_t resolve_seed() {
    const int64_t configured = config_get_int("experiment", "seed", 0);
    if (configured > 0) return static_cast<uint64_t>(configured);
    const std::string path = join_home("experiment-seed.txt");
    if (const uint64_t stored = read_seed_file(path)) return stored;
    uint64_t made = 0;
    try {
        std::random_device rd;
        made = (static_cast<uint64_t>(rd()) << 32) ^ rd();
    } catch (...) {
        made = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    }
    if (!made) made = 1;
    write_text(path, std::to_string(made), false);
    return made;
}

exp::Options read_options() {
    exp::Options o;
    o.randomizer = exp::parse_randomizer(config_get_str("experiment", "randomizer", "off"));
    o.ironman = config_get_bool("experiment", "ironman", false);
    o.no_shop = config_get_bool("experiment", "no_shop", false);
    o.deploy_cap = exp::clamp_deploy_cap(static_cast<int>(config_get_int("experiment", "deploy_cap", 0)));
    o.roster_cap = exp::clamp_roster_cap(static_cast<int>(config_get_int("experiment", "roster_cap", 0)));
    o.battle_log = config_get_bool("experiment", "battle_log", false);
    o.live_stats = config_get_bool("experiment", "live_stats", false);
    o.chapter_log = config_get_bool("experiment", "chapter_log", false);
    o.chapter_on_save = config_get_bool("experiment", "chapter_on_save", false);
    o.hit_rate = config_get_bool("experiment", "hit_rate", false);
    o.hit_model = exp::parse_hit_model(config_get_str("experiment", "hit_model", "2rn"));
    o.console = config_get_bool("experiment", "console", false);
    o.cheats = config_get_bool("experiment", "cheats", false);
    o.combat_feed = config_get_bool("experiment", "combat_feed", false);
    return o;
}

int console_hotkey() {
    const std::string key = config_get_str("experiment", "console_key", "F7");
    if (key.empty() || key == "none" || key == "None") return 0;
    const SDL_Scancode sc = SDL_GetScancodeFromName(key.c_str());
    if (sc == SDL_SCANCODE_UNKNOWN) {
        NXLOG_W(kTag, "unknown [experiment] console_key '%s': using F7", key.c_str());
        return SDL_SCANCODE_F7;
    }
    return static_cast<int>(sc);
}

std::string console_hotkey_name() {
    const int sc = console_hotkey();
    if (!sc) return "none";
    const char* name = SDL_GetScancodeName(static_cast<SDL_Scancode>(sc));
    return name && *name ? name : "F7";
}

const char* randomizer_name(exp::Randomizer r) {
    switch (r) {
        case exp::Randomizer::Growths: return "growths";
        case exp::Randomizer::Classes: return "classes";
        case exp::Randomizer::Items: return "items";
        case exp::Randomizer::All: return "all";
        case exp::Randomizer::Off: return "off";
    }
    return "off";
}

bool ends_with(const std::string& s, const char* tail) {
    const size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

bool match_edit(const std::string& key) {
    const bool person = ends_with(key, "/person.bin") || ends_with(key, "/person_p0.bin") || ends_with(key, "/person_p1.bin");
    const bool reliance = ends_with(key, "/reliance.bin") || ends_with(key, "/reliance_p0.bin") || ends_with(key, "/reliance_p1.bin");
    const bool item = ends_with(key, "/item.bin") || ends_with(key, "/item_p0.bin") || ends_with(key, "/item_p1.bin");
    const bool gmap = ends_with(key, "/gmap.bin");
    const exp::Randomizer r = g_opt.randomizer;
    if (person && (r == exp::Randomizer::Growths || r == exp::Randomizer::Classes || r == exp::Randomizer::All)) return true;
    if (reliance && g_opt.roster_cap > 0) return true;
    if (item && (r == exp::Randomizer::Items || r == exp::Randomizer::All || g_opt.no_shop)) return true;
    if (gmap && g_opt.deploy_cap > 0) return true;
    return false;
}

bool load_reliance(const std::string& person_key, std::vector<uint8_t>* out) {
    const char* name = "GameData/Reliance.bin";
    if (person_key.find("person_p0") != std::string::npos) name = "GameData/Reliance_P0.bin";
    else if (person_key.find("person_p1") != std::string::npos) name = "GameData/Reliance_P1.bin";
    if (services::romfs_read_file(name, *out) && !out->empty()) return true;
    return services::romfs_read_file("GameData/Reliance.bin", *out) && !out->empty();
}

void edit_gamedata(const NxModFile* file, void*) {
    if (!file || !file->data || !file->replace) return;
    std::vector<uint8_t> reliance;
    const std::string path = file->path ? file->path : "";
    std::string key = path;
    for (char& c : key)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    const bool person = key.find("person") != std::string::npos;
    if (person) load_reliance(key, &reliance);
    exp::PatchRequest req;
    req.path = path;
    req.data = file->data;
    req.size = static_cast<size_t>(file->size);
    req.reliance = reliance.empty() ? nullptr : reliance.data();
    req.reliance_size = reliance.size();
    req.opt = g_opt;
    req.seed = g_seed;
    const exp::PatchResult out = exp::apply_gamedata(req);
    if (!out.summary.empty()) NXLOG_I(kTag, "%s: %s", path.c_str(), out.summary.c_str());
    if (!out.sheet.empty()) write_text(join_home("experiment-growths.txt"), out.sheet, true);
    if (!out.changed) return;
    if (out.data.size() != file->size) {
        NXLOG_W(kTag, "%s: edit changed the file size, left alone", path.c_str());
        return;
    }
    file->replace(file, out.data.data(), out.data.size());
}

void remember_chapter(const std::string& text) {
    if (!g_opt.chapter_log || text.empty()) return;
    write_text(join_home("experiment-chapters.txt"), text, true);
}

bool writable_range(uint64_t addr, int width) {
    if (width <= 0 || !mem::is_mapped(addr, static_cast<uint64_t>(width))) return false;
    const uint64_t end = addr + static_cast<uint64_t>(width);
    for (uint64_t at = addr & ~0xfffull; at < end; at += 0x1000) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof info)) return false;
        const DWORD p = info.Protect & 0xff;
        if (p != PAGE_READWRITE && p != PAGE_WRITECOPY && p != PAGE_EXECUTE_READWRITE && p != PAGE_EXECUTE_WRITECOPY) return false;
    }
    return true;
}

std::string do_peek(uint64_t addr, int width) {
    if (!mem::is_mapped(addr, static_cast<uint64_t>(width))) return "that address is not mapped";
    uint64_t v = 0;
    std::memcpy(&v, reinterpret_cast<const void*>(addr), static_cast<size_t>(width));
    char b[80];
    std::snprintf(b, sizeof b, "0x%llx = 0x%llx", static_cast<unsigned long long>(addr), static_cast<unsigned long long>(v));
    return b;
}

std::string do_poke(uint64_t addr, int width, uint64_t value) {
    if (!writable_range(addr, width)) return "that address is not writable";
    std::memcpy(reinterpret_cast<void*>(addr), &value, static_cast<size_t>(width));
    NXLOG_I(kTag, "poke 0x%llx width %d value 0x%llx", static_cast<unsigned long long>(addr), width, static_cast<unsigned long long>(value));
    char b[80];
    std::snprintf(b, sizeof b, "wrote 0x%llx at 0x%llx", static_cast<unsigned long long>(value), static_cast<unsigned long long>(addr));
    return b;
}

void push_history(const std::string& line) {
    if (line.empty()) return;
    g_history.push_back(line);
    if (g_history.size() > 24) g_history.erase(g_history.begin(), g_history.end() - 24);
}

void on_combat_death(const exp::DeathNote& death) {
    bool fresh = false;
    exp::DeathLedger snap;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        fresh = g_deaths.note(death);
        if (fresh && (g_opt.battle_log || g_opt.live_stats || g_opt.chapter_log)) g_session.add(exp::death_event(death));
        if (fresh && g_opt.ironman) {
            g_status = "ironman: " + std::to_string(g_slots.size()) + " save file(s)\n" + g_deaths.hud();
        }
        if (fresh) snap = g_deaths;
    }
    if (!fresh) return;
    NXLOG_I(kTag, "combat death: %s", exp::death_label(death).c_str());
    if (g_opt.combat_feed) {
        std::string err;
        if (!exp::deaths_save(snap, join_home("experiment-ironman"), &err)) NXLOG_W(kTag, "death ledger: %s", err.c_str());
    }
}

void run_command(const std::string& line) {
    const bool ends = line.size() >= 3 && (line[0] == 'e' || line[0] == 'E') && (line[1] == 'n' || line[1] == 'N') && (line[2] == 'd' || line[2] == 'D') &&
                      (line.size() == 3 || line[3] == ' ');
    std::string lowered = line;
    for (char& c : lowered)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    if (lowered == "deaths" || lowered.rfind("deaths ", 0) == 0) {
        std::lock_guard<std::mutex> lock(g_mu);
        push_history("> " + line);
        push_history(g_deaths.hud());
        return;
    }
    exp::CommandResult cmd;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        cmd = exp::session_command(g_session, g_opt, g_seed, g_status, line);
    }
    if (cmd.kind == exp::CommandKind::Peek) cmd.reply = do_peek(cmd.addr, cmd.width);
    else if (cmd.kind == exp::CommandKind::Poke) cmd.reply = do_poke(cmd.addr, cmd.width, cmd.value);
    if (ends) remember_chapter(cmd.reply);
    push_history("> " + line);
    push_history(cmd.reply);
}

void take_console_keys() {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        g_console_open = false;
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) {
        if (!g_line.empty()) run_command(g_line);
        g_line.clear();
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Backspace, true) && !g_line.empty()) g_line.pop_back();
    if (g_line.size() >= 180) return;
    auto push = [&](ImGuiKey key, char c) {
        if (ImGui::IsKeyPressed(key, true)) g_line.push_back(c);
    };
    for (int i = 0; i < 26; ++i) push(static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_A) + i), static_cast<char>('a' + i));
    for (int i = 0; i < 10; ++i) push(static_cast<ImGuiKey>(static_cast<int>(ImGuiKey_0) + i), static_cast<char>('0' + i));
    push(ImGuiKey_Space, ' ');
    push(ImGuiKey_Minus, '-');
    push(ImGuiKey_Period, '.');
}

void draw_panel(float x, float y, bool from_right, bool from_bottom, const std::string& text) {
    if (text.empty()) return;
    ImFont* font = ImGui::GetFont();
    if (!font) return;
    const float size = ImGui::GetFontSize();
    const float wrap = 460.f;
    const ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    if (from_right) x = display.x - sz.x - 16.f - x;
    if (from_bottom) y = display.y - sz.y - 12.f - y;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + sz.x + 16.f, y + sz.y + 12.f), IM_COL32(8, 10, 16, 180), 4.f);
    dl->AddText(font, size, ImVec2(x + 8.f, y + 6.f), IM_COL32(236, 232, 220, 240), text.c_str(), nullptr, wrap);
}

void draw_console() {
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.55f), ImGuiCond_Once, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(540.f, 320.f), ImGuiCond_Once);
    ImGui::Begin("Experiment console", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextUnformatted((console_hotkey_name() + " or Esc closes it. help lists the commands.").c_str());
    ImGui::Separator();
    const int from = std::max(0, static_cast<int>(g_history.size()) - 12);
    for (int i = from; i < static_cast<int>(g_history.size()); ++i) ImGui::TextWrapped("%s", g_history[static_cast<size_t>(i)].c_str());
    ImGui::Text("> %s_", g_line.c_str());
    ImGui::End();
}

void hud_draw() {
    if (!g_overlay) return;
    for (int n = g_overlay->take_hud_hotkey(); n > 0; --n) g_console_open = !g_console_open;
    if (!g_opt.console) g_console_open = false;
    g_overlay->hud_set_capture(g_console_open);
    if (g_console_open) {
        take_console_keys();
        if (g_console_open) draw_console();
    }
    std::string battle, stats, hit, iron;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_opt.battle_log) battle = g_session.battle_hud(8, g_opt.hit_rate, g_opt.hit_model);
        if (g_opt.live_stats) stats = g_session.stats_hud();
        if (g_opt.hit_rate) hit = g_session.hit_hud(g_opt.hit_model);
        if (g_opt.ironman) iron = g_status;
    }
    if (g_opt.console && !g_console_open) {
        const std::string tip = console_hotkey_name() + "  console";
        if (!hit.empty()) hit += "\n" + tip;
        else hit = tip;
    }
    draw_panel(12.f, 48.f, false, false, hit);
    draw_panel(12.f, 12.f, false, true, battle);
    draw_panel(12.f, 12.f, true, true, stats);
    draw_panel(280.f, 12.f, false, false, iron);
}

void tail_events() {
    if (!g_opt.battle_log) return;
    const std::filesystem::path path = fs_path(join_home("experiment-events.txt"));
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) return;
    if (!g_events_ready) {
        g_events_pos = sz;   // lines already in the file are history, not a fresh battle
        g_events_ready = true;
        return;
    }
    if (sz < g_events_pos) {
        g_events_pos = 0;
        g_events_partial.clear();
    }
    if (sz == g_events_pos) return;
    std::ifstream in(path, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(g_events_pos));
    std::string chunk(static_cast<size_t>(sz - g_events_pos), '\0');
    in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    if (!in && !in.eof()) return;
    g_events_pos = sz;
    g_events_partial += chunk;
    std::lock_guard<std::mutex> lock(g_mu);
    size_t from = 0;
    for (;;) {
        const size_t nl = g_events_partial.find('\n', from);
        if (nl == std::string::npos) break;
        exp::BattleEvent ev;
        if (exp::parse_event_line(g_events_partial.substr(from, nl - from), &ev)) g_session.add(ev);
        from = nl + 1;
    }
    g_events_partial.erase(0, from);
}

void poll_saves() {
    if (!g_opt.ironman && !g_opt.chapter_on_save) return;
    const std::string root = services::save_dir();
    exp::IronmanPoll poll;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        poll = exp::ironman_poll(g_slots, root, !g_opt.ironman && g_opt.chapter_on_save, g_opt.ironman);
        if (g_opt.ironman) {
            g_status = "ironman: " + std::to_string(g_slots.size()) + " save file(s)";
            if (!poll.lines.empty()) g_status += "\n" + poll.lines;
            if (g_opt.combat_feed) g_status += "\n" + g_deaths.hud();
        }
        if (poll.adopted && g_opt.chapter_on_save) remember_chapter(g_session.end_chapter("save", g_opt.hit_model));
    }
    if (g_opt.ironman && (poll.baseline || poll.adopted || poll.restored)) {
        std::string err;
        if (!exp::ironman_save(g_slots, join_home("experiment-ironman"), &err)) NXLOG_W(kTag, "ironman state: %s", err.c_str());
    }
    if (poll.restored) NXLOG_I(kTag, "ironman restored a save that had gone backwards");
}

}  // namespace

void experiment_install() {
    if (g_installed) return;
    g_installed = true;
    g_home = home_dir();
    g_opt = read_options();
    if (!g_opt.any_data() && !g_opt.any_hud() && !g_opt.chapter_log && !g_opt.chapter_on_save && !g_opt.cheats && !g_opt.combat_feed) return;
    if (g_opt.randomizer != exp::Randomizer::Off || g_opt.roster_cap > 0) g_seed = resolve_seed();
    NXLOG_I(kTag, "randomizer %s, seed %llu, ironman %s, combat feed %s, no shop %s, deploy cap %d, roster cap %d, battle log %s, stats %s, hit %s, console %s",
            randomizer_name(g_opt.randomizer), static_cast<unsigned long long>(g_seed), g_opt.ironman ? "on" : "off",
            g_opt.combat_feed ? "on" : "off", g_opt.no_shop ? "on" : "off",
            g_opt.deploy_cap, g_opt.roster_cap, g_opt.battle_log ? "on" : "off", g_opt.live_stats ? "on" : "off", g_opt.hit_rate ? "on" : "off",
            g_opt.console ? "on" : "off");
    if (g_opt.combat_feed) {
        std::string err;
        if (!exp::deaths_load(&g_deaths, join_home("experiment-ironman"), &err)) {
            g_deaths.clear();
            NXLOG_W(kTag, "death ledger: %s", err.empty() ? "unreadable" : err.c_str());
        } else {
            NXLOG_I(kTag, "combat feed: %zu death(s) remembered", g_deaths.all().size());
        }
        combat_feed_set_handler(&on_combat_death);
        combat_feed_set_enabled(true);
    }
    if (g_opt.ironman) {
        std::string err;
        if (!exp::ironman_load(&g_slots, join_home("experiment-ironman"), &err)) {
            g_slots.clear();
            NXLOG_W(kTag, "ironman state: %s", err.empty() ? "unreadable" : err.c_str());
        } else {
            NXLOG_I(kTag, "ironman: %zu saved file(s) remembered", g_slots.size());
        }
        if (g_opt.combat_feed) g_status = "ironman: watching saves\n" + g_deaths.hud();
    }
    if (g_opt.randomizer == exp::Randomizer::Growths || g_opt.randomizer == exp::Randomizer::All)
        write_text(join_home("experiment-growths.txt"), "", false);
    if (g_overlay && g_opt.any_hud()) g_overlay->set_hud(&hud_draw, true, g_opt.console ? console_hotkey() : 0);
    if (!g_opt.any_data()) return;
    if (!services::modapi::add_runtime_edit("experiment", &match_edit, &edit_gamedata, nullptr))
        NXLOG_W(kTag, "too late to edit game data; the randomizer and challenge rules apply at the next start");
}

void experiment_frame() {
    if (!g_installed) return;
    if (g_opt.combat_feed) combat_feed_frame();
    if (!g_opt.ironman && !g_opt.chapter_on_save && !g_opt.battle_log) return;
    using clock = std::chrono::steady_clock;
    static clock::time_point next{};
    const auto now = clock::now();
    if (now < next) return;
    next = now + std::chrono::seconds(1);
    tail_events();
    poll_saves();
}

void experiment_bind_overlay(gfx::Overlay* overlay) {
    g_overlay = overlay;
    // Play mode creates the overlay before the game install, and the other way around in tests: either call can be first.
    if (!g_installed || !overlay || !g_opt.any_hud()) return;
    overlay->set_hud(&hud_draw, true, g_opt.console ? console_hotkey() : 0);
}

}  // namespace nxrt::games::fefw
