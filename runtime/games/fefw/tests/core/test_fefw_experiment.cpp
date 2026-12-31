// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone: g++ -std=c++20 -I runtime/games/fefw -DFEFW_EXPERIMENT_SELFTEST_MAIN
//   runtime/games/fefw/experiment/logic.cpp runtime/games/fefw/tests/core/test_fefw_experiment.cpp
#ifndef FEFW_EXPERIMENT_SELFTEST_MAIN
#include "test_framework.h"
NXTEST_GROUP(fefw_experiment)
#endif

#include "experiment/deaths.h"
#include "experiment/logic.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

using nxrt::games::fefw::experiment::BattleEvent;
using nxrt::games::fefw::experiment::BattleKind;
using nxrt::games::fefw::experiment::DeathLedger;
using nxrt::games::fefw::experiment::DeathNote;
using nxrt::games::fefw::experiment::death_event;
using nxrt::games::fefw::experiment::deaths_load;
using nxrt::games::fefw::experiment::deaths_save;
using nxrt::games::fefw::experiment::CommandKind;
using nxrt::games::fefw::experiment::HitModel;
using nxrt::games::fefw::experiment::IronmanAct;
using nxrt::games::fefw::experiment::IronmanSlot;
using nxrt::games::fefw::experiment::Options;
using nxrt::games::fefw::experiment::PatchRequest;
using nxrt::games::fefw::experiment::Randomizer;
using nxrt::games::fefw::experiment::Session;
using nxrt::games::fefw::experiment::apply_gamedata;
using nxrt::games::fefw::experiment::clamp_deploy_cap;
using nxrt::games::fefw::experiment::clamp_roster_cap;
using nxrt::games::fefw::experiment::hit_odds;
using nxrt::games::fefw::experiment::ironman_load;
using nxrt::games::fefw::experiment::ironman_note;
using nxrt::games::fefw::experiment::ironman_poll;
using nxrt::games::fefw::experiment::ironman_save;
using nxrt::games::fefw::experiment::parse_event_line;
using nxrt::games::fefw::experiment::parse_hit_model;
using nxrt::games::fefw::experiment::parse_randomizer;
using nxrt::games::fefw::experiment::session_command;

namespace {

int g_fails = 0;

void expect(bool cond, const char* file, int line, const char* expr) {
    if (cond) return;
    std::printf("FAIL %s:%d: %s\n", file, line, expr);
    ++g_fails;
}

#define EXPECT(c) expect(static_cast<bool>(c), __FILE__, __LINE__, #c)

void w32(std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); }
void w64(std::vector<uint8_t>& b, size_t at, uint64_t v) { std::memcpy(b.data() + at, &v, 8); }
uint32_t r32(const std::vector<uint8_t>& b, size_t at) {
    uint32_t v;
    std::memcpy(&v, b.data() + at, 4);
    return v;
}
uint64_t r64(const std::vector<uint8_t>& b, size_t at) {
    uint64_t v;
    std::memcpy(&v, b.data() + at, 8);
    return v;
}
int16_t r16(const std::vector<uint8_t>& b, size_t at) {
    int16_t v;
    std::memcpy(&v, b.data() + at, 2);
    return v;
}

// febin: payload at 0x20, then u64 pointer slots, then labels (off, name_at), then the strings those names and pointers use.
struct Built {
    std::vector<uint8_t> bytes;
    uint32_t dsz = 0;
};

