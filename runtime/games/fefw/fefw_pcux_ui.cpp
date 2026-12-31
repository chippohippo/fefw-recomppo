// SPDX-License-Identifier: GPL-3.0-or-later
// F1 > Controls > PC, and the in-menu key editor ([pc] rebind). Strings passed to tr() are translated in locales/.
#include "fefw_pcux_ui.h"

#include <cstdio>
#include <string>
#include <vector>

#include <imgui.h>

#include "nxrt/config.h"
#include "nxrt/input.h"
#include "nxrt/log.h"
#include "nxrt/menu_i18n.h"
#include "nxrt/pcux.h"
#include "nxrt/platform.h"
#include "play_types.h"
#include "play_ui.h"

namespace nxrt::games::fefw {
namespace {

constexpr const char* kTag = "pc";
using nxrt::gfx::tr;

bool write_key(const char* key, const std::string& value) {
    std::string err;
    if (config_write("pc", key, value, &err)) return true;
    NXLOG_W(kTag, "cannot write [pc] %s: %s", key, err.c_str());
    return false;
}

bool checkbox_key(const char* label, const char* key) {
    bool on = config_get_bool("pc", key, false);
    const bool changed = ImGui::Checkbox(label, &on);
    if (changed && !write_key(key, on ? "1" : "0")) ImGui::TextUnformatted(tr("Could not save this PC setting."));
    return changed;
}

}  // namespace

void draw_pc_section() {
    ImGui::Separator();
    ImGui::TextUnformatted(tr("PC"));
    nxrt::gfx::text_wrapped("%s", tr("Optional PC features. Each one stays off until you turn it on. They are saved in fefw.ini under [pc]."));

    checkbox_key(tr("Change keys in this menu"), "rebind");
    ImGui::TextDisabled("%s", tr("The list of keys becomes buttons. Click one and press the new key, mouse button or wheel. Escape cancels."));

    checkbox_key(tr("Discord Rich Presence"), "discord");
    ImGui::TextDisabled("%s", tr("Tells Discord you are playing, and whether you are in a menu, on the map or in the field. Needs an application id from the Discord developer portal."));
    ImGui::TextUnformatted(tr("Application id"));
    static char client_id[48];
    static bool client_ready = false;
    if (!client_ready) {
        std::snprintf(client_id, sizeof client_id, "%s", config_get_str("pc", "discord_client_id", "").c_str());
        client_ready = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.f);
    ImGui::InputText("##pc_discord_id", client_id, sizeof client_id);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        if (write_key("discord_client_id", client_id)) client_ready = true;
        else ImGui::TextUnformatted(tr("Could not save this PC setting."));
    }

    checkbox_key(tr("Controller connect and disconnect"), "pad_hotplug");
    ImGui::TextDisabled("%s", tr("A note when a controller is plugged in or drops out. The controller you use is remembered, so it stays yours when it is plugged back in."));
    checkbox_key(tr("Pause when the last controller drops"), "pause_on_unplug");

    input::GamepadInfo pads[4];
    const size_t np = input::gamepad_list(pads, 4);
    bool battery = false;
    for (size_t i = 0; i < np; ++i) {
        int pct = 0;
        if (!platform::gamepad_battery_percent(pads[i].id, &pct)) continue;
        battery = true;
        ImGui::TextDisabled("%s %d", tr("Controller battery"), pct);
    }
    if (np > 0 && !battery) ImGui::TextDisabled("%s", tr("No battery reported."));

    checkbox_key(tr("Keyboard shortcuts"), "shortcuts");
    ImGui::TextDisabled("%s", tr("F12 screenshot, F11 fullscreen, F10 button-prompt style, Ctrl+M mute, Ctrl+Up and Ctrl+Down volume."));
    checkbox_key(tr("Slow walk"), "slow_walk");
    ImGui::TextDisabled("%s", tr("Hold Ctrl to walk slower with the keyboard."));
    checkbox_key(tr("Numeric keypad mouse"), "mouse_keys");
    ImGui::TextDisabled("%s", tr("Keypad 8, 2, 4 and 6 move the pointer, 5 clicks and 0 right-clicks. Those keys no longer reach the game."));
    checkbox_key(tr("Remember window position"), "remember_window");
    checkbox_key(tr("Move a borderless window"), "borderless_drag");
    ImGui::TextDisabled("%s", tr("Hold Alt and drag with the left button."));
    checkbox_key(tr("Keep above other windows"), "always_on_top");
    checkbox_key(tr("Confirm closing the window"), "confirm_quit");
    ImGui::TextDisabled("%s", tr("The first close does nothing. Close again within two seconds to quit."));

