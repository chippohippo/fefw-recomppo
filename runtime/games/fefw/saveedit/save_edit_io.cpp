// SPDX-License-Identifier: GPL-3.0-or-later
#include "saveedit/save_edit.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace nxrt::games::fefw::saveedit {
namespace {

namespace fs = std::filesystem;

fs::path to_path(const std::string& s) {
#if defined(_WIN32)
    return fs::u8path(s);
#else
    return fs::path(s);
#endif
}

bool fail(std::string* err, const std::string& msg) {
    if (err) *err = msg;
    return false;
}

std::string hex_id(uint32_t id) {
    char b[16];
    std::snprintf(b, sizeof b, "0x%08x", id);
    return b;
}

bool parse_hex(const std::string& text, uint32_t* id) {
    if (!id || text.empty()) return false;
    size_t i = 0;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) i = 2;
    if (i >= text.size() || text.size() - i > 8) return false;
    uint32_t v = 0;
    for (; i < text.size(); ++i) {
        const char c = text[i];
        int d = -1;
        if (c >= '0' && c <= '9') d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint32_t>(d);
    }
    *id = v;
    return true;
}

struct Json {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    int64_t n = 0;
    std::string s;
    std::vector<Json> a;
    std::vector<std::pair<std::string, Json>> o;
    const Json* get(const std::string& key) const {
        if (kind != Obj) return nullptr;
        for (const auto& kv : o)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

class Parser {
public:
    explicit Parser(const std::string& in) : in_(in) {}
    bool parse(Json* out, std::string* err) {
        skip();
        if (!value(out, err)) return false;
        skip();
        if (i_ != in_.size()) return fail(err, "trailing data after the JSON");
        return true;
    }

private:
    const std::string& in_;
    size_t i_ = 0;
    void skip() {
        while (i_ < in_.size() && std::isspace(static_cast<unsigned char>(in_[i_]))) ++i_;
    }
    bool value(Json* out, std::string* err) {
        skip();
        if (i_ >= in_.size()) return fail(err, "the JSON ended early");
        const char c = in_[i_];
        if (c == '{') return object(out, err);
        if (c == '[') return array(out, err);
        if (c == '"') return str(out, err);
        if (c == 't' || c == 'f') return boolean(out, err);
        if (c == 'n') return null_(out, err);
        if (c == '-' || (c >= '0' && c <= '9')) return number(out, err);
        return fail(err, "the JSON has an unexpected character");
    }
    bool literal(const char* s) {
        const size_t n = std::strlen(s);
        if (in_.compare(i_, n, s) != 0) return false;
        i_ += n;
        return true;
    }
    bool boolean(Json* out, std::string* err) {
        out->kind = Json::Bool;
        if (literal("true")) {
            out->b = true;
            return true;
        }
        if (literal("false")) {
            out->b = false;
            return true;
        }
        return fail(err, "the JSON has a bad boolean");
    }
    bool null_(Json* out, std::string* err) {
        if (!literal("null")) return fail(err, "the JSON has a bad null");
        out->kind = Json::Null;
        return true;
    }
    bool number(Json* out, std::string* err) {
        const size_t start = i_;
        if (in_[i_] == '-') ++i_;
        if (i_ >= in_.size() || in_[i_] < '0' || in_[i_] > '9') return fail(err, "the JSON has a bad number");
        if (in_[i_] == '0' && i_ + 1 < in_.size() && in_[i_ + 1] >= '0' && in_[i_ + 1] <= '9') return fail(err, "the JSON has a bad number");
        while (i_ < in_.size() && in_[i_] >= '0' && in_[i_] <= '9') ++i_;
        if (i_ < in_.size() && (in_[i_] == '.' || in_[i_] == 'e' || in_[i_] == 'E'))
            return fail(err, "save JSON uses whole numbers only");
        try {
            out->n = std::stoll(in_.substr(start, i_ - start));
        } catch (...) {
            return fail(err, "a JSON number is out of range");
        }
        out->kind = Json::Num;
        return true;
    }
    bool str(Json* out, std::string* err) {
        ++i_;
        std::string s;
        while (i_ < in_.size()) {
            const char c = in_[i_++];
            if (c == '"') {
                out->kind = Json::Str;
                out->s = std::move(s);
                return true;
            }
            if (c == '\\') {
                if (i_ >= in_.size()) return fail(err, "a JSON string ended in the middle of an escape");
                const char e = in_[i_++];
                if (e == '"' || e == '\\' || e == '/') s.push_back(e);
                else if (e == 'b') s.push_back('\b');
                else if (e == 'f') s.push_back('\f');
                else if (e == 'n') s.push_back('\n');
                else if (e == 'r') s.push_back('\r');
                else if (e == 't') s.push_back('\t');
                else if (e == 'u') {
                    if (i_ + 4 > in_.size()) return fail(err, "a JSON string has a short \\u escape");
                    int cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char h = in_[i_++];
                        int d = -1;
                        if (h >= '0' && h <= '9') d = h - '0';
                        else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                        if (d < 0) return fail(err, "a JSON string has a bad \\u escape");
                        cp = (cp << 4) | d;
                    }
                    if (cp < 0x80) s.push_back(static_cast<char>(cp));
                    else if (cp < 0x800) {
                        s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    } else {
                        s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                    }
                } else {
                    return fail(err, "a JSON string has an unknown escape");
                }
            } else if (static_cast<unsigned char>(c) < 0x20) {
                return fail(err, "a JSON string contains a raw control character");
            } else {
                s.push_back(c);
            }
        }
        return fail(err, "a JSON string is not closed");
    }
    bool array(Json* out, std::string* err) {
        ++i_;
        out->kind = Json::Arr;
        skip();
        if (i_ < in_.size() && in_[i_] == ']') {
            ++i_;
            return true;
        }
        while (true) {
            Json v;
            if (!value(&v, err)) return false;
            out->a.push_back(std::move(v));
            skip();
            if (i_ >= in_.size()) return fail(err, "a JSON array is not closed");
            if (in_[i_] == ']') {
                ++i_;
                return true;
            }
            if (in_[i_] != ',') return fail(err, "a JSON array is missing a comma");
            ++i_;
        }
    }
    bool object(Json* out, std::string* err) {
        ++i_;
        out->kind = Json::Obj;
        skip();
        if (i_ < in_.size() && in_[i_] == '}') {
            ++i_;
            return true;
        }
        while (true) {
            skip();
            Json key;
            if (!str(&key, err)) return false;
            skip();
            if (i_ >= in_.size() || in_[i_] != ':') return fail(err, "a JSON object is missing a colon");
            ++i_;
            Json v;
            if (!value(&v, err)) return false;
            out->o.emplace_back(std::move(key.s), std::move(v));
            skip();
            if (i_ >= in_.size()) return fail(err, "a JSON object is not closed");
            if (in_[i_] == '}') {
                ++i_;
                return true;
            }
            if (in_[i_] != ',') return fail(err, "a JSON object is missing a comma");
            ++i_;
        }
    }
};

std::string escape_json(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    o += b;
                } else {
                    o.push_back(static_cast<char>(c));
                }
        }
    }
    return o;
}