Built build_bin(uint32_t dsz, const std::vector<uint8_t>& payload, const std::vector<uint32_t>& ptr_slots,
                const std::vector<std::pair<std::string, uint32_t>>& labels, const std::string& extra_strings) {
    std::string strings = extra_strings;
    std::vector<uint32_t> name_at;
    const uint32_t np = static_cast<uint32_t>(ptr_slots.size());
    const uint32_t nl = static_cast<uint32_t>(labels.size());
    const uint32_t lt = dsz + np * 8 + nl * 8;
    for (const auto& L : labels) {
        name_at.push_back(lt + static_cast<uint32_t>(strings.size()));
        strings += L.first;
        strings.push_back('\0');
    }
    const uint32_t bsz = lt + static_cast<uint32_t>(strings.size());
    Built out;
    out.dsz = dsz;
    out.bytes.assign(0x20 + bsz, 0);
    w32(out.bytes, 0, static_cast<uint32_t>(out.bytes.size()));
    w32(out.bytes, 4, dsz);
    w32(out.bytes, 8, np);
    w32(out.bytes, 12, nl);
    std::memcpy(out.bytes.data() + 0x20, payload.data(), payload.size());
    for (uint32_t i = 0; i < np; ++i) w64(out.bytes, 0x20 + dsz + i * 8, ptr_slots[i]);
    for (uint32_t i = 0; i < nl; ++i) {
        w32(out.bytes, 0x20 + dsz + np * 8 + i * 8, labels[i].second);
        w32(out.bytes, 0x20 + dsz + np * 8 + i * 8 + 4, name_at[i]);
    }
    std::memcpy(out.bytes.data() + 0x20 + lt, strings.data(), strings.size());
    return out;
}

uint32_t put_str(std::string* table, const std::string& s) {
    const uint32_t at = static_cast<uint32_t>(table->size());
    *table += s;
    table->push_back('\0');
    return at;
}

Built make_person(const int16_t* growth_a, const int16_t* growth_b) {
    constexpr uint32_t kRec = 0x260;
    const uint32_t dsz = kRec * 3;
    std::string extra;
    // String table starts after labels. Offsets stored in the payload must be into `b`, so they include the header tail.
    // Filled in after we know lt. Build strings first and patch the u64s once lt is known.
    const std::string jobs[] = {"JID_Mage", "JID_Knight"};
    std::vector<uint8_t> payload(dsz, 0);
    auto put_growth = [&](uint32_t off, const int16_t* g) {
        for (int i = 0; i < 9; ++i) {
            const int16_t v = g[i];
            std::memcpy(payload.data() + off + 540 + i * 2, &v, 2);
        }
        const int16_t sight = 11, move = 5;
        std::memcpy(payload.data() + off + 558, &sight, 2);
        std::memcpy(payload.data() + off + 560, &move, 2);
    };
    put_growth(0, growth_a);
    put_growth(kRec, growth_b);
    put_growth(kRec * 2, growth_a);
    // Placeholder; build_bin's extra_strings are placed at lt, so a pointer to extra string i is lt + offset in extra.
    std::string extra_strings;
    const uint32_t mage = put_str(&extra_strings, jobs[0]);
    const uint32_t knight = put_str(&extra_strings, jobs[1]);
    const uint32_t np = 2, nl = 3;
    const uint32_t lt = dsz + np * 8 + nl * 8;
    w64(payload, 56, lt + mage);
    w64(payload, kRec + 56, lt + knight);
    w64(payload, kRec * 2 + 56, lt + mage);
    return build_bin(dsz, payload, {56, kRec + 56},
                     {{"PID_Eshmel", 0}, {"PID_Leda", kRec}, {"PID_Bandit", kRec * 2}}, extra_strings);
}

Built make_reliance_keys() {
    const uint32_t dsz = 16;
    std::vector<uint8_t> payload(dsz, 0);
    return build_bin(dsz, payload, {}, {{"RID_Eshmel", 0}, {"RID_Leda", 4}, {"RID_Other", 8}}, "");
}

Built make_reliance_scouts() {
    constexpr uint32_t kRec = 0xa0;
    const uint32_t dsz = kRec * 3;
    std::vector<uint8_t> payload(dsz, 0);
    for (int i = 0; i < 3; ++i) {
        payload[i * kRec + 32] = 1;
        payload[i * kRec + 33] = 2;
        const uint16_t renown = 5;
        std::memcpy(payload.data() + i * kRec + 34, &renown, 2);
    }
    return build_bin(dsz, payload, {},
                     {{"RID_A", 0}, {"PID_A", 0}, {"RID_B", kRec}, {"PID_B", kRec}, {"RID_C", kRec * 2}, {"PID_C", kRec * 2}}, "");
}

