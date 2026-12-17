// SPDX-License-Identifier: GPL-3.0-or-later
// The gameplay pace decisions (fefw_qol_logic.h): variable-table edits, the clock multiplier, text, cursors, undo.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "fefw_qol_logic.h"
#include "test_framework.h"

NXTEST_GROUP(fefw_qol)

namespace {

using namespace nxrt::games::fefw::qol;

struct Rec {
    const char* name;
    int32_t v, lo, hi;
};

std::vector<uint8_t> make_bin(std::initializer_list<Rec> recs) {
    std::vector<uint8_t> payload;
    std::vector<uint32_t> slots;
    for (size_t i = 0; i < recs.size(); ++i) {
        slots.push_back(static_cast<uint32_t>(payload.size()));
        payload.resize(payload.size() + 32, 0);
    }
    size_t i = 0;
    for (const Rec& r : recs) {
        const uint32_t name_at = static_cast<uint32_t>(payload.size());
        payload.insert(payload.end(), r.name, r.name + std::strlen(r.name) + 1);
        while (payload.size() & 7) payload.push_back(0);
        uint8_t* rec = payload.data() + slots[i];
        const uint64_t off = name_at;
        std::memcpy(rec, &off, 8);
        std::memcpy(rec + 8, &r.v, 4);
        std::memcpy(rec + 12, &r.lo, 4);
        std::memcpy(rec + 16, &r.hi, 4);
        ++i;
    }
    const uint32_t dsz = static_cast<uint32_t>(payload.size());
    const uint32_t np = static_cast<uint32_t>(slots.size());
    const uint32_t nl = 0;
    const uint32_t fsz = static_cast<uint32_t>(0x20 + payload.size() + slots.size() * 8);
    std::vector<uint8_t> file(fsz, 0);
    std::memcpy(file.data(), &fsz, 4);
    std::memcpy(file.data() + 4, &dsz, 4);
    std::memcpy(file.data() + 8, &np, 4);
    std::memcpy(file.data() + 12, &nl, 4);
    std::memcpy(file.data() + 0x20, payload.data(), payload.size());
    for (size_t n = 0; n < slots.size(); ++n) {
        const uint64_t slot = slots[n];
        std::memcpy(file.data() + 0x20 + dsz + n * 8, &slot, 8);
    }
    return file;
}

int32_t value_at(const std::vector<uint8_t>& file, int which) {
    uint32_t dsz = 0;
    std::memcpy(&dsz, file.data() + 4, 4);
    uint64_t slot = 0;
    std::memcpy(&slot, file.data() + 0x20 + dsz + static_cast<size_t>(which) * 8, 8);
    int32_t v = 0;
    std::memcpy(&v, file.data() + 0x20 + slot + 8, 4);
    return v;
}

bool near(float a, float b) { return a >= b - 0.001f && a <= b + 0.001f; }

}  // namespace

NXTEST(pace_words) {
    CHECK(parse_pace(nullptr) == Pace::Off);
    CHECK(parse_pace("") == Pace::Off);
    CHECK(parse_pace("off") == Pace::Off);
    CHECK(parse_pace("NO") == Pace::Off);
    CHECK(parse_pace("fast") == Pace::Fast);
    CHECK(parse_pace("on") == Pace::Fast);
    CHECK(parse_pace("1") == Pace::Fast);
    CHECK(parse_pace("YES") == Pace::Fast);
    CHECK(parse_pace("half") == Pace::Fast);
    CHECK(parse_pace("instant") == Pace::Instant);
    CHECK(parse_pace("skip") == Pace::Instant);
    CHECK(parse_pace("faster") == Pace::Off);
}

