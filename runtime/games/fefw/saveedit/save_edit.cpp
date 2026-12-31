// SPDX-License-Identifier: GPL-3.0-or-later
#include "saveedit/save_edit.h"

#include <zstd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>

namespace nxrt::games::fefw::saveedit {
namespace {

constexpr size_t kMaxPayload = 64ull << 20;
constexpr uint8_t kZstdMagic[4] = {0x28, 0xB5, 0x2F, 0xFD};
constexpr int64_t kPtrBias = 32;

bool fail(std::string* err, const std::string& msg) {
    if (err) *err = msg;
    return false;
}

uint32_t rd32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint16_t rd16(const uint8_t* p) {
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}
int16_t rd16s(const uint8_t* p) {
    int16_t v;
    std::memcpy(&v, p, 2);
    return v;
}
void wr32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }
void wr16(uint8_t* p, uint16_t v) { std::memcpy(p, &v, 2); }

bool rd32_at(const std::vector<uint8_t>& b, int64_t at, uint32_t* v) {
    if (at < 0 || static_cast<size_t>(at) + 4 > b.size()) return false;
    *v = rd32(b.data() + at);
    return true;
}
int64_t ptr_of(uint32_t v) { return static_cast<int64_t>(v & 0xFFFFFFu) - kPtrBias; }
uint32_t ptr_word(uint32_t old_word, int64_t target) {
    return (old_word & 0xFF000000u) | (static_cast<uint32_t>(target + kPtrBias) & 0xFFFFFFu);
}

uint32_t fnv1a32(const uint8_t* p, size_t n) {
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 0x01000193u;
    return h;
}
uint32_t fnv1_32(const uint8_t* p, size_t n) {
    uint32_t h = 0x811C9DC5u;
    for (size_t i = 0; i < n; ++i) h = (h * 0x01000193u) ^ p[i];
    return h;
}
uint32_t fnv1_32(const std::vector<uint8_t>& b) { return fnv1_32(b.data(), b.size()); }

uint32_t name_hash(const char* s) {
    return fnv1_32(reinterpret_cast<const uint8_t*>(s), std::strlen(s));
}

struct Block {
    std::string name;
    uint32_t hash = 0;
    int64_t at = 0;
    int64_t start = 0;
    int64_t end = 0;
};

const char* kBlockNames[] = {
    "Header", "GameSound", "GameSchedule", "GameUserData", "HubData", "GmapSpotMgr", "GmapTroopMgr", "GameGmapData",
    "GameRestartData", "SubquestData", "SideStoryData", "Calendar", "RecommendData", "Random", "UnitPool", "RidePool",
    "LegionPool", "Transporter", "HubSeq", "Data",
};

bool parse_blocks(const std::vector<uint8_t>& b, std::vector<Block>* out, std::string* err) {
    if (out) out->clear();
    if (b.size() < 12) return fail(err, "payload is too small to be a slot");
    uint32_t ver = 0;
    if (!rd32_at(b, 0, &ver)) return fail(err, "payload is too small to be a slot");
    const int64_t table = ptr_of(ver);
    if (table <= 0 || static_cast<size_t>(table) >= b.size()) return fail(err, "the block table pointer is outside the payload");
    std::vector<Block> blocks;
    for (int64_t i = table; static_cast<size_t>(i) + 8 <= b.size(); i += 8) {
        uint32_t nh = 0, pw = 0;
        if (!rd32_at(b, i, &nh) || !rd32_at(b, i + 4, &pw)) break;
        const int64_t start = ptr_of(pw);
        if (start < 4 || static_cast<size_t>(start) + 4 >= b.size()) continue;
        uint32_t endw = 0;
        if (!rd32_at(b, start, &endw)) continue;
        const int64_t end = ptr_of(endw);
        if (end <= start || static_cast<size_t>(end) > b.size()) continue;
        Block blk;
        blk.hash = nh;
        blk.at = i;
        blk.start = start;
        blk.end = end;
        blk.name = "#" + std::to_string(nh);
        for (const char* name : kBlockNames) {
            if (name_hash(name) == nh) {
                blk.name = name;
                break;
            }
        }
        blocks.push_back(std::move(blk));
    }
    if (blocks.empty()) return fail(err, "the payload has no block table");
    std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& c) { return a.start < c.start; });
    if (out) *out = std::move(blocks);
    return true;
}

const Block* find_block(const std::vector<Block>& blocks, const char* name) {
    for (const Block& b : blocks)
        if (b.name == name) return &b;
    return nullptr;
}

int64_t user_data_at(const std::vector<uint8_t>& b, const std::vector<Block>& blocks) {
    const Block* blk = find_block(blocks, "GameUserData");
    if (!blk || static_cast<size_t>(blk->start) + 4 + 19 > b.size()) return -1;
    if (b[static_cast<size_t>(blk->start) + 4] != 23) return -1;
    return blk->start + 4;
}

// ---- object tree: lists can grow, and every pointer is rewritten, then the tree is read back ----

struct Node {
    int64_t start = 0;
    int64_t end = 0;
    bool is_struct = false;
    int parent = -1;
    bool leaf = false;
};
struct Ref {
    int64_t at = 0;
    int64_t target = 0;
    bool is_end = false;
    int owner = 0;
};

class Tree {
public:
    std::vector<uint8_t> payload;
    std::vector<Node> nodes;
    std::vector<Ref> refs;
    std::vector<int64_t> u_starts;
    std::vector<int64_t> u_ends;
    std::string error;
    bool ok = false;

    static Tree read(std::vector<uint8_t> payload) {
        Tree t;
        t.payload = std::move(payload);
        t.ok = t.build();
        return t;
    }

    uint32_t u32(int64_t at) const {
        uint32_t v = 0;
        rd32_at(payload, at, &v);
        return v;
    }
    bool in_range(int64_t at, int64_t n = 4) const {
        return at >= 0 && n >= 0 && static_cast<size_t>(at) + static_cast<size_t>(n) <= payload.size();
    }

    int node_at(int64_t start) const {
        for (int i = 0; i < static_cast<int>(nodes.size()); ++i)
            if (nodes[static_cast<size_t>(i)].start == start) return i;
        return -1;
    }

    bool ancestor(int node, int of) const {
        int i = of;
        int guard = 0;
        while (i >= 0 && guard++ < 100000) {
            if (i == node) return true;
            i = nodes[static_cast<size_t>(i)].parent;
        }
        return false;
    }

