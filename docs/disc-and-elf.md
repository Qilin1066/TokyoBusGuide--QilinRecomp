# Disc, ELF, game identification and IOP modules (part B)

Files: `recomp/src/{iso,cnf,ps2elf,identify,irx,command,main}.*`, `recomp/tests/disc_test.cpp`,
`cmake/parts/10-tools.cmake`. The tool's commands: `docs/tools.md`.

## Design

- **iso.hpp/.cpp** (`qilin::disc::Disc`): ISO9660 on cooked 2048-byte sectors or raw 2352-byte Mode 1/Mode 2 Form 1 sectors, or a folder of extracted files. Reads the
  volume descriptors from sector 16 to the terminator, the primary one's block size (must be 2048), volume id and
  size, then walks the directory tree into a flat list of files (`Entry{path, lba, size}`, sorted by LBA). Lookup is
  case-insensitive and accepts `cdrom0:\X;1`, backslashes, a missing leading slash; ISO9660's trailing `.` of
  extension-less names is dropped (`/SD_COMM/A`). Reads: by file (`read`, `read_file`), by raw sector
  (`read_sectors`, image only — what the CD/DVD drive returns), and `file_at(lba)`. Images are read with 64-bit
  seeks, never loaded whole.
  - **Reusable by the runtime** (part G's CD/DVD service): `iso.hpp`/`iso.cpp` depend only on the standard library and
    `runtime/include/qilin/path.hpp`, use no `std::format`, and report every problem by throwing
    `qilin::disc::DiscError` (catch it and call `rt::fatal`). Add `recomp/src/iso.cpp` to the runtime target and
    `recomp/src` to its include path. (Kept in `recomp/src` rather than `runtime/include/qilin/disc/` so it has one owner.)
  - Fails loudly on: an image not a whole number of sectors, no `CD001`, no terminator, block size not 2048, a volume
    too small, records shorter than 34 bytes or crossing a sector, names overrunning their record or holding control
    characters or `/`, multi-extent files, extended attribute records, directories of size 0 or > 16 MiB, directory
    loops, nesting deeper than 32, files or directories outside the volume, duplicate paths, reads past a file's or the
    image's end.
  - **CUE sheets** (`runtime/include/qilin/disc_image_path.hpp`, shared with the game's CD/DVD service): one `FILE`
    (`BINARY`), `TRACK 01` in `MODE1/2048`, `MODE1/2352` or `MODE2/2352`, `INDEX 01` (an `INDEX 00` before it: a stored
    pregap, skipped). Lines may end in CR LF, LF or a lone CR. `REM`, `TITLE`, `PERFORMER`, `SONGWRITER`, `CATALOG`,
    `FLAGS`, `ISRC`, `CDTEXTFILE`, `PREGAP` and `POSTGAP` (gaps not in the file) are ignored; anything else is refused.
    `qilin identify` says when a sheet is unusable or its track file is missing (not "not a PS2 disc image"), and
    `qilin extract` never writes over the sheet or its track file.
  - **Trimmed images** are accepted: if the image holds fewer sectors than the volume says, `truncated()` is true and
    `readable(entry)` tells which files lie (partly) past the end; reading them fails loudly.
- **cnf.hpp** (`parse_system_cnf`): `KEY = VALUE` lines; BOOT2 required and on `cdrom0:`; gives the ELF's disc path
  and the serial (`SLPM_650.32` → `SLPM-65032`).
- **ps2elf.hpp** (`qilin::ps2`): `parse_elf(bytes, kEtExec | kEtIrx)` checks class 32, little-endian, MIPS, the type,
  header sizes, every table and loadable/reginfo/iopmod segment and every non-NOBITS section against the file;
  `.reginfo` from the section (type 0x70000006) or the PT_MIPS_REGINFO segment. `load_image` places every PT_LOAD
  in a zeroed buffer `[base, end)` (bss included; refuses > 64 MiB), checks the entry is inside, and records the
  executable sections as `code` ranges (or the executable PT_LOADs when there are no such sections).
- **identify.hpp**: `known_games()`, `game_by_sha256`, `game_by_key`, and `open_game(path, allow_unknown=false)`
  which opens the disc, reads SYSTEM.CNF and the boot ELF, hashes it (sha256.hpp) and parses/loads it. An unknown
  build throws with the serial and the SHA-256 printed.
- **identify** (`identify()`, `identity_json()`, `qilin identify`): the launcher's contract (docs/tools.md). Each
  `GameInfo` also has the launcher's `build` name, the `padding` files a trimmed image may lack (tbg2: `NULL.1G`,
  `NULL.2G`, `DUMMY.DAT`) and the `required` files a folder must hold (tbg2: `SOUND.FPD`, `CDROM.FPD`; tbg1's data
  are 3,700 files, not checked in a folder). Measured: 0.2-0.4 s per run on the real images. On the owner's images:
  tbg1 exit 0 (`--build "Tokyo Bus Guide (Japan)"`) or 3 (for tbg2); tbg2 exit 2 for either build, "the image file
  holds 2.1 GB of the disc's 4.4 GB, and the game's files SOUND.FPD and CDROM.FPD lie past its end. Copy your disc
  again, the whole disc (not trimmed), and choose the new .iso file."; the extracted folders the same (tbg2's folder:
  the two files missing).
