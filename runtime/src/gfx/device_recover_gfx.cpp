// SPDX-License-Identifier: GPL-3.0-or-later
// Rebuilds the Vulkan device, swapchain, NVN GPU objects and overlay after VK_ERROR_DEVICE_LOST.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

#include "nxrt/device_recover.h"
#include "nxrt/diag.h"
#include "nxrt/gfx.h"
#include "nxrt/log.h"
#include "nxrt/nvn_backend.h"
#include "nxrt/play.h"
#include "nxrt/services.h"

namespace nxrt::device_recover {
namespace {

constexpr const char* kTag = "recover";

[[noreturn]] void clean_exit(const std::string& backup, const std::string& why) {
    const std::string msg = exit_message(backup, why);
    NXLOG_E(kTag, "%s", msg.c_str());
    log_flush();
    MessageBoxA(nullptr, msg.c_str(), "Fortune's Weave", MB_OK | MB_ICONERROR);
    ExitProcess(5);
}

}  // namespace

bool rebuild_graphics(gfx::Device* dev, gfx::Renderer* rend, std::string* err) {
    auto fail = [&](const char* m) {
        if (err) *err = m;
        NXLOG_E(kTag, "%s", m);
        return false;
    };
    if (!dev || !rend) return fail("no graphics device to rebuild");
    play::drop_overlay_for_recover();
    if (nvn::backend_installed() && !nvn::drop_lost_backend()) return fail("could not drop the lost NVN back end");
    rend->drop_lost();
    std::string why;
    if (!dev->rebuild_after_loss(&why)) return fail(why.empty() ? "could not recreate the Vulkan device" : why.c_str());
    if (!rend->rebuild_after_loss(&why)) return fail(why.empty() ? "could not recreate the swapchain" : why.c_str());
    if (nvn::backend_installed() && !nvn::rebind_backend_after_loss()) return fail("could not recreate the NVN GPU objects");
    if (!play::recreate_overlay_after_recover()) NXLOG_W(kTag, "the overlay did not come back; the game can still run");
    NXLOG_I(kTag, "graphics device recovered after a loss");
    return true;
}

bool handle_lost(gfx::Device* dev, gfx::Renderer* rend, const char* where, int result, uint64_t frames,
                 const std::string& report) {
    (void)report;
    if (!enabled()) {
#ifdef _WIN32
        TerminateProcess(GetCurrentProcess(), 5);
#endif
        std::_Exit(5);
    }
    NXLOG_E(kTag, "device lost at %s (%d, frames %llu); trying to recover ([diag] device_recover)", where ? where : "?",
            result, static_cast<unsigned long long>(frames));
    std::string backup, berr;
    if (!backup_saves(services::save_dir(), &backup, &berr))
        NXLOG_W(kTag, "emergency save backup failed: %s", berr.c_str());
    if (dev) dev->mark_lost();
    std::string err;
    if (rebuild_graphics(dev, rend, &err)) {
        NXLOG_I(kTag, "recovered from device loss; the next frame rebuilds textures from game memory");
        return true;
    }
    clean_exit(backup, err.empty() ? (where ? where : "device lost") : err);
}

}  // namespace nxrt::device_recover
