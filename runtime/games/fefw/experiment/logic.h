// SPDX-License-Identifier: GPL-3.0-or-later
// Experimental features for Fortune's Weave (stream 7). Pure logic: no Windows, no ImGui, no guest hooks.
// The host (fefw_experiment.cpp) reads [experiment] in fefw.ini, all off by default, and calls these.
// Data edits keep the file size and skip a file whose layout does not match the checks below.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nxrt::games::fefw::experiment {

enum class Randomizer { Off, Growths, Classes, Items, All };
enum class HitModel { OneRn, TwoRn };

struct Options {
    Randomizer randomizer = Randomizer::Off;
    bool ironman = false;
    bool no_shop = false;
    int deploy_cap = 0;     // 0 off, else 1..12
    int roster_cap = 0;     // 0 off, else 1..40 playable characters keep their scout rows
    bool battle_log = false;
    bool live_stats = false;
    bool chapter_log = false;
    bool chapter_on_save = false;
    bool hit_rate = false;
    HitModel hit_model = HitModel::TwoRn;
    bool console = false;
    bool cheats = false;       // arms peek and poke; the console itself does not
    bool combat_feed = false;  // wrap the death-cry callback and record deaths
    bool any_data() const;
    bool any_hud() const;   // panels or the console; the chapter log alone does not open a frame
};

Randomizer parse_randomizer(const std::string& text);   // unknown -> Off
HitModel parse_hit_model(const std::string& text);      // unknown -> TwoRn
int clamp_deploy_cap(int v);                            // 0 off, else 1..12
int clamp_roster_cap(int v);                            // 0 off, else 1..40

// Classic displayed-hit to true-hit. 2RN: two rolls in 0..99, hit when their integer average is below the shown rate.
// 1RN: the shown rate. Fortune's Weave's own roll is not confirmed; [experiment] hit_model selects this.
struct HitOdds {
    int shown = 0;
    double true_pct = 0;
    HitModel model = HitModel::TwoRn;
};
HitOdds hit_odds(int shown, HitModel model);

// ---- game data (febin: header fsz,dsz,np,nl, payload at 0x20) -------------------------------------------------------
// Person.bin growths: playable characters are RID_ keys in Reliance.bin, growth is 9 x s16 at payload +540
// (HP Str Mag Dex Spd Lck Def Res Cha). Sight and move, the next two s16, stay. Same rules as the owner's
// random-growths mod: total x0.85..1.20, HP at least 20, other stats at least 5, nothing over 100.
// Classes: the u64 at person +56 is swapped among those characters when it points at a "JID_" string, or when it
// points at a job record whose first pointer does. Anything else is left alone.
// Items: IID_ records of one kind (byte +72, 0..6 weapons and magic, 14 consumables) trade the bytes that are
// not pointers, except the kind byte. no_shop writes buy price (u32 +76) to 999999 when it was a normal price.
// Gmap.bin: a byte at label +131 in 1..24 is clamped to deploy_cap. 0 and anything above 24 stay.
// Reliance.bin roster_cap: scout rows (0xa0, route byte at +32 in 1..4 or 9) past the seeded keep-set get
// support level 255 and renown 65535. A row that does not look like a scout row stops the walk.

struct PatchRequest {
    std::string path;
    const uint8_t* data = nullptr;
    size_t size = 0;
    const uint8_t* reliance = nullptr;   // Person.bin's sibling, for who is playable; may be null
    size_t reliance_size = 0;
    Options opt;
    uint64_t seed = 1;
};

struct PatchResult {
    bool recognized = false;
    bool changed = false;
    std::string summary;
    std::string sheet;                   // growth spoiler text, empty when growths were not rolled
    std::vector<uint8_t> data;           // full file when changed; empty otherwise
};

PatchResult apply_gamedata(const PatchRequest& in);

// ---- session: battle log, live totals, chapter report, hit display, console text ------------------------------------
enum class BattleKind { Note, Hit, Miss, Crit, Heal, Kill, Level, Hurt };

