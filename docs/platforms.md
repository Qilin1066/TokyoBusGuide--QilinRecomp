# Where players can play: the desktops, and the iPad from a Mac

The downloads and their launcher are Toy Commander--QilinRecomp's (`tools/player-kit/`, the launcher copied
unchanged, its version in `launcher/LAUNCHER_VERSION`): its `docs/platforms.md` is the master for how they work on each system. This page records
this project's side.

- **Windows** (`package.sh`, cross-compiled with LLVM-MinGW, which the zip bundles), **Linux** x86-64 and ARM64
  (`package-linux.sh`, built with the zig the tarballs bundle; glibc 2.35 or newer) and **macOS** (`package-macos.sh`,
  one universal disk image, MoltenVK in the app, Apple's clang from the Command Line Tools).
- **One download, both games.** `kit/game.txt` (`games.sh`, `write_game_txt`) names `games = tokyobus1; tokyobus2`,
  and each game's `kit/games/<game>.txt` gives its title, executable (`tokyobus_tbg1`, `tokyobus_tbg2`), boot file and
  identify's build name. The input is a disc image (`input=file`, `input_extensions=iso,bin,cue`); `qilin identify` tells the
  games apart by `SYSTEM.CNF`'s `BOOT2` serial and checks the boot ELF's SHA-256. The steps are
  `{qilin} lift {input} --out {gen}` and `{qilin} vu {input} --out {gen}`; the game runs with the image as its
  argument (`run_args={input}`). The launcher's game name is also the game's data folder (`qilin/tokyobus1`,
  `qilin/tokyobus2`), which the game uses itself (`data_folder=user`; `QILIN_SAVE_DIR` is honoured).
- Nothing in a download is made from the games, and no BIOS is needed: the IOP's modules are replaced by native
  services and the EE kernel's calls are provided natively.

## Checks

`smoke-linux.sh` (the Linux tarball: layout, `game.txt` and both `games/*.txt` read as the launcher reads them, the
bundled zig runs, the kit linked into a stand-in game, `qilin identify`'s contract, the glibc floor; on ARM64 also the
compiled program and the stand-in game under QEMU's Cortex-A53, without SVE or LSE, after a negative control that
SVE is refused there), `check-windows.ps1` (the zip on Windows, unpacked in a folder with a difficult name: its own
compiler builds and starts the stand-in game), `check-macos.sh` (the disk image on Apple silicon and Intel) and
`check-ios-kit.sh` (an app linked from the iOS kit for a device and for the Simulator), in the three
`player-kit-*.yml` workflows. The stand-in game is `tools/player-kit/link_check.cpp` (empty function tables) linked
with `libtokyobus_kit.a`, which holds the games' `main` (part I's).

The Linux ARM64 kit compiles and links the lifted code for `-mcpu=generic` (`build-flags.txt`'s `native` and `ldflags`
lines, `kit.cmake`), as 18 Wheeler's does: `-mcpu=native` can turn on SVE on ARM cores whose firmware or kernel
doesn't expose it, and zig builds its C++ libraries at link time. `tools/player-kit/arm64_upgrade_test.cpp` (ctest
`tokyobus_arm64_upgrade_test`) checks that the launcher rebuilds a program made with other CPU flags and doesn't
reuse objects compiled for them.

## Touch controls

Android and iPadOS play without a controller: the controls are drawn on the screen (`tokyobus/src/touch_controls.hpp`,
which needs no window; drawn by the menu, `Menu::draw_touch`). `touch_controls = auto` in `tokyobus.ini` brings them
up at the first touch with no controller connected, and a controller takes them away; `always` shows them on a desktop
too; with `off` a touch brings up the settings button alone for four seconds. `touch_size` (50-150), `touch_opacity`
(10-100) and `touch_left_handed` are the rest. A pedal's travel is the thumb's height on it, given as the pressure of
the button each game reads it from (`pad_accelerator` and `pad_brake`: R2 and L2 in tbg1, R1 and L1 in tbg2, where L2
and R2 are drawn too); the steering is a drag from wherever the thumb lands. The right stick, L3 and R3 aren't drawn.
The layout keeps to SDL's safe area. In the menu a finger's drag scrolls (`menu_touch.hpp`).

In tbg1 the pedals and the buttons follow the controller layout chosen in the game (`tbg1_pad_layout`, a byte of its
memory): in its second and third, L1, R1, L2 and R2 are drawn too. On the buttons stands what they do in the bus, where
the notes know it (`docs/wheels.md`, `docs/machine.md`): the doors in tbg1 (cross, or L2), the indicators in tbg2
(square and circle). `control_jobs.hpp` says what each control does in the settings menu too; tbg2's by the game's own key
configuration, from its memory. In tbg1 square and circle are the left and right indicator, triangle another view, Down the
hazard lights (seen in a run, each pressed by itself). tbg1's horn's and the announcements' buttons aren't known yet.

## iPad (and iPhone)

As Toy Commander has it: the macOS app carries an iOS kit (`package-ios-kit.sh`, `Contents/Resources/ios-kit/`) and
its launcher's "Play on iPad" compiles the lifted code with Xcode, links it with the kit's Xcode project, signs it with
the player's team, installs it and copies the disc image into the app's Documents. Each game is its own app
(`kit/games/<game>.txt`'s `ios_settings`: `QILIN_GAME`, `QILIN_DISPLAY_NAME`, `PRODUCT_NAME`).

**Open:** the runtime's guest memory reservation. The PS2 has 32 MiB of main memory, but whether the runtime reserves
a larger region with guard pages (and so needs the Extended Virtual Addressing entitlement the kit still asks for) is
part D's and I's design; if it stays small, the entitlement can go and a free Apple ID can sign the app. Never run on
a real iPad yet.
