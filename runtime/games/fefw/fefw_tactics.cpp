// SPDX-License-Identifier: GPL-3.0-or-later
// Danger zone overlay and live combat forecast ([tactics] in fefw.ini). Both stay off until their keys are set.
//
// Confirmed sources, never guessed:
//   Unit table (owner DEEPSEEK-HANDOFF, co-op verified in game): [[main+0x220a350]+0x38] unordered_map,
//     list head +0x87ce0, node {next, hash, key u8 @+0x10, Unit* @+0x18}. Unit +0x1b8 force object (id u8 at +0x10:
//     0 player, 1 enemy, 2/3 ally/neutral), +0x248/+0x249 map x/z (s8, -1 = not on the map), +0x188 person data
//     (PID string at person+0x8). Phase: [main+0x220a338]+0x18 (u8, -1 = no map).
//   Map cursor: game::map::Cursor::Impl::Tick 0x735020 (main.sites entryhook), cells at +0x08 / +0x0c; also
//     [[main+0x220d190]+0x30] x at +8, z at +0xc.
//   Camera: inline site 0xa7f148 in world-to-screen 0xa7f080 (x1 view, x2 projection), same as fefw_mapmouse.cpp.
//   Terrain height: [[0x220a328]+0xf010], 32 x 32 cells of 0x14 bytes (fefw_mapmouse.cpp).
//   Forecast screen: nn::ui2d panes AttackTurn_Arrow, or Player_Face with Target_Face (fefw_menumouse.cpp), from
//     Picture::Calculate / Window::Calculate sites 0x595784 / 0x5af0b8. Displayed numbers: nn::ui2d::TextBox
//     vtables 0x1fc9990 / 0x213d4f8, display-string buffer [TextBox+0x148], character count at buffer+0x98
//     (fefw_twprobe.cpp, api_cmd_work.cpp).
//   Movement: Job.bin s16 at +308, Person.bin personal move at +560 (owner gameplay.py / DEEPSEEK-HANDOFF).
// Weapon min/max range is not a confirmed Item.bin field: [tactics] attack_min / attack_max (defaults 1 and 2).
// Terrain move costs are not a confirmed live table: the zone uses Manhattan steps.
#include "fefw_game.h"
#include "tactics/logic.h"

#include <windows.h>

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <imgui.h>

#include "nxrt/config.h"
#include "nxrt/features.h"
#include "nxrt/hooks.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/overlay.h"
#include "nxrt/services.h"

