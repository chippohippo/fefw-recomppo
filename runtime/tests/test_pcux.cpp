// SPDX-License-Identifier: GPL-3.0-or-later
// Optional PC features (src/pcux/pcux_logic.cpp): rebinding, shortcuts, hotplug, window drag, Discord frames.
// The window and the Discord pipe are not used here.
#include "test_framework.h"

#include <cstring>
#include <string>
#include <vector>

#include "nxrt/pcux.h"

NXTEST_GROUP(pcux)

namespace {

nxrt::pcux::FeatureFlags flags_on() {
    nxrt::pcux::FeatureFlags f;
    f.shortcuts = true;
    f.slow_walk = true;
    f.slow_scale = 0.45f;
    f.mouse_keys = true;
    f.confirm_quit = true;
    f.borderless_drag = true;
    f.cursor_idle_ms = 1000;
    f.input_overlay = true;
    f.pad_hotplug = true;
    f.pause_on_unplug = true;
    f.pad_debounce_ms = 1000;
    return f;
}

nxrt::pcux::KeyIn key(int scancode, bool down, bool repeat = false, uint16_t mods = 0) {
    nxrt::pcux::KeyIn k;
    k.scancode = scancode;
    k.down = down;
    k.repeat = repeat;
    k.mods = mods;
    return k;
}

}  // namespace

NXTEST(bind_accepts_a_free_key_and_clears) {
    using nxrt::pcux::BindCode;
    std::vector<nxrt::pcux::BindSlot> slots = {{"all", "W", "move_forward"}, {"all", "Return", "btn_a"}};
    const nxrt::pcux::BindVerdict ok = nxrt::pcux::bind_try(slots, 1, "Space", {});
    CHECK(ok.code == BindCode::Ok);
    CHECK(slots[1].input == "Space");
    const nxrt::pcux::BindVerdict cleared = nxrt::pcux::bind_try(slots, 1, "", {});
    CHECK(cleared.code == BindCode::Cleared);
    CHECK(slots[1].input.empty());
}

NXTEST(bind_refuses_a_reserved_key_without_changing_it) {
    std::vector<nxrt::pcux::BindSlot> slots = {{"all", "Return", "btn_a"}};
    const nxrt::pcux::BindVerdict v = nxrt::pcux::bind_try(slots, 0, "F1", {"F1", "f2"});
    CHECK(v.code == nxrt::pcux::BindCode::Reserved);
    CHECK(slots[0].input == "Return");
}

NXTEST(bind_warns_on_the_same_context_and_allows_another) {
    std::vector<nxrt::pcux::BindSlot> slots = {{"all", "Return", "btn_a"}, {"all", "Space", "btn_a"}, {"map", "M", "btn_minus"}};
    const nxrt::pcux::BindVerdict clash = nxrt::pcux::bind_try(slots, 1, "return", {});
    CHECK(clash.code == nxrt::pcux::BindCode::Conflict);
    CHECK_EQ(clash.conflict, 0);
    CHECK(slots[1].input == "return");
    const nxrt::pcux::BindVerdict other = nxrt::pcux::bind_try(slots, 2, "Return", {});
    CHECK(other.code == nxrt::pcux::BindCode::Ok);
    CHECK(slots[2].input == "Return");
}

