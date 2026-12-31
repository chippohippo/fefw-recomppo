// SPDX-License-Identifier: GPL-3.0-or-later
#include "experiment/logic.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

namespace nxrt::games::fefw::experiment {
namespace {

constexpr int kGrowthOff = 540;
constexpr int kGrowthStats = 9;
constexpr int kJobOff = 56;
constexpr int kItemKind = 72;
constexpr int kItemPrice = 76;
constexpr int kItemUses = 87;
constexpr int kDeployOff = 131;
constexpr uint32_t kNoShopPrice = 999999;
constexpr int kScoutStride = 0xa0;
constexpr size_t kMaxEdit = 64ull << 20;
constexpr size_t kMaxSave = 32ull << 20;
constexpr int kMaxSeen = 128;
constexpr int kMaxLines = 40;

uint64_t fnv1a64(const uint8_t* p, size_t n) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

std::string lower_copy(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}

bool ends_with(const std::string& s, const char* tail) {
    const size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

std::filesystem::path fs_path(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

// POSIX rename replaces the destination. Windows rename fails when it already exists, so a restore or a second
// state write would leave the old file in place. Move the old file aside, put the new one in its place, then drop the aside copy.
bool replace_file(const std::filesystem::path& tmp, const std::filesystem::path& dest, std::error_code& ec) {
    namespace fs = std::filesystem;
    fs::rename(tmp, dest, ec);
    if (!ec) return true;
    std::error_code exists_ec;
    if (!fs::exists(dest, exists_ec)) return false;
    fs::path bak = dest;
    bak += ".experiment-bak";
    std::error_code ignore;
    fs::remove(bak, ignore);
    fs::rename(dest, bak, ec);
    if (ec) return false;
    fs::rename(tmp, dest, ec);
    if (ec) {
        std::error_code back;
        fs::rename(bak, dest, back);
        return false;
    }
    fs::remove(bak, ignore);
    return true;
}

std::string fs_utf8(const std::filesystem::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

// SplitMix64 into xoshiro128**. One stream per (seed, domain) so file order does not matter.
struct Rng {
    uint32_t s[4];
    static uint32_t rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }
    explicit Rng(uint64_t seed, const char* domain) {
        uint64_t z = (seed ? seed : 0x9E3779B97F4A7C15ull) ^ 0x6A09E667F3BCC909ull;
        for (const char* p = domain; p && *p; ++p) z = z * 1315423911ull + static_cast<unsigned char>(*p);
        auto split = [&]() {
            z += 0x9E3779B97F4A7C15ull;
            uint64_t x = z;
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            return x ^ (x >> 31);
        };
        const uint64_t a = split(), b = split();
        s[0] = static_cast<uint32_t>(a);
        s[1] = static_cast<uint32_t>(a >> 32);
        s[2] = static_cast<uint32_t>(b);
        s[3] = static_cast<uint32_t>(b >> 32);
        if ((s[0] | s[1] | s[2] | s[3]) == 0) s[0] = 1;
    }
    uint32_t next() {
        const uint32_t r = rotl(s[1] * 5, 7) * 9;
        const uint32_t t = s[1] << 9;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = rotl(s[3], 11);
        return r;
    }
    double unit() { return (next() >> 8) * (1.0 / 16777216.0); }
    // Inclusive. span is small (class lists, leftover points), so modulo bias is negligible.
    int uniform(int lo, int hi) {
        if (hi <= lo) return lo;
        const uint32_t span = static_cast<uint32_t>(hi - lo + 1);
        return lo + static_cast<int>(next() % span);
    }
};

struct Bin {
    uint8_t* file = nullptr;
    size_t size = 0;
    uint32_t dsz = 0, np = 0, nl = 0;
    uint8_t* b = nullptr;
    size_t bsz = 0;
    bool ok = false;
};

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
void wu16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, 2); }
void wu32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
void wu64(uint8_t* p, uint64_t v) { std::memcpy(p, &v, 8); }
int16_t ri16(const uint8_t* p) {
    int16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

Bin open_bin(uint8_t* file, size_t size) {
    Bin bin;
    bin.file = file;
    bin.size = size;
    if (!file || size < 0x20 || size > kMaxEdit) return bin;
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

bool cstr_at(const Bin& bin, uint64_t off, std::string* out) {
    if (!bin.ok || off >= bin.bsz) return false;
    const uint8_t* s = bin.b + off;
    const uint8_t* end = bin.b + bin.bsz;
    const uint8_t* z = static_cast<const uint8_t*>(std::memchr(s, 0, static_cast<size_t>(end - s)));
    if (!z || z == s) return false;
    if (static_cast<size_t>(z - s) > 240) return false;
    out->assign(reinterpret_cast<const char*>(s), static_cast<size_t>(z - s));
    return true;
}

struct Label {
    std::string name;
    uint32_t off = 0;
    uint32_t name_at = 0;
};

bool read_labels(const Bin& bin, std::vector<Label>* out) {
    if (!bin.ok) return false;
    const uint32_t lab = bin.dsz + bin.np * 8;
    out->clear();
    out->reserve(bin.nl);
    for (uint32_t i = 0; i < bin.nl; ++i) {
        const uint8_t* e = bin.b + lab + i * 8;
        Label L;
        L.off = ru32(e);
        L.name_at = ru32(e + 4);
        if (L.off > bin.dsz) return false;
        if (!cstr_at(bin, L.name_at, &L.name)) return false;
        out->push_back(std::move(L));
    }
    return true;
}

std::vector<uint32_t> pointer_slots(const Bin& bin) {
    std::vector<uint32_t> s;
    if (!bin.ok) return s;
    s.reserve(bin.np);
    for (uint32_t i = 0; i < bin.np; ++i) {
        const uint64_t slot = ru64(bin.b + bin.dsz + i * 8);
        if (slot < bin.dsz) s.push_back(static_cast<uint32_t>(slot));
    }
    return s;
}

bool slot_covers(const std::vector<uint32_t>& slots, uint32_t at, uint32_t len) {
    for (uint32_t s : slots)
        if (s < at + len && s + 8 > at) return true;
    return false;
}

std::vector<int> deal(int total, const double* weights, const int* lo, int n, int hi) {
    std::vector<int> out(lo, lo + n);
    int left = std::max(0, total - [&]() {
        int s = 0;
        for (int v : out) s += v;
        return s;
    }());
    std::vector<int> open;
    auto refresh = [&]() {
        open.clear();
        for (int i = 0; i < n; ++i)
            if (out[i] < hi) open.push_back(i);
    };
    refresh();
    while (left > 0 && !open.empty()) {
        double wsum = 0;
        for (int i : open) wsum += weights[i];
        if (wsum <= 0) wsum = 1;
        int given = 0;
        for (int i : open) {
            const int room = hi - out[i];
            int add = static_cast<int>(left * weights[i] / wsum);
            if (add > room) add = room;
            if (add < 0) add = 0;
            out[i] += add;
            given += add;
        }
        if (given == 0) {
            std::stable_sort(open.begin(), open.end(), [&](int a, int b) { return weights[a] > weights[b]; });
            for (int i : open) {
                if (left - given <= 0) break;
                if (out[i] >= hi) continue;
                out[i] += 1;
                given += 1;
            }
        }
        left -= given;
        if (given == 0) break;
        refresh();
    }
    return out;
}

void roll_growths(Rng& rng, const int16_t old[9], int16_t neu[9]) {
    int sum = 0;
    for (int i = 0; i < 9; ++i) sum += old[i];
    const int total = static_cast<int>(std::llround(sum * (0.85 + 0.35 * rng.unit())));
    double w[9];
    for (int i = 0; i < 9; ++i) w[i] = 0.04 + std::pow(rng.unit(), 1.8);
    w[0] += 0.25;
    const int lo[9] = {20, 5, 5, 5, 5, 5, 5, 5, 5};
    const std::vector<int> got = deal(total, w, lo, 9, 100);
    for (int i = 0; i < 9; ++i) neu[i] = static_cast<int16_t>(got[i]);
}

std::string base_name(const std::string& path) {
    std::string p = lower_copy(path);
    for (char& c : p)
        if (c == '\\') c = '/';
    const size_t sl = p.rfind('/');
    return sl == std::string::npos ? p : p.substr(sl + 1);
}

enum class Kind { Other, Person, Reliance, Item, Gmap };

Kind classify(const std::string& path) {
    const std::string n = base_name(path);
    if (n == "person.bin" || n == "person_p0.bin" || n == "person_p1.bin") return Kind::Person;
    if (n == "reliance.bin" || n == "reliance_p0.bin" || n == "reliance_p1.bin") return Kind::Reliance;
    if (n == "item.bin" || n == "item_p0.bin" || n == "item_p1.bin") return Kind::Item;
    if (n == "gmap.bin") return Kind::Gmap;
    return Kind::Other;
}

bool playable_keys(const uint8_t* rel, size_t n, std::vector<std::string>* keys) {
    keys->clear();
    if (!rel || !n) return false;
    std::vector<uint8_t> copy(rel, rel + n);
    Bin bin = open_bin(copy.data(), copy.size());
    std::vector<Label> labels;
    if (!read_labels(bin, &labels)) return false;
    for (const Label& L : labels)
        if (L.name.rfind("RID_", 0) == 0 && L.name.size() > 4) keys->push_back(L.name.substr(4));
    std::sort(keys->begin(), keys->end());
    keys->erase(std::unique(keys->begin(), keys->end()), keys->end());
    return !keys->empty();
}

bool is_playable(const std::vector<std::string>& keys, const std::string& pid) {
    if (pid.rfind("PID_", 0) != 0) return false;
    return std::binary_search(keys.begin(), keys.end(), pid.substr(4));
}

bool points_at_jid(const Bin& bin, uint64_t v) {
    std::string s;
    return cstr_at(bin, v, &s) && s.rfind("JID_", 0) == 0;
}

enum class JobMode { None, Direct, Record };

JobMode job_mode_at(const Bin& bin, uint32_t off) {
    if (static_cast<uint64_t>(off) + kJobOff + 8 > bin.dsz) return JobMode::None;
    const uint64_t v = ru64(bin.b + off + kJobOff);
    if (points_at_jid(bin, v)) return JobMode::Direct;
    if (v < bin.dsz && v + 8 <= bin.bsz) {
        const uint64_t inner = ru64(bin.b + v);
        if (points_at_jid(bin, inner)) return JobMode::Record;
    }
    return JobMode::None;
}

void patch_person(Bin& bin, const PatchRequest& in, PatchResult* out) {
    const bool growths = in.opt.randomizer == Randomizer::Growths || in.opt.randomizer == Randomizer::All;
    const bool classes = in.opt.randomizer == Randomizer::Classes || in.opt.randomizer == Randomizer::All;
    if (!growths && !classes) return;
    std::vector<std::string> keys;
    if (!playable_keys(in.reliance, in.reliance_size, &keys)) {
        out->summary = "person: Reliance.bin had no RID_ keys, growths and classes left alone";
        return;
    }
    std::vector<Label> labels;
    if (!read_labels(bin, &labels)) {
        out->summary = "person: labels did not parse, left alone";
        return;
    }
    Rng rng(in.seed, "person");
    int grown = 0;
    std::ostringstream sheet;
    if (growths) {
        sheet << "Random growths, seed " << in.seed << "\n";
        sheet << "Character         HP  Str  Mag  Dex  Spd  Lck  Def  Res  Cha  total (was)\n";
    }
    struct Job {
        uint32_t off;
        uint64_t value;
    };
    std::vector<Job> jobs;
    JobMode mode = JobMode::None;
    for (const Label& L : labels) {
        if (!is_playable(keys, L.name)) continue;
        if (growths && static_cast<uint64_t>(L.off) + kGrowthOff + kGrowthStats * 2 + 4 <= bin.dsz) {
            int16_t old[9];
            bool plausible = true;
            int nonzero = 0;
            for (int i = 0; i < 9; ++i) {
                old[i] = ri16(bin.b + L.off + kGrowthOff + i * 2);
                if (old[i] < 0 || old[i] > 120) plausible = false;
                if (old[i] != 0) ++nonzero;
            }
            if (plausible && nonzero) {
                int16_t neu[9];
                roll_growths(rng, old, neu);
                int before = 0, after = 0;
                for (int i = 0; i < 9; ++i) {
                    before += old[i];
                    after += neu[i];
                    wu16(bin.b + L.off + kGrowthOff + i * 2, static_cast<uint16_t>(neu[i]));
                }
                const std::string key = L.name.substr(4);
                sheet << (key.size() > 16 ? key.substr(0, 16) : key);
                if (key.size() < 16) sheet << std::string(16 - key.size(), ' ');
                for (int i = 0; i < 9; ++i) {
                    char b[8];
                    std::snprintf(b, sizeof b, "%5d", neu[i]);
                    sheet << b;
                }
                char tail[32];
                std::snprintf(tail, sizeof tail, "  %5d (%d)\n", after, before);
                sheet << tail;
                ++grown;
                out->changed = true;
            }
        }
        if (classes) {
            const JobMode m = job_mode_at(bin, L.off);
            if (m == JobMode::None) continue;
            if (mode == JobMode::None) mode = m;
            if (m != mode) continue;
            jobs.push_back({L.off, ru64(bin.b + L.off + kJobOff)});
        }
    }
    int swapped = 0;
    if (classes && jobs.size() >= 2) {
        std::vector<uint64_t> values;
        values.reserve(jobs.size());
        for (const Job& j : jobs) values.push_back(j.value);
        for (int i = static_cast<int>(values.size()) - 1; i > 0; --i) {
            const int j = rng.uniform(0, i);
            std::swap(values[i], values[j]);
        }
        for (size_t i = 0; i < jobs.size(); ++i) {
            if (values[i] != jobs[i].value) ++swapped;
            wu64(bin.b + jobs[i].off + kJobOff, values[i]);
        }
        if (swapped) out->changed = true;
    }
    std::ostringstream sum;
    sum << "person: ";
    if (growths) sum << grown << " growth rows";
    if (growths && classes) sum << ", ";
    if (classes) {
        if (jobs.size() < 2) sum << "class shuffle skipped (no JID_ pointers at +56)";
        else sum << swapped << " class pointers moved (" << (mode == JobMode::Direct ? "JID string" : "job record") << ")";
    }
    out->summary = sum.str();
    if (growths && grown) out->sheet = sheet.str();
}

bool scout_route(uint8_t route) { return route == 1 || route == 2 || route == 3 || route == 4 || route == 9; }

void patch_reliance(Bin& bin, const PatchRequest& in, PatchResult* out) {
    if (in.opt.roster_cap <= 0) return;
    std::vector<Label> labels;
    if (!read_labels(bin, &labels)) {
        out->summary = "reliance: labels did not parse, roster cap left alone";
        return;
    }
    std::vector<std::string> keys;
    for (const Label& L : labels)
        if (L.name.rfind("RID_", 0) == 0 && L.name.size() > 4) keys.push_back(L.name.substr(4));
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    if (static_cast<int>(keys.size()) <= in.opt.roster_cap) {
        out->summary = "reliance: roster cap is at least the playable cast, nothing locked";
        return;
    }
    Rng rng(in.seed, "roster");
    std::vector<std::string> order = keys;
    for (int i = static_cast<int>(order.size()) - 1; i > 0; --i) std::swap(order[i], order[rng.uniform(0, i)]);
    std::vector<std::string> locked(order.begin() + in.opt.roster_cap, order.end());
    std::sort(locked.begin(), locked.end());
    std::vector<Label> sorted = labels;
    std::sort(sorted.begin(), sorted.end(), [](const Label& a, const Label& b) { return a.off < b.off; });
    int rows = 0, people = 0;
    for (const Label& L : labels) {
        if (L.name.rfind("PID_", 0) != 0) continue;
        const std::string key = L.name.substr(4);
        if (!std::binary_search(locked.begin(), locked.end(), key)) continue;
        uint32_t end = bin.dsz;
        for (const Label& n : sorted)
            if (n.off > L.off) {
                end = n.off;
                break;
            }
        bool any = false;
        for (uint32_t r = L.off; r + kScoutStride <= end && r + 96 < bin.dsz; r += kScoutStride) {
            if (!scout_route(bin.b[r + 32])) break;
            bin.b[r + 33] = 255;
            wu16(bin.b + r + 34, 65535);
            ++rows;
            any = true;
            out->changed = true;
        }
        if (any) ++people;
    }
    std::ostringstream sum;
    sum << "reliance: roster cap " << in.opt.roster_cap << ", " << people << " characters locked (" << rows << " scout rows)";
    out->summary = sum.str();
}

void patch_items(Bin& bin, const PatchRequest& in, PatchResult* out) {
    const bool shuffle = in.opt.randomizer == Randomizer::Items || in.opt.randomizer == Randomizer::All;
    if (!shuffle && !in.opt.no_shop) return;
    std::vector<Label> labels;
    if (!read_labels(bin, &labels)) {
        out->summary = "item: labels did not parse, left alone";
        return;
    }
    std::vector<Label> items;
    for (const Label& L : labels)
        if (L.name.rfind("IID_", 0) == 0) items.push_back(L);
    std::sort(items.begin(), items.end(), [](const Label& a, const Label& b) { return a.off < b.off; });
    const std::vector<uint32_t> slots = pointer_slots(bin);
    uint32_t stride = 0;
    if (items.size() >= 2) {
        std::map<uint32_t, int> gaps;
        for (size_t i = 0; i + 1 < items.size(); ++i) {
            const uint32_t g = items[i + 1].off - items[i].off;
            if (g >= static_cast<uint32_t>(kItemUses + 1) && g <= 512) gaps[g] += 1;
        }
        int best = 0;
        for (const auto& kv : gaps)
            if (kv.second > best) {
                best = kv.second;
                stride = kv.first;
            }
        if (best < static_cast<int>(items.size() / 2)) stride = 0;
    }
    int priced = 0, shuffled = 0;
    if (shuffle && stride) {
        std::map<int, std::vector<uint32_t>> groups;
        for (const Label& L : items) {
            if (static_cast<uint64_t>(L.off) + stride > bin.dsz) continue;
            if (slot_covers(slots, L.off + kItemKind, 1)) continue;
            const int kind = bin.b[L.off + kItemKind];
            if (kind < 0 || kind > 14) continue;
            groups[kind].push_back(L.off);
        }
        Rng rng(in.seed, "item");
        for (auto& kv : groups) {
            auto& offs = kv.second;
            if (offs.size() < 2) continue;
            std::vector<char> is_ptr(stride, 0);
            for (uint32_t off : offs) {
                for (uint32_t s : slots) {
                    if (s >= off && s < off + stride) {
                        for (uint32_t i = 0; i < 8 && s - off + i < stride; ++i) is_ptr[s - off + i] = 1;
                    }
                }
            }
            std::vector<int> scalar;
            for (uint32_t i = 0; i < stride; ++i)
                if (i != static_cast<uint32_t>(kItemKind) && !is_ptr[i]) scalar.push_back(static_cast<int>(i));
            if (scalar.empty()) continue;
            std::vector<std::vector<uint8_t>> blobs(offs.size());
            for (size_t r = 0; r < offs.size(); ++r) {
                blobs[r].resize(scalar.size());
                for (size_t c = 0; c < scalar.size(); ++c) blobs[r][c] = bin.b[offs[r] + scalar[c]];
            }
            for (int i = static_cast<int>(blobs.size()) - 1; i > 0; --i) std::swap(blobs[i], blobs[rng.uniform(0, i)]);
            for (size_t r = 0; r < offs.size(); ++r) {
                bool diff = false;
                for (size_t c = 0; c < scalar.size(); ++c) {
                    if (bin.b[offs[r] + scalar[c]] != blobs[r][c]) diff = true;
                    bin.b[offs[r] + scalar[c]] = blobs[r][c];
                }
                if (diff) {
                    ++shuffled;
                    out->changed = true;
                }
            }
        }
    }
    if (in.opt.no_shop) {
        for (const Label& L : items) {
            if (static_cast<uint64_t>(L.off) + kItemPrice + 4 > bin.dsz) continue;
            if (slot_covers(slots, L.off + kItemKind, 1) || slot_covers(slots, L.off + kItemPrice, 4)) continue;
            const int kind = bin.b[L.off + kItemKind];
            const bool sellable = (kind >= 0 && kind <= 6) || kind == 14;
            if (!sellable) continue;
            const uint32_t price = ru32(bin.b + L.off + kItemPrice);
            if (price == 0 || price >= kNoShopPrice) continue;
            wu32(bin.b + L.off + kItemPrice, kNoShopPrice);
            ++priced;
            out->changed = true;
        }
    }
    std::ostringstream sum;
    sum << "item:";
    if (shuffle) {
        if (!stride) sum << " stat shuffle skipped (item rows are not a fixed stride)";
        else sum << " " << shuffled << " rows reshuffled within kind";
    }
    if (in.opt.no_shop) sum << " " << priced << " prices set to " << kNoShopPrice;
    out->summary = sum.str();
}

void patch_gmap(Bin& bin, const PatchRequest& in, PatchResult* out) {
    if (in.opt.deploy_cap <= 0) return;
    std::vector<Label> labels;
    if (!read_labels(bin, &labels)) {
        out->summary = "gmap: labels did not parse, deploy cap left alone";
        return;
    }
    int clamped = 0;
    for (const Label& L : labels) {
        if (static_cast<uint64_t>(L.off) + kDeployOff + 1 > bin.dsz) continue;
        const uint8_t v = bin.b[L.off + kDeployOff];
        if (v < 1 || v > 24) continue;
        if (v <= in.opt.deploy_cap) continue;
        bin.b[L.off + kDeployOff] = static_cast<uint8_t>(in.opt.deploy_cap);
        ++clamped;
        out->changed = true;
    }
    std::ostringstream sum;
    sum << "gmap: deploy cap " << in.opt.deploy_cap << ", " << clamped << " spots clamped";
    out->summary = sum.str();
}

void add_total(Totals& t, const BattleEvent& e) {
    switch (e.kind) {
        case BattleKind::Hit:
            t.hits += 1;
            t.damage_dealt += std::max(0, e.amount);
            break;
        case BattleKind::Miss: t.misses += 1; break;
        case BattleKind::Crit:
            t.crits += 1;
            t.damage_dealt += std::max(0, e.amount);
            break;
        case BattleKind::Heal:
            t.heals += 1;
            t.heal_amount += std::max(0, e.amount);
            break;
        case BattleKind::Kill: t.kills += 1; break;
        case BattleKind::Level: t.levels += 1; break;
        case BattleKind::Hurt:
            t.hurts += 1;
            t.damage_taken += std::max(0, e.amount);
            break;
        case BattleKind::Note: t.notes += 1; break;
    }
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r')) --b;
    return s.substr(a, b - a);
}

std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> t;
    std::string cur;
    for (char c : s) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) {
                t.push_back(cur);
                cur.clear();
            }
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) t.push_back(cur);
    return t;
}

bool parse_i(const std::string& s, int* v) {
    if (s.empty()) return false;
    char* end = nullptr;
    const long n = std::strtol(s.c_str(), &end, 10);
    if (!end || *end || end == s.c_str()) return false;
    *v = static_cast<int>(n);
    return true;
}

bool parse_u64(const std::string& s, uint64_t* v) {
    if (s.empty()) return false;
    char* end = nullptr;
    const unsigned long long n = std::strtoull(s.c_str(), &end, 0);
    if (!end || *end || end == s.c_str()) return false;
    *v = static_cast<uint64_t>(n);
    return true;
}

int width_of(const std::string& s) {
    if (s == "u8") return 1;
    if (s == "u16") return 2;
    if (s == "u32") return 4;
    if (s == "u64") return 8;
    return 0;
}

std::string hex64(uint64_t v) {
    char b[32];
    std::snprintf(b, sizeof b, "%llx", static_cast<unsigned long long>(v));
    return b;
}

bool tracked_name(const std::string& rel, bool only_auto) {
    std::string base = rel;
    const size_t sl = base.find_last_of('/');
    if (sl != std::string::npos) base = base.substr(sl + 1);
    const std::string n = lower_copy(base);
    if (n.empty() || n[0] == '.') return false;
    if (ends_with(n, ".meta") || ends_with(n, ".tmp") || ends_with(n, ".experiment-tmp")) return false;
    if (only_auto) return n == "auto";
    if (n == "auto" || n == "global" || n.rfind("save", 0) == 0) return true;
    return rel.find("/000/") != std::string::npos || rel.rfind("000/", 0) == 0;
}

IronmanSlot* find_slot(std::vector<std::pair<std::string, IronmanSlot>>& slots, const std::string& key) {
    for (auto& kv : slots)
        if (kv.first == key) return &kv.second;
    return nullptr;
}

}  // namespace

