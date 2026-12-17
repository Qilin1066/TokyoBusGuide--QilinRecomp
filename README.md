# Tokyo Bus Guide QilinRecomp

A static recompilation of **Tokyo Bus Guide** and **Tokyo Bus Guide 2** (PlayStation 2, Japan) to native code for
Windows, Linux and macOS, on x86-64 and ARM64. The games' own program is translated to C++ at build time and compiled
for your computer, and the PS2's graphics are drawn with Vulkan 1.3. There is no emulator, interpreter or JIT at run
time, for any of the PS2's processors.

| Game | Disc | Version | Boot file |
|---|---|---|---|
| Tokyo Bus Guide: Kyou kara Kimi mo Untenshu (SuperLite 2000 Vol. 5) | SLPM-65032 | 1.04 | `SLPM_650.32` |
| Tokyo Bus Guide 2 (SuperLite 2000 Vol. 41) | SLPM-65982 | 1.02 | `SLPM_659.82` |

## Status: bring-up

**Tokyo Bus Guide (tbg1, SLPM-65032) plays** in the window on the GPU renderer: from the boot through the menus to
driving a practice course, at 60 frames a second presented with the game's own 30 a second while driving (on a
GTX 1080 Ti, at 1x, 2x and 4x), with its music and sounds, the F1 menu, and widescreen (the streets seen wider, the
HUD kept in shape). **Tokyo Bus Guide 2 (tbg2, 1.02)** boots to its title, goes through its menus to driving a
course (the first stop's boarding and the street), with its menu music and sounds and the F1 menu, but slowly: its
VU1 work makes the street run at about 7 game frames a second instead of 30 (docs/machine.md, "tbg2"); widescreen
stays 4:3 for it, and its memory card saves and wheels are not checked yet. What exists:

- the scaffold, the host layer (window, Vulkan, sound output, controllers), the settings file and the F1 settings menu,
  the players' launcher and downloads, and CI;
- the recompiler's parts being written: reading the disc and its ELF, the R5900 (EE) decoder and lifter, the VU
  microcode translator;
- the runtime's parts being written: the EE's semantics, the machine (kernel, DMA, VIF, timers), the GS renderer, the
  IOP services (disc, pad, memory card) and the SPU2.

In F1, tick **Original** in Picture to preview the console's picture. Untick it to restore your display settings.

`docs/architecture.md` is the design and the work split; `docs/roadmap-and-design-targets.md` the roadmap;
`CHANGELOG.md` what has changed.

## What you need

Your own disc of either game, as a disc image (`.iso`) made from it. No game data is in this repository or in its
downloads, and no PS2 BIOS is needed or used.

## Android

Each release also has `TokyoBusGuide--QilinRecomp-X.Y.Z-tokyobus1-android.apk` and `...-tokyobus2-android.apk`, one app
per game, for a 64-bit ARM phone or tablet with Android 13 or later and a Vulkan 1.3 driver. The app builds the game on
the device itself from your disc's `.iso`; no PC is needed.

1. Download the APK on the device and open it (allow your browser or file manager to install apps when Android asks).
   If you installed an earlier preview APK, uninstall it first: the release APKs are signed with the project's own key,
   the same for every release, so later updates install over them.
2. Open the app, choose your disc's `.iso` (it's copied into the app), tap **Build game** (it takes a while), then
   **Play**. Connect a game controller to play.

The APKs are built by `.github/workflows/android-apk.yml` (`tools/player-kit/build-android-apk.sh`, the app in
`tools/player-kit/android/`), which also runs the on-device toolchain in an Android emulator before each release.

## Building from source (Windows)

Install Visual Studio 2022 (17.10 or newer) with "Desktop development with C++". Then double-click:

- **`Play Tokyo Bus Guide.bat`**: asks for your `.iso` the first time, recompiles it (`qilin lift`, `qilin vu`), builds
  the game (`tokyobus_tbg1` or `tokyobus_tbg2`, chosen from the disc) and starts it. After that it starts the game
  played last. Run `tools\build-tokyobus.ps1 -ChooseDisc` to set up the other game.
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
rumble, dead zone), sound and the console's time zone. Settings are kept in `tokyobus.ini` in the per-user folder
`qilin/tokyobus1` or `qilin/tokyobus2` (`%LOCALAPPDATA%` on Windows, `~/.local/share` on Linux,
`~/Library/Application Support` on macOS). `docs/settings.md` lists every key.

The same folder holds the rest of what the game keeps:

- `tokyobus.log`: the last run's messages, written from the start. When something goes wrong, it says what; attach it
  to a problem report.
- `memcards/card0`: the memory card, as a folder of the card's own files (back it up by copying the folder).
- `save-backups/card0`: the card as it was before each of the last five runs changed it. F1's Play page, "Save
  recovery", restores one ("Restore and restart").

## Licence

GPL-3.0 (`LICENSE`). The libraries it fetches keep their own licences (SDL3, Dear ImGui, Vulkan-Headers, volk,
FreeType, SMAA, FidelityFX FSR 1); the downloads carry them in `LICENSES/`.

Tokyo Bus Guide is a trademark of its owners. This project is not affiliated with them or with Sony Interactive
Entertainment.
