// SPDX-License-Identifier: GPL-3.0-or-later
// Device-loss recovery policy, save backup, and the clean-exit message. The Vulkan rebuild itself
// lives in src/gfx/device_recover_gfx.cpp so this file stays usable from nxrt_tests without a GPU.
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>

#include "nxrt/config.h"
#include "nxrt/device_recover.h"
#include "nxrt/features.h"
#include "nxrt/log.h"
#include "nxrt/services.h"

namespace nxrt::device_recover {
namespace {

constexpr const char* kTag = "recover";
int g_test_enabled = -1;

std::string stamp() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d%02d%02d-%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                  tm.tm_min, tm.tm_sec);
    return buf;
}

}  // namespace

bool enabled() {
    if (g_test_enabled >= 0) return g_test_enabled != 0;
    if (features::enabled("diag_device_recover")) return true;
    return config_get_bool("diag", "device_recover", false);
}

void set_enabled_for_test(int on) { g_test_enabled = on; }

bool backup_saves(const std::string& save_dir, std::string* out_path, std::string* err) {
    namespace fs = std::filesystem;
    if (out_path) out_path->clear();
    if (save_dir.empty()) return true;
    std::error_code ec;
    const fs::path src = fs::u8path(save_dir);
    if (!fs::exists(src, ec)) return true;
    const fs::path dest = src.parent_path() / fs::u8path("save-emergency-" + stamp());
    fs::create_directories(dest, ec);
    if (ec) {
        if (err) *err = "could not create the emergency save folder";
        return false;
    }
    fs::copy(src, dest, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        if (err) *err = "could not copy the save folder";
        return false;
    }
    const std::u8string u = dest.u8string();
    if (out_path) out_path->assign(reinterpret_cast<const char*>(u.data()), u.size());
    NXLOG_I(kTag, "emergency save backup written to %s", out_path ? out_path->c_str() : "");
    return true;
}

std::string exit_message(const std::string& backup_path, const std::string& why) {
    std::string m = "The graphics device was lost";
    if (!why.empty()) {
        m += " (";
        m += why;
        m += ")";
    }
    m += ". The game cannot continue on this device.";
    if (!backup_path.empty()) {
        m += " An emergency copy of the saves is in ";
        m += backup_path;
        m += ".";
    } else {
        m += " No save folder was found to copy.";
    }
    m += " Close this window and start the game again.";
    return m;
}

}  // namespace nxrt::device_recover