bool Options::any_data() const {
    return randomizer != Randomizer::Off || no_shop || deploy_cap > 0 || roster_cap > 0;
}
bool Options::any_hud() const { return battle_log || live_stats || hit_rate || console || ironman; }

Randomizer parse_randomizer(const std::string& text) {
    const std::string s = lower_copy(trim(text));
    if (s == "growths" || s == "growth") return Randomizer::Growths;
    if (s == "classes" || s == "class") return Randomizer::Classes;
    if (s == "items" || s == "item") return Randomizer::Items;
    if (s == "all") return Randomizer::All;
    return Randomizer::Off;
}
HitModel parse_hit_model(const std::string& text) {
    const std::string s = lower_copy(trim(text));
    if (s == "1rn" || s == "1" || s == "one") return HitModel::OneRn;
    return HitModel::TwoRn;
}
int clamp_deploy_cap(int v) {
    if (v <= 0) return 0;
    if (v > 12) return 12;
    return v;
}
int clamp_roster_cap(int v) {
    if (v <= 0) return 0;
    if (v > 40) return 40;
    return v;
}

HitOdds hit_odds(int shown, HitModel model) {
    HitOdds o;
    o.model = model;
    if (shown < 0) shown = 0;
    if (shown > 100) shown = 100;
    o.shown = shown;
    if (model == HitModel::OneRn) {
        o.true_pct = static_cast<double>(shown);
        return o;
    }
    if (shown <= 0) {
        o.true_pct = 0;
        return o;
    }
    if (shown >= 100) {
        o.true_pct = 100;
        return o;
    }
    int n = 0;
    for (int a = 0; a < 100; ++a)
        for (int b = 0; b < 100; ++b)
            if ((a + b) / 2 < shown) ++n;
    o.true_pct = n / 100.0;
    return o;
}

