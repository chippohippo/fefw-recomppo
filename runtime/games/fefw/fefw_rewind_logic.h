// SPDX-License-Identifier: GPL-3.0-or-later
// In-memory battle snapshots for unit-move undo and turn rewind (fefw_rewind.cpp). No hooks and no config: the same
// functions run in the game and in the unit tests.
//
// Addresses come from the owner's notes for this build (DEEPSEEK-HANDOFF, co-op memory map) and from existing hooks:
//   units     [[main+0x220a350]+0x38] is a libc++ unordered_map; list head at manager+0x87ce0;
//             node {next, hash, key u8 @+0x10, Unit* @+0x18}; units sit inline, 0x8b0 bytes each
//   phase     [main+0x220a338]+0x18  u8, 0 = player phase, 0xff = no map
//   cursor    game::map::Cursor::Impl::Tick (0x735020, entry hook in main.sites) x0; cell +0x08 / +0x0c
//
// What a snapshot copies:
//   the unit-manager span (inline units, the index map, and whatever else lives in that object, including a map
//   occupancy table if the game keeps one there), the documented phase byte, and the battle-map cursor fields
// What a snapshot never copies:
//   GPU memory pools, audio mixer buffers, guest thread stacks, kernel TLS, and a guessed RNG address
// RNG: restored only when it happens to live inside the manager span. A separate RNG object is left alone, so
// undoing a fight and confirming it again can roll differently. GPU and audio keep running; the next frames redraw
// from the restored CPU battle state.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nxrt::games::fefw::rewind {

constexpr uint32_t kUnitMgrGot = 0x220a350;
constexpr uint32_t kPhaseGot = 0x220a338;
constexpr uint32_t kCursorTick = 0x735020;
constexpr uint32_t kUnitMapOff = 0x38;
constexpr uint32_t kUnitListHead = 0x87ce0;
constexpr uint32_t kUnitBytes = 0x8b0;
constexpr uint32_t kNodeKey = 0x10;
constexpr uint32_t kNodeUnit = 0x18;
constexpr uint32_t kPhaseOff = 0x18;
constexpr uint32_t kCursorCellX = 0x08;
constexpr uint32_t kCursorCellZ = 0x0c;
constexpr uint32_t kCursorWorldX = 0x40;
constexpr uint32_t kCursorWorldZ = 0x48;
constexpr uint32_t kCursorBytes = 0x50;
constexpr int kMaxUnits = 200;
constexpr int kMaxNodes = 256;
constexpr uint64_t kMaxMgrBytes = 2ull << 20;
constexpr int kDefaultCap = 16;
constexpr int kMinCap = 2;
constexpr int kMaxCap = 32;

struct Range {
    uint64_t addr = 0;
    uint64_t size = 0;
};

inline bool ranges_overlap(uint64_t a, uint64_t as, uint64_t b, uint64_t bs) {
    if (!as || !bs) return false;
    return a < b + bs && b < a + as;
}

inline bool overlaps_any(uint64_t addr, uint64_t size, const Range* skip, int nskip) {
    if (!skip || nskip <= 0) return false;
    for (int i = 0; i < nskip; ++i)
        if (ranges_overlap(addr, size, skip[i].addr, skip[i].size)) return true;
    return false;
}

inline int clamp_cap(int n) {
    if (n < kMinCap) return kDefaultCap;
    if (n > kMaxCap) return kMaxCap;
    return n;
}

inline bool phase_is_player(uint8_t phase) { return phase == 0; }
inline bool phase_has_map(uint8_t phase) { return phase != 0xff; }

// Guest memory the snapshot walks. Tests supply a fake; the game uses identity-mapped guest RAM.
struct Mem {
    virtual ~Mem() = default;
    virtual bool read(uint64_t addr, void* dst, size_t n) const = 0;
    virtual bool write(uint64_t addr, const void* src, size_t n) = 0;
};

