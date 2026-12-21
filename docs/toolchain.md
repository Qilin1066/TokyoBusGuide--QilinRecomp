# The toolchain: how the games are compiled for speed

Which compiler builds the lifted code, with what options, and why. The settings are `cmake/toolchain.cmake`'s, carried
over from RidgeRacer7--QilinRecomp; **none has been measured on these games yet** (the lifter is being brought up).
RR7's `docs/toolchain.md` has the measurements behind them on a PS3 program.

## What a build gets

| Setting | Where | What |
| --- | --- | --- |
| Floating point | every build | `-ffp-contract=off` for GCC and Clang (clang-cl included); MSVC doesn't contract under `/fp:precise`. No `-ffast-math`. The EE's FPU is not IEEE (no infinities or NaNs, round towards zero, its own clamping): the runtime's helpers (`ee_fpu.hpp`, part D) implement it exactly, which contraction would break. |
| SSSE3 | x86-64 with GCC or Clang | `-mssse3`, as MSVC's build assumes, for the 128-bit MMI and VU helpers. |
| `QILIN_CPU` | a preset | `pi4` (`-mcpu=cortex-a72 -moutline-atomics`), `pi5` (`-mcpu=cortex-a76`), `x86-64-v2`, `x86-64-v3`, `native`. A preset that doesn't fit the target stops CMake. |
| `QILIN_LIFTED_OPT` | the lifted files | `O2` (default) or `O3`, GCC and Clang. |
| `QILIN_LTO` | the games' targets | OFF by default. ThinLTO with Clang, LTO with GCC, `/GL` + `/LTCG` with MSVC. |
| `QILIN_PGO` | the games' targets | `OFF`, `GENERATE` or `USE`, with `QILIN_PGO_PROFILE` (default `tokyobus.pgd` / `.profdata` in the build folder). |
| Module scanning | every build | off: the project has no C++ modules. |

The tools and tests are never built for LTO or PGO.

**Windows.** `tools/build-tokyobus.ps1` builds `build-game` with clang-cl 19 or newer when Visual Studio's "C++ Clang
Compiler for Windows" (or LLVM's installer) is there, through Ninja, with lld-link; otherwise with Visual Studio's own
compiler. `-Compiler msvc` or `-Compiler clang` chooses; a build folder stays with the compiler it was set up with. It
compiles as many files at once as free memory allows (2 GB kept back), assuming 3 GB a file for MSVC and 1 GB for
Clang, measured on these games' largest lifted files (MSVC peaked at 1.8 GB on tbg1's largest VU program, Clang at
0.3 GB).

**A Raspberry Pi.** `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQILIN_CPU=pi4` (or `pi5`).

## Open

- Compile time and memory per lifted file for both games, MSVC against Clang (then `COMPILE_MEMORY_MB` in
  `tools/player-kit/games.sh`, now Toy Commander's 1200, and the script's per-file figures).
- Whether `O3`, LTO or PGO pay on R5900 code (the 128-bit GPRs make every register a two-word value).

## Checks

CI builds every configuration with `QILIN_WERROR=ON` (`.github/workflows/ci.yml`): MSVC (with
`QILIN_REQUIRE_LAUNCHER_TESTS=ON`, the launcher's build test natively, and `qilin.exe` kept as an artifact), GCC 14
x86-64 and ARM64, Clang 19 with AddressSanitizer and UndefinedBehaviorSanitizer, macOS on Apple silicon and Intel; and
the EE decoder against `mips-linux-gnu-objdump`. Every job first fails if a file `.gitignore` names is tracked
(`git ls-files --cached --ignored --exclude-standard`).

- **AddressSanitizer:** the graphical tests draw with Mesa's lavapipe under Xvfb, which the job preloads so that what
  the driver keeps until exit is named by its library after the Vulkan loader has unloaded it; `tools/check/lsan.supp`
  suppresses the graphics stack's libraries only, never our code.
- **ThreadSanitizer** (`linux-x64-tsan`, Clang 19): the tests with threads (the machine, the IOP, the sound mixer, the
  texture packs' worker and shutdown, the settings' pause, the host's sound output and cache files). No suppressions.
- **Release tags:** a `vX.Y.Z` tag must be `project(... VERSION X.Y.Z)` in `CMakeLists.txt`
  (`tools/player-kit/check-tag.sh`, run by the three download workflows); the Windows zip's `kit/VERSION` is checked
  against it.