namespace nxrt::games::fefw {
namespace {

constexpr const char* kTag = "fefw.tactics";

// Documented guest offsets, main-relative.
constexpr uint64_t kUnitMgrPtr = 0x220a350;
constexpr uint64_t kPhasePtr = 0x220a338;
constexpr uint64_t kCursorOwner = 0x220d190;
constexpr uint64_t kTerrainOwner = 0x220a328;
constexpr uint64_t kTerrainHeights = 0xf010;
constexpr uint64_t kCursorTick = 0x735020;
constexpr uint64_t kWorldToScreenSite = 0xa7f148;
constexpr uint64_t kPictureCalc = 0x595784;
constexpr uint64_t kWindowCalc = 0x5af0b8;
constexpr uint64_t kTextBoxVt = 0x1fc9990;
constexpr uint64_t kTextBoxExVt = 0x213d4f8;
constexpr uint64_t kUnitMapOff = 0x38;
constexpr uint64_t kUnitListHead = 0x87ce0;
constexpr uint64_t kUnitPerson = 0x188;
constexpr uint64_t kUnitForce = 0x1b8;
constexpr uint64_t kUnitX = 0x248;
constexpr uint64_t kUnitZ = 0x249;
constexpr int kTerrainCells = 32;
constexpr size_t kTerrainBytes = kTerrainCells * kTerrainCells * 0x14;

namespace tac = tactics;

struct Camera {
    float view[16] = {};
    float proj[16] = {};
    uint32_t calls = 0;
    bool have = false;
};

struct PaneName {
    char name[25] = {};
};

struct State {
    uint64_t base = 0;
    bool installed = false;
    bool danger = false;
    bool live_forecast = false;
    bool single = false;
    int atk_min = tac::kDefaultAtkMin;
    int atk_max = tac::kDefaultAtkMax;
    int danger_key = 0;
    int focus_key = 0;
    int single_key = 0;
    bool danger_was = false, focus_was = false, single_was = false;
    int focus_index = -1;
    gfx::Overlay* overlay = nullptr;
    std::mutex mu;
    Camera cam;
    std::vector<PaneName> panes;
    uint64_t cursor_obj = 0;
    int cursor_x = -1, cursor_z = -1;
    std::vector<uint64_t> textboxes;
    uint64_t textbox_scan_frame = 0;
    uint64_t frames = 0;
    tac::Forecast forecast;
    std::vector<tac::Unit> units;
    std::vector<tac::Tile> tiles;
    int phase = -1;
    std::string status;
};

State& st() {
    static State s;
    return s;
}

bool rd(uint64_t addr, void* out, size_t n) {
    if (!addr || !mem::is_mapped(addr, n)) return false;
    std::memcpy(out, reinterpret_cast<const void*>(addr), n);
    return true;
}
bool rd64(uint64_t addr, uint64_t* out) { return rd(addr, out, 8); }
bool rd32(uint64_t addr, uint32_t* out) { return rd(addr, out, 4); }

int scancode_of(const char* key, const char* def) {
    const std::string name = config_get_str("tactics", key, def);
    if (name.empty() || name == "none" || name == "None") return 0;
    const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
    if (sc == SDL_SCANCODE_UNKNOWN) {
        NXLOG_W(kTag, "unknown [tactics] %s '%s': using %s", key, name.c_str(), def);
        return static_cast<int>(SDL_GetScancodeFromName(def));
    }
    return static_cast<int>(sc);
}

int vk_of_scancode(int sc) {
    switch (static_cast<SDL_Scancode>(sc)) {
        case SDL_SCANCODE_F1: return VK_F1;
        case SDL_SCANCODE_F2: return VK_F2;
        case SDL_SCANCODE_F3: return VK_F3;
        case SDL_SCANCODE_F4: return VK_F4;
        case SDL_SCANCODE_F5: return VK_F5;
        case SDL_SCANCODE_F6: return VK_F6;
        case SDL_SCANCODE_F7: return VK_F7;
        case SDL_SCANCODE_F8: return VK_F8;
        case SDL_SCANCODE_F9: return VK_F9;
        case SDL_SCANCODE_F10: return VK_F10;
        case SDL_SCANCODE_F11: return VK_F11;
        case SDL_SCANCODE_F12: return VK_F12;
        case SDL_SCANCODE_GRAVE: return VK_OEM_3;
        case SDL_SCANCODE_MINUS: return VK_OEM_MINUS;
        case SDL_SCANCODE_EQUALS: return VK_OEM_PLUS;
        case SDL_SCANCODE_PAUSE: return VK_PAUSE;
        case SDL_SCANCODE_SCROLLLOCK: return VK_SCROLL;
        case SDL_SCANCODE_INSERT: return VK_INSERT;
        case SDL_SCANCODE_HOME: return VK_HOME;
        case SDL_SCANCODE_END: return VK_END;
        case SDL_SCANCODE_DELETE: return VK_DELETE;
        case SDL_SCANCODE_PAGEUP: return VK_PRIOR;
        case SDL_SCANCODE_PAGEDOWN: return VK_NEXT;
        default:
            if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 'A' + (sc - SDL_SCANCODE_A);
            return 0;
    }
}

bool key_edge(int sc, bool* was) {
    const int vk = vk_of_scancode(sc);
    if (!vk) {
        *was = false;
        return false;
    }
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !*was;
    *was = down;
    return edge;
}

void read_cfg() {
    State& s = st();
    s.danger = config_get_bool("tactics", "danger_zone", false);
    s.live_forecast = config_get_bool("tactics", "live_forecast", false);
    s.single = config_get_bool("tactics", "single_enemy", false);
    s.atk_min = static_cast<int>(std::clamp<int64_t>(config_get_int("tactics", "attack_min", tac::kDefaultAtkMin), 0, 10));
    s.atk_max = static_cast<int>(std::clamp<int64_t>(config_get_int("tactics", "attack_max", tac::kDefaultAtkMax), 0, 10));
    if (s.atk_max < s.atk_min) s.atk_max = s.atk_min;
    s.danger_key = scancode_of("danger_key", "Pause");
    s.focus_key = scancode_of("focus_key", "Grave");
    s.single_key = scancode_of("single_key", "none");
}

void on_cursor_tick(::Ctx* c, uint64_t, void*) {
    State& s = st();
    const uint64_t cur = c->x[0];
    s.cursor_obj = cur;
    if (!mem::is_mapped(cur, 0x10)) return;
    int32_t cell[2] = {};
    std::memcpy(cell, reinterpret_cast<const void*>(cur + 0x08), 8);
    s.cursor_x = cell[0];
    s.cursor_z = cell[1];
}

void on_world_to_screen(::Ctx* c, uint64_t, void*) {
    const uint64_t v = c->x[1], p = c->x[2];
    if (!mem::is_mapped(v, 64) || !mem::is_mapped(p, 64)) return;
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    std::memcpy(s.cam.view, reinterpret_cast<const void*>(v), 64);
    std::memcpy(s.cam.proj, reinterpret_cast<const void*>(p), 64);
    s.cam.calls++;
    s.cam.have = true;
}

void note_pane(uint64_t pane) {
    if (!mem::is_mapped(pane, 0xd0)) return;
    PaneName e;
    std::memcpy(e.name, reinterpret_cast<const void*>(pane + 0xb0), 24);
    e.name[24] = 0;
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.panes.size() < 4096) s.panes.push_back(e);
}

void hook_picture(::Ctx* c, uint64_t, void*) { note_pane(c->x[19]); }
void hook_window(::Ctx* c, uint64_t, void*) { note_pane(c->x[20]); }

bool forecast_panes(const std::vector<PaneName>& panes) {
    bool arrow = false, player = false, target = false;
    for (const PaneName& p : panes) {
        if (std::strcmp(p.name, "AttackTurn_Arrow") == 0) arrow = true;
        if (std::strcmp(p.name, "Player_Face") == 0) player = true;
        if (std::strcmp(p.name, "Target_Face") == 0) target = true;
    }
    return arrow || (player && target);
}

uint64_t terrain_heights(uint64_t base) {
    uint64_t owner = 0, h = 0;
    if (!rd64(base + kTerrainOwner, &owner) || !owner) return 0;
    if (!rd64(owner + kTerrainHeights, &h) || !h) return 0;
    return mem::is_mapped(h, kTerrainBytes) ? h : 0;
}

float terrain_height(uint64_t heights, float x, float z) {
    if (!heights) return 0.f;
    const int cx = std::clamp(static_cast<int>(std::floor(x / 5.0f)), 0, kTerrainCells - 1);
    const int cz = std::clamp(static_cast<int>(std::floor(z / 5.0f)), 0, kTerrainCells - 1);
    float rec[5];
    std::memcpy(rec, reinterpret_cast<const void*>(heights + static_cast<uint64_t>(cz * kTerrainCells + cx) * 0x14), sizeof rec);
    return rec[4];   // centre height of the cell
}

bool load_romfs(const char* a, const char* b, std::vector<uint8_t>* out) {
    if (services::romfs_read_file(a, *out) && !out->empty()) return true;
    return b && services::romfs_read_file(b, *out) && !out->empty();
}

struct Tables {
    std::vector<uint8_t> person, job;
    tac::Febin person_bin, job_bin;
    std::vector<tac::Label> person_labels, job_labels;
    bool ready = false;
};

Tables& tables() {
    static Tables t;
    return t;
}

void ensure_tables() {
    Tables& t = tables();
    if (t.ready) return;
    t.ready = true;
    load_romfs("GameData/Person.bin", "GameData/Person_P0.bin", &t.person);
    load_romfs("GameData/Job.bin", "GameData/Job_P0.bin", &t.job);
    t.person_bin = tac::open_febin(t.person.data(), t.person.size());
    t.job_bin = tac::open_febin(t.job.data(), t.job.size());
    if (t.person_bin.ok) tac::read_labels(t.person_bin, &t.person_labels);
    if (t.job_bin.ok) tac::read_labels(t.job_bin, &t.job_labels);
}

const tac::Label* find_label(const std::vector<tac::Label>& labels, const std::string& name) {
    for (const tac::Label& L : labels)
        if (L.name == name) return &L;
    return nullptr;
}

int move_for_person(uint64_t person) {
    ensure_tables();
    Tables& t = tables();
    if (!person || !mem::is_mapped(person, 0x240)) return 4;
    uint64_t pid_ptr = 0, job_ptr = 0;
    rd64(person + 0x8, &pid_ptr);
    rd64(person + tac::kPersonJobOff, &job_ptr);
    std::string pid, jid;
    if (pid_ptr && mem::is_mapped(pid_ptr, 4)) {
        char buf[80] = {};
        rd(pid_ptr, buf, sizeof buf - 1);
        pid = buf;
    }
    int personal = -1, class_move = -1;
    if (!pid.empty()) {
        const std::string key = pid.rfind("PID_", 0) == 0 ? pid : ("PID_" + pid);
        if (const tac::Label* L = find_label(t.person_labels, key)) personal = tac::person_move(t.person_bin, L->off);
        else if (const tac::Label* L2 = find_label(t.person_labels, pid)) personal = tac::person_move(t.person_bin, L2->off);
    }
    if (job_ptr && mem::is_mapped(job_ptr, 8)) {
        uint64_t maybe_jid = 0;
        rd64(job_ptr, &maybe_jid);
        const uint64_t str = (maybe_jid && mem::is_mapped(maybe_jid, 4)) ? maybe_jid : job_ptr;
        if (mem::is_mapped(str, 4)) {
            char buf[80] = {};
            rd(str, buf, sizeof buf - 1);
            jid = buf;
        }
        if (jid.rfind("JID_", 0) == 0) {
            if (const tac::Label* L = find_label(t.job_labels, jid)) class_move = tac::job_move(t.job_bin, L->off);
        }
    }
    const int mv = tac::combined_move(class_move, personal);
    return mv > 0 ? mv : 4;
}

int read_phase(uint64_t base) {
    uint64_t obj = 0;
    if (!rd64(base + kPhasePtr, &obj) || !obj) return -1;
    uint8_t phase = 0xff;
    if (!rd(obj + 0x18, &phase, 1)) return -1;
    return static_cast<int>(static_cast<int8_t>(phase));
}

void read_cursor_fallback(uint64_t base, int* x, int* z) {
    uint64_t owner = 0, cur = 0;
    if (!rd64(base + kCursorOwner, &owner) || !owner) return;
    if (!rd64(owner + 0x30, &cur) || !cur) return;
    int32_t cx = 0, cz = 0;
    if (!rd(cur + 8, &cx, 4) || !rd(cur + 0xc, &cz, 4)) return;
    *x = cx;
    *z = cz;
}

std::vector<tac::Unit> read_units(uint64_t base, int atk_min, int atk_max) {
    std::vector<tac::Unit> out;
    uint64_t mgr = 0;
    if (!rd64(base + kUnitMgrPtr, &mgr) || !mgr) return out;
    uint64_t node = 0;
    // List head +0x87ce0 is on the manager (units live inline there). If that pointer is not a node, try the map at +0x38.
    if (!rd64(mgr + kUnitListHead, &node) || !node || !mem::is_mapped(node, 0x20)) {
        uint64_t map = 0;
        if (rd64(mgr + kUnitMapOff, &map) && map) rd64(map + kUnitListHead, &node);
    }
    if (!node) return out;
    for (int n = 0; n < tac::kMaxUnits && node; ++n) {
        if (!mem::is_mapped(node, 0x20)) break;
        uint64_t next = 0, unit = 0;
        uint8_t key = 0;
        rd64(node, &next);
        rd(node + 0x10, &key, 1);
        rd64(node + 0x18, &unit);
        node = next;
        if (!unit || !mem::is_mapped(unit, 0x250)) continue;
        tac::Unit u;
        u.index = key;
        int8_t x = -1, z = -1;
        rd(unit + kUnitX, &x, 1);
        rd(unit + kUnitZ, &z, 1);
        u.x = x;
        u.z = z;
        uint64_t force = 0, person = 0;
        rd64(unit + kUnitForce, &force);
        rd64(unit + kUnitPerson, &person);
        uint8_t fid = 255;
        if (force && rd(force + 0x10, &fid, 1)) {
            if (fid <= 3) u.force = static_cast<tac::Force>(fid);
        }
        u.move = move_for_person(person);
        u.atk_min = atk_min;
        u.atk_max = atk_max;
        out.push_back(u);
        if (next == mgr + kUnitListHead) break;
    }
    return out;
}

std::string read_textbox_string(uint64_t tb) {
    uint64_t buf = 0;
    if (!rd64(tb + 0x148, &buf) || !buf || !mem::is_mapped(buf, 0xa0)) return {};
    uint32_t count32 = 0;
    rd32(buf + 0x98, &count32);
    int chars = static_cast<int>(count32);
    if (chars <= 0 || chars > 64) {
        uint16_t count16 = 0;
        rd(buf + 0x98, &count16, 2);
        chars = count16;
    }
    if (chars <= 0 || chars > 64) return {};
    // The character bytes themselves are not a confirmed field. Walk the buffer's first pointers, then the bytes after a
    // small header, and keep the first short display string.
    for (uint64_t off = 0; off + 8 <= 0x90; off += 8) {
        uint64_t ptr = 0;
        if (!rd64(buf + off, &ptr) || !ptr) continue;
        const size_t need = static_cast<size_t>(chars) * 2;
        if (!mem::is_mapped(ptr, need) && !mem::is_mapped(ptr, static_cast<size_t>(chars))) continue;
        uint8_t tmp[128] = {};
        const size_t n = mem::is_mapped(ptr, need) ? need : static_cast<size_t>(chars);
        if (!rd(ptr, tmp, n)) continue;
        const std::string s = tac::decode_display(tmp, n, chars);
        if (!s.empty()) return s;
    }
    return {};
}

void scan_textboxes(uint64_t base) {
    State& s = st();
    s.textboxes.clear();
    const uint64_t want0 = base + kTextBoxVt;
    const uint64_t want1 = base + kTextBoxExVt;
    uint64_t addr = mem::kHeapBase;
    const uint64_t end = mem::kHeapBase + mem::kHeapMax;
    MEMORY_BASIC_INFORMATION mbi{};
    size_t found = 0;
    while (addr < end && found < 512) {
        if (!VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof mbi)) break;
        const uint64_t rb = reinterpret_cast<uint64_t>(mbi.BaseAddress);
        const uint64_t re = rb + mbi.RegionSize;
        const DWORD prot = mbi.Protect;
        const bool readable = (prot & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) &&
                              !(prot & PAGE_GUARD);
        if (mbi.State == MEM_COMMIT && readable && mbi.RegionSize >= 8) {
            const uint64_t* p = reinterpret_cast<const uint64_t*>(rb);
            const size_t n = mbi.RegionSize / 8;
            for (size_t i = 0; i < n && found < 512; ++i) {
                if (p[i] == want0 || p[i] == want1) {
                    s.textboxes.push_back(rb + i * 8);
                    ++found;
                }
            }
        }
        addr = re > addr ? re : addr + 0x1000;
    }
}

