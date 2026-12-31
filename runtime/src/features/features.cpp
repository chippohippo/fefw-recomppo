// SPDX-License-Identifier: GPL-3.0-or-later
// Feature registry and per-profile RomFS / data mod loading. The mod menu (src/gfx/feature_menu.cpp)
// and the RomFS builder (src/services/fs.cpp) are the callers; docs/FEATURES.md is the contract.
#define _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING

#include "nxrt/features.h"

#include "nxrt/config.h"
#include "nxrt/log.h"

#include "../services/services_internal.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

namespace nxrt::features {
namespace {

constexpr const char* kTag = "features";
constexpr const char* kFeaturesSection = "features";

struct Feature {
    std::string id;
    std::string name;
    std::string description;
    std::string section;
    std::string key;
    ChangeFn on_change = nullptr;
    void* user = nullptr;
    Apply apply = Apply::Restart;
    std::string off_value;
    std::string on_value;
};

struct Lists {
    bool valid = false;
    std::string root;
    std::vector<services::RomfsMod> mods;
    std::vector<std::string> data_ids;
};

struct State {
    std::mutex mu;
    std::vector<Feature> features;
    bool started = false;
    Lists lists;
};

State& state() {
    static State s;
    return s;
}

std::filesystem::path upath(const std::string& s) { return std::filesystem::u8path(s); }

std::string u8s(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

std::string generic_u8(const std::filesystem::path& p) {
    std::string s = u8s(p);
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}

std::string lower_copy(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

bool ieq(const std::string& a, const std::string& b) { return lower_copy(a) == lower_copy(b); }

std::string trim(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r')) --e;
    return s.substr(b, e - b);
}

std::string slashes(std::string s) {
    for (char& c : s)
        if (c == '\\') c = '/';
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

std::string leaf_of(const std::string& name) {
    const std::string s = slashes(name);
    const size_t p = s.find_last_of('/');
    return p == std::string::npos ? s : s.substr(p + 1);
}

bool valid_token(const char* s) {
    if (!s || !*s) return false;
    const size_t n = std::strlen(s);
    if (n > 64) return false;
    auto ok = [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; };
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return false;
    for (size_t i = 0; i < n; ++i)
        if (!ok(static_cast<unsigned char>(s[i]))) return false;
    return true;
}

bool valid_profile_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    const unsigned char c0 = static_cast<unsigned char>(name[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || (c0 >= '0' && c0 <= '9'))) return false;
    for (unsigned char c : name) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return !ieq(name, "all") && !ieq(name, "none");
}

enum class Kind { All, None, Named };

Kind classify(const std::string& raw) {
    const std::string s = lower_copy(trim(raw));
    if (s.empty() || s == "all" || s == "*") return Kind::All;
    if (s == "none") return Kind::None;
    return Kind::Named;
}

bool reserved_mod_key(const std::string& section, const std::string& key) {
    return ieq(section, "mods") && (ieq(key, "menu_key") || ieq(key, "profile") || ieq(key, "profiles") || ieq(key, "data"));
}

void invoke(ChangeFn fn, bool on, void* user, const std::string& id) {
    if (!fn) return;
    try {
        fn(on, user);
    } catch (const std::exception& ex) {
        NXLOG_E(kTag, "%s: callback raised an exception: %s", id.c_str(), ex.what());
    } catch (...) {
        NXLOG_E(kTag, "%s: callback raised an exception", id.c_str());
    }
}

bool valued(const Feature& f) { return !f.off_value.empty() || !f.on_value.empty(); }

bool read_on(const Feature& f) {
    if (!valued(f)) return config_get_bool(f.section.c_str(), f.key.c_str(), false);
    if (!config_has(f.section.c_str(), f.key.c_str())) return false;
    const std::string v = trim(config_get_str(f.section.c_str(), f.key.c_str(), ""));
    if (v.empty()) return false;
    if (!f.off_value.empty() && ieq(v, f.off_value)) return false;
    return true;
}

// ---- profiles file -----------------------------------------------------------------------------------------------

std::string profile_header(const std::string& name) {
    // A line whose first word is romfs or data is a mod, even when commented out, so this header stays prose.
    return "# Profile \"" + name + "\"\n"
           "# One folder per line. The first word is the kind, then the folder. A hash at the start of a line turns it off.\n"
           "# Later lines win when two mods replace the same file. Kinds are documented in docs/FEATURES.md.\n";
}

struct Line {
    std::string raw;
    bool entry = false;
    Entry e;
};

bool parse_entry_text(const std::string& text, bool on, Entry& out) {
    std::string s = trim(text);
    if (s.empty()) return false;
    const size_t sp = s.find_first_of(" \t");
    const std::string word = lower_copy(sp == std::string::npos ? s : s.substr(0, sp));
    const std::string rest = sp == std::string::npos ? std::string() : trim(s.substr(sp));
    if (rest.empty() || rest.find('\n') != std::string::npos || rest.find('\r') != std::string::npos) return false;
    if (word == "romfs" || word == "mod") {
        out = Entry{false, slashes(rest), on};
        return true;
    }
    if (word == "data") {
        out = Entry{true, slashes(rest), on};
        return true;
    }
    return false;
}

std::vector<Line> parse_lines(const std::string& text) {
    std::vector<Line> out;
    size_t start = 0;
    bool first = true;
    while (start <= text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) nl = text.size();
        std::string raw = text.substr(start, nl - start);
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (first) {
            first = false;
            if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF && static_cast<unsigned char>(raw[1]) == 0xBB &&
                static_cast<unsigned char>(raw[2]) == 0xBF)
                raw = raw.substr(3);
        }
        Line line;
        line.raw = raw;
        std::string body = trim(raw);
        bool on = true;
        if (!body.empty() && body[0] == '#') {
            on = false;
            body = trim(body.substr(1));
        }
        if (parse_entry_text(body, on, line.e)) line.entry = true;
        out.push_back(std::move(line));
        if (nl == text.size()) break;
        start = nl + 1;
    }
    if (!out.empty() && out.back().raw.empty() && !out.back().entry) out.pop_back();
    return out;
}

std::string serialize_entry(const Entry& e) {
    return std::string(e.on ? "" : "# ") + (e.data ? "data " : "romfs ") + slashes(e.value);
}

std::string serialize_lines(const std::vector<Line>& lines) {
    std::string text;
    for (const Line& line : lines) {
        if (line.entry) text += serialize_entry(line.e);
        else text += line.raw;
        text += '\n';
    }
    return text;
}

bool value_ok(const std::string& v) {
    if (v.empty() || v.size() > 260) return false;
    for (char c : v)
        if (c == '\n' || c == '\r' || c == '\0') return false;
    return true;
}

bool romfs_match(const std::string& mod_name, const std::string& want) {
    if (ieq(mod_name, want)) return true;
    if (want.find('/') != std::string::npos) return false;   // a full path only matches that path
    return ieq(leaf_of(mod_name), want);
}

bool data_match(const std::string& entry, const std::string& id) {
    if (ieq(slashes(entry), slashes(id))) return true;
    if (entry.find('/') == std::string::npos && ieq(entry, leaf_of(id))) return true;
    return false;
}

bool same_entry(const Entry& e, bool data, const std::string& value) {
    if (e.data != data) return false;
    if (data) return data_match(e.value, value);
    return romfs_match(value, e.value) || romfs_match(e.value, value);
}

std::filesystem::path profiles_path_dir() { return upath(profiles_dir()); }

std::filesystem::path find_profile_file(const std::string& name, bool* found) {
    if (found) *found = false;
    namespace fs = std::filesystem;
    const fs::path dir = profiles_path_dir();
    std::error_code ec;
    try {
        for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
            if (!e.is_regular_file(ec)) continue;
            if (!ieq(generic_u8(e.path().extension()), ".txt")) continue;
            if (!ieq(generic_u8(e.path().stem()), name)) continue;
            if (found) *found = true;
            return e.path();
        }
    } catch (const std::exception&) {
    }
    return dir / upath(name + ".txt");
}

bool read_text(const std::filesystem::path& path, std::string& text, std::string* err) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (err) *err = "no profile file " + generic_u8(path);
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (text.size() > 1024 * 1024) {
        if (err) *err = "profile file is too large";
        return false;
    }
    return true;
}

