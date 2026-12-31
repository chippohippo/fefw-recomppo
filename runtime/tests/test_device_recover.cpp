// SPDX-License-Identifier: GPL-3.0-or-later
// Device-loss recovery policy, emergency save backup, and the clean-exit message.
#include "test_framework.h"

#include "nxrt/device_recover.h"

#include <filesystem>
#include <fstream>
#include <string>

NXTEST_GROUP(device_recover)

namespace {

std::filesystem::path g_dir;

void write_file(const std::filesystem::path& p, const std::string& text) {
    std::filesystem::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary) << text;
}

std::string slurp(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

NXTEST(recovery_defaults_off_and_the_test_hook_overrides_it) {
    nxrt::device_recover::set_enabled_for_test(-1);
    CHECK(!nxrt::device_recover::enabled());
    nxrt::device_recover::set_enabled_for_test(1);
    CHECK(nxrt::device_recover::enabled());
    nxrt::device_recover::set_enabled_for_test(0);
    CHECK(!nxrt::device_recover::enabled());
    nxrt::device_recover::set_enabled_for_test(-1);
}

NXTEST(emergency_backup_copies_the_save_folder) {
    g_dir = std::filesystem::temp_directory_path() / "nxrt-device-recover";
    std::error_code ec;
    std::filesystem::remove_all(g_dir, ec);
    const std::filesystem::path save = g_dir / "save";
    write_file(save / "Auto" / "body.bin", "progress");
    std::string out, err;
    CHECK(nxrt::device_recover::backup_saves(save.string(), &out, &err));
    CHECK(!out.empty());
    CHECK(std::filesystem::is_directory(out));
    CHECK_EQ(slurp(std::filesystem::path(out) / "Auto" / "body.bin"), "progress");
    CHECK_EQ(slurp(save / "Auto" / "body.bin"), "progress");
    std::filesystem::remove_all(g_dir, ec);
}

NXTEST(missing_save_folder_is_not_an_error) {
    std::string out, err;
    CHECK(nxrt::device_recover::backup_saves("", &out, &err));
    CHECK(out.empty());
    CHECK(nxrt::device_recover::backup_saves("nxrt-no-such-save-dir", &out, &err));
}

NXTEST(exit_message_names_the_backup_and_asks_for_a_restart) {
    const std::string with = nxrt::device_recover::exit_message("C:/saves/save-emergency-1", "vkQueuePresentKHR");
    CHECK(with.find("graphics device was lost") != std::string::npos);
    CHECK(with.find("vkQueuePresentKHR") != std::string::npos);
    CHECK(with.find("save-emergency-1") != std::string::npos);
    CHECK(with.find("start the game again") != std::string::npos);
    const std::string none = nxrt::device_recover::exit_message("", "");
    CHECK(none.find("No save folder") != std::string::npos);
}
