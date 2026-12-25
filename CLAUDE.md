# CLAUDE.md

Static recompilation of **Tokyo Bus Guide** (SLPM-65032, VER 1.04) and **Tokyo Bus Guide 2** (SLPM-65982, VER 1.02),
Japanese PlayStation 2 discs, to native code. Same requirements and scope as the sister projects (Qilin1066's
QilinRecomp repositories; this one was seeded from RidgeRacer7--QilinRecomp, PS3), down to the same settings menu and
the same players' launcher. This repository is Qilin1066/TokyoBusGuide--QilinRecomp (two hyphens).
`docs/architecture.md` is the design, the work split and the interfaces between parts; read it first.
Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.

## Requirements (non-negotiable)

- **Efficiency first, then accuracy, and fail loudly.** Never paper over an unknown: stop with a clear error (an error
  message and exit code in the tools, `rt::fatal` in the runtime, CMake `FATAL_ERROR`).
- **C++23** everywhere: recompiler, runtime and generated code.
- **Vulkan 1.3 only** for graphics (macOS through MoltenVK).
- **Static recompilation only.** No interpreter, JIT or emulator at run time, not even as a fallback, for any
  processor: the EE, the VU microcode (translated at build time, matched by hash at upload) and the IOP (whose modules
  are replaced by native services, not executed).
- Targets: 64-bit **Windows, Linux, macOS** on **x86-64 and ARM64**; the iPad only as Toy Commander has it (built on a
  Mac by the macOS download's "Play on iPad").
- Compiler minimums: GCC 14, Clang 19, Apple Clang (Xcode 16), MSVC 2022 17.10. Warning-free with
  `-Wall -Wextra -Wpedantic -Wshadow` (and MSVC's `/W4`); CI builds with `QILIN_WERROR=ON`.
- **Nothing from emulators' source** (PCSX2, Play! and the rest: run them as a behaviour reference, never read them)
  and no other people's code copied in. Public hardware documentation and binutils as a checking tool are fine.
  Third-party libraries are fetched by CMake at configure time, pinned, never committed.
- **Never commit game data or anything derived from it**: disc images, the boot ELF, IRX modules, `analysis-out/`,
  listings, lifted or translated code. These are gitignored. Facts written up in `docs/` (sizes, counts, hashes) are
  fine.
- Commit only when the owner asks.

## Layout

- `recomp/`: the `qilin` tool (disc, ELF, identify, the EE decoder, control flow and lifter, the VU finder and
  translator) and its tests.
- `runtime/`: `qilin_rt`, what lifted code compiles against (`include/qilin/rt/ee.hpp` is the shared contract; the EE's
  operations in `ee_*.hpp`; the VU in `vu*.hpp`).
- `tokyobus/src/`: the games. The machine (kernel, threads, DMAC, VIF, INTC, timers, IPU, `main`), the GS and its
  Vulkan renderer, the IOP services (SIF, CD/DVD, pad, memory card), the SPU2 and sound modules; and the settings
  (`settings.*`, `tokyobus.ini`), the F1 menu (`menu.*`, Dear ImGui, renderer-independent through `Menu::Hooks`), its
  pause (`pause.*`), texture packs, the fault reporter, the call trace and the host profiler (`docs/settings.md`).
- `host/`: the host layer **shared** with the Dreamcast projects (`docs/shared-code.md`: the `host` group, whose master
  copy is Toy Commander's): window and events (SDL3), Vulkan through volk, presentation and post-processing (SMAA, FSR 1),
  audio, input, the data folder, frame times, and its build, `host/host.cmake` (`qilin_host_library(tokyobus ...)`:
  `QILIN_APP` is `tokyobus`, so `TOKYOBUS_SAVE_DIR`; the games' folders `qilin/tokyobus1`, `qilin/tokyobus2`). **Never
  edit it here**: change it in Toy Commander's checkout, `python3 tools/shared/sync.py --record` there, then
  `--to` this repository; `shared_files_check` (ctest) fails on a copy changed here. `host/src/shaders.inc` comes from
  `tools/build_shaders.py` (CI checks it), `host/src/fsr/fsr_spirv.inc` and `smaa/smaa_spirv.inc` from
  `tools/fsr_spirv.sh` and `smaa_spirv.sh` (shared too); SMAA's and FSR 1's files are fetched into the build's
  `third_party/` (`host/THIRD_PARTY.md`).
- `cmake/parts/NN-*.cmake`: one fragment per part, included in name order (`docs/architecture.md`).
- `tools/build-tokyobus.ps1` (`Play Tokyo Bus Guide.bat`, `Update Tokyo Bus Guide.bat`) and `tools/analyse-game.ps1`
  (`Analyse game.bat`): build from the player's `.iso` on Windows. Keep them Windows PowerShell 5.1-compatible and
  ASCII-only (`tools/tests/powershell_syntax_test.ps1`, in ctest).
- `tools/check/verify_ee_decoder.py`: the EE decoder against GNU objdump for MIPS (`--sweep` in CI, `OBJDUMP_EE`).
- `tools/player-kit/`: the downloads, as Toy Commander--QilinRecomp's. `launcher/` is its players' launcher, copied
  **unchanged** (a fix goes into Toy Commander's master copy and is copied again: `launcher/ADOPTING.md`). One download
  carries both games: `games.sh` writes `kit/game.txt` (`games = tokyobus1; tokyobus2`) and `kit/games/<game>.txt`.
- `docs/`: design and results; keep them current. `architecture.md` (the design and ownership), `platforms.md`,
  `toolchain.md`, `prior-art.md`, `roadmap-and-design-targets.md`, `settings.md`, and each part's own page.

## Build and check

```
cmake -S . -B build -DQILIN_WERROR=ON
cmake --build build --config Release --parallel 8
ctest --test-dir build -C Release --output-on-failure
```

A game needs its lifted code: `qilin lift <iso> --out <gen>`, `qilin vu <iso> --out <gen>`, then
`-DQILIN_GEN_DIR_TBG1=<gen>` (or `_TBG2`) and the target `tokyobus_tbg1` / `tokyobus_tbg2`.

Local MSVC builds don't catch every GCC/Clang error: check changed files with Clang for Linux and macOS targets
(`zig c++ -std=c++23 -Wall -Wextra -Wpedantic -Wshadow -Werror -fsyntax-only -target x86_64-linux-gnu`, and
`-target aarch64-macos`) and watch CI after pushing.

## Known facts worth not rediscovering

- The two discs are told apart by `SYSTEM.CNF`'s `BOOT2` line (`cdrom0:\SLPM_650.32;1` or `cdrom0:\SLPM_659.82;1`),
  and each boot ELF is pinned by its SHA-256 (`docs/architecture.md`).
- The launcher's game names, `tokyobus1` and `tokyobus2`, are also the games' per-user folders (`qilin/tokyobus1`,
  `qilin/tokyobus2`): `qilin::host::set_app_name` sets it before the folder is first used.
- The DualShock 2 report is a 16-bit button word (active-low on the wire; `PadState::buttons` is active-high), four
  stick bytes and twelve pressure bytes (`settings.hpp`, `Ps2Button`, `Ps2Pressure`).
