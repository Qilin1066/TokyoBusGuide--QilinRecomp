# Shared code between the ports

Three repositories port Dreamcast games with the same layers: ToyCommander--QilinRecomp (Toy Commander and Toy Racer), 18Wheeler--QilinRecomp and MetropolisStreetRacer--QilinRecomp. A fourth, TokyoBusGuide--QilinRecomp (Tokyo Bus Guide and Tokyo Bus Guide 2, PlayStation 2), shares their platform layer, `host/`, and nothing Dreamcast. What they share is kept as **identical copies**: one master copy, copied out to the others, and a check in every repository that its copies are the master's. This file is one of those copies.

## The two recompiler families

The ports use two recompilers, written separately, and that decides what can be one file:

- **Shinobi replaced** (Toy Commander, Toy Racer): `recomp/` lifts the game and the middleware and replaces Sega's Shinobi library with natives (`shinobi/`: start-up, interrupt chains, allocator, threads, the boot ROM's GD-ROM calls). The lifted code keeps FPU registers in `float` locals, reaches RAM through its cached view only, and checks natives' register footprints.
- **Shinobi lifted** (18 Wheeler, Metropolis Street Racer): `recomp/` lifts Shinobi too, and the console is provided below it (`shinobi/` in those two repositories, namespace `shinobi`: the boot ROM's system calls, the SH-4's on-chip registers, the real-time clock, the boot ROM's font, the drive, the sound CPU running the lifted driver, `qilin armlift`). The lifted code keeps FPU registers as bits, RAM is mapped at all sixteen views, guest threads are fibers, and it has wrappers and a QEMU differential test.

The two `recomp/` trees (decoder, CFG, lifter, `guest.hpp`, `dispatch.cpp`, `bus.*`, `system.*`, the disc reader `gdrom.*`, `bootfile.*`, `identify.*`, `main.cpp` and their tests) differ in design, not by drift: merging them is a project of its own (a single lifter and runtime contract for both), not a copy. Until then each family shares its own, and both share everything above the recompiler.

## Groups and masters

`tools/shared/manifest.json` lists the shared paths in groups. A path ending in `/` is a folder: every file git knows there (tracked, or new and not ignored). When two entries name a file, the most specific decides its group (a file entry beats any folder).

| Group | Master | Carried by | Paths |
|---|---|---|---|
| `host` | Toy Commander | all four | `host/` (with `host/host.cmake`, its build, and `host/THIRD_PARTY.md`), `tools/fsr_spirv.sh`, `smaa_spirv.sh` (the post-processing shaders' SPIR-V), `tools/shared/`, `docs/shared-code.md` |
| `dreamcast` | Toy Commander | the three Dreamcast ports | `.gitattributes`, `dreamcast/`, `recomp/runtime/command_line.hpp`, `path.hpp`, `memory.hpp`, `memory.cpp`, `recomp/src/sha256.hpp`, `sha256.cpp`, `recomp/tests/boot_load_test.cpp`, `tools/player-kit/launcher/`, the player kit's scripts and iOS project, `tools/build_shaders.py` (the game's shaders and the host's), `tools/check/lsan.supp`, `.github/workflows/`' five workflows, `.github/matchers/compilers.json` (the full list: `tools/shared/manifest.json`) |
| `lifted-shinobi` | Metropolis Street Racer | 18 Wheeler, Metropolis Street Racer | `recomp/` (but the `dreamcast` group's files there), `shinobi/` |

A planned group is skipped by the tool until its members have adopted it; the master then sets its `status` to `active` (in Toy Commander's manifest, which is the master of the manifest itself) and records it. A repository carries only its groups: Tokyo Bus Guide has `host` (and with it the tool, this file and the manifest), and its own `.gitattributes`, workflows, player kit and `tools/build_shaders.py` (which writes only `host/src/shaders.inc` there, the same text from the same sources). The player-kit scripts, the iOS project, the game shaders' script and the CI workflows (`.github/workflows/`, `.github/matchers/compilers.json`) are in the `dreamcast` group: each project's differences are in its own `tools/game.conf` (POSIX sh, read by `tools/player-kit/games.sh`; its `ci_checks()` holds CI's project-only checks). `tools/player-kit/link_check.cpp` depends on the family's runtime and stays per project, as does `tools/check/` but for `lsan.supp`.

Every member carries `tools/shared/<group>.sha256` with the SHA-256 of each shared file. The check hashes UTF-8 text with LF line endings and hashes binary files byte for byte.

## What stays in each repository

- The game folders: `toycommander/`, `toyracer/` (Toy Commander); `wheeler/` (18 Wheeler); `msr/` (Metropolis Street Racer); `tokyobus/` (Tokyo Bus Guide, with everything else of its own but `host/`). Only what is the game's: its build's addresses and natives, its `game.cpp` (its side of `dreamcast/src/game.hpp`), its own features (Metropolis Street Racer's launcher replacement, movie, ADX, frame rate, console settings), its known builds (`<game>/recomp/known_builds.cpp`) and its tests.
- `shinobi/` in Toy Commander (the Shinobi-replaced family's natives); until the `lifted-shinobi` group is active, `shinobi/` in the other two. The two `shinobi/` folders are different code under one name and never meet: Toy Commander's `shinobi/src/rtc.cpp` (`provide_rtc`, a native) and the lifted family's (`map_rtc`, the clock's registers) only share a file name.
- The family's `recomp/` files outside the `dreamcast` group.
- The top `CMakeLists.txt` (names, versions, the game's library and the player kit), `tools/game.conf` (the per-game facts the player-kit scripts and workflows read), `tools/check/`, `tools/dcref/` (Toy Commander), `tools/difftest/` (Metropolis Street Racer's family), the docs other than this one, `README.md`, `CHANGELOG.md`, `CLAUDE.md`.

## What a project provides to the shared layers

### CMake

The top `CMakeLists.txt` defines `qilin_warnings`, `qilin_tool()` and `QILIN_IOS`, calls `enable_testing()`, then:

```cmake
include(host/host.cmake)              # qilin_file_store and its test; option QILIN_HOST: SDL3, Vulkan headers,
                                      # volk (qilin_volk), Dear ImGui (qilin_imgui), FSR 1, SMAA (QILIN_THIRD_PARTY)
include(dreamcast/dreamcast.cmake)    # QILIN_DREAMCAST_SOURCES and the functions below
include(tools/shared/shared.cmake)    # the test shared_files_check
qilin_dreamcast_tests(<game> "<Title>")
if(QILIN_HOST)
    qilin_host_library(<game> "<Title>" [DATA_BESIDE])   # qilin_host_<game>: QILIN_APP, QILIN_APP_TITLE
    qilin_dreamcast_menu(<game> <version>)               # dreamcast_menu_<game>
    qilin_host_tests(<game> [DATA_BESIDE])
    # the launcher's program and the game's icon (tools/player-kit), as before
endif()
```

`DATA_BESIDE`: a build of the game outside a launcher's kit keeps its data beside it on Windows (Toy Commander's choice; Metropolis Street Racer and 18 Wheeler leave it out). `qilin_host_library` adds `post.cpp` (SMAA and FSR 1), `pipeline_cache.cpp` and `cache_file.cpp`; `QILIN_APP` and `QILIN_APP_TITLE` are required when the layer compiles. The data folder is the first of: `<APP>_SAVE_DIR` (the short name in capitals), `QILIN_SAVE_DIR`, on Windows the launcher kit's `data_folder` and `DATA_BESIDE`'s `data/`, then the per-user `qilin/<app>` (`<app>` is `set_app_name`'s, where one program carries several games). `qilin_host_tests(<game> [DATA_BESIDE] [KIT_GAME <name>] [EXE <name>])`: the last two name the launcher's game and the program for the portable data folder's test where they aren't `<game>`. The game's library compiles `QILIN_DREAMCAST_SOURCES` with its runtime's own definitions (`QILIN_CHECKED_MEMORY`, `QILIN_BRINGUP`), defines `QILIN_VERSION` and `QILIN_ASPECT_NOTE` (the menu's line under the aspect ratio), and links `qilin_host_<game>` and `dreamcast_menu_<game>`. Toy Commander compiles them into `<game>_game`; the lifted family may keep a `dreamcast_hw` library built from the same list. `dreamcast_render_test` compiles `recomp/runtime/memory.cpp` itself: don't also link a library holding it.

What a game's own code calls of the host layer around its loop (`dreamcast/src/program.cpp` and `video.cpp` do it for the three Dreamcast ports; Tokyo Bus Guide does it itself):

- `crash_report.hpp`: `begin_crash_report`, then `describe_exception` (Windows) or `describe_signal`; `report_c_library_stops`; `show_stop_reason` for the box on Windows.
- `short_memory.hpp`: `watch_memory` once at the start; `needed_thread` for a thread the game can't do without.
- `quit_request.hpp`: `take_quit_requests(window)` before the window is made, `watch_session_end()` right after it (not before: SDL couldn't set the DPI awareness any more), `quit_requested()` beside every `Display::poll()`, `quit_done()` last, once the saves and settings are on the disk.
- `writes_under_way.hpp`: `settle_writes()` in every crash handler, after its report; a thread that writes files calls `write_posted` and `WriteRunning` (`FileWriter` does).
- `start_mark.hpp`: `begin_start(data folder)` before the window is made, `start_done()` once a picture is shown.
- `Display::in_background` after every `poll()` (an iPad's or a phone's app out of the front: the game, its clock and its sound stop until it is back; `app_front.hpp`), and `Display::set_background_step` for what must be written, and which other threads' GPU work must stop, as it leaves.
- `Display::Options`' `x`, `y`, `maximized` and `controller_db_folder`, `Display::window_geometry` at the end, `Display::set_live_resize`.
- `vulkan.hpp`: every submission goes through `queue_submit` (it waits for memory and tries again); a graphics card is chosen, saved and shown by its label (`Gpu::label`, `usable`), which tells two of one name apart; `pipeline_cache::own_file` for a renderer that writes its own cache file.
- `audio_cushion.hpp`: the push queue (`AudioOut::push`) grows by itself; a game that paces its own queue feeds the cushion and adds its `ms()` to the target.

A Dreamcast port's `main` calls `program::tell_stop` after it has printed a stop's report.

What a Dreamcast port's `main` tells the menu and the controls before `video::start`, where it is so for its game:

- `Menu::set_control_note(control, ControlNote::...)`: what a control does (gas, brake, gears, reverse, horn, view), said on the Controls page and on the buttons drawn on the screen. With R as the gas, a tilt steers only while the gas or the brake is in use (`steering.hpp`, `WhileDriving`); in a game without a gas it always does.
- `video::set_paddles(left, right)`: the Dreamcast buttons a wheel's paddles press.
- `Menu::explain_frame_rate(true)`: another release whose frame rates aren't known, so the Display page says why it offers none.
- `game::has_language(1 to 4)`: the languages the disc has; the Game page offers a choice from two on.

The log goes by one line of a game's own runtime: `rt::end` writes "the program ends here" to the log (without it the next start says that the run before was ended from outside).

Tokyo Bus Guide includes `host/host.cmake` from `cmake/parts/00-base.cmake` (its paths are its own folder's) and calls `qilin_host_library(tokyobus "Tokyo Bus Guide")` and `qilin_host_tests(tokyobus KIT_GAME tokyobus1 EXE tokyobus_tbg1)`; its program sets `tokyobus1` or `tokyobus2` with `set_app_name`, and `TOKYOBUS_SAVE_DIR` is its variable. It defines `qilin_warnings` and `QILIN_IOS` as the others do.

### C++

- **The runtime API the Dreamcast layer uses**, which each family's `recomp/runtime/` provides under the same names: `qilin::rt::Context` (`r[16]`, `pr`, …), `rt::Stop` with `kind`, `pc`, `value`; `rt::g_mem`, `rt::g_pc` (in checked or bring-up builds); `rt::ld8/16/32`, `st8/16/32`, `ram_range`; `rt::log`, `fatal`, `log_file`, `set_log_file`, `end`; the bus (`rt::Device`, `rt::map`, `bus_read`, `bus_write`); `rt::provide`. `memory.hpp`'s `GuestMemory` is shared: it reserves 4 GB and maps RAM at all sixteen of its addresses (Windows 10 1803 or later, Mach remaps on iOS).
- **`dreamcast/src/game.hpp`**: the game's side (its exception handler, interrupt chains, console settings, widening), in `<game>/src/game.cpp`.
- **CD audio** (`dreamcast/src/cd_audio.hpp`): the program adapts its disc reader to `dreamcast::CdAudio` (tracks: number, audio or not, the sector a play starts at, the sector after the last; a reader of 16-bit stereo samples) and passes it to `dreamcast::map_aica` (null where it runs from a folder). Toy Commander's adapter is `DiscAudio` in `shinobi/src/main.cpp`, over `gdrom::Disc` and `gdrom::AudioReader`; the lifted family's goes over its `GdRom` (`read_audio`), replacing its `gdrom::AudioReader` shim.
- **The program's frame** (`dreamcast/src/program.hpp`): its `main` calls `dreamcast::program::open_log()`, `report_crashes()` and `run_above_background()` in place of its own copies (the log `<game>.log` and `<game>.old.log`; crash reports for Windows' exceptions and the POSIX signals, on a stack of their own; an exception nothing caught reported, then exit code 70; above-normal priority on Windows, the game's thread raised elsewhere: `host/`'s `thread_priority.hpp`).
- **The sound lock**: `dreamcast::sound::lock_wanted()` tells a holder that keeps the lock between accesses (the lifted family's sound CPU thread) that another thread waits.

## Adopting it in a sister repository

1. Bring the project to the shared API above: rename `qilin_host`/`dreamcast_menu` to `qilin_host_<game>`/`dreamcast_menu_<game>` (or call the functions), write the `CdAudio` adapter, call `program.hpp` from `main`, and move `dreamcast/tests/aica_test.cpp` (it runs the game's sound CPU, so it is the lifted family's) to `shinobi/tests/` with its CMake entry: `sync.py --to` deletes files in a shared folder that the master doesn't have.
2. From Toy Commander's checkout: `python3 tools/shared/sync.py --to <sister> --dry-run`, read the list, then without `--dry-run`. It copies every file of the groups Toy Commander masters that the sister carries (LF line ends), deletes the ones the master doesn't have, and copies the record and the manifest.
3. In the sister: build, run ctest (it includes `shared_files_check`), `python3 tools/shared/sync.py --check`. Commit.
4. The `lifted-shinobi` group. 18 Wheeler and Metropolis Street Racer already agree on `recomp/` file for file (game-only tests in `<game>/src/game_tests.inc`, providing `test_game()`; `rt::app_name()` in `recomp/runtime/system.*`), and their machine files are identical in `<game>/src/`, in namespace `shinobi`: `bios`, `drive`, `onchip`, `rtc`, `romfont`, `transfer`, `sound_cpu` (`.cpp`, `.hpp`) and `tests/port_test.cpp`. Move those to `shinobi/src/` and `shinobi/tests/` in both (with `aica_test.cpp`), leaving each game to call `shinobi::set_bios_region(country, broadcast)` (18 Wheeler: `'2', '1'`; NTSC by default) and to pass its lifted driver's size to `shinobi::sound_cpu::Session` (Metropolis Street Racer: `std::nullopt`). Then set the group's `status` to `active` in Toy Commander's manifest and copy the manifest out; in Metropolis Street Racer's checkout `python3 tools/shared/sync.py --record`, then `python3 tools/shared/sync.py --to <18 Wheeler>`.

## Changing shared code

- Change a shared file only in its group's master: Toy Commander for `host` and `dreamcast`, Metropolis Street Racer for `lifted-shinobi`. A fix found in a sister goes to the master first.
- In the master: make the change, `python3 tools/shared/sync.py --record`, build and test, commit. Then `python3 tools/shared/sync.py --to <each sister>` (for `lifted-shinobi`: from Metropolis Street Racer's checkout, or `--from <it> --to <18 Wheeler>`), build and test there, commit.
- Use `--dry-run` to see the planned changes. A copy stops before writing if it would replace local work in the destination checkout. Use `--overwrite-local` only when you intend to discard those changes.
- `python3 tools/shared/sync.py --check <repo> <repo> …` checks several checkouts at once: each one's files against its record, and each record against the master's.
- In a sparse checkout, `--check` reads excluded tracked files from Git's index. Include the complete shared group in the checkout before recording or copying it.
- A game-specific need in a shared file is a parameter, a hook, a CMake argument or an entry in the game's own table, never an `#if` on the game's name.
- The launcher (`tools/player-kit/launcher/`) keeps its own rule as well: bump `LAUNCHER_VERSION` on every change (`ADOPTING.md`).

## The check

`tools/shared/shared.cmake` adds the test `shared_files_check` (`python3 tools/shared/sync.py --check`) where Python 3 and git are found, so every CI job that runs ctest fails when a shared file differs from its record: a copy changed outside the master, or the master changed without `--record`. Exit status: 0 identical, 1 a difference, 2 a usage or setup error.

## Where the shared files came from (December 2026)

- `host/`: already the same text in the three Dreamcast ports (only line ends differed). Then merged with Tokyo Bus Guide's, which had grown apart, and made a group of its own: from Tokyo Bus Guide, the post-processing passes in their own file (`post.cpp`), the pipeline cache's file and checked cache files, the picture's layout, the sticks' dead zone, the sound pacer and its tests; from the Dreamcast ports, the file store, `host/host.cmake`, the SMAA and FSR 1 shaders' committed SPIR-V (`src/smaa/`, `src/fsr/`) and the sound callback's test; for all, one data-folder order (the game's variable, `QILIN_SAVE_DIR`, the kit's `data_folder`, `DATA_BESIDE`, the per-user folder), the fewest swapchain images with vsync and low latency, waits bounded by the refresh's budget, and a dropped picture reported by `present_image`. The SMAA and FSR files are fetched by `host/host.cmake` into the build's `third_party/` (`host/THIRD_PARTY.md`).
- `dreamcast/`: Toy Commander's, with Metropolis Street Racer's render timings (`QILIN_RENDER_STATS`: CPU and GPU time per render every ten seconds, which 18 Wheeler had in another form) and its sound lock (`lock_wanted`); Toy Commander's render-thread priority (lowest, inside a process raised above normal), CD play trace (`QILIN_TRACE_SOUND`) and its newer renderer tests (the HUD anchored on wide and split screens). The disc reader is behind `cd_audio.hpp` and the program's frame is `program.cpp`, both new, so no file names a family.
- `recomp/runtime/memory.*`: Metropolis Street Racer's (RAM at all sixteen views); Toy Commander now maps them too, and its lifted code still reaches the other views through the bus, as before.
- `program.cpp`: Metropolis Street Racer's Windows filter, alternate signal stack, signals (SIGABRT too) and exit code 70; Toy Commander's signal-safe writing (to stderr and the log) and its report of a stop thrown outside the game's thread.
- Metropolis Street Racer's disc-reader checks (sheets with bad keywords, tracks or quotes, a sector past the address space, an oversized sheet, two tracks in one file) are in Toy Commander's `recomp/tests/disc_text_test.cpp` too, as its reader is separate.
