// SPDX-License-Identifier: GPL-3.0-or-later
// Unit-move undo and turn rewind ([rewind] in fefw.ini). Both stay off until their keys are set.
//
// Wave 1 could only put the battle-map cursor back: the unit table is not a lifted hook site, and writing a save file
// over a running game does not reload guest RAM. This file snapshots the guest state that matters, in memory:
//   at the start of each player phase (turn rewind) and whenever the unit manager is stable on the player phase
//   (the snapshot from before the next confirmed action). Restore writes those bytes back on the main thread while
//   other guest and audio threads are held in the runtime pause.
//
// Confirmed addresses (owner notes for this build, plus the cursor Tick already in main.sites):
//   [[main+0x220a350]+0x38] unit map, manager list head +0x87ce0, units 0x8b0 inline
//   [main+0x220a338]+0x18 phase
//   cursor Tick 0x735020, cell +0x08 / +0x0c (same object qol undo writes)
// If a read does not look like that map, rewind stays inert and logs once.
//
// Left unrestored on purpose:
//   GPU pools (NVN memory the GPU is still using), audio voices and mix buffers, thread stacks, kernel objects.
//   RNG is restored only if it lives inside the copied manager span; no RNG address is guessed.
#include "fefw_game.h"
#include "fefw_qol_logic.h"
#include "fefw_rewind_logic.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "nxrt/audio_sink.h"
#include "nxrt/config.h"
#include "nxrt/hooks.h"
#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/platform.h"

