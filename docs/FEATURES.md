# Optional features and mod profiles

The mod menu and the feature registry live in `runtime/include/nxrt/features.h`. Another stream registers a feature with one call. The menu lists it, the ini stores it, and the feature stays off until a player turns it on.

Press **F9** in game (`[mods] menu_key`) to open the menu. **F1** is still the settings menu. **Esc** or the same key closes the mod menu. While it is open the game gets no input, the same way as F1.

## Register a feature

Call `nxrt::features::add` from a function that already runs. The game's `install` (`GamePlay::install`, `fefw_game.cpp` `install_all`) and a code mod's `nxmod_init` both run before `apply_startup()`, which is the end of `play::start`. A static constructor in a static library is not enough: the linker drops a file that nothing calls.

```cpp
#include "nxrt/features.h"

void set_fast_supports(bool on, void*) {
    // `on` is the whole state, including false at startup. Off has to be cheap.
}

void register_features() {
    nxrt::features::add({
        .id = "fast_supports",
        .name = "Faster supports",
        .description = "Each support rank needs half the support points.",
        .on_change = &set_fast_supports,
        .apply = nxrt::features::Apply::Live,
    });
}
```

| Field | Meaning |
| --- | --- |
| `id` | Stable name, `[a-z0-9_]`, used by `enabled()` and the menu. At most 64 characters. |
| `name` | Label in the menu. |
| `description` | One line under the label. |
| `section` | Ini section. Omitted means `features`. |
| `key` | Ini key. Omitted means `id`. |
| `apply` | `Live`: `on_change` runs at startup and whenever the value changes. `Restart` (the default): the menu saves the key, and the feature reads `enabled()` the next time it sets itself up. |
| `off_value` / `on_value` | Optional. When set, the menu writes these strings instead of `false` / `true`, and any other value that is not `off_value` counts as on. Use this for keys such as `battle_skip = instant` or `speed = 3`. |
| `on_change` | Optional. Ignored for `Restart`. The function and the `user` pointer stay valid for the process. It runs on the thread that toggled the feature (the presenting thread, from the menu) or on the thread that called `apply_startup`. |

The default is off. There is no way to register a feature that starts on. The value is read like every other key: environment variable `NXRT_<SECTION>_<KEY>`, then the ini (`fefw.ini` for this game), then off. `set_enabled` writes the ini when a file is in use.

```cpp
if (nxrt::features::enabled("fast_supports")) {
    // Restart features do the work here, at the moment they set themselves up.
}
```

A `Live` feature should do the work in `on_change` and not also branch on `enabled()`, or the startup call and the branch both run. `on_change(false)` runs at startup even when the player has never turned the feature on.

Do not use section `mods` with the keys `menu_key`, `profile`, `profiles` or `data`. Those belong to the menu. `add` refuses them, and it refuses a second feature with the same id or the same section and key.

A feature registered after `apply_startup` (a frame hook, a DLL loaded later) still appears in the menu. A `Live` one gets `on_change` immediately from `add`.

## Mod profiles

`[mods] profile` chooses which mods are loaded. By default the RomFS image is built once, so a profile change applies the next time the game starts. Turn on **Live mod reload** (`[mods] live_reload`) to rebuild the image while the game is running when every file keeps the same path and size. Turn on **Drag to reorder mods** (`[mods] drag_reorder`) to drag a profile row; later rows still win when two mods replace the same file.

A live reload cannot replace a file the game already loaded into memory, a texture already on the GPU, a code-mod DLL, or an ExeFS patch. Those still need a restart. A change that adds a file or changes a file's size also needs a restart: the running mount keeps the old image.

| Value | What loads |
| --- | --- |
| `all` (the default), empty, or `*` | Every installed mod, as before. Loose data folders are not loaded. |
| `none` | No RomFS mods and no code-mod DLLs. |
| any other name | The file `<mods>/profiles/<name>.txt`, or `[mods] profiles` when that is set. |

