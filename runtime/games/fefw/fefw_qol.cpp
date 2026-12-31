// SPDX-License-Identifier: GPL-3.0-or-later
// Fortune's Weave gameplay pace ([qol] in fefw.ini). Every option is off until it is set. A later mod menu can switch one on
// with config_set("qol", key, value): the clock, the talk step, the map cursor and cursor undo re-read the config a few times a second.
// The Variable.bin edits are part of building the RomFS, so enemy waits, the cursor glide and black fades apply at the next start.
//
// What this can reach, and what it cannot:
//   The game clock (main 0x180ef44, the step fefw_play.cpp already smooths) speeds battle animations, enemy movement, cutscenes
//   that follow that clock, and the map. Pre-rendered movies keep the movie player's clock. Voices and music stay in real time.
//   Per-frame amounts (fefw_frame.cpp) follow the sped step until their own cap of one 30 fps step, so at a high multiplier some
//   of them lag the clock.
//   Talk text is letters per call of 0x115d330, not the clock. This file's entry hook runs before the 30 Hz throttle in
//   fefw_frame.cpp and raises the 3-letter ask. A button press that already asks for more than 3 is the game's own skip and is kept.
//   The battle-map cursor speed is the step at 0x7358b8 / 0x735934 (after cursor_real_time). The world-map cursor is the move just
//   stored at 0x134235c. While the Windows pointer is placing that cursor, that placement wins.
//   Enemy-phase waits, the pan to the next enemy, the battle-map cell glide and black fades are initial values in Variable.bin
//   (the same records as the owner's "faster game" / "instant fades" data mods). They stack with a mod that already changed the file.
//   Cursor undo remembers battle-map cells (cursor +0x08 / +0x0c) and writes the previous cell back. A confirmed unit move is
//   undone by [rewind] undo_move (fefw_rewind.cpp), which snapshots the unit manager in memory rather than reloading a save.
//   The combat forecast and the danger zone have no site in main.sites beyond the forecast's existing mouse controls
//   ([fefw] forecast_mouse). Nothing here draws on the forecast.
#include "fefw_game.h"
#include "fefw_qol_logic.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/mod_api.h"
#include "nxrt/platform.h"
#include "nxrt/services_api.h"