void line(std::string& o, int indent, const std::string& text) {
    o.append(static_cast<size_t>(indent) * 2, ' ');
    o += text;
    o += '\n';
}

bool id_of(const Json& j, uint32_t* id, std::string* err, const char* what) {
    if (j.kind == Json::Num) {
        if (j.n < 0 || j.n > 0xFFFFFFFFLL) return fail(err, std::string(what) + " is out of range");
        *id = static_cast<uint32_t>(j.n);
        return true;
    }
    if (j.kind == Json::Str && parse_hex(j.s, id)) return true;
    return fail(err, std::string(what) + " must be a hex id");
}

bool num_of(const Json& j, int64_t* n, std::string* err, const char* what) {
    if (j.kind != Json::Num) return fail(err, std::string(what) + " must be a number");
    *n = j.n;
    return true;
}

std::string pick_name(const Json& obj) {
    if (obj.kind == Json::Str) return obj.s;
    if (obj.kind != Json::Obj) return {};
    for (const char* key : {"en", "name", "jp", "pid", "sid"}) {
        if (const Json* v = obj.get(key))
            if (v->kind == Json::Str && !v->s.empty()) return v->s;
    }
    return {};
}

void load_id_object(const Json& root, std::unordered_map<uint32_t, std::string>* into) {
    if (root.kind != Json::Obj) return;
    for (const auto& kv : root.o) {
        uint32_t id = 0;
        if (!parse_hex(kv.first, &id)) continue;
        const std::string name = pick_name(kv.second);
        if (!name.empty()) into->emplace(id, name);
    }
}

bool read_text_file(const fs::path& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    *out = ss.str();
    return true;
}

bool atomic_write(const fs::path& path, const std::vector<uint8_t>& bytes, std::string* err) {
    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return fail(err, "could not write " + tmp.string());
        if (!bytes.empty()) out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!out) return fail(err, "could not write " + tmp.string());
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(path, ec);
        fs::rename(tmp, path, ec);
        if (ec) {
            fs::remove(tmp);
            return fail(err, "could not replace " + path.string());
        }
    }
    return true;
}

std::vector<uint8_t> read_bytes(const fs::path& path, std::string* err) {
    std::error_code ec;
    const auto n = fs::file_size(path, ec);
    if (ec || n > (64ull << 20) + 0x1000) {
        fail(err, "could not read " + path.string());
        return {};
    }
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> bytes(static_cast<size_t>(n));
    if (n && !in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(n))) {
        fail(err, "could not read " + path.string());
        return {};
    }
    return bytes;
}