bool write_text(const std::filesystem::path& path, const std::string& text, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        if (err) *err = "cannot create " + generic_u8(path.parent_path());
        return false;
    }
    const fs::path tmp = path.native() + L".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (err) *err = "cannot write " + generic_u8(tmp);
            return false;
        }
        out << text;
        out.flush();
        if (!out) {
            if (err) *err = "cannot write " + generic_u8(tmp);
            fs::remove(tmp, ec);
            return false;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        std::error_code rm;
        fs::remove(tmp, rm);
        if (err) *err = "cannot replace " + generic_u8(path);
        return false;
    }
    return true;
}

bool load_entries(const std::string& name, std::vector<Entry>& out, std::string* err) {
    out.clear();
    if (!valid_profile_name(name)) {
        if (err) *err = "invalid profile name";
        return false;
    }
    bool found = false;
    const std::filesystem::path path = find_profile_file(name, &found);
    if (!found) {
        if (err) *err = "no profile file " + generic_u8(path);
        return false;
    }
    std::string text;
    if (!read_text(path, text, err)) return false;
    for (const Line& line : parse_lines(text))
        if (line.entry) out.push_back(line.e);
    return true;
}

std::string path_for_profile(const std::filesystem::path& p) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path abs = fs::absolute(p, ec);
    const fs::path use = ec ? p : abs;
    const fs::path cwd = fs::current_path(ec);
    if (!ec) {
        const fs::path rel = fs::relative(use, cwd, ec);
        if (!ec) {
            const std::string r = generic_u8(rel);
            if (!r.empty() && r != "." && r.rfind("../", 0) != 0 && r != "..") return r;
        }
    }
    return generic_u8(use);
}

