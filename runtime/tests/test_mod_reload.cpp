// SPDX-License-Identifier: GPL-3.0-or-later
// Live RomFS reload and profile reorder.
#include "test_framework.h"

#include "nxrt/config.h"
#include "nxrt/features.h"
#include "nxrt/mod_reload.h"
#include "nxrt/services.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

NXTEST_GROUP(mod_reload)

namespace {

struct Temp {
    std::filesystem::path dir;
    Temp() {
        nxrt::features::reset_for_test();
        nxrt::services::reset_all();
        dir = std::filesystem::temp_directory_path() / "nxrt-mod-reload";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(rom());
        std::filesystem::create_directories(mods());
        write(rom() / "a.bin", "base");
        nxrt::config_set("fs", "romfs", rom().string().c_str());
        nxrt::config_set("fs", "mods", mods().string().c_str());
        nxrt::config_set("fs", "romfs_cache", "0");
        nxrt::config_set("mods", "profiles", (mods() / "profiles").string().c_str());
        nxrt::config_set("mods", "data", (mods() / "data").string().c_str());
        nxrt::config_set("mods", "live_reload", "false");
    }
    ~Temp() {
        nxrt::features::reset_for_test();
        nxrt::services::reset_all();
        nxrt::config_clear();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    std::filesystem::path rom() const { return dir / "romfs"; }
    std::filesystem::path mods() const { return dir / "mods"; }
    static void write(const std::filesystem::path& p, const std::string& s) {
        std::filesystem::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary) << s;
    }
};

}  // namespace

NXTEST(layout_check_requires_the_same_size_and_file_count) {
    CHECK(nxrt::mod_reload::layout_compatible_for_test(100, 4, 100, 4));
    CHECK(!nxrt::mod_reload::layout_compatible_for_test(100, 4, 120, 4));
    CHECK(!nxrt::mod_reload::layout_compatible_for_test(100, 4, 100, 5));
}

NXTEST(live_reload_defaults_off) {
    Temp t;
    CHECK(!nxrt::mod_reload::enabled());
    const nxrt::mod_reload::Result r = nxrt::mod_reload::reload_now();
    CHECK(r.ok);
    CHECK(!r.swapped);
    CHECK(r.note.find("next time the game starts") != std::string::npos);
}

NXTEST(same_size_overlay_reload_updates_the_live_image) {
    Temp t;
    t.write(t.mods() / "Patch" / "romfs" / "a.bin", "mod!");
    nxrt::config_set("mods", "live_reload", "true");
    CHECK(nxrt::mod_reload::enabled());
    std::string err;
    bool changed = false;
    CHECK(nxrt::services::romfs_reload(&err, &changed));
    std::vector<uint8_t> got;
    CHECK(nxrt::services::romfs_read_file("/a.bin", got));
    CHECK_EQ(std::string(got.begin(), got.end()), "mod!");
    t.write(t.mods() / "Patch" / "romfs" / "a.bin", "NEW!");
    CHECK(nxrt::services::romfs_reload(&err, &changed));
    CHECK(!changed);
    CHECK(nxrt::services::romfs_read_file("/a.bin", got));
    CHECK_EQ(std::string(got.begin(), got.end()), "NEW!");
}

NXTEST(layout_change_keeps_the_running_image) {
    Temp t;
    nxrt::config_set("mods", "live_reload", "true");
    std::string err;
    bool changed = false;
    CHECK(nxrt::services::romfs_reload(&err, &changed));
    std::vector<uint8_t> got;
    CHECK(nxrt::services::romfs_read_file("/a.bin", got));
    t.write(t.mods() / "Extra" / "romfs" / "b.bin", "added");
    nxrt::features::invalidate_mods();
    CHECK(nxrt::services::romfs_reload(&err, &changed));
    CHECK(changed);
    CHECK(nxrt::services::romfs_read_file("/a.bin", got));
    CHECK(!nxrt::services::romfs_read_file("/b.bin", got));
}

NXTEST(profile_rows_can_be_reordered) {
    Temp t;
    std::filesystem::create_directories(t.mods() / "Alpha" / "romfs");
    std::filesystem::create_directories(t.mods() / "Beta" / "romfs");
    std::filesystem::create_directories(t.mods() / "profiles");
    {
        std::ofstream out(t.mods() / "profiles" / "run.txt", std::ios::binary);
        out << "romfs Alpha\nromfs Beta\n";
    }
    std::string err;
    CHECK(nxrt::features::set_active_profile("run", &err));
    CHECK(nxrt::features::move_profile_entry("run", 0, 1, &err));
    std::vector<nxrt::features::Entry> entries;
    CHECK(nxrt::features::read_profile("run", entries, &err));
    REQUIRE(entries.size() == 2);
    CHECK_EQ(entries[0].value, "Beta");
    CHECK_EQ(entries[1].value, "Alpha");
    const std::vector<nxrt::features::Mount> mounts = nxrt::features::active_mounts();
    REQUIRE(mounts.size() == 2);
    CHECK_EQ(mounts[0].name, "Beta");
    CHECK_EQ(mounts[1].name, "Alpha");
}