namespace nxrt::games::fefw {
namespace {

constexpr const char* kTag = "fefw";

constexpr uint32_t kTextStep = 0x115d330;
constexpr uint32_t kCursorStepX = 0x7358b8;
constexpr uint32_t kCursorStepY = 0x735934;
constexpr uint32_t kCursorTick = 0x735020;
constexpr uint32_t kGmapMove = 0x134235c;

using qol::CellRing;
using qol::ClockInput;
using qol::Hotkey;
using qol::Pace;
using qol::VarRequest;

struct Cfg {
    float speed = 1.f;
    bool turbo = false;
    float turbo_scale = 3.f;
    Hotkey turbo_key = Hotkey::F5;
    Pace battle = Pace::Off;
    Pace cutscene = Pace::Off;
    float skip_override = 0.f;
    Hotkey skip_key = Hotkey::F4;
    Pace text = Pace::Off;
    float map_cursor = 1.f;
    float world_cursor = 1.f;
    bool undo = false;
    Hotkey undo_key = Hotkey::F8;
    VarRequest vars;
};

struct State {
    uint64_t base = 0;
    bool installed = false;
    bool files = false;
    VarRequest files_req;
    Cfg cfg;
    bool logged = false;
    bool restart_logged = false;
    bool undo_was = false;
    int cfg_ttl = 0;
    int undo_latch = 0;
    uint32_t hooks[8] = {};
    int nhooks = 0;
    CellRing cells;
    uint64_t gmap_cur = 0;
    float gmap_x = 0, gmap_z = 0;
    bool gmap_have = false;
    uint64_t steps = 0, letters = 0, cursor = 0, world = 0, undos = 0;
    int files_n = 0, vars_n = 0;
};

State& st() {
    static State s;
    return s;
}

int hotkey_vk(Hotkey k) {
    switch (k) {
        case Hotkey::F1: return VK_F1;
        case Hotkey::F2: return VK_F2;
        case Hotkey::F3: return VK_F3;
        case Hotkey::F4: return VK_F4;
        case Hotkey::F5: return VK_F5;
        case Hotkey::F6: return VK_F6;
        case Hotkey::F7: return VK_F7;
        case Hotkey::F8: return VK_F8;
        case Hotkey::F9: return VK_F9;
        case Hotkey::F10: return VK_F10;
        case Hotkey::F11: return VK_F11;
        case Hotkey::F12: return VK_F12;
        case Hotkey::A: return 'A';
        case Hotkey::B: return 'B';
        case Hotkey::C: return 'C';
        case Hotkey::D: return 'D';
        case Hotkey::E: return 'E';
        case Hotkey::F: return 'F';
        case Hotkey::G: return 'G';
        case Hotkey::H: return 'H';
        case Hotkey::I: return 'I';
        case Hotkey::J: return 'J';
        case Hotkey::K: return 'K';
        case Hotkey::L: return 'L';
        case Hotkey::M: return 'M';
        case Hotkey::N: return 'N';
        case Hotkey::O: return 'O';
        case Hotkey::P: return 'P';
        case Hotkey::Q: return 'Q';
        case Hotkey::R: return 'R';
        case Hotkey::S: return 'S';
        case Hotkey::T: return 'T';
        case Hotkey::U: return 'U';
        case Hotkey::V: return 'V';
        case Hotkey::W: return 'W';
        case Hotkey::X: return 'X';
        case Hotkey::Y: return 'Y';
        case Hotkey::Z: return 'Z';
        case Hotkey::Digit0: return '0';
        case Hotkey::Digit1: return '1';
        case Hotkey::Digit2: return '2';
        case Hotkey::Digit3: return '3';
        case Hotkey::Digit4: return '4';
        case Hotkey::Digit5: return '5';
        case Hotkey::Digit6: return '6';
        case Hotkey::Digit7: return '7';
        case Hotkey::Digit8: return '8';
        case Hotkey::Digit9: return '9';
        case Hotkey::Space: return VK_SPACE;
        case Hotkey::Tab: return VK_TAB;
        case Hotkey::Escape: return VK_ESCAPE;
        case Hotkey::Return: return VK_RETURN;
        case Hotkey::Backspace: return VK_BACK;
        case Hotkey::LeftShift: return VK_LSHIFT;
        case Hotkey::RightShift: return VK_RSHIFT;
        case Hotkey::LeftCtrl: return VK_LCONTROL;
        case Hotkey::RightCtrl: return VK_RCONTROL;
        case Hotkey::LeftAlt: return VK_LMENU;
        case Hotkey::RightAlt: return VK_RMENU;
        case Hotkey::Up: return VK_UP;
        case Hotkey::Down: return VK_DOWN;
        case Hotkey::Left: return VK_LEFT;
        case Hotkey::Right: return VK_RIGHT;
        case Hotkey::Insert: return VK_INSERT;
        case Hotkey::Delete: return VK_DELETE;
        case Hotkey::Home: return VK_HOME;
        case Hotkey::End: return VK_END;
        case Hotkey::PageUp: return VK_PRIOR;
        case Hotkey::PageDown: return VK_NEXT;
        case Hotkey::Kp0: return VK_NUMPAD0;
        case Hotkey::Kp1: return VK_NUMPAD1;
        case Hotkey::Kp2: return VK_NUMPAD2;
        case Hotkey::Kp3: return VK_NUMPAD3;
        case Hotkey::Kp4: return VK_NUMPAD4;
        case Hotkey::Kp5: return VK_NUMPAD5;
        case Hotkey::Kp6: return VK_NUMPAD6;
        case Hotkey::Kp7: return VK_NUMPAD7;
        case Hotkey::Kp8: return VK_NUMPAD8;
        case Hotkey::Kp9: return VK_NUMPAD9;
        case Hotkey::None: return 0;
    }
    return 0;
}

Hotkey read_key(const char* key, Hotkey def) {
    const std::string s = config_get_str("qol", key, "");
    if (s.empty() && !config_has("qol", key)) return def;
    bool known = false;
    const Hotkey h = qol::parse_hotkey(s.c_str(), &known);
    if (!known) {
        // read_cfg runs every frame; warn once per distinct typo.
        static std::string seen[8];
        static int nseen = 0;
        bool already = false;
        for (int i = 0; i < nseen; ++i) already = already || seen[i] == s;
        if (!already && nseen < 8) {
            seen[nseen++] = s;
            NXLOG_W(kTag, "[qol] %s = %s is not a key this build knows; that hotkey stays off", key, s.c_str());
        }
        return Hotkey::None;
    }
    return h;
}

float read_scale(const char* key, float def, float lo, float hi) {
    if (!config_has("qol", key)) return def;
    return qol::clamp_scale(static_cast<float>(config_get_double("qol", key, def)), lo, hi, def);
}

Cfg read_cfg() {
    Cfg c;
    c.speed = read_scale("speed", 1.f, 1.f, 4.f);
    c.turbo = config_get_bool("qol", "turbo", false);
    c.turbo_scale = read_scale("turbo_scale", 3.f, 1.f, 8.f);
    c.turbo_key = read_key("turbo_key", Hotkey::F5);
    c.battle = qol::parse_pace(config_get_str("qol", "battle_skip", "off").c_str());
    c.cutscene = qol::parse_pace(config_get_str("qol", "cutscene", "off").c_str());
    c.skip_override = config_has("qol", "skip_scale") ? static_cast<float>(config_get_double("qol", "skip_scale", 0)) : 0.f;
    c.skip_key = read_key("skip_key", Hotkey::F4);
    c.text = qol::parse_pace(config_get_str("qol", "text", "off").c_str());
    c.map_cursor = read_scale("map_cursor", 1.f, 1.f, 4.f);
    c.world_cursor = read_scale("world_cursor", 1.f, 1.f, 4.f);
    c.undo = config_get_bool("qol", "undo_cursor", false);
    c.undo_key = read_key("undo_cursor_key", Hotkey::F8);
    c.vars.enemy = qol::parse_pace(config_get_str("qol", "enemy_phase", "off").c_str());
    c.vars.travel = qol::parse_pace(config_get_str("qol", "map_travel", "off").c_str());
    c.vars.fades = qol::parse_pace(config_get_str("qol", "fades", "off").c_str());
    return c;
}

bool key_held(Hotkey k) {
    if (k == Hotkey::None || !platform::focused()) return false;
    const int vk = hotkey_vk(k);
    return vk != 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
}

bool key_pressed(Hotkey k, bool* was) {
    const bool down = key_held(k);
    const bool edge = down && !*was;
    *was = down;
    return edge;
}

void add_hook(uint32_t id) {
    State& s = st();
    if (id && s.nhooks < static_cast<int>(sizeof s.hooks / sizeof s.hooks[0])) s.hooks[s.nhooks++] = id;
}

bool match_var(const std::string& key) { return qol::path_is_variable_bin(key.c_str()); }

void edit_var(const NxModFile* file, void*) {
    if (!file || !file->data || !file->replace || file->size == 0) return;
    std::vector<uint8_t> b(file->data, file->data + file->size);
    const qol::PatchResult r = qol::patch_variable_bin(b.data(), b.size(), st().files_req);
    if (!r.parsed) {
        NXLOG_W(kTag, "[qol] %s is not a variable table; left as it is", file->path ? file->path : "?");
        return;
    }
    if (!r.changed) return;
    file->replace(file, b.data(), b.size());
    State& s = st();
    ++s.files_n;
    s.vars_n += r.patched;
    NXLOG_I(kTag, "[qol] %s: %d variables shortened (enemy %s, map glide %s, fades %s)", file->path ? file->path : "?",
            r.patched, qol::pace_name(s.files_req.enemy), qol::pace_name(s.files_req.travel), qol::pace_name(s.files_req.fades));
}

int hook_text(::Ctx* c, uint64_t, void*) {
    const uint32_t asked = static_cast<uint32_t>(c->x[1]);
    const uint32_t n = qol::text_letters(st().cfg.text, asked);
    if (n == asked) return 0;
    c->x[1] = n;
    st().letters++;
    return 0;   // the game's stepper adds the letters; the 30 Hz throttle leaves any ask other than 3 alone
}

void hook_cursor(::Ctx* c, uint64_t, void*) {
    const float step = c->v[0].f[0];
    const float scaled = qol::scale_cursor_step(step, st().cfg.map_cursor);
    if (scaled == step) return;
    c->v[0].f[0] = scaled;
    st().cursor++;
}

void hook_gmap(::Ctx* c, uint64_t, void*) {
    State& s = st();
    const uint64_t cur = c->x[19];
    const uint64_t off = c->x[22];
    // 0x150 in the mouse controls, 0x50 with the stick (fefw_mapmouse.cpp). Anything else is not the cursor position.
    if (!cur || (off != 0x150 && off != 0x50) || !mem::is_mapped(cur + off, 16)) return;
    if (cur != s.gmap_cur) {
        s.gmap_cur = cur;
        s.gmap_have = false;
    }
    float pos[4];
    std::memcpy(pos, reinterpret_cast<const void*>(cur + off), sizeof pos);
    if (!qol::scale_xz_from_prev(pos, &s.gmap_x, &s.gmap_z, &s.gmap_have, s.cfg.world_cursor)) return;
    std::memcpy(reinterpret_cast<void*>(cur + off), pos, sizeof pos);
    s.world++;
}

bool write_cell(uint64_t cur, int32_t x, int32_t z) {
    if (!mem::is_mapped(cur, 0x50)) return false;
    std::memcpy(reinterpret_cast<void*>(cur + 0x08), &x, 4);
    std::memcpy(reinterpret_cast<void*>(cur + 0x0c), &z, 4);
    const float wx = qol::cell_centre(x), wz = qol::cell_centre(z);
    std::memcpy(reinterpret_cast<void*>(cur + 0x40), &wx, 4);
    std::memcpy(reinterpret_cast<void*>(cur + 0x48), &wz, 4);
    return true;
}

int hook_tick(::Ctx* c, uint64_t, void*) {
    State& s = st();
    if (!s.cfg.undo) return 0;
    const uint64_t cur = c->x[0];
    if (!mem::is_mapped(cur, 0x50)) return 0;
    if (s.undo_latch > 0) {
        int32_t x = 0, z = 0;
        if (s.cells.undo(&x, &z) && write_cell(cur, x, z)) {
            ++s.undos;
            NXLOG_I(kTag, "[qol] cursor back to cell %d,%d (%llu undos)", x, z, static_cast<unsigned long long>(s.undos));
        }
        s.undo_latch = 0;
        return 0;
    }
    int32_t cell[2] = {};
    std::memcpy(cell, reinterpret_cast<const void*>(cur + 0x08), 8);
    s.cells.note(cell[0], cell[1]);
    return 0;
}

void log_cfg(const Cfg& c) {
    NXLOG_I(kTag,
            "[qol] speed %.2f, turbo %s x%.1f, battle %s, cutscene %s (skip x%.1f), text %s, map cursor x%.2f, world cursor x%.2f, "
            "undo %s, enemy %s, glide %s, fades %s",
            static_cast<double>(c.speed), c.turbo ? "on" : "off", static_cast<double>(c.turbo_scale), qol::pace_name(c.battle),
            qol::pace_name(c.cutscene), static_cast<double>(qol::combined_skip_scale(c.battle, c.cutscene, c.skip_override)),
            qol::pace_name(c.text), static_cast<double>(c.map_cursor), static_cast<double>(c.world_cursor), c.undo ? "on" : "off",
            qol::pace_name(c.vars.enemy), qol::pace_name(c.vars.travel), qol::pace_name(c.vars.fades));
}

}  // namespace

void qol_install(uint64_t base) {
    State& s = st();
    s.base = base;
    s.cfg = read_cfg();
    s.cfg_ttl = 15;
    s.installed = true;
    if (s.cfg.vars.any() && !s.files) {
        s.files_req = s.cfg.vars;
        s.files = services::modapi::add_runtime_edit("gameplay qol", &match_var, &edit_var, nullptr);
        if (!s.files)
            NXLOG_W(kTag, "[qol] variable edits are too late (the game's files are already set up); they apply at the next start");
    }
    add_hook(hook_add_entry(base + kTextStep, &hook_text));
    log_cfg(s.cfg);
}

void qol_install_maps(uint64_t base) {
    State& s = st();
    s.base = base;
    add_hook(hook_add_inline(base + kCursorStepX, &hook_cursor));
    add_hook(hook_add_inline(base + kCursorStepY, &hook_cursor));
    add_hook(hook_add_entry(base + kCursorTick, &hook_tick));
    add_hook(hook_add_inline(base + kGmapMove, &hook_gmap));
}

void qol_remove() {
    State& s = st();
    for (int i = 0; i < s.nhooks; ++i) hook_remove(s.hooks[i]);
    s.nhooks = 0;
    s.installed = false;
    s.undo_latch = 0;
    s.cells.clear();
    s.gmap_have = false;
}

void qol_apply_step(float* step, float period) {
    State& s = st();
    if (!s.installed || !step) return;
    // Hotkeys are polled every frame. The ini values change from a menu, not from the stick, so they are read a few times a second.
    if (--s.cfg_ttl <= 0) {
        const Cfg fresh = read_cfg();
        if (fresh.vars.enemy != s.files_req.enemy || fresh.vars.travel != s.files_req.travel || fresh.vars.fades != s.files_req.fades) {
            if (!s.restart_logged) {
                s.restart_logged = true;
                NXLOG_I(kTag, "[qol] enemy phase, map glide and fades are already loaded; a change to them applies at the next start");
            }
        }
        if (fresh.undo != s.cfg.undo) s.cells.clear();
        s.cfg = fresh;
        s.cfg_ttl = 15;
    }

    ClockInput in;
    in.speed = s.cfg.speed;
    in.turbo = s.cfg.turbo;
    in.turbo_scale = s.cfg.turbo_scale;
    in.turbo_held = key_held(s.cfg.turbo_key);
    in.skip = qol::skip_armed(s.cfg.battle, s.cfg.cutscene);
    in.skip_scale = qol::combined_skip_scale(s.cfg.battle, s.cfg.cutscene, s.cfg.skip_override);
    in.skip_held = key_held(s.cfg.skip_key);
    const float mul = qol::clock_multiplier(in);
    *step = qol::apply_clock_step(*step, period, mul);
    if (mul > 1.f) {
        ++s.steps;
        if (!s.logged) {
            s.logged = true;
            NXLOG_I(kTag, "[qol] game clock x%.2f (movies, voices and music stay in real time)", static_cast<double>(mul));
        }
    }
    if (s.cfg.undo && key_pressed(s.cfg.undo_key, &s.undo_was)) s.undo_latch = 45;
    else if (s.undo_latch > 0) --s.undo_latch;
    if (!s.cfg.undo) s.undo_was = false;
}

}  // namespace nxrt::games::fefw