inline bool rd64(const Mem& m, uint64_t a, uint64_t* out) { return m.read(a, out, 8); }
inline bool rd32(const Mem& m, uint64_t a, uint32_t* out) { return m.read(a, out, 4); }
inline bool rd8(const Mem& m, uint64_t a, uint8_t* out) { return m.read(a, out, 1); }

struct UnitRef {
    uint8_t key = 0;
    uint64_t ptr = 0;
};

struct Snapshot {
    uint64_t manager = 0;
    uint64_t situation = 0;
    uint64_t cursor = 0;
    uint64_t mgr_addr = 0;
    std::vector<uint8_t> mgr;
    uint8_t phase = 0xff;
    int32_t cell_x = 0, cell_z = 0;
    float world_x = 0, world_z = 0;
    bool have_cursor = false;
    uint64_t unit_hash = 0;
    int units = 0;

    void clear() {
        manager = situation = cursor = mgr_addr = 0;
        mgr.clear();
        phase = 0xff;
        cell_x = cell_z = 0;
        world_x = world_z = 0;
        have_cursor = false;
        unit_hash = 0;
        units = 0;
    }
    bool valid() const { return manager != 0 && !mgr.empty() && units > 0; }
};

inline uint64_t fnv64(const void* p, size_t n, uint64_t h = 14695981039346656037ull) {
    const auto* b = static_cast<const uint8_t*>(p);
    for (size_t i = 0; i < n; ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h;
}

// Walk the documented unit list. Returns the count, or -1 when the map is not readable.
inline int walk_units(const Mem& m, uint64_t manager, UnitRef* out, int cap) {
    if (!manager || !out || cap <= 0) return -1;
    uint64_t node = 0;
    if (!rd64(m, manager + kUnitListHead, &node)) return -1;
    int n = 0;
    int guard = 0;
    while (node && guard++ < kMaxNodes) {
        uint64_t next = 0, unit = 0;
        uint8_t key = 0;
        if (!rd64(m, node, &next) || !rd8(m, node + kNodeKey, &key) || !rd64(m, node + kNodeUnit, &unit)) return -1;
        if (unit) {
            if (n >= cap) return -1;
            out[n++] = UnitRef{key, unit};
        }
        if (next == node) return -1;
        node = next;
    }
    if (guard >= kMaxNodes && node) return -1;
    return n;
}

inline bool read_got_ptr(const Mem& m, uint64_t base, uint32_t got_off, uint64_t* obj) {
    uint64_t slot = 0, ptr = 0;
    if (!rd64(m, base + got_off, &slot) || !slot) return false;
    if (!rd64(m, slot, &ptr) || !ptr) return false;
    *obj = ptr;
    return true;
}

inline bool read_phase(const Mem& m, uint64_t situation, uint8_t* phase) {
    return situation && rd8(m, situation + kPhaseOff, phase);
}

// Copy the manager span covering the list head and every inline unit. Fails when a unit sits outside a 2 MiB window
// or the span overlaps a skipped range (GPU pool, stack).
inline bool capture_manager(const Mem& m, uint64_t manager, Snapshot* snap, const Range* skip, int nskip) {
    if (!snap || !manager) return false;
    UnitRef refs[kMaxUnits];
    const int n = walk_units(m, manager, refs, kMaxUnits);
    if (n <= 0) return false;
    uint64_t lo = manager;
    uint64_t hi = manager + kUnitListHead + 8;
    for (int i = 0; i < n; ++i) {
        if (refs[i].ptr < manager) return false;
        const uint64_t end = refs[i].ptr + kUnitBytes;
        if (end < refs[i].ptr) return false;
        if (end > hi) hi = end;
    }
    if (hi <= lo || hi - lo > kMaxMgrBytes) return false;
    if (overlaps_any(lo, hi - lo, skip, nskip)) return false;
    snap->mgr.resize(static_cast<size_t>(hi - lo));
    if (!m.read(lo, snap->mgr.data(), snap->mgr.size())) {
        snap->mgr.clear();
        return false;
    }
    snap->manager = manager;
    snap->mgr_addr = lo;
    snap->units = n;
    snap->unit_hash = fnv64(snap->mgr.data(), snap->mgr.size());
    return true;
}

inline bool capture_cursor(const Mem& m, uint64_t cursor, Snapshot* snap) {
    if (!snap || !cursor) return false;
    uint8_t buf[kCursorBytes];
    if (!m.read(cursor, buf, sizeof buf)) return false;
    std::memcpy(&snap->cell_x, buf + kCursorCellX, 4);
    std::memcpy(&snap->cell_z, buf + kCursorCellZ, 4);
    std::memcpy(&snap->world_x, buf + kCursorWorldX, 4);
    std::memcpy(&snap->world_z, buf + kCursorWorldZ, 4);
    snap->cursor = cursor;
    snap->have_cursor = true;
    return true;
}

inline bool take_snapshot(const Mem& m, uint64_t base, uint64_t cursor, Snapshot* snap, const Range* skip, int nskip) {
    if (!snap) return false;
    snap->clear();
    uint64_t manager = 0, situation = 0;
    if (!read_got_ptr(m, base, kUnitMgrGot, &manager)) return false;
    if (!read_got_ptr(m, base, kPhaseGot, &situation)) return false;
    uint8_t phase = 0xff;
    if (!read_phase(m, situation, &phase) || !phase_has_map(phase)) return false;
    if (!capture_manager(m, manager, snap, skip, nskip)) return false;
    snap->situation = situation;
    snap->phase = phase;
    if (cursor) capture_cursor(m, cursor, snap);
    return snap->valid();
}

inline bool restore_snapshot(Mem& m, const Snapshot& snap, const Range* skip, int nskip) {
    if (!snap.valid()) return false;
    if (overlaps_any(snap.mgr_addr, snap.mgr.size(), skip, nskip)) return false;
    // The manager pointer must still be the same object; a map reload allocates a new one.
    if (!snap.manager || snap.mgr_addr != snap.manager) return false;
    if (!m.write(snap.mgr_addr, snap.mgr.data(), snap.mgr.size())) return false;
    if (snap.situation) m.write(snap.situation + kPhaseOff, &snap.phase, 1);
    if (snap.have_cursor && snap.cursor) {
        m.write(snap.cursor + kCursorCellX, &snap.cell_x, 4);
        m.write(snap.cursor + kCursorCellZ, &snap.cell_z, 4);
        m.write(snap.cursor + kCursorWorldX, &snap.world_x, 4);
        m.write(snap.cursor + kCursorWorldZ, &snap.world_z, 4);
    }
    return true;
}

// Capped history of snapshots. push() drops the oldest when full. undo() returns the newest and forgets later ones
// that the caller already consumed by restoring.
struct History {
    int cap = kDefaultCap;
    std::vector<Snapshot> slots;

    void set_cap(int n) {
        cap = clamp_cap(n);
        while (static_cast<int>(slots.size()) > cap) slots.erase(slots.begin());
    }
    void clear() { slots.clear(); }
    int size() const { return static_cast<int>(slots.size()); }
    bool empty() const { return slots.empty(); }

    void push(Snapshot s) {
        if (!s.valid()) return;
        if (!slots.empty() && slots.back().unit_hash == s.unit_hash && slots.back().manager == s.manager &&
            slots.back().phase == s.phase)
            return;
        slots.push_back(std::move(s));
        while (static_cast<int>(slots.size()) > cap) slots.erase(slots.begin());
    }

    const Snapshot* newest() const { return slots.empty() ? nullptr : &slots.back(); }

    bool pop(Snapshot* out) {
        if (slots.empty() || !out) return false;
        *out = std::move(slots.back());
        slots.pop_back();
        return out->valid();
    }
};

}  // namespace nxrt::games::fefw::rewind
