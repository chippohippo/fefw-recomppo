// SPDX-License-Identifier: GPL-3.0-or-later
// Battle snapshot decisions (fefw_rewind_logic.h): unit walk, skip ranges, restore, capped history.
#include <cstdint>
#include <cstring>
#include <vector>

#include "fefw_rewind_logic.h"
#include "test_framework.h"

NXTEST_GROUP(fefw_rewind)

namespace {

using namespace nxrt::games::fefw::rewind;

struct FakeMem : Mem {
    uint64_t base = 0x1000;
    std::vector<uint8_t> ram;
    explicit FakeMem(size_t n) : ram(n, 0) {}
    bool in(uint64_t addr, size_t n) const { return addr >= base && n <= ram.size() && addr - base <= ram.size() - n; }
    bool read(uint64_t addr, void* dst, size_t n) const override {
        if (!in(addr, n)) return false;
        std::memcpy(dst, ram.data() + (addr - base), n);
        return true;
    }
    bool write(uint64_t addr, const void* src, size_t n) override {
        if (!in(addr, n)) return false;
        std::memcpy(ram.data() + (addr - base), src, n);
        return true;
    }
    void put64(uint64_t addr, uint64_t v) { write(addr, &v, 8); }
    void put8(uint64_t addr, uint8_t v) { write(addr, &v, 1); }
    uint8_t get8(uint64_t addr) const {
        uint8_t v = 0;
        read(addr, &v, 1);
        return v;
    }
};

// Layout inside FakeMem:
//   0x1000  main image stand-in is not used; GOT slots sit at base+got, but tests pass `image` as the "main base"
// We place:
//   image+ kUnitMgrGot -> slot_mgr -> manager
//   image+ kPhaseGot   -> slot_phase -> situation
void plant_map(FakeMem& m, uint64_t image, uint64_t slot_mgr, uint64_t manager, uint64_t slot_phase, uint64_t situation,
               uint64_t node, uint64_t unit, uint8_t phase) {
    m.put64(image + kUnitMgrGot, slot_mgr);
    m.put64(slot_mgr, manager);
    m.put64(image + kPhaseGot, slot_phase);
    m.put64(slot_phase, situation);
    m.put8(situation + kPhaseOff, phase);
    m.put64(manager + kUnitListHead, node);
    m.put64(node, 0);             // next
    m.put8(node + kNodeKey, 1);   // key
    m.put64(node + kNodeUnit, unit);
    m.put8(unit + 0x248, 4);      // x
    m.put8(unit + 0x249, 7);      // z
}

}  // namespace

NXTEST(skip_ranges_overlap) {
    Range skip[] = {{0x2000, 0x100}};
    CHECK(overlaps_any(0x2080, 0x10, skip, 1));
    CHECK(!overlaps_any(0x1000, 0x100, skip, 1));
    CHECK(ranges_overlap(10, 10, 15, 10));
    CHECK(!ranges_overlap(10, 5, 15, 5));
}

NXTEST(history_is_capped_and_skips_duplicates) {
    History h;
    h.set_cap(2);
    Snapshot a, b, c;
    a.manager = b.manager = c.manager = 1;
    a.mgr = {1};
    b.mgr = {2};
    c.mgr = {3};
    a.units = b.units = c.units = 1;
    a.unit_hash = 1;
    b.unit_hash = 2;
    c.unit_hash = 3;
    h.push(a);
    h.push(a);
    CHECK_EQ(h.size(), 1);
    h.push(b);
    h.push(c);
    CHECK_EQ(h.size(), 2);
    CHECK_EQ(h.newest()->unit_hash, 3ull);
    Snapshot out;
    CHECK(h.pop(&out));
    CHECK_EQ(out.unit_hash, 3ull);
    CHECK(h.pop(&out));
    CHECK_EQ(out.unit_hash, 2ull);
    CHECK(!h.pop(&out));
}

NXTEST(snapshot_walks_documented_unit_list_and_restores) {
    // Need room for GOT offsets 0x220a350. FakeMem is dense from `base`, so use a high base and a large buffer.
    const uint64_t image = 0x7100000000ull;
    FakeMem m(0x2300000);
    m.base = image;
    m.ram.assign(0x2300000, 0);

    const uint64_t slot_mgr = image + 0x100;
    const uint64_t slot_phase = image + 0x108;
    const uint64_t manager = image + 0x200;
    const uint64_t situation = image + 0x200 + kUnitListHead + 0x40;
    const uint64_t node = situation + 0x40;
    const uint64_t unit = manager + 0x100;   // inline in the manager
    const uint64_t cursor = node + 0x40;
    plant_map(m, image, slot_mgr, manager, slot_phase, situation, node, unit, 0);

    uint8_t cell[8] = {};
    int32_t cx = 3, cz = 5;
    std::memcpy(cell, &cx, 4);
    std::memcpy(cell + 4, &cz, 4);
    m.write(cursor + kCursorCellX, cell, 8);
    float wx = 1.5f, wz = 2.5f;
    m.write(cursor + kCursorWorldX, &wx, 4);
    m.write(cursor + kCursorWorldZ, &wz, 4);

    Snapshot snap;
    CHECK(take_snapshot(m, image, cursor, &snap, nullptr, 0));
    CHECK_EQ(snap.units, 1);
    CHECK_EQ(snap.phase, 0);
    CHECK_EQ(snap.cell_x, 3);
    CHECK_EQ(snap.cell_z, 5);
    CHECK(snap.have_cursor);

    m.put8(unit + 0x248, 9);
    m.put8(situation + kPhaseOff, 1);
    int32_t moved = 8;
    m.write(cursor + kCursorCellX, &moved, 4);

    CHECK(restore_snapshot(m, snap, nullptr, 0));
    CHECK_EQ(m.get8(unit + 0x248), 4);
    CHECK_EQ(m.get8(situation + kPhaseOff), 0);
    int32_t back = 0;
    m.read(cursor + kCursorCellX, &back, 4);
    CHECK_EQ(back, 3);
}

NXTEST(snapshot_refuses_gpu_overlap_and_empty_map) {
    const uint64_t image = 0x7100000000ull;
    FakeMem m(0x2300000);
    m.base = image;
    m.ram.assign(0x2300000, 0);
    const uint64_t slot_mgr = image + 0x100;
    const uint64_t slot_phase = image + 0x108;
    const uint64_t manager = image + 0x200;
    const uint64_t situation = image + 0x200 + kUnitListHead + 0x40;
    const uint64_t node = situation + 0x40;
    const uint64_t unit = manager + 0x100;
    plant_map(m, image, slot_mgr, manager, slot_phase, situation, node, unit, 0);

    Snapshot snap;
    Range skip[] = {{manager, 0x1000}};
    CHECK(!take_snapshot(m, image, 0, &snap, skip, 1));

    m.put64(manager + kUnitListHead, 0);
    CHECK(!take_snapshot(m, image, 0, &snap, nullptr, 0));
}

NXTEST(phase_nibble) {
    CHECK(phase_is_player(0));
    CHECK(!phase_is_player(1));
    CHECK(!phase_has_map(0xff));
    CHECK(phase_has_map(0));
    CHECK_EQ(clamp_cap(1), kDefaultCap);
    CHECK_EQ(clamp_cap(99), kMaxCap);
    CHECK_EQ(clamp_cap(8), 8);
}