A missing or unreadable profile loads nothing and writes a warning. A folder whose name starts with `-` or `_` is still off, because it is never installed.

Profile file, one mod per line. A `#` at the start of a `romfs` or `data` line turns that line off. Later lines win when two mods replace the same file. `mod` means the same thing as `romfs`.

```
# Profile "second-run"
romfs GameplayMods
romfs VisualMods
# romfs Experimental
data extra
```

- `romfs <name>` is a mod folder under `[fs] mods`. The name is the path `installed_mods()` reports (`pack/Gamma`) or, when the line has no slash, the last segment (`Gamma`). The mod's RomFS overlay is mounted and its `exefs/*.dll` is loaded. ExeFS patches are still applied by Set up, not at startup.
- `data <folder>` is a directory of loose files whose paths match the game's RomFS (`GameData/Person.bin`). A bare name is looked up in `[mods] data` (default `<mods>/data`). A relative or absolute path is used when that directory exists.

Creating a profile from the menu writes a file that lists every mod installed at that moment and no data folder, then selects it. Ticking a row rewrites that file. Both are saved immediately. With live reload off they take effect on the next launch. With live reload on, a layout-safe change is applied at once.

`[mods] menu_key` is the hotkey (an SDL scancode name, default `F9`, or `none` to disable it). It will not share F1. F2 is the frame-rate counter and is handled before this key, so leave F2 alone too.

## Keys

| Section | Key | Default | Meaning |
| --- | --- | --- | --- |
| `mods` | `menu_key` | `F9` | Hotkey for the mod menu. `none` disables it. |
| `mods` | `profile` | `all` | `all`, `none`, or a profile name. |
| `mods` | `profiles` | `<mods>/profiles` | Folder of `<name>.txt` profiles. |
| `mods` | `data` | `<mods>/data` | Folder whose subdirectories are loose data mods. |
| `mods` | `drag_reorder` | off | Drag profile rows to change load order. |
| `mods` | `live_reload` | off | Reload RomFS and data mods without a restart when the layout is unchanged. |
| `diag` | `device_recover` | off | After a Vulkan device loss, recreate the device or copy saves and exit cleanly. |
| `features` | *(the feature's key)* | off | One boolean per `add()`. |

## Tests

`runtime/tests/test_features.cpp` (group `features`) covers registration, the default of off, ini and environment overrides, live callbacks, and profile loading. Run it with `nxrt_tests.exe features`.

`runtime/tests/test_mod_reload.cpp` (group `mod_reload`) covers live reload, the layout check, and profile reorder. `runtime/tests/test_device_recover.cpp` (group `device_recover`) covers the recovery toggle, the emergency save backup, and the exit message.

The menu itself needs a Windows build and a game window: press F9, tick a feature, and confirm the key landed in `fefw.ini`. A `Live` feature's callback runs without a restart. A profile change shows up in the next launch's log as `mod profile '...'` and one `RomFS from` or `data from` line per mount.

## Default hotkeys

Every one of these is configurable. F3 is left unbound so a player can assign it.

| Key | Default action | Config |
| --- | --- | --- |
| F1 | Settings menu | `[gfx] overlay_key` |
| F2 | Frame-rate counter | `[fps] key` in `controls.ini` |
| F3 | Unbound | |
| F4 | Hold for battle / cutscene skip | `[qol] skip_key` |
| F5 | Hold for turbo | `[qol] turbo_key` |
| F6 | Save editor | `[fefw] save_editor_key` |
| F7 | Experiment console | `[experiment] console_key` |
| F8 | Undo battle-map cursor | `[qol] undo_cursor_key` |
| F9 | Mod menu | `[mods] menu_key` |
| F10 | Cycle button-prompt style, when `[pc] shortcuts` is on | |
| F11 | Fullscreen, when `[pc] shortcuts` is on | |
| F12 | Screenshot, when `[pc] shortcuts` is on | |
| Alt+Enter | Full screen | |