bool safe_name(const std::string& name) {
    if (name.empty() || name.size() > 32) return false;
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

struct SlotCopy {
    std::string name;
    std::vector<uint8_t> bytes;
    bool slot = false;
};

bool collect_folder(const fs::path& dir, std::vector<SlotCopy>* out, std::string* err) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return fail(err, "the save folder was not found");
    for (const fs::directory_entry& ent : fs::directory_iterator(dir, ec)) {
        if (ec) return fail(err, "could not list the save folder");
        if (!ent.is_regular_file()) continue;
        const std::string name = ent.path().filename().string();
        if (name == "Global") {
            auto bytes = read_bytes(ent.path(), err);
            if (!err->empty() && bytes.empty()) return false;
            out->push_back(SlotCopy{name, std::move(bytes), false});
            continue;
        }
        if (!is_slot_name(name)) continue;
        auto bytes = read_bytes(ent.path(), err);
        if (bytes.empty()) return fail(err, err && !err->empty() ? *err : "could not read " + name);
        std::string local;
        Save opened = Save::open_bytes(bytes.data(), bytes.size(), &local);
        if (!opened.ok()) return fail(err, name + " did not open, so nothing was copied (" + local + ")");
        out->push_back(SlotCopy{name, std::move(bytes), true});
    }
    if (out->empty()) return fail(err, "the folder has no Auto, Route, Chapter or Part slot");
    return true;
}

}  // namespace

std::string Names::label(const std::unordered_map<uint32_t, std::string>& table, uint32_t id) const {
    const auto it = table.find(id);
    if (it != table.end() && !it->second.empty()) return it->second;
    return hex_id(id);
}

Names Names::load_dir(const std::string& dir, std::string* err) {
    Names names;
    if (dir.empty()) return names;
    const fs::path root = to_path(dir);
    std::error_code ec;
    if (!fs::is_directory(root, ec)) {
        if (err) *err = "the name folder was not found";
        return names;
    }
    auto take = [&](const char* file, std::unordered_map<uint32_t, std::string>* into) {
        std::string text;
        if (!read_text_file(root / file, &text)) return;
        Json root_json;
        std::string local;
        if (!Parser(text).parse(&root_json, &local)) return;
        load_id_object(root_json, into);
    };
    take("unit_ids.json", &names.units);
    take("item_ids.json", &names.items);
    take("job_ids.json", &names.classes);
    take("skill_ids.json", &names.skills);
    take("flag_names.json", &names.flags);
    std::string points;
    if (read_text_file(root / "support_points.json", &points)) {
        Json root_json;
        std::string local;
        if (Parser(points).parse(&root_json, &local) && root_json.kind == Json::Obj) {
            std::vector<std::string> chars, chars_jp;
            if (const Json* c = root_json.get("chars"))
                if (c->kind == Json::Arr)
                    for (const Json& v : c->a)
                        if (v.kind == Json::Str) chars.push_back(v.s);
            if (const Json* c = root_json.get("chars_jp"))
                if (c->kind == Json::Arr)
                    for (const Json& v : c->a)
                        if (v.kind == Json::Str) chars_jp.push_back(v.s);
            if (const Json* pairs = root_json.get("pairs")) {
                if (pairs->kind == Json::Arr) {
                    for (const Json& row : pairs->a) {
                        if (row.kind != Json::Arr || row.a.size() < 3 || row.a[2].kind != Json::Num) continue;
                        if (row.a[2].n < 0 || row.a[2].n > 0xFFFFFFFFLL) continue;
                        const uint32_t hash = static_cast<uint32_t>(row.a[2].n);
                        names.support_hashes.insert(hash);
                        if (row.a[0].kind == Json::Num && row.a[1].kind == Json::Num) {
                            const auto name_at = [&](int64_t idx) {
                                if (idx < 0) return std::string();
                                const size_t i = static_cast<size_t>(idx);
                                if (i < chars.size()) return chars[i];
                                if (i < chars_jp.size()) return chars_jp[i];
                                return std::string();
                            };
                            const std::string a = name_at(row.a[0].n);
                            const std::string b = name_at(row.a[1].n);
                            if (!a.empty() || !b.empty()) names.support_labels.emplace(hash, a + " / " + b);
                        }
                    }
                }
            }
        }
    }
    return names;
}

