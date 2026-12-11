# Architecture and work split

Static recompilation of two PlayStation 2 games (Japan, both from the SuperLite 2000 series):

| Key | Game | Serial | Boot ELF | ELF SHA-256 |
|---|---|---|---|---|
| `tbg1` | Tokyo Bus Guide: Kyou kara Kimi mo Untenshu (SuperLite 2000 Vol. 5) | SLPM-65032, VER 1.04 | `SLPM_650.32` (1,364,528 bytes) | `28e9a95f45bc670f176e73215541ed2b8ab12088c32fd12145d285aa588e6cba` |
| `tbg2` | Tokyo Bus Guide 2 (SuperLite 2000 Vol. 41) | SLPM-65982, VER 1.02 | `SLPM_659.82` (1,074,224 bytes) | `0d4640f3131ad1b778d944bd11bd68bfc9371d195a786363691498f3ef61c834` |

Both ELFs: entry `0x100008`, one RWX `PT_LOAD` at `0x100000` (tbg1: file `0x14d000`, memory `0x448100`; tbg2: file `0x106200`, memory `0x1d57c80`), no symbols, `.reginfo` present. Both discs are plain ISO9660 (`SYSTEM.CNF`, `MODULES/*.IRX`, an `IOPRP*.IMG`). tbg1 has a file tree (`SOUND/BGM/*.INF` streamed music, `.VAG`/`.VAC` sounds, per-route folders); tbg2 packs its data into `CDROM.FPD` and `SOUND.FPD` (plus padding files `NULL.1G`, `NULL.2G`, `DUMMY.DAT`). IOP modules both load: `LIBSD`, `SDRDRV`, `MODHSYN`/`MODMIDI`/`MODSESQ`/... (the standard sound synth), `PADMAN`, `MCMAN`/`MCSERV`, `SIO2MAN`, `USBD`; tbg1 also `ILINK`, `INET`, `PPP`, `MTAPMAN`, `SSD`; tbg2 `CDVDSTM`, `LIBSTM`, `LIBPCM`, `LGDEV`, `USBKB`.