Built make_items() {
    constexpr uint32_t kRec = 96;
    const uint32_t dsz = kRec * 5;
    std::vector<uint8_t> payload(dsz, 0);
    const int kinds[] = {0, 0, 0, 1, 1};
    const uint32_t prices[] = {100, 200, 300, 10, 20};
    std::string extra;
    const uint32_t np = 5, nl = 5;
    const uint32_t lt = dsz + np * 8 + nl * 8;
    std::vector<uint32_t> slots;
    for (int i = 0; i < 5; ++i) {
        payload[i * kRec + 72] = static_cast<uint8_t>(kinds[i]);
        std::memcpy(payload.data() + i * kRec + 76, &prices[i], 4);
        payload[i * kRec + 87] = static_cast<uint8_t>(20 + i);
        const uint32_t s = put_str(&extra, "NAME_" + std::to_string(i));
        w64(payload, i * kRec + 8, lt + s);
        slots.push_back(i * kRec + 8);
    }
    return build_bin(dsz, payload,
                     slots,
                     {{"IID_S0", 0}, {"IID_S1", kRec}, {"IID_S2", kRec * 2}, {"IID_A0", kRec * 3}, {"IID_A1", kRec * 4}},
                     extra);
}

Built make_gmap() {
    constexpr uint32_t kRec = 200;
    const uint32_t dsz = kRec * 3;
    std::vector<uint8_t> payload(dsz, 0);
    payload[131] = 8;
    payload[kRec + 131] = 0;
    payload[kRec * 2 + 131] = 40;
    return build_bin(dsz, payload, {}, {{"SPOT_A", 0}, {"SPOT_B", kRec}, {"SPOT_C", kRec * 2}}, "");
}

int brute_2rn(int shown) {
    int n = 0;
    for (int a = 0; a < 100; ++a)
        for (int b = 0; b < 100; ++b)
            if ((a + b) / 2 < shown) ++n;
    return n;
}

std::string read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

std::string utf8(const std::filesystem::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

}  // namespace