PatchResult apply_gamedata(const PatchRequest& in) {
    PatchResult out;
    const Kind kind = classify(in.path);
    if (kind == Kind::Other || !in.data || !in.size) return out;
    out.recognized = true;
    std::vector<uint8_t> copy(in.data, in.data + in.size);
    Bin bin = open_bin(copy.data(), copy.size());
    if (!bin.ok) {
        out.summary = "not a game-data bin, left alone";
        out.recognized = false;
        return out;
    }
    switch (kind) {
        case Kind::Person: patch_person(bin, in, &out); break;
        case Kind::Reliance: patch_reliance(bin, in, &out); break;
        case Kind::Item: patch_items(bin, in, &out); break;
        case Kind::Gmap: patch_gmap(bin, in, &out); break;
        case Kind::Other: break;
    }
    if (out.changed) out.data = std::move(copy);
    return out;
}

void Session::clear_log() { lines_.clear(); }

void Session::add(const BattleEvent& e) {
    lines_.push_back(e);
    if (static_cast<int>(lines_.size()) > kMaxLines) lines_.erase(lines_.begin(), lines_.end() - kMaxLines);
    add_total(chapter_, e);
    add_total(campaign_, e);
    if (e.shown_hit >= 0) {
        forecast_ = std::clamp(e.shown_hit, 0, 100);
        have_forecast_ = true;
    }
}

