// SPDX-License-Identifier: GPL-3.0-or-later
// Vulkan device-loss recovery ([diag] device_recover, off by default). After VK_ERROR_DEVICE_LOST the
// host recreates the logical device, the swapchain, and the NVN back end's GPU objects. Guest NVN
// objects stay alive; textures and pools are imported again on the next use. When that rebuild cannot
// finish, the save folder is copied to an emergency backup and the process exits with a clear message.
#pragma once

#include <cstdint>
#include <string>

namespace nxrt::gfx {
class Device;
class Renderer;
}

namespace nxrt::device_recover {

// True when [diag] device_recover is on (ini, environment, or the mod-menu feature).
bool enabled();

// Copies [fs] save_dir to a sibling folder named save-emergency-<timestamp>. Empty save_dir is a no-op
// that still succeeds. *out_path receives the backup folder. Tests pass explicit folders.
bool backup_saves(const std::string& save_dir, std::string* out_path, std::string* err = nullptr);

// Writes the device-lost report path into the emergency message the player sees.
std::string exit_message(const std::string& backup_path, const std::string& why);

// Called from the renderer when a Vulkan call returns VK_ERROR_DEVICE_LOST. Writes the report (the
// caller already logged it). When recovery is off, ends the process the way the old path did. When
// recovery is on, copies saves, rebuilds the device, and returns true so the caller can skip the
// lost frame. On failure, shows the message and exits. Never returns false.
bool handle_lost(gfx::Device* dev, gfx::Renderer* rend, const char* where, int result, uint64_t frames,
                 const std::string& report);

// Drops overlay / NVN / renderer objects that belong to a lost device, rebuilds Device and Renderer
// in place, then brings the NVN back end and the overlay back. False with *err on failure.
bool rebuild_graphics(gfx::Device* dev, gfx::Renderer* rend, std::string* err);

// Tests: pretend recovery is on or off without the ini. -1 restores the real setting.
void set_enabled_for_test(int on);

}  // namespace nxrt::device_recover