Base: this repository was seeded from RidgeRacer7--QilinRecomp (PS3): its host layer (`host/`), settings, F1 menu, pause, texture packs, player kit and launcher (Toy Commander's master copy), CI and tools. Its PS3-specific code was removed (read it in place when a pattern is wanted). `host/` is now one copy shared with the Dreamcast projects, Toy Commander's the master (`docs/shared-code.md`, `tools/shared/`), built by `host/host.cmake`. The Dreamcast projects (`ToyCommander--QilinRecomp`, `18Wheeler--QilinRecomp`) are the model for an older console with a fixed-function GPU.

Requirements are the sister projects' (see `CLAUDE.md`): C++23, Vulkan 1.3 only, **static recompilation only** (no interpreter, JIT or emulator at run time, not for the EE, not for VU microcode, not for the IOP), fail loudly, nothing from emulators' source (PCSX2 is GPL: run it as a behaviour reference, never read it), no game data in the repository, Windows/Linux/macOS on x86-64 and ARM64.

## How the PS2 maps onto native code

- **EE (R5900)**: lifted at build time from the boot ELF into C++ (`qilin lift`), one C++ function per guest function, against `runtime/include/qilin/rt/ee.hpp`. 128-bit GPRs, MMI, the non-IEEE FPU and COP2 macro mode are inline helpers in `runtime/include/qilin/rt/ee_*.hpp`.
- **VU0 / VU1 microcode**: translated at build time. Microprograms are found in the ELF (VIF `MPG` packets in DMA chains and data) by `qilin vu`, and each distinct program is translated to C++ (`vu_<hash>.cpp`). At run time an `MPG` upload is matched by content hash to its translation; an unknown program stops the game loudly with the hash.
- **IOP**: not executed. Its modules are replaced by native code speaking their SIF RPC protocols (high-level emulation of the *services*, not of the CPU): `sceCd*`, file I/O, `padman`, `mcman`, `libsd` and the synth modules, `libstm`/`cdvdstm` streaming. The IRX files are only identified (by name and version) to choose behaviour.
- **GS**: GIF packets (PACKED, REGLIST, IMAGE) are parsed natively and drawn with Vulkan 1.3 (`tokyobus/src/gs_*`), with the GS's 4 MiB local memory kept for texture uploads/readbacks and CLUTs, and render targets upscaled (1x-4x+), widescreen by projection.
- **SPU2**: voices (VAG ADPCM), envelopes, reverb, and the streamed sound mixed natively to `host/` audio.
- **Kernel**: EE kernel syscalls (threads, semaphores, interrupt handlers, alarms, DMA/INTC handlers, `SetGsCrt`, `sceSif*`) provided natively. Guest threads are host threads, one running at a time (RR7's `kernel_sched` model).
- **DMAC / VIF / GIF / timers / INTC / IPU**: native, in `tokyobus/src`.

## Ownership (one owner per directory or file; edit others' files only where this table says)

| Part | Files | CMake fragment |
|---|---|---|
| A. Scaffold, host, settings, menu, launcher, CI, docs, scripts | top-level files, `.github/`, `host/`, `tools/` (but `tools/check/verify_ee_decoder.py`), `tokyobus/src/{settings,menu,pause,texture_packs,fault,trace,host_profile}.*`, `tokyobus/tests/settings*`, `README.md`, `CLAUDE.md`, `CHANGELOG.md` | `CMakeLists.txt`, `cmake/parts/00-base.cmake`, `cmake/parts/90-tests-host.cmake` |
| B. Disc, ELF, identify, `qilin` command line | `recomp/src/{iso,cnf,ps2elf,identify,irx,main,command}.*`, `recomp/tests/disc_*` | `cmake/parts/10-tools.cmake` (creates `qilin_recomp`, `qilin`) |
| C. R5900 decoder, control flow, lifter | `recomp/src/{ee,ee_cfg,ee_lift}.*`, `tools/check/verify_ee_decoder.py`, `recomp/tests/ee_*` | `cmake/parts/11-ee.cmake` |
| D. EE runtime semantics + reference + difftest | `runtime/include/qilin/rt/ee_*.hpp`, `runtime/src/*` (not `report.cpp`), `recomp/tests/ee_difftest/` | `cmake/parts/20-runtime.cmake` (creates `qilin_rt`) |
| E. VU microcode: decoder, finder, translator, VU runtime | `recomp/src/{vu,vu_find,vu_lift}.*`, `runtime/include/qilin/rt/vu*.hpp`, `recomp/tests/vu_*`, `tokyobus/src/vu*.*` | `cmake/parts/12-vu.cmake` |
| F. GS and its Vulkan renderer | `tokyobus/src/gs*.*`, `tokyobus/src/gif*.*`, `tokyobus/tests/gs_*` | `cmake/parts/31-gs.cmake` |
| G. IOP services, SIF, CD/DVD, pad, memory card | `tokyobus/src/{sif,iop,cdvd,fileio,pad,memcard}*.*`, `tokyobus/tests/iop_*` | `cmake/parts/32-iop.cmake` |
| H. SPU2 and the sound modules | `tokyobus/src/{spu2,sound,synth,stream}*.*`, `tokyobus/tests/sound_*` | `cmake/parts/33-sound.cmake` |
| I. Machine: kernel, threads, DMAC, VIF, INTC, timers, IPU, main loop, game executables | `tokyobus/src/{machine,kernel,thread,dmac,vif,intc,timer,ipu,main,bus}*.*`, `tokyobus/tests/machine_*` | `cmake/parts/30-machine.cmake` (creates `tokyobus_machine`), `cmake/parts/40-game.cmake` |

Fragments are included in name order by the top-level `CMakeLists.txt`; a fragment may `target_sources` into a target a lower-numbered fragment created. `qilin_warnings` (INTERFACE) and `QILIN_WERROR` come from `00-base`.

## Interfaces between the parts

- `runtime/include/qilin/rt/ee.hpp` (written first; change only with C, D and I agreeing): `Cpu`, `U128`, `Vf`, `Bus`, `load<T>`/`store<T>`, `call_indirect`.
- **Lifted code** (C writes it): `void ee_XXXXXXXX(qilin::rt::ee::Cpu&)` per function, files `ee_NNN.cpp`, and `ee_functions.cpp` with `extern const qilin::rt::ee::FunctionEntry kEeFunctions[]` (`{uint32_t address; GuestFn fn;}`, address order) and `kEeFunctionCount`. Lifted code calls helpers named `qilin::rt::ee::<op>(...)` from `ee_*.hpp` (D) for anything beyond plain integer C++: MMI (`ee_mmi.hpp`), FPU (`ee_fpu.hpp`), COP2 macro (`ee_cop2.hpp`), multiply/divide pipelines (`ee_muldiv.hpp`). C and D agree each helper's name and signature in `ee_ops.md` (D's file, `docs/ee-ops.md`) and D writes the helpers; C may add a declaration-only stub there to unblock itself.
- **VU translations** (E): `void vu1_<hash>(qilin::rt::vu::Vu&, uint32_t start_pc)` and a table `kVuPrograms[]` (`{uint64_t hash; unsigned unit; uint32_t size; fn}`); `qilin::rt::vu::Vu` in `runtime/include/qilin/rt/vu.hpp` holds VF/VI/ACC/Q/P/I/flags and the unit's data memory (VU0 4 KiB, VU1 16 KiB). XGKICK calls `Vu::xgkick(Vu&, uint32_t addr)` — a hook the machine sets to hand GIF packets to the GS (F) via PATH1.
- **GS** (F) exposes `tokyobus/src/gs.hpp`: `class Gs` with `write_privileged(addr, value)`, `read_privileged`, `gif_path(int path, std::span<const U128> qwords)` (PATH1/2/3 transfers), `vsync()` (present), `local_memory()` and readback for `BITBLTBUF` host-local transfers. Owns its Vulkan objects through `host/`.
- **IOP services** (G, H) expose `tokyobus/src/iop.hpp`: `sif_rpc_bind`, `sif_rpc_call(server_id, fn, send, receive)` dispatching to registered native servers (`IopServer` with id and handler), `sif_set_dma` for SIF DMA, and `load_module(name, args)` (`LoadModule`/`sceSifLoadModule` by path: known modules are accepted and start their native server; unknown ones stop the game with the name).
- **Machine** (I) owns `Bus`, the hardware register map (it routes GS privileged registers to F, VIF/VU memory to E's runtime, SIF registers to G), kernel syscalls (number table in `tokyobus/src/kernel_syscalls.cpp`), the threads, and `main`.

## Build products

- `qilin` (the tools): `info`, `files`, `irx`, `insns`, `cfg`, `lift`, `vu` on a disc image (`.iso`) or extracted ELF.
- `qilin lift <iso> --out <gen>` writes the EE translation; `qilin vu <iso> --out <gen>` the VU translations; the game key is chosen by the ELF's SHA-256.
- `tokyobus_tbg1`, `tokyobus_tbg2`: the games, each from `QILIN_GEN_DIR_<KEY>`; the launcher picks the game from the disc it is given.
