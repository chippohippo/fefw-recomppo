// SPDX-License-Identifier: GPL-3.0-or-later
// Pure half of the optional PC features (include/nxrt/pcux.h). No window, no ini, no Discord connection.
#include "nxrt/pcux.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace nxrt::pcux {
namespace {

int keypad_digit(int scancode) {
    if (scancode == kScanKp0) return 0;
    if (scancode >= kScanKp1 && scancode <= kScanKp9) return scancode - kScanKp1 + 1;
    return -1;
}

bool ieq(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) return false;
    return true;
}

std::string json_escape(const std::string& s) {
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

void append_u32(std::vector<uint8_t>* out, uint32_t v) {
    out->push_back(static_cast<uint8_t>(v));
    out->push_back(static_cast<uint8_t>(v >> 8));
    out->push_back(static_cast<uint8_t>(v >> 16));
    out->push_back(static_cast<uint8_t>(v >> 24));
}

const char* pad_btn_name(int bit) {
    switch (bit) {
        case 0: return "A";
        case 1: return "B";
        case 2: return "X";
        case 3: return "Y";
        case 6: return "L";
        case 7: return "R";
        case 8: return "ZL";
        case 9: return "ZR";
        case 10: return "+";
        case 11: return "-";
        case 12: return "Left";
        case 13: return "Up";
        case 14: return "Right";
        case 15: return "Down";
        default: return nullptr;
    }
}

}  // namespace

BindVerdict bind_try(std::vector<BindSlot>& slots, int index, const std::string& input, const std::vector<std::string>& reserved) {
    BindVerdict v;
    if (index < 0 || index >= static_cast<int>(slots.size())) {
        v.code = BindCode::Reserved;
        return v;
    }
    if (input.empty()) {
        slots[static_cast<size_t>(index)].input.clear();
        v.code = BindCode::Cleared;
        return v;
    }
    for (const std::string& r : reserved) {
        if (ieq(r, input)) {
            v.code = BindCode::Reserved;
            return v;
        }
    }
    BindSlot& slot = slots[static_cast<size_t>(index)];
    for (int i = 0; i < static_cast<int>(slots.size()); ++i) {
        if (i == index) continue;
        const BindSlot& o = slots[static_cast<size_t>(i)];
        if (!o.input.empty() && ieq(o.ctx, slot.ctx) && ieq(o.input, input)) {
            v.code = BindCode::Conflict;
            v.conflict = i;
            break;
        }
    }
    slot.input = input;
    if (v.code != BindCode::Conflict) v.code = BindCode::Ok;
    return v;
}

void Session::set_flags(const FeatureFlags& f) {
    flags_ = f;
    if (flags_.slow_scale < 0.15f) flags_.slow_scale = 0.15f;
    if (flags_.slow_scale > 1.f) flags_.slow_scale = 1.f;
    if (flags_.confirm_quit_ms < 200) flags_.confirm_quit_ms = 200;
    if (flags_.pad_debounce_ms < 0) flags_.pad_debounce_ms = 0;
    if (flags_.cursor_idle_ms < 0) flags_.cursor_idle_ms = 0;
    flags_.cursor_idle = flags_.cursor_idle_ms > 0;
    if (!flags_.cursor_idle) {
        cursor_hidden_ = false;
        pointer_armed_ = false;
    }
    if (!flags_.pad_hotplug) pause_held_ = false;
}

bool Session::key_held(int scancode) const {
    return std::find(held_.begin(), held_.end(), scancode) != held_.end();
}

void Session::set_held(int scancode, bool down) {
    const auto it = std::find(held_.begin(), held_.end(), scancode);
    if (down) {
        if (it == held_.end()) held_.push_back(scancode);
    } else if (it != held_.end()) {
        held_.erase(it);
    }
}

std::string Session::key_label(int scancode) const {
    if (scancode >= 4 && scancode <= 29) {
        std::string s(1, static_cast<char>('A' + (scancode - 4)));
        return s;
    }
    if (scancode >= 30 && scancode <= 39) {
        const char* row = "1234567890";
        return std::string(1, row[scancode - 30]);
    }
    switch (scancode) {
        case kScanUp: return "Up";
        case kScanDown: return "Down";
        case 80: return "Left";
        case 79: return "Right";
        case 44: return "Space";
        case 43: return "Tab";
        case 41: return "Esc";
        case kScanLCtrl:
        case kScanRCtrl: return "Ctrl";
        case kScanLShift:
        case kScanRShift: return "Shift";
        case kScanLAlt:
        case kScanRAlt: return "Alt";
        case kScanF10: return "F10";
        case kScanF11: return "F11";
        case kScanF12: return "F12";
        default: break;
    }
    if (const int digit = keypad_digit(scancode); digit >= 0) return "Kp" + std::to_string(digit);
    char b[16];
    std::snprintf(b, sizeof b, "Key%d", scancode);
    return b;
}