    std::vector<uint8_t> splice(int owner, int64_t at, int64_t length, const std::vector<uint8_t>& insert, std::string* err) const {
        if (owner < 0 || owner >= static_cast<int>(nodes.size())) {
            fail(err, "the edited object is not in the tree");
            return {};
        }
        const Node& node = nodes[static_cast<size_t>(owner)];
        const int64_t delta = static_cast<int64_t>(insert.size()) - length;
        const int64_t stop = at + length;
        if (delta & 3) {
            fail(err, "a list edit changed the size by a number of bytes that is not a multiple of 4");
            return {};
        }
        const int64_t limit = node.is_struct ? ptr_of(u32(node.start)) : node.end;
        if (at < node.start + 4 || stop > limit) {
            fail(err, "the edit sits outside the object's own bytes");
            return {};
        }
        for (const Node& n : nodes) {
            if ((n.start < at && at < n.end && n.end < stop) || (at < n.start && n.start < stop && stop < n.end)) {
                fail(err, "the edit cuts through another object");
                return {};
            }
        }
        std::vector<uint8_t> neu(payload.size() + static_cast<size_t>(delta));
        std::memcpy(neu.data(), payload.data(), static_cast<size_t>(at));
        if (!insert.empty()) std::memcpy(neu.data() + at, insert.data(), insert.size());
        const size_t tail = payload.size() - static_cast<size_t>(stop);
        if (tail) std::memcpy(neu.data() + at + insert.size(), payload.data() + stop, tail);
        for (const Ref& r : refs) {
            if (at <= r.at && r.at < stop) continue;
            const int64_t pos = r.at >= stop ? r.at + delta : r.at;
            int64_t target = r.target;
            if (at < target && target < stop) {
                fail(err, "a pointer aims into the bytes being replaced");
                return {};
            }
            if (target > stop || (target == stop && (!r.is_end || ancestor(r.owner, owner)))) target += delta;
            if (pos < 0 || static_cast<size_t>(pos) + 4 > neu.size()) {
                fail(err, "a rewritten pointer fell outside the payload");
                return {};
            }
            const uint32_t old = rd32(neu.data() + pos);
            wr32(neu.data() + pos, ptr_word(old, target));
        }
        Tree check = Tree::read(neu);
        if (!check.ok) {
            fail(err, check.error.empty() ? "the edited save did not read back" : check.error);
            return {};
        }
        auto mapped = [&](int64_t x) { return x < stop ? x : x + delta; };
        std::vector<std::pair<int64_t, int64_t>> want;
        for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
            const Node& n = nodes[static_cast<size_t>(i)];
            if (n.start < at || n.start >= stop) {
                int64_t end = n.end;
                if (n.end > stop || (n.end == stop && ancestor(i, owner))) end = n.end + delta;
                want.emplace_back(mapped(n.start), end);
            }
        }
        std::vector<std::pair<int64_t, int64_t>> have;
        have.reserve(check.nodes.size());
        for (const Node& n : check.nodes) have.emplace_back(n.start, n.end);
        auto has = [](const std::vector<std::pair<int64_t, int64_t>>& v, std::pair<int64_t, int64_t> k) {
            return std::find(v.begin(), v.end(), k) != v.end();
        };
        for (const auto& w : want) {
            if (!has(have, w)) {
                fail(err, "the edited save did not read back with the same objects; nothing was changed");
                return {};
            }
        }
        const int64_t inserted_end = at + static_cast<int64_t>(insert.size());
        for (const auto& h : have) {
            if (!has(want, h) && (h.first < at || h.second > inserted_end)) {
                fail(err, "the edited save grew an unexpected object; nothing was changed");
                return {};
            }
        }
        return neu;
    }

private:
    bool fail_t(const std::string& msg) {
        error = msg;
        return false;
    }
    bool is_unit(int64_t at, int64_t end) const {
        if (end - at < 84 || !in_range(at, 76)) return false;
        if (rd16(payload.data() + at + 4) != 36) return false;
        if (!in_range(at + 72)) return false;
        const uint32_t v = u32(at + 72);
        const int64_t q = ptr_of(v);
        return (v >> 24) == 0 && q > at + 76 && q + 8 <= end && (q & 3) == 0 && in_range(q) && u32(q) == 0xFFFFFFFFu;
    }
    bool crosses(int64_t start, int64_t end) const {
        auto lower = std::lower_bound(u_starts.begin(), u_starts.end(), start + 1);
        for (auto it = lower; it != u_starts.end() && *it < end; ++it) {
            const size_t i = static_cast<size_t>(it - u_starts.begin());
            if (u_ends[i] > end) return true;
        }
        if (lower == u_starts.begin()) return false;
        auto it = lower;
        for (int n = 0; n < 64 && it != u_starts.begin(); ++n) {
            --it;
            const size_t i = static_cast<size_t>(it - u_starts.begin());
            if (u_starts[i] < start && start < u_ends[i] && u_ends[i] < end) return true;
        }
        return false;
    }
    bool is_struct(int64_t at, int64_t limit) const {
        if (!in_range(at)) return false;
        const uint32_t v = u32(at);
        const uint32_t cnt = v >> 24;
        const int64_t base = ptr_of(v);
        if (cnt < 1 || cnt >= 64 || base <= at || (base & 3) || base + 8 * static_cast<int64_t>(cnt) > limit) return false;
        if (!in_range(base, 8 * static_cast<int64_t>(cnt))) return false;
        for (uint32_t i = 0; i < cnt; ++i) {
            const uint32_t m = u32(base + 8 * static_cast<int64_t>(i) + 4);
            const int64_t t = ptr_of(m);
            if ((m >> 24) || t <= at || t >= base || (t & 3)) return false;
        }
        return true;
    }
public:
    static bool is_embedded(const std::vector<uint8_t>& p, int64_t at, int64_t end) {
        if (at + 12 > end || at < 0 || static_cast<size_t>(at) + 12 > p.size()) return false;
        const uint32_t v = rd32(p.data() + at + 4);
        if (v != kSlotMagic) return rd32(p.data() + at + 8) == kSlotMagic;
        return true;
    }
    static bool is_map(const std::vector<uint8_t>& p, int64_t at, int64_t end) {
        if (end - at < 12 || static_cast<size_t>(at) + 7 > p.size() || p[static_cast<size_t>(at) + 4] != 0) return false;
        const int n = rd16(p.data() + at + 5);
        int64_t i = at + 7;
        for (int k = 0; k < n; ++k) {
            i += 4;
            if (i >= end || static_cast<size_t>(i) >= p.size()) return false;
            i += p[static_cast<size_t>(i)] == 0xFF ? 5 : 1;
        }
        if (n > 5) return end - i >= 0 && end - i <= 4;
        return false;
    }
    static bool is_convoy(const std::vector<uint8_t>& p, int64_t at, int64_t end) {
        if (end - at < 8 || static_cast<size_t>(at) + 7 > p.size() || p[static_cast<size_t>(at) + 4] != 1) return false;
        const int n = rd16(p.data() + at + 5);
        int64_t i = at + 7;
        for (int k = 0; k < n; ++k) {
            if (i + 2 > end || static_cast<size_t>(i) + 2 > p.size()) return false;
            const int q = rd16(p.data() + i);
            i += 2;
            if (!q) continue;
            if (i >= end || static_cast<size_t>(i) >= p.size()) return false;
            const uint8_t tag = p[static_cast<size_t>(i)];
            i += tag == 65 ? 5 : tag == 97 ? 13 : (end - i);
            if (i > end) return false;
        }
        return end - i >= 0 && end - i < 4;
    }
    void walk_unit(int64_t at, int64_t end, int index) {
        const int64_t q = ptr_of(u32(at + 72));
        nodes.push_back(Node{at + 72, q, false, index, true});
        refs.push_back(Ref{at + 72, q, true, static_cast<int>(nodes.size()) - 1});
        int64_t cur = q + 8;
        while (cur + 4 <= end && in_range(cur)) {
            const uint32_t v = u32(cur);
            const int64_t t = ptr_of(v);
            if ((v >> 24) == 0 && cur + 4 <= t && t <= end && (t & 3) == 0) {
                nodes.push_back(Node{cur, t, false, index, true});
                refs.push_back(Ref{cur, t, true, static_cast<int>(nodes.size()) - 1});
                cur = t;
                continue;
            }
            break;
        }
    }
    int64_t scan(int64_t at, int64_t end, int parent, const std::unordered_map<int64_t, uint32_t>* members) {
        const uint32_t header = name_hash("Header");
        const uint32_t subquest = name_hash("SubquestData");
        int guard = 0;
        while (at + 4 <= end) {
            if (++guard > 2000000) {
                error = "the object walk did not finish";
                return -1;
            }
            if (!in_range(at)) {
                error = "the object walk left the payload";
                return -1;
            }
            const uint32_t v = u32(at);
            const int64_t t = ptr_of(v);
            if (members && members->count(at)) {
                const uint32_t h = members->at(at);
                const bool leaf_block = parent == 0 && (h == header || h == subquest);
                const int64_t next = walk(at, end, parent, leaf_block);
                if (next < 0) return -1;
                if (next <= at) return fail_walk();
                at = next;
                continue;
            }
            const bool bad = (v >> 24) != 0 || t < at + 4 || t > end || (t & 3) != 0 || crosses(at, t);
            if (bad && ((v >> 24) == 0 || !is_struct(at, end))) {
                at += 4;
            } else {
                const int64_t next = walk(at, end, parent, false);
                if (next < 0) return -1;
                if (next <= at) return fail_walk();
                at = next;
            }
        }
        return at;
    }
    int64_t fail_walk() {
        error = "the object walk did not advance";
        return -1;
    }
    int64_t walk(int64_t at, int64_t limit, int parent, bool leaf_block) {
        if (at & 3) return (error = "an object is not aligned", static_cast<int64_t>(-1));
        if (!in_range(at)) return (error = "an object starts outside the payload", static_cast<int64_t>(-1));
        const uint32_t v = u32(at);
        const int index = static_cast<int>(nodes.size());
        if (v >> 24) {
            const uint32_t cnt = v >> 24;
            const int64_t base = ptr_of(v);
            if (cnt >= 64 || base + 8 * static_cast<int64_t>(cnt) > limit || base < at + 4 || !in_range(base, 8 * static_cast<int64_t>(cnt))) {
                error = "a struct pointer is outside its parent";
                return -1;
            }
            nodes.push_back(Node{at, base + 8 * static_cast<int64_t>(cnt), true, parent, false});
            refs.push_back(Ref{at, base, false, index});
            std::unordered_map<int64_t, uint32_t> members;
            for (uint32_t i = 0; i < cnt; ++i) {
                const int64_t slot = base + 8 * static_cast<int64_t>(i);
                const int64_t m = ptr_of(u32(slot + 4));
                refs.push_back(Ref{slot + 4, m, false, index});
                members.emplace(m, u32(slot));
            }
            if (scan(at + 4, base, index, &members) != base) {
                if (error.empty()) error = "a struct runs past its member table";
                return -1;
            }
            return base + 8 * static_cast<int64_t>(cnt);
        }
        const int64_t q = ptr_of(v);
        if (q < at + 4 || q > limit) {
            error = "an end pointer is outside its parent";
            return -1;
        }
        const bool unit = is_unit(at, q);
        const bool leaf = unit || leaf_block || is_embedded(payload, at, q) || is_map(payload, at, q) || is_convoy(payload, at, q);
        nodes.push_back(Node{at, q, false, parent, leaf && !unit});
        refs.push_back(Ref{at, q, true, index});
        if (unit) walk_unit(at, q, index);
        else if (!leaf) {
            if (scan(at + 4, q, index, nullptr) < 0) return -1;
        }
        return q;
    }
    bool build() {
        const int64_t n = static_cast<int64_t>(payload.size());
        if (n < 84) return fail_t("payload is too small to walk");
        for (int64_t i = 0; i + 84 <= n; i += 4) {
            if (!in_range(i)) break;
            const uint32_t v = u32(i);
            if (v >> 24) continue;
            const int64_t p = ptr_of(v);
            if (p <= n && (p & 3) == 0 && is_unit(i, p)) {
                u_starts.push_back(i);
                u_ends.push_back(p);
            }
        }
        const int64_t end = walk(0, n, -1, false);
        if (end < 0) return false;
        if (end != n) return fail_t("the save's objects do not cover the payload");
        return true;
    }
};