bool is_dir(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::is_directory(p, ec);
}

std::string absolute_dir(const std::filesystem::path& p) {
    if (!is_dir(p)) return {};
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(p, ec);
    if (ec) return {};
    return u8s(abs);
}

std::string resolve_data_dir(const std::string& value) {
    const std::string want = slashes(value);
    if (want.empty()) return {};
    if (const std::string direct = absolute_dir(upath(want)); !direct.empty()) return direct;
    if (const std::string under_data = absolute_dir(upath(data_dir()) / upath(leaf_of(want))); !under_data.empty()) return under_data;
    return absolute_dir(upath(services::mods_dir()) / upath(want));
}

std::vector<std::string> discover_data() {
    std::vector<std::string> out;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path root = upath(data_dir());
    if (!fs::is_directory(root, ec)) return out;
    try {
        for (const fs::directory_entry& e : fs::directory_iterator(root, ec)) {
            if (!e.is_directory(ec)) continue;
            const std::string leaf = generic_u8(e.path().filename());
            if (leaf.empty() || leaf[0] == '.' || leaf[0] == '-' || leaf[0] == '_') continue;
            out.push_back(path_for_profile(e.path()));
        }
    } catch (const std::exception& ex) {
        NXLOG_W(kTag, "reading %s stopped: %s", data_dir().c_str(), ex.what());
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lower_copy(a) < lower_copy(b); });
    return out;
}