void Session::set_forecast(int shown, HitModel) {
    forecast_ = std::clamp(shown, 0, 100);
    have_forecast_ = true;
}

std::string Session::format_event(const BattleEvent& e, bool with_true_hit, HitModel model) const {
    std::ostringstream o;
    switch (e.kind) {
        case BattleKind::Hit: o << e.actor << " hit " << e.target << " for " << e.amount; break;
        case BattleKind::Miss: o << e.actor << " missed " << e.target; break;
        case BattleKind::Crit: o << e.actor << " crit " << e.target << " for " << e.amount; break;
        case BattleKind::Heal: o << e.actor << " healed " << e.target << " for " << e.amount; break;
        case BattleKind::Kill: o << e.actor << " defeated " << e.target; break;
        case BattleKind::Level: o << e.actor << " reached level " << e.amount; break;
        case BattleKind::Hurt: o << e.actor << " took " << e.amount; break;
        case BattleKind::Note: o << e.actor; break;
    }
    if (with_true_hit && e.shown_hit >= 0 && e.kind != BattleKind::Note) {
        const HitOdds h = hit_odds(e.shown_hit, model);
        char b[64];
        std::snprintf(b, sizeof b, "  (shown %d, true %.1f)", h.shown, h.true_pct);
        o << b;
    }
    return o.str();
}