std::vector<uint8_t> replace_content(const Tree& tree, int64_t obj_start, std::vector<uint8_t> body, std::string* err) {
    const int node = tree.node_at(obj_start);
    if (node < 0) {
        fail(err, "no object at the edited list");
        return {};
    }
    for (const Node& n : tree.nodes) {
        if (n.parent == node) {
            fail(err, "the edited list holds other objects");
            return {};
        }
    }
    while (body.size() & 3) body.push_back(0);
    const Node& n = tree.nodes[static_cast<size_t>(node)];
    const int64_t length = n.end - n.start - 4;
    if (length < 0) {
        fail(err, "the edited object is empty");
        return {};
    }
    return tree.splice(node, n.start + 4, length, body, err);
}

struct ItemRaw {
    uint32_t id = 0;
    bool forged = false;
    bool magic = false;
    std::array<uint8_t, 8> extra{};
};

bool read_items(const std::vector<uint8_t>& b, int64_t sec, int64_t end, std::vector<ItemRaw>* out, std::string* err) {
    out->clear();
    if (sec < 0 || end < sec || static_cast<size_t>(sec) + 7 > b.size()) return fail(err, "the item list is outside the unit");
    const int nrm = b[static_cast<size_t>(sec) + 5];
    const int mgc = b[static_cast<size_t>(sec) + 6];
    int64_t i = sec + 7;
    for (int k = 0; k < nrm + mgc; ++k) {
        if (i + 5 > end || static_cast<size_t>(i) + 5 > b.size()) return fail(err, "the item list is shorter than its count");
        const uint8_t tag = b[static_cast<size_t>(i)];
        if (tag != 0x41 && tag != 0x61) return fail(err, "the item list has an unknown entry");
        ItemRaw it;
        it.id = rd32(b.data() + i + 1);
        it.forged = tag == 0x61;
        it.magic = k >= nrm;
        if (it.forged) {
            if (i + 13 > end || static_cast<size_t>(i) + 13 > b.size()) return fail(err, "a forged item is cut off");
            std::memcpy(it.extra.data(), b.data() + i + 5, 8);
            i += 13;
        } else {
            i += 5;
        }
        out->push_back(it);
    }
    return true;
}

std::vector<uint8_t> item_bytes(const ItemRaw& it) {
    std::vector<uint8_t> b;
    if (it.forged) {
        b.push_back(0x61);
        uint8_t w[4];
        wr32(w, it.id);
        b.insert(b.end(), w, w + 4);
        b.insert(b.end(), it.extra.begin(), it.extra.end());
    } else {
        b.push_back(0x41);
        uint8_t w[4];
        wr32(w, it.id);
        b.insert(b.end(), w, w + 4);
    }
    return b;
}

struct UnitLoc {
    int64_t start = 0;
    int64_t end = 0;
    uint32_t person = 0;
    uint32_t klass = 0;
    int64_t sec = 0;   // first list pointer target (the byte 0xFFFFFFFF marker)
    std::vector<int64_t> sections;
    std::vector<Mastery> masteries;
    std::vector<ClassEntry> classes;
};

bool read_unit_at(const std::vector<uint8_t>& b, int64_t at, UnitLoc* u, std::string* err) {
    uint32_t endw = 0;
    if (!rd32_at(b, at, &endw)) return fail(err, "a unit record is outside the payload");
    const int64_t end = ptr_of(endw);
    if (end - at < 84 || static_cast<size_t>(end) > b.size() || !rd32_at(b, at + 72, &endw)) return fail(err, "a unit record is truncated");
    u->start = at;
    u->end = end;
    u->person = rd32(b.data() + at + 10);
    u->klass = rd32(b.data() + at + 14);
    u->sec = ptr_of(rd32(b.data() + at + 72));
    int64_t i = at + 76;
    if (static_cast<size_t>(i) >= b.size()) return fail(err, "a unit record is truncated");
    const int nm = b[static_cast<size_t>(i)];
    i += 1;
    u->masteries.clear();
    for (int k = 0; k < nm; ++k) {
        if (static_cast<size_t>(i) + 3 > b.size()) return fail(err, "a mastery list is truncated");
        Mastery m;
        m.index = b[static_cast<size_t>(i)];
        m.exp = rd16(b.data() + i + 1);
        u->masteries.push_back(m);
        i += 3;
    }
    if (static_cast<size_t>(i) >= b.size()) return fail(err, "a class list is truncated");
    int nc = b[static_cast<size_t>(i)];
    i += 1;
    if (u->sec > i) nc = std::max(0, std::min(nc, static_cast<int>((u->sec - i) / 6)));
    else nc = 0;
    u->classes.clear();
    for (int k = 0; k < nc; ++k) {
        if (static_cast<size_t>(i) + 6 > b.size()) return fail(err, "a class list is truncated");
        ClassEntry c;
        c.id = rd32(b.data() + i);
        c.value = b[static_cast<size_t>(i) + 4];
        c.flags = b[static_cast<size_t>(i) + 5];
        u->classes.push_back(c);
        i += 6;
    }
    u->sections.clear();
    int64_t cur = u->sec + 8;
    for (int n = 0; n < 16 && cur + 4 <= end; ++n) {
        uint32_t nw = 0;
        if (!rd32_at(b, cur, &nw)) break;
        const int64_t nxt = ptr_of(nw);
        if (nxt <= cur || nxt > end || (nxt & 3)) break;
        u->sections.push_back(cur);
        cur = nxt;
    }
    return true;
}

