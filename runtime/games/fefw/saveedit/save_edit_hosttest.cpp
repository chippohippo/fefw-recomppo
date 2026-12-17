// SPDX-License-Identifier: GPL-3.0-or-later
// Host-side checks for the save editor. Built with the system compiler and libzstd; it does not need the game.
#include "saveedit/save_edit.h"
#include "saveedit/save_edit_fixture.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;
using namespace nxrt::games::fefw::saveedit;

static int g_fails = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << " " << #cond << "\n"; \
            ++g_fails;                                                              \
        }                                                                           \
    } while (0)

static std::unordered_set<uint32_t> support_ids() {
    std::unordered_set<uint32_t> ids;
    for (uint32_t i = 0; i < 64; ++i) ids.insert(0xA0000000u + i);
    return ids;
}

static void test_read_and_edits() {
    const auto raw = fixture::payload();
    CHECK(raw.size() == 1044);
    CHECK(fixture::fnv1a(raw) == 0x4b0827e6u);
    std::string err;
    Save save = Save::from_payload(raw, &err);
    CHECK(save.ok());
    CHECK(err.empty());
    std::string tree_err;
    CHECK(save.tree_ok(&tree_err));
    if (!save.tree_ok(nullptr)) std::cerr << "tree: " << tree_err << "\n";
    const Player p = save.player();
    CHECK(p.present);
    CHECK(p.gold == 123456);
    CHECK(p.renown == 4000);
    CHECK(p.karma == 7);
    CHECK(p.route == 3);
    CHECK(p.part == 1);
    CHECK(p.chapter == 12);
    CHECK(p.has_run);
    CHECK(p.playthrough == 2);
    CHECK(p.difficulty == 1);
    CHECK(p.mode == 0);
    CHECK(std::string(lord_name(p.route)) == "Theodora");
    const auto units = save.units();
    CHECK(units.size() == 1);
    if (units.empty()) return;
    const Unit& u = units[0];
    CHECK(u.person == 0x0D1E7C01u);
    CHECK(u.klass == 0x0C1A5501u);
    CHECK(u.level == 7);
    CHECK(u.exp_into == 40);
    CHECK(u.max_hp == 48);
    CHECK(u.gains[0] == 2 && u.gains[1] == 3 && u.gains[8] == 6);
    CHECK(u.items.size() == 1 && u.items[0].id == 0x11111111u);
    CHECK(u.skills.size() == 1 && u.skills[0].size() == 1 && u.skills[0][0] == 0x44444444u);
    CHECK(u.classes.size() == 1 && u.classes[0].value == 10 && u.classes[0].flags == 4);
    CHECK(u.masteries.size() == 1 && u.masteries[0].exp == 100);
    const auto convoy = save.convoy();
    CHECK(convoy.size() == 2);
    CHECK(!convoy[0].has_item);
    CHECK(convoy[1].qty == 3 && convoy[1].id == 0x22222222u);
    const auto flags = save.flags();
    CHECK(flags.size() == 6);
    CHECK(flags[0].hash == 0xB1000000u && flags[0].value == 1);
    const auto supports = save.supports(support_ids());
    CHECK(supports.size() == 64);
    CHECK(supports[1].hash == 0xA0000001u && supports[1].points == 10);

    CHECK(save.set_gold(999, &err));
    CHECK(save.player().gold == 999);
    CHECK(!save.set_gold(10000000, &err));
    CHECK(save.player().gold == 999);
    auto gains = u.gains;
    gains[0] = 5;
    CHECK(save.set_gains(0, gains, true, &err));
    CHECK(save.units()[0].max_hp == 51);
    CHECK(save.units()[0].gains[0] == 5);
    CHECK(save.set_level_exp(0, 10, 5, &err));
    CHECK(save.units()[0].level == 10);
    CHECK(save.units()[0].exp_into == 5);
    CHECK(!save.set_level_exp(0, 0, 5, &err));
    CHECK(save.units()[0].level == 10);

    std::vector<Item> items = save.units()[0].items;
    items.push_back(Item{0x33333333u, false, false, {}});
    CHECK(save.set_items(0, items, &err));
    CHECK(save.units()[0].items.size() == 2);
    CHECK(save.units()[0].items[1].id == 0x33333333u);
    CHECK(save.player().gold == 999);
    Save for_items = Save::from_payload(raw, &err);
    auto added = for_items.units()[0].items;
    added.push_back(Item{0x33333333u, false, false, {}});
    CHECK(for_items.set_items(0, added, &err));
    CHECK(fixture::fnv1a(for_items.payload()) == 0x9b6f3f2bu);

    Save fresh = Save::from_payload(raw, &err);
    CHECK(fresh.set_skill_list(0, 0, {0x44444444u, 0x55555555u}, &err));
    CHECK(fresh.units()[0].skills[0].size() == 2);
    CHECK(fixture::fnv1a(fresh.payload()) == 0xb293c534u);
    auto classes = fresh.units()[0].classes;
    classes.push_back(ClassEntry{0x0ABC0001u, 0, 4});
    Save for_class = Save::from_payload(raw, &err);
    CHECK(for_class.set_classes(0, for_class.units()[0].masteries, classes, &err));
    CHECK(for_class.units()[0].classes.size() == 2);
    CHECK(for_class.units()[0].klass == 0x0C1A5501u);
    CHECK(fixture::fnv1a(for_class.payload()) == 0xb97e1ac6u);
    Save for_convoy = Save::from_payload(raw, &err);
    CHECK(for_convoy.set_convoy_slot(1, 9, nullptr, &err));
    CHECK(for_convoy.convoy()[1].qty == 9);
    CHECK(fixture::fnv1a(for_convoy.payload()) == 0xcdc58d00u);

    Save points = Save::from_payload(raw, &err);
    CHECK(points.set_support_points(0xA0000001u, 400, support_ids(), &err));
    CHECK(points.supports(support_ids())[1].points == 400);
    CHECK(!points.set_support_points(0xA0000001u, 3201, support_ids(), &err));
    CHECK(points.set_flag(0xB1000000u, 9, &err));
    CHECK(points.flags()[0].value == 9);
    CHECK(points.set_class(0, 0x0ABC0001u, &err));
    const Unit edited = points.units()[0];
    bool found = false;
    for (const ClassEntry& c : edited.classes)
        if (c.id == 0x0ABC0001u) found = true;
    CHECK(found);
    CHECK(edited.klass == 0x0ABC0001u);
}