std::string Save::to_json(const Names* names) const {
    const Names none;
    const Names& nm = names ? *names : none;
    std::string o;
    o += "{\n";
    line(o, 1, "\"format\": \"fefw-save-edit-1\",");
    const Player pl = player();
    o += "  \"player\": {\n";
    if (pl.present) {
        const char* lord = lord_name(pl.route);
        line(o, 2, std::string("\"route\": ") + std::to_string(pl.route) + ",");
        if (lord[0]) line(o, 2, std::string("\"lord\": \"") + lord + "\",");
        line(o, 2, std::string("\"part\": ") + std::to_string(pl.part) + ",");
        line(o, 2, std::string("\"chapter\": ") + std::to_string(pl.chapter) + ",");
        line(o, 2, std::string("\"gold\": ") + std::to_string(pl.gold) + ",");
        line(o, 2, std::string("\"renown_exp\": ") + std::to_string(pl.renown) + ",");
        line(o, 2, std::string("\"karma\": ") + std::to_string(pl.karma) + (pl.has_run ? "," : ""));
    }
    if (pl.has_run) {
        line(o, 2, std::string("\"playthrough\": ") + std::to_string(pl.playthrough) + ",");
        line(o, 2, std::string("\"difficulty\": ") + std::to_string(pl.difficulty) + ",");
        line(o, 2, std::string("\"mode\": ") + std::to_string(pl.mode));
    }
    o += "  },\n";
    o += "  \"units\": [\n";
    const auto units = this->units();
    for (size_t ui = 0; ui < units.size(); ++ui) {
        const Unit& u = units[ui];
        o += "    {\n";
        line(o, 3, std::string("\"person\": \"") + hex_id(u.person) + "\",");
        line(o, 3, std::string("\"name\": \"") + escape_json(nm.label(nm.units, u.person)) + "\",");
        line(o, 3, std::string("\"level\": ") + std::to_string(u.level) + ",");
        line(o, 3, std::string("\"exp\": ") + std::to_string(u.exp_into) + ",");
        line(o, 3, std::string("\"max_hp\": ") + std::to_string(u.max_hp) + ",");
        line(o, 3, std::string("\"class\": \"") + hex_id(u.klass) + "\",");
        line(o, 3, std::string("\"class_name\": \"") + escape_json(nm.label(nm.classes, u.klass)) + "\",");
        o += "      \"gains\": {";
        for (int s = 0; s < kStatCount; ++s) {
            if (s) o += ", ";
            o += std::string("\"") + stat_name(s) + "\": " + std::to_string(u.gains[static_cast<size_t>(s)]);
        }
        o += "},\n";
        o += "      \"items\": [\n";
        for (size_t i = 0; i < u.items.size(); ++i) {
            const Item& it = u.items[i];
            o += "        {\"id\": \"" + hex_id(it.id) + "\", \"name\": \"" + escape_json(nm.label(nm.items, it.id)) + "\"";
            if (it.forged) o += ", \"forged\": true";
            if (it.magic) o += ", \"magic\": true";
            o += "}";
            o += (i + 1 < u.items.size()) ? ",\n" : "\n";
        }
        o += "      ],\n";
        o += "      \"skills\": [\n";
        for (size_t li = 0; li < u.skills.size(); ++li) {
            o += "        [";
            for (size_t si = 0; si < u.skills[li].size(); ++si) {
                if (si) o += ", ";
                o += "\"" + hex_id(u.skills[li][si]) + "\"";
            }
            o += "]";
            o += (li + 1 < u.skills.size()) ? ",\n" : "\n";
        }
        o += "      ],\n";
        o += "      \"classes\": [\n";
        for (size_t i = 0; i < u.classes.size(); ++i) {
            const ClassEntry& c = u.classes[i];
            o += "        {\"id\": \"" + hex_id(c.id) + "\", \"value\": " + std::to_string(c.value) + ", \"flags\": " + std::to_string(c.flags) + "}";
            o += (i + 1 < u.classes.size()) ? ",\n" : "\n";
        }
        o += "      ],\n";
        o += "      \"masteries\": [\n";
        for (size_t i = 0; i < u.masteries.size(); ++i) {
            o += "        {\"index\": " + std::to_string(u.masteries[i].index) + ", \"exp\": " + std::to_string(u.masteries[i].exp) + "}";
            o += (i + 1 < u.masteries.size()) ? ",\n" : "\n";
        }
        o += "      ]\n";
        o += "    }";
        o += (ui + 1 < units.size()) ? ",\n" : "\n";
    }
    o += "  ],\n";
    const auto rows = supports(nm.support_hashes);
    o += "  \"supports\": [\n";
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto label = nm.support_labels.find(rows[i].hash);
        o += "    {\"hash\": \"" + hex_id(rows[i].hash) + "\", \"points\": " + std::to_string(rows[i].points);
        if (label != nm.support_labels.end()) o += ", \"pair\": \"" + escape_json(label->second) + "\"";
        o += "}";
        o += (i + 1 < rows.size()) ? ",\n" : "\n";
    }
    o += "  ],\n";
    const auto flags = this->flags();
    o += "  \"flags\": [\n";
    for (size_t i = 0; i < flags.size(); ++i) {
        o += "    {\"hash\": \"" + hex_id(flags[i].hash) + "\", \"value\": " + std::to_string(flags[i].value);
        o += ", \"name\": \"" + escape_json(nm.label(nm.flags, flags[i].hash)) + "\"}";
        o += (i + 1 < flags.size()) ? ",\n" : "\n";
    }
    o += "  ],\n";
    const auto convoy = this->convoy();
    o += "  \"convoy\": [\n";
    bool any = false;
    for (const ConvoyRow& row : convoy) {
        if (!row.has_item || row.qty == 0) continue;
        if (any) o += ",\n";
        any = true;
        o += "    {\"slot\": " + std::to_string(row.slot) + ", \"qty\": " + std::to_string(row.qty) + ", \"id\": \"" + hex_id(row.id) + "\"";
        if (row.forged) o += ", \"forged\": true";
        o += ", \"name\": \"" + escape_json(nm.label(nm.items, row.id)) + "\"}";
    }
    if (any) o += "\n";
    o += "  ]\n";
    o += "}\n";
    return o;
}

