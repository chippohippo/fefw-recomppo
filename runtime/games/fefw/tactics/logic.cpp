// SPDX-License-Identifier: GPL-3.0-or-later
#include "tactics/logic.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <queue>
#include <sstream>
#include <tuple>
#include <utility>

namespace nxrt::games::fefw::tactics {
namespace {

uint32_t ru32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint64_t ru64(const uint8_t* p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}
int16_t rs16(const uint8_t* p) {
    int16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

bool cstr_at(const Febin& bin, uint64_t off, std::string* out) {
    if (!bin.ok || off >= bin.bsz) return false;
    const uint8_t* s = bin.b + off;
    const uint8_t* end = bin.b + bin.bsz;
    const uint8_t* z = static_cast<const uint8_t*>(std::memchr(s, 0, static_cast<size_t>(end - s)));
    if (!z || z == s) return false;
    if (static_cast<size_t>(z - s) > 240) return false;
    out->assign(reinterpret_cast<const char*>(s), static_cast<size_t>(z - s));
    return true;
}

int clamp_move(int v) {
    if (v < 0 || v > 20) return -1;
    return v;
}

std::string lower_ascii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

bool parse_int_token(const std::string& s, int* out) {
    if (s.empty() || s.size() > 4) return false;
    int v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    *out = v;
    return true;
}

// First integer in the string, or -1.
int first_int(const std::string& s) {
    int v = 0, n = 0;
    bool in = false;
    for (char c : s) {
        if (c >= '0' && c <= '9') {
            in = true;
            v = v * 10 + (c - '0');
            if (++n > 4) return -1;
        } else if (in) {
            return v;
        }
    }
    return in ? v : -1;
}

bool contains_label(const std::string& text, std::initializer_list<const char*> labels) {
    for (const char* a : labels)
        if (a && text.find(a) != std::string::npos) return true;
    return false;
}

}  // namespace

Febin open_febin(const uint8_t* file, size_t size) {
    Febin bin;
    bin.file = file;
    bin.size = size;
    if (!file || size < 0x20) return bin;
    bin.dsz = ru32(file + 4);
    bin.np = ru32(file + 8);
    bin.nl = ru32(file + 12);
    if (bin.np > 1000000 || bin.nl > 200000) return bin;
    const uint64_t tail = static_cast<uint64_t>(bin.dsz) + static_cast<uint64_t>(bin.np) * 8 + static_cast<uint64_t>(bin.nl) * 8;
    if (tail > size - 0x20) return bin;
    bin.b = file + 0x20;
    bin.bsz = size - 0x20;
    bin.ok = true;
    return bin;
}

bool read_labels(const Febin& bin, std::vector<Label>* out) {
    if (!bin.ok || !out) return false;
    const uint32_t lab = bin.dsz + bin.np * 8;
    out->clear();
    out->reserve(bin.nl);
    for (uint32_t i = 0; i < bin.nl; ++i) {
        const uint8_t* e = bin.b + lab + i * 8;
        Label L;
        L.off = ru32(e);
        const uint32_t name_at = ru32(e + 4);
        if (L.off > bin.dsz) return false;
        if (!cstr_at(bin, name_at, &L.name)) return false;
        out->push_back(std::move(L));
    }
    return true;
}

int job_move(const Febin& job, uint32_t rec_off) {
    if (!job.ok || rec_off + kJobMoveOff + 2 > job.dsz) return -1;
    return clamp_move(rs16(job.b + rec_off + kJobMoveOff));
}

int person_move(const Febin& person, uint32_t rec_off) {
    if (!person.ok || rec_off + kPersonMoveOff + 2 > person.dsz) return -1;
    return clamp_move(rs16(person.b + rec_off + kPersonMoveOff));
}

int combined_move(int class_move, int personal_move) {
    const int c = class_move < 0 ? 0 : class_move;
    const int p = personal_move < 0 ? 0 : personal_move;
    if (p <= 3) return std::min(20, c + p);
    return std::min(20, std::max(c, p));
}

void fill_occupancy(const std::vector<Unit>& units, int map_w, int map_h, std::vector<uint8_t>* occ) {
    occ->assign(static_cast<size_t>(map_w * map_h), 0);
    for (const Unit& u : units) {
        if (!u.on_map() || u.x >= map_w || u.z >= map_h) continue;
        const size_t i = static_cast<size_t>(u.z * map_w + u.x);
        if (u.force == Force::Enemy) (*occ)[i] = 1;
        else if (u.force == Force::Player || u.force == Force::Ally || u.force == Force::Neutral) (*occ)[i] = 2;
    }
}

std::vector<Tile> danger_tiles(const std::vector<Unit>& units, int map_w, int map_h, int focus_index) {
    std::vector<Tile> out;
    if (map_w <= 0 || map_h <= 0 || map_w > kMapMax || map_h > kMapMax) return out;
    std::vector<uint8_t> occ;
    fill_occupancy(units, map_w, map_h, &occ);
    std::vector<int> threat(static_cast<size_t>(map_w * map_h), 0);

    auto idx = [&](int x, int z) { return z * map_w + x; };
    auto inside = [&](int x, int z) { return x >= 0 && z >= 0 && x < map_w && z < map_h; };

    for (const Unit& e : units) {
        if (e.force != Force::Enemy || !e.on_map() || !inside(e.x, e.z)) continue;
        if (focus_index >= 0 && e.index != focus_index) continue;
        const int move = std::clamp(e.move, 0, 20);
        const int amin = std::clamp(e.atk_min, 0, 10);
        const int amax = std::clamp(std::max(e.atk_min, e.atk_max), 0, 10);

        std::vector<uint8_t> seen(static_cast<size_t>(map_w * map_h), 0);
        std::queue<std::tuple<int, int, int>> q;   // x, z, steps taken
        q.push({e.x, e.z, 0});
        seen[static_cast<size_t>(idx(e.x, e.z))] = 1;
        std::vector<std::pair<int, int>> stand;
        stand.push_back({e.x, e.z});

        static const int kDx[4] = {1, -1, 0, 0};
        static const int kDz[4] = {0, 0, 1, -1};
        while (!q.empty()) {
            const auto [x, z, steps] = q.front();
            q.pop();
            if (steps >= move) continue;
            for (int d = 0; d < 4; ++d) {
                const int nx = x + kDx[d], nz = z + kDz[d];
                if (!inside(nx, nz)) continue;
                const size_t ni = static_cast<size_t>(idx(nx, nz));
                if (seen[ni]) continue;
                seen[ni] = 1;
                if (occ[ni] == 1 && !(nx == e.x && nz == e.z)) continue;   // cannot walk through another enemy
                q.push({nx, nz, steps + 1});
                if (occ[ni] == 0) stand.push_back({nx, nz});
            }
        }

        std::vector<uint8_t> hit(static_cast<size_t>(map_w * map_h), 0);
        for (const auto& s : stand) {
            for (int z = 0; z < map_h; ++z) {
                for (int x = 0; x < map_w; ++x) {
                    const int dist = std::abs(x - s.first) + std::abs(z - s.second);
                    if (dist < amin || dist > amax) continue;
                    hit[static_cast<size_t>(idx(x, z))] = 1;
                }
            }
        }
        for (int i = 0; i < map_w * map_h; ++i)
            if (hit[static_cast<size_t>(i)]) threat[static_cast<size_t>(i)]++;
    }

    for (int z = 0; z < map_h; ++z) {
        for (int x = 0; x < map_w; ++x) {
            const int t = threat[static_cast<size_t>(idx(x, z))];
            if (t > 0) out.push_back({x, z, t});
        }
    }
    return out;
}

Forecast parse_forecast_lines(const std::vector<std::string>& lines) {
    Forecast f;
    std::ostringstream raw;
    std::vector<int> bare;
    for (const std::string& line : lines) {
        if (line.empty()) continue;
        if (!raw.str().empty()) raw << " | ";
        raw << line;
        const std::string low = lower_ascii(line);
        const int n = first_int(line);
        if ((contains_label(low, {"hit", "hit%"}) || contains_label(line, {"命中"})) && n >= 0 && n <= 100) f.hit = n;
        else if ((contains_label(low, {"crit", "critical"}) || contains_label(line, {"必殺"})) && n >= 0 && n <= 100) f.crit = n;
        else if ((contains_label(low, {"mt", "might"}) || contains_label(line, {"威力"})) && n >= 0 && n <= 200) f.mt = n;
        else if ((contains_label(low, {"dmg", "damage", "atk", "attack"}) || contains_label(line, {"攻撃"})) && n >= 0 && n <= 200)
            f.damage = n;
        else {
            int tok = 0;
            if (parse_int_token(line, &tok) && tok >= 0 && tok <= 200) bare.push_back(tok);
        }
    }
    f.raw = raw.str();
    // Bare numbers on the forecast: a 0..100 next to other combat numbers is the displayed hit when no label was read.
    if (f.hit < 0) {
        for (int n : bare)
            if (n <= 100) {
                f.hit = n;
                break;
            }
    }
    if (f.damage < 0) {
        for (int n : bare)
            if (n != f.hit && n <= 200) {
                f.damage = n;
                break;
            }
    }
    f.have = f.hit >= 0 || f.damage >= 0 || f.crit >= 0 || f.mt >= 0;
    return f;
}

std::string decode_display(const uint8_t* p, size_t n, int chars) {
    if (!p || n == 0 || chars <= 0 || chars > 64) return {};
    // UTF-16 LE: every other byte 0 for ASCII digits and Latin labels.
    if (n >= static_cast<size_t>(chars) * 2) {
        bool utf16 = true;
        std::string s;
        s.reserve(static_cast<size_t>(chars));
        for (int i = 0; i < chars; ++i) {
            const uint8_t lo = p[i * 2], hi = p[i * 2 + 1];
            if (hi != 0 || lo < 0x20 || lo > 0x7e) {
                utf16 = false;
                break;
            }
            s.push_back(static_cast<char>(lo));
        }
        if (utf16 && !s.empty()) return s;
    }
    if (n >= static_cast<size_t>(chars)) {
        std::string s;
        for (int i = 0; i < chars; ++i) {
            const uint8_t c = p[i];
            if (c < 0x20 || c > 0x7e) return {};
            s.push_back(static_cast<char>(c));
        }
        return s;
    }
    return {};
}

int cell_of(float world) { return static_cast<int>(std::floor((world + 1280.0f) * 0.2f)) - 256; }
float cell_centre(int cell) { return static_cast<float>(cell + 256) * 5.0f + 2.5f - 1280.0f; }

bool project_ui(const float view[16], const float proj[16], const float world[3], float* sx, float* sy) {
    const float vx = view[0] * world[0] + view[4] * world[1] + view[8] * world[2] + view[12];
    const float vy = view[1] * world[0] + view[5] * world[1] + view[9] * world[2] + view[13];
    const float vz = view[2] * world[0] + view[6] * world[1] + view[10] * world[2] + view[14];
    if (!(vz < 0.0f)) return false;
    const float cw = proj[3] * vx + proj[7] * vy + proj[11] * vz + proj[15];
    if (cw == 0.0f) return false;
    const float cx = proj[0] * vx + proj[4] * vy + proj[8] * vz + proj[12];
    const float cy = proj[1] * vx + proj[5] * vy + proj[9] * vz + proj[13];
    *sx = cx / cw * 960.0f + 960.0f;
    *sy = -(cy / cw) * 540.0f + 540.0f;
    return true;
}

}  // namespace nxrt::games::fefw::tactics
