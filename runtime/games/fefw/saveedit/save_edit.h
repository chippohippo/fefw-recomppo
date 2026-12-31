// SPDX-License-Identifier: GPL-3.0-or-later
// Fortune's Weave save slots: the container the runtime already checks (fefw_core.cpp) and the decompressed record
// tree the standalone Save Editor reads (block table, unit pool, gold, items, skills, classes, convoy, flags,
// support-point rows). Every write is checked by reading the result back. Nothing here touches the game's memory.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace nxrt::games::fefw::saveedit {

inline constexpr uint32_t kSlotMagic = 0xCDEFBCDDu;
inline constexpr int kStatCount = 9;
inline constexpr uint32_t kMaxGold = 9999999u;
inline constexpr uint32_t kMaxRenown = 999999u;
inline constexpr uint32_t kMaxKarma = 999999u;
inline constexpr uint32_t kMaxSupportPoints = 3200u;
inline constexpr int kMaxQuickSlots = 8;

// Optional name tables from a Save Editor install (unit_ids.json and the rest). Empty maps show hashes.
struct Names {
    std::unordered_map<uint32_t, std::string> units;
    std::unordered_map<uint32_t, std::string> items;
    std::unordered_map<uint32_t, std::string> classes;
    std::unordered_map<uint32_t, std::string> skills;
    std::unordered_map<uint32_t, std::string> flags;
    std::unordered_set<uint32_t> support_hashes;
    std::unordered_map<uint32_t, std::string> support_labels;
    std::string label(const std::unordered_map<uint32_t, std::string>& table, uint32_t id) const;
    static Names load_dir(const std::string& dir, std::string* err);
};

struct Item {
    uint32_t id = 0;
    bool forged = false;   // stored as tag 0x61 plus eight extra bytes (a forged copy)
    bool magic = false;    // counted with the spell group, after ordinary items
    std::array<uint8_t, 8> extra{};
};

struct ClassEntry {
    uint32_t id = 0;
    uint8_t value = 0;
    uint8_t flags = 0;
};

struct Mastery {
    uint8_t index = 0;
    uint16_t exp = 0;
};

struct Unit {
    int index = 0;
    uint32_t person = 0;
    uint32_t klass = 0;
    int level = 1;
    int exp_into = 0;   // 0..99 inside the level; the file stores (level - 1) * 100 + this
    int max_hp = 0;
    std::array<int16_t, kStatCount> gains{};   // points gained from level-ups, not the unit screen total
    std::vector<Item> items;
    std::vector<std::vector<uint32_t>> skills;   // the record's lists after the inventory
    std::vector<ClassEntry> classes;
    std::vector<Mastery> masteries;
};

struct Player {
    bool present = false;
    uint32_t gold = 0;
    uint32_t renown = 0;
    uint32_t karma = 0;
    int route = 0;
    int part = 0;
    int chapter = 0;
    bool has_run = false;
    int playthrough = 0;
    int difficulty = 0;
    int mode = 0;
};

struct SupportRow {
    uint32_t hash = 0;
    uint32_t points = 0;
    uint32_t extra = 0;
};

struct FlagRow {
    int map = 0;
    uint32_t hash = 0;
    int value = 0;
    bool wide = false;
};

struct ConvoyRow {
    int slot = 0;
    int qty = 0;
    bool has_item = false;
    uint32_t id = 0;
    bool forged = false;
    std::array<uint8_t, 8> extra{};
};

// One decompressed slot. Mutations change this copy only; pack() / write_file() are what produce bytes.
class Save {
public:
    static Save from_payload(std::vector<uint8_t> payload, std::string* err);
    static Save open_bytes(const uint8_t* data, size_t size, std::string* err);
    static Save open_file(const std::string& path, std::string* err);

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }
    const std::vector<uint8_t>& payload() const { return payload_; }
    const std::vector<uint8_t>& container_header() const { return header_; }

    Player player() const;
    std::vector<Unit> units() const;
    std::vector<SupportRow> supports(const std::unordered_set<uint32_t>& known) const;
    std::vector<FlagRow> flags() const;
    std::vector<ConvoyRow> convoy() const;
    bool tree_ok(std::string* err) const;
    std::vector<std::string> blocks() const;

    bool set_gold(uint32_t value, std::string* err);
    bool set_renown(uint32_t value, std::string* err);
    bool set_karma(uint32_t value, std::string* err);
    bool set_run(int playthrough, int difficulty, int mode, std::string* err);
    bool set_level_exp(int unit, int level, int exp_into, std::string* err);
    bool set_gains(int unit, const std::array<int16_t, kStatCount>& gains, bool adjust_max_hp, std::string* err);
    bool set_max_hp(int unit, int hp, std::string* err);
    bool set_class(int unit, uint32_t class_id, std::string* err);
    bool set_items(int unit, const std::vector<Item>& items, std::string* err);
    bool set_skill_list(int unit, int list, const std::vector<uint32_t>& ids, std::string* err);
    bool set_classes(int unit, const std::vector<Mastery>& masteries, const std::vector<ClassEntry>& classes, std::string* err);
    bool set_support_points(uint32_t hash, uint32_t points, const std::unordered_set<uint32_t>& known, std::string* err);
    bool set_flag(uint32_t hash, int value, std::string* err);
    bool set_convoy_slot(int slot, int qty, const Item* item, std::string* err);
    // Rebuild a convoy whose rows fell out of line. known_items is the item-id set from item_ids.json.
    bool repair_convoy(const std::unordered_set<uint32_t>& known_items, std::string* err);

    // Readable JSON (format "fefw-save-edit-1"). apply_json changes this copy and leaves it untouched on failure.
    std::string to_json(const Names* names) const;
    bool apply_json(const std::string& json, std::string* err);

    // Container bytes. Fails if the repacked slot does not open back to the same payload.
    std::vector<uint8_t> pack(std::string* err) const;

private:
    bool ok_ = false;
    std::string error_;
    std::vector<uint8_t> payload_;
    std::vector<uint8_t> header_;
};

// True for Auto, Chapter_*, Route_*, Part_* (no extension). Global is settings and is not a slot.
bool is_slot_name(const std::string& name);
const char* stat_name(int index);
const char* lord_name(int route);
const char* skill_list_name(int index);

// <slot>.bak is the first untouched original and is never replaced. Later writes keep <slot>.bakN (newest highest).
bool write_file(const std::string& path, const std::vector<uint8_t>& bytes, std::string* backup_written, std::string* err);

struct FolderResult {
    bool ok = false;
    std::string path;
    std::string error;
    int files = 0;
};

// Copies the slot folder into <folder>/_snapshots/<name>/. A slot file that does not open aborts the copy.
FolderResult snapshot_folder(const std::string& slot_dir, const std::string& name);
// Copies snapshot files back. Each live file that would be replaced is backed up first. Nothing is deleted.
FolderResult restore_snapshot(const std::string& slot_dir, const std::string& name);
FolderResult quick_save(const std::string& slot_dir, int index);
FolderResult quick_load(const std::string& slot_dir, int index);

// [fs] save_dir, or an explicit folder. Finds the directory that holds Auto.
std::string find_slot_dir(const std::string& save_dir_or_folder);

}  // namespace nxrt::games::fefw::saveedit
