# Tokyo Bus Guide QilinRecomp

A static recompilation of **Tokyo Bus Guide** and **Tokyo Bus Guide 2** (PlayStation 2, Japan) to native code for
Windows, Linux and macOS, on x86-64 and ARM64. The games' own program is translated to C++ at build time and compiled
for your computer, and the PS2's graphics are drawn with Vulkan 1.3. There is no emulator, interpreter or JIT at run
time, for any of the PS2's processors.

| Game | Disc | Version | Boot file |
|---|---|---|---|
| Tokyo Bus Guide: Kyou kara Kimi mo Untenshu (SuperLite 2000 Vol. 5) | SLPM-65032 | 1.04 | `SLPM_650.32` |
| Tokyo Bus Guide 2 (SuperLite 2000 Vol. 41) | SLPM-65982 | 1.02 | `SLPM_659.82` |

## Your disc

**Expanded disc support.** Reissues can use either Japanese build in the table when the disc's boot executable has the matching SHA-256, even if the disc ID or boot filename differs. The launcher also reads a single raw 2352-byte Mode 1 or Mode 2 Form 1 data track from a standalone BIN or its CUE sheet.

**Supported releases** (the Japanese discs; the recompiler's known games, `recomp/src/identify.cpp`):

| Release | Disc | Version | Program checked: SHA-256 |
|---|---|---|---|
| Tokyo Bus Guide (Japan) | `SLPM-65032` | 1.04 | `SLPM_650.32`: `28e9a95f45bc670f176e73215541ed2b8ab12088c32fd12145d285aa588e6cba` |
| Tokyo Bus Guide 2 (Japan) | `SLPM-65982` | 1.02 | `SLPM_659.82`: `0d4640f3131ad1b778d944bd11bd68bfc9371d195a786363691498f3ef61c834` |

**Files:** select an `.iso` of your own disc (2048-byte sectors) or a raw 2352-byte `.bin` with one ISO 9660
data track in Mode 1 or Mode 2 Form 1, starting at the first sector. You can also select its `.cue` if it names one binary track. The reader starts at the track's `INDEX 01` and skips any stored pregap. Keep the sheet and data file together.
Images trimmed beyond the disc's padding are refused as incomplete. The game reads your image where it is. No PS2
BIOS, emulator or keys are needed, and nothing is uploaded. No game data is included in the repository or downloads.

**Make one from your own console:** copy the disc with any disc-copying program on a computer with a DVD drive (on
Windows, ImgBurn's "Create image file from disc"; on Linux, `dd` from the drive), as the download's `README.txt` says.

**Check your dump:** the launcher checks it as soon as you choose it, or run `qilin identify <disc.iso> --json` (exit 0
the right disc, 3 another disc or version, 2 unusable). It reads `SYSTEM.CNF` to find the program and compares the
program's SHA-256 with the table. The right disc: "This is Tokyo Bus Guide (Japan), SLPM-65032 version 1.04: the right
disc." (or "This is Tokyo Bus Guide 2 (Japan), SLPM-65982 version 1.02: the right disc."). Another disc or version:
"This is another PlayStation 2 game, …" or "This is Tokyo Bus Guide (Japan), …, but not the version this port is made
for…", each followed by what this download is for. An incomplete copy is said to be one first, whatever version it is.

**Other versions:** another version of either disc (the right program, `SLPM_650.32` or `SLPM_659.82`, with another
SHA-256) is refused (exit 3) with a message that says the game can't play it yet, gives the program's SHA-256 and asks
you to report it at [the project's issues](https://github.com/Qilin1066/TokyoBusGuide--QilinRecomp/issues), so that it
can be added; `SYSTEM.CNF`'s and the program's SHA-256 also go to standard error. The game is made from one program,
its size and its addresses (`tokyobus/src/main.cpp`, `frame_rate.cpp`), so it can't start another one yet. The
recompiler can already be tried on such a disc (`"Play Tokyo Bus Guide.bat" -ChooseDisc -Unchecked`, or
`qilin lift <iso> --out <gen> --unchecked` and `qilin vu <iso> --out <gen> --unchecked`): it finds tbg2's frame-rate
functions by their shape and stops at the first thing it can't handle, naming the disc, its version and its hashes,
and the game built from it stops at start with "not the version this program was made from". Either message is worth
an issue.

## Status: bring-up

**Tokyo Bus Guide (tbg1, SLPM-65032) plays** in the window on the GPU renderer: from the boot through the menus to
driving a practice course, at 60 frames a second presented with the game's own 30 a second while driving (on a
GTX 1080 Ti, at 1x, 2x and 4x), with its music and sounds, the F1 menu, and widescreen (the streets seen wider, the
HUD kept in shape). **Tokyo Bus Guide 2 (tbg2, 1.02)** boots to its title, goes through its menus to driving a
course (the first stop's boarding and the street), with its menu music and sounds and the F1 menu, at its own 30 game
frames a second on the street (docs/machine.md, "tbg2"), and widescreen (its mirror and boarding panels kept in
their frames); its memory card saves and wheels are experimental. What exists:

- the scaffold, the host layer (window, Vulkan, sound output, controllers), the settings file and the F1 settings menu,
  the players' launcher and downloads, and CI;
- the recompiler's parts being written: reading the disc and its ELF, the R5900 (EE) decoder and lifter, the VU
  microcode translator;
- the runtime's parts being written: the EE's semantics, the machine (kernel, DMA, VIF, timers), the GS renderer, the
  IOP services (disc, pad, memory card) and the SPU2.

In F1, tick **Original** in Picture to preview the console's picture. Untick it to restore your display settings.

`docs/architecture.md` is the design and the work split; `docs/roadmap-and-design-targets.md` the roadmap;
`CHANGELOG.md` what has changed.

## Android

Each release also has `TokyoBusGuide--QilinRecomp-X.Y.Z-android.apk`, one app for both games, as the desktop download
is, for a 64-bit ARM phone or tablet with Android 13 or later and a Vulkan 1.3 driver. The app builds the game on the
device itself from your disc's `.iso`; no PC is needed. You can build the game before you choose a GPU driver; Vulkan
1.3 is checked when you start it.

1. Download the APK on the device and open it (allow your browser or file manager to install apps when Android asks).
   If you installed an earlier preview APK, uninstall it first: the release APKs are signed with the project's own key,
   the same for every release, so later updates install over them.
2. Open the app and choose your disc's `.iso` (it's copied into the app, which tells which game it is), tap **Build
   Tokyo Bus Guide** (or **Build Tokyo Bus Guide 2**; it takes a while), then **Play Tokyo Bus Guide**. Play by touch
   (touch the screen for the pedals, the steering and the buttons) or with a game controller. If you have both discs,
   choose the other `.iso` too: each game keeps its own build and saves. A copy or build goes on if you switch to
   another app (a notification shows it while it runs; the screen stays on while the app is open). The copy needs as
   much free storage as the `.iso`, and the build more room besides. The build compiles as many files at once as the
   device's cores and free memory allow. **Stop** ends a copy or a build under way and removes what it made so far.
   Allow the app's notifications when Android asks, to see the work's progress while you use another app; the device
   stays awake for it with the screen off.
3. If something goes wrong, **Save troubleshooting log** saves the games' logs and settings, the last build's log and
   the driver check's in one file, for a problem report.
4. **Remove a game from this device** takes a game's disc copy and build off the device to free its storage (several
   gigabytes); its saves are kept, and adding the disc again plays on from them.
4. **Back up saves** writes both games' memory cards to a zip file you keep, and **Restore saves** puts one back (from a
   backup, or a zip of a PC's `memcards/card0`); the card that was there is kept until the next restore. The phone's Back
   button opens and closes the settings menu in a game.

**Optional Turnip driver for Adreno:** open **GPU driver** in the app and choose **Choose Turnip ZIP**. Bring an ARM64
Turnip pack for your device from a source you trust, with its `meta.json` and libraries together at the ZIP's root or in
one folder. The app checks the archive, makes a Vulkan 1.3 device with the driver and gives it a small piece of work
before it is chosen. If a start ends before its first picture, a later start goes back to the last driver that worked, or
to the system's. The choice is for both games; **Use system driver** undoes it from the next start.

**If you had the earlier per-game apps** (releases up to 0.2.1 had a Tokyo Bus Guide app and a Tokyo Bus Guide 2 app):
the new app installs over the Tokyo Bus Guide app and keeps its saves and its disc (tap **Build Tokyo Bus Guide** once,
as after any update). The old Tokyo Bus Guide 2 app is a separate app and isn't replaced. Android keeps each app's saves
private to it, so they can't be moved into the new app: keep the old Tokyo Bus Guide 2 app installed for as long as you
want its saves (it still plays, but gets no updates); uninstalling it deletes them. Tokyo Bus Guide 2 in the new app
starts with fresh saves.

The APK is built by `.github/workflows/android-apk.yml` (`tools/player-kit/build-android-apk.sh`, the app in
`tools/player-kit/android/`), which also runs the on-device toolchain in an Android emulator before each release.

## Building from source (Windows)

Install Visual Studio 2022 (17.10 or newer) with "Desktop development with C++". Then double-click:

- **`Play Tokyo Bus Guide.bat`**: asks for your `.iso` the first time, recompiles it (`qilin lift`, `qilin vu`), builds
  the game (`tokyobus_tbg1` or `tokyobus_tbg2`, chosen from the disc) and starts it. After that it starts the game
  played last. To set up the other game, run `"Play Tokyo Bus Guide.bat" -ChooseDisc` in a Command Prompt in the
  project folder (the `.bat` starts the script past Windows' script policy, which stops `tools\build-tokyobus.ps1`
  run on its own).
- **`Update Tokyo Bus Guide.bat`**: gets the latest code, rebuilds what changed and starts the game.
- **`Analyse game.bat`**: builds the `qilin` tool and writes what it reads from your disc to `analysis-out\`.

Everything made from your disc (`build-game\gen-*`, `analysis-out\`, the executables) stays on your computer and is
never committed.

By hand, on any system (CMake 3.28+, GCC 14 / Clang 19 / MSVC 2022 17.10 / Xcode 16):

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target qilin
build/qilin lift <disc.iso> --out gen-tbg1
build/qilin vu <disc.iso> --out gen-tbg1
cmake -S . -B build -DQILIN_GEN_DIR_TBG1=gen-tbg1
cmake --build build --config Release --target tokyobus_tbg1
build/tokyobus_tbg1 <disc.iso>
ctest --test-dir build -C Release
```

## Settings and controls

F1 (or Esc; on a controller Back and Start together) opens the settings menu: picture (render resolution, aspect
ratio including widescreen, HUD placement, anti-aliasing, FSR), frame rate, controls (DualShock 2 layout, bindings,
rumble, dead zone), a steering wheel and pedals (docs/wheels.md), sound and the console's time zone. Other keys: F3
shows or hides the frame times, F9 saves a capture of the next frames for a problem report (`captures/capture-<date>-<time>.tar` in the per-user folder below), F12 saves a screenshot (`screenshots/`, same place), F11 or Alt+Enter switches
full screen; none of these, nor Esc and F1, can be bound to the game's buttons. Settings are kept in `tokyobus.ini` in the per-user folder
`qilin/tokyobus1` or `qilin/tokyobus2` (`%LOCALAPPDATA%` on Windows, `~/.local/share` on Linux,
`~/Library/Application Support` on macOS). `docs/settings.md` lists every key.

If something doesn't work, [docs/troubleshooting.md](docs/troubleshooting.md) says what to do.

The same folder holds the rest of what the game keeps:

- `tokyobus.log`: the last run's messages, written from the start. When something goes wrong, it says what; attach it
  to a problem report. `tokyobus.old.log` is the run before it: after a crash and a new start, the one that matters.
- `memcards/card0`: the memory card, as a folder of the card's own files (back it up by copying the folder).
- `save-backups/card0`: the card as it was before each of the last five runs changed it, and as it
  was last on each of the last seven days. F1's Play page, "Save
  recovery", restores one ("Restore and restart").

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or
distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). The libraries it fetches keep their own licences (SDL3, Dear ImGui, Vulkan-Headers, volk,
FreeType, SMAA, FidelityFX FSR 1); the downloads carry them in `LICENSES/`.

Tokyo Bus Guide is a trademark of its owners. This project is not affiliated with them or with Sony Interactive
Entertainment.