- **irx.hpp** (`qilin::irx`): `parse_irx` reads the `.iopmod` section (type 0x70000080, or the PT 0x70000080 segment):
  module-info address, entry, gp, text/data/bss sizes, version (u16, major in the high byte), name. Module-info
  address 0xFFFFFFFF means the module has none (no name; IOPMEM.IRX). `parse_romdir` lists an `IOPRP*.IMG`: 16-byte
  entries (name[10], extinfo size u16, size u32) to an all-zero one, files laid one after another at 16-byte
  alignment; EXTINFO records (u32: value bits 0-15, data length 16-23, type 24-31): 1 date (4 bytes, BCD
  `0xYYYYMMDD`), 2 version (in the value), 3 comment (string), 0x7f (no data); any other type fails.
  `version_text` prints hex digits: 0x020a is `2.0a`.

## API for the other parts

- **C (`insns`, `cfg`, `lift`) and E (`vu`)**: `qilin::Game g = qilin::open_game(path);` then `g.info->key`,
  `g.image` (`ps2::LoadedImage`: `base`, `memory` (bytes from `base`), `end()`, `entry`, `gp`, `code` ranges,
  `read32/read8(addr)` (throw outside), `contains(addr, size)`, `is_code(addr)`), `g.elf` (segments, sections,
  `reginfo->gp`/masks), `g.elf_bytes`, `g.sha256`, `g.disc`. Adding a command: `docs/tools.md`.
- **G (CD/DVD)**: `disc::Disc::open(path)` (an .iso or a folder), `find`/`get`, `read(entry, offset, span)`,
  `read_sectors(lba, count, span)` (image only), `file_at(lba)`, `truncated()`/`readable(entry)`.
  `sceCdSearchFile`-style names (`\\MODULES\\X.IRX;1`) can be passed to `find` as they are.
  With a folder there are no LBAs: `sceCdRead` by sector needs an image, or a mapping from the game's file table.

## Results on the two discs (2026-12-09)

All four commands ran on both `.iso` files and both extracted folders; `info` and `irx` give the same results from
the image and the folder, and `files` matches `disc/tbg1.list` / `disc/tbg2.list` exactly (3736 and 33 files) except
that the trailing `.` of extension-less names is dropped (`/SD_COMM/A`, `/SYSTEM/PRAC02_P`).

| | tbg1 | tbg2 |
|---|---|---|
| Volume id | `SLPM_65032` | `TOKYO_BUS_GUIDE_2` |
| Volume sectors | 428,688 (image whole) | 2,137,376; **the image has 1,012,224** (2,073,034,752 bytes) |
| SYSTEM.CNF | `BOOT2 = cdrom0:\SLPM_650.32;1`, VER 1.04, VMODE NTSC | `BOOT2 = cdrom0:\SLPM_659.82;1`, VER 1.02, VMODE NTSC |
| ELF SHA-256 | `28e9a95f…588e6cba` (matches) | `0d4640f3…ef61c834` (matches) |
| Entry | `0x00100008` | `0x00100008` |
| gp (.reginfo) | **`0x002543f0`** (gpr mask `0xf7fffffe`) | **`0x0020e170`** (gpr mask `0xf7fffffe`) |
| PT_LOAD 1 | file `0x80`+`0x14d000` → `0x100000`, mem `0x448100`, RWX | file `0x80`+`0x106200` → `0x100000`, mem `0x1d57c80`, RWX |
| PT_LOAD 2 | empty (file `0x14d080`+0, `0x548100`, mem 0) RW | empty (`0x1e57c80`, mem 0) RW |
| Loaded image | `0x00100000-0x00548100` (4,489,472 bytes) | `0x00100000-0x01e57c80` (30,768,256 bytes) |
| Sections | `.shstrtab`, empty `.strtab`/`.symtab`, an **unnamed** PROGBITS AWX at `0x100000` size `0x14d000` (code and data together), an unnamed empty AW at `0x548100`, `.comment` (0x2b), `.reginfo` (24) | same shape; unnamed AWX at `0x100000` size `0x106200` |