namespace nxrt::games::fefw {
namespace {

constexpr const char* kTag = "fefw.rewind";

using qol::Hotkey;
using rewind::History;
using rewind::Mem;
using rewind::Range;
using rewind::Snapshot;

struct LiveMem : Mem {
    bool read(uint64_t addr, void* dst, size_t n) const override {
        if (!n) return true;
        if (!addr || !mem::is_mapped(addr, n)) return false;
        std::memcpy(dst, reinterpret_cast<const void*>(addr), n);
        return true;
    }
    bool write(uint64_t addr, const void* src, size_t n) override {
        if (!n) return true;
        if (!addr || !mem::is_mapped(addr, n)) return false;
        std::memcpy(reinterpret_cast<void*>(addr), src, n);
        return true;
    }
};

struct State {
    uint64_t base = 0;
    bool installed = false;
    bool undo_move = false;
    bool rewind_turn = false;
    Hotkey undo_key = Hotkey::Insert;
    Hotkey rewind_key = Hotkey::Home;
    int cap = rewind::kDefaultCap;
    bool undo_was = false;
    bool rewind_was = false;
    int undo_latch = 0;
    int rewind_latch = 0;
    int cfg_ttl = 0;
    uint32_t hook = 0;
    uint64_t cursor = 0;
    int cursor_age = 0;
    uint8_t last_phase = 0xff;
    Snapshot live;
    History actions;
    History turns;
    bool warned = false;
    uint64_t undos = 0, rewinds = 0, snaps = 0;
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
        case Hotkey::Home: return VK_HOME;
        case Hotkey::End: return VK_END;
        case Hotkey::Insert: return VK_INSERT;
        case Hotkey::Delete: return VK_DELETE;
        case Hotkey::PageUp: return VK_PRIOR;
        case Hotkey::PageDown: return VK_NEXT;
        case Hotkey::None: return 0;
        default: break;
    }
    if (k >= Hotkey::A && k <= Hotkey::Z) return 'A' + (static_cast<int>(k) - static_cast<int>(Hotkey::A));
    if (k >= Hotkey::Digit0 && k <= Hotkey::Digit9) return '0' + (static_cast<int>(k) - static_cast<int>(Hotkey::Digit0));
    return 0;
}

Hotkey read_key(const char* key, Hotkey def) {
    const std::string s = config_get_str("rewind", key, "");
    if (s.empty() && !config_has("rewind", key)) return def;
    bool known = false;
    const Hotkey h = qol::parse_hotkey(s.c_str(), &known);
    if (!known) {
        NXLOG_W(kTag, "[rewind] %s = %s is not a key this build knows; that hotkey stays off", key, s.c_str());
        return Hotkey::None;
    }
    return h;
}

void read_cfg(State& s) {
    s.undo_move = config_get_bool("rewind", "undo_move", false);
    s.rewind_turn = config_get_bool("rewind", "rewind_turn", false);
    s.undo_key = read_key("undo_move_key", Hotkey::Insert);
    s.rewind_key = read_key("rewind_turn_key", Hotkey::Home);
    const int cap = config_has("rewind", "history") ? static_cast<int>(config_get_int("rewind", "history", rewind::kDefaultCap))
                                                    : rewind::kDefaultCap;
    s.cap = rewind::clamp_cap(cap);
    s.actions.set_cap(s.cap);
    s.turns.set_cap(s.cap < 4 ? s.cap : 4);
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

void collect_skips(std::vector<Range>& skip) {
    skip.clear();
    // GPU pools, audio buffers, stacks and kernel memory are never part of a snapshot: this file copies only the
    // documented unit manager, the phase byte and the cursor. Stacks and the kernel region are listed so a bad
    // manager pointer that landed there is refused instead of written back.
    skip.push_back({mem::kStackBase, mem::kStackSize});
    skip.push_back({mem::kKernelBase, mem::kKernelSize});
}

bool any_on(const State& s) { return s.undo_move || s.rewind_turn; }

void warn_once(State& s, const char* why) {
    if (s.warned) return;
    s.warned = true;
    NXLOG_W(kTag, "[rewind] %s; undo and turn rewind stay inert until the battle map reads cleanly", why);
}

bool take_live(State& s, Snapshot* out) {
    LiveMem m;
    std::vector<Range> skip;
    collect_skips(skip);
    if (!rewind::take_snapshot(m, s.base, s.cursor, out, skip.data(), static_cast<int>(skip.size()))) {
        warn_once(s, "the unit manager or phase pointer did not match the documented layout");
        return false;
    }
    s.warned = false;
    ++s.snaps;
    return true;
}

bool restore_now(State& s, const Snapshot& snap, const char* what) {
    if (!snap.valid()) return false;
    LiveMem probe;
    uint64_t manager = 0;
    if (!rewind::read_got_ptr(probe, s.base, rewind::kUnitMgrGot, &manager) || manager != snap.manager) {
        NXLOG_W(kTag, "[rewind] %s skipped: the unit manager moved (map reload)", what);
        s.actions.clear();
        s.turns.clear();
        s.live.clear();
        return false;
    }
    std::vector<Range> skip;
    collect_skips(skip);
    const bool already = kernel::is_paused();
    if (!already) {
        kernel::set_paused(true, GetCurrentThreadId());
        audio::set_paused(true);
    }
    LiveMem m;
    const bool ok = rewind::restore_snapshot(m, snap, skip.data(), static_cast<int>(skip.size()));
    if (!already) {
        audio::set_paused(false);
        kernel::set_paused(false);
    }
    if (!ok) {
        NXLOG_W(kTag, "[rewind] %s failed while writing guest RAM", what);
        return false;
    }
    s.live = snap;
    NXLOG_I(kTag, "[rewind] %s: %d units, phase %u, cursor %d,%d", what, snap.units, snap.phase, snap.cell_x, snap.cell_z);
    return true;
}

void note_frame(State& s) {
    if (!any_on(s) || !s.base) return;
    if (s.cursor_age < 1000) ++s.cursor_age;
    if (s.cursor_age > 45) return;   // Tick has gone quiet: not on the battle map, do not probe the unit table
    Snapshot now;
    if (!take_live(s, &now)) return;

    if (!rewind::phase_has_map(now.phase) || (s.live.valid() && s.live.manager != now.manager)) {
        s.actions.clear();
        s.turns.clear();
        s.live.clear();
        s.last_phase = now.phase;
        if (!rewind::phase_has_map(now.phase)) return;
    }

    const bool player = rewind::phase_is_player(now.phase);
    if (s.rewind_turn && player && s.last_phase != 0 && rewind::phase_has_map(s.last_phase)) {
        s.turns.push(now);
        s.actions.clear();
        NXLOG_I(kTag, "[rewind] player phase start: turn snapshot (%d units, history %d)", now.units, s.turns.size());
    } else if (s.rewind_turn && player && s.turns.empty()) {
        s.turns.push(now);
    }
    s.last_phase = now.phase;

    if (!player) {
        s.live = now;
        return;
    }

    if (s.undo_move) {
        if (s.live.valid() && s.live.manager == now.manager && s.live.unit_hash != now.unit_hash) {
            s.actions.push(s.live);
            NXLOG_I(kTag, "[rewind] unit state changed: kept the previous snapshot (%d in history)", s.actions.size());
        }
        s.live = now;
    } else {
        s.live = now;
    }
}

int hook_cursor_tick(::Ctx* c, uint64_t, void*) {
    State& s = st();
    s.cursor = c->x[0];
    s.cursor_age = 0;
    return 0;
}

}  // namespace

void rewind_install(uint64_t base) {
    State& s = st();
    s.base = base;
    read_cfg(s);
    s.cfg_ttl = 15;
    s.installed = true;
    s.actions.set_cap(s.cap);
    s.turns.set_cap(4);
    if (!s.hook) s.hook = hook_add_entry(base + rewind::kCursorTick, &hook_cursor_tick);
    NXLOG_I(kTag, "[rewind] undo_move %s (%s), rewind_turn %s (%s), history %d", s.undo_move ? "on" : "off",
            s.undo_key == Hotkey::None ? "no key" : "key set", s.rewind_turn ? "on" : "off",
            s.rewind_key == Hotkey::None ? "no key" : "key set", s.cap);
}

void rewind_remove() {
    State& s = st();
    if (s.hook) hook_remove(s.hook);
    s.hook = 0;
    s.installed = false;
    s.actions.clear();
    s.turns.clear();
    s.live.clear();
    s.cursor = 0;
    s.undo_latch = s.rewind_latch = 0;
}

void rewind_frame() {
    State& s = st();
    if (!s.installed) return;
    if (--s.cfg_ttl <= 0) {
        const bool was_undo = s.undo_move, was_turn = s.rewind_turn;
        read_cfg(s);
        s.cfg_ttl = 15;
        if ((was_undo && !s.undo_move) || (was_turn && !s.rewind_turn) || !any_on(s)) {
            s.actions.clear();
            if (!s.rewind_turn) s.turns.clear();
            if (!any_on(s)) s.live.clear();
        }
    }
    if (!any_on(s)) {
        s.undo_was = s.rewind_was = false;
        return;
    }

    if (s.undo_move && key_pressed(s.undo_key, &s.undo_was)) s.undo_latch = 8;
    else if (s.undo_latch > 0) --s.undo_latch;
    if (s.rewind_turn && key_pressed(s.rewind_key, &s.rewind_was)) s.rewind_latch = 8;
    else if (s.rewind_latch > 0) --s.rewind_latch;
    if (!s.undo_move) s.undo_was = false;
    if (!s.rewind_turn) s.rewind_was = false;

    note_frame(s);

    if (s.cursor_age > 45) return;   // battle-map cursor Tick has gone quiet: not on the battle map
    if (s.live.valid() && !rewind::phase_is_player(s.live.phase)) return;

    if (s.undo_latch > 0 && s.undo_move) {
        s.undo_latch = 0;
        Snapshot prev;
        if (s.actions.pop(&prev) && restore_now(s, prev, "unit move undo")) ++s.undos;
        else NXLOG_I(kTag, "[rewind] no confirmed action to undo");
    }
    if (s.rewind_latch > 0 && s.rewind_turn) {
        s.rewind_latch = 0;
        const Snapshot* turn = s.turns.newest();
        if (turn && restore_now(s, *turn, "turn rewind")) {
            s.actions.clear();
            ++s.rewinds;
        } else {
            NXLOG_I(kTag, "[rewind] no player-phase snapshot to rewind to");
        }
    }
}

void rewind_on_change_undo(bool on, void*) {
    State& s = st();
    s.undo_move = on;
    if (!on) s.actions.clear();
}

void rewind_on_change_turn(bool on, void*) {
    State& s = st();
    s.rewind_turn = on;
    if (!on) s.turns.clear();
}

}  // namespace nxrt::games::fefw
