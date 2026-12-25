# Tokyo Bus Guide (PS2): roadmap and design targets

The design is [`architecture.md`](architecture.md) (how the PS2 maps onto native code, the parts and their
interfaces). This page holds the targets, the decisions behind them, and the roadmap. Open decisions are marked
**open**.

## Targets

- Both games, Japan: Tokyo Bus Guide (SLPM-65032, 1.04) and Tokyo Bus Guide 2 (SLPM-65982, 1.02), each a game of its
  own (`tokyobus_tbg1`, `tokyobus_tbg2`) built from the player's disc, sharing the runtime, renderer and menu.
- 64-bit Windows, Linux and macOS on x86-64 and ARM64; the iPad through the macOS download, as Toy Commander has it.
  The low-end reference is a Raspberry Pi 4 (measure, don't promise).
- Full speed at the games' own frame rate on the low-end reference; then enhancements (below), all optional and off in
  the `original` preset.

## Decisions

- **Static recompilation only**, for every processor: the EE lifted to C++, the VU microprograms translated at build
  time and matched by content hash at upload (an unknown program stops the game with its hash), the IOP replaced by
  native services speaking its SIF RPC protocols. No interpreter, JIT or emulator, not as a fallback.
- **No BIOS.** The EE kernel's syscalls and the IOP's modules are native; the player needs only their disc.
- **Vulkan 1.3 only**; the GS drawn natively from GIF packets, its 4 MiB local memory kept for uploads, readbacks and
  CLUTs.
- **Settings, not platform branches**: one `tokyobus.ini` (`docs/settings.md`); a preset picks the enhancements
  (`original`, `low-end`, `desktop`), every key overrides it.
- **Enhancements:** render resolution 1x-4x (and "as the window holds"); widescreen by widening the projection (16:9,
  16:10, 21:9, 32:9, auto), with the HUD kept in the middle 4:3 by default; anisotropic filtering; SMAA; FSR 1;
  texture packs keyed by the GS texture's contents. **Open:** how the renderer tells the HUD's 2D from the 3D on the
  GS (no separate 2D API as on the PS3), which decides whether `hud = edges` can work.
- **Frame rate:** the games' own, or 60 throughout for tbg2 (`game_frame_rate`, by the game's own frame-rate setting);
  tbg1 steps everything a fixed amount a picture and keeps its own (docs/machine.md, "Frame rate"). Above 60 and
  interpolation: open (both games' pictures are tied to the vertical blank).

## Roadmap

1. Bring-up (now): the scaffold, host layer, settings and menu, launcher and CI (part A); the disc, ELF and `qilin`
   command line (B); the EE decoder, control flow and lifter (C) with the runtime's semantics checked by a difftest
   (D); the VU translator (E).
2. The machine boots: kernel, threads, DMAC, VIF, INTC, timers (I), the IOP services for the disc, pads and memory
   card (G), to the first GS frame (F).
3. The title screen and menus of both games, with sound (H) and the streamed music.
4. Driving: a route played through on each game; the IPU's films if the games use them (`QILIN_FFMPEG`, off now).
5. 0.x releases of the downloads as each game becomes playable; 1.0.0 when both are.

## Later

Wanted, and what each takes:

- **A graphics card that is lost** (a driver update or reset): the game ends with the reason. Going on takes making
  the device, the display, the menu's pictures and the GS renderer anew, with the drawn targets' newer pages lost (local
  memory has what was written back), and a switch that pretends the loss to test it.
- **Touch controls** on Android and the iPad: pedals as analog buttons, steering by a drag, doors, indicators, Start and
  the camera, fed into the pad's state; a layout for each game, and an editor or at least a size.
- **The menu in the player's language**: about 140 texts, each through a table, in the languages the launcher has; the
  Android app's own texts moved to `strings.xml` with them.
- **At most 30 pictures a second while a phone is hot**: Android's thermal status, read once a second, and the display
  showing every other picture while the game keeps its speed.
- **Brightness, contrast, gamma, saturation and a colour blindness aid**: a last pass in the shared display code.
- **Sound: a night mode, mono for one ear, balance**: three steps at the end of the mixer, and their settings.
- **A guest thread that only waits for a flag** keeps a processor core busy (docs/machine.md): the recompiler would have to
  prove such loops (they read, compare and branch, nothing else) and wait for the next interrupt there. It changes when
  interrupts are taken, so it wants both games compared, frame by frame, before and after.
- **Jump tables' bounds** (`recomp/src/ee_cfg.cpp`, `read_table`): take an `sltiu` for a table's bound only where a branch
  on its result leaves the line, and stop at a call. Wants both discs lifted before and after, and the functions compared.