bool each_unit(const std::vector<uint8_t>& b, const std::vector<Block>& blocks, std::vector<UnitLoc>* out, std::string* err) {
    if (out) out->clear();
    const Block* pool = find_block(blocks, "UnitPool");
    if (!pool) return true;
    if (static_cast<size_t>(pool->start) + 8 > b.size()) return fail(err, "the unit pool is truncated");
    const int count = rd16(b.data() + pool->start + 6);
    int64_t at = pool->start + 8;
    for (int n = 0; n < count; ++n) {
        if (at >= pool->end) break;
        UnitLoc u;
        if (!read_unit_at(b, at, &u, err)) return false;
        if (u.end <= at) return fail(err, "a unit record does not advance");
        if (out) out->push_back(u);
        at = u.end;
    }
    return true;
}

bool unit_by_index(const std::vector<uint8_t>& b, int index, UnitLoc* u, std::string* err) {
    std::vector<Block> blocks;
    if (!parse_blocks(b, &blocks, err)) return false;
    std::vector<UnitLoc> units;
    if (!each_unit(b, blocks, &units, err)) return false;
    if (index < 0 || index >= static_cast<int>(units.size())) return fail(err, "that unit is not in this slot");
    *u = units[static_cast<size_t>(index)];
    return true;
}

bool skill_ids_at(const std::vector<uint8_t>& b, int64_t sec, int64_t end, std::vector<uint32_t>* ids, std::string* err) {
    ids->clear();
    if (static_cast<size_t>(sec) + 7 > b.size() || sec + 7 > end) return fail(err, "a skill list is truncated");
    const int n = rd16(b.data() + sec + 5);
    if (n < 0 || sec + 7 + static_cast<int64_t>(n) * 5 > end) return fail(err, "a skill list is shorter than its count");
    for (int i = 0; i < n; ++i) {
        const int64_t at = sec + 7 + static_cast<int64_t>(i) * 5;
        const uint8_t tag = b[static_cast<size_t>(at)];
        if (tag != 0x43 && tag != 0x41 && tag != 0x61) return fail(err, "a skill list has an unknown entry");
        ids->push_back(rd32(b.data() + at + 1));
    }
    return true;
}

struct ConvoySlot {
    int qty = 0;
    bool has = false;
    ItemRaw item;
};

bool read_convoy_at(const std::vector<uint8_t>& b, int64_t at, std::vector<ConvoySlot>* out, std::string* err) {
    out->clear();
    uint32_t endw = 0;
    if (!rd32_at(b, at, &endw) || static_cast<size_t>(at) + 7 > b.size()) return fail(err, "the convoy is outside the payload");
    const int64_t end = ptr_of(endw);
    const int n = rd16(b.data() + at + 5);
    int64_t i = at + 7;
    for (int k = 0; k < n; ++k) {
        if (i + 2 > end || static_cast<size_t>(i) + 2 > b.size()) return fail(err, "the convoy is shorter than its count");
        const int q = rd16(b.data() + i);
        i += 2;
        ConvoySlot s;
        s.qty = q;
        if (!q) {
            out->push_back(s);
            continue;
        }
        if (i >= end || static_cast<size_t>(i) >= b.size()) return fail(err, "a convoy row is cut off");
        const uint8_t tag = b[static_cast<size_t>(i)];
        if (tag != 0x41 && tag != 0x61) return fail(err, "a convoy row has an unknown item");
        if (static_cast<size_t>(i) + 5 > b.size()) return fail(err, "a convoy row is cut off");
        s.has = true;
        s.item.id = rd32(b.data() + i + 1);
        s.item.forged = tag == 0x61;
        if (s.item.forged) {
            if (i + 13 > end) return fail(err, "a forged convoy item is cut off");
            std::memcpy(s.item.extra.data(), b.data() + i + 5, 8);
            i += 13;
        } else {
            i += 5;
        }
        out->push_back(s);
    }
    return true;
}

int64_t convoy_at(const std::vector<uint8_t>& b, std::string* err) {
    std::vector<Block> blocks;
    if (!parse_blocks(b, &blocks, err)) return -2;
    const Block* blk = find_block(blocks, "Transporter");
    if (!blk) return -1;
    Tree tree = Tree::read(b);
    if (!tree.ok) {
        if (err) *err = tree.error.empty() ? "the save's objects did not read" : tree.error;
        return -2;
    }
    for (const Node& n : tree.nodes) {
        if (n.start >= blk->start && n.end <= blk->end && Tree::is_convoy(b, n.start, n.end)) return n.start;
    }
    return -1;
}

struct FlagLoc {
    int map = 0;
    int64_t map_start = 0;
    uint32_t hash = 0;
    int64_t value_at = 0;
    bool wide = false;
    int value = 0;
};

bool scan_flags(const std::vector<uint8_t>& b, std::vector<FlagLoc>* out, std::string* err) {
    if (out) out->clear();
    std::vector<Block> blocks;
    if (!parse_blocks(b, &blocks, err)) return false;
    const Block* blk = find_block(blocks, "GameUserData");
    if (!blk) return true;
    const uint8_t* p = b.data();
    for (int64_t i = blk->start; i + 7 <= blk->end && static_cast<size_t>(i) + 7 <= b.size();) {
        if (p[static_cast<size_t>(i) + 4] != 0) {
            i += 1;
            continue;
        }
        uint32_t endw = 0;
        if (!rd32_at(b, i, &endw)) break;
        const int64_t end = ptr_of(endw);
        const int n = rd16(p + i + 5);
        if (n == 0 || end <= i || end > blk->end) {
            i += 1;
            continue;
        }
        int64_t at = i + 7;
        std::vector<FlagLoc> flags;
        bool good = true;
        for (int k = 0; k < n; ++k) {
            if (at + 5 > end || static_cast<size_t>(at) + 5 > b.size()) {
                good = false;
                break;
            }
            FlagLoc fl;
            fl.map = out ? static_cast<int>(out->size()) : 0;
            fl.map_start = i;
            fl.hash = rd32(p + at);
            const uint8_t kind = p[static_cast<size_t>(at) + 4];
            if (kind == 0xFF) {
                if (at + 9 > end || static_cast<size_t>(at) + 9 > b.size()) {
                    good = false;
                    break;
                }
                int32_t wide = 0;
                std::memcpy(&wide, p + at + 5, 4);
                fl.wide = true;
                fl.value_at = at + 5;
                fl.value = wide;
                at += 9;
            } else {
                fl.wide = false;
                fl.value_at = at + 4;
                fl.value = kind;
                at += 5;
            }
            flags.push_back(fl);
        }
        if (good && end - at >= 0 && end - at <= 4) {
            if (out) out->insert(out->end(), flags.begin(), flags.end());
            i = at;
        } else {
            i += 1;
        }
    }
    return true;
}

