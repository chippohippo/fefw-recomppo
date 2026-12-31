// SPDX-License-Identifier: GPL-3.0-or-later
// Ironman death ledger and combat-fed battle events. Pure logic: no guest memory.
// The host fills a DeathNote from the confirmed death-cry callback and this file turns it into a
// battle-log kill, a persistent ledger, and HUD text.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "experiment/logic.h"

namespace nxrt::games::fefw::experiment {

struct DeathNote {
    std::string name;     // PID or "unit N" when the name could not be read
    int unit = -1;        // combat-scene unit index from the death-cry closure
    int force = -1;       // 0 player, 1 enemy, 2/3 ally/neutral; -1 unknown
    uint64_t closure = 0; // first sight of this closure is one death
};

class DeathLedger {
public:
    // True when this note is a new death (new closure, or a new name when the closure is 0).
    bool note(const DeathNote& death);
    bool contains(const std::string& name) const;
    const std::vector<DeathNote>& all() const { return deaths_; }
    std::string hud() const;
    void clear();

private:
    std::vector<DeathNote> deaths_;
    std::vector<uint64_t> closures_;
};

// kill combat <name>, so the battle log, live stats and chapter report count it.
BattleEvent death_event(const DeathNote& death);

bool deaths_save(const DeathLedger& ledger, const std::string& dir, std::string* err);
bool deaths_load(DeathLedger* ledger, const std::string& dir, std::string* err);

std::string death_label(const DeathNote& death);

}  // namespace nxrt::games::fefw::experiment
