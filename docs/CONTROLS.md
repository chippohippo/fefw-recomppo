# Controls

## Keyboard and controller

Any controller works, and so does the keyboard, with no setup. A Switch 2 Pro Controller works on its USB cable, with HD Rumble and no
driver to install, but not over Bluetooth. Only one program at a time can have it: when Steam is running it takes the pad, and the game
says so for a few seconds at the top of the screen. Close Steam, then start the game again. The button prompts in the game follow the
one you used last: press a key and they show keys, touch the controller and they show its buttons. The keyboard drives the Switch
buttons the game knows:

| Keys | Switch | |
|---|---|---|
| W A S D | Left stick | Move |
| Arrow keys, I J K L | Right stick | Camera |
| Enter, Space | A | Confirm |
| Esc, Backspace | B | Back |
| R | X | |
| F | Y | |
| Q / E | L / R | E: dash in town |
| Z / C | ZL / ZR | C: map in town |
| Tab | + | Menu |
| M | - | |
| 1 2 3 4, or numpad 8 2 4 6 | D-pad up, down, left, right | |
| V / B | Left / right stick click | |

The movement keys push the stick all the way. **F1** (settings), **F2** (frame rate counter), **F9** (mod menu) and **Alt+Enter**
(full screen) are the runtime's own keys. Optional features add more, each configurable: **F4** battle skip, **F5** turbo, **F6** save
editor, **F7** experiment console, **F8** undo the battle-map cursor. **F3** stays unbound. **Insert** undoes the last confirmed unit action when `[rewind] undo_move` is on; **Home** rewinds the player phase when `[rewind] rewind_turn` is on. **F10**, **F11** and **F12** are prompt style,
fullscreen and screenshot when `[pc] shortcuts` is on. **F1 > Controls** lists the keys as they are now. To leave the game cleanly, use **Quit game** at the
bottom of the F1 menu (click it twice) or close the window (**Alt+F4**): both save the settings and end the game normally.

To change a key, close the game and edit `[bindings.all]` in `controls.ini` in the run folder (the game creates it on its first
start). Each line is `key = action`:

```
[bindings.all]
W = move_forward
Return = btn_a
G = btn_x
X = none
```

Left side: a key name (`Return`, `Space`, `Left Shift`, `Up`, `Keypad 8` ...). Right side: `move_*`, `look_*`, `dpad_*`, `btn_a`,
`btn_b`, `btn_x`, `btn_y`, `btn_l`, `btn_r`, `btn_zl`, `btn_zr`, `btn_plus`, `btn_minus`, `btn_lstick`, `btn_rstick`, or `none` to
switch a key off. An older `controls.ini` gets the keys above added at the next start (only keys you have not bound yourself; the
old file is kept as `controls.ini.bak`). To go back to the default keys, delete the `[bindings.*]` sections. Controller options (stick dead zones,
button mapping, prompts) are under **Settings** and **F1 > Controls**.

## Mouse

The game has its own mouse controls, made for the Switch 2's Joy-Con 2 used as a mouse, and the PC mouse drives them. Move the mouse
or click and the game switches to its mouse controls (its prompts show mouse buttons); press a key or touch the controller and it
switches straight back. Whichever you used last is in control.

- **Bases, dungeons:** the mouse turns the camera, left click talks, opens and attacks, right click cancels or opens the menu, the
  wheel zooms the camera while standing still. Walk with WASD or the stick.
- **Battle maps:** the mouse moves the map cursor (faster when you move it faster), left click selects and confirms, right click
  cancels.
- **Menus:** moving the mouse up or down moves the selection, left click confirms, right click goes back.

While the game is in its mouse controls the Windows pointer is hidden and kept in the window (it comes back where the game's pointer
was). A key, the controller, **Alt+Tab** or **F1** frees it. The game's own **System > Mouse Controls** page shows every button, and
its **System > Settings** set the speeds: the rows marked (Mouse) on the General, Battle and Bases/Dungeons tabs (camera
sensitivity, map cursor speed, menu cursor speed), and **Method for Switching to Mouse**, which should stay automatic. Leave the
game's angle calibration alone (a desk mouse needs none; **Reset Calibration** undoes it). **F1 > Controls > Mouse** has the PC side:
mouse controls automatic, always or off, and the mouse speed before the game's own (`[mouse] jc2_speed` in `controls.ini`).