Lists copy_lists() {
    State& s = state();
    const std::string root = services::mods_dir();
    {
        std::lock_guard<std::mutex> lock(s.mu);
        if (s.lists.valid && s.lists.root == root) return s.lists;
    }
    Lists next;
    next.valid = true;
    next.root = root;
    next.mods = services::installed_mods();
    next.data_ids = discover_data();
    std::lock_guard<std::mutex> lock(s.mu);
    s.lists = next;
    return s.lists;
}

bool entry_selected(const std::vector<Entry>& entries, bool data, const std::string& id) {
    for (const Entry& e : entries) {
        if (!e.on || e.data != data) continue;
        if (data ? data_match(e.value, id) : romfs_match(id, e.value)) return true;
    }
    return false;
}

std::vector<size_t> match_mods(const std::vector<services::RomfsMod>& mods, const std::string& want) {
    std::vector<size_t> exact, leaves;
    for (size_t i = 0; i < mods.size(); ++i) {
        if (ieq(mods[i].name, want)) exact.push_back(i);
        else if (want.find('/') == std::string::npos && ieq(leaf_of(mods[i].name), want)) leaves.push_back(i);
    }
    return !exact.empty() ? exact : leaves;
}

bool exefs_has_patches(const std::string& exefs) {
    namespace fs = std::filesystem;
    std::error_code ec;
    try {
        for (const fs::directory_entry& e : fs::directory_iterator(upath(exefs), ec)) {
            if (!e.is_regular_file(ec)) continue;
            std::string ext = lower_copy(generic_u8(e.path().extension()));
            if (ext != ".dll" && ext != ".sites") return true;
        }
    } catch (const std::exception&) {
        return false;
    }
    return false;
}

void log_exefs(const services::RomfsMod& m) {
    if (m.has_exefs && !m.exefs.empty() && exefs_has_patches(m.exefs))
        NXLOG_I("mods", "%s: exefs patches are applied by Set up (fefw_build.py), not at start-up", m.name.c_str());
}

bool mod_named(const std::vector<Entry>& entries, const std::string& mod_name) {
    for (const Entry& e : entries)
        if (e.on && !e.data && romfs_match(mod_name, e.value)) return true;
    return false;
}

std::string save_profile_key(const char* value, std::string* err) {
    const std::string path = config_file_path();
    config_set("mods", "profile", value);
    if (path.empty()) {
        NXLOG_W(kTag, "profile %s: no ini file; the change lasts for this session", value);
        return {};
    }
    std::string write_err;
    if (!config_write("mods", "profile", value, &write_err)) {
        if (err) *err = write_err.empty() ? "could not write the ini" : write_err;
        return err ? *err : write_err;
    }
    return {};
}

}  // namespace

bool add(const Desc& desc) {
    if (!desc.id || !valid_token(desc.id)) {
        NXLOG_W(kTag, "feature not registered: id must be [a-z0-9_] and start with a letter or digit");
        return false;
    }
    if (!desc.name || !*desc.name || std::strlen(desc.name) > 80) {
        NXLOG_W(kTag, "feature '%s' not registered: it needs a name of at most 80 characters", desc.id);
        return false;
    }
    if (desc.description && std::strlen(desc.description) > 400) {
        NXLOG_W(kTag, "feature '%s' not registered: the description is longer than 400 characters", desc.id);
        return false;
    }
    const char* section = desc.section && *desc.section ? desc.section : kFeaturesSection;
    const char* key = desc.key && *desc.key ? desc.key : desc.id;
    if (!valid_token(section) || !valid_token(key)) {
        NXLOG_W(kTag, "feature '%s' not registered: section and key must be [a-z0-9_]", desc.id);
        return false;
    }
    if (reserved_mod_key(section, key)) {
        NXLOG_W(kTag, "feature '%s' not registered: [%s] %s belongs to the mod menu", desc.id, section, key);
        return false;
    }
    ChangeFn fire = nullptr;
    void* user = nullptr;
    {
        std::lock_guard<std::mutex> lock(state().mu);
        State& s = state();
        for (const Feature& f : s.features) {
            if (ieq(f.id, desc.id)) {
                NXLOG_W(kTag, "feature '%s' is already registered", desc.id);
                return false;
            }
            if (ieq(f.section, section) && ieq(f.key, key)) {
                NXLOG_W(kTag, "feature '%s' not registered: [%s] %s is already %s", desc.id, section, key, f.id.c_str());
                return false;
            }
        }
        Feature f;
        f.id = desc.id;
        f.name = desc.name;
        f.description = desc.description ? desc.description : "";
        f.section = section;
        f.key = key;
        f.on_change = desc.on_change;
        f.user = desc.user;
        f.apply = desc.apply;
        f.off_value = desc.off_value ? desc.off_value : "";
        f.on_value = desc.on_value ? desc.on_value : "";
        if (s.started && f.apply == Apply::Live) {
            fire = f.on_change;
            user = f.user;
        }
        s.features.push_back(std::move(f));
    }
    NXLOG_I(kTag, "registered %s [%s] %s (%s)", desc.id, section, key, desc.apply == Apply::Live ? "live" : "next launch");
    if (fire) invoke(fire, enabled(desc.id), user, desc.id);
    return true;
}