NXTEST(shortcuts_stay_off_until_enabled) {
    nxrt::pcux::Session s;
    CHECK(!s.on_key(key(nxrt::pcux::kScanF12, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::None);
    s.set_flags(flags_on());
    CHECK(s.on_key(key(nxrt::pcux::kScanF12, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::Screenshot);
    CHECK(!s.on_key(key(nxrt::pcux::kScanF12, true, true), 0, false));   // a repeat is not a second shot
    CHECK(s.take_action() == nxrt::pcux::Action::None);
}

NXTEST(shortcuts_need_ctrl_for_volume_and_mute) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    CHECK(!s.on_key(key(16, true), 0, false));   // M alone
    CHECK(s.take_action() == nxrt::pcux::Action::None);
    CHECK(s.on_key(key(nxrt::pcux::kScanLCtrl, true), 0, false));
    CHECK(s.on_key(key(16, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::Mute);
    CHECK(s.on_key(key(nxrt::pcux::kScanUp, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::VolumeUp);
    CHECK(s.on_key(key(nxrt::pcux::kScanDown, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::VolumeDown);
    CHECK(s.on_key(key(nxrt::pcux::kScanF11, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::Fullscreen);
    CHECK(s.on_key(key(nxrt::pcux::kScanF10, true), 0, false));
    CHECK(s.take_action() == nxrt::pcux::Action::PromptCycle);
}

NXTEST(menu_suppresses_shortcuts_but_a_release_is_not_stuck) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    CHECK(!s.on_key(key(nxrt::pcux::kScanF12, true), 0, true));
    CHECK(s.take_action() == nxrt::pcux::Action::None);
    CHECK(s.on_key(key(nxrt::pcux::kScanLCtrl, true), 0, false));
    CHECK(s.move_scale() == 0.45f);
    CHECK(!s.on_key(key(nxrt::pcux::kScanLCtrl, false), 0, true));
    CHECK(s.move_scale() == 1.f);
}

NXTEST(slow_walk_scales_only_while_ctrl_is_held) {
    nxrt::pcux::Session s;
    nxrt::pcux::FeatureFlags f;
    f.slow_walk = true;
    f.slow_scale = 0.4f;
    s.set_flags(f);
    CHECK(s.move_scale() == 1.f);
    CHECK(s.on_key(key(nxrt::pcux::kScanRCtrl, true), 0, false));
    CHECK(s.move_scale() == 0.4f);
    s.on_key(key(nxrt::pcux::kScanRCtrl, false), 0, false);
    CHECK(s.move_scale() == 1.f);
}

NXTEST(keypad_mouse_moves_and_clicks_only_when_on) {
    nxrt::pcux::Session s;
    float dx = 1, dy = 1;
    bool left = true, right = true;
    s.on_key(key(nxrt::pcux::kScanKp8, true), 0, false);
    s.take_mouse_keys(0.05f, &dx, &dy, &left, &right);
    CHECK(dx == 0.f);
    CHECK(!left);
    s.set_flags(flags_on());
    CHECK(s.on_key(key(nxrt::pcux::kScanKp8, true), 0, false));
    CHECK(s.on_key(key(nxrt::pcux::kScanKp5, true), 0, false));
    CHECK(s.on_key(key(nxrt::pcux::kScanKp0, true), 0, false));
    s.take_mouse_keys(1.f, &dx, &dy, &left, &right);   // a long step is clamped
    CHECK(dx == 0.f);
    CHECK(dy < 0.f);
    CHECK(left);
    CHECK(right);
    s.take_mouse_keys(0.05f, &dx, &dy, &left, &right);
    CHECK(!left);
    CHECK(!right);
    CHECK(dy < 0.f);
    s.on_key(key(nxrt::pcux::kScanKp8, false), 0, false);
    s.take_mouse_keys(0.05f, &dx, &dy, &left, &right);
    CHECK(dx == 0.f);
    CHECK(dy == 0.f);
}

NXTEST(close_confirms_on_the_second_press) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    std::string toast;
    CHECK(!s.accept_quit(1000, &toast));
    CHECK(toast == "Close the window again to quit");
    CHECK(s.accept_quit(2500, &toast));
    CHECK(!s.accept_quit(2600, &toast));
    CHECK(!s.accept_quit(5000, &toast));   // the window has expired
    CHECK(s.accept_quit(6000, &toast));
    nxrt::pcux::Session plain;
    CHECK(plain.accept_quit(0, &toast));
}

NXTEST(pointer_hides_after_it_stays_still) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    s.cursor_tick(100);
    CHECK(!s.cursor_hidden());
    s.cursor_tick(1099);
    CHECK(!s.cursor_hidden());
    s.cursor_tick(1100);
    CHECK(s.cursor_hidden());
    s.note_pointer_moved();
    s.cursor_tick(5000);
    CHECK(!s.cursor_hidden());
    s.cursor_tick(6000);
    CHECK(s.cursor_hidden());
}

NXTEST(borderless_drag_needs_alt_and_then_follows_the_cursor) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    int x = 0, y = 0;
    CHECK(s.drag(true, true, 100, 80, 10, 20, &x, &y) == nxrt::pcux::Session::Drag::Ignore);
    s.on_key(key(nxrt::pcux::kScanLAlt, true), 0, false);
    CHECK(s.drag(true, false, 100, 80, 10, 20, &x, &y) == nxrt::pcux::Session::Drag::Ignore);
    CHECK(s.drag(true, true, 100, 80, 10, 20, &x, &y) == nxrt::pcux::Session::Drag::Armed);
    CHECK(s.drag(true, true, 140, 100, 10, 20, &x, &y) == nxrt::pcux::Session::Drag::Moved);
    CHECK_EQ(x, 50);
    CHECK_EQ(y, 40);
    CHECK(s.drag(false, true, 140, 100, 50, 40, &x, &y) == nxrt::pcux::Session::Drag::Armed);
    CHECK(s.drag(false, true, 140, 100, 50, 40, &x, &y) == nxrt::pcux::Session::Drag::Ignore);
}

NXTEST(hotplug_debounces_a_flicker_and_pauses_when_the_last_pad_is_gone) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    nxrt::pcux::PadSeen pad;
    pad.id = 7;
    pad.name = "DualSense";
    pad.guid = "abc";
    pad.kind = 2;
    nxrt::pcux::PadNote n = s.on_pads({pad}, 0, 0);
    CHECK(n.toast.empty());
    n = s.on_pads({}, 100, 0);
    CHECK(n.toast.empty());
    CHECK(!s.pause_held());
    n = s.on_pads({pad}, 400, 0);
    CHECK(n.toast.empty());   // back before the note, so a loose cable stays quiet
    n = s.on_pads({}, 500, 0);
    n = s.on_pads({}, 1600, 0);
    CHECK(n.toast == "Controller disconnected: DualSense");
    CHECK(n.pause);
    CHECK(s.pause_held());
    n = s.on_pads({pad}, 1700, 0);
    CHECK(n.toast == "Controller connected: DualSense");
    CHECK(s.on_key(key(nxrt::pcux::kScanF12, true), 0, false));
    CHECK(!s.pause_held());
}

NXTEST(hotplug_remembers_the_pad_that_was_used_and_follows_it_back) {
    nxrt::pcux::Session s;
    nxrt::pcux::FeatureFlags f = flags_on();
    f.prefer_guid = "abc";
    s.set_flags(f);
    nxrt::pcux::PadSeen pad;
    pad.id = 3;
    pad.name = "Xbox";
    pad.guid = "abc";
    pad.kind = 1;
    s.on_pads({}, 0, 0);
    const nxrt::pcux::PadNote back = s.on_pads({pad}, 50, 0);
    CHECK(back.prompt_kind == 1);
    nxrt::pcux::PadSeen other = pad;
    other.id = 4;
    other.guid = "def";
    other.name = "Other";
    const nxrt::pcux::PadNote used = s.on_pads({pad, other}, 80, other.id);
    CHECK(used.learned_guid == "def");
    const nxrt::pcux::PadNote again = s.on_pads({pad, other}, 90, other.id);
    CHECK(again.learned_guid.empty());
}

NXTEST(input_line_names_held_keys_and_buttons) {
    nxrt::pcux::Session s;
    s.set_flags(flags_on());
    s.on_key(key(26, true), 0, false);   // W
    s.note_pad_buttons(1ull << 0 | 1ull << 8);
    const std::string line = s.overlay_line();
    CHECK(line.find("W") != std::string::npos);
    CHECK(line.find("A") != std::string::npos);
    CHECK(line.find("ZL") != std::string::npos);
    nxrt::pcux::FeatureFlags off;
    s.set_flags(off);
    CHECK(s.overlay_line().empty());
}

NXTEST(discord_frames_round_trip_and_escape) {
    const std::string hello = nxrt::pcux::discord_handshake_json("123\"id");
    CHECK(hello.find("123\\\"id") != std::string::npos);
    CHECK(hello.find("\"v\":1") != std::string::npos);
    nxrt::pcux::Presence p;
    p.client_id = "1";
    p.details = "Fire Emblem";
    p.state = "On the map";
    p.start_unix = 10;
    p.pid = 42;
    p.nonce = 3;
    const std::string act = nxrt::pcux::discord_activity_json(p);
    CHECK(act.find("SET_ACTIVITY") != std::string::npos);
    CHECK(act.find("\"pid\":42") != std::string::npos);
    CHECK(act.find("On the map") != std::string::npos);
    std::vector<uint8_t> frame;
    nxrt::pcux::discord_frame(1, act, &frame);
    std::vector<uint8_t> buf = frame;
    buf.insert(buf.end(), frame.begin(), frame.end());
    uint32_t op = 0;
    std::string json;
    CHECK(nxrt::pcux::discord_take_frame(&buf, &op, &json));
    CHECK_EQ(op, 1u);
    CHECK(json == act);
    CHECK(nxrt::pcux::discord_take_frame(&buf, &op, &json));
    CHECK(buf.empty());
    CHECK(!nxrt::pcux::discord_take_frame(&buf, &op, &json));
}

NXTEST(context_line_and_window_position) {
    nxrt::pcux::Session s;
    s.note_context("menu");
    CHECK(s.context_line() == "In a menu");
    s.note_context("map");
    CHECK(s.context_line() == "On the map");
    s.note_context("play");
    CHECK(s.context_line() == "In the field");
    s.note_context("inspect");
    CHECK(s.context_line() == "In the field");
    CHECK(!nxrt::pcux::window_pos_ok(nxrt::pcux::kWindowUnset, 10));
    CHECK(nxrt::pcux::window_pos_ok(0, 0));
    CHECK(!nxrt::pcux::window_pos_ok(-9000, 0));
}

NXTEST(toast_expires) {
    nxrt::pcux::Session s;
    s.set_toast("Saved a screenshot", 1000, 500);
    CHECK(s.toast() == "Saved a screenshot");
    s.tick_toast(1499);
    CHECK(!s.toast().empty());
    s.tick_toast(1500);
    CHECK(s.toast().empty());
}