    const bool hide = config_get_int("pc", "cursor_idle_s", 0) > 0;
    bool hide_on = hide;
    if (ImGui::Checkbox(tr("Hide a still pointer"), &hide_on) && hide_on != hide) {
        if (!write_key("cursor_idle_s", hide_on ? "3" : "0")) ImGui::TextUnformatted(tr("Could not save this PC setting."));
    }
    ImGui::TextDisabled("%s", tr("The pointer hides after a few seconds without moving, and comes back when it moves."));

    checkbox_key(tr("On-screen input"), "input_overlay");
    ImGui::TextDisabled("%s", tr("A small line of the keys and buttons you are holding."));

    if (ImGui::Button(tr("Turn every PC feature off"))) {
        const char* keys[] = {"rebind", "discord", "pad_hotplug", "pause_on_unplug", "shortcuts", "slow_walk", "mouse_keys",
                              "remember_window", "borderless_drag", "always_on_top", "confirm_quit", "input_overlay"};
        for (const char* key : keys) write_key(key, "0");
        write_key("cursor_idle_s", "0");
    }
}

bool draw_key_editor(play::UiHost& host, play::Settings& edit) {
    nxrt::gfx::text_wrapped("%s", tr("Press a key, a mouse button or the wheel. Escape cancels."));
    static int capture_row = -1;
    static std::string notice;
    bool changed = false;
    play::InputId got;
    if (capture_row >= 0) {
        if (host.capture_result(&got)) {
            if (capture_row < static_cast<int>(edit.bindings.size())) {
                std::vector<pcux::BindSlot> slots;
                slots.reserve(edit.bindings.size());
                for (const play::Binding& b : edit.bindings)
                    slots.push_back({play::ctx_name(b.ctx), play::input_name(b.in), play::act_info(b.act).name});
                std::vector<std::string> reserved;
                const bool fps = edit.fps.key.kind == play::InKind::Key && got == edit.fps.key;
                if (host.reserved_key(got) || fps) reserved.push_back(play::input_name(got));
                const pcux::BindVerdict verdict = pcux::bind_try(slots, capture_row, play::input_name(got), reserved);
                if (verdict.code == pcux::BindCode::Reserved) {
                    notice = tr("That input is reserved.");
                    host.begin_capture();
                } else {
                    edit.bindings[static_cast<size_t>(capture_row)].in = got;
                    changed = true;
                    notice = verdict.code == pcux::BindCode::Conflict ? tr("Also bound to another action.") : "";
                    capture_row = -1;
                }
            } else {
                capture_row = -1;
            }
        } else if (!host.capturing()) {
            capture_row = -1;
            notice = tr("Rebinding cancelled.");
        }
    }
    if (edit.bindings.empty()) ImGui::TextDisabled("%s", tr("No keys are bound."));
    for (int i = 0; i < static_cast<int>(edit.bindings.size()); ++i) {
        const play::Binding& b = edit.bindings[static_cast<size_t>(i)];
        std::string label = play::act_info(b.act).name;
        if (b.ctx != play::Ctx::All) label += std::string(" (") + play::ctx_name(b.ctx) + ")";
        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label.c_str());
        ImGui::SameLine();
        const std::string shown = capture_row == i ? std::string(tr("Waiting for a key")) : play::input_name(b.in);
        if (ImGui::Button(shown.c_str())) {
            capture_row = i;
            notice.clear();
            host.begin_capture();
        }
        ImGui::SameLine();
        if (ImGui::Button(tr("Clear key"))) {
            if (capture_row == i) {
                host.cancel_capture();
                capture_row = -1;
            } else if (capture_row > i) {
                --capture_row;
            }
            edit.bindings.erase(edit.bindings.begin() + i);
            notice = tr("Key cleared.");
            changed = true;
            ImGui::PopID();
            break;
        }
        ImGui::PopID();
    }
    if (!notice.empty()) ImGui::TextDisabled("%s", notice.c_str());
    return changed;
}

}  // namespace nxrt::games::fefw
