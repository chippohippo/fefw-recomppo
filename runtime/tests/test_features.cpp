// SPDX-License-Identifier: GPL-3.0-or-later
// Feature registry and mod profiles (nxrt/features.h).
#include "nxrt/config.h"
#include "nxrt/features.h"
#include "test_framework.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

NXTEST_GROUP(features)

namespace {

int g_hits = 0;
bool g_last = false;

void on_change(bool on, void*) {
    ++g_hits;
    g_last = on;
}

std::string slurp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

bool contains(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

struct Temp {
    std::filesystem::path dir;
    Temp() {
        nxrt::features::reset_for_test();
        g_hits = 0;
        g_last = false;
        dir = std::filesystem::temp_directory_path() / "nxrt-features-2990";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(mods());
        write_ini("[features]\n");
        reload();
    }
    ~Temp() {
        nxrt::features::reset_for_test();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        nxrt::config_clear();
    }
    std::filesystem::path ini() const { return dir / "fefw.ini"; }
    std::filesystem::path mods() const { return dir / "mods"; }
    void write_ini(const std::string& text) { std::ofstream(ini(), std::ios::binary | std::ios::trunc) << text; }
    void reload() {
        nxrt::config_load_file(ini().string().c_str());
        nxrt::config_set("fs", "mods", mods().string().c_str());
        nxrt::config_set("mods", "profiles", (mods() / "profiles").string().c_str());
        nxrt::config_set("mods", "data", (mods() / "data").string().c_str());
    }
    void mod_folder(const char* name) { std::filesystem::create_directories(mods() / name / "romfs"); }
    void data_folder(const char* name) { std::filesystem::create_directories(mods() / "data" / name / "GameData"); }
};

nxrt::features::Desc demo(bool live) {
    nxrt::features::Desc d;
    d.id = "demo";
    d.name = "Demo";
    d.description = "A feature that does nothing but remember a flag.";
    d.on_change = live ? &on_change : nullptr;
    d.apply = live ? nxrt::features::Apply::Live : nxrt::features::Apply::Restart;
    return d;
}

struct Env {
    explicit Env(const char* value) { _putenv_s("NXRT_FEATURES_DEMO", value); }
    ~Env() { _putenv_s("NXRT_FEATURES_DEMO", ""); }
};

}  // namespace

NXTEST(defaults_off_and_rejects_bad_registration) {
    Temp t;
    CHECK(!nxrt::features::add(nxrt::features::Desc{}));
    nxrt::features::Desc bad = demo(false);
    bad.id = "Demo";
    CHECK(!nxrt::features::add(bad));
    bad.id = "demo";
    bad.section = "mods";
    bad.key = "profile";
    CHECK(!nxrt::features::add(bad));
    CHECK(nxrt::features::add(demo(false)));
    CHECK(!nxrt::features::add(demo(false)));
    CHECK(!nxrt::features::enabled("demo"));
    CHECK(!nxrt::features::enabled("missing"));
    const std::vector<nxrt::features::Row> rows = nxrt::features::list();
    REQUIRE(rows.size() == 1);
    CHECK_EQ(rows[0].id, "demo");
    CHECK_EQ(rows[0].section, "features");
    CHECK_EQ(rows[0].key, "demo");
    CHECK(!rows[0].on);
    CHECK(!rows[0].live);
    CHECK_EQ(g_hits, 0);
}

NXTEST(ini_and_toggle_and_env) {
    Temp t;
    t.write_ini("[features]\ndemo = true\n");
    t.reload();
    CHECK(nxrt::features::add(demo(false)));
    CHECK(nxrt::features::enabled("demo"));
    CHECK_EQ(g_hits, 0);   // Restart does not call on_change
    nxrt::features::apply_startup();
    CHECK_EQ(g_hits, 0);

    std::string err;
    CHECK(nxrt::features::set_enabled("demo", false, &err));
    CHECK(!nxrt::features::enabled("demo"));
    CHECK(contains(slurp(t.ini()), "demo = false"));

    {
        Env env("true");
        CHECK(nxrt::features::enabled("demo"));
        CHECK(!nxrt::features::set_enabled("demo", false, &err));
        CHECK(contains(err, "NXRT_FEATURES_DEMO"));
        CHECK(nxrt::features::enabled("demo"));
    }
    CHECK(!nxrt::features::enabled("demo"));
}

NXTEST(valued_keys_keep_custom_ini_values) {
    Temp t;
    t.write_ini("[qol]\nbattle_skip = instant\nspeed = 3\n");
    t.reload();
    nxrt::features::Desc skip;
    skip.id = "qol_battle_skip";
    skip.name = "Battle skip";
    skip.section = "qol";
    skip.key = "battle_skip";
    skip.off_value = "off";
    skip.on_value = "fast";
    CHECK(nxrt::features::add(skip));
    CHECK(nxrt::features::enabled("qol_battle_skip"));
    nxrt::features::Desc speed;
    speed.id = "qol_speed";
    speed.name = "Game clock speed";
    speed.section = "qol";
    speed.key = "speed";
    speed.off_value = "1";
    speed.on_value = "2";
    CHECK(nxrt::features::add(speed));
    CHECK(nxrt::features::enabled("qol_speed"));
    std::string err;
    CHECK(nxrt::features::set_enabled("qol_battle_skip", false, &err));
    CHECK(!nxrt::features::enabled("qol_battle_skip"));
    CHECK(contains(slurp(t.ini()), "battle_skip = off"));
    CHECK(nxrt::features::set_enabled("qol_speed", true, &err));
    CHECK(contains(slurp(t.ini()), "speed = 2"));
}

NXTEST(live_callback_runs_at_startup_and_on_change) {
    Temp t;
    CHECK(nxrt::features::add(demo(true)));
    CHECK_EQ(g_hits, 0);
    nxrt::features::apply_startup();
    nxrt::features::apply_startup();
    CHECK_EQ(g_hits, 1);
    CHECK(!g_last);

    CHECK(nxrt::features::set_enabled("demo", true, nullptr));
    CHECK_EQ(g_hits, 2);
    CHECK(g_last);
    CHECK(nxrt::features::set_enabled("demo", true, nullptr));
    CHECK_EQ(g_hits, 2);

    nxrt::features::reset_for_test();
    g_hits = 0;
    nxrt::features::apply_startup();
    t.write_ini("[features]\ndemo = true\n");
    t.reload();
    CHECK(nxrt::features::add(demo(true)));
    CHECK_EQ(g_hits, 1);
    CHECK(g_last);
}

NXTEST(custom_section_and_two_features_keep_order) {
    Temp t;
    t.write_ini("[fefw]\nfast_supports = on\n");
    t.reload();
    nxrt::features::Desc a;
    a.id = "fast_supports";
    a.name = "Faster supports";
    a.description = "Half the support points per rank.";
    a.section = "fefw";
    a.key = "fast_supports";
    nxrt::features::Desc b;
    b.id = "renown_x2";
    b.name = "Double renown";
    b.description = "Battles give twice the renown.";
    CHECK(nxrt::features::add(a));
    CHECK(nxrt::features::add(b));
    CHECK(nxrt::features::enabled("fast_supports"));
    CHECK(!nxrt::features::enabled("renown_x2"));
    const std::vector<nxrt::features::Row> rows = nxrt::features::list();
    REQUIRE(rows.size() == 2);
    CHECK_EQ(rows[0].id, "fast_supports");
    CHECK_EQ(rows[0].section, "fefw");
    CHECK_EQ(rows[1].id, "renown_x2");
    CHECK_EQ(rows[1].key, "renown_x2");
}

NXTEST(profile_all_loads_romfs_and_skips_data_and_disabled_folders) {
    Temp t;
    t.mod_folder("Alpha");
    t.mod_folder("Beta");
    t.mod_folder("_hidden");
    t.data_folder("extra");
    CHECK(nxrt::features::loads_every_mod());
    CHECK_EQ(nxrt::features::active_profile(), "all");
    const std::vector<nxrt::features::Mount> mounts = nxrt::features::active_mounts();
    REQUIRE(mounts.size() == 2);
    CHECK_EQ(mounts[0].name, "Alpha");
    CHECK_EQ(mounts[1].name, "Beta");
    CHECK(!mounts[0].data);
    CHECK(!mounts[1].data);
    CHECK(nxrt::features::mod_enabled("Alpha"));
    const std::vector<nxrt::features::Choice> choices = nxrt::features::mod_choices();
    REQUIRE(choices.size() == 3);   // Alpha, Beta, data extra
    CHECK(!choices[0].data);
    CHECK(choices[2].data);
    CHECK(!choices[2].selected);
}

NXTEST(named_profile_orders_romfs_then_data_and_leaf_match) {
    Temp t;
    t.mod_folder("Alpha");
    t.mod_folder("Beta");
    t.mod_folder("pack/Gamma");
    t.data_folder("extra");
    std::filesystem::create_directories(t.mods() / "profiles");
    {
        std::ofstream out(t.mods() / "profiles" / "second.txt", std::ios::binary);
        out << "# keep me\nromfs Beta\n# romfs Alpha\ndata extra\nromfs Gamma\n";
    }
    std::string err;
    CHECK(nxrt::features::set_active_profile("second", &err));
    CHECK(contains(slurp(t.ini()), "profile = second"));
    CHECK(!nxrt::features::loads_every_mod());

    std::vector<nxrt::features::Entry> entries;
    CHECK(nxrt::features::read_profile("second", entries, &err));
    REQUIRE(entries.size() == 4);
    CHECK(!entries[1].on);   // Alpha commented out
    CHECK(entries[2].data);

    const std::vector<nxrt::features::Mount> mounts = nxrt::features::active_mounts();
    REQUIRE(mounts.size() == 3);
    CHECK_EQ(mounts[0].name, "Beta");
    CHECK(mounts[1].data);
    CHECK_EQ(std::filesystem::path(mounts[1].host_dir).filename().string(), "extra");
    CHECK_EQ(mounts[2].name, "pack/Gamma");
    CHECK(nxrt::features::mod_enabled("Beta"));
    CHECK(nxrt::features::mod_enabled("pack/Gamma"));
    CHECK(!nxrt::features::mod_enabled("Alpha"));

    CHECK(nxrt::features::set_profile_entry("second", false, "Alpha", true, &err));
    CHECK(contains(slurp(t.mods() / "profiles" / "second.txt"), "# keep me"));
    CHECK(nxrt::features::mod_enabled("Alpha"));
    const std::vector<std::string> names = nxrt::features::profile_names();
    REQUIRE(names.size() == 1);
    CHECK_EQ(names[0], "second");
}

NXTEST(create_profile_snapshots_installed_mods_and_none_loads_nothing) {
    Temp t;
    t.mod_folder("Alpha");
    t.mod_folder("Beta");
    t.data_folder("extra");
    std::string err;
    CHECK(!nxrt::features::create_profile("all", &err));
    CHECK(!nxrt::features::create_profile("..", &err));
    CHECK(nxrt::features::create_profile("second-run", &err));
    CHECK(!nxrt::features::create_profile("second-run", &err));
    CHECK(nxrt::features::set_active_profile("second-run", &err));
    std::vector<nxrt::features::Entry> created;
    CHECK(nxrt::features::read_profile("second-run", created, &err));
    CHECK_EQ(created.size(), 2u);
    const std::vector<nxrt::features::Mount> mounts = nxrt::features::active_mounts();
    REQUIRE(mounts.size() == 2);
    CHECK(!mounts[0].data);
    CHECK(!mounts[1].data);

    CHECK(nxrt::features::set_profile_entry("second-run", false, "Alpha", false, &err));
    const std::vector<nxrt::features::Mount> left = nxrt::features::active_mounts();
    REQUIRE(left.size() == 1);
    CHECK_EQ(left[0].name, "Beta");

    CHECK(nxrt::features::set_active_profile("none", &err));
    CHECK(nxrt::features::active_mounts().empty());
    CHECK(!nxrt::features::mod_enabled("Beta"));

    CHECK(nxrt::features::set_active_profile("missing", &err));
    CHECK(nxrt::features::active_mounts().empty());
    CHECK(!nxrt::features::mod_enabled("Beta"));
}

NXTEST(data_name_without_a_path_resolves_under_the_data_folder) {
    Temp t;
    t.data_folder("extra");
    std::string err;
    CHECK(nxrt::features::write_profile("packs", {nxrt::features::Entry{true, "extra", true}}, &err));
    CHECK(nxrt::features::set_active_profile("packs", &err));
    const std::vector<nxrt::features::Mount> mounts = nxrt::features::active_mounts();
    REQUIRE(mounts.size() == 1);
    CHECK(mounts[0].data);
    CHECK(std::filesystem::is_directory(mounts[0].host_dir));
}