bool Session::on_key(const KeyIn& key, uint64_t now_ms, bool menu_open) {
    (void)now_ms;
    if (key.down && !key.repeat) pause_held_ = false;
    const bool ctrl_key = key.scancode == kScanLCtrl || key.scancode == kScanRCtrl;
    const bool shift_key = key.scancode == kScanLShift || key.scancode == kScanRShift;
    const bool alt_key = key.scancode == kScanLAlt || key.scancode == kScanRAlt;
    if (!key.repeat) {
        if (ctrl_key) ctrl_down = key.down;
        if (shift_key) shift_down = key.down;
        if (alt_key) alt_down = key.down;
        if (flags_.input_overlay) set_held(key.scancode, key.down);
        if (const int digit = keypad_digit(key.scancode); digit >= 0) {
            if (!key.down) kp_[digit] = false;
            else if (!menu_open && !kp_[digit]) {
                kp_[digit] = true;
                if (digit == 5) kp_left_edge = true;
                if (digit == 0) kp_right_edge = true;
            }
        }
    }
    if (menu_open || key.repeat) return false;
    if (flags_.mouse_keys && keypad_digit(key.scancode) >= 0) return true;
    if (flags_.slow_walk && ctrl_key) return true;

    if (!key.down || !flags_.shortcuts) return false;
    const bool ctrl = ctrl_down || (key.mods & kModCtrl) != 0;
    if (key.scancode == kScanF12) {
        pending_ = Action::Screenshot;
        return true;
    }
    if (key.scancode == kScanF11) {
        pending_ = Action::Fullscreen;
        return true;
    }
    if (key.scancode == kScanF10) {
        pending_ = Action::PromptCycle;
        return true;
    }
    if (ctrl && key.scancode == 16) {   // M
        pending_ = Action::Mute;
        return true;
    }
    if (ctrl && key.scancode == kScanUp) {
        pending_ = Action::VolumeUp;
        return true;
    }
    if (ctrl && key.scancode == kScanDown) {
        pending_ = Action::VolumeDown;
        return true;
    }
    return false;
}

Action Session::take_action() {
    const Action a = pending_;
    pending_ = Action::None;
    return a;
}

float Session::move_scale() const {
    if (!flags_.slow_walk || !ctrl_down) return 1.f;
    return flags_.slow_scale;
}

void Session::take_mouse_keys(float dt_s, float* dx, float* dy, bool* left_click, bool* right_click) {
    if (dx) *dx = 0;
    if (dy) *dy = 0;
    if (left_click) *left_click = false;
    if (right_click) *right_click = false;
    if (left_click) {
        *left_click = kp_left_edge;
        kp_left_edge = false;
    }
    if (right_click) {
        *right_click = kp_right_edge;
        kp_right_edge = false;
    }
    if (!flags_.mouse_keys) return;
    float x = 0, y = 0;
    if (kp_[4]) x -= 1;
    if (kp_[6]) x += 1;
    if (kp_[8]) y -= 1;
    if (kp_[2]) y += 1;
    if (kp_[7]) { x -= 1; y -= 1; }
    if (kp_[9]) { x += 1; y -= 1; }
    if (kp_[1]) { x -= 1; y += 1; }
    if (kp_[3]) { x += 1; y += 1; }
    if (x == 0 && y == 0) return;
    const float len = std::sqrt(x * x + y * y);
    const float dt = std::clamp(dt_s, 0.f, 0.05f);
    const float speed = (shift_down ? 1300.f : 520.f) * dt;
    if (dx) *dx = x / len * speed;
    if (dy) *dy = y / len * speed;
}

bool Session::accept_quit(uint64_t now_ms, std::string* toast) {
    if (!flags_.confirm_quit) return true;
    if (quit_at_ms_ != 0 && now_ms - quit_at_ms_ <= static_cast<uint64_t>(flags_.confirm_quit_ms)) {
        quit_at_ms_ = 0;
        return true;
    }
    quit_at_ms_ = now_ms;
    if (toast) *toast = "Close the window again to quit";
    return false;
}