bool find_supports(const std::vector<uint8_t>& b, const std::unordered_set<uint32_t>& known, std::vector<SupportRow>* rows,
                   std::vector<int64_t>* offsets, std::string* err) {
    if (rows) rows->clear();
    if (offsets) offsets->clear();
    if (known.size() < 64) return fail(err, "support points need the Save Editor's support_points.json (64 known pairs or more)");
    std::vector<Block> blocks;
    if (!parse_blocks(b, &blocks, err)) return false;
    const Block* blk = find_block(blocks, "GameUserData");
    if (!blk) return fail(err, "this slot has no player data");
    const int64_t start = blk->start;
    const int64_t stop = std::min(blk->end, static_cast<int64_t>(b.size())) - 11;
    std::vector<int64_t> hits;
    for (int64_t off = start; off < stop; ++off) {
        if (known.count(rd32(b.data() + off))) hits.push_back(off);
    }
    if (hits.size() < 64) return fail(err, "this slot has no support point table this build recognises");
    int phase_count[12] = {};
    for (int64_t off : hits) phase_count[(off - start) % 12] += 1;
    int phase = 0;
    for (int i = 1; i < 12; ++i)
        if (phase_count[i] > phase_count[phase]) phase = i;
    if (phase_count[phase] < 64) return fail(err, "this slot has no support point table this build recognises");
    std::vector<int64_t> aligned;
    for (int64_t off : hits)
        if ((off - start) % 12 == phase) aligned.push_back(off);
    if (aligned.empty()) return fail(err, "this slot has no support point table this build recognises");
    for (int64_t off = aligned.front(); off <= aligned.back(); off += 12) {
        const uint32_t h = rd32(b.data() + off);
        if (!known.count(h)) continue;
        SupportRow row;
        row.hash = h;
        row.points = rd32(b.data() + off + 4);
        row.extra = rd32(b.data() + off + 8);
        if (rows) rows->push_back(row);
        if (offsets) offsets->push_back(off);
    }
    if ((rows && rows->empty()) || (offsets && offsets->empty())) return fail(err, "this slot has no support point table this build recognises");
    return true;
}

bool accept(std::vector<uint8_t> next, std::string* err) {
    std::vector<Block> blocks;
    if (!parse_blocks(next, &blocks, err)) return false;
    std::vector<UnitLoc> units;
    return each_unit(next, blocks, &units, err);
}

void fix_embedded_hashes(std::vector<uint8_t>& b) {
    const uint8_t magic[4] = {static_cast<uint8_t>(kSlotMagic), static_cast<uint8_t>(kSlotMagic >> 8),
                              static_cast<uint8_t>(kSlotMagic >> 16), static_cast<uint8_t>(kSlotMagic >> 24)};
    std::vector<size_t> spots;
    for (size_t i = 0; i + 4 <= b.size(); ++i) {
        if (std::memcmp(b.data() + i, magic, 4) == 0) spots.push_back(i);
    }
    for (auto it = spots.rbegin(); it != spots.rend(); ++it) {
        const size_t at = *it;
        if (at + 16 > b.size()) continue;
        const uint32_t size = rd32(b.data() + at + 4);
        if (size > b.size() || at + 32 + static_cast<size_t>(size) > b.size()) continue;
        if (rd32(b.data() + at + 12) != 1) continue;
        wr32(b.data() + at + 8, fnv1_32(b.data() + at + 32, size));
    }
}

bool decompress_frame(const uint8_t* frame, size_t size, std::vector<uint8_t>* out, std::string* err) {
    out->clear();
    const unsigned long long n = ZSTD_getFrameContentSize(frame, size);
    if (n == ZSTD_CONTENTSIZE_ERROR) return fail(err, "the slot's compressed data is not a zstd frame");
    if (n != ZSTD_CONTENTSIZE_UNKNOWN) {
        if (n > kMaxPayload) return fail(err, "the slot decompresses past 64 MiB");
        out->resize(static_cast<size_t>(n));
        const size_t r = ZSTD_decompress(out->data(), out->size(), frame, size);
        if (ZSTD_isError(r) || r != n) {
            out->clear();
            return fail(err, "the slot's compressed data does not decode");
        }
        return true;
    }
    ZSTD_DStream* ds = ZSTD_createDStream();
    if (!ds) return fail(err, "out of memory decompressing the slot");
    struct Guard {
        ZSTD_DStream* ds;
        ~Guard() { ZSTD_freeDStream(ds); }
    } guard{ds};
    if (ZSTD_isError(ZSTD_initDStream(ds))) return fail(err, "the slot's compressed data does not decode");
    ZSTD_inBuffer in{frame, size, 0};
    std::vector<uint8_t> chunk(ZSTD_DStreamOutSize());
    size_t r = 1;
    while (in.pos < in.size || r != 0) {
        const size_t prev = in.pos;
        ZSTD_outBuffer ob{chunk.data(), chunk.size(), 0};
        r = ZSTD_decompressStream(ds, &ob, &in);
        if (ZSTD_isError(r) || out->size() + ob.pos > kMaxPayload) {
            out->clear();
            return fail(err, "the slot's compressed data does not decode");
        }
        out->insert(out->end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(ob.pos));
        if (in.pos == prev && ob.pos == 0) {
            out->clear();
            return fail(err, "the slot's compressed data does not decode");
        }
    }
    return true;
}

std::vector<uint8_t> encode_container(const std::vector<uint8_t>& header_in, const std::vector<uint8_t>& payload, std::string* err) {
    const size_t bound = ZSTD_compressBound(payload.size());
    std::vector<uint8_t> frame(bound);
    const size_t fn = ZSTD_compress(frame.data(), frame.size(), payload.data(), payload.size(), 3);
    if (ZSTD_isError(fn)) {
        fail(err, "the slot could not be compressed");
        return {};
    }
    frame.resize(fn);
    std::vector<uint8_t> header = header_in;
    if (header.size() < 0x124) {
        header.assign(0x124, 0);
        wr32(header.data(), kSlotMagic);
        wr32(header.data() + 4, 0xE0);
    }
    std::vector<uint8_t> out = header;
    out.insert(out.end(), frame.begin(), frame.end());
    if (payload.size() > 16 && payload[12] == 15 && out.size() > 40 && out[36] == 15) {
        out[38] = payload[14];
        out[39] = payload[15];
    } else if (header_in.size() < 0x124 && payload.size() > 16 && payload[12] == 15) {
        out[36] = 15;
        out[38] = payload[14];
        out[39] = payload[15];
    }
    wr32(out.data() + 0x100, static_cast<uint32_t>(out.size() - 0x104));
    wr32(out.data() + 0x104, kSlotMagic);
    wr32(out.data() + 0x108, static_cast<uint32_t>(fn));
    wr32(out.data() + 0x10C, fnv1_32(payload));
    wr32(out.data() + 0x110, 3);
    const uint32_t window = rd32(out.data() + 4);
    if (!window || static_cast<size_t>(window) > out.size() - 0x1F) {
        fail(err, "the slot header window is outside the file");
        return {};
    }
    wr32(out.data() + 8, fnv1a32(out.data() + 0x1F, window));
    return out;
}

Unit to_view(const std::vector<uint8_t>& b, const UnitLoc& loc, int index) {
    Unit u;
    u.index = index;
    u.person = loc.person;
    u.klass = loc.klass;
    u.level = b[static_cast<size_t>(loc.start) + 59];
    const int raw = rd16(b.data() + loc.start + 60);
    const int into = raw - (std::max(1, u.level) - 1) * 100;
    u.exp_into = (into >= 0 && into <= 99) ? into : (raw % 100);
    u.max_hp = rd16(b.data() + loc.start + 64);
    for (int i = 0; i < kStatCount; ++i) u.gains[static_cast<size_t>(i)] = rd16s(b.data() + loc.start + 37 + i * 2);
    u.masteries = loc.masteries;
    u.classes = loc.classes;
    if (!loc.sections.empty()) {
        uint32_t endw = rd32(b.data() + loc.sections[0]);
        std::vector<ItemRaw> items;
        std::string ignored;
        if (read_items(b, loc.sections[0], ptr_of(endw), &items, &ignored)) {
            for (const ItemRaw& it : items) {
                Item view;
                view.id = it.id;
                view.forged = it.forged;
                view.magic = it.magic;
                view.extra = it.extra;
                u.items.push_back(view);
            }
        }
        for (size_t s = 1; s < loc.sections.size(); ++s) {
            std::vector<uint32_t> ids;
            const int64_t end = ptr_of(rd32(b.data() + loc.sections[s]));
            if (!skill_ids_at(b, loc.sections[s], end, &ids, &ignored)) break;
            u.skills.push_back(std::move(ids));
        }
    }
    return u;
}

}  // namespace

