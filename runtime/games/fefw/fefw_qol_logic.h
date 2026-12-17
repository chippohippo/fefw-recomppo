// SPDX-License-Identifier: GPL-3.0-or-later
// Pure decisions for the Fortune's Weave gameplay quality-of-life options (fefw_qol.cpp). No hooks and no config:
// the same functions run in the game and in the unit tests. Every option is off until a caller passes an enabled mode.
//
// Variable.bin edits follow the owner's gameplay builder (name at the record, s32 value at +8, min +12, max +16) and
// leave 遷移_時間 / 遷移_強度 alone: that blurred transition is also the zoom into a battle, and zeroing it left the
// fight on the map under a blue tint.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <algorithm>

namespace nxrt::games::fefw::qol {

enum class Pace : uint8_t { Off = 0, Fast = 1, Instant = 2 };

enum class VarKind : uint8_t { EnemyWait = 0, MapTravel = 1, Fade = 2 };

// off / 0 / false / no. fast / on / 1 / true / yes / half (the milder, in-game-tested rate). instant / skip.
inline Pace parse_pace(const char* s) {
    if (!s || !s[0]) return Pace::Off;
    char b[16];
    size_t n = 0;
    for (const char* p = s; *p && n + 1 < sizeof b; ++p) {
        char c = *p;
        if (c == ' ' || c == '_' || c == '-') continue;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        b[n++] = c;
    }
    b[n] = 0;
    if (n == 0 || std::strcmp(b, "off") == 0 || std::strcmp(b, "0") == 0 || std::strcmp(b, "false") == 0 ||
        std::strcmp(b, "no") == 0 || std::strcmp(b, "default") == 0 || std::strcmp(b, "none") == 0)
        return Pace::Off;
    if (std::strcmp(b, "instant") == 0 || std::strcmp(b, "skip") == 0) return Pace::Instant;
    if (std::strcmp(b, "fast") == 0 || std::strcmp(b, "half") == 0 || std::strcmp(b, "on") == 0 ||
        std::strcmp(b, "1") == 0 || std::strcmp(b, "true") == 0 || std::strcmp(b, "yes") == 0)
        return Pace::Fast;
    return Pace::Off;
}

inline const char* pace_name(Pace p) { return p == Pace::Instant ? "instant" : p == Pace::Fast ? "fast" : "off"; }

// Game data names, UTF-8 stored as bytes so the source stays ASCII. Exact match only.
// AI_開始待ち時間, AI_終了待ち時間: pause before and after each enemy acts.
inline constexpr char kAiWaitStart[] = "AI_\xe9\x96\x8b\xe5\xa7\x8b\xe5\xbe\x85\xe3\x81\xa1\xe6\x99\x82\xe9\x96\x93";
inline constexpr char kAiWaitEnd[] = "AI_\xe7\xb5\x82\xe4\xba\x86\xe5\xbe\x85\xe3\x81\xa1\xe6\x99\x82\xe9\x96\x93";
// マップ_索敵_遷移時間: camera move to the next enemy.
inline constexpr char kEnemyCamera[] =
    "\xe3\x83\x9e\xe3\x83\x83\xe3\x83\x97_\xe7\xb4\xa2\xe6\x95\xb5_\xe9\x81\xb7\xe7\xa7\xbb\xe6\x99\x82\xe9\x96\x93";
// 環境_カーソル移動時間: glide between battle-map cells (6 in the retail data).
inline constexpr char kCursorTravel[] =
    "\xe7\x92\xb0\xe5\xa2\x83_\xe3\x82\xab\xe3\x83\xbc\xe3\x82\xbd\xe3\x83\xab\xe7\xa7\xbb\xe5\x8b\x95\xe6\x99\x82\xe9\x96\x93";
// フェード時間倍率: black-fade length, percent (100 retail). Not the battle zoom.
inline constexpr char kFadeScale[] =
    "\xe3\x83\x95\xe3\x82\xa7\xe3\x83\xbc\xe3\x83\x89\xe6\x99\x82\xe9\x96\x93\xe5\x80\x8d\xe7\x8e\x87";

struct VarRule {
    const char* name;
    VarKind kind;
};
inline constexpr VarRule kVarRules[] = {
    {kAiWaitStart, VarKind::EnemyWait},
    {kAiWaitEnd, VarKind::EnemyWait},
    {kEnemyCamera, VarKind::EnemyWait},
    {kCursorTravel, VarKind::MapTravel},
    {kFadeScale, VarKind::Fade},
};

struct VarRequest {
    Pace enemy = Pace::Off;
    Pace travel = Pace::Off;
    Pace fades = Pace::Off;
    bool any() const { return enemy != Pace::Off || travel != Pace::Off || fades != Pace::Off; }
    Pace pace_for(VarKind k) const {
        if (k == VarKind::EnemyWait) return enemy;
        if (k == VarKind::MapTravel) return travel;
        return fades;
    }
};

// New initial value, or `old` when the pace is off, the value is not a positive wait, or it is already there.
// Fast is the retail "faster game" mod: waits and fades halved, cursor travel 6 -> 4. Instant is 1, never 0.
inline int scale_variable(int old, int lo, int hi, VarKind kind, Pace pace) {
    if (pace == Pace::Off || old <= 0) return old;
    int v = old;
    if (pace == Pace::Instant) {
        v = 1;
    } else if (kind == VarKind::MapTravel) {
        v = std::max(1, (old * 2) / 3);
    } else {
        v = std::max(1, old / 2);
    }
    if (hi > lo) v = std::max(lo, std::min(hi, v));
    return v;
}

struct PatchResult {
    bool parsed = false;
    bool changed = false;
    int patched = 0;
    int skipped = 0;
};

// In-place edit of one Variable*.bin. A file that is not the table is left untouched and parsed stays false.
inline PatchResult patch_variable_bin(uint8_t* data, size_t size, const VarRequest& req) {
    PatchResult r;
    if (!req.any() || !data || size < 0x20 + 8) return r;
    uint32_t dsz = 0, np = 0;
    std::memcpy(&dsz, data + 4, 4);
    std::memcpy(&np, data + 8, 4);
    const size_t payload = size - 0x20;
    if (np > 100000 || static_cast<uint64_t>(dsz) + static_cast<uint64_t>(np) * 8 > payload) return r;
    r.parsed = true;
    const uint8_t* base = data + 0x20;
    for (uint32_t i = 0; i < np; ++i) {
        uint64_t slot = 0;
        std::memcpy(&slot, base + dsz + static_cast<size_t>(i) * 8, 8);
        if (slot > dsz || slot + 20 > dsz) {
            ++r.skipped;
            continue;
        }
        uint64_t name_off = 0;
        std::memcpy(&name_off, base + slot, 8);
        if (name_off >= dsz) {
            ++r.skipped;
            continue;
        }
        size_t maxn = std::min<size_t>(96, static_cast<size_t>(dsz - name_off));
        size_t len = 0;
        while (len < maxn && base[name_off + len] != 0) ++len;
        if (len == maxn || len == 0) {
            ++r.skipped;
            continue;
        }
        const char* name = reinterpret_cast<const char*>(base + name_off);
        const VarRule* rule = nullptr;
        for (const VarRule& vr : kVarRules) {
            if (std::strcmp(name, vr.name) == 0) {
                rule = &vr;
                break;
            }
        }
        if (!rule) continue;
        int32_t old = 0, lo = 0, hi = 0;
        std::memcpy(&old, base + slot + 8, 4);
        std::memcpy(&lo, base + slot + 12, 4);
        std::memcpy(&hi, base + slot + 16, 4);
        const int32_t now = scale_variable(old, lo, hi, rule->kind, req.pace_for(rule->kind));
        if (now == old) continue;
        std::memcpy(data + 0x20 + slot + 8, &now, 4);
        r.changed = true;
        ++r.patched;
    }
    return r;
}

// Image paths are lower case ("/gamedata/variable.bin", and the _p0 / _p1 copies).
inline bool path_is_variable_bin(const char* key) {
    if (!key || !std::strstr(key, "gamedata/variable")) return false;
    const char* slash = std::strrchr(key, '/');
    const char* name = slash ? slash + 1 : key;
    return std::strcmp(name, "variable.bin") == 0 || std::strcmp(name, "variable_p0.bin") == 0 ||
           std::strcmp(name, "variable_p1.bin") == 0;
}

// ---- clock -----------------------------------------------------------------------------------------------------------------------
// speed is the always-on multiplier (1 = the game's own). Turbo and the battle/cutscene skip key multiply on top while held.
// The result stays in [1, 8].
struct ClockInput {
    float speed = 1.f;
    bool turbo = false;
    float turbo_scale = 3.f;
    bool turbo_held = false;
    bool skip = false;
    float skip_scale = 3.f;
    bool skip_held = false;
};

// NaN uses fallback. Anything below lo or above hi is pulled in, so a 9 in a 1..4 option becomes 4.
inline float clamp_scale(float v, float lo, float hi, float fallback) {
    if (!(v == v)) return fallback;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

inline float pace_hold_scale(Pace p) { return p == Pace::Instant ? 8.f : p == Pace::Fast ? 3.f : 0.f; }

inline float combined_skip_scale(Pace battle, Pace cutscene, float override_scale) {
    if (override_scale > 1.f) return clamp_scale(override_scale, 1.f, 8.f, 8.f);
    return std::max(pace_hold_scale(battle), pace_hold_scale(cutscene));
}

inline bool skip_armed(Pace battle, Pace cutscene) { return battle != Pace::Off || cutscene != Pace::Off; }

inline float clock_multiplier(const ClockInput& in) {
    float m = clamp_scale(in.speed, 1.f, 4.f, 1.f);
    if (in.turbo && in.turbo_held) m *= clamp_scale(in.turbo_scale, 1.f, 8.f, 3.f);
    if (in.skip && in.skip_held) m *= clamp_scale(in.skip_scale, 1.f, 8.f, 3.f);
    return clamp_scale(m, 1.f, 8.f, 1.f);
}

// step and period are frames of 1/59.94 s. A step longer than 8 periods is a load: it is left alone.
// The sped step is also capped at 8 periods so one frame cannot jump the clock by more than that.
inline float apply_clock_step(float step, float period, float multiplier) {
    if (!(multiplier > 1.f) || !(step > 0.f) || !(period > 0.f)) return step;
    if (step > 8.f * period) return step;
    const float sped = step * multiplier;
    const float cap = 8.f * period;
    return sped < cap ? sped : cap;
}

// ---- text ------------------------------------------------------------------------------------------------------------------------
// The talk step is asked for 3 letters a frame. A larger ask is the game's own "show the line" (a button press) and is kept.
// Fast asks for 9. Instant asks for 32, which the game's own stepper clamps to the characters left in the line.
inline uint32_t text_letters(Pace pace, uint32_t asked) {
    if (asked != 3 || pace == Pace::Off) return asked;
    return pace == Pace::Fast ? 9u : 32u;
}

// ---- map cursor ------------------------------------------------------------------------------------------------------------------
// The battle-map cursor step is in the same frame units. Scale is 1..4. A step already at 8 frames (a hitch) is not multiplied,
// and the result never goes past 8, so a catch-up frame does not throw the cursor across the map.
inline float scale_cursor_step(float step, float scale) {
    if (!(step > 0.f) || !(scale > 1.f)) return step;
    scale = clamp_scale(scale, 1.f, 4.f, 1.f);
    if (!(scale > 1.f) || step >= 8.f) return step;
    const float s = step * scale;
    return s < 8.f ? s : 8.f;
}

// World-map cursor: scale the horizontal move since the previous sample. A jump past `jump` world units is a warp.
// pos[0] is x, pos[2] is z. Returns true when pos changed.
inline bool scale_xz_from_prev(float pos[4], float* prev_x, float* prev_z, bool* have, float scale, float jump = 400.f) {
    if (!pos || !prev_x || !prev_z || !have) return false;
    if (!*have) {
        *prev_x = pos[0];
        *prev_z = pos[2];
        *have = true;
        return false;
    }
    const float dx = pos[0] - *prev_x, dz = pos[2] - *prev_z;
    const float far = dx * dx + dz * dz;
    if (!(scale > 1.f) || far > jump * jump || !(far > 0.f)) {
        *prev_x = pos[0];
        *prev_z = pos[2];
        return false;
    }
    scale = clamp_scale(scale, 1.f, 4.f, 1.f);
    pos[0] = *prev_x + dx * scale;
    pos[2] = *prev_z + dz * scale;
    *prev_x = pos[0];
    *prev_z = pos[2];
    return scale > 1.f;
}

// Battle-map cell centre in world units: (cell + 256) * 5 + 2.5 - 1280.
inline float cell_centre(int cell) { return (static_cast<float>(cell) + 256.f) * 5.f + 2.5f - 1280.f; }

inline bool cell_plausible(int32_t x, int32_t z) { return x >= -512 && x <= 1024 && z >= -512 && z <= 1024; }

// Last cells the battle-map cursor rested on. undo() drops the newest and reports the one under it.
struct CellRing {
    static constexpr int kCap = 32;
    int32_t x[kCap] = {};
    int32_t z[kCap] = {};
    int n = 0;
    int next = 0;

    void clear() { n = 0; next = 0; }

    void note(int32_t cx, int32_t cz) {
        if (!cell_plausible(cx, cz)) return;
        if (n > 0) {
            const int last = (next + kCap - 1) % kCap;
            if (x[last] == cx && z[last] == cz) return;
        }
        x[next] = cx;
        z[next] = cz;
        next = (next + 1) % kCap;
        if (n < kCap) ++n;
    }

    bool undo(int32_t* cx, int32_t* cz) {
        if (n < 2 || !cx || !cz) return false;
        next = (next + kCap - 1) % kCap;
        --n;
        const int last = (next + kCap - 1) % kCap;
        *cx = x[last];
        *cz = z[last];
        return true;
    }
};

// ---- hotkeys ---------------------------------------------------------------------------------------------------------------------
// Names follow the keyboard names in controls.ini (case and spaces ignored). None is an empty name, "none" or "off".
enum class Hotkey : uint16_t {
    None = 0,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Digit0, Digit1, Digit2, Digit3, Digit4, Digit5, Digit6, Digit7, Digit8, Digit9,
    Space, Tab, Escape, Return, Backspace,
    LeftShift, RightShift, LeftCtrl, RightCtrl, LeftAlt, RightAlt,
    Up, Down, Left, Right,
    Insert, Delete, Home, End, PageUp, PageDown,
    Kp0, Kp1, Kp2, Kp3, Kp4, Kp5, Kp6, Kp7, Kp8, Kp9,
};

struct HotkeyName {
    const char* name;
    Hotkey key;
};

inline constexpr HotkeyName kHotkeyNames[] = {
    {"none", Hotkey::None}, {"off", Hotkey::None},
    {"f1", Hotkey::F1}, {"f2", Hotkey::F2}, {"f3", Hotkey::F3}, {"f4", Hotkey::F4}, {"f5", Hotkey::F5},
    {"f6", Hotkey::F6}, {"f7", Hotkey::F7}, {"f8", Hotkey::F8}, {"f9", Hotkey::F9}, {"f10", Hotkey::F10},
    {"f11", Hotkey::F11}, {"f12", Hotkey::F12},
    {"a", Hotkey::A}, {"b", Hotkey::B}, {"c", Hotkey::C}, {"d", Hotkey::D}, {"e", Hotkey::E}, {"f", Hotkey::F},
    {"g", Hotkey::G}, {"h", Hotkey::H}, {"i", Hotkey::I}, {"j", Hotkey::J}, {"k", Hotkey::K}, {"l", Hotkey::L},
    {"m", Hotkey::M}, {"n", Hotkey::N}, {"o", Hotkey::O}, {"p", Hotkey::P}, {"q", Hotkey::Q}, {"r", Hotkey::R},
    {"s", Hotkey::S}, {"t", Hotkey::T}, {"u", Hotkey::U}, {"v", Hotkey::V}, {"w", Hotkey::W}, {"x", Hotkey::X},
    {"y", Hotkey::Y}, {"z", Hotkey::Z},
    {"0", Hotkey::Digit0}, {"1", Hotkey::Digit1}, {"2", Hotkey::Digit2}, {"3", Hotkey::Digit3}, {"4", Hotkey::Digit4},
    {"5", Hotkey::Digit5}, {"6", Hotkey::Digit6}, {"7", Hotkey::Digit7}, {"8", Hotkey::Digit8}, {"9", Hotkey::Digit9},
    {"space", Hotkey::Space}, {"tab", Hotkey::Tab}, {"escape", Hotkey::Escape}, {"esc", Hotkey::Escape},
    {"return", Hotkey::Return}, {"enter", Hotkey::Return}, {"backspace", Hotkey::Backspace},
    {"leftshift", Hotkey::LeftShift}, {"lshift", Hotkey::LeftShift}, {"rightshift", Hotkey::RightShift}, {"rshift", Hotkey::RightShift},
    {"leftctrl", Hotkey::LeftCtrl}, {"lctrl", Hotkey::LeftCtrl}, {"rightctrl", Hotkey::RightCtrl}, {"rctrl", Hotkey::RightCtrl},
    {"leftalt", Hotkey::LeftAlt}, {"lalt", Hotkey::LeftAlt}, {"rightalt", Hotkey::RightAlt}, {"ralt", Hotkey::RightAlt},
    {"up", Hotkey::Up}, {"down", Hotkey::Down}, {"left", Hotkey::Left}, {"right", Hotkey::Right},
    {"insert", Hotkey::Insert}, {"delete", Hotkey::Delete}, {"home", Hotkey::Home}, {"end", Hotkey::End},
    {"pageup", Hotkey::PageUp}, {"pagedown", Hotkey::PageDown},
    {"keypad0", Hotkey::Kp0}, {"kp0", Hotkey::Kp0}, {"keypad1", Hotkey::Kp1}, {"keypad2", Hotkey::Kp2},
    {"keypad3", Hotkey::Kp3}, {"keypad4", Hotkey::Kp4}, {"keypad5", Hotkey::Kp5}, {"keypad6", Hotkey::Kp6},
    {"keypad7", Hotkey::Kp7}, {"keypad8", Hotkey::Kp8}, {"keypad9", Hotkey::Kp9},
};

// Unknown names come back as None and *known is set false when the pointer is set, so a typo is not a silent "none".
inline Hotkey parse_hotkey(const char* s, bool* known = nullptr) {
    char b[32];
    size_t n = 0;
    if (s) {
        for (const char* p = s; *p && n + 1 < sizeof b; ++p) {
            char c = *p;
            if (c == ' ' || c == '_' || c == '-') continue;
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
            b[n++] = c;
        }
    }
    b[n] = 0;
    if (n == 0) {
        if (known) *known = true;
        return Hotkey::None;
    }
    for (const HotkeyName& hn : kHotkeyNames) {
        if (std::strcmp(b, hn.name) == 0) {
            if (known) *known = true;
            return hn.key;
        }
    }
    if (known) *known = false;
    return Hotkey::None;
}

}  // namespace nxrt::games::fefw::qol