### PC mouse style

**F1 > Controls > Mouse > Mouse style** (`[fefw] mouse_style`) picks how the mouse works once the game is in its mouse controls. The
default, **PC mouse**, uses the Windows pointer:

- **Pointer:** the Windows pointer stays visible (a small sword over the game, `[fefw] cursor`) and the mouse is not captured.
- **Menus:** the entry under the pointer is selected (in shop and support lists, anywhere on its row) and a left click picks it. The
  wheel steps the selection one entry a notch. Turning the wheel over the other list of a two-list screen (a shop's items beside its
  characters) switches to that list, as **Y** (keyboard **F**) does. Right click goes back.
- **Back / Forward side buttons:** in menus they are the game's **L / R** (keyboard **Q / E**), which switch the character tab. On
  the combat forecast they change the weapon or combat art (the wheel picks the row), in a dungeon fight they switch the character,
  and in the Adventurer's Journal they turn its tabs (the right stick there), on every tab.
- **Battle and world maps:** the map cursor goes to the cell or place under the pointer. On the world map a middle click (the wheel
  pressed) pins or unpins the place; right click is the game's own.
- **Bases and dungeons:** the mouse turns the camera directly, at the speed and inversion set in **F1 > Controls > Mouse**.

**The game's Joy-Con 2 mouse** leaves all of this to the game: the mouse's motion works like a stick, as described above. The single
switches behind the PC style are listed in [runtime/docs/CONFIG.md](../runtime/docs/CONFIG.md) (`map_pointer`, `menu_pointer`,
`menu_right_back`, `menu_side_tabs`, `menu_list_button`, `forecast_mouse`, `map_middle_pin`, `mouse_look`).

On battle maps, hold **Y** (keyboard **F**) to move the cursor faster with the stick or keys.

## Optional PC features

F1 > Controls > PC lists switches that stay off until you turn them on. They are saved in `fefw.ini` under `[pc]` (see
[runtime/docs/CONFIG.md](../runtime/docs/CONFIG.md)).

- **Change keys in this menu** (`rebind`): the keyboard list becomes buttons. Click one, press the new key, mouse button or
  wheel. Escape cancels. The same input in another context (the map, a menu) is allowed.
- **Controller connect and disconnect** (`pad_hotplug`): a note when a controller is plugged in or drops out. A loose cable
  that returns within a second and a half stays quiet. The controller you use is remembered, and its button prompts come
  back with it. **Pause when the last controller drops** waits until you press a key or connect one.
- **Keyboard shortcuts** (`shortcuts`): F12 saves a screenshot under `screenshots`, F11 switches fullscreen, F10 cycles the
  button-prompt style (Switch, Xbox, PlayStation, keyboard, auto), Ctrl+M mutes, Ctrl+Up and Ctrl+Down change the volume.
- **Slow walk** (`slow_walk`): hold Ctrl and the keyboard moves at less than full tilt.
- **Numeric keypad mouse** (`mouse_keys`): 8, 2, 4 and 6 move the Windows pointer (so the map cursor and menus follow it
  when the PC mouse style is on), 5 clicks, 0 right-clicks. Those keys no longer reach the game.
- **Window**: remember where the windowed game sat (`remember_window`), hold Alt and drag a borderless window
  (`borderless_drag`), keep the window above others (`always_on_top`), and require a second close within two seconds to
  quit (`confirm_quit`).
- **Hide a still pointer** (`cursor_idle_s`) and **on-screen input** (`input_overlay`).
- **Discord Rich Presence** (`discord`): tells a running Discord whether you are in a menu, on the map or in the field.
  It needs an application id from the Discord developer portal in `discord_client_id`. Nothing is sent until both are set.