std::string Session::battle_hud(int max_lines, bool with_true_hit, HitModel model) const {
    if (max_lines < 1) max_lines = 1;
    std::ostringstream o;
    o << "Battle log";
    if (lines_.empty()) {
        o << "\n(no events yet)";
        return o.str();
    }
    const int begin = std::max(0, static_cast<int>(lines_.size()) - max_lines);
    for (int i = begin; i < static_cast<int>(lines_.size()); ++i) o << "\n" << format_event(lines_[i], with_true_hit, model);
    return o.str();
}

std::string Session::stats_hud() const {
    std::ostringstream o;
    const Totals& t = chapter_;
    o << "Chapter stats\n";
    o << "hits " << t.hits << "  misses " << t.misses << "  crits " << t.crits << "\n";
    o << "damage " << t.damage_dealt << " dealt, " << t.damage_taken << " taken\n";
    o << "kills " << t.kills << "  heals " << t.heal_amount << "\n";
    o << "Campaign  damage " << campaign_.damage_dealt << "  kills " << campaign_.kills;
    return o.str();
}

std::string Session::hit_hud(HitModel model) const {
    std::ostringstream o;
    o << (model == HitModel::TwoRn ? "Hit rate  2RN" : "Hit rate  1RN");
    if (!have_forecast_) {
        o << "\n(no forecast yet — console: hit 72)";
        return o.str();
    }
    const HitOdds h = hit_odds(forecast_, model);
    char b[80];
    std::snprintf(b, sizeof b, "\nshown %d  ->  true %.1f%%", h.shown, h.true_pct);
    o << b;
    return o.str();
}