static void test_container_and_json() {
    std::string err;
    Save save = Save::from_payload(fixture::payload(), &err);
    CHECK(save.set_run(3, 2, 1, &err));
    const auto file = save.pack(&err);
    CHECK(!file.empty());
    if (file.empty()) {
        std::cerr << "pack: " << err << "\n";
        return;
    }
    Save again = Save::open_bytes(file.data(), file.size(), &err);
    CHECK(again.ok());
    CHECK(again.player().gold == 123456);
    CHECK(again.player().playthrough == 3);
    CHECK(again.player().difficulty == 2);
    CHECK(again.player().mode == 1);
    CHECK(again.payload() == save.payload());
    auto damaged = file;
    if (damaged.size() > 0x130) damaged[0x130] ^= 0xFF;
    Save bad = Save::open_bytes(damaged.data(), damaged.size(), &err);
    CHECK(!bad.ok());
    std::vector<uint8_t> global(64, 0);
    CHECK(!Save::open_bytes(global.data(), global.size(), &err).ok());

    const std::string json = save.to_json(nullptr);
    CHECK(json.find("\"format\": \"fefw-save-edit-1\"") != std::string::npos);
    CHECK(json.find("\"gold\": 123456") != std::string::npos);
    Save imported = Save::from_payload(fixture::payload(), &err);
    const std::string edited = json;
    std::string swapped = edited;
    const std::string from = "\"gold\": 123456";
    const auto at = swapped.find(from);
    CHECK(at != std::string::npos);
    if (at != std::string::npos) swapped.replace(at, from.size(), "\"gold\": 50");
    CHECK(imported.apply_json(swapped, &err));
    CHECK(imported.player().gold == 50);
    CHECK(imported.player().playthrough == 3);
    CHECK(!imported.apply_json("{\"format\":\"nope\"}", &err));
    CHECK(imported.player().gold == 50);
}

static void test_backup_and_quick() {
    const fs::path dir = fs::temp_directory_path() / "fefw-saveedit-test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::string err, backup;
    Save save = Save::from_payload(fixture::payload(), &err);
    auto file = save.pack(&err);
    CHECK(write_file((dir / "Auto").string(), file, &backup, &err));
    CHECK(backup.empty());
    CHECK(save.set_gold(10, &err));
    auto second = save.pack(&err);
    CHECK(write_file((dir / "Auto").string(), second, &backup, &err));
    CHECK(fs::file_size(dir / "Auto.bak") == file.size());
    CHECK(save.set_gold(11, &err));
    auto third = save.pack(&err);
    CHECK(write_file((dir / "Auto").string(), third, &backup, &err));
    CHECK(fs::exists(dir / "Auto.bak1"));
    const auto snap = quick_save(dir.string(), 1);
    CHECK(snap.ok);
    if (!snap.ok) std::cerr << "quick: " << snap.error << "\n";
    CHECK(snap.files == 1);
    Save other = Save::from_payload(fixture::payload(), &err);
    CHECK(other.set_gold(77, &err));
    CHECK(write_file((dir / "Auto").string(), other.pack(&err), &backup, &err));
    const auto loaded = quick_load(dir.string(), 1);
    CHECK(loaded.ok);
    Save back = Save::open_file((dir / "Auto").string(), &err);
    CHECK(back.ok());
    CHECK(back.player().gold == 11);
    CHECK(!quick_save(dir.string(), 0).ok);
    CHECK(!is_slot_name("Global"));
    CHECK(!is_slot_name("Auto.bak"));
    CHECK(is_slot_name("Route_Ism"));
    CHECK(is_slot_name("Chapter_Seo_1_3"));
    fs::remove_all(dir);
}

int main() {
    test_read_and_edits();
    test_container_and_json();
    test_backup_and_quick();
    if (g_fails) {
        std::cerr << g_fails << " checks failed\n";
        return 1;
    }
    std::cout << "save editor checks passed\n";
    return 0;
}