struct BattleEvent {
    BattleKind kind = BattleKind::Note;
    std::string actor;
    std::string target;
    int amount = 0;
    int shown_hit = -1;   // 0..100, or -1 when the line has no hit rate
};

struct Totals {
    int hits = 0, misses = 0, crits = 0, heals = 0, kills = 0, levels = 0, hurts = 0;
    int damage_dealt = 0, damage_taken = 0, heal_amount = 0;
    int notes = 0;
};

class Session {
public:
    void clear_log();
    void add(const BattleEvent& e);
    void set_forecast(int shown, HitModel model);
    int forecast_shown() const { return forecast_; }
    bool has_forecast() const { return have_forecast_; }

    std::string battle_hud(int max_lines, bool with_true_hit, HitModel model) const;
    std::string stats_hud() const;
    std::string hit_hud(HitModel model) const;
    // Chapter totals as text, then the chapter counters reset. Campaign totals stay. The recent lines stay.
    std::string end_chapter(const std::string& name, HitModel model);

    const Totals& chapter() const { return chapter_; }
    const Totals& campaign() const { return campaign_; }
    std::string format_event(const BattleEvent& e, bool with_true_hit, HitModel model) const;

private:
    std::vector<BattleEvent> lines_;
    Totals chapter_;
    Totals campaign_;
    int forecast_ = 0;
    bool have_forecast_ = false;
    int chapters_ = 0;
};

// One event line. Blank lines and lines starting with # are ignored (ok stays true, *out is unchanged, returns false).
// A line that tries to be an event and is malformed returns false and sets *out to a note of the raw line only when
// `keep_bad` is set; otherwise it is skipped. Returns true when `out` holds an event.
bool parse_event_line(const std::string& line, BattleEvent* out);

enum class CommandKind { Done, Peek, Poke };

struct CommandResult {
    CommandKind kind = CommandKind::Done;
    std::string reply;
    uint64_t addr = 0;
    int width = 0;
    uint64_t value = 0;
};

// Console text. Peek and poke are returned for the host to perform; poke is refused here when cheats are off.
CommandResult session_command(Session& session, const Options& opt, uint64_t seed, const std::string& ironman_status, const std::string& line);

// ---- ironman: one-way saves ------------------------------------------------------------------------------------------
// The first stable body of a file is the baseline. A later body whose hash is new is progress. A later body whose hash
// was already adopted is a rollback: the caller writes the current bytes back. Two identical observations make a body
// stable, so a save that is still being written is ignored.
enum class IronmanAct { None, Baseline, Adopted, Rollback };

struct IronmanSlot {
    bool have = false;
    uint64_t hash = 0;
    std::vector<uint8_t> bytes;
    std::vector<uint64_t> seen;
    uint64_t pending_hash = 0;
    int pending_hits = 0;
};

struct IronmanStep {
    IronmanAct act = IronmanAct::None;
    std::string message;
};

IronmanStep ironman_note(IronmanSlot& slot, const std::vector<uint8_t>& bytes);

struct IronmanPoll {
    int baseline = 0;
    int adopted = 0;
    int restored = 0;
    int waiting = 0;
    std::string lines;
};

// Watches regular files under save_root whose name is Auto, Global, or starts with "save", and files inside a "000"
// directory. Skips *.meta, *.tmp, empty files, files over 32 MiB, and anything outside save_root. A rollback writes
// the adopted bytes back. `tracked_only_auto` limits the walk to files named Auto (chapter-on-save without ironman).
// write_back: a rollback replaces the file. When it is false the new body is accepted instead (chapter tracking
// without the lock).
IronmanPoll ironman_poll(std::vector<std::pair<std::string, IronmanSlot>>& slots, const std::string& save_root, bool tracked_only_auto,
                         bool write_back = true);

bool ironman_save(const std::vector<std::pair<std::string, IronmanSlot>>& slots, const std::string& dir, std::string* err);
bool ironman_load(std::vector<std::pair<std::string, IronmanSlot>>* slots, const std::string& dir, std::string* err);

}  // namespace nxrt::games::fefw::experiment
