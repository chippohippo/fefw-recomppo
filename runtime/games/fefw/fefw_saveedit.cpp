// SPDX-License-Identifier: GPL-3.0-or-later
// In-game save editor. Off unless [fefw] save_editor = 1. The hotkey ([fefw] save_editor_key, F6) opens this window
// instead of the F1 menu. Edits stay in memory until Write. Write checks the slot, keeps a backup, and refuses a file
// the game has replaced since the window loaded. SAVEEDIT local toggle: the keys are plain [fefw] entries so a later
// mod menu can move them without changing the editor.
#include "fefw_game.h"
#include "saveedit/save_edit.h"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_set>
#include <vector>

#include "imgui.h"
#include "nxrt/config.h"
#include "nxrt/log.h"
#include "nxrt/overlay.h"
#include "nxrt/services.h"

namespace nxrt::games::fefw {
namespace {

namespace fs = std::filesystem;
using saveedit::Save;

std::atomic<bool> g_mode{false};
std::atomic<bool> g_from_hotkey{false};
int g_last_frame = -1000;
gfx::Overlay* g_overlay = nullptr;

bool enabled() { return config_get_bool("fefw", "save_editor", false); }

fs::path to_path(const std::string& s) {
#if defined(_WIN32)
    return fs::u8path(s);
#else
    return fs::path(s);
#endif
}

bool parse_hex(const char* text, uint32_t* id) {
    if (!text || !id) return false;
    while (*text == ' ') ++text;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text += 2;
    if (!*text) return false;
    uint32_t v = 0;
    int n = 0;
    for (; *text && *text != ' '; ++text, ++n) {
        if (n >= 8) return false;
        int d = -1;
        if (*text >= '0' && *text <= '9') d = *text - '0';
        else if (*text >= 'a' && *text <= 'f') d = *text - 'a' + 10;
        else if (*text >= 'A' && *text <= 'F') d = *text - 'A' + 10;
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    *id = v;
    return true;
}

void put_hex(char* dst, size_t n, uint32_t id) { std::snprintf(dst, n, "%08x", id); }

struct Editor {
    bool loaded = false;
    bool overwrite = false;
    std::string folder;
    std::string status;
    std::vector<uint8_t> loaded_payload;
    Save save;
    saveedit::Names names;
    int unit = 0;
    int shown = -1;
    int gold = 0, renown = 0, karma = 0;
    int playthrough = 0, difficulty = 0, mode = 0;
    bool has_run = false;
    int level = 1, exp = 0, hp = 1;
    int gains[saveedit::kStatCount] = {};
    char class_id[16] = {};
    std::vector<std::array<char, 16>> items;
    std::vector<std::string> skills;
    char support_hash[16] = {};
    int support_points = 0;
    char flag_hash[16] = {};
    int flag_value = 0;
    int convoy_slot = 0;
    int convoy_qty = 0;
    char convoy_item[16] = {};
    char json_path[512] = {};
};

Editor& editor() {
    static Editor ed;
    return ed;
}

std::string slot_folder() {
    const std::string chosen = config_get_str("fefw", "save_editor_dir", "");
    if (!chosen.empty()) return chosen;
    return saveedit::find_slot_dir(services::save_dir());
}

void pull_unit(Editor& ed) {
    const auto units = ed.save.units();
    if (units.empty()) return;
    if (ed.unit < 0 || ed.unit >= static_cast<int>(units.size())) ed.unit = 0;
    const saveedit::Unit& u = units[static_cast<size_t>(ed.unit)];
    ed.level = u.level;
    ed.exp = u.exp_into;
    ed.hp = u.max_hp;
    for (int i = 0; i < saveedit::kStatCount; ++i) ed.gains[i] = u.gains[static_cast<size_t>(i)];
    put_hex(ed.class_id, sizeof ed.class_id, u.klass);
    ed.items.clear();
    for (const saveedit::Item& it : u.items) {
        std::array<char, 16> row{};
        put_hex(row.data(), row.size(), it.id);
        ed.items.push_back(row);
    }
    ed.skills.clear();
    for (const auto& list : u.skills) {
        std::string line;
        for (uint32_t id : list) {
            if (!line.empty()) line += ' ';
            char b[16];
            put_hex(b, sizeof b, id);
            line += b;
        }
        ed.skills.push_back(std::move(line));
    }
    ed.shown = ed.unit;
}

void pull(Editor& ed) {
    const saveedit::Player p = ed.save.player();
    ed.gold = static_cast<int>(p.gold);
    ed.renown = static_cast<int>(p.renown);
    ed.karma = static_cast<int>(p.karma);
    ed.has_run = p.has_run;
    ed.playthrough = p.playthrough;
    ed.difficulty = p.difficulty;
    ed.mode = p.mode;
    pull_unit(ed);
}

bool load_folder(Editor& ed, const std::string& folder) {
    ed.folder = folder;
    ed.loaded = false;
    if (folder.empty()) {
        ed.status = "No save folder. Set [fefw] save_editor_dir to the folder that holds Auto.";
        return false;
    }
    std::string err;
    ed.save = Save::open_file((to_path(folder) / "Auto").string(), &err);
    if (!ed.save.ok()) {
        ed.status = err.empty() ? "Auto did not open" : err;
        return false;
    }
    ed.loaded_payload = ed.save.payload();
    ed.names = saveedit::Names::load_dir(config_get_str("fefw", "save_editor_names", ""), &err);
    std::snprintf(ed.json_path, sizeof ed.json_path, "%s", (to_path(folder) / "Auto.edit.json").string().c_str());
    ed.loaded = true;
    ed.unit = 0;
    ed.shown = -1;
    pull(ed);
    const saveedit::Player p = ed.save.player();
    const char* lord = saveedit::lord_name(p.route);
    ed.status = std::string("Loaded Auto") + (lord[0] ? std::string(" · ") + lord : "") + " P" + std::to_string(p.part) + " Ch" + std::to_string(p.chapter) +
                ". Write saves a backup first. Continue from the slot again to see it in game.";
    return true;
}

bool fail_unit(std::string* err) {
    *err = "that unit is not in this slot";
    return false;
}

bool apply_fields(Editor& ed, Save* next, std::string* err) {
    if (ed.gold < 0) return (*err = "gold cannot be negative", false);
    if (ed.renown < 0) return (*err = "renown cannot be negative", false);
    if (ed.karma < 0) return (*err = "karma cannot be negative", false);
    if (!next->set_gold(static_cast<uint32_t>(ed.gold), err)) return false;
    if (!next->set_renown(static_cast<uint32_t>(ed.renown), err)) return false;
    if (!next->set_karma(static_cast<uint32_t>(ed.karma), err)) return false;
    if (ed.has_run && !next->set_run(ed.playthrough, ed.difficulty, ed.mode, err)) return false;
    const auto units = next->units();
    if (units.empty()) return true;
    if (ed.unit < 0 || ed.unit >= static_cast<int>(units.size())) return fail_unit(err);
    if (!next->set_level_exp(ed.unit, ed.level, ed.exp, err)) return false;
    std::array<int16_t, saveedit::kStatCount> gains{};
    for (int i = 0; i < saveedit::kStatCount; ++i) {
        if (ed.gains[i] < -32768 || ed.gains[i] > 32767) {
            *err = "a stat gain must fit in a signed 16-bit value";
            return false;
        }
        gains[static_cast<size_t>(i)] = static_cast<int16_t>(ed.gains[i]);
    }
    if (!next->set_gains(ed.unit, gains, false, err)) return false;
    if (!next->set_max_hp(ed.unit, ed.hp, err)) return false;
    if (ed.class_id[0]) {
        uint32_t cid = 0;
        if (!parse_hex(ed.class_id, &cid)) {
            *err = "the class id is not hex";
            return false;
        }
        if (cid != units[static_cast<size_t>(ed.unit)].klass && !next->set_class(ed.unit, cid, err)) return false;
    }
    std::vector<saveedit::Item> items;
    const auto previous = units[static_cast<size_t>(ed.unit)].items;
    for (size_t i = 0; i < ed.items.size(); ++i) {
        uint32_t id = 0;
        if (!parse_hex(ed.items[i].data(), &id)) {
            *err = "an item id is not hex";
            return false;
        }
        saveedit::Item it;
        it.id = id;
        if (i < previous.size() && previous[i].id == id) it = previous[i];
        else it.id = id;
        items.push_back(it);
    }
    if (!next->set_items(ed.unit, items, err)) return false;
    for (int li = 0; li < static_cast<int>(ed.skills.size()); ++li) {
        std::vector<uint32_t> ids;
        const char* p = ed.skills[static_cast<size_t>(li)].c_str();
        while (*p) {
            while (*p == ' ') ++p;
            if (!*p) break;
            char tok[16];
            int n = 0;
            while (*p && *p != ' ' && n < 15) tok[n++] = *p++;
            tok[n] = 0;
            uint32_t id = 0;
            if (!parse_hex(tok, &id)) {
                *err = "a skill id is not hex";
                return false;
            }
            ids.push_back(id);
        }
        if (!next->set_skill_list(ed.unit, li, ids, err)) return false;
    }
    return true;
}

bool write_auto(Editor& ed) {
    std::string err;
    const fs::path path = to_path(ed.folder) / "Auto";
    Save on_disk = Save::open_file(path.string(), &err);
    if (on_disk.ok() && on_disk.payload() != ed.loaded_payload && !ed.overwrite) {
        ed.status = "Auto changed since it was opened (the game may have saved). Tick overwrite, or reload.";
        return false;
    }
    const std::vector<uint8_t> file = ed.save.pack(&err);
    if (file.empty()) {
        ed.status = err.empty() ? "the slot did not pack" : err;
        return false;
    }
    std::string backup;
    if (!saveedit::write_file(path.string(), file, &backup, &err)) {
        ed.status = err;
        return false;
    }
    std::string notes;
    if (config_get_bool("fefw", "save_editor_also_route", false)) {
        const int route = ed.save.player().route;
        const std::string json = ed.save.to_json(&ed.names);
        std::error_code ec;
        for (const fs::directory_entry& ent : fs::directory_iterator(to_path(ed.folder), ec)) {
            const std::string name = ent.path().filename().string();
            if (name.rfind("Route_", 0) != 0) continue;
            std::string route_backup;
            Save route_save = Save::open_file(ent.path().string(), &err);
            if (!route_save.ok() || route_save.player().route != route) continue;
            if (!route_save.apply_json(json, &err)) {
                notes += name + " was left unchanged (" + err + "). ";
                continue;
            }
            const auto packed = route_save.pack(&err);
            if (packed.empty() || !saveedit::write_file(ent.path().string(), packed, &route_backup, &err))
                notes += name + " was not written (" + err + "). ";
        }
    }
    Save again = Save::open_file(path.string(), &err);
    if (again.ok()) {
        ed.save = std::move(again);
        ed.loaded_payload = ed.save.payload();
        pull(ed);
    }
    ed.status = (backup.empty() ? "Wrote Auto. " : "Wrote Auto. Backup: " + backup + ". ") + notes;
    NXLOG_I("fefw.save", "%s", ed.status.c_str());
    return true;
}

void draw_window(gfx::Overlay& ov) {
    Editor& ed = editor();
    if (!ed.loaded) load_folder(ed, slot_folder());
    if (ed.shown != ed.unit) pull_unit(ed);
    const ImVec2 disp = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, disp.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(disp.x - 48.f, 920.f), std::min(disp.y - 48.f, 720.f)), ImGuiCond_Always);
    if (!ImGui::Begin("Save editor", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize)) {
        ImGui::End();
        return;
    }
    ImGui::TextUnformatted("Edits the Auto slot on disk. The running game keeps its loaded copy until you continue from the slot.");
    ImGui::TextWrapped("%s", ed.status.c_str());
    if (!ed.loaded) {
        if (ImGui::Button("Reload") && !slot_folder().empty()) load_folder(ed, slot_folder());
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            g_mode.store(false);
            ov.request_hide();
        }
        ImGui::End();
        return;
    }
    ImGui::InputInt("Gold", &ed.gold);
    ImGui::InputInt("Renown exp", &ed.renown);
    ImGui::InputInt("Karma", &ed.karma);
    if (ed.has_run) {
        ImGui::InputInt("Playthrough", &ed.playthrough);
        ImGui::InputInt("Difficulty", &ed.difficulty);
        ImGui::InputInt("Mode", &ed.mode);
    }
    const auto units = ed.save.units();
    if (!units.empty()) {
        const saveedit::Unit& shown = units[static_cast<size_t>(std::clamp(ed.unit, 0, static_cast<int>(units.size()) - 1))];
        const std::string preview = ed.names.label(ed.names.units, shown.person);
        if (ImGui::BeginCombo("Unit", preview.c_str())) {
            for (int i = 0; i < static_cast<int>(units.size()); ++i) {
                const std::string label = ed.names.label(ed.names.units, units[static_cast<size_t>(i)].person);
                if (ImGui::Selectable(label.c_str(), i == ed.unit)) {
                    ed.unit = i;
                    pull_unit(ed);
                }
            }
            ImGui::EndCombo();
        }
        ImGui::InputInt("Level", &ed.level);
        ImGui::InputInt("EXP into level", &ed.exp);
        ImGui::InputInt("Max HP", &ed.hp);
        for (int i = 0; i < saveedit::kStatCount; ++i) ImGui::InputInt(saveedit::stat_name(i), &ed.gains[i]);
        ImGui::InputText("Class id", ed.class_id, sizeof ed.class_id);
        ImGui::TextUnformatted("Inventory (hex ids). Remove drops a row. Add appends one.");
        for (int i = 0; i < static_cast<int>(ed.items.size()); ++i) {
            ImGui::PushID(i);
            ImGui::InputText("##item", ed.items[static_cast<size_t>(i)].data(), ed.items[static_cast<size_t>(i)].size());
            ImGui::SameLine();
            if (ImGui::Button("Remove")) {
                ed.items.erase(ed.items.begin() + i);
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
        }
        if (ImGui::Button("Add item")) ed.items.push_back({});
        for (int li = 0; li < static_cast<int>(ed.skills.size()); ++li) {
            ImGui::PushID(1000 + li);
            char label[64];
            std::snprintf(label, sizeof label, "%s", saveedit::skill_list_name(li));
            char buf[512];
            std::snprintf(buf, sizeof buf, "%s", ed.skills[static_cast<size_t>(li)].c_str());
            if (ImGui::InputText(label, buf, sizeof buf)) ed.skills[static_cast<size_t>(li)] = buf;
            ImGui::PopID();
        }
    }
    ImGui::Separator();
    ImGui::InputText("Support hash", ed.support_hash, sizeof ed.support_hash);
    ImGui::InputInt("Support points", &ed.support_points);
    if (ImGui::Button("Set support points")) {
        uint32_t hash = 0;
        std::string err;
        Save next = ed.save;
        if (!parse_hex(ed.support_hash, &hash) || !next.set_support_points(hash, static_cast<uint32_t>(std::max(0, ed.support_points)), ed.names.support_hashes, &err))
            ed.status = err.empty() ? "that support hash is not hex, or the names folder has no support_points.json" : err;
        else {
            ed.save = std::move(next);
            ed.status = "Support points are staged. Write Auto to store them.";
        }
    }
    ImGui::InputText("Flag hash", ed.flag_hash, sizeof ed.flag_hash);
    ImGui::InputInt("Flag value", &ed.flag_value);
    if (ImGui::Button("Set flag")) {
        uint32_t hash = 0;
        std::string err;
        Save next = ed.save;
        if (!parse_hex(ed.flag_hash, &hash) || !next.set_flag(hash, ed.flag_value, &err)) ed.status = err.empty() ? "that flag hash is not hex" : err;
        else {
            ed.save = std::move(next);
            ed.status = "Flag is staged. Write Auto to store it.";
        }
    }
    ImGui::InputInt("Convoy row", &ed.convoy_slot);
    ImGui::InputInt("Convoy quantity", &ed.convoy_qty);
    ImGui::InputText("Convoy item", ed.convoy_item, sizeof ed.convoy_item);
    if (ImGui::Button("Set convoy row")) {
        std::string err;
        Save next = ed.save;
        saveedit::Item item;
        const saveedit::Item* use = nullptr;
        if (ed.convoy_item[0] && parse_hex(ed.convoy_item, &item.id)) use = &item;
        if (!next.set_convoy_slot(ed.convoy_slot, ed.convoy_qty, use, &err)) ed.status = err;
        else {
            ed.save = std::move(next);
            ed.status = "Convoy row is staged. Write Auto to store it.";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Repair convoy")) {
        std::string err;
        Save next = ed.save;
        std::unordered_set<uint32_t> known;
        for (const auto& kv : ed.names.items) known.insert(kv.first);
        if (!next.repair_convoy(known, &err)) ed.status = err;
        else {
            ed.save = std::move(next);
            ed.status = "Convoy list was rebuilt and staged. Write Auto to store it. The original stays in Auto.bak after that write.";
        }
    }
    ImGui::Separator();
    ImGui::Checkbox("Overwrite if the game saved since open", &ed.overwrite);
    if (ImGui::Button("Write Auto")) {
        std::string err;
        Save next = ed.save;
        if (!apply_fields(ed, &next, &err)) ed.status = err;
        else {
            ed.save = std::move(next);
            write_auto(ed);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Reload")) load_folder(ed, ed.folder);
    ImGui::InputText("JSON", ed.json_path, sizeof ed.json_path);
    if (ImGui::Button("Export JSON")) {
        std::string err;
        Save next = ed.save;
        if (!apply_fields(ed, &next, &err)) ed.status = err;
        else {
            const std::string text = next.to_json(&ed.names);
            std::ofstream out(to_path(ed.json_path), std::ios::binary | std::ios::trunc);
            if (!out) ed.status = "could not write the JSON";
            else {
                out << text;
                ed.status = std::string("Exported ") + ed.json_path;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Import JSON")) {
        std::ifstream in(to_path(ed.json_path), std::ios::binary);
        if (!in) ed.status = "could not read the JSON";
        else {
            std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            std::string err;
            Save next = ed.save;
            if (!next.apply_json(text, &err)) ed.status = err;
            else {
                ed.save = std::move(next);
                pull(ed);
                ed.status = "Imported into the editor. Write Auto to store it.";
            }
        }
    }
    int slots = static_cast<int>(config_get_int("fefw", "save_quick_slots", 0));
    if (slots < 0) slots = 0;
    if (slots > saveedit::kMaxQuickSlots) slots = saveedit::kMaxQuickSlots;
    for (int i = 1; i <= slots; ++i) {
        ImGui::PushID(2000 + i);
        char save_l[32], load_l[32];
        std::snprintf(save_l, sizeof save_l, "Quick save %d", i);
        std::snprintf(load_l, sizeof load_l, "Quick load %d", i);
        if (ImGui::Button(save_l)) {
            const auto r = saveedit::quick_save(ed.folder, i);
            ed.status = r.ok ? "Snapshot stored in " + r.path : r.error;
        }
        ImGui::SameLine();
        if (ImGui::Button(load_l)) {
            const auto r = saveedit::quick_load(ed.folder, i);
            if (!r.ok) ed.status = r.error;
            else {
                load_folder(ed, ed.folder);
                ed.status = "Restored quick slot " + std::to_string(i) + ". The previous files were backed up.";
            }
        }
        ImGui::PopID();
    }
    if (ImGui::Button("Close") || (ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !ImGui::IsAnyItemActive())) {
        g_mode.store(false);
        ov.request_hide();
    }
    ImGui::End();
}

}  // namespace

void saveedit_bind(gfx::Overlay& overlay) {
    g_overlay = &overlay;
    if (!enabled()) return;
    const std::string key = config_get_str("fefw", "save_editor_key", "F6");
    const std::string settings_key = config_get_str("gfx", "overlay_key", "F1");
    if (key == settings_key) {
        NXLOG_W("fefw.save", "save_editor_key is the same as the settings key; the save editor hotkey is off");
        return;
    }
    const SDL_Scancode sc = SDL_GetScancodeFromName(key.c_str());
    if (sc == SDL_SCANCODE_UNKNOWN || sc == static_cast<SDL_Scancode>(overlay.toggle_scancode())) {
        NXLOG_W("fefw.save", "unknown save_editor_key '%s'; the save editor hotkey is off", key.c_str());
        return;
    }
    overlay.set_extra_key(static_cast<int>(sc), [] {
        if (!g_overlay) return;
        if (g_mode.load() && g_overlay->visible()) {
            g_mode.store(false);
            g_overlay->set_visible(false);
        } else {
            g_from_hotkey.store(true);
            g_mode.store(true);
            if (!g_overlay->visible()) g_overlay->set_visible(true);
        }
    });
    NXLOG_I("fefw.save", "save editor armed (%s). It writes nothing until you apply.", key.c_str());
}

bool saveedit_draw(play::UiHost&, gfx::Overlay& overlay) {
    if (!enabled() || !g_mode.load()) return false;
    const int frame = ImGui::GetFrameCount();
    const bool opened = frame != g_last_frame + 1;
    g_last_frame = frame;
    if (opened && !g_from_hotkey.exchange(false)) {
        g_mode.store(false);
        return false;
    }
    g_from_hotkey.store(false);
    draw_window(overlay);
    return true;
}

}  // namespace nxrt::games::fefw
