# Part A: settings, menu, host layer, launcher, CI and scripts

Facts, design, what is verified and what is open for part A (`docs/architecture.md`, "Ownership").

## Where it came from

Carried over from RidgeRacer7--QilinRecomp and renamed (`ridgeracer7` to `tokyobus`, `RR7_*` to `TOKYOBUS_*`,
`ridgeracer7.ini` to `tokyobus.ini`): `host/`, `tokyobus/src/{settings,menu,pause,texture_packs,fault,trace,host_profile}.*`
and their tests, the player kit and CI. The PS3-only parts were removed (the RSX, `dev_hdd0`, the PS3's fonts, RPCS3,
FFmpeg's ATRAC3plus and films, DLC, the console's language). The launcher (`tools/player-kit/launcher/`) is Toy
Commander's master copy, unchanged (its version is in `LAUNCHER_VERSION`).

## The settings file (`tokyobus.ini`)

In the per-user folder `qilin/<game>` (`%LOCALAPPDATA%`, `$XDG_DATA_HOME` or `~/.local/share`,
`~/Library/Application Support`), where `<game>` is `tokyobus1` or `tokyobus2` (`qilin::host::set_app_name`; default
`tokyobus`). `TOKYOBUS_SAVE_DIR` overrides the folder, then the launcher's `QILIN_SAVE_DIR`, then on Windows a kit's
`data_folder` (the order every port sharing `host/` reads: `docs/shared-code.md`). One instance per folder:
`main` takes `qilin::host::lock_user_folder` (`tokyobus.lock`) before it writes anything there (the log first); a second
copy on the same folder waits five seconds (a restart's new copy waits for the old one to end), then says "already
running with this data folder" on stderr and in a message box (none with `TOKYOBUS_HEADLESS`) and exits with 3. A bad line is reported and left at its default; the rest is kept (`parse_settings_keeping_going`).
Each good start keeps the file as it was in `tokyobus.ini.last`; a file with nothing in it, with zeros, or cut short (a power cut
as it was written), is replaced by that one and kept as `tokyobus.ini.damaged`.

| Section | Keys (default) |
|---|---|
| `[display]` | `preset` (original; low-end; desktop sets render 3x, anisotropy 16, SMAA), `fullscreen`, `monitor`, `window_width`, `window_height` (0: the program's own), `window_x`, `window_y` (center), `window_maximized` (written as the window was left), `menu_size` (100: the menu's and the overlays' size, 60 to 200 percent), `pause_unfocused` (false), `pause_asleep` (true), `scaling`, `smooth`, `look`, `scanlines`, `mask`, `render_resolution` (1; 1-4 or `window`), `aspect_ratio` (4:3; 16:9, 16:10, 21:9, 32:9, auto), `hud` (middle; edges, stretched), `hud_placement` (original; custom with `hud_inset_x`, `hud_inset_y` 0-25), `anisotropy` (1), `texture_packs` (true: replacements from `textures/load`) and `dump_textures` (false: each texture drawn saved once to `textures/dump`), both applied at once through `render_changed`, with the menu's Reload through `Hooks::reload_texture_packs`, `smaa`, `fsr`, `sharpness` (80), `brightness`, `contrast` (100; 50-150), `gamma` (100; 50-200), `saturation` (100; 0-200), `colour_aid` (off; red, green, blue: the colour the eye sees weakly), `colour_aid_strength` (100), `gpu` |
| `[performance]` | `frame_rate` (original: the console's 59.94 Hz; display: the vertical blanks paced by a display near 60 Hz or a multiple, the console's pace kept on any other), `game_frame_rate` (original; 60: tbg2 only, docs/machine.md "Frame rate"), `vsync`, `low_latency`, `match_refresh`, `variable_refresh`, `performance_overlay`, `ease_off` (false; true: a phone or tablet that is hot or saves its battery keeps the console's own pace, without SMAA and FSR, meanwhile) |
| `[controls]` | `rumble` (true), `rumble_strength` (100), `pause_on_disconnect` (false), `stick_deadzone` (15), `trigger_deadzone` (6 percent of the pull, 0-50), `steering_reach` (100: the left stick's travel for the whole lock, 20-100), `steering_gentle` (0: a straight line, 100: gentlest near the middle), `key_steering` (0: at once; milliseconds from the middle to full lock), `key_pedals` (0: at once; milliseconds a key or button takes to floor a pedal), `key_pedals_most` (100: how far it presses it, 30-100), `trigger_gentle` (0; 100: light pulls much lighter), `tilt_steering` (false), `tilt_full` (30 degrees for the whole lock, 10-60), `touch_controls` (auto), `touch_size` (100), `touch_opacity` (60), `touch_left_handed` (false), `touch_places` (default; or each moved control with how far in and up, in thousandths of the screen: `gas -20 35, pad 0 10`), `touch_feel` (false: a tick of the phone's motor at each press), `phone_rumble` (false: the rumble on the phone's own motor while no controller is connected), `mute` and `screenshot` (the program's own controls; nothing by default), and one line per DualShock 2 control: a list of `pad:<button>` (the right stick's four ways are `RStickUp`, `RStickDown`, `RStickLeft`, `RStickRight`), `key:<name>`, `mouse` (the keys SDL names `,` and `#` written `key:Comma` and `key:Hash`, the keypad's `key:Keypad Comma` and `key:Keypad Hash`) |
| `[sound]` | `volume` (100), `stereo` (true), `balance` (0; -100 left alone to 100 right alone), `night_mode` (false), `muted` (false: silent, the volume kept), `mute_unfocused`, `device` |
| `[console]` | `time_zone` (540 minutes: Japan, the console's) |
| `[wheel]` | the steering wheel (its axes and buttons, pedals, force feedback, `tbg2_mode` lgdev or pad): every key in `docs/wheels.md`, "Settings" |

Reserved keys (not bindable): Escape, F1 (menu), F3 (frame times), F9, F11 (full screen). F12 takes a screenshot unless it is bound.

## The DualShock 2 (`settings.hpp`)

- `Ps2Button`: the 16-bit button word's bits as the pad reports them: Select 0, L3 1, R3 2, Start 3, Up 4, Right 5,
  Down 6, Left 7, L2 8, R2 9, L1 10, R1 11, Triangle 12, Circle 13, Cross 14, Square 15. On the wire the word is
  active-low; `PadState::buttons` is active-high (part G inverts it when it builds the reply).
- `Ps2Pressure`: the twelve pressure bytes in the reply's order: Right, Left, Up, Down, Triangle, Circle, Cross,
  Square, L1, R1, L2, R2 (0-255). A key or button gives 255; a trigger the rest of its
  pull past `trigger_deadzone`, from 1 up. `KeyTravel` (`compose`'s last argument) lets a key press a pedal as a foot
  does and turn the steering over a time.
- The default bindings follow the game (`set_settings_game`, before the file is read): the pedals on the triggers, so
  their pull is the pressure. tbg1's accelerator and brake are R2 and L2 (or R1 and L1: it takes the larger pressure),
  so LT and RT are L2 and R2; tbg2's are R1 and L1, so LT and RT are L1 and R1 and the bumpers L2 and R2
  (docs/wheels.md, "The games' controls"). A tbg2 file still holding the earlier shoulders (L1 LB, R1 RB, L2 LT, R2 RT, keys Q W
  1 2) takes the new ones; any other choice is kept.
- `PadState{buttons, right_x, right_y, left_x, left_y, pressure[12]}`: sticks 0-255, 128 centre, after the dead zone.
- `rumble_strengths(s, small, large, low, high)`: the small motor (on/off) and the large one (0-255) to the host's
  low/high-frequency strengths, with `rumble` and `rumble_strength` applied; `Display::rumble(low, high)` sends them.

## The renderer's view: `RenderSettings`

`render_settings_of(settings, screen_aspect)` gives the renderer (part F) everything it needs and nothing else:
`scale` (1-4, 0 = as the window holds), `widescreen` (the picture's width over 4:3's), `aspect`, `hud` and the insets
(fractions), `anisotropy`, `texture_packs`, `dump_textures`. It has `operator==`, so the game compares it after the menu
changes something and tells the renderer only then (`Menu::Hooks::render_changed`). Every field of it applies while
the game runs: tbg1's `render_changed` sets the GPU renderer's scale and widescreen, the HUD placement
(`RendererOptions::hud`, insets) and the 3D projection (`Widescreen`) together; the screen effects (SMAA, FSR, the
CRT look) are the display's and apply from the next picture. Checked in the window with `TOKYOBUS_MENU` (docs/machine.md).

## The menu (`menu.*`)

`Menu(Display&, Settings&, folder, std::mutex& queue, title, Hooks)`: Dear ImGui drawn as the display's overlay, with
no knowledge of the renderer. `Hooks{render_changed(RenderSettings), reload_texture_packs(), capture_info()}` are the
game's (part I). Pages: Picture, Performance, Play, Wheel (controllers and bindings, rumble, dead zone, sound, save recovery, the time
zone, About). `Menu::script(action)` runs a menu action by name for the scripted runs (`TOKYOBUS_MENU`):
`open`, `close`, `page=<name>`, `set=<section>.<key>=<value>`, `capture`, `restore=<n>` (the n'th newest copy of the
memory card asked for, as "Restore and restart" asks, without the restart). Opening it pauses the game through `pause.*`: the hold points `vertical_blank` (the game's frames stop) and
`sound` (the mixer goes silent); `frames_held()` is true while the vertical blank is held. Captures (a problem report)
name the settings and log files `tokyobus.ini` and `tokyobus.log`.

## The saves' history (`save_history.*`)

As Toy Commander's and 18 Wheeler's, for a memory card that is a folder tree (`memcards/card0` in the data folder,
docs/iop.md; a file being written goes to a pending copy that replaces it whole at the game's close or flush). Before the card's first change in a run (`MemoryCards::set_before_change`), the whole folder
is copied, each file flushed to the disk, into `save-backups/card0/<microseconds>-<sequence>/` (through a `.tmp` name,
renamed when complete; a copy cut short is removed at the next); an empty or missing card isn't copied. The five newest
are kept, and the last of each of the seven days before (`kSaveBackupDays`). The Play page's "Save recovery" lists them ("Refresh previous saves"); "Restore and restart" saves the
settings, writes `restore-save.txt` (one line, `card0/<name>`) and starts the game again with its command line. At the
next start, before the card is read, the copy is staged beside the card, the present card is copied into the history
(so the restore can be undone; staged first, as keeping it may remove the oldest copy, which may be the one asked
for), and the card is swapped for it (`card0.old` aside, then removed; a swap cut short by a crash is put right at the
next start). A copy is only taken from `save-backups/card0/` by its name, reached through no link, holding only
folders and files and no more than 8 MiB; anything else, a request that isn't one line or over 1024 bytes, is refused
and the request kept (said in the log). Checked by `tokyobus_save_history_test`.

## Diagnostics

- `fault.*`: `report_faults(FaultContext)` installs the crash handler; `FaultContext` gives the guest memory's base and
  size, the lifted function table (to name the function a fault is in), a resolver for guarded pages and a thread
  describer. `TOKYOBUS_DUMP` writes a dump. A report ends the program only once the saves and settings being written
  are done, or after two seconds (`settle_writes`).
- `trace.*`: the recorder for `TOKYOBUS_TRACE=<vertical blanks>` (enter/leave, threads, waits, vertical blanks, DMA
  and frames to a `TBGTRACE` file, `trace.bin`, written at the last blank asked for or at the run's end;
  docs/machine.md).
- `host_profile.*`: `TOKYOBUS_PROFILE` samples host threads and reports the busiest places
  (`TOKYOBUS_PROFILE_LINES`).
- `texture_packs.*`: `pack_key(bytes_hash, psm, clut_hash)` names a GS texture by its contents, its pixel format and
  its palette. Bounded as 18 Wheeler's and Toy Commander's: at most three replacements being read at once (one asked
  for beyond that is asked again the next time its texture is drawn), the ones read kept within 256 MiB with the least
  recently drawn let go first (read again if drawn again), and a replacement no larger than
  `pack_max_dimension(maxImageDimension2D)` (4096, or the device's limit if smaller) on a side, which `load_png` is
  given (`TexturePacks::set_device_limit`: the renderer's to call with its device's limit; a larger file stops the game
  naming it). `tokyobus_texture_cache_test`.

## Verified

- Builds warning-free with MSVC 2022 and `QILIN_WERROR=ON`; part A's sources checked with Clang (zig) for
  `x86_64-linux-gnu` and `aarch64-macos` with `-Wall -Wextra -Wpedantic -Wshadow -Werror`.
- ctest (build-a, MSVC Release): the settings tests (parsing, writing and reading back, presets, bindings, the
  DualShock 2 mapping, `render_settings_of`, `rumble_strengths`), the texture queue and shutdown tests, the host tests
  (paths, folder lock, cache file, layout, frame times, analog, capture, audio out, Vulkan, pads) and the PowerShell
  syntax test pass. The launcher's own tests pass except `qilin_launcher_build_test`, which needs `qilin identify`
  (part B).
- Workflows parse as YAML; the scripts are ASCII.

- tbg1 in the window, 2026-12-10 (build-game2, MSVC Release): a second copy on the same data folder stops with exit 3
  and the "already running" message, the first copy's log untouched; the first save of a run on a card that had one
  copied it into `save-backups/card0/` (the copy equal to the card, file times kept) before the game made its new file;
  `TOKYOBUS_MENU=4:restore=0` wrote the request and the next start restored that copy, the card it replaced kept as
  the newest copy. `tools/check/run_smoke.ps1` Title, Practice, Wheel and Save (twice on one data folder) pass.

## Open

- "Restore and restart"'s restart (`restart_program`, then the new copy waiting on the folder's lock) is the sister
  projects' code and hasn't been clicked through here (the scripted `restore=<n>` stops short of it).
- `TexturePacks` isn't used by the GPU renderer yet; when it is, the renderer gives it its device's
  `maxImageDimension2D` (`set_device_limit`).
- The default key bindings are RR7's layout mapped to the DualShock 2; to be tried in the games.