So there is no separate `.text`: the one executable section covers code and data alike (`image.code` is the whole
file-backed range), and the code/data split has to come from control flow (part C). The large bss of tbg2
(~29 MiB) is memory the program zeroes or uses as heap.

**tbg2's image is trimmed**: the volume says 2,137,376 sectors, the file holds 1,012,224. Everything the game needs
before LBA 1,012,224 is readable (SYSTEM.CNF, the ELF, MODULES), but `NULL.2G` (padding), `DUMMY.DAT` (padding),
**`SOUND.FPD` (LBA 1,837,298, 332,312,576 bytes) and `CDROM.FPD` (LBA 1,999,560, 261,244,928 bytes) lie past the end**.
The game's data packs are therefore not in this image; a complete dump is needed to run tbg2 (or the two `.FPD`
files from elsewhere placed in a folder). `files` marks them, `extract` refuses them.

### IOP modules

Version as `major.minor` in hex digits.

tbg1 (`MODULES/`, 27 IRX):

| File | Module | Version |
|---|---|---|
| AN986.IRX | INET_AN986_driver | 1.01 |
| ILINK.IRX | iLINK_Driver | 2.0a |
| ILSOCK.IRX | iLINK_Socket | 2.03 |
| INET.IRX | INET_service | 1.01 |
| IOPMEM.IRX | (no module info) | — |
| LIBSD.IRX | Sound_Device_Library | 1.04 |
| MCMAN.IRX | mcman_tool | 2.12 |
| MCSERV.IRX | mcserv | 2.0b |
| MCXMAN.IRX | mcxman | 2.01 |
| MCXSERV.IRX | mcxserv | 2.01 |
| MODDELAY.IRX | Midi_Delay_Module | 1.01 |
| MODHSYN.IRX | SPU2_Synthesizer_Module | 1.04 |
| MODMIDI.IRX | Midi_Sequencer_Module | 1.04 |
| MODMONO.IRX | Sequencer_Mono_Module | 1.01 |
| MODMSIN.IRX | Midi_Message_Input_Module | 1.01 |
| MODSEIN.IRX | SE_Sequence_Input_Module | 1.01 |
| MODSESQ.IRX | SE_Sequencer_Module | 1.01 |
| MODSSYN.IRX | SoftwareSynthesizer_Module | 1.01 |
| MSIFRPC.IRX | IOP_MSIF_rpc_interface | 2.04 |
| MTAPMAN.IRX | multitap_manager | 3.01 |
| PADMAN.IRX | padman | 4.02 |
| PPP.IRX | PPP | 1.01 |
| SDRDRV.IRX | sdr_driver | 1.04 |
| SIO2MAN.IRX | sio2man | 2.04 |
| SSD.IRX | ssd | 1.02 |
| USBD.IRX | USB_driver | 2.04 |
| USBMLOAD.IRX | USB_module_loader | 2.01 |

tbg1 `MODULES/IOPRP213.IMG` (129,577 bytes, built 2001-01-17, "ioprp213.img"): SIFCMD (IOP_SIF_rpc_interface 2.06),
FILEIO (FILEIO_service 2.07), CDVDMAN (cdvd_driver 2.10), CDVDFSV (cdvd_ee_driver 2.10), LOADFILE (LoadModuleByEE
2.01), TIMEMANI (Timer_Manager 2.01), ROMDRV (ROM_file_driver 2.01).

tbg2 (`MODULES/`, 24 IRX, plus `VSSVER.SCC`):

