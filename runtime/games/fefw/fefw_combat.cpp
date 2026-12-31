// SPDX-License-Identifier: GPL-3.0-or-later
// Combat feed for the optional experiment features. The only confirmed death site that can be
// wrapped without a new lifted hook is the combat death-cry callback:
//   game::combat::ActionDamageCore::DoDie (0x1084840) starts a 1.0 s proc whose std::function
//   callback is 0x1085350 (x0 = closure, +8 = unit index). The callback is only called through
//   that std::function, so replacing the function-table entry sees every death cry.
// DoDie itself is not wrapped: it is not an entryhook site, and a table wrap would miss direct calls.
// No combat-resolution function (hit, miss, damage, heal) is in main.sites, the existing hooks, or
// the owner notes, so this feed records deaths only.
#include "fefw_game.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>

#include "experiment/deaths.h"
#include "nxrt/abi.h"
#include "nxrt/dispatch.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"

namespace nxrt::games::fefw {
namespace {

constexpr const char* kTag = "fefw.combat";

// Same addresses the frame-rate death-cry wrap already uses (fefw_frame.cpp, ObeliskChamber #217).
constexpr uint32_t kDieCb = 0x1085350;
constexpr uint32_t kUnitTableGot = 0x216b488;
// Map-unit layout from the owner's co-op notes (DEEPSEEK-HANDOFF, verified in the emulator):
// Unit +0x188 person, person +0x8 PID string; Unit +0x1b8 force, force +0x10 id.
constexpr uint32_t kUnitPerson = 0x188;
constexpr uint32_t kPersonPid = 0x8;
constexpr uint32_t kUnitForce = 0x1b8;
constexpr uint32_t kForceId = 0x10;

GuestFn g_prev = nullptr;
std::atomic<bool> g_tried{false};
bool g_on = false;
void (*g_handler)(const experiment::DeathNote&) = nullptr;

template <class T>
bool vrd(uint64_t a, T* out) {
    if (!a || !mem::is_mapped(a, sizeof(T))) return false;
    std::memcpy(out, reinterpret_cast<const void*>(a), sizeof(T));
    return true;
}

bool read_cstr(uint64_t addr, std::string* out) {
    if (!addr || !out) return false;
    char buf[96];
    size_t n = 0;
    for (; n + 1 < sizeof buf; ++n) {
        if (!mem::is_mapped(addr + n, 1)) return false;
        const char c = *reinterpret_cast<const char*>(addr + n);
        buf[n] = c;
        if (!c) break;
        if (static_cast<unsigned char>(c) < 32) return false;
    }
    buf[n] = 0;
    if (n < 2) return false;
    *out = buf;
    return true;
}

std::string strip_pid(std::string s) {
    if (s.size() > 4 && (s.compare(0, 4, "PID_") == 0 || s.compare(0, 4, "pid_") == 0)) return s.substr(4);
    return s;
}

experiment::DeathNote read_death(::Ctx* c) {
    experiment::DeathNote note;
    note.closure = c->x[0];
    uint32_t unit = 0xffffffffu;
    vrd(note.closure + 8, &unit);
    note.unit = unit == 0xffffffffu ? -1 : static_cast<int>(unit);
    note.name = note.unit >= 0 ? "unit " + std::to_string(note.unit) : "unit";

    const uint64_t base = mem::kMainBase;
    uint64_t got = 0, table = 0, unit_obj = 0, person = 0, pid = 0, force = 0;
    uint8_t force_id = 0xff;
    // The death-cry wrap already treats this table as four combat slots (unit <= 3).
    if (note.unit >= 0 && note.unit <= 3 && vrd(base + kUnitTableGot, &got) && vrd(got, &table) && table &&
        vrd(table + static_cast<uint64_t>(note.unit) * 0x18 + 40, &unit_obj) && unit_obj) {
        if (vrd(unit_obj + kUnitPerson, &person) && person && vrd(person + kPersonPid, &pid)) {
            std::string raw;
            if (read_cstr(pid, &raw)) note.name = strip_pid(raw);
        }
        if (vrd(unit_obj + kUnitForce, &force) && force && vrd(force + kForceId, &force_id) && force_id <= 3)
            note.force = force_id;
    }
    return note;
}

void die_cb_wrap(::Ctx* c) {
    if (g_on && g_handler && c) g_handler(read_death(c));
    if (g_prev) g_prev(c);
}

}  // namespace

void combat_feed_set_handler(void (*fn)(const experiment::DeathNote&)) { g_handler = fn; }

void combat_feed_set_enabled(bool on) { g_on = on; }

void combat_feed_frame() {
    if (!g_on) return;
    if (g_tried.exchange(true)) return;
    const uint64_t at = mem::kMainBase + kDieCb;
    g_prev = fn_lookup(at);
    if (!g_prev) {
        NXLOG_W(kTag, "combat feed: death-cry callback 0x%x is not in this build", kDieCb);
        return;
    }
    fn_register(at, &die_cb_wrap);
    NXLOG_I(kTag, "combat feed: wrapped the death-cry callback (0x%x); hit and damage sites are still unconfirmed", kDieCb);
}

}  // namespace nxrt::games::fefw