void refresh_forecast() {
    State& s = st();
    std::vector<std::string> lines;
    for (uint64_t tb : s.textboxes) {
        const std::string line = read_textbox_string(tb);
        if (!line.empty()) lines.push_back(line);
    }
    s.forecast = tac::parse_forecast_lines(lines);
    if (s.forecast.hit >= 0) experiment_note_forecast(s.forecast.hit);
}

int enemy_under_cursor(const std::vector<tac::Unit>& units, int cx, int cz) {
    for (const tac::Unit& u : units)
        if (u.force == tac::Force::Enemy && u.x == cx && u.z == cz) return u.index;
    return -1;
}

int next_enemy(const std::vector<tac::Unit>& units, int cur) {
    std::vector<int> ids;
    for (const tac::Unit& u : units)
        if (u.force == tac::Force::Enemy && u.on_map()) ids.push_back(u.index);
    if (ids.empty()) return -1;
    std::sort(ids.begin(), ids.end());
    for (int id : ids)
        if (id > cur) return id;
    return ids.front();
}

void draw_panel(float x, float y, const std::string& text) {
    if (text.empty()) return;
    ImFont* font = ImGui::GetFont();
    if (!font) return;
    const float size = ImGui::GetFontSize();
    const float wrap = 420.f;
    const ImVec2 sz = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + sz.x + 16.f, y + sz.y + 12.f), IM_COL32(8, 10, 16, 180), 4.f);
    dl->AddText(font, size, ImVec2(x + 8.f, y + 6.f), IM_COL32(236, 232, 220, 240), text.c_str(), nullptr, wrap);
}