bool enabled(const char* id) {
    if (!id) return false;
    std::lock_guard<std::mutex> lock(state().mu);
    for (const Feature& f : state().features)
        if (ieq(f.id, id)) return read_on(f);
    return false;
}

bool set_enabled(const char* id, bool on, std::string* err) {
    Feature f;
    {
        std::lock_guard<std::mutex> lock(state().mu);
        const Feature* found = nullptr;
        for (const Feature& cur : state().features)
            if (ieq(cur.id, id ? id : "")) found = &cur;
        if (!found) {
            if (err) *err = "unknown feature";
            return false;
        }
        f = *found;
    }
    const bool prev = read_on(f);
    const std::string text = valued(f) ? (on ? (f.on_value.empty() ? "true" : f.on_value) : (f.off_value.empty() ? "false" : f.off_value))
                                       : (on ? "true" : "false");
    const std::string path = config_file_path();
    config_set(f.section.c_str(), f.key.c_str(), text.c_str());
    std::string write_err;
    bool wrote = true;
    if (!path.empty()) wrote = config_write(f.section.c_str(), f.key.c_str(), text, &write_err);
    const bool now = read_on(f);
    if (now != prev && f.apply == Apply::Live) invoke(f.on_change, now, f.user, f.id);
    if (now != on) {
        if (err) *err = config_env_name(f.section.c_str(), f.key.c_str()) + " overrides this setting";
        return false;
    }
    if (!wrote) {
        if (err) *err = write_err.empty() ? "could not write the ini" : write_err;
        return false;
    }
    if (path.empty()) NXLOG_W(kTag, "%s: no ini file; the change lasts for this session", f.id.c_str());
    if (now != prev)
        NXLOG_I(kTag, "%s [%s] %s = %s (%s)", f.name.c_str(), f.section.c_str(), f.key.c_str(), on ? "on" : "off",
                f.apply == Apply::Live ? "now" : "next launch");
    return true;
}

std::vector<Row> list() {
    std::lock_guard<std::mutex> lock(state().mu);
    std::vector<Row> out;
    out.reserve(state().features.size());
    for (const Feature& f : state().features) {
        Row row;
        row.id = f.id;
        row.name = f.name;
        row.description = f.description;
        row.section = f.section;
        row.key = f.key;
        row.on = read_on(f);
        row.live = f.apply == Apply::Live;
        out.push_back(std::move(row));
    }
    return out;
}

