# Changelog

All notable changes to this project are recorded here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/). While the recompiler is being built, a minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays a game. Past entries are never rewritten.

## [Unreleased]

## [0.1.0] - unreleased

The project's start: a static recompilation of Tokyo Bus Guide (SLPM-65032) and Tokyo Bus Guide 2 (SLPM-65982), Japanese PlayStation 2 discs, seeded from RidgeRacer7--QilinRecomp (PS3). Neither game runs yet.

### Added

- The scaffold: CMake fragments per part (`cmake/parts/`), C++23, warnings as errors (`QILIN_WERROR`) on MSVC 2022, GCC 14 and Clang 19; SDL3, the Vulkan headers, volk, Dear ImGui and FreeType fetched and pinned.
- The host layer (`host/`, the sister projects' with this project's names): window, Vulkan 1.3 presentation, post-processing (SMAA, FSR 1), audio output, controllers, per-user folder `qilin/<game>` (`TOKYOBUS_SAVE_DIR`, or the launcher's `QILIN_SAVE_DIR`), the single-instance lock. `Display::rumble(low, high)` for the DualShock 2's two motors.
- Settings (`tokyobus.ini`): the picture (render resolution 1x to 4x, aspect ratio 4:3 to 32:9 and Auto, the HUD on a wider picture, anisotropy, texture packs, SMAA, FSR), frame rate and presentation, controls (the DualShock 2's sixteen buttons, two sticks and twelve pressure-sensitive buttons; bindings, rumble and its strength, stick dead zone), sound and the console's time zone. `RenderSettings`, the renderer's view of them.
- The F1 settings menu (Dear ImGui), independent of the renderer (`Menu::Hooks`), with its pause (the vertical blank and the sound held).
- Texture packs keyed by the GS texture's contents, format and palette; the fault reporter and crash dumps; the call trace (`TOKYOBUS_TRACE`) and host profiler (`TOKYOBUS_PROFILE`).
- `Play Tokyo Bus Guide.bat`, `Update Tokyo Bus Guide.bat` and `Analyse game.bat` (`tools/build-tokyobus.ps1`, `tools/analyse-game.ps1`): build from the player's `.iso`, either game, with `qilin lift` and `qilin vu`.
- The players' downloads (Windows, Linux x86-64 and ARM64, macOS with the iPad kit): one download for both games, the launcher (Toy Commander's, launcher 18) choosing the game from the disc's `SYSTEM.CNF` and checking the boot ELF's SHA-256.
- CI: MSVC, GCC 14 on x86-64 and ARM64, Clang 19 with AddressSanitizer and UndefinedBehaviorSanitizer, macOS on Apple silicon and Intel, and the EE decoder checked against GNU objdump for MIPS.