void draw_zone() {
    State& s = st();
    Camera cam;
    std::vector<tac::Tile> tiles;
    uint64_t base = 0;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        cam = s.cam;
        tiles = s.tiles;
        base = s.base;
    }
    if (!cam.have || tiles.empty() || !base) return;
    const uint64_t heights = terrain_heights(base);
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const float sx = display.x / 1920.f;
    const float sy = display.y / 1080.f;
    for (const tac::Tile& t : tiles) {
        const float wx = tac::cell_centre(t.x);
        const float wz = tac::cell_centre(t.z);
        const float wy = terrain_height(heights, wx, wz);
        const float corners[4][3] = {{wx - 2.5f, wy, wz - 2.5f}, {wx + 2.5f, wy, wz - 2.5f}, {wx + 2.5f, wy, wz + 2.5f}, {wx - 2.5f, wy, wz + 2.5f}};
        ImVec2 p[4];
        bool ok = true;
        for (int i = 0; i < 4; ++i) {
            float ux = 0, uy = 0;
            if (!tac::project_ui(cam.view, cam.proj, corners[i], &ux, &uy)) {
                ok = false;
                break;
            }
            p[i] = ImVec2(ux * sx, uy * sy);
        }
        if (!ok) continue;
        const int a = std::min(140, 50 + t.threat * 25);
        dl->AddConvexPolyFilled(p, 4, IM_COL32(200, 40, 40, a));
        dl->AddPolyline(p, 4, IM_COL32(255, 80, 60, 180), ImDrawFlags_Closed, 1.5f);
    }
}

