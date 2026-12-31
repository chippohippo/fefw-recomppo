// SPDX-License-Identifier: GPL-3.0-or-later
// Live RomFS / data-mod reload ([mods] live_reload, off by default). Rebuilds the RomFS image from
// the current profile. Safe when every file the running image already serves keeps the same path,
// offset and size: later reads then see the new bytes. A layout change, a file the game already
// loaded into memory, a GPU texture, a code-mod DLL and an ExeFS patch still need a restart.
#pragma once

#include <string>

namespace nxrt::mod_reload {

bool enabled();

struct Result {
    bool ok = false;
    bool swapped = false;          // the live image was replaced
    bool layout_changed = false;   // paths, offsets or sizes moved: the running mount needs a restart
    std::string note;              // one line for the menu
};

// Rebuilds the RomFS image from the current mounts. When live reload is off, writes the profile
// change only and asks for a restart. When it is on, swaps the live image if the layout is unchanged.
Result reload_now();

// True when two built images serve the same paths at the same offsets and sizes.
bool layout_compatible_for_test(uint64_t old_size, uint32_t old_files, uint64_t new_size, uint32_t new_files);

}  // namespace nxrt::mod_reload
