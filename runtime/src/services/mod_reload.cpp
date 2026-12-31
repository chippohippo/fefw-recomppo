// SPDX-License-Identifier: GPL-3.0-or-later
// Live RomFS / data-mod reload. Rebuilds the image from the current mounts and swaps it in when the
// layout is unchanged, so a mounted game keeps reading at the offsets it already parsed.
#include "nxrt/mod_reload.h"

#include "nxrt/config.h"
#include "nxrt/features.h"
#include "nxrt/log.h"
#include "services_internal.h"

namespace nxrt::mod_reload {

bool enabled() {
    if (features::enabled("mods_live_reload")) return true;
    return config_get_bool("mods", "live_reload", false);
}

bool layout_compatible_for_test(uint64_t old_size, uint32_t old_files, uint64_t new_size, uint32_t new_files) {
    return old_size == new_size && old_files == new_files;
}

Result reload_now() {
    Result r;
    features::invalidate_mods();
    if (!enabled()) {
        r.ok = true;
        r.note = "Saved. RomFS and data mods load the next time the game starts. Turn on Live mod reload to apply a layout-safe change now.";
        return r;
    }
    std::string err;
    bool layout_changed = false;
    if (!services::romfs_reload(&err, &layout_changed)) {
        r.note = err.empty() ? "Could not rebuild the RomFS image." : err;
        return r;
    }
    r.ok = true;
    r.layout_changed = layout_changed;
    r.swapped = !layout_changed;
    if (layout_changed) {
        r.note = "The new mods change file paths or sizes. Restart the game to load them. Code mods and ExeFS patches always need a restart.";
    } else {
        r.note = "RomFS and data mods reloaded. Files the game already loaded into memory, GPU textures, code-mod DLLs and ExeFS patches still need a restart.";
    }
    NXLOG_I("mods", "live reload: %s", r.note.c_str());
    return r;
}

}  // namespace nxrt::mod_reload