bool Save::apply_json(const std::string& json, std::string* err) {
    if (!ok_) return fail(err, error_);
    if (json.size() > 8ull << 20) return fail(err, "the JSON is larger than 8 MiB");
    Json root;
    if (!Parser(json).parse(&root, err)) return false;
    if (root.kind != Json::Obj) return fail(err, "the JSON root must be an object");
    const Json* format = root.get("format");
    if (!format || format->kind != Json::Str || format->s != "fefw-save-edit-1")
        return fail(err, "the JSON format must be fefw-save-edit-1");
    Save next = *this;
    if (const Json* player = root.get("player")) {
        if (player->kind != Json::Obj) return fail(err, "player must be an object");
        auto take_u = [&](const char* key, bool (Save::*fn)(uint32_t, std::string*), uint32_t cap) {
            if (const Json* v = player->get(key)) {
                int64_t n = 0;
                if (!num_of(*v, &n, err, key)) return false;
                if (n < 0 || static_cast<uint64_t>(n) > cap) return fail(err, std::string(key) + " is out of range");
                if (!(next.*fn)(static_cast<uint32_t>(n), err)) return false;
            }
            return true;
        };
        if (!take_u("gold", &Save::set_gold, kMaxGold)) return false;
        if (!take_u("renown_exp", &Save::set_renown, kMaxRenown)) return false;
        if (!take_u("karma", &Save::set_karma, kMaxKarma)) return false;
        const bool any_run = player->get("playthrough") || player->get("difficulty") || player->get("mode");
        if (any_run) {
            const Player cur = next.player();
            if (!cur.has_run) return fail(err, "this slot has no run-settings header");
            int playthrough = cur.playthrough, difficulty = cur.difficulty, mode = cur.mode;
            auto take_b = [&](const char* key, int* dst) {
                if (const Json* v = player->get(key)) {
                    int64_t n = 0;
                    if (!num_of(*v, &n, err, key)) return false;
                    if (n < 0 || n > 255) return fail(err, std::string(key) + " must fit in a byte");
                    *dst = static_cast<int>(n);
                }
                return true;
            };
            if (!take_b("playthrough", &playthrough) || !take_b("difficulty", &difficulty) || !take_b("mode", &mode)) return false;
            if (!next.set_run(playthrough, difficulty, mode, err)) return false;
        }
    }
    if (const Json* units = root.get("units")) {
        if (units->kind != Json::Arr) return fail(err, "units must be a list");
        for (const Json& row : units->a) {
            if (row.kind != Json::Obj) return fail(err, "a unit must be an object");
            const Json* person = row.get("person");
            if (!person) return fail(err, "a unit needs a person id");
            uint32_t pid = 0;
            if (!id_of(*person, &pid, err, "person")) return false;
            int index = -1;
            const auto have = next.units();
            for (const Unit& u : have)
                if (u.person == pid) {
                    index = u.index;
                    break;
                }
            if (index < 0) return fail(err, "no unit in this slot has person " + hex_id(pid));
            const Unit& cur = have[static_cast<size_t>(index)];
            if (row.get("level") || row.get("exp")) {
                int level = cur.level, exp = cur.exp_into;
                if (const Json* v = row.get("level")) {
                    int64_t n = 0;
                    if (!num_of(*v, &n, err, "level")) return false;
                    level = static_cast<int>(n);
                }
                if (const Json* v = row.get("exp")) {
                    int64_t n = 0;
                    if (!num_of(*v, &n, err, "exp")) return false;
                    exp = static_cast<int>(n);
                }
                if (!next.set_level_exp(index, level, exp, err)) return false;
            }
            if (const Json* gains = row.get("gains")) {
                if (gains->kind != Json::Obj) return fail(err, "gains must be an object");
                auto updated = next.units();
                std::array<int16_t, kStatCount> g = updated[static_cast<size_t>(index)].gains;
                for (int s = 0; s < kStatCount; ++s) {
                    if (const Json* v = gains->get(stat_name(s))) {
                        int64_t n = 0;
                        if (!num_of(*v, &n, err, stat_name(s))) return false;
                        if (n < -32768 || n > 32767) return fail(err, "a stat gain must fit in a signed 16-bit value");
                        g[static_cast<size_t>(s)] = static_cast<int16_t>(n);
                    }
                }
                const bool adjust = !row.get("max_hp");
                if (!next.set_gains(index, g, adjust, err)) return false;
            }
            if (const Json* hp = row.get("max_hp")) {
                int64_t n = 0;
                if (!num_of(*hp, &n, err, "max_hp")) return false;
                if (!next.set_max_hp(index, static_cast<int>(n), err)) return false;
            }
            if (const Json* classes = row.get("classes")) {
                if (classes->kind != Json::Arr) return fail(err, "classes must be a list");
                std::vector<ClassEntry> list;
                for (const Json& c : classes->a) {
                    if (c.kind != Json::Obj) return fail(err, "a class row must be an object");
                    ClassEntry entry;
                    if (!c.get("id") || !id_of(*c.get("id"), &entry.id, err, "class id")) return false;
                    entry.value = 0;
                    entry.flags = 4;
                    if (const Json* v = c.get("value")) {
                        int64_t n = 0;
                        if (!num_of(*v, &n, err, "class value") || n < 0 || n > 255) return fail(err, "class value must fit in a byte");
                        entry.value = static_cast<uint8_t>(n);
                    }
                    if (const Json* v = c.get("flags")) {
                        int64_t n = 0;
                        if (!num_of(*v, &n, err, "class flags") || n < 0 || n > 255) return fail(err, "class flags must fit in a byte");
                        entry.flags = static_cast<uint8_t>(n);
                    }
                    list.push_back(entry);
                }
                std::vector<Mastery> masteries = next.units()[static_cast<size_t>(index)].masteries;
                if (const Json* ms = row.get("masteries")) {
                    if (ms->kind != Json::Arr) return fail(err, "masteries must be a list");
                    masteries.clear();
                    for (const Json& m : ms->a) {
                        if (m.kind != Json::Obj) return fail(err, "a mastery row must be an object");
                        Mastery rowm;
                        int64_t idx = 0, exp = 0;
                        if (!m.get("index") || !num_of(*m.get("index"), &idx, err, "mastery index") || idx < 0 || idx > 255)
                            return fail(err, "a mastery index must fit in a byte");
                        if (!m.get("exp") || !num_of(*m.get("exp"), &exp, err, "mastery exp") || exp < 0 || exp > 65535)
                            return fail(err, "mastery exp must fit in an unsigned 16-bit value");
                        rowm.index = static_cast<uint8_t>(idx);
                        rowm.exp = static_cast<uint16_t>(exp);
                        masteries.push_back(rowm);
                    }
                }
                if (!next.set_classes(index, masteries, list, err)) return false;
            } else if (const Json* ms = row.get("masteries")) {
                (void)ms;
                return fail(err, "masteries are written together with the class list");
            }
            if (const Json* klass = row.get("class")) {
                uint32_t cid = 0;
                if (!id_of(*klass, &cid, err, "class")) return false;
                if (!next.set_class(index, cid, err)) return false;
            }
            if (const Json* items = row.get("items")) {
                if (items->kind != Json::Arr) return fail(err, "items must be a list");
                std::vector<Item> list;
                for (const Json& it : items->a) {
                    if (it.kind != Json::Obj || !it.get("id")) return fail(err, "an item needs an id");
                    Item item;
                    if (!id_of(*it.get("id"), &item.id, err, "item")) return false;
                    if (const Json* f = it.get("forged")) {
                        if (f->kind != Json::Bool) return fail(err, "forged must be true or false");
                        item.forged = f->b;
                    }
                    if (const Json* m = it.get("magic")) {
                        if (m->kind != Json::Bool) return fail(err, "magic must be true or false");
                        item.magic = m->b;
                    }
                    list.push_back(item);
                }
                if (!next.set_items(index, list, err)) return false;
            }
            if (const Json* skills = row.get("skills")) {
                if (skills->kind != Json::Arr) return fail(err, "skills must be a list of lists");
                for (int li = 0; li < static_cast<int>(skills->a.size()); ++li) {
                    const Json& listj = skills->a[static_cast<size_t>(li)];
                    if (listj.kind != Json::Arr) return fail(err, "a skill list must be a list of ids");
                    std::vector<uint32_t> ids;
                    for (const Json& idj : listj.a) {
                        uint32_t id = 0;
                        if (!id_of(idj, &id, err, "skill")) return false;
                        ids.push_back(id);
                    }
                    if (!next.set_skill_list(index, li, ids, err)) return false;
                }
            }
        }
    }
    if (const Json* supports = root.get("supports")) {
        if (supports->kind != Json::Arr) return fail(err, "supports must be a list");
        std::unordered_set<uint32_t> known;
        for (const Json& row : supports->a) {
            if (row.kind != Json::Obj || !row.get("hash")) return fail(err, "a support row needs a hash");
            uint32_t hash = 0;
            if (!id_of(*row.get("hash"), &hash, err, "support")) return false;
            known.insert(hash);
        }
        // The table is recognised only when 64 known hashes are supplied. A partial import still
        // needs the hashes already stored, so collect every hash the file already holds by using
        // the rows' hashes plus any hash the caller put in the JSON. If that is still under 64,
        // accept the edit only when find can see the table: pass the union of JSON hashes and a
        // scan is impossible without the catalogue. Require the JSON to name at least the pairs
        // it changes, and use the slot's own exported set when the document includes 64 or more.
        if (known.size() < 64) {
            for (const SupportRow& row : next.supports(known)) known.insert(row.hash);
        }
        for (const Json& row : supports->a) {
            uint32_t hash = 0;
            id_of(*row.get("hash"), &hash, nullptr, "support");
            if (!row.get("points")) continue;
            int64_t points = 0;
            if (!num_of(*row.get("points"), &points, err, "points")) return false;
            if (points < 0 || points > kMaxSupportPoints) return fail(err, "support points are from 0 to 3200");
            if (!next.set_support_points(hash, static_cast<uint32_t>(points), known, err)) return false;
        }
    }
    if (const Json* flags = root.get("flags")) {
        if (flags->kind != Json::Arr) return fail(err, "flags must be a list");
        for (const Json& row : flags->a) {
            if (row.kind != Json::Obj || !row.get("hash") || !row.get("value")) continue;
            uint32_t hash = 0;
            if (!id_of(*row.get("hash"), &hash, err, "flag")) return false;
            int64_t value = 0;
            if (!num_of(*row.get("value"), &value, err, "flag value")) return false;
            if (!next.set_flag(hash, static_cast<int>(value), err)) return false;
        }
    }
    if (const Json* convoy = root.get("convoy")) {
        if (convoy->kind != Json::Arr) return fail(err, "convoy must be a list");
        for (const Json& row : convoy->a) {
            if (row.kind != Json::Obj || !row.get("slot")) return fail(err, "a convoy row needs a slot");
            int64_t slot = 0, qty = 0;
            if (!num_of(*row.get("slot"), &slot, err, "slot")) return false;
            if (row.get("qty")) {
                if (!num_of(*row.get("qty"), &qty, err, "qty")) return false;
            }
            Item item;
            const Item* use = nullptr;
            if (row.get("id")) {
                if (!id_of(*row.get("id"), &item.id, err, "convoy item")) return false;
                if (const Json* f = row.get("forged")) {
                    if (f->kind == Json::Bool) item.forged = f->b;
                }
                use = &item;
            }
            if (!next.set_convoy_slot(static_cast<int>(slot), static_cast<int>(qty), use, err)) return false;
        }
    }
    *this = std::move(next);
    return true;
}