const char* stat_name(int index) {
    static const char* kNames[kStatCount] = {"hp", "str", "mag", "dex", "spd", "lck", "def", "res", "cha"};
    if (index < 0 || index >= kStatCount) return "stat";
    return kNames[index];
}
const char* lord_name(int route) {
    switch (route) {
        case 1: return "Cai";
        case 2: return "Dietrich";
        case 3: return "Theodora";
        case 4: return "Leda";
        case 9: return "Eshmel";
        default: return "";
    }
}
const char* skill_list_name(int index) {
    static const char* kNames[] = {"Equipped arts", "Equipped skills", "List 3", "Arts known", "List 5", "Learned"};
    if (index < 0 || index >= 6) return "Skills";
    return kNames[index];
}
bool is_slot_name(const std::string& name) {
    if (name.empty() || name.find('.') != std::string::npos) return false;
    return name == "Auto" || name.rfind("Chapter_", 0) == 0 || name.rfind("Route_", 0) == 0 || name.rfind("Part_", 0) == 0;
}

Save Save::from_payload(std::vector<uint8_t> payload, std::string* err) {
    Save s;
    std::string local;
    if (!parse_blocks(payload, nullptr, &local)) {
        s.error_ = local;
        if (err) *err = local;
        return s;
    }
    s.payload_ = std::move(payload);
    s.ok_ = true;
    return s;
}

Save Save::open_bytes(const uint8_t* data, size_t size, std::string* err) {
    Save s;
    auto bad = [&](const std::string& msg) {
        s.error_ = msg;
        if (err) *err = msg;
        return s;
    };
    if (!data || size < 0x124 || size > kMaxPayload + 0x1000) return bad("not a Fortune's Weave slot");
    if (rd32(data) != kSlotMagic || rd32(data + 0x104) != kSlotMagic) return bad("not a Fortune's Weave slot");
    const uint32_t window = rd32(data + 4);
    if (!window || window > size - 0x1F) return bad("the slot header checksum window is outside the file");
    if (fnv1a32(data + 0x1F, window) != rd32(data + 8)) return bad("the slot header checksum does not match");
    const uint32_t frame_len = rd32(data + 0x108);
    if (!frame_len || rd32(data + 0x110) != 3) return bad("the slot is not a zstd save");
    const uint8_t* end = data + size;
    const uint8_t* at = std::search(data + 0x124, end, kZstdMagic, kZstdMagic + 4);
    if (at == end) return bad("the slot has no zstd frame");
    const size_t zstd_at = static_cast<size_t>(at - data);
    if (frame_len > size - zstd_at) return bad("the slot's compressed length runs past the file");
    if (ZSTD_findFrameCompressedSize(at, frame_len) != frame_len) return bad("the slot's compressed length does not match the frame");
    std::vector<uint8_t> payload;
    std::string local;
    if (!decompress_frame(at, frame_len, &payload, &local)) return bad(local);
    if (fnv1_32(payload) != rd32(data + 0x10C)) return bad("the slot payload checksum does not match");
    if (!parse_blocks(payload, nullptr, &local)) return bad(local);
    s.payload_ = std::move(payload);
    s.header_.assign(data, data + zstd_at);
    s.ok_ = true;
    return s;
}

Save Save::open_file(const std::string& path, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
#if defined(_WIN32)
    const fs::path p = fs::u8path(path);
#else
    const fs::path p(path);
#endif
    const auto n = fs::file_size(p, ec);
    if (ec || n > kMaxPayload + 0x1000) {
        Save s;
        s.error_ = ec ? "could not open " + path : "the slot file is an unexpected size";
        if (err) *err = s.error_;
        return s;
    }
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        Save s;
        s.error_ = "could not open " + path;
        if (err) *err = s.error_;
        return s;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(n));
    if (n && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        Save s;
        s.error_ = "could not read " + path;
        if (err) *err = s.error_;
        return s;
    }
    return open_bytes(bytes.data(), bytes.size(), err);
}

Player Save::player() const {
    Player p;
    std::vector<Block> blocks;
    if (!parse_blocks(payload_, &blocks, nullptr)) return p;
    const int64_t ud = user_data_at(payload_, blocks);
    if (ud >= 0 && static_cast<size_t>(ud) + 19 <= payload_.size()) {
        p.present = true;
        p.route = payload_[static_cast<size_t>(ud) + 3];
        p.part = payload_[static_cast<size_t>(ud) + 4];
        p.chapter = payload_[static_cast<size_t>(ud) + 5];
        p.gold = rd32(payload_.data() + ud + 6);
        p.renown = rd32(payload_.data() + ud + 10);
        p.karma = rd32(payload_.data() + ud + 15);
    }
    if (payload_.size() > 16 && payload_[12] == 15) {
        p.has_run = true;
        p.playthrough = payload_[13];
        p.mode = payload_[14];
        p.difficulty = payload_[15];
    }
    return p;
}

std::vector<Unit> Save::units() const {
    std::vector<Unit> out;
    std::vector<Block> blocks;
    std::vector<UnitLoc> locs;
    if (!parse_blocks(payload_, &blocks, nullptr) || !each_unit(payload_, blocks, &locs, nullptr)) return out;
    for (int i = 0; i < static_cast<int>(locs.size()); ++i) out.push_back(to_view(payload_, locs[static_cast<size_t>(i)], i));
    return out;
}

std::vector<SupportRow> Save::supports(const std::unordered_set<uint32_t>& known) const {
    std::vector<SupportRow> rows;
    find_supports(payload_, known, &rows, nullptr, nullptr);
    return rows;
}

std::vector<FlagRow> Save::flags() const {
    std::vector<FlagLoc> locs;
    std::vector<FlagRow> rows;
    if (!scan_flags(payload_, &locs, nullptr)) return rows;
    for (const FlagLoc& fl : locs) {
        FlagRow row;
        row.map = fl.map;
        row.hash = fl.hash;
        row.value = fl.value;
        row.wide = fl.wide;
        rows.push_back(row);
    }
    return rows;
}

std::vector<ConvoyRow> Save::convoy() const {
    std::vector<ConvoyRow> rows;
    std::string err;
    const int64_t at = convoy_at(payload_, &err);
    if (at < 0) return rows;
    std::vector<ConvoySlot> slots;
    if (!read_convoy_at(payload_, at, &slots, &err)) return rows;
    for (int i = 0; i < static_cast<int>(slots.size()); ++i) {
        ConvoyRow row;
        row.slot = i;
        row.qty = slots[static_cast<size_t>(i)].qty;
        row.has_item = slots[static_cast<size_t>(i)].has;
        row.id = slots[static_cast<size_t>(i)].item.id;
        row.forged = slots[static_cast<size_t>(i)].item.forged;
        row.extra = slots[static_cast<size_t>(i)].item.extra;
        rows.push_back(row);
    }
    return rows;
}

bool Save::tree_ok(std::string* err) const {
    Tree t = Tree::read(payload_);
    if (!t.ok && err) *err = t.error;
    return t.ok;
}

std::vector<std::string> Save::blocks() const {
    std::vector<Block> blocks;
    std::vector<std::string> names;
    if (!parse_blocks(payload_, &blocks, nullptr)) return names;
    for (const Block& b : blocks) names.push_back(b.name);
    return names;
}

