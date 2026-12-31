// SPDX-License-Identifier: GPL-3.0-or-later
// Danger zone and live combat forecast (wave 2, stream 2). Pure logic: no Windows, no ImGui, no guest hooks.
// The host (fefw_tactics.cpp) reads guest memory and game tables, then asks these functions for tiles and forecast numbers.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace nxrt::games::fefw::tactics {

constexpr int kMapMax = 64;          // generous bound; Fortune maps seen so far are 32 x 32
constexpr int kMaxUnits = 256;
constexpr int kDefaultAtkMin = 1;
constexpr int kDefaultAtkMax = 2;    // Item.bin weapon range is not a confirmed field; the host uses this unless fefw.ini sets it

enum class Force : uint8_t { Player = 0, Enemy = 1, Ally = 2, Neutral = 3, Other = 255 };

struct Unit {
    int index = -1;
    int x = -1, z = -1;     // map cell; -1 = not on the map
    int move = 0;           // tiles this unit can walk
    int atk_min = kDefaultAtkMin;
    int atk_max = kDefaultAtkMax;
    Force force = Force::Other;
    bool on_map() const { return x >= 0 && z >= 0; }
};

struct Tile {
    int x = 0, z = 0;
    int threat = 0;         // how many enemies can attack this tile next turn
};

// Job.bin: base stats are 11 s16 from +288; movement is the 11th, at +308 (owner gameplay.py JOB_MOVE).
// Person.bin: growth is 11 s16 at +540 (HP Str Mag Dex Spd Lck Def Res Cha sight move); personal move is +560.
// Person +56 is the job pointer (JID_ string, or a job record whose first pointer is).
constexpr int kJobMoveOff = 308;
constexpr int kPersonGrowthOff = 540;
constexpr int kPersonMoveOff = 560;
constexpr int kPersonJobOff = 56;
constexpr int kFebinPayload = 0x20;

struct Febin {
    const uint8_t* file = nullptr;
    size_t size = 0;
    const uint8_t* b = nullptr;   // payload at +0x20
    size_t bsz = 0;
    uint32_t dsz = 0, np = 0, nl = 0;
    bool ok = false;
};

Febin open_febin(const uint8_t* file, size_t size);

struct Label {
    std::string name;
    uint32_t off = 0;
};
bool read_labels(const Febin& bin, std::vector<Label>* out);

// Movement for one class or person record. Returns -1 when the field is missing or outside 0..20.
int job_move(const Febin& job, uint32_t rec_off);
int person_move(const Febin& person, uint32_t rec_off);
// Combined move: class move, plus a personal bonus when that bonus is 0..3; otherwise the larger of the two.
int combined_move(int class_move, int personal_move);

// Danger zone: every tile an enemy can stand on after moving, then every tile those stances can attack.
// Movement is Manhattan distance (terrain costs are not a confirmed live table). Enemies cannot walk through other
// enemies; they may walk through player / ally / neutral tiles but cannot end on an occupied tile. A unit can always
// attack from the tile it starts on. `focus` < 0 uses every enemy; otherwise only that unit index.
std::vector<Tile> danger_tiles(const std::vector<Unit>& units, int map_w, int map_h, int focus_index);

// Occupancy: 0 empty, 1 enemy, 2 other combatant.
void fill_occupancy(const std::vector<Unit>& units, int map_w, int map_h, std::vector<uint8_t>* occ);

// ---- live forecast text -------------------------------------------------------------------------------------------
struct Forecast {
    bool have = false;
    int hit = -1;       // 0..100 displayed hit
    int damage = -1;
    int crit = -1;
    int mt = -1;
    std::string raw;    // joined lines the parser saw, for the panel when a field is missing
};

// Pull Hit / Mt / Crit / damage out of forecast TextBox strings (English and Japanese labels, or bare 0..100 next to Hit).
Forecast parse_forecast_lines(const std::vector<std::string>& lines);

// UTF-16 LE or UTF-8 bytes to a short ASCII-ish string. Empty when the bytes are not a short display string.
std::string decode_display(const uint8_t* p, size_t n, int chars);

// Battle-map cell <-> world (fefw_mapmouse.cpp / Cursor::Impl::Tick): cells of 5 world units.
int cell_of(float world);
float cell_centre(int cell);

// 0xa7f080: world point through column-major view and projection, to 1920 x 1080 UI units (y down). False behind the camera.
bool project_ui(const float view[16], const float proj[16], const float world[3], float* sx, float* sy);

}  // namespace nxrt::games::fefw::tactics