NXTEST(variable_scales) {
    CHECK_EQ(scale_variable(50, 0, 1000, VarKind::EnemyWait, Pace::Off), 50);
    CHECK_EQ(scale_variable(50, 0, 1000, VarKind::EnemyWait, Pace::Fast), 25);
    CHECK_EQ(scale_variable(100, 0, 1000, VarKind::EnemyWait, Pace::Fast), 50);
    CHECK_EQ(scale_variable(50, 0, 1000, VarKind::EnemyWait, Pace::Instant), 1);
    CHECK_EQ(scale_variable(0, 0, 1000, VarKind::EnemyWait, Pace::Instant), 0);
    CHECK_EQ(scale_variable(-1, -1, 10, VarKind::EnemyWait, Pace::Instant), -1);
    CHECK_EQ(scale_variable(6, 0, 100, VarKind::MapTravel, Pace::Fast), 4);
    CHECK_EQ(scale_variable(5, 0, 100, VarKind::MapTravel, Pace::Fast), 3);
    CHECK_EQ(scale_variable(6, 0, 100, VarKind::MapTravel, Pace::Instant), 1);
    CHECK_EQ(scale_variable(100, 0, 1000, VarKind::Fade, Pace::Fast), 50);
    CHECK_EQ(scale_variable(100, 0, 1000, VarKind::Fade, Pace::Instant), 1);
    CHECK_EQ(scale_variable(3, 0, 100, VarKind::Fade, Pace::Fast), 1);
    CHECK_EQ(scale_variable(6, 5, 100, VarKind::EnemyWait, Pace::Fast), 5);
}

NXTEST(variable_bin_patch_leaves_other_records) {
    const auto enemy = std::string(kAiWaitStart);
    const auto fade = std::string(kFadeScale);
    const auto travel = std::string(kCursorTravel);
    const auto camera = std::string(kEnemyCamera);
    auto file = make_bin({
        {enemy.c_str(), 50, 0, 1000},
        {"transition_time", 500, 0, 5000},
        {fade.c_str(), 100, 1, 1000},
        {travel.c_str(), 6, 1, 60},
        {camera.c_str(), 40, 0, 1000},
        {"AI_prefix_only", 50, 0, 1000},
    });
    VarRequest req;
    req.enemy = Pace::Fast;
    req.fades = Pace::Instant;
    req.travel = Pace::Fast;
    const PatchResult r = patch_variable_bin(file.data(), file.size(), req);
    CHECK(r.parsed);
    CHECK(r.changed);
    CHECK_EQ(r.patched, 4);
    CHECK_EQ(value_at(file, 0), 25);
    CHECK_EQ(value_at(file, 1), 500);
    CHECK_EQ(value_at(file, 2), 1);
    CHECK_EQ(value_at(file, 3), 4);
    CHECK_EQ(value_at(file, 4), 20);
    CHECK_EQ(value_at(file, 5), 50);
}

NXTEST(variable_bin_rejects_a_short_file) {
    uint8_t tiny[8] = {};
    VarRequest req;
    req.enemy = Pace::Fast;
    const PatchResult r = patch_variable_bin(tiny, sizeof tiny, req);
    CHECK(!r.parsed);
    CHECK(!r.changed);
    uint8_t none[4] = {};
    CHECK(!patch_variable_bin(none, sizeof none, req).parsed);
    CHECK(!patch_variable_bin(tiny, sizeof tiny, {}).parsed);
}

NXTEST(variable_paths) {
    CHECK(path_is_variable_bin("/gamedata/variable.bin"));
    CHECK(path_is_variable_bin("/romfs/gamedata/variable_p0.bin"));
    CHECK(path_is_variable_bin("/gamedata/variable_p1.bin"));
    CHECK(!path_is_variable_bin("/gamedata/person.bin"));
    CHECK(!path_is_variable_bin("/other/variable.bin"));
    CHECK(!path_is_variable_bin(nullptr));
}

NXTEST(clock_multiplier_and_step) {
    ClockInput in;
    CHECK(near(clock_multiplier(in), 1.f));
    in.speed = 2.f;
    CHECK(near(clock_multiplier(in), 2.f));
    in.speed = 9.f;
    CHECK(near(clock_multiplier(in), 4.f));
    in.speed = 2.f;
    in.turbo = true;
    in.turbo_scale = 3.f;
    in.turbo_held = true;
    CHECK(near(clock_multiplier(in), 6.f));
    in.skip = true;
    in.skip_scale = 8.f;
    in.skip_held = true;
    CHECK(near(clock_multiplier(in), 8.f));
    CHECK(near(combined_skip_scale(Pace::Fast, Pace::Off, 0.f), 3.f));
    CHECK(near(combined_skip_scale(Pace::Fast, Pace::Instant, 0.f), 8.f));
    CHECK(near(combined_skip_scale(Pace::Off, Pace::Off, 5.f), 5.f));
    CHECK(skip_armed(Pace::Off, Pace::Fast));
    CHECK(!skip_armed(Pace::Off, Pace::Off));
    CHECK(near(apply_clock_step(1.f, 1.f, 1.f), 1.f));
    CHECK(near(apply_clock_step(1.f, 1.f, 3.f), 3.f));
    CHECK(near(apply_clock_step(1.f, 1.f, 8.f), 8.f));
    CHECK(near(apply_clock_step(10.f, 1.f, 8.f), 10.f));
    CHECK(near(apply_clock_step(2.f, 2.f, 3.f), 6.f));
}

