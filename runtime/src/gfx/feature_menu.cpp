// SPDX-License-Identifier: GPL-3.0-or-later
// Mod menu: every feature registered with nxrt/features.h, and the RomFS / data mods of the active profile.
#include "feature_menu.h"

#include "nxrt/config.h"
#include "nxrt/features.h"

#include <imgui.h>

#include <algorithm>
#include <string>

namespace nxrt::gfx {
namespace {

std::string g_note;
char g_profile_name[65] = {};

bool same_text(const std::string& a, const char* b) {
    size_t n = 0;
    while (b[n]) ++n;
    if (a.size() != n) return false;
    for (size_t i = 0; i < n; ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}
bool same_text(const std::string& a, const std::string& b) { return same_text(a, b.c_str()); }

void note_from(bool ok, const std::string& err, const char* ok_text) {
    if (!ok) g_note = err.empty() ? "Could not save that." : err;
    else g_note = ok_text;
}

}  // namespace

bool draw_feature_menu() {
    const ImGuiIO& io = ImGui::GetIO();
    const float scale = std::clamp(io.DisplaySize.y / 1080.f, 1.f, 3.f);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(560.f * scale, std::min(io.DisplaySize.y - 48.f, 680.f * scale)), ImGuiCond_FirstUseEver);

    bool open = true;
    if (!ImGui::Begin("Mods", &open)) {
        ImGui::End();
        return !open;
    }

    const std::string hotkey = nxrt::config_get_str("mods", "menu_key", "F3");
    const bool hotkey_off = hotkey.empty() || same_text(hotkey, "none");
    if (hotkey_off) ImGui::TextWrapped("Optional features and mod profiles. Each feature is off until you turn it on. Close with Esc.");
    else ImGui::TextWrapped("Optional features and mod profiles. Each feature is off until you turn it on. Close with %s or Esc.", hotkey.c_str());

    ImGui::SeparatorText("Features");
    const std::vector<nxrt::features::Row> rows = nxrt::features::list();
    if (rows.empty()) {
        ImGui::TextWrapped("No optional features are registered in this build yet.");
    }
    for (const nxrt::features::Row& row : rows) {
        ImGui::PushID(row.id.c_str());
        bool on = row.on;
        if (ImGui::Checkbox(row.name.c_str(), &on)) {
            std::string err;
            note_from(nxrt::features::set_enabled(row.id.c_str(), on, &err), err,
                      row.live ? "On now." : "Saved. This one applies the next time the game starts.");
        }
        if (!row.description.empty()) {
            ImGui::PushTextWrapPos(0.f);
            ImGui::TextDisabled("%s", row.description.c_str());
            ImGui::PopTextWrapPos();
        }
        ImGui::TextDisabled("%s    [%s] %s", row.live ? "Applies now" : "Next launch", row.section.c_str(), row.key.c_str());
        ImGui::PopID();
        ImGui::Spacing();
    }

    ImGui::SeparatorText("Mod profile");
    ImGui::TextWrapped("All installed mods is the normal load. A named profile loads only the RomFS mods and data folders you tick. "
                       "That change applies the next time the game starts.");
    const std::string active = nxrt::features::active_profile();
    const bool every = nxrt::features::loads_every_mod();
    const bool none = same_text(active, "none");
    const bool named = !every && !none;
    const std::vector<std::string> names = nxrt::features::profile_names();
    const char* preview = every ? "All installed mods" : none ? "No mods" : active.c_str();
    if (ImGui::BeginCombo("Profile", preview)) {
        auto pick = [&](const char* id, const char* label, bool current) {
            ImGui::PushID(id);
            if (ImGui::Selectable(label, current)) {
                std::string err;
                note_from(nxrt::features::set_active_profile(id, &err), err, "Saved. This profile loads the next time the game starts.");
            }
            ImGui::PopID();
        };
        pick("all", "All installed mods", every);
        pick("none", "No mods", none);
        for (const std::string& name : names) pick(name.c_str(), name.c_str(), named && same_text(name, active));
        ImGui::EndCombo();
    }

    std::string profile_err;
    std::vector<nxrt::features::Entry> entries;
    if (named && !nxrt::features::read_profile(active.c_str(), entries, &profile_err))
        ImGui::TextWrapped("%s", profile_err.c_str());

    const bool editable = named && profile_err.empty();
    ImGui::BeginDisabled(!editable);
    for (const nxrt::features::Choice& choice : nxrt::features::mod_choices()) {
        ImGui::PushID(choice.data ? "data" : "romfs");
        ImGui::PushID(choice.id.c_str());
        bool on = choice.selected;
        const std::string label = (choice.data ? "data  " : "romfs  ") + choice.label;
        if (ImGui::Checkbox(label.c_str(), &on) && editable) {
            std::string err;
            note_from(nxrt::features::set_profile_entry(active.c_str(), choice.data, choice.id, on, &err), err,
                      "Saved. This profile loads the next time the game starts.");
        }
        ImGui::PopID();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    if (!editable && !named) ImGui::TextDisabled("Pick or create a profile to choose mods.");

    ImGui::Spacing();
    ImGui::SetNextItemWidth(220.f * scale);
    ImGui::InputTextWithHint("##profile_name", "New profile name", g_profile_name, sizeof g_profile_name);
    ImGui::SameLine();
    if (ImGui::Button("Create profile")) {
        std::string err;
        const bool made = nxrt::features::create_profile(g_profile_name, &err);
        if (!made) note_from(false, err, "");
        else {
            const std::string created = g_profile_name;
            const bool saved = nxrt::features::set_active_profile(created.c_str(), &err);
            note_from(saved, err, "Profile created from the mods installed now. It loads the next time the game starts.");
            if (saved) g_profile_name[0] = '\0';
        }
    }
    ImGui::TextDisabled("A new profile starts with every mod that is installed now, and no data folder.");

    if (!g_note.empty()) {
        ImGui::Spacing();
        ImGui::TextWrapped("%s", g_note.c_str());
    }
    ImGui::Spacing();
    bool close = false;
    if (ImGui::Button("Close")) close = true;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopup)) close = true;

    ImGui::End();
    return close || !open;
}

}  // namespace nxrt::gfx