void tactics_hud() {
    State& s = st();
    if (s.danger) draw_zone();
    std::string panel;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.live_forecast) {
            panel = "Live forecast";
            if (s.forecast.have) {
                if (s.forecast.hit >= 0) panel += "\nHit " + std::to_string(s.forecast.hit);
                if (s.forecast.damage >= 0) panel += "\nDamage " + std::to_string(s.forecast.damage);
                if (s.forecast.crit >= 0) panel += "\nCrit " + std::to_string(s.forecast.crit);
                if (s.forecast.mt >= 0) panel += "\nMt " + std::to_string(s.forecast.mt);
            } else if (forecast_panes(s.panes)) {
                panel += "\n(forecast is up; displayed numbers were not read)";
            } else {
                panel += "\n(open a combat forecast)";
            }
        }
        if (s.danger) {
            if (!panel.empty()) panel += "\n";
            panel += s.single ? "Danger zone  one enemy" : "Danger zone  all enemies";
            panel += "\n" + std::to_string(s.tiles.size()) + " tiles";
            if (s.phase < 0) panel += "\n(no battle map)";
            if (!s.status.empty()) panel += "\n" + s.status;
        }
    }
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    draw_panel(display.x - 280.f, 48.f, panel);
    experiment_draw_hud();
}

void rebind_hud() {
    State& s = st();
    if (!s.overlay) return;
    // Keep the experiment console key as the overlay HUD hotkey when that console is on: the overlay has one HUD key.
    if (s.danger || s.live_forecast) s.overlay->set_hud(&tactics_hud, true, experiment_hud_hotkey());
    else if (!experiment_wants_hud()) s.overlay->set_hud(nullptr, false, 0);
    else experiment_bind_overlay(s.overlay);
}