bool Save::set_gold(uint32_t value, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (value > kMaxGold) return fail(err, "gold is above 9999999");
    std::vector<uint8_t> next = payload_;
    std::vector<Block> blocks;
    if (!parse_blocks(next, &blocks, err)) return false;
    const int64_t ud = user_data_at(next, blocks);
    if (ud < 0) return fail(err, "this slot has no gold field");
    wr32(next.data() + ud + 6, value);
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}
bool Save::set_renown(uint32_t value, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (value > kMaxRenown) return fail(err, "renown exp is above 999999");
    std::vector<uint8_t> next = payload_;
    std::vector<Block> blocks;
    if (!parse_blocks(next, &blocks, err)) return false;
    const int64_t ud = user_data_at(next, blocks);
    if (ud < 0) return fail(err, "this slot has no renown field");
    wr32(next.data() + ud + 10, value);
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}
bool Save::set_karma(uint32_t value, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (value > kMaxKarma) return fail(err, "karma is above 999999");
    std::vector<uint8_t> next = payload_;
    std::vector<Block> blocks;
    if (!parse_blocks(next, &blocks, err)) return false;
    const int64_t ud = user_data_at(next, blocks);
    if (ud < 0) return fail(err, "this slot has no karma field");
    wr32(next.data() + ud + 15, value);
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}
bool Save::set_run(int playthrough, int difficulty, int mode, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (playthrough < 0 || playthrough > 255 || difficulty < 0 || difficulty > 255 || mode < 0 || mode > 255)
        return fail(err, "playthrough, difficulty and mode are each a byte");
    if (payload_.size() <= 16 || payload_[12] != 15) return fail(err, "this slot has no run-settings header");
    std::vector<uint8_t> next = payload_;
    next[13] = static_cast<uint8_t>(playthrough);
    next[14] = static_cast<uint8_t>(mode);
    next[15] = static_cast<uint8_t>(difficulty);
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}
bool Save::set_level_exp(int unit, int level, int exp_into, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (level < 1 || level > 99) return fail(err, "level must be from 1 to 99");
    if (exp_into < 0 || exp_into > 99) return fail(err, "EXP into the level must be from 0 to 99");
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    std::vector<uint8_t> next = payload_;
    next[static_cast<size_t>(loc.start) + 59] = static_cast<uint8_t>(level);
    wr16(next.data() + loc.start + 60, static_cast<uint16_t>((level - 1) * 100 + exp_into));
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}
bool Save::set_gains(int unit, const std::array<int16_t, kStatCount>& gains, bool adjust_max_hp, std::string* err) {
    if (!ok_) return fail(err, error_);
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    std::vector<uint8_t> next = payload_;
    const int16_t old_hp = rd16s(next.data() + loc.start + 37);
    for (int i = 0; i < kStatCount; ++i) wr16(next.data() + loc.start + 37 + i * 2, static_cast<uint16_t>(gains[static_cast<size_t>(i)]));
    if (adjust_max_hp) {
        int hp = static_cast<int>(rd16(next.data() + loc.start + 64)) + (static_cast<int>(gains[0]) - static_cast<int>(old_hp));
        if (hp < 1) hp = 1;
        if (hp > 9999) hp = 9999;
        wr16(next.data() + loc.start + 64, static_cast<uint16_t>(hp));
    }
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}
bool Save::set_max_hp(int unit, int hp, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (hp < 1 || hp > 9999) return fail(err, "max HP must be from 1 to 9999");
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    std::vector<uint8_t> next = payload_;
    wr16(next.data() + loc.start + 64, static_cast<uint16_t>(hp));
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_classes(int unit, const std::vector<Mastery>& masteries, const std::vector<ClassEntry>& classes, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (masteries.size() > 64 || classes.size() > 64) return fail(err, "too many class or mastery rows");
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    Tree tree = Tree::read(payload_);
    if (!tree.ok) return fail(err, tree.error.empty() ? "this slot's objects did not read, so a class list cannot grow" : tree.error);
    std::vector<uint8_t> body;
    body.push_back(static_cast<uint8_t>(masteries.size()));
    for (const Mastery& m : masteries) {
        body.push_back(m.index);
        uint8_t w[2];
        wr16(w, m.exp);
        body.insert(body.end(), w, w + 2);
    }
    body.push_back(static_cast<uint8_t>(classes.size()));
    for (const ClassEntry& c : classes) {
        uint8_t w[4];
        wr32(w, c.id);
        body.insert(body.end(), w, w + 4);
        body.push_back(c.value);
        body.push_back(c.flags);
    }
    std::vector<uint8_t> next = replace_content(tree, loc.start + 72, std::move(body), err);
    if (next.empty()) return false;
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_class(int unit, uint32_t class_id, std::string* err) {
    if (!ok_) return fail(err, error_);
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    bool owned = false;
    for (const ClassEntry& c : loc.classes)
        if (c.id == class_id) owned = true;
    if (!owned) {
        auto classes = loc.classes;
        classes.push_back(ClassEntry{class_id, 0, 4});
        if (!set_classes(unit, loc.masteries, classes, err)) return false;
        if (!unit_by_index(payload_, unit, &loc, err)) return false;
    }
    std::vector<uint8_t> next = payload_;
    wr32(next.data() + loc.start + 14, class_id);
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_items(int unit, const std::vector<Item>& items, std::string* err) {
    if (!ok_) return fail(err, error_);
    int normals = 0, forged = 0;
    for (const Item& it : items) (it.magic ? forged : normals) += 1;
    if (normals > 255 || forged > 255) return fail(err, "too many carried items");
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    if (loc.sections.empty()) return fail(err, "the unit has no inventory");
    Tree tree = Tree::read(payload_);
    if (!tree.ok) return fail(err, tree.error.empty() ? "this slot's objects did not read, so the inventory cannot change size" : tree.error);
    std::vector<uint8_t> body{0, static_cast<uint8_t>(normals), static_cast<uint8_t>(forged)};
    for (const Item& it : items) {
        if (it.magic) continue;
        ItemRaw raw{it.id, it.forged, false, it.extra};
        auto bytes = item_bytes(raw);
        body.insert(body.end(), bytes.begin(), bytes.end());
    }
    for (const Item& it : items) {
        if (!it.magic) continue;
        ItemRaw raw{it.id, it.forged, true, it.extra};
        auto bytes = item_bytes(raw);
        body.insert(body.end(), bytes.begin(), bytes.end());
    }
    std::vector<uint8_t> next = replace_content(tree, loc.sections[0], std::move(body), err);
    if (next.empty()) return false;
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_skill_list(int unit, int list, const std::vector<uint32_t>& ids, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (ids.size() > 128) return fail(err, "too many skills in one list");
    UnitLoc loc;
    if (!unit_by_index(payload_, unit, &loc, err)) return false;
    if (list < 0 || list + 1 >= static_cast<int>(loc.sections.size())) return fail(err, "the unit has no such skill list");
    Tree tree = Tree::read(payload_);
    if (!tree.ok) return fail(err, tree.error.empty() ? "this slot's objects did not read, so a skill list cannot change size" : tree.error);
    std::vector<uint8_t> body{0};
    uint8_t count[2];
    wr16(count, static_cast<uint16_t>(ids.size()));
    body.insert(body.end(), count, count + 2);
    for (uint32_t id : ids) {
        body.push_back(0x43);
        uint8_t w[4];
        wr32(w, id);
        body.insert(body.end(), w, w + 4);
    }
    std::vector<uint8_t> next = replace_content(tree, loc.sections[static_cast<size_t>(list + 1)], std::move(body), err);
    if (next.empty()) return false;
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_support_points(uint32_t hash, uint32_t points, const std::unordered_set<uint32_t>& known, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (points > kMaxSupportPoints) return fail(err, "support points are from 0 to 3200");
    std::vector<SupportRow> rows;
    std::vector<int64_t> offsets;
    if (!find_supports(payload_, known, &rows, &offsets, err)) return false;
    int hits = 0;
    int64_t at = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].hash != hash) continue;
        ++hits;
        at = offsets[i];
    }
    if (hits != 1) return fail(err, hits ? "that support pair is stored more than once" : "that support pair is not in this slot");
    std::vector<uint8_t> next = payload_;
    wr32(next.data() + at + 4, points);
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_flag(uint32_t hash, int value, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (value < 0 || value > 0x7FFFFFFF) return fail(err, "a flag value must be from 0 to 2147483647");
    std::vector<FlagLoc> locs;
    if (!scan_flags(payload_, &locs, err)) return false;
    std::vector<FlagLoc> hits;
    for (const FlagLoc& fl : locs)
        if (fl.hash == hash) hits.push_back(fl);
    if (hits.size() != 1) return fail(err, hits.empty() ? "that flag is not in this slot" : "that flag is stored more than once");
    const FlagLoc& fl = hits[0];
    if (fl.value == value) return true;
    std::vector<uint8_t> next = payload_;
    if (fl.wide) {
        int32_t wide = value;
        std::memcpy(next.data() + fl.value_at, &wide, 4);
    } else if (value < 255) {
        next[static_cast<size_t>(fl.value_at)] = static_cast<uint8_t>(value);
    } else {
        Tree tree = Tree::read(payload_);
        if (!tree.ok) return fail(err, "raising this flag past 254 needs a list rewrite, and this slot's objects did not read");
        uint32_t endw = rd32(payload_.data() + fl.map_start);
        const int64_t end = ptr_of(endw);
        if (end < fl.map_start + 4 || static_cast<size_t>(end) > payload_.size()) return fail(err, "the flag list is outside the payload");
        std::vector<uint8_t> body(payload_.begin() + fl.map_start + 4, payload_.begin() + end);
        const int64_t offset = fl.value_at - fl.map_start - 4;
        if (offset < 0 || static_cast<size_t>(offset) >= body.size()) return fail(err, "the flag list is outside the payload");
        body[static_cast<size_t>(offset)] = 0xFF;
        uint8_t w[4];
        int32_t wide = value;
        std::memcpy(w, &wide, 4);
        body.insert(body.begin() + static_cast<std::ptrdiff_t>(offset + 1), w, w + 4);
        next = replace_content(tree, fl.map_start, std::move(body), err);
        if (next.empty()) return false;
    }
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::set_convoy_slot(int slot, int qty, const Item* item, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (qty < 0 || qty > 65535) return fail(err, "a convoy quantity must be from 0 to 65535");
    std::string local;
    const int64_t at = convoy_at(payload_, &local);
    if (at == -2) return fail(err, local);
    if (at < 0) return fail(err, "this slot has no convoy");
    std::vector<ConvoySlot> slots;
    if (!read_convoy_at(payload_, at, &slots, err)) return false;
    if (slot < 0 || slot >= static_cast<int>(slots.size())) return fail(err, "that convoy row does not exist");
    ConvoySlot& dst = slots[static_cast<size_t>(slot)];
    if (qty == 0) {
        dst.qty = 0;
        dst.has = false;
    } else if (item) {
        dst.qty = qty;
        dst.has = true;
        dst.item.id = item->id;
        dst.item.forged = item->forged;
        dst.item.extra = item->extra;
    } else if (dst.has) {
        dst.qty = qty;
    } else {
        return fail(err, "an empty convoy row needs an item");
    }
    Tree tree = Tree::read(payload_);
    if (!tree.ok) return fail(err, tree.error.empty() ? "this slot's objects did not read, so the convoy cannot be rewritten" : tree.error);
    std::vector<uint8_t> body{1};
    uint8_t count[2];
    wr16(count, static_cast<uint16_t>(slots.size()));
    body.insert(body.end(), count, count + 2);
    for (const ConvoySlot& s : slots) {
        uint8_t q[2];
        wr16(q, static_cast<uint16_t>(s.has && s.qty ? s.qty : 0));
        body.insert(body.end(), q, q + 2);
        if (s.has && s.qty) {
            auto bytes = item_bytes(s.item);
            body.insert(body.end(), bytes.begin(), bytes.end());
        }
    }
    std::vector<uint8_t> next = replace_content(tree, at, std::move(body), err);
    if (next.empty()) return false;
    if (!accept(next, err)) return false;
    payload_.swap(next);
    return true;
}

bool Save::repair_convoy(const std::unordered_set<uint32_t>& known_items, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (known_items.empty()) return fail(err, "repairing a convoy needs item_ids.json so a stray byte is not kept as an item");
    std::string local;
    if (convoy_at(payload_, &local) >= 0) return fail(err, "the convoy already reads");
    std::vector<Block> blocks;
    if (!parse_blocks(payload_, &blocks, err)) return false;
    const Block* blk = find_block(blocks, "Transporter");
    if (!blk) return fail(err, "this slot has no convoy");
    Tree tree = Tree::read(payload_);
    if (!tree.ok) return fail(err, tree.error.empty() ? "this slot's objects did not read" : tree.error);
    int64_t at = -1;
    for (const Node& n : tree.nodes) {
        if (n.start < blk->start || n.end > blk->end || n.end - n.start <= 8) continue;
        if (static_cast<size_t>(n.start) + 7 > payload_.size()) continue;
        if (payload_[static_cast<size_t>(n.start) + 4] != 1) continue;
        const int count = rd16(payload_.data() + n.start + 5);
        if (count >= 1 && count <= 20000) {
            at = n.start;
            break;
        }
    }
    if (at < 0) return fail(err, "no damaged convoy list was found");
    const int count = rd16(payload_.data() + at + 5);
    const int64_t end = ptr_of(rd32(payload_.data() + at));
    std::vector<ConvoySlot> out;
    int64_t i = at + 7;
    while (i + 2 <= end && static_cast<size_t>(i) + 2 <= payload_.size()) {
        const int q = rd16(payload_.data() + i);
        if (q == 0) {
            out.push_back(ConvoySlot{});
            i += 2;
            continue;
        }
        const uint8_t tag = static_cast<size_t>(i) + 2 < payload_.size() ? payload_[static_cast<size_t>(i) + 2] : 0;
        const bool have_id = static_cast<size_t>(i) + 7 <= payload_.size() && i + 7 <= end;
        const uint32_t iid = have_id ? rd32(payload_.data() + i + 3) : 0;
        if ((tag == 0x41 || tag == 0x61) && known_items.count(iid) && q <= 999) {
            ConvoySlot s;
            s.qty = q;
            s.has = true;
            s.item.id = iid;
            s.item.forged = tag == 0x61;
            if (s.item.forged && i + 15 <= end) std::memcpy(s.item.extra.data(), payload_.data() + i + 7, 8);
            out.push_back(s);
            i += 7 + (s.item.forged ? 8 : 0);
        } else {
            i += 1;
        }
    }
    int items = 0;
    for (const ConvoySlot& s : out)
        if (s.has) ++items;
    if (items > count) return fail(err, "the damaged convoy could not be lined up");
    while (static_cast<int>(out.size()) > count) {
        int drop = -1;
        for (int k = static_cast<int>(out.size()) - 1; k >= 0; --k) {
            if (!out[static_cast<size_t>(k)].has) {
                drop = k;
                break;
            }
        }
        if (drop < 0) return fail(err, "the damaged convoy could not be lined up");
        out.erase(out.begin() + drop);
    }
    while (static_cast<int>(out.size()) < count) out.push_back(ConvoySlot{});
    std::vector<uint8_t> body{1};
    uint8_t cw[2];
    wr16(cw, static_cast<uint16_t>(out.size()));
    body.insert(body.end(), cw, cw + 2);
    for (const ConvoySlot& s : out) {
        uint8_t q[2];
        wr16(q, static_cast<uint16_t>(s.has ? s.qty : 0));
        body.insert(body.end(), q, q + 2);
        if (s.has && s.qty) {
            auto bytes = item_bytes(s.item);
            body.insert(body.end(), bytes.begin(), bytes.end());
        }
    }
    std::vector<uint8_t> next = replace_content(tree, at, std::move(body), err);
    if (next.empty()) return false;
    if (!accept(next, err)) return false;
    if (convoy_at(next, &local) < 0) return fail(err, "the repaired convoy still does not read");
    payload_.swap(next);
    return true;
}

std::vector<uint8_t> Save::pack(std::string* err) const {
    if (!ok_) {
        fail(err, error_.empty() ? "the slot is not open" : error_);
        return {};
    }
    std::vector<uint8_t> body = payload_;
    fix_embedded_hashes(body);
    std::string local;
    if (!accept(body, &local)) {
        fail(err, local);
        return {};
    }
    std::vector<uint8_t> file = encode_container(header_, body, &local);
    if (file.empty()) {
        if (err) *err = local;
        return {};
    }
    Save again = open_bytes(file.data(), file.size(), &local);
    if (!again.ok_ || again.payload_ != body) {
        fail(err, local.empty() ? "the repacked slot did not read back as the same payload" : local);
        return {};
    }
    return file;
}

}  // namespace nxrt::games::fefw::saveedit
