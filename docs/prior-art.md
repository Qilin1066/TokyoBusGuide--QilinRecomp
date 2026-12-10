# Prior art

## 1. The sister projects (ours)

- **RidgeRacer7--QilinRecomp** (PS3): this repository's seed. Its host layer, settings, F1 menu, pause, texture packs,
  fault reporter, trace, player kit, CI and scripts were carried over and renamed; its PPU/SPU lifter, difftest and
  `kernel_sched` thread model are the pattern for the EE lifter and the machine.
- **ToyCommander--QilinRecomp** and **18Wheeler--QilinRecomp** (Dreamcast): the model for an older console with a
  fixed-function GPU drawn with Vulkan; Toy Commander holds the players' launcher's master copy, including several
  games in one download, which this project uses.

## 2. PS2 static recompilation by others

- **ps2recomp** (a PS2 static recompiler published on GitHub): known to exist. **Its licence has not been checked and
  its code has not been read**; nothing here comes from it. Before anyone reads it, check its licence and record it
  here.
- Emulators (PCSX2, Play!, and others) are GPL or otherwise not ours: they may be run as a behaviour reference, never
  read.

## 3. The PS2

Public hardware documentation is used: the MIPS R5900 / EE core manuals' instruction set (MMI, COP1, COP2 macro
mode), the descriptions of the DMAC, VIF, GIF, GS registers and SPU2 that are publicly documented, and GNU binutils
(`mips-linux-gnu-objdump`) as a tool to check the decoder against.
