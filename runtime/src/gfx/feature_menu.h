// SPDX-License-Identifier: GPL-3.0-or-later
// In-game mod menu (nxrt/features.h). Drawn by the overlay while its mod-menu key is held open.
#pragma once

namespace nxrt::gfx {

// Builds the menu into the current ImGui frame. True when the player asked to close it.
bool draw_feature_menu();

}  // namespace nxrt::gfx