void apply_startup() {
    struct Call {
        ChangeFn fn = nullptr;
        void* user = nullptr;
        std::string section, key, id;
    };
    std::vector<Call> calls;
    size_t n = 0;
    {
        std::lock_guard<std::mutex> lock(state().mu);
        State& s = state();
        if (s.started) return;
        s.started = true;
        n = s.features.size();
        for (const Feature& f : s.features) {
            if (f.apply != Apply::Live || !f.on_change) continue;
            calls.push_back(Call{f.on_change, f.user, f.section, f.key, f.id});
        }
    }
    size_t on_count = 0;
    for (const Call& c : calls) {
        const bool on = config_get_bool(c.section.c_str(), c.key.c_str(), false);
        if (on) ++on_count;
        invoke(c.fn, on, c.user, c.id);
    }
    if (n > 0) {
        std::lock_guard<std::mutex> lock(state().mu);
        size_t enabled_n = on_count;
        for (const Feature& f : state().features)
            if (f.apply != Apply::Live && read_on(f)) ++enabled_n;
        NXLOG_I(kTag, "startup: %zu feature(s), %zu on", state().features.size(), enabled_n);
    }
}

void reset_for_test() {
    std::lock_guard<std::mutex> lock(state().mu);
    state().features.clear();
    state().started = false;
    state().lists = {};
}

void invalidate_mods() {
    std::lock_guard<std::mutex> lock(state().mu);
    state().lists.valid = false;
}

std::string active_profile() {
    const std::string v = trim(config_get_str("mods", "profile", "all"));
    return v.empty() ? "all" : v;
}

bool loads_every_mod() { return classify(active_profile()) == Kind::All; }

bool set_active_profile(const char* name, std::string* err) {
    if (!name) name = "";
    const Kind kind = classify(name);
    std::string stored;
    if (kind == Kind::All) stored = "all";
    else if (kind == Kind::None) stored = "none";
    else {
        const std::string raw = trim(name);
        if (!valid_profile_name(raw)) {
            if (err) *err = "use letters, digits, '_' and '-' (at most 64), not all or none";
            return false;
        }
        bool found = false;
        const std::filesystem::path path = find_profile_file(raw, &found);
        stored = found ? generic_u8(path.stem()) : raw;
    }
    const std::string fail = save_profile_key(stored.c_str(), err);
    if (!fail.empty()) return false;
    const std::string now = active_profile();
    const bool stuck = classify(now) == classify(stored) && (classify(stored) != Kind::Named || ieq(now, stored));
    if (!stuck) {
        if (err) *err = config_env_name("mods", "profile") + " overrides this setting";
        return false;
    }
    NXLOG_I(kTag, "mod profile '%s' (next launch)", stored.c_str());
    return true;
}

std::string profiles_dir() {
    const std::string set = config_get_str("mods", "profiles", "");
    if (!set.empty()) return set;
    const std::string mods = services::mods_dir();
    return (mods.empty() ? std::string("mods") : mods) + "/profiles";
}

std::string data_dir() {
    const std::string set = config_get_str("mods", "data", "");
    if (!set.empty()) return set;
    const std::string mods = services::mods_dir();
    return (mods.empty() ? std::string("mods") : mods) + "/data";
}

std::vector<std::string> profile_names() {
    std::vector<std::string> out;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path dir = profiles_path_dir();
    if (!fs::is_directory(dir, ec)) return out;
    try {
        for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
            if (!e.is_regular_file(ec)) continue;
            if (!ieq(generic_u8(e.path().extension()), ".txt")) continue;
            const std::string stem = generic_u8(e.path().stem());
            if (!valid_profile_name(stem)) continue;
            out.push_back(stem);
        }
    } catch (const std::exception& ex) {
        NXLOG_W(kTag, "reading %s stopped: %s", profiles_dir().c_str(), ex.what());
    }
    std::sort(out.begin(), out.end(), [](const std::string& a, const std::string& b) { return lower_copy(a) < lower_copy(b); });
    return out;
}

bool read_profile(const char* name, std::vector<Entry>& out, std::string* err) {
    return load_entries(name ? name : "", out, err);
}