bool write_file(const std::string& path, const std::vector<uint8_t>& bytes, std::string* backup_written, std::string* err) {
    if (backup_written) backup_written->clear();
    const fs::path dest = to_path(path);
    std::error_code ec;
    if (fs::is_regular_file(dest, ec)) {
        auto current = read_bytes(dest, err);
        if (current.empty() && err && !err->empty()) return false;
        const fs::path original = dest.string() + ".bak";
        fs::path target = original;
        if (fs::is_regular_file(original, ec)) {
            int highest = 0;
            fs::path newest = original;
            const std::string prefix = dest.filename().string() + ".bak";
            for (const fs::directory_entry& ent : fs::directory_iterator(dest.parent_path(), ec)) {
                const std::string name = ent.path().filename().string();
                if (name.rfind(prefix, 0) != 0) continue;
                const std::string suffix = name.substr(prefix.size());
                if (suffix.empty() || suffix.size() > 6 || suffix.find_first_not_of("0123456789") != std::string::npos) continue;
                const int n = std::atoi(suffix.c_str());
                if (n >= highest) {
                    highest = n;
                    newest = ent.path();
                }
            }
            auto kept = read_bytes(newest, err);
            if (kept == current) {
                // The bytes on disk are already the newest backup.
            } else {
                target = fs::path(dest.string() + ".bak" + std::to_string(highest + 1));
                if (!atomic_write(target, current, err)) return false;
                if (backup_written) *backup_written = target.string();
                std::vector<std::pair<int, fs::path>> numbered;
                for (const fs::directory_entry& ent : fs::directory_iterator(dest.parent_path(), ec)) {
                    const std::string name = ent.path().filename().string();
                    if (name.rfind(prefix, 0) != 0) continue;
                    const std::string suffix = name.substr(prefix.size());
                    if (suffix.empty() || suffix.size() > 6 || suffix.find_first_not_of("0123456789") != std::string::npos) continue;
                    numbered.emplace_back(std::atoi(suffix.c_str()), ent.path());
                }
                std::sort(numbered.begin(), numbered.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                if (numbered.size() > 9) {
                    for (size_t i = 0; i < numbered.size() - 9; ++i) fs::remove(numbered[i].second, ec);
                }
            }
        } else if (!atomic_write(original, current, err)) {
            return false;
        } else if (backup_written) {
            *backup_written = original.string();
        }
    }
    return atomic_write(dest, bytes, err);
}

FolderResult snapshot_folder(const std::string& slot_dir, const std::string& name) {
    FolderResult r;
    if (!safe_name(name)) {
        r.error = "a snapshot name is letters, digits, _ and - (32 at most)";
        return r;
    }
    std::string err;
    std::vector<SlotCopy> files;
    if (!collect_folder(to_path(slot_dir), &files, &err)) {
        r.error = err;
        return r;
    }
    const fs::path dest = to_path(slot_dir) / "_snapshots" / name;
    std::error_code ec;
    fs::create_directories(dest, ec);
    if (ec) {
        r.error = "could not create the snapshot folder";
        return r;
    }
    for (const SlotCopy& file : files) {
        if (!atomic_write(dest / file.name, file.bytes, &err)) {
            r.error = err;
            return r;
        }
        r.files += 1;
    }
    r.ok = true;
    r.path = dest.string();
    return r;
}

FolderResult restore_snapshot(const std::string& slot_dir, const std::string& name) {
    FolderResult r;
    if (!safe_name(name)) {
        r.error = "a snapshot name is letters, digits, _ and - (32 at most)";
        return r;
    }
    const fs::path src = to_path(slot_dir) / "_snapshots" / name;
    std::error_code ec;
    if (!fs::is_directory(src, ec)) {
        r.error = "that snapshot was not found";
        return r;
    }
    std::vector<SlotCopy> files;
    for (const fs::directory_entry& ent : fs::directory_iterator(src, ec)) {
        if (!ent.is_regular_file()) continue;
        const std::string filename = ent.path().filename().string();
        if (!is_slot_name(filename) && filename != "Global") continue;
        std::string err;
        auto bytes = read_bytes(ent.path(), &err);
        if (bytes.empty()) {
            r.error = err.empty() ? "could not read the snapshot" : err;
            return r;
        }
        if (is_slot_name(filename)) {
            std::string local;
            Save opened = Save::open_bytes(bytes.data(), bytes.size(), &local);
            if (!opened.ok()) {
                r.error = filename + " in the snapshot did not open (" + local + ")";
                return r;
            }
        }
        files.push_back(SlotCopy{filename, std::move(bytes), is_slot_name(filename)});
    }
    if (files.empty()) {
        r.error = "the snapshot has no slot files";
        return r;
    }
    for (const SlotCopy& file : files) {
        std::string err, backup;
        if (!write_file((to_path(slot_dir) / file.name).string(), file.bytes, &backup, &err)) {
            r.error = err;
            return r;
        }
        r.files += 1;
    }
    r.ok = true;
    r.path = src.string();
    return r;
}

FolderResult quick_save(const std::string& slot_dir, int index) {
    FolderResult r;
    if (index < 1 || index > kMaxQuickSlots) {
        r.error = "a quick slot is 1 to 8";
        return r;
    }
    return snapshot_folder(slot_dir, "quick-" + std::to_string(index));
}

FolderResult quick_load(const std::string& slot_dir, int index) {
    FolderResult r;
    if (index < 1 || index > kMaxQuickSlots) {
        r.error = "a quick slot is 1 to 8";
        return r;
    }
    return restore_snapshot(slot_dir, "quick-" + std::to_string(index));
}

std::string find_slot_dir(const std::string& save_dir_or_folder) {
    if (save_dir_or_folder.empty()) return {};
    const fs::path root = to_path(save_dir_or_folder);
    std::error_code ec;
    std::vector<fs::path> hits;
    auto consider = [&](const fs::path& dir) {
        if (fs::is_regular_file(dir / "Auto", ec)) hits.push_back(dir);
    };
    consider(root);
    consider(root / "000");
    if (fs::is_directory(root / "account", ec)) {
        for (const fs::directory_entry& ent : fs::directory_iterator(root / "account", ec)) {
            if (ent.is_directory()) consider(ent.path() / "000");
        }
    }
    if (hits.empty()) return {};
    fs::path best = hits.front();
    fs::file_time_type best_time = fs::last_write_time(best / "Auto", ec);
    for (const fs::path& hit : hits) {
        const auto t = fs::last_write_time(hit / "Auto", ec);
        if (!ec && t > best_time) {
            best = hit;
            best_time = t;
        }
    }
    return best.string();
}

}  // namespace nxrt::games::fefw::saveedit