void Session::note_pointer_moved() {
    pointer_moved_ = true;
    cursor_hidden_ = false;
}

void Session::cursor_tick(uint64_t now_ms) {
    if (!flags_.cursor_idle) {
        cursor_hidden_ = false;
        pointer_moved_ = false;
        return;
    }
    // pointer_ms_ == 0 is a real timestamp (the process just started), so a separate flag says whether it has been stamped.
    if (!pointer_armed_ || pointer_moved_) {
        pointer_ms_ = now_ms;
        pointer_armed_ = true;
        pointer_moved_ = false;
        cursor_hidden_ = false;
        return;
    }
    if (now_ms - pointer_ms_ >= static_cast<uint64_t>(flags_.cursor_idle_ms)) cursor_hidden_ = true;
}

Session::Drag Session::drag(bool left_down, bool borderless, int cursor_sx, int cursor_sy, int win_x, int win_y, int* out_x, int* out_y) {
    if (!flags_.borderless_drag || !borderless || !alt_down) {
        dragging_ = false;
        return Drag::Ignore;
    }
    if (!left_down) {
        const bool was = dragging_;
        dragging_ = false;
        return was ? Drag::Armed : Drag::Ignore;   // the release belongs to the drag, so the game does not see a lone button-up
    }
    if (!dragging_) {
        dragging_ = true;
        drag_dx_ = cursor_sx - win_x;
        drag_dy_ = cursor_sy - win_y;
        return Drag::Armed;
    }
    if (out_x) *out_x = cursor_sx - drag_dx_;
    if (out_y) *out_y = cursor_sy - drag_dy_;
    return Drag::Moved;
}

PadNote Session::on_pads(const std::vector<PadSeen>& pads, uint64_t now_ms, uint32_t active_id) {
    PadNote note;
    if (!flags_.pad_hotplug) {
        prev_pads_ = pads;
        pads_primed_ = true;
        gone_.clear();
        return note;
    }
    if (!pads_primed_) {
        prev_pads_ = pads;
        pads_primed_ = true;
        return note;
    }
    auto find_guid = [&](const std::string& guid) -> const PadSeen* {
        if (guid.empty()) return nullptr;
        for (const PadSeen& p : pads)
            if (p.guid == guid) return &p;
        return nullptr;
    };
    for (const PadSeen& was : prev_pads_) {
        if (was.guid.empty()) continue;
        if (find_guid(was.guid)) continue;
        bool known = false;
        for (Gone& g : gone_)
            if (g.guid == was.guid) { known = true; break; }
        if (!known) gone_.push_back({was.guid, was.name, now_ms, false, was.kind});
    }
    std::vector<std::string> returned;
    std::vector<Gone> still;
    for (Gone& g : gone_) {
        if (const PadSeen* back = find_guid(g.guid)) {
            returned.push_back(g.guid);
            if (g.announced) {
                note.toast = std::string("Controller connected: ") + (back->name.empty() ? g.name : back->name);
                if (!flags_.prefer_guid.empty() && back->guid == flags_.prefer_guid) note.prompt_kind = back->kind;
            }
            continue;
        }
        if (!g.announced && now_ms - g.since_ms >= static_cast<uint64_t>(flags_.pad_debounce_ms)) {
            g.announced = true;
            note.toast = std::string("Controller disconnected: ") + (g.name.empty() ? "controller" : g.name);
            if (pads.empty() && flags_.pause_on_unplug) {
                note.pause = true;
                pause_held_ = true;
            }
        }
        still.push_back(g);
    }
    gone_.swap(still);
    for (const PadSeen& p : pads) {
        if (p.guid.empty()) continue;
        bool was = false;
        for (const PadSeen& o : prev_pads_)
            if (o.guid == p.guid) was = true;
        bool returning = false;
        for (const std::string& id : returned)
            if (id == p.guid) returning = true;
        if (!was && !returning) {
            note.toast = std::string("Controller connected: ") + (p.name.empty() ? "controller" : p.name);
            if (!flags_.prefer_guid.empty() && p.guid == flags_.prefer_guid) note.prompt_kind = p.kind;
        }
    }
    if (active_id != 0) {
        pause_held_ = false;
        for (const PadSeen& p : pads) {
            if (p.id == active_id && !p.guid.empty() && p.guid != flags_.prefer_guid) {
                note.learned_guid = p.guid;
                flags_.prefer_guid = p.guid;
            }
        }
    }
    prev_pads_ = pads;
    if (!note.toast.empty()) set_toast(note.toast, now_ms);
    if (note.pause) set_toast("Controller disconnected. Paused until you press a key or connect a controller.", now_ms, 6000);
    return note;
}