std::string Session::end_chapter(const std::string& name, HitModel model) {
    ++chapters_;
    std::ostringstream o;
    o << "Chapter " << (name.empty() ? std::to_string(chapters_) : name) << "\n";
    o << stats_hud() << "\n";
    if (have_forecast_) o << hit_hud(model) << "\n";
    chapter_ = Totals{};
    return o.str();
}

bool parse_event_line(const std::string& raw, BattleEvent* out) {
    const std::string line = trim(raw);
    if (line.empty() || line[0] == '#') return false;
    const std::vector<std::string> t = tokens(line);
    if (t.empty()) return false;
    const std::string op = lower_copy(t[0]);
    BattleEvent e;
    auto need = [&](size_t n) { return t.size() >= n; };
    if (op == "note") {
        e.kind = BattleKind::Note;
        e.actor = line.substr(line.find_first_not_of(" \t", 4) == std::string::npos ? line.size() : line.find_first_not_of(" \t", 4));
        if (t.size() == 1) e.actor.clear();
        *out = e;
        return true;
    }
    if (op == "hit" || op == "crit") {
        if (!need(4) || !parse_i(t[3], &e.amount)) return false;
        e.kind = op == "hit" ? BattleKind::Hit : BattleKind::Crit;
        e.actor = t[1];
        e.target = t[2];
        if (t.size() >= 5 && !parse_i(t[4], &e.shown_hit)) return false;
        *out = e;
        return true;
    }
    if (op == "miss") {
        if (!need(3)) return false;
        e.kind = BattleKind::Miss;
        e.actor = t[1];
        e.target = t[2];
        if (t.size() >= 4 && !parse_i(t[3], &e.shown_hit)) return false;
        *out = e;
        return true;
    }
    if (op == "heal") {
        if (!need(4) || !parse_i(t[3], &e.amount)) return false;
        e.kind = BattleKind::Heal;
        e.actor = t[1];
        e.target = t[2];
        *out = e;
        return true;
    }
    if (op == "kill") {
        if (!need(3)) return false;
        e.kind = BattleKind::Kill;
        e.actor = t[1];
        e.target = t[2];
        *out = e;
        return true;
    }
    if (op == "level") {
        if (!need(3) || !parse_i(t[2], &e.amount)) return false;
        e.kind = BattleKind::Level;
        e.actor = t[1];
        *out = e;
        return true;
    }
    if (op == "hurt") {
        if (!need(3) || !parse_i(t[2], &e.amount)) return false;
        e.kind = BattleKind::Hurt;
        e.actor = t[1];
        *out = e;
        return true;
    }
    return false;
}

