// SPDX-License-Identifier: GPL-3.0-or-later
// Registers every optional Fortune's Weave feature with the mod menu. Each one keeps its existing ini key and stays off
// until that key is set. Live features re-read the ini (or apply on the next watchdog / crash); Restart features apply
// the next time the game starts.
#include "fefw_game.h"

#include "nxrt/features.h"

namespace nxrt::games::fefw {
namespace {

using nxrt::features::Apply;
using nxrt::features::Desc;

void add_bool(const char* id, const char* name, const char* description, const char* section, const char* key, Apply apply) {
    Desc d;
    d.id = id;
    d.name = name;
    d.description = description;
    d.section = section;
    d.key = key;
    d.apply = apply;
    nxrt::features::add(d);
}

void add_value(const char* id, const char* name, const char* description, const char* section, const char* key, const char* off,
               const char* on, Apply apply) {
    Desc d;
    d.id = id;
    d.name = name;
    d.description = description;
    d.section = section;
    d.key = key;
    d.apply = apply;
    d.off_value = off;
    d.on_value = on;
    nxrt::features::add(d);
}

}  // namespace

void register_fefw_features() {
    add_value("qol_speed", "Game clock speed", "Always-on game clock multiplier. The menu writes 2; fefw.ini can set 1 to 4.",
              "qol", "speed", "1", "2", Apply::Live);
    add_bool("qol_turbo", "Hold to speed up", "Hold the turbo key (default F5) to multiply the game clock.", "qol", "turbo",
             Apply::Live);
    add_value("qol_battle_skip", "Battle skip", "Hold the skip key (default F4) to speed battle animations and the enemy phase.",
              "qol", "battle_skip", "off", "fast", Apply::Live);
    add_value("qol_cutscene", "Cutscene skip", "The skip key also speeds clock-driven cutscenes.", "qol", "cutscene", "off", "fast",
              Apply::Live);
    add_value("qol_enemy_phase", "Faster enemy phase", "Shorter enemy-phase waits and the pan to the next enemy.", "qol",
              "enemy_phase", "off", "fast", Apply::Restart);
    add_value("qol_fades", "Faster fades", "Shorter black fades. The battle zoom is unchanged.", "qol", "fades", "off", "fast",
              Apply::Restart);
    add_value("qol_text", "Faster talk text", "Talk lines fill in faster. A button that already shows the whole line is left alone.",
              "qol", "text", "off", "fast", Apply::Live);
    add_value("qol_map_cursor", "Faster battle-map cursor", "Battle-map cursor speed. The menu writes 2; fefw.ini can set 1 to 4.",
              "qol", "map_cursor", "1", "2", Apply::Live);
    add_value("qol_map_travel", "Faster map travel", "Shorter glide between battle-map cells.", "qol", "map_travel", "off", "fast",
              Apply::Restart);
    add_value("qol_world_cursor", "Faster world-map cursor", "World-map cursor speed. The menu writes 2; fefw.ini can set 1 to 4.",
              "qol", "world_cursor", "1", "2", Apply::Live);
    add_bool("qol_undo_cursor", "Undo battle-map cursor", "The undo key (default F8) puts the battle-map cursor back one cell.",
             "qol", "undo_cursor", Apply::Live);

    add_value("gfx_fps_target", "Gameplay frame-rate target", "Gameplay above 120 fps, or uncapped. The menu writes 120.", "fefw",
              "fps_target", "0", "120", Apply::Restart);
    add_bool("gfx_fps_sync", "Measured frame time", "Step gameplay by the measured frame time so speed stays real-time.", "fefw",
             "fps_sync", Apply::Restart);
    add_value("gfx_cutscene_bars", "Cutscene framing", "Cutscene pillarbox, crop, fill or stretch. The menu writes fill.", "fefw",
              "cutscene_bars", "game", "fill", Apply::Restart);
    add_value("gfx_hud_inset", "Ultrawide HUD inset", "Pull a wide HUD in from the edges. The menu writes 10 percent.", "fefw",
              "hud_inset", "0", "10", Apply::Restart);
    add_value("gfx_ultrawide_max_aspect", "Ultrawide aspect cap", "Cap how wide the 3D view opens. The menu writes 21:9.", "fefw",
              "ultrawide_max_aspect", "0", "21:9", Apply::Restart);
    add_value("gfx_ultrawide_max_width", "Ultrawide width cap", "Raise the ultrawide width cap. The menu writes 7680.", "fefw",
              "ultrawide_max_width", "0", "7680", Apply::Restart);
    add_value("gfx_resolution_scale", "Internal resolution scale", "Internal resolution when render_ratio is unset. The menu writes native.",
              "fefw", "resolution_scale", "0", "native", Apply::Restart);
    add_value("gfx_anisotropy", "Anisotropic filtering", "Anisotropic filtering floor. The menu writes 16.", "fefw", "anisotropy", "0",
              "16", Apply::Restart);
    add_value("gfx_texture_lod_bias", "Texture LOD bias", "Negative is sharper. The menu writes -0.5.", "fefw", "texture_lod_bias", "0",
              "-0.5", Apply::Restart);
    add_value("gfx_msaa", "Presentation filtering", "Presentation anti-aliasing. The menu writes 2 (bilinear presents).", "fefw", "msaa",
              "0", "2", Apply::Restart);
    add_value("gfx_aa", "Present filter", "Present filter and portrait sampling. The menu writes linear.", "fefw", "aa", "off", "linear",
              Apply::Restart);
    add_value("gfx_output_filter", "Output filter override", "Present filter override. The menu writes linear.", "fefw", "output_filter",
              "game", "linear", Apply::Restart);
    add_bool("gfx_integer_scale", "Integer scale", "Whole-pixel present, centred in the window.", "fefw", "integer_scale",
             Apply::Restart);
    add_value("gfx_post_bloom", "Bloom override", "Override bloom. The menu writes off; fefw.ini can set on or a strength.", "fefw",
              "post_bloom", "", "off", Apply::Restart);
    add_value("gfx_post_dof", "Depth of field override", "Override depth of field. The menu writes off.", "fefw", "post_dof", "", "off",
              Apply::Restart);
    add_value("gfx_post_sharpen", "Sharpen override", "Override sharpen. The menu writes off.", "fefw", "post_sharpen", "", "off",
              Apply::Restart);
    add_value("gfx_post_motion_blur", "Motion blur override", "Override motion blur. The menu writes off.", "fefw", "post_motion_blur",
              "", "off", Apply::Restart);
    add_value("gfx_post_vignette", "Vignette override", "Override vignette. The menu writes off.", "fefw", "post_vignette", "", "off",
              Apply::Restart);

    add_bool("diag_watchdog_recover", "Watchdog recovery",
             "After a freeze dump, clear a pause or mutex whose owner thread has already exited.", "diag", "watchdog_recover",
             Apply::Live);
    add_bool("diag_crash_minidump", "Crash minidump", "Write a small .dmp beside the text crash report.", "diag", "crash_minidump",
             Apply::Restart);

    add_bool("pc_rebind", "In-game rebinding", "F1 keyboard list becomes buttons. Click one, then press the new key.", "pc", "rebind",
             Apply::Live);
    add_bool("pc_discord", "Discord Rich Presence", "Local Discord status. Needs discord_client_id and a running Discord client.", "pc",
             "discord", Apply::Live);
    add_bool("pc_pad_hotplug", "Controller hotplug", "A note when a controller connects or drops, and remember the one you use.", "pc",
             "pad_hotplug", Apply::Live);
    add_bool("pc_pause_on_unplug", "Pause on unplug", "With hotplug: pause when the last controller drops.", "pc", "pause_on_unplug",
             Apply::Live);
    add_bool("pc_shortcuts", "Keyboard shortcuts", "F12 screenshot, F11 fullscreen, F10 prompt style, Ctrl+M mute, Ctrl+Up/Down volume.",
             "pc", "shortcuts", Apply::Live);
    add_bool("pc_slow_walk", "Slow walk", "Hold Ctrl to scale keyboard movement.", "pc", "slow_walk", Apply::Live);
    add_bool("pc_mouse_keys", "Keypad mouse", "Numeric keypad moves the Windows pointer. 5 clicks, 0 right-clicks.", "pc", "mouse_keys",
             Apply::Live);
    add_bool("pc_remember_window", "Remember window", "Restore the windowed position next start.", "pc", "remember_window",
             Apply::Restart);
    add_bool("pc_borderless_drag", "Borderless drag", "Hold Alt and drag to move a borderless window.", "pc", "borderless_drag",
             Apply::Live);
    add_bool("pc_always_on_top", "Always on top", "Keep the game window above other windows.", "pc", "always_on_top", Apply::Live);
    add_bool("pc_confirm_quit", "Confirm quit", "The first close does nothing. Close again within two seconds to quit.", "pc",
             "confirm_quit", Apply::Live);
    add_value("pc_cursor_idle", "Hide idle pointer", "Hide the pointer after a few seconds still. The menu writes 3.", "pc",
              "cursor_idle_s", "0", "3", Apply::Live);
    add_bool("pc_input_overlay", "Input overlay", "A small line of held keys and buttons. Left out of screenshots.", "pc",
             "input_overlay", Apply::Live);

    add_value("exp_randomizer", "Seeded randomizer", "Re-deal growths. fefw.ini can set classes, items or all.", "experiment",
              "randomizer", "off", "growths", Apply::Restart);
    add_bool("exp_ironman", "Ironman", "Restore a save whose body was already seen.", "experiment", "ironman", Apply::Restart);
    add_bool("exp_no_shop", "No shop", "Set ordinary shop buy prices so high they cannot be paid.", "experiment", "no_shop",
             Apply::Restart);
    add_value("exp_deploy_cap", "Deploy cap", "Clamp a Gmap deploy count. The menu writes 8.", "experiment", "deploy_cap", "0", "8",
              Apply::Restart);
    add_value("exp_roster_cap", "Limited recruits", "A seeded subset of scout rows stay recruitable. The menu writes 8.", "experiment",
              "roster_cap", "0", "8", Apply::Restart);
    add_bool("exp_battle_log", "Battle log", "Corner log fed by experiment-events.txt or the console.", "experiment", "battle_log",
             Apply::Restart);
    add_bool("exp_live_stats", "Live stats", "Chapter and campaign totals from the battle log.", "experiment", "live_stats",
             Apply::Restart);
    add_bool("exp_chapter_log", "Chapter report", "Append a chapter report when the console runs end.", "experiment", "chapter_log",
             Apply::Restart);
    add_bool("exp_chapter_on_save", "Chapter on save", "Close a chapter when a watched save settles on a new body.", "experiment",
             "chapter_on_save", Apply::Restart);
    add_bool("exp_hit_rate", "Hit rate", "Show the true hit for the last displayed rate.", "experiment", "hit_rate", Apply::Restart);
    add_bool("exp_console", "Debug console", "The console key (default F7) opens a command console. Esc closes it.", "experiment",
             "console", Apply::Restart);
    add_bool("exp_cheats", "Console peek and poke", "Arm peek and poke in the console. Poke writes guest memory.", "experiment", "cheats",
             Apply::Restart);

    add_bool("save_editor", "Save editor", "The save-editor key (default F6) opens the in-game editor for Auto.", "fefw", "save_editor",
             Apply::Restart);
    add_bool("save_editor_also_route", "Save editor writes Route slots", "Also write matching Route slots. Chapter and Part stay untouched.",
             "fefw", "save_editor_also_route", Apply::Restart);
    add_value("save_quick_slots", "Save quick slots", "Quick snapshot slots in the save editor. The menu writes 2.", "fefw",
              "save_quick_slots", "0", "2", Apply::Restart);

    add_bool("shader_boot_warm", "Compile recorded pipelines at startup",
             "On a cold pipeline cache, including a new GPU, build pipelines from pipeline_keys.bin and shader_order.txt before the first frame, with progress in the window title.",
             "nvn", "shader_boot_warm", Apply::Restart);
    add_bool("shader_compile_progress", "Show shader compile progress",
             "A note at the bottom of the screen while background shader compiles are queued.", "nvn", "shader_compile_progress",
             Apply::Restart);
    add_bool("shader_skip_loading", "Skip draws until pipelines are ready",
             "During loading, skip a draw whose pipeline is still compiling instead of waiting on the render thread. A skipped loading draw can leave a hole.",
             "nvn", "shader_skip_loading", Apply::Restart);
}

}  // namespace nxrt::games::fefw
