// SPDX-License-Identifier: GPL-3.0-or-later
#include "experiment/deaths.h"

#include <filesystem>
#include <fstream>

namespace nxrt::games::fefw::experiment {
namespace {

std::filesystem::path fs_path(const std::string& s) {
    return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string sanitize(std::string s) {
    for (char& c : s) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    size_t i = 0;
    while (i < s.size() && s[i] == ' ') ++i;
    return s.substr(i);
}

const char* force_name(int force) {
    switch (force) {
        case 0: return "player";
        case 1: return "enemy";
        case 2: return "ally";
        case 3: return "neutral";
        default: return "";
    }
}

}  // namespace

std::string death_label(const DeathNote& death) {
    std::string name = sanitize(death.name);
    if (name.empty()) name = death.unit >= 0 ? "unit " + std::to_string(death.unit) : "unit";
    const char* force = force_name(death.force);
    if (force[0]) return name + " (" + force + ")";
    return name;
}

BattleEvent death_event(const DeathNote& death) {
    BattleEvent e;
    e.kind = BattleKind::Kill;
    e.actor = "combat";
    e.target = death_label(death);
    return e;
}

bool DeathLedger::note(const DeathNote& death) {
    if (death.closure) {
        for (uint64_t seen : closures_)
            if (seen == death.closure) return false;
        closures_.push_back(death.closure);
        if (closures_.size() > 256) closures_.erase(closures_.begin(), closures_.begin() + 64);
    }
    DeathNote stored = death;
    stored.name = sanitize(stored.name);
    if (stored.name.empty()) stored.name = stored.unit >= 0 ? "unit " + std::to_string(stored.unit) : "unit";
    if (contains(stored.name)) return false;
    deaths_.push_back(stored);
    return true;
}

bool DeathLedger::contains(const std::string& name) const {
    const std::string key = sanitize(name);
    for (const DeathNote& d : deaths_)
        if (d.name == key) return true;
    return false;
}

std::string DeathLedger::hud() const {
    if (deaths_.empty()) return "deaths: none recorded";
    std::string out = "deaths: " + std::to_string(deaths_.size());
    const size_t from = deaths_.size() > 6 ? deaths_.size() - 6 : 0;
    for (size_t i = from; i < deaths_.size(); ++i) out += "\n" + death_label(deaths_[i]);
    return out;
}

void DeathLedger::clear() {
    deaths_.clear();
    closures_.clear();
}

bool deaths_save(const DeathLedger& ledger, const std::string& dir, std::string* err) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::create_directories(fs_path(dir), ec);
    if (ec) {
        if (err) *err = ec.message();
        return false;
    }
    const fs::path state = fs_path(dir) / "deaths.txt";
    const fs::path tmp = fs_path(dir) / "deaths.txt.tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << "v1\n" << ledger.all().size() << "\n";
        for (const DeathNote& d : ledger.all()) {
            out << d.unit << "\t" << d.force << "\t" << sanitize(d.name) << "\n";
        }
        if (!out) {
            if (err) *err = "could not write deaths";
            return false;
        }
    }
    fs::rename(tmp, state, ec);
    if (!ec) return true;
    std::error_code exists_ec;
    if (!fs::exists(state, exists_ec)) {
        if (err) *err = ec.message();
        return false;
    }
    fs::path bak = state;
    bak += ".bak";
    std::error_code ignore;
    fs::remove(bak, ignore);
    fs::rename(state, bak, ec);
    if (ec) {
        if (err) *err = ec.message();
        return false;
    }
    fs::rename(tmp, state, ec);
    if (ec) {
        if (err) *err = ec.message();
        return false;
    }
    fs::remove(bak, ignore);
    return true;
}

bool deaths_load(DeathLedger* ledger, const std::string& dir, std::string* err) {
    ledger->clear();
    std::ifstream in(fs_path(dir) / "deaths.txt", std::ios::binary);
    if (!in) return true;
    std::string ver;
    if (!std::getline(in, ver) || ver != "v1") {
        if (err) *err = "deaths version is not v1";
        return false;
    }
    std::string count_line;
    if (!std::getline(in, count_line)) return true;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        DeathNote d;
        const size_t a = line.find('\t');
        const size_t b = a == std::string::npos ? std::string::npos : line.find('\t', a + 1);
        if (a == std::string::npos || b == std::string::npos) continue;
        try {
            d.unit = std::stoi(line.substr(0, a));
            d.force = std::stoi(line.substr(a + 1, b - a - 1));
        } catch (...) {
            continue;
        }
        d.name = sanitize(line.substr(b + 1));
        d.closure = 0;
        ledger->note(d);
    }
    return true;
}

}  // namespace nxrt::games::fefw::experiment
