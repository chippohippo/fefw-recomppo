// SPDX-License-Identifier: GPL-3.0-or-later
// Optional features and mod profiles.
//
// Another stream turns a feature on from fefw.ini and from the in-game mod menu (F9, [mods] menu_key)
// by registering it here. The whole call is add(); the feature then reads enabled(). Every feature
// defaults to off. The ini key is [section] key (section defaults to "features", key defaults to the
// id). The environment variable NXRT_<SECTION>_<KEY> wins over the ini, as for every other key.
// off_value / on_value keep a non-boolean key working: the menu writes those strings, and any other
// value that is not the off value counts as on (so battle_skip = instant stays on).
//
// Register from a function that already runs: the game's install (GamePlay::install) or a code mod's
// nxmod_init. A static constructor in a static library is not enough: the linker drops the file when
// nothing calls it. apply_startup() runs at the end of play::start, after those registrations, and
// again when the RomFS is built if play mode never started. A Live feature's on_change runs there
// and whenever set_enabled changes the value. A Restart feature reads enabled() the next time it
// sets itself up; the menu still saves the key immediately.
//
// on_change is given the whole state, including false at startup. Off must be cheap. The function
// and its user pointer have to stay valid for the process. It runs on the thread that toggled the
// feature (the presenting thread, from the mod menu) or on the thread that called apply_startup.
//
// Mod profiles are separate from features. [mods] profile = all (the default) loads every installed
// mod, which is how the game already behaved. none loads none. Any other name is a file
// mods/profiles/<name>.txt that lists romfs mods and loose data folders. See docs/FEATURES.md.
#pragma once

#include <string>
#include <vector>

namespace nxrt::features {

enum class Apply {
    Live,     // on_change runs at startup and on every change after that
    Restart,  // saved now; the feature reads enabled() when it next sets itself up
};

using ChangeFn = void (*)(bool on, void* user);

struct Desc {
    const char* id = nullptr;           // [a-z0-9_], starts with a letter or digit, at most 64 characters
    const char* name = nullptr;         // label in the mod menu
    const char* description = nullptr;  // one line under the label; null is an empty line
    const char* section = nullptr;      // ini section; null means "features"
    const char* key = nullptr;          // ini key; null means id
    ChangeFn on_change = nullptr;       // Live only; ignored for Restart
    void* user = nullptr;
    Apply apply = Apply::Restart;
    const char* off_value = nullptr;    // written when the menu turns it off; null means "false"
    const char* on_value = nullptr;     // written when the menu turns it on; null means "true"
};

// False when the id, name or ini key is missing or invalid, the id or the section+key is already
// registered, or the key is one the mod menu itself uses ([mods] menu_key, profile, profiles, data).
bool add(const Desc& desc);

bool enabled(const char* id);

// Stores the value and, when an ini file is in use, writes it. A Live on_change runs when the stored
// value changes. False when the id is unknown, an environment variable overrides the key, or the ini
// could not be written. *err receives a short reason.
bool set_enabled(const char* id, bool on, std::string* err = nullptr);

struct Row {
    std::string id;
    std::string name;
    std::string description;
    std::string section;
    std::string key;
    bool on = false;
    bool live = false;
};
// Registration order.
std::vector<Row> list();

// Runs every Live on_change once with the current value. A later add() of a Live feature runs its
// own callback. Calling this again does nothing.
void apply_startup();

// Drops registered features, the startup flag and the mod-menu's cached mod list. Tests only.
void reset_for_test();

// The mod menu calls this when it opens so a mods folder changed on disk shows up. Tests may too.
void invalidate_mods();

// ---- profiles -----------------------------------------------------------------
// all (also empty or "*") loads every installed mod and no loose data folder.
// none loads neither. Anything else is a profile file.

std::string active_profile();   // the ini value, or "all" when the key is missing
bool loads_every_mod();
bool set_active_profile(const char* name, std::string* err = nullptr);

std::string profiles_dir();   // [mods] profiles, or <mods>/profiles
std::string data_dir();       // [mods] data, or <mods>/data
std::vector<std::string> profile_names();

struct Entry {
    bool data = false;   // false: a mod folder (its romfs overlay and its exefs DLL); true: a data folder
    std::string value;
    bool on = true;      // a line that starts with '#' is stored with on = false
};

bool read_profile(const char* name, std::vector<Entry>& out, std::string* err = nullptr);
bool write_profile(const char* name, const std::vector<Entry>& entries, std::string* err = nullptr);
// Turns one line on or off and keeps the rest of the file, including comments. Appends a line when
// turning on something the file does not mention.
bool set_profile_entry(const char* name, bool data, const std::string& value, bool on, std::string* err = nullptr);
// New file listing every mod installed right now (no data folders). False when the name is reserved,
// invalid, or the file is already there.
bool create_profile(const char* name, std::string* err = nullptr);
// Moves one profile line so later lines still win on the same file. from and to are indices into
// read_profile's list. False when the profile or the indices are invalid.
bool move_profile_entry(const char* name, size_t from, size_t to, std::string* err = nullptr);

struct Choice {
    bool data = false;
    std::string id;     // pass this to set_profile_entry
    std::string label;
    bool selected = false;
};
// Installed mods, then loose data folders. `selected` is what the active profile loads.
std::vector<Choice> mod_choices();

struct Mount {
    std::string name;
    std::string host_dir;   // laid over the game's RomFS; later entries win on the same file
    bool data = false;
};
// With all: every installed mod's romfs folder, in the usual sorted order, and no data folder.
// With none, or a profile file that cannot be read: nothing.
std::vector<Mount> active_mounts();

// False when a profile does not name this mod folder. True when every mod is loaded.
bool mod_enabled(const std::string& mod_name);

}  // namespace nxrt::features