bool write_profile(const char* name, const std::vector<Entry>& entries, std::string* err) {
    const std::string raw = trim(name ? name : "");
    if (!valid_profile_name(raw)) {
        if (err) *err = "invalid profile name";
        return false;
    }
    for (const Entry& e : entries) {
        if (!value_ok(e.value)) {
            if (err) *err = "a mod line is empty or too long";
            return false;
        }
    }
    bool found = false;
    std::filesystem::path path = find_profile_file(raw, &found);
    if (!found) path = profiles_path_dir() / upath(raw + ".txt");
    std::string text = profile_header(generic_u8(path.stem()));
    for (const Entry& e : entries) text += serialize_entry(e) + "\n";
    return write_text(path, text, err);
}

bool set_profile_entry(const char* name, bool data, const std::string& value, bool on, std::string* err) {
    const std::string raw = trim(name ? name : "");
    if (!valid_profile_name(raw)) {
        if (err) *err = "invalid profile name";
        return false;
    }
    const std::string want = slashes(trim(value));
    if (!value_ok(want)) {
        if (err) *err = "the mod name is empty or too long";
        return false;
    }
    bool found = false;
    std::filesystem::path path = find_profile_file(raw, &found);
    std::vector<Line> lines;
    if (found) {
        std::string text;
        if (!read_text(path, text, err)) return false;
        lines = parse_lines(text);
    } else {
        path = profiles_path_dir() / upath(raw + ".txt");
        lines = parse_lines(profile_header(raw));
    }
    int match = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (!lines[i].entry || lines[i].e.data != data) continue;
        const bool exact = ieq(slashes(lines[i].e.value), want);
        const bool loose = same_entry(lines[i].e, data, want);
        if (exact) {
            match = static_cast<int>(i);
            break;
        }
        if (loose && match < 0) match = static_cast<int>(i);
    }
    if (match >= 0) {
        lines[static_cast<size_t>(match)].e.on = on;
        lines[static_cast<size_t>(match)].e.value = slashes(lines[static_cast<size_t>(match)].e.value);
        lines[static_cast<size_t>(match)].entry = true;
    } else if (on) {
        Line line;
        line.entry = true;
        line.e = Entry{data, want, true};
        lines.push_back(std::move(line));
    }
    return write_text(path, serialize_lines(lines), err);
}

bool create_profile(const char* name, std::string* err) {
    const std::string raw = trim(name ? name : "");
    if (raw.empty()) {
        if (err) *err = "enter a name";
        return false;
    }
    if (!valid_profile_name(raw)) {
        if (err) *err = "use letters, digits, '_' and '-' (at most 64), not all or none";
        return false;
    }
    bool found = false;
    find_profile_file(raw, &found);
    if (found) {
        if (err) *err = "that profile already exists";
        return false;
    }
    std::vector<Entry> entries;
    for (const services::RomfsMod& m : services::installed_mods()) entries.push_back(Entry{false, m.name, true});
    return write_profile(raw.c_str(), entries, err);
}

bool move_profile_entry(const char* name, size_t from, size_t to, std::string* err) {
    const std::string raw = trim(name ? name : "");
    if (!valid_profile_name(raw)) {
        if (err) *err = "invalid profile name";
        return false;
    }
    std::vector<Entry> entries;
    if (!load_entries(raw, entries, err)) return false;
    if (from >= entries.size() || to >= entries.size()) {
        if (err) *err = "that row is not in the profile";
        return false;
    }
    if (from == to) return true;
    Entry moved = entries[from];
    entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(from));
    entries.insert(entries.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
    return write_profile(raw.c_str(), entries, err);
}