CommandResult session_command(Session& session, const Options& opt, uint64_t seed, const std::string& ironman_status, const std::string& raw) {
    CommandResult r;
    const std::string line = trim(raw);
    if (line.empty()) {
        r.reply = "";
        return r;
    }
    const std::vector<std::string> t = tokens(line);
    const std::string op = lower_copy(t[0]);
    if (op == "help") {
        r.reply = "hit <0-100>          show true hit for a displayed rate\n"
                  "battle hit|miss|crit|heal|kill|level|hurt ...\n"
                  "log <text>           a note on the battle log\n"
                  "stats                chapter and campaign totals\n"
                  "end [name]           write the chapter report and reset its counters\n"
                  "clear                clear the on-screen log\n"
                  "seed                 the randomizer seed\n"
                  "ironman              save-lock status\n"
                  "deaths               units recorded by the combat death feed\n"
                  "peek <addr> [u8|u16|u32|u64]\n"
                  "poke <addr> <u8|u16|u32|u64> <value>   needs [experiment] cheats";
        return r;
    }
    if (op == "hit" || op == "forecast") {
        int n = 0;
        if (t.size() != 2 || !parse_i(t[1], &n)) {
            r.reply = "usage: hit <0-100>";
            return r;
        }
        session.set_forecast(n, opt.hit_model);
        r.reply = session.hit_hud(opt.hit_model);
        return r;
    }
    if (op == "log" || op == "note") {
        BattleEvent e;
        e.kind = BattleKind::Note;
        const size_t sp = line.find(' ');
        e.actor = sp == std::string::npos ? std::string() : trim(line.substr(sp + 1));
        session.add(e);
        r.reply = e.actor.empty() ? "noted" : e.actor;
        return r;
    }
    if (op == "battle") {
        if (t.size() < 2) {
            r.reply = "usage: battle hit|miss|crit|heal|kill|level|hurt ...";
            return r;
        }
        const std::string rest = trim(line.substr(6));
        BattleEvent e;
        if (!parse_event_line(rest, &e)) {
            r.reply = "could not read that battle line";
            return r;
        }
        session.add(e);
        r.reply = session.format_event(e, opt.hit_rate, opt.hit_model);
        return r;
    }
    if (op == "stats") {
        r.reply = session.stats_hud();
        return r;
    }
    if (op == "clear") {
        session.clear_log();
        r.reply = "log cleared";
        return r;
    }
    if (op == "seed") {
        r.reply = "seed " + std::to_string(seed) + " (already applied; change [experiment] seed and restart to re-roll)";
        return r;
    }
    if (op == "ironman") {
        r.reply = ironman_status.empty() ? "ironman is off" : ironman_status;
        return r;
    }
    if (op == "end") {
        std::string name;
        const size_t sp = line.find(' ');
        if (sp != std::string::npos) name = trim(line.substr(sp + 1));
        r.reply = session.end_chapter(name, opt.hit_model);
        return r;
    }
    if (op == "peek") {
        if (!opt.cheats) {
            r.reply = "peek needs [experiment] cheats = true";
            return r;
        }
        if (t.size() < 2 || t.size() > 3 || !parse_u64(t[1], &r.addr)) {
            r.reply = "usage: peek <addr> [u8|u16|u32|u64]";
            return r;
        }
        r.width = t.size() == 3 ? width_of(t[2]) : 4;
        if (!r.width) {
            r.reply = "width is u8, u16, u32 or u64";
            return r;
        }
        r.kind = CommandKind::Peek;
        return r;
    }
    if (op == "poke") {
        if (!opt.cheats) {
            r.reply = "poke needs [experiment] cheats = true";
            return r;
        }
        if (t.size() != 4 || !parse_u64(t[1], &r.addr) || !parse_u64(t[3], &r.value)) {
            r.reply = "usage: poke <addr> <u8|u16|u32|u64> <value>";
            return r;
        }
        r.width = width_of(t[2]);
        if (!r.width) {
            r.reply = "width is u8, u16, u32 or u64";
            return r;
        }
        const uint64_t maxv = r.width == 8 ? ~0ull : (1ull << (8 * r.width)) - 1;
        if (r.value > maxv) {
            r.reply = "value does not fit in that width";
            return r;
        }
        if (r.addr % static_cast<uint64_t>(r.width)) {
            r.reply = "address is not aligned to that width";
            return r;
        }
        r.kind = CommandKind::Poke;
        return r;
    }
    r.reply = "unknown command (help lists them)";
    return r;
}

IronmanStep ironman_note(IronmanSlot& slot, const std::vector<uint8_t>& bytes) {
    IronmanStep step;
    if (bytes.size() < 16) {
        step.message = "ignored a short write";
        return step;
    }
    const uint64_t h = fnv1a64(bytes.data(), bytes.size());
    if (slot.pending_hash == h) ++slot.pending_hits;
    else {
        slot.pending_hash = h;
        slot.pending_hits = 1;
    }
    if (slot.pending_hits < 2) {
        step.message = "waiting until the write settles";
        return step;
    }
    if (slot.have && h == slot.hash) {
        step.message = "unchanged";
        return step;
    }
    const bool seen = std::find(slot.seen.begin(), slot.seen.end(), h) != slot.seen.end();
    if (slot.have && seen) {
        step.act = IronmanAct::Rollback;
        step.message = "rollback of " + hex64(h) + ", restoring " + hex64(slot.hash);
        return step;
    }
    slot.have = true;
    slot.hash = h;
    slot.bytes = bytes;
    slot.seen.push_back(h);
    if (static_cast<int>(slot.seen.size()) > kMaxSeen) slot.seen.erase(slot.seen.begin(), slot.seen.end() - kMaxSeen);
    const bool first = slot.seen.size() == 1;
    step.act = first ? IronmanAct::Baseline : IronmanAct::Adopted;
    step.message = first ? "baseline " + hex64(h) : "progress " + hex64(h);
    return step;
}