void Session::note_pad_buttons(uint64_t bits) { pad_buttons_ = bits; }

std::string Session::overlay_line() const {
    if (!flags_.input_overlay) return {};
    std::string s;
    auto add = [&](const std::string& w) {
        if (w.empty()) return;
        if (!s.empty()) s += " ";
        if (s.size() + w.size() > 80) return;
        s += w;
    };
    for (int sc : held_) add(key_label(sc));
    for (int bit = 0; bit <= 15; ++bit) {
        if ((pad_buttons_ & (1ull << bit)) == 0) continue;
        if (const char* n = pad_btn_name(bit)) add(n);
    }
    return s;
}

void Session::set_toast(std::string text, uint64_t now_ms, int ms) {
    toast_ = std::move(text);
    toast_until_ms_ = now_ms + static_cast<uint64_t>(ms);
}

void Session::tick_toast(uint64_t now_ms) {
    if (!toast_.empty() && now_ms >= toast_until_ms_) toast_.clear();
}

void Session::note_context(const char* ctx) {
    if (!ctx || !ctx[0]) {
        context_line_ = "Playing";
        return;
    }
    if (std::strcmp(ctx, "menu") == 0) context_line_ = "In a menu";
    else if (std::strcmp(ctx, "map") == 0) context_line_ = "On the map";
    else if (std::strcmp(ctx, "play") == 0 || std::strcmp(ctx, "alt") == 0 || std::strcmp(ctx, "inspect") == 0)
        context_line_ = "In the field";
    else
        context_line_ = "Playing";
}

std::string discord_handshake_json(const std::string& client_id) {
    return std::string("{\"v\":1,\"client_id\":\"") + json_escape(client_id) + "\"}";
}

std::string discord_activity_json(const Presence& p) {
    char head[96];
    std::snprintf(head, sizeof head, "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"%llu\",\"args\":{\"pid\":%u,\"activity\":{",
                  static_cast<unsigned long long>(p.nonce), p.pid);
    std::string j = head;
    j += "\"details\":\"" + json_escape(p.details) + "\"";
    j += ",\"state\":\"" + json_escape(p.state) + "\"";
    if (p.start_unix > 0) {
        char ts[48];
        std::snprintf(ts, sizeof ts, ",\"timestamps\":{\"start\":%lld}", static_cast<long long>(p.start_unix));
        j += ts;
    }
    j += ",\"instance\":false}}}";
    return j;
}

void discord_frame(uint32_t opcode, const std::string& json, std::vector<uint8_t>* out) {
    if (!out) return;
    out->clear();
    out->reserve(8 + json.size());
    append_u32(out, opcode);
    append_u32(out, static_cast<uint32_t>(json.size()));
    out->insert(out->end(), json.begin(), json.end());
}

bool discord_take_frame(std::vector<uint8_t>* buf, uint32_t* opcode, std::string* json) {
    if (!buf || buf->size() < 8) return false;
    const uint32_t op = static_cast<uint32_t>((*buf)[0]) | (static_cast<uint32_t>((*buf)[1]) << 8) |
                        (static_cast<uint32_t>((*buf)[2]) << 16) | (static_cast<uint32_t>((*buf)[3]) << 24);
    const uint32_t n = static_cast<uint32_t>((*buf)[4]) | (static_cast<uint32_t>((*buf)[5]) << 8) |
                       (static_cast<uint32_t>((*buf)[6]) << 16) | (static_cast<uint32_t>((*buf)[7]) << 24);
    if (n > 1024 * 1024) {
        buf->clear();
        return false;
    }
    if (buf->size() < 8u + n) return false;
    if (opcode) *opcode = op;
    if (json) json->assign(reinterpret_cast<const char*>(buf->data() + 8), n);
    buf->erase(buf->begin(), buf->begin() + static_cast<std::ptrdiff_t>(8 + n));
    return true;
}

bool window_pos_ok(int x, int y) {
    if (x == kWindowUnset || y == kWindowUnset) return false;
    return x >= -8192 && x <= 16384 && y >= -8192 && y <= 16384;
}

}  // namespace nxrt::pcux