std::vector<Choice> mod_choices() {
    const Lists lists = copy_lists();
    const Kind kind = classify(active_profile());
    std::vector<Entry> entries;
    if (kind == Kind::Named) {
        std::string err;
        load_entries(active_profile(), entries, &err);
    }
    std::vector<Choice> out;
    if (kind == Kind::Named) {
        std::vector<char> used_mod(lists.mods.size(), 0);
        std::vector<char> used_data(lists.data_ids.size(), 0);
        for (const Entry& e : entries) {
            Choice c;
            c.data = e.data;
            c.selected = e.on;
            if (!e.data) {
                const std::vector<size_t> hits = match_mods(lists.mods, e.value);
                if (!hits.empty()) {
                    used_mod[hits[0]] = 1;
                    c.id = lists.mods[hits[0]].name;
                    c.label = lists.mods[hits[0]].name;
                } else {
                    c.id = e.value;
                    c.label = e.value;
                }
            } else {
                c.id = e.value;
                c.label = e.value;
                for (size_t i = 0; i < lists.data_ids.size(); ++i)
                    if (data_match(e.value, lists.data_ids[i])) used_data[i] = 1;
            }
            out.push_back(std::move(c));
        }
        for (size_t i = 0; i < lists.mods.size(); ++i) {
            if (used_mod[i]) continue;
            Choice c;
            c.data = false;
            c.id = lists.mods[i].name;
            c.label = lists.mods[i].name;
            c.selected = false;
            out.push_back(std::move(c));
        }
        for (size_t i = 0; i < lists.data_ids.size(); ++i) {
            if (used_data[i]) continue;
            Choice c;
            c.data = true;
            c.id = lists.data_ids[i];
            c.label = lists.data_ids[i];
            c.selected = false;
            out.push_back(std::move(c));
        }
        return out;
    }
    for (const services::RomfsMod& m : lists.mods) {
        Choice c;
        c.data = false;
        c.id = m.name;
        c.label = m.name;
        c.selected = kind == Kind::All;
        out.push_back(std::move(c));
    }
    for (const std::string& id : lists.data_ids) {
        Choice c;
        c.data = true;
        c.id = id;
        c.label = id;
        c.selected = false;
        out.push_back(std::move(c));
    }
    return out;
}

std::vector<Mount> active_mounts() {
    const std::vector<services::RomfsMod> mods = services::installed_mods();
    const std::string profile = active_profile();
    const Kind kind = classify(profile);
    std::vector<Mount> out;
    if (kind == Kind::None) return out;
    if (kind == Kind::All) {
        for (const services::RomfsMod& m : mods) {
            log_exefs(m);
            if (!m.romfs.empty()) out.push_back(Mount{m.name, m.romfs, false});
        }
        return out;
    }
    std::vector<Entry> entries;
    std::string err;
    if (!load_entries(profile, entries, &err)) {
        NXLOG_W(kTag, "mod profile '%s': %s; no RomFS or data mods are loaded", profile.c_str(), err.c_str());
        return out;
    }
    std::vector<char> used(mods.size(), 0);
    for (const Entry& e : entries) {
        if (!e.on) continue;
        if (!e.data) {
            const std::vector<size_t> hits = match_mods(mods, e.value);
            if (hits.empty()) NXLOG_W(kTag, "profile %s: romfs mod '%s' is not installed", profile.c_str(), e.value.c_str());
            for (size_t i : hits) {
                if (used[i]) continue;
                used[i] = 1;
                log_exefs(mods[i]);
                if (!mods[i].romfs.empty()) out.push_back(Mount{mods[i].name, mods[i].romfs, false});
            }
        } else {
            const std::string dir = resolve_data_dir(e.value);
            if (dir.empty()) NXLOG_W(kTag, "profile %s: data folder '%s' is not a folder", profile.c_str(), e.value.c_str());
            else out.push_back(Mount{e.value, dir, true});
        }
    }
    return out;
}

bool mod_enabled(const std::string& mod_name) {
    const Kind kind = classify(active_profile());
    if (kind == Kind::All) return true;
    if (kind == Kind::None) return false;
    std::vector<Entry> entries;
    std::string err;
    if (!load_entries(active_profile(), entries, &err)) return false;
    return mod_named(entries, mod_name);
}

}  // namespace nxrt::features
