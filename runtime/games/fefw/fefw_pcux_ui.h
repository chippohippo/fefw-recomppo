// SPDX-License-Identifier: GPL-3.0-or-later
// F1 controls for the optional PC features (include/nxrt/pcux.h).
#pragma once

namespace nxrt::play {
class UiHost;
struct Settings;
}  // namespace nxrt::play

namespace nxrt::games::fefw {

void draw_pc_section();
// The in-menu key editor. Shown instead of the read-only list while [pc] rebind is on. True when bindings changed.
bool draw_key_editor(play::UiHost& host, play::Settings& edit);

}  // namespace nxrt::games::fefw
