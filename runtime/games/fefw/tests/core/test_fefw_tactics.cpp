// SPDX-License-Identifier: GPL-3.0-or-later
// Danger-zone tiles, movement from Job/Person tables, forecast text, and map projection.
#include "tactics/logic.h"
#include "test_framework.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

NXTEST_GROUP(fefw_tactics)

namespace {

using namespace nxrt::games::fefw::tactics;

void w16(std::vector<uint8_t>& b, size_t at, int16_t v) { std::memcpy(b.data() + at, &v, 2); }
void w32(std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); }

// Minimal febin: one labelled record large enough for Job +308 and Person +560.
std::vector<uint8_t> make_one(const char* label, uint32_t rec_bytes) {
    const uint32_t name_len = static_cast<uint32_t>(std::strlen(label) + 1);
    const uint32_t dsz = rec_bytes;
    std::vector<uint8_t> file(0x20 + dsz + 8 + name_len, 0);   // payload, one label, the name
    w32(file, 0, static_cast<uint32_t>(file.size()));
    w32(file, 4, dsz);
    w32(file, 8, 0);    // np
    w32(file, 12, 1);   // nl
    w32(file, 0x20 + dsz, 0);            // record at 0
    w32(file, 0x20 + dsz + 4, dsz + 8);  // name after the label table
    std::memcpy(file.data() + 0x20 + dsz + 8, label, name_len);
    return file;
}

}  // namespace

NXTEST(job_and_person_move) {
    auto job = make_one("JID_Test", 320);
    w16(job, 0x20 + kJobMoveOff, 5);
    Febin jb = open_febin(job.data(), job.size());
    CHECK(jb.ok);
    std::vector<Label> labels;
    CHECK(read_labels(jb, &labels));
    CHECK(labels.size() == 1);
    CHECK(labels[0].name == "JID_Test");
    CHECK(job_move(jb, labels[0].off) == 5);

    auto person = make_one("PID_Test", 580);
    w16(person, 0x20 + kPersonMoveOff, 1);
    Febin pb = open_febin(person.data(), person.size());
    CHECK(person_move(pb, 0) == 1);
    CHECK(combined_move(5, 1) == 6);
    CHECK(combined_move(5, 0) == 5);
    CHECK(combined_move(4, 6) == 6);
    CHECK(job_move(jb, 0) == 5);
    w16(job, 0x20 + kJobMoveOff, 99);
    jb = open_febin(job.data(), job.size());
    CHECK(job_move(jb, 0) == -1);
}

NXTEST(danger_zone_manhattan) {
    Unit enemy;
    enemy.index = 3;
    enemy.x = 5;
    enemy.z = 5;
    enemy.move = 1;
    enemy.atk_min = 1;
    enemy.atk_max = 1;
    enemy.force = Force::Enemy;
    Unit player;
    player.index = 1;
    player.x = 5;
    player.z = 7;
    player.force = Force::Player;
    const auto tiles = danger_tiles({enemy, player}, 12, 12, -1);
    auto has = [&](int x, int z) {
        for (const Tile& t : tiles)
            if (t.x == x && t.z == z) return true;
        return false;
    };
    CHECK(has(5, 6));    // attack from start
    CHECK(has(5, 4));
    CHECK(has(6, 5));
    CHECK(!has(5, 8));   // move 1 + range 1 cannot reach z=8 from z=5
    CHECK(has(5, 7));    // player tile is in range after moving to 5,6
}

NXTEST(danger_zone_focus_and_block) {
    Unit a;
    a.index = 1;
    a.x = 2;
    a.z = 2;
    a.move = 0;
    a.atk_min = 1;
    a.atk_max = 1;
    a.force = Force::Enemy;
    Unit b = a;
    b.index = 2;
    b.x = 8;
    b.z = 8;
    const auto all = danger_tiles({a, b}, 12, 12, -1);
    const auto one = danger_tiles({a, b}, 12, 12, 1);
    CHECK(all.size() > one.size());
    bool saw_far = false, saw_near = false;
    for (const Tile& t : one) {
        if (t.x == 8 && t.z == 7) saw_far = true;
        if (t.x == 2 && t.z == 3) saw_near = true;
    }
    CHECK(saw_near);
    CHECK(!saw_far);

    Unit blocker = a;
    blocker.index = 9;
    blocker.x = 2;
    blocker.z = 3;
    a.move = 2;
    const auto blocked = danger_tiles({a, blocker}, 12, 12, 1);
    bool through = false;
    for (const Tile& t : blocked)
        if (t.x == 2 && t.z == 5) through = true;
    CHECK(!through);   // cannot walk through the other enemy to attack from 2,4 onto 2,5? 
    // start 2,2 range 1 hits 2,3 (blocker). move 2 cannot pass 2,3 so 2,4 is unreachable, 2,5 unreachable.
}

NXTEST(forecast_parse) {
    Forecast f = parse_forecast_lines({"Hit 72", "Mt 14", "Crit 8", "Dmg 11"});
    CHECK(f.have);
    CHECK(f.hit == 72);
    CHECK(f.mt == 14);
    CHECK(f.crit == 8);
    CHECK(f.damage == 11);

    Forecast jp = parse_forecast_lines({"命中 65", "必殺 3"});
    CHECK(jp.hit == 65);
    CHECK(jp.crit == 3);

    Forecast bare = parse_forecast_lines({"88", "12"});
    CHECK(bare.hit == 88);
    CHECK(bare.damage == 12);

    uint8_t utf16[] = {'7', 0, '2', 0};
    CHECK(decode_display(utf16, sizeof utf16, 2) == "72");
    uint8_t ascii[] = {'H', 'i', 't'};
    CHECK(decode_display(ascii, sizeof ascii, 3) == "Hit");
}

NXTEST(cell_and_project) {
    CHECK(cell_of(cell_centre(4)) == 4);
    CHECK(cell_of(cell_centre(0)) == 0);
    float view[16] = {};
    float proj[16] = {};
    // Identity view looking down -z: a point at (0,0,-10) projects with a simple perspective.
    view[0] = view[5] = view[10] = view[15] = 1.f;
    proj[0] = proj[5] = proj[10] = proj[15] = 1.f;
    float world[3] = {0.f, 0.f, -10.f};
    float sx = 0, sy = 0;
    CHECK(project_ui(view, proj, world, &sx, &sy));
    CHECK(sx > 959.f && sx < 961.f);
    CHECK(sy > 539.f && sy < 541.f);
    world[2] = 10.f;
    CHECK(!project_ui(view, proj, world, &sx, &sy));
}