IronmanPoll ironman_poll(std::vector<std::pair<std::string, IronmanSlot>>& slots, const std::string& save_root, bool tracked_only_auto,
                         bool write_back) {
    IronmanPoll poll;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = fs_path(save_root);
    if (save_root.empty() || !fs::is_directory(root, ec)) {
        poll.lines = "save folder is not there";
        return poll;
    }
    fs::path canon = fs::weakly_canonical(root, ec);
    if (ec) canon = root;
    int seen_files = 0;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (seen_files > 200) break;
        std::error_code ie;
        if (it->is_symlink(ie) || !it->is_regular_file(ie)) continue;
        const fs::path abs = it->path();
        fs::path relp = abs.lexically_relative(root);
        std::string rel = fs_utf8(relp);
        if (rel.empty() || rel.find("..") != std::string::npos) continue;
        if (!tracked_name(rel, tracked_only_auto)) continue;
        const uintmax_t sz = it->file_size(ie);
        if (ie || sz < 16 || sz > kMaxSave) continue;
        fs::path real = fs::weakly_canonical(abs, ie);
        if (ie) continue;
        const std::string real_s = fs_utf8(real);
        const std::string canon_s = fs_utf8(canon);
        if (real_s.size() < canon_s.size() || real_s.compare(0, canon_s.size(), canon_s) != 0) continue;
        if (real_s.size() > canon_s.size() && real_s[canon_s.size()] != '/') continue;
        std::vector<uint8_t> bytes(static_cast<size_t>(sz));
        {
            // Windows will not rename or replace a file that is still open, so the read has to finish first.
            std::ifstream in(abs, std::ios::binary);
            in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!in) continue;
        }
        ++seen_files;
        IronmanSlot* slot = find_slot(slots, rel);
        if (!slot) {
            slots.push_back({rel, IronmanSlot{}});
            slot = &slots.back().second;
        }
        const IronmanStep step = ironman_note(*slot, bytes);
        if (step.act == IronmanAct::None && step.message.find("waiting") != std::string::npos) ++poll.waiting;
        if (step.act == IronmanAct::Baseline) ++poll.baseline;
        if (step.act == IronmanAct::Adopted) ++poll.adopted;
        if (step.act == IronmanAct::Rollback && !write_back) {
            slot->hash = fnv1a64(bytes.data(), bytes.size());
            slot->bytes = bytes;
            slot->pending_hash = slot->hash;
            slot->pending_hits = 2;
            ++poll.adopted;
            poll.lines += rel + ": save changed\n";
            continue;
        }
        if (step.act == IronmanAct::Rollback) {
            // note() leaves the adopted body in place on a rollback, so this is the copy to write back.
            if (slot->bytes.empty()) {
                poll.lines += rel + ": nothing stored to restore\n";
                continue;
            }
            const fs::path tmp = fs_path(fs_utf8(abs) + ".experiment-tmp");
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                out.write(reinterpret_cast<const char*>(slot->bytes.data()), static_cast<std::streamsize>(slot->bytes.size()));
                if (!out) {
                    poll.lines += rel + ": could not write the restore\n";
                    continue;
                }
            }
            if (!replace_file(tmp, abs, ie)) {
                std::error_code drop;
                fs::remove(tmp, drop);
                poll.lines += rel + ": could not replace the rolled-back save\n";
                continue;
            }
            ++poll.restored;
            poll.lines += rel + ": restored the later save\n";
            slot->pending_hash = slot->hash;
            slot->pending_hits = 2;
        }
    }
    return poll;
}

bool ironman_save(const std::vector<std::pair<std::string, IronmanSlot>>& slots, const std::string& dir, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(fs_path(dir), ec);
    if (ec) {
        if (err) *err = ec.message();
        return false;
    }
    const fs::path state = fs_path(dir) / "state.txt";
    const fs::path tmp = fs_path(dir) / "state.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << "v1\n" << slots.size() << "\n";
        for (size_t i = 0; i < slots.size(); ++i) {
            const auto& kv = slots[i];
            if (!kv.second.have) continue;
            const std::string snap = "snap-" + std::to_string(i) + ".bin";
            out << "S " << kv.first.size() << "\n" << kv.first << "\n";
            out << "H " << hex64(kv.second.hash) << "\n";
            out << "E " << kv.second.seen.size();
            for (uint64_t h : kv.second.seen) out << " " << hex64(h);
            out << "\nB " << snap << "\n";
            std::ofstream bin(fs_path(dir) / snap, std::ios::binary | std::ios::trunc);
            bin.write(reinterpret_cast<const char*>(kv.second.bytes.data()), static_cast<std::streamsize>(kv.second.bytes.size()));
            if (!bin) {
                if (err) *err = "could not write " + snap;
                return false;
            }
        }
        if (!out) {
            if (err) *err = "could not write state";
            return false;
        }
    }
    if (!replace_file(tmp, state, ec)) {
        if (err) *err = ec.message();
        return false;
    }
    return true;
}

bool ironman_load(std::vector<std::pair<std::string, IronmanSlot>>* slots, const std::string& dir, std::string* err) {
    slots->clear();
    std::ifstream in(fs_path(dir) / "state.txt", std::ios::binary);
    if (!in) return true;
    std::string ver;
    if (!std::getline(in, ver) || ver != "v1") {
        if (err) *err = "state version is not v1";
        return false;
    }
    std::string count_line;
    std::getline(in, count_line);
    while (in) {
        std::string tag;
        in >> tag;
        if (!in) break;
        if (tag != "S") {
            if (err) *err = "bad state tag";
            return false;
        }
        size_t len = 0;
        in >> len;
        in.get();
        if (len > 400) {
            if (err) *err = "path too long";
            return false;
        }
        std::string path(len, '\0');
        in.read(path.data(), static_cast<std::streamsize>(len));
        std::string nl;
        std::getline(in, nl);
        std::string htag;
        uint64_t hash = 0;
        in >> htag >> std::hex >> hash >> std::dec;
        if (htag != "H") {
            if (err) *err = "missing hash";
            return false;
        }
        std::string etag;
        size_t ns = 0;
        in >> etag >> ns;
        if (etag != "E" || ns > 1000) {
            if (err) *err = "bad seen list";
            return false;
        }
        IronmanSlot slot;
        slot.have = true;
        slot.hash = hash;
        for (size_t i = 0; i < ns; ++i) {
            uint64_t h = 0;
            in >> std::hex >> h >> std::dec;
            slot.seen.push_back(h);
        }
        std::string btag, snap;
        in >> btag >> snap;
        if (btag != "B" || snap.find("..") != std::string::npos || snap.find('/') != std::string::npos) {
            if (err) *err = "bad snapshot name";
            return false;
        }
        std::ifstream bin(fs_path(dir) / snap, std::ios::binary);
        bin.seekg(0, std::ios::end);
        const auto sz = bin.tellg();
        if (sz < 0 || static_cast<uint64_t>(sz) > kMaxSave) {
            if (err) *err = "snapshot missing";
            return false;
        }
        bin.seekg(0);
        slot.bytes.resize(static_cast<size_t>(sz));
        bin.read(reinterpret_cast<char*>(slot.bytes.data()), sz);
        if (!bin) {
            if (err) *err = "snapshot unreadable";
            return false;
        }
        if (fnv1a64(slot.bytes.data(), slot.bytes.size()) != slot.hash) {
            if (err) *err = "snapshot does not match its hash";
            return false;
        }
        slot.pending_hash = slot.hash;
        slot.pending_hits = 2;
        slots->push_back({path, std::move(slot)});
    }
    return true;
}

}  // namespace nxrt::games::fefw::experiment