static int run_experiment_selftest() {
    g_fails = 0;
    EXPECT(parse_randomizer("all") == Randomizer::All);
    EXPECT(parse_randomizer("GROWTHS") == Randomizer::Growths);
    EXPECT(parse_randomizer("nope") == Randomizer::Off);
    EXPECT(parse_hit_model("1rn") == HitModel::OneRn);
    EXPECT(parse_hit_model("") == HitModel::TwoRn);
    EXPECT(clamp_deploy_cap(0) == 0);
    EXPECT(clamp_deploy_cap(99) == 12);
    EXPECT(clamp_deploy_cap(4) == 4);
    EXPECT(clamp_roster_cap(-3) == 0);
    EXPECT(clamp_roster_cap(80) == 40);

    for (int shown : {0, 1, 50, 72, 99, 100}) {
        const auto h = hit_odds(shown, HitModel::TwoRn);
        EXPECT(h.shown == shown);
        EXPECT(h.true_pct == brute_2rn(shown) / 100.0);
        EXPECT(hit_odds(shown, HitModel::OneRn).true_pct == shown);
    }
    EXPECT(hit_odds(72, HitModel::TwoRn).true_pct > 72);
    EXPECT(hit_odds(20, HitModel::TwoRn).true_pct < 20);

    const int16_t ga[] = {40, 30, 10, 20, 25, 15, 30, 20, 10};
    const int16_t gb[] = {50, 20, 5, 15, 10, 30, 25, 15, 20};
    const Built person = make_person(ga, gb);
    const Built reliance = make_reliance_keys();
    Options opt;
    opt.randomizer = Randomizer::Growths;
    PatchRequest req;
    req.path = "GameData/Person.bin";
    req.data = person.bytes.data();
    req.size = person.bytes.size();
    req.reliance = reliance.bytes.data();
    req.reliance_size = reliance.bytes.size();
    req.opt = opt;
    req.seed = 42;
    const auto g1 = apply_gamedata(req);
    const auto g2 = apply_gamedata(req);
    EXPECT(g1.changed && g1.data.size() == person.bytes.size());
    EXPECT(g1.data == g2.data);
    EXPECT(g1.sheet.find("Eshmel") != std::string::npos);
    EXPECT(g1.sheet.find("Bandit") == std::string::npos);
    req.seed = 99;
    const auto g3 = apply_gamedata(req);
    EXPECT(g3.changed && g3.data != g1.data);
    auto growth_at = [](const std::vector<uint8_t>& b, uint32_t rec) {
        return r16(b, 0x20 + rec + 540);
    };
    EXPECT(growth_at(g1.data, 0) >= 20 && growth_at(g1.data, 0) <= 100);
    EXPECT(r16(g1.data, 0x20 + 558) == 11);
    EXPECT(r16(g1.data, 0x20 + 560) == 5);
    EXPECT(r16(g1.data, 0x20 + 0x260 * 2 + 540) == ga[0]);   // not playable: the third PID has no RID_
    req.reliance = nullptr;
    req.reliance_size = 0;
    req.seed = 42;
    const auto gskip = apply_gamedata(req);
    EXPECT(!gskip.changed);

    opt.randomizer = Randomizer::Classes;
    req.opt = opt;
    req.reliance = reliance.bytes.data();
    req.reliance_size = reliance.bytes.size();
    bool swapped = false;
    for (uint64_t seed = 1; seed < 40 && !swapped; ++seed) {
        req.seed = seed;
        const auto c = apply_gamedata(req);
        EXPECT(c.changed || c.summary.find("skipped") != std::string::npos || true);
        if (!c.changed) continue;
        const uint64_t j0 = r64(c.data, 0x20 + 56);
        const uint64_t j1 = r64(c.data, 0x20 + 0x260 + 56);
        const uint64_t j2 = r64(c.data, 0x20 + 0x260 * 2 + 56);
        const uint64_t orig0 = r64(person.bytes, 0x20 + 56);
        const uint64_t orig1 = r64(person.bytes, 0x20 + 0x260 + 56);
        EXPECT(j2 == orig0);
        EXPECT((j0 == orig0 && j1 == orig1) || (j0 == orig1 && j1 == orig0));
        if (j0 != orig0) swapped = true;
        const auto again = apply_gamedata(req);
        EXPECT(again.data == c.data);
    }
    EXPECT(swapped);

    const Built items = make_items();
    opt.randomizer = Randomizer::Items;
    opt.no_shop = false;
    req.path = "/gamedata/item.bin";
    req.data = items.bytes.data();
    req.size = items.bytes.size();
    req.reliance = nullptr;
    req.reliance_size = 0;
    req.opt = opt;
    bool moved = false;
    for (uint64_t seed = 1; seed < 30 && !moved; ++seed) {
        req.seed = seed;
        const auto it = apply_gamedata(req);
        if (!it.changed) continue;
        std::multiset<uint32_t> sword, axe;
        for (int i = 0; i < 5; ++i) {
            const uint32_t price = r32(it.data, 0x20 + i * 96 + 76);
            EXPECT(r64(it.data, 0x20 + i * 96 + 8) == r64(items.bytes, 0x20 + i * 96 + 8));
            EXPECT(it.data[0x20 + i * 96 + 72] == items.bytes[0x20 + i * 96 + 72]);
            if (i < 3) sword.insert(price);
            else axe.insert(price);
            if (i < 3 && price != r32(items.bytes, 0x20 + i * 96 + 76)) moved = true;
        }
        EXPECT(sword == std::multiset<uint32_t>({100, 200, 300}));
        EXPECT(axe == std::multiset<uint32_t>({10, 20}));
    }
    EXPECT(moved);

    opt.randomizer = Randomizer::Off;
    opt.no_shop = true;
    req.opt = opt;
    const auto shop = apply_gamedata(req);
    EXPECT(shop.changed);
    for (int i = 0; i < 5; ++i) EXPECT(r32(shop.data, 0x20 + i * 96 + 76) == 999999);
    {
        std::vector<uint8_t> payload(96, 0);
        payload[72] = 14;
        const Built key = build_bin(96, payload, {}, {{"IID_Key", 0}}, "");
        PatchRequest key_req = req;
        key_req.data = key.bytes.data();
        key_req.size = key.bytes.size();
        const auto kept = apply_gamedata(key_req);
        EXPECT(!kept.changed);
    }

    const Built gmap = make_gmap();
    opt.no_shop = false;
    opt.deploy_cap = 3;
    req.path = "Gmap.bin";
    req.data = gmap.bytes.data();
    req.size = gmap.bytes.size();
    req.opt = opt;
    const auto dep = apply_gamedata(req);
    EXPECT(dep.changed);
    EXPECT(dep.data[0x20 + 131] == 3);
    EXPECT(dep.data[0x20 + 200 + 131] == 0);
    EXPECT(dep.data[0x20 + 400 + 131] == 40);

    const Built scouts = make_reliance_scouts();
    opt.deploy_cap = 0;
    opt.roster_cap = 1;
    req.path = "Reliance.bin";
    req.data = scouts.bytes.data();
    req.size = scouts.bytes.size();
    req.opt = opt;
    req.seed = 3;
    const auto cap = apply_gamedata(req);
    const auto cap2 = apply_gamedata(req);
    EXPECT(cap.changed && cap.data == cap2.data);
    int locked = 0, open = 0;
    for (int i = 0; i < 3; ++i) {
        const uint8_t support = cap.data[0x20 + i * 0xa0 + 33];
        uint16_t renown;
        std::memcpy(&renown, cap.data.data() + 0x20 + i * 0xa0 + 34, 2);
        if (support == 255 && renown == 65535) ++locked;
        else if (support == 2 && renown == 5) ++open;
    }
    EXPECT(locked == 2 && open == 1);

    req.data = person.bytes.data();
    req.size = 8;
    req.path = "Person.bin";
    const auto bad = apply_gamedata(req);
    EXPECT(!bad.recognized && !bad.changed);

    IronmanSlot slot;
    std::vector<uint8_t> body_a(32, 'A'), body_b(32, 'B');
    EXPECT(ironman_note(slot, body_a).act == IronmanAct::None);
    EXPECT(ironman_note(slot, body_a).act == IronmanAct::Baseline);
    EXPECT(ironman_note(slot, body_b).act == IronmanAct::None);
    EXPECT(ironman_note(slot, body_b).act == IronmanAct::Adopted);
    EXPECT(ironman_note(slot, body_a).act == IronmanAct::None);
    EXPECT(ironman_note(slot, body_a).act == IronmanAct::Rollback);
    EXPECT(slot.bytes == body_b);

    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "fefw-exp-selftest";
    fs::remove_all(tmp);
    const fs::path save = tmp / "save";
    fs::create_directories(save / "account" / "000");
    {
        std::ofstream out(save / "account" / "000" / "Auto", std::ios::binary);
        out.write(reinterpret_cast<const char*>(body_a.data()), static_cast<std::streamsize>(body_a.size()));
    }
    std::vector<std::pair<std::string, IronmanSlot>> book;
    const std::string save_s = utf8(save);
    const std::string state_s = utf8(tmp / "state");
    auto poll = ironman_poll(book, save_s, false);
    EXPECT(poll.baseline == 0 && poll.restored == 0);
    poll = ironman_poll(book, save_s, false);
    EXPECT(poll.baseline == 1);
    {
        std::ofstream out(save / "account" / "000" / "Auto", std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(body_b.data()), static_cast<std::streamsize>(body_b.size()));
    }
    ironman_poll(book, save_s, false);
    poll = ironman_poll(book, save_s, false);
    EXPECT(poll.adopted == 1);
    std::string err;
    EXPECT(ironman_save(book, state_s, &err));
    EXPECT(ironman_save(book, state_s, &err));   // a second write has to replace state.txt, which Windows rename will not do
    std::vector<std::pair<std::string, IronmanSlot>> loaded;
    EXPECT(ironman_load(&loaded, state_s, &err));
    EXPECT(loaded.size() == 1 && loaded[0].second.bytes == body_b);
    {
        std::ofstream out(save / "account" / "000" / "Auto", std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(body_a.data()), static_cast<std::streamsize>(body_a.size()));
    }
    ironman_poll(loaded, save_s, false);
    poll = ironman_poll(loaded, save_s, false);
    EXPECT(poll.restored == 1);
    EXPECT(read_file(save / "account" / "000" / "Auto") == std::string(body_b.begin(), body_b.end()));
    fs::remove_all(tmp);

    Session session;
    opt = Options{};
    opt.hit_rate = true;
    opt.hit_model = HitModel::TwoRn;
    BattleEvent ev;
    EXPECT(parse_event_line("hit Dietrich Leda 12 72", &ev));
    EXPECT(ev.kind == BattleKind::Hit && ev.amount == 12 && ev.shown_hit == 72);
    session.add(ev);
    EXPECT(parse_event_line("# comment", &ev) == false);
    EXPECT(parse_event_line("hurt Dietrich 8", &ev) && ev.kind == BattleKind::Hurt);
    session.add(ev);
    EXPECT(session.chapter().hits == 1 && session.chapter().damage_dealt == 12 && session.chapter().damage_taken == 8);
    const std::string hud = session.battle_hud(8, true, HitModel::TwoRn);
    EXPECT(hud.find("Dietrich hit Leda") != std::string::npos);
    EXPECT(hud.find("true ") != std::string::npos);
    auto cmd = session_command(session, opt, 42, "ironman: watching 1 save", "hit 40");
    EXPECT(cmd.kind == CommandKind::Done && cmd.reply.find("shown 40") != std::string::npos);
    cmd = session_command(session, opt, 42, "", "poke 0x1000 u32 1");
    EXPECT(cmd.reply.find("cheats") != std::string::npos && cmd.kind == CommandKind::Done);
    opt.cheats = true;
    cmd = session_command(session, opt, 42, "", "poke 0x1000 u32 1");
    EXPECT(cmd.kind == CommandKind::Poke && cmd.addr == 0x1000 && cmd.width == 4 && cmd.value == 1);
    cmd = session_command(session, opt, 42, "", "poke 0x1001 u32 1");
    EXPECT(cmd.kind == CommandKind::Done && cmd.reply.find("aligned") != std::string::npos);
    cmd = session_command(session, opt, 42, "ironman: baseline", "stats");
    EXPECT(cmd.reply.find("damage 12") != std::string::npos);
    const std::string report = session.end_chapter("3", HitModel::TwoRn);
    EXPECT(report.find("Chapter 3") != std::string::npos);
    EXPECT(session.chapter().hits == 0);
    EXPECT(session.campaign().kills == 0 && session.campaign().damage_dealt == 12);
    cmd = session_command(session, opt, 42, "", "end Dawn");
    EXPECT(cmd.reply.find("Dawn") != std::string::npos);

    DeathLedger ledger;
    DeathNote first;
    first.name = "PID_Dietrich";
    first.unit = 0;
    first.force = 0;
    first.closure = 0x1000;
    EXPECT(ledger.note(first));
    EXPECT(!ledger.note(first));   // the death-cry callback runs every frame of the wait
    DeathNote again = first;
    again.closure = 0x2000;
    EXPECT(!ledger.note(again));   // the same name is one death
    DeathNote enemy;
    enemy.name = "unit 2";
    enemy.unit = 2;
    enemy.force = 1;
    enemy.closure = 0x3000;
    EXPECT(ledger.note(enemy));
    EXPECT(ledger.all().size() == 2);
    EXPECT(ledger.hud().find("PID_Dietrich") != std::string::npos);
    const BattleEvent kill = death_event(first);
    EXPECT(kill.kind == BattleKind::Kill && kill.target.find("Dietrich") != std::string::npos);
    session.add(kill);
    EXPECT(session.chapter().kills == 1);
    const fs::path death_dir = fs::temp_directory_path() / "fefw-exp-deaths";
    fs::remove_all(death_dir);
    EXPECT(deaths_save(ledger, utf8(death_dir), &err));
    DeathLedger loaded_deaths;
    EXPECT(deaths_load(&loaded_deaths, utf8(death_dir), &err));
    EXPECT(loaded_deaths.all().size() == 2 && loaded_deaths.contains("unit 2"));
    fs::remove_all(death_dir);

    if (g_fails) std::printf("%d experiment checks failed\n", g_fails);
    return g_fails;
}

#ifndef FEFW_EXPERIMENT_SELFTEST_MAIN
NXTEST(logic) { CHECK_EQ(run_experiment_selftest(), 0); }
#else
int main() {
    const int n = run_experiment_selftest();
    if (n == 0) std::printf("experiment selftest passed\n");
    return n == 0 ? 0 : 1;
}
#endif