void on_danger_change(bool on, void*) {
    st().danger = on;
    rebind_hud();
}
void on_forecast_change(bool on, void*) {
    st().live_forecast = on;
    rebind_hud();
}
void on_single_change(bool on, void*) { st().single = on; }

}  // namespace

void tactics_install(uint64_t base) {
    State& s = st();
    if (s.installed) return;
    s.installed = true;
    s.base = base;
    read_cfg();
    {
        nxrt::features::Desc d;
        d.id = "tactics_danger_zone";
        d.name = "Danger zone";
        d.description = "Tint tiles enemies can reach and attack next turn. Pause toggles it.";
        d.section = "tactics";
        d.key = "danger_zone";
        d.on_change = &on_danger_change;
        d.apply = nxrt::features::Apply::Live;
        nxrt::features::add(d);
    }
    {
        nxrt::features::Desc d;
        d.id = "tactics_live_forecast";
        d.name = "Live combat forecast";
        d.description = "Read the open combat forecast and fill the hit-rate panel.";
        d.section = "tactics";
        d.key = "live_forecast";
        d.on_change = &on_forecast_change;
        d.apply = nxrt::features::Apply::Live;
        nxrt::features::add(d);
    }
    {
        nxrt::features::Desc d;
        d.id = "tactics_single_enemy";
        d.name = "Single enemy range";
        d.description = "Danger zone shows only the enemy under the cursor, or the focused enemy.";
        d.section = "tactics";
        d.key = "single_enemy";
        d.on_change = &on_single_change;
        d.apply = nxrt::features::Apply::Live;
        nxrt::features::add(d);
    }
    hook_add_entry(base + kCursorTick, &on_cursor_tick);
    hook_add_inline(base + kWorldToScreenSite, &on_world_to_screen);
    hook_add_inline(base + kPictureCalc, &hook_picture);
    hook_add_inline(base + kWindowCalc, &hook_window);
    NXLOG_I(kTag, "danger zone %s, live forecast %s, single enemy %s, attack %d-%d", s.danger ? "on" : "off",
            s.live_forecast ? "on" : "off", s.single ? "on" : "off", s.atk_min, s.atk_max);
}

