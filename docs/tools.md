# The `qilin` command-line tool

`qilin <command> <game> ...`, where `<game>` is a PS2 disc image (`.iso` with 2048-byte sectors or `.bin` with raw 2352-byte data sectors) or a folder holding the
disc's files (`SYSTEM.CNF`, the boot ELF, `MODULES/`...). `qilin help` lists the commands. Exit codes: 0 done,
1 error (the message names the file and the problem), 2 bad usage.

| Command | Part | What it does |
|---|---|---|
| `info <game> [--any]` | B | game key, serial, SYSTEM.CNF, ELF hash, entry, gp, segments and sections. An unsupported build fails with its SHA-256 unless `--any`. |
| `files <game>` | B | every file: LBA, size, path (disc order). Files past the end of a trimmed image are marked. |
| `irx <game>` | B | each `MODULES/*.IRX`: module name, version, text/data/bss sizes; each `IOPRP*.IMG`: its ROMDIR with EXTINFO versions, dates, comments and the embedded modules' names. |
| `extract <game> <path> [--out <file>]` | B | copies one file off the disc (path case-insensitive, `;1` and `cdrom0:` optional). |
| `identify <game> [--json] [--build <name>]` | B | the players' launcher's identify contract (below). |
| `insns <game>` | C | the EE code's instruction profile: count per mnemonic, words that don't decode. |
| `cfg <game> [--functions] [--disasm]` | C | the EE control flow: functions, switches, every word accounted for. |
| `lift <game> --out <dir> [--per-file N] [--unchecked]` | C | lifts the EE program to C++ (`ee_*.cpp`, `ee_functions.cpp`, the game key); `--unchecked` below. |
| `disasm <game>` or `disasm <words.bin> --base <hex>` | C | R5900 disassembly (objdump's `mips:5900` text): the code areas, or raw words. |
| `vu <game> [--out <dir>] [--disasm] [--scan-disc] [--all-entries] [--unchecked]` | E | the VU microprograms: find, list, translate (`docs/vu.md`). |

**Unchecked builds** (`lift <game> --out <dir> --unchecked`, `vu <game> --out <dir> --unchecked`; the Windows build
script's `-Unchecked`): another version of either disc (its BOOT2 file is `SLPM_650.32` or `SLPM_659.82`, its ELF's
SHA-256 isn't the pinned one), taken unchecked as Ridge Racer 7's recompiler takes other releases. The lift uses
its automatic control flow only (nothing fixed per build: tbg2's frame-rate functions are found by their shape,
`recomp/src/frame_rate_find.hpp`) and stops, exit 1, at the first thing it can't handle (a shape not found, a word
in the code it can't account for, a function it can't lift) with a message naming the disc, its serial and version,
and SYSTEM.CNF's and the program's SHA-256, for the player to report. A pinned build is lifted as without the flag.
`--any` stays the developers' switch: an unknown build of anything, lifted as far as it goes, no game key written.

## `identify` (the launcher's contract, `tools/player-kit/launcher/ADOPTING.md`)

With `--json`, one JSON object on standard output and nothing else (developer reasons go to standard error):
`{"ok", "title", "id", "version", "message"}` as the contract says, plus `"game"` (`tbg1`/`tbg2`/`""`), `"truncated"`
(the image is shorter than its volume) and `"missing"` (disc paths of files the game needs that the dump lacks).
Without `--json`, the message alone. `--build` takes a launcher build name, `Tokyo Bus Guide (Japan)` or
`Tokyo Bus Guide 2 (Japan)` (games.sh's `G_BUILD`); `id` is the serial (`SLPM-65032`, `SLPM-65982`). Never writes.

| Exit | When |
|---|---|
| 0 | a supported build (BOOT2 `SLPM_650.32`/`SLPM_659.82` and the ELF's SHA-256), the one `--build` names, the dump whole (a trimmed image is fine if only padding is past its end) |
| 3 | readable, not it: the other game of the two, a known game's other version (SHA-256 differs), another PS2 game (title `""`, id and version from SYSTEM.CNF) |
| 2 | unusable: missing, not an ISO9660 image of 2048-byte sectors, no or bad SYSTEM.CNF, **or the right game in an incomplete dump** (files the game reads past the end of a trimmed image, or a folder without tbg2's `SOUND.FPD`/`CDROM.FPD`): the message says which files and to copy the disc again. Then `title` is `""` (with `id`, `version`, `game` kept), whatever `--build` says: the launcher, given a disc for both games, replaces an answer that has a title with "This is <title>. This download is for ...", which would hide the re-dump advice. |
| 1 | `--build` names no known build (a broken kit; the launcher reports a broken tool) |

## Arguments

`qilin::cli::Args` (recomp/src/command.hpp): positional words in order (`args.at(0)` is the game), options
`--name value` or `--name=value`, and flags `--name` (`args.has("name")`, `args.option("name")`). Each command lists
the options it takes in `kCommands` (`"out= per-file= any"`: a trailing `=` takes a value; the rest are flags, which
never take the next word) and the most positional words: an unknown option, one given twice, a missing value, a value
given to a flag or a word too many stops with the command's usage and exit code 2.

## Adding a command (parts C and E)

1. In your header (e.g. `recomp/src/ee_lift.hpp`), `#include "command.hpp"` and declare, in namespace `qilin`:
   `int cmd_lift(const qilin::cli::Args& args);` (return the exit code; throw `std::exception` for errors, main
   prints them and returns 1).
2. Define it in your `.cpp` (added to `qilin_recomp` with `target_sources` in your fragment).
3. In `recomp/src/main.cpp`: include your header where the comment says, and add one line to `kCommands` where the
   comment says: `{"lift", "<game> --out <dir>", "one-line summary", qilin::cmd_lift, "out=", 1},` (its options, its most
   positional words).

To get the program: `qilin::Game g = qilin::open_game(qilin::native_path(args.at(0)));` (identify.hpp) gives
`g.info->key` (`"tbg1"`/`"tbg2"`), `g.image` (`ps2::LoadedImage`: `base`, `memory`, `entry`, `gp`, `code` ranges,
`read32(addr)`, `contains`, `is_code`), `g.elf` (headers, segments, sections, `reginfo`), `g.elf_bytes`, `g.cnf` and
`g.disc` (for any other file).