NXTEST(text_letters_keep_a_manual_skip) {
    CHECK_EQ(text_letters(Pace::Off, 3), 3u);
    CHECK_EQ(text_letters(Pace::Fast, 3), 9u);
    CHECK_EQ(text_letters(Pace::Instant, 3), 32u);
    CHECK_EQ(text_letters(Pace::Instant, 80), 80u);
    CHECK_EQ(text_letters(Pace::Fast, 1), 1u);
}

NXTEST(cursor_step_and_world_move) {
    CHECK(near(scale_cursor_step(1.f, 1.f), 1.f));
    CHECK(near(scale_cursor_step(1.f, 2.f), 2.f));
    CHECK(near(scale_cursor_step(1.f, 4.f), 4.f));
    CHECK(near(scale_cursor_step(3.f, 4.f), 8.f));
    CHECK(near(scale_cursor_step(8.f, 4.f), 8.f));
    CHECK(near(scale_cursor_step(1.f, 0.5f), 1.f));
    float pos[4] = {10.f, 3.f, 4.f, 0.f};
    float px = 0, pz = 0;
    bool have = false;
    CHECK(!scale_xz_from_prev(pos, &px, &pz, &have, 2.f));
    CHECK(have);
    CHECK(near(pos[0], 10.f));
    pos[0] = 12.f;
    pos[2] = 4.f;
    CHECK(scale_xz_from_prev(pos, &px, &pz, &have, 2.f));
    CHECK(near(pos[0], 14.f));
    CHECK(near(pos[1], 3.f));
    CHECK(near(pos[2], 4.f));
    pos[0] = 1000.f;
    CHECK(!scale_xz_from_prev(pos, &px, &pz, &have, 2.f));
    CHECK(near(pos[0], 1000.f));
    CHECK(near(cell_centre(0), 2.5f));
}

NXTEST(cursor_undo_ring) {
    CellRing ring;
    int32_t x = 0, z = 0;
    CHECK(!ring.undo(&x, &z));
    ring.note(0, 0);
    ring.note(0, 0);
    CHECK(!ring.undo(&x, &z));
    ring.note(1, 0);
    ring.note(2, 4);
    CHECK(ring.undo(&x, &z));
    CHECK_EQ(x, 1);
    CHECK_EQ(z, 0);
    CHECK(ring.undo(&x, &z));
    CHECK_EQ(x, 0);
    CHECK_EQ(z, 0);
    CHECK(!ring.undo(&x, &z));
    ring.note(0, 0);
    CHECK(!ring.undo(&x, &z));
    ring.note(9, 9);
    CHECK(ring.undo(&x, &z));
    CHECK_EQ(x, 0);
    CHECK_EQ(z, 0);
    ring.clear();
    for (int i = 0; i < 40; ++i) ring.note(i, i + 1);
    CHECK_EQ(ring.n, CellRing::kCap);
    CHECK(ring.undo(&x, &z));
    CHECK_EQ(x, 38);
    CHECK_EQ(z, 39);
    ring.note(10000, 0);
    CHECK_EQ(ring.n, CellRing::kCap - 1);
}

NXTEST(hotkey_names) {
    bool known = false;
    CHECK(parse_hotkey("F3", &known) == Hotkey::F3);
    CHECK(known);
    CHECK(parse_hotkey("left shift", &known) == Hotkey::LeftShift);
    CHECK(parse_hotkey("none", &known) == Hotkey::None);
    CHECK(known);
    CHECK(parse_hotkey("", &known) == Hotkey::None);
    CHECK(parse_hotkey("not-a-key", &known) == Hotkey::None);
    CHECK(!known);
    CHECK(parse_hotkey("Keypad 8", &known) == Hotkey::Kp8);
    CHECK(known);
}