void tactics_frame() {
    State& s = st();
    if (!s.installed) return;
    ++s.frames;
    // Menus, the save editor, the experiment console and the software keyboard own the keyboard while they are up.
    // Grave types a character there, so the tactics keys wait until that context closes.
    const bool keys_blocked = s.overlay && (s.overlay->blocks_game() || s.overlay->keyboard_open() || s.overlay->wants_keyboard());
    if (keys_blocked) {
        s.danger_was = s.focus_was = s.single_was = false;
    } else {
        if (key_edge(s.danger_key, &s.danger_was)) {
            std::string err;
            if (!nxrt::features::set_enabled("tactics_danger_zone", !s.danger, &err)) {
                s.danger = !s.danger;
                config_set("tactics", "danger_zone", s.danger ? "true" : "false");
                rebind_hud();
            }
        }
        if (key_edge(s.single_key, &s.single_was)) s.single = !s.single;
        if ((s.danger || s.single) && key_edge(s.focus_key, &s.focus_was)) s.focus_index = next_enemy(s.units, s.focus_index);
    }

    std::vector<PaneName> panes;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        panes.swap(s.panes);
    }

    s.phase = read_phase(s.base);
    if (s.cursor_x < 0) read_cursor_fallback(s.base, &s.cursor_x, &s.cursor_z);

    if (s.danger || s.single) {
        s.units = read_units(s.base, s.atk_min, s.atk_max);
        int focus = -1;
        if (s.single) {
            const int under = enemy_under_cursor(s.units, s.cursor_x, s.cursor_z);
            focus = under >= 0 ? under : s.focus_index;
            if (focus < 0) focus = next_enemy(s.units, -1);
            s.focus_index = focus;
        }
        int map_w = kTerrainCells, map_h = kTerrainCells;
        for (const tac::Unit& u : s.units) {
            if (u.x + 1 > map_w) map_w = std::min(tac::kMapMax, u.x + 1);
            if (u.z + 1 > map_h) map_h = std::min(tac::kMapMax, u.z + 1);
        }
        std::lock_guard<std::mutex> lk(s.mu);
        s.tiles = s.phase < 0 ? std::vector<tac::Tile>{} : tac::danger_tiles(s.units, map_w, map_h, s.single ? focus : -1);
        s.status = s.units.empty() ? "unit table not readable" : "";
    }

    if (s.live_forecast && forecast_panes(panes)) {
        if (s.textboxes.empty() || s.frames - s.textbox_scan_frame > 120) {
            scan_textboxes(s.base);
            s.textbox_scan_frame = s.frames;
        }
        std::lock_guard<std::mutex> lk(s.mu);
        s.panes = panes;
        refresh_forecast();
    } else if (s.live_forecast) {
        std::lock_guard<std::mutex> lk(s.mu);
        s.panes = panes;
        s.forecast = {};
    }
}

void tactics_bind_overlay(gfx::Overlay* overlay) {
    st().overlay = overlay;
    rebind_hud();
}

}  // namespace nxrt::games::fefw