| File | Module | Version |
|---|---|---|
| CDVDSTM.IRX | cdvd_st_driver | 2.02 |
| LGDEV.IRX | LgDev_tb_rb_Driver | 1.0b |
| LIBPCM.IRX | PCM Stream_Driver | 1.04 |
| LIBSD.IRX | Sound_Device_Library | 3.03 |
| LIBSND.IRX | libsnd_driver | 1.03 |
| LIBSND2.IRX | Sound_Driver_2 | 1.00 |
| LIBSTM.IRX | libstm | 1.03 |
| MCMAN.IRX | mcman | 2.30 |
| MCSERV.IRX | mcserv | 2.10 |
| MODDELAY.IRX | Midi_Delay_Module | 1.01 |
| MODHSYN.IRX | SPU2_Synthesizer_Module | 1.05 |
| MODMIDI.IRX | Midi_Sequencer_Module | 2.02 |
| MODMONO.IRX | Sequencer_Mono_Module | 1.01 |
| MODMSIN.IRX | Midi_Message_Input_Module | 1.01 |
| MODSEIN.IRX | SE_Sequence_Input_Module | 1.01 |
| MODSESQ.IRX | SE_Sequencer_Module | 1.01 |
| MODSSYN.IRX | SoftwareSynthesizer_Module | 1.01 |
| PADMAN.IRX | padman | 4.22 |
| SDHD.IRX | Sound_Data_HD | 2.02 |
| SDRDRV.IRX | sdr_driver | 4.01 |
| SIO2MAN.IRX | sio2man | 3.01 |
| USBD.IRX | USB_driver | 2.04 |
| USBKB.IRX | USB_Keyboard_Driver | 2.02 |
| USBMLOAD.IRX | USB_module_loader | 2.01 |

tbg2 `MODULES/IOPRP300.IMG` (278,305 bytes, built 2004-08-20, "ioprp300.img … psx_sifdma"): SYSMEM
(System_Memory_Manager 2.03), LOADCORE (Module_Manager 2.06), SIFCMD 2.08, SIFMAN (IOP_SIF_manager 2.04), THREADMAN
(Multi_Thread_Manager 2.03), IOMAN (IO/File_Manager 2.03), MODLOAD (Moldule_File_loader 2.09), FILEIO 2.12, CDVDMAN
2.26, CDVDFSV 2.26, LOADFILE 2.02, TIMEMANI 2.02, ROMDRV 2.01, EESYNC (SyncEE 2.02), SYSCLIB (System_C_lib 2.03),
STDIO 2.03. In both images every module's EXTINFO version equals its `.iopmod` version.

Notes: the architecture list's tbg1 modules miss `ILSOCK`, `IOPMEM`, `MCXMAN`/`MCXSERV`, `MSIFRPC`, `AN986`,
`USBMLOAD` (present on disc; whether the game loads them is for part G/I to find from the ELF's module paths), and
tbg2's `LIBSND`, `LIBSND2`, `SDHD`. tbg2 has no `SSD`/`ILINK`. `MCMAN` differs in name between the discs
(`mcman_tool` vs `mcman`).

## Tests

`qilin_disc_test` (ctest): synthetic ISO (root, a subdirectory, three files), lookups in every spelling, reads by
file and sector, out-of-range reads; 12 kinds of damaged image, a directory loop, a trimmed image; SYSTEM.CNF good
and bad; an EE ELF (one PT_LOAD with bss, `.text`, `.data`, `.reginfo`) parsed and loaded, and 16 kinds of
damaged ELF; identify against a table of two made-up games (right build, the other build, an unknown `--build`,
another version, another PS2 game, a two-byte file with a Unicode name, a missing path, no SYSTEM.CNF, a trimmed image
with only padding past its end (0) and with a needed file past it (2 for every `--build`), a folder whole and missing
a required file, the exact JSON and its escaping); IRX name/version, nameless (0xFFFFFFFF) modules, unterminated names, an EE ELF refused as IRX; an IOPRP
image with EXTINFO dates/versions, four kinds of damage; folder mode and `open_game` on a folder and an `.iso` written
to the temp folder (unknown build refused with serial and hash); argument parsing. Checked warning-free with MSVC
(/W4 /WX) and zig Clang 19 (`-Wall -Wextra -Wpedantic -Wshadow -Werror`, x86_64-linux-gnu and aarch64-macos).

## Open

- tbg2's image is trimmed (above): the `.FPD` packs are missing from it.
- Folder mode has no LBAs; a runtime reading by sector needs the image.
- `info` does not print the `.comment` contents; the ELF has no symbols (both `.symtab` empty).
