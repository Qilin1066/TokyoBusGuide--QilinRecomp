# VU0/VU1 microcode (part E)

The vector units' microprograms are translated to C++ at build time, like the EE's code: nothing interprets VU
code at run time. `qilin vu <game> --out <dir>` finds the programs in the game, translates each to
`vu<unit>_<hash>.cpp`, and writes `vu_programs_table.cpp` (`kVuPrograms[]`, `kVuProgramCount`). At run time
`tokyobus/src/vu_programs.*` matches what the VIF uploaded to a translation by content and runs it.

Files: `recomp/src/vu.*` (decoder, disassembler), `recomp/src/vu_find.*` (finder, `qilin vu`),
`recomp/src/vu_lift.*` (translator), `runtime/include/qilin/rt/vu.hpp` (state, program table entry, hash),
`runtime/include/qilin/rt/vu_ops.hpp` (what translated code calls), `tokyobus/src/vu_programs.*` (run-time glue),
`recomp/tests/vu_test.cpp`, `recomp/tests/vu_programs_test.cpp`, `recomp/tests/vu_difftest/`, `cmake/parts/12-vu.cmake`.

## Where the programs are (measured)

| Game | Programs | Form | Where | Sizes (instructions) |
|---|---|---|---|---|
| tbg1 | 1 | raw microcode, uploaded by a generic routine that builds `MPG` commands at run time | ELF `0x001a7280-0x001a9b80` (file offset `0xa7300`) | 1312 (10,496 bytes) |
| tbg2 | 5 | complete DMA packets: an `end` tag (qwc 0x112-0x141), then `NOP`, `MPG` x3 (256 + 256 + rest instructions at 0x000, 0x100, 0x200) | ELF `0x001d5e00`, `0x001d7220`, `0x001d83c0`, `0x001d94f0`, `0x001da700` | 640, 560, 546, 574, 578 |

- All six are VU1 programs (each is bigger than VU0's 512-instruction micro memory, and they `xgkick`).
- **VU0 micro mode is not used by either game**: no `vcallms`/`vcallmsr` in either ELF, no other `MPG` packet, no
  other cluster of VU code. VU0 is used in macro mode (COP2) only, which is part D's (`ee_cop2.hpp`).
- **Nothing comes from the disc files** as far as they can be read: `qilin vu --scan-disc` finds no VU code in any of
  tbg1's files (the boot ELF aside). tbg2's image here is trimmed (2,073,034,752 bytes): `CDROM.FPD` (LBA 1999560)
  and `SOUND.FPD` (LBA 1837298) lie past its end and can't be scanned from it. The upload paths found in both
  ELFs' code (tbg1's uploader, tbg2's five packets) point at the ELF's own programs; compressed microcode in a packed
  archive would be invisible to a scan anyway, and an unknown upload stops the game with its hash, so a program from
  the disc would show at once.
- tbg1's uploader (EE `0x167640`) is called from `0x1678d0` with the blob's start (`0x1a7280`), its length in
  instructions (`(0x1a9b80 - 0x1a7280) >> 3` = 1312) and load address 0 (`por a2, zero, zero`); it sends `ref`
  tags of 128 qwords each carrying `MPG` of 256 instructions at 0, 0x100, ... So the program's load address is 0, as
  the finder assumes for raw code.
- Identity: 64-bit FNV-1a over the load address (4 bytes LE) then the instruction bytes
  (`rt::vu::program_hash`). tbg1: `bbc580c3cfefb36d`. tbg2: `3aa75f45f51a9df9`, `46499990ea8d8cc6`, `345bf7d0524f24d1`,
  `25a0bef16c1964a2`, `c40bbaee836a6978`.

All six translate (tbg1: 210 entries, 202 KB of C++; tbg2: 76-81 entries, 77-84 KB each) and the generated files
compile warning-free at -O2 with Clang 19 (zig, x86-64 Linux and ARM64 macOS, `-Wall -Wextra -Wpedantic -Wshadow
-Werror`); the same generator's output compiles under MSVC /W4 /WX in the difftest. No undefined instruction in any
of them.

## The finder (`vu_find.cpp`)

1. **DMA packets with VIF `MPG`**: at every 16-byte boundary, a plausible DMA tag (reserved bits clear, qwc > 0);
   for `cnt/next/call/ret/end` the VIF stream is the tag's upper half then the qwc quadwords after it, for
   `ref/refe/refs` the upper half then qwc quadwords at the tag's address. The stream is parsed command by command
   (NOP, STCYCL, OFFSET, BASE, ITOP, STMOD, MSKPATH3, MARK, FLUSH/E/A, MSCAL/MSCALF/MSCNT, STMASK, STROW, STCOL, MPG,
   DIRECT/DIRECTHL, UNPACK with the STCYCL fill rule) and must end exactly at the packet's end. Each MPG's
   instructions must decode and the program must have an E bit. Contiguous MPGs of a packet are one program; MSCAL
   immediates in the packet become entries.
2. **Raw microcode**: clusters (>= 16) of 8-aligned VU NOP pairs (`8000033c` / `000002ff`, any flag bits) not inside
   a packet already found, extended both ways over instructions that decode (stopping at all-zero pairs), then cut
   at the addresses the EE code builds with `lui` + `addiu/ori` (the uploader's start and end). Load address 0.
3. Duplicate programs (same hash) are listed once.

A naive scan for the `MPG` byte (0x4A) is useless on the PS2: COP2 macro instructions (`vmul`, `vadd`...) are
`0x4A......`/`0x4B......` words, so code matches everywhere; the packet parse is what makes the finder exact.

## Translation (`vu_lift.cpp`)

One function per program: `void vu1_<hash>(qilin::rt::vu::Vu& vu, uint32_t start)`, `start` an absolute
instruction index (MSCAL's immediate).

- **Entries**: the load address; the instruction after each end's delay slot (where MSCNT and the next MSCAL
  usually start); every branch target; every instruction after a branch (fall-through, BAL/JALR return points).
  A switch at the top dispatches `start`; JR/JALR go back through it (`start = vi & mask; goto dispatch`). An
  address with no entry stops the game (`unknown_entry`, with the hash); `qilin vu --all-entries` makes every
  instruction an entry if a game ever needs it (neither does so far: unknown starts are fatal, so it would show).
- **Blocks**: from each entry, straight-line C++ up to: a branch (its delay slot inlined, then the jump), an end (E
  bit: the next instruction, then `vu.tpc = next;` and the way out), or the next entry (an explicit `goto`). A delay slot
  that is also an entry is emitted twice (inline and as its own block). Running past the program, a branch in a
  delay slot, an E bit on or in a branch's slot are emitted as `bad_instruction` stops (none occur in the games).
- **One instruction**: the upper op's result is computed from the old registers (`const op::V u = ...`), the lower
  op runs (reading the old registers), then the upper's fields are stored (`vfN = op::put<D>(vfN, u)`: the upper wins
  when both write the same register); `loi` sets I after the upper op (an upper op in the same instruction reads the
  old I). Writes to vf0/vi0 are dropped (the upper op still sets flags). Every op is an inline helper from
  `vu_ops.hpp` that takes registers by value and returns its result, the dest mask a template argument.
- **Registers in locals**: every register the program names (VF, VI, ACC, Q, P, I, R, MAC, status, clip, and the
  cycle count, data memory's base and size) is a local of the program's function, loaded from `vu` at its top, so
  the compiler keeps them in host registers across the whole program, loops and JR/JALR included (the dispatch
  switch is inside the function). They go back to `vu` (only those the program ever writes) wherever the function
  leaves or hands `vu` to a call: the end (E bit, `L_exit`), a start or jump with no entry (`L_unknown`), a stop
  (`L_bad`), XGKICK (the GIF's hook gets `vu`: it reads data memory only, but nothing it is given is stale) and a
  patched branch's look-up. Nothing else can see them while a program runs (the VIF waits for it; VU0's registers
  are COP2's), so the timing semantics below are unchanged: Q/P land, flags are snapshot and branches read VI at the
  same points, in locals instead of `vu`. vi0 is the constant 0; vf0 is read from `vu` and never written. Data
  memory goes through its own base pointer (a store there could otherwise alias any register held in `vu`, which is
  what kept the compiler from keeping registers in registers before). tbg2's street program took 52% of the VIF1
  thread (63% with its out-of-line helpers) before; with this and the VIF's unpack fast path the street runs at the
  game's own 30 frames a second (docs/machine.md). Replays of 4,000 recorded tbg2 runs and 2,000 tbg1 runs
  (TOKYOBUS_VU_RECORD from the build before) give the same registers, data memory and XGKICKs bit for bit.
- **Cycle count**: each block adds its scheduled cycles to the cycle count (`vu.cycles`, for the machine's timing).
- **Flags only where read** (`flag_liveness`): a backward dataflow over the instructions finds, for each FMAC op,
  whether its MAC or status result can be read before the next FMAC op overwrites it. Reads are FMAND/FMEQ/FMOR
  (MAC), FSAND/FSEQ/FSOR/FSSET (status), and the delayed snapshots the schedule takes for them (gathered by
  planning every block once). The status is never killed (its sticky bits accumulate), MAC by every FMAC op. Every
  instruction leads to the next; a branch's delay slot also to its targets (every entry for JR/JALR and patched
  branches); an E bit's slot to the program's end, where the flags count as read unless `qilin vu` finds no
  FM*/FS* instruction in any of the game's programs (`VuLiftOptions::mac_live_at_exit`/`status_live_at_exit`).
  Ops whose flags are dead are emitted as `op::add<D, false>` etc. tbg2: no program reads a flag, so none of its
  FMAC ops (106-125 per program) computes them; tbg1 reads MAC (three FMAND) and keeps them where they reach.

### Timing semantics modelled (and why)

The VU is a pipelined in-order machine; code written for it relies on some of its timing. The translator schedules
each block statically, from its entry, with the pipeline empty at the entry:

- **Issue cycles**: one instruction per cycle; an instruction stalls until the VF fields it reads are written
  (FMAC and lower-unit VF results land 4 cycles after issue; per field, as the hardware checks fields); DIV/SQRT/RSQRT
  stall while the divider is busy, EFU ops while the EFU is busy; WAITQ/WAITP stall until the result is there.
  Integer ops and VI reads do not stall.
- **Q and P latency** (DIV/SQRT 7, RSQRT 13; ESADD 11, ESUM/ESQRT/ERCPR 12, ERSADD/ELENG/ERSQRT 18, ERLENG 24,
  ESIN 29, EEXP 44, EATAN* 54 cycles): the result is computed at issue into a local and stored to Q (with the status
  I/D bits) or P just before the first instruction issued at or after its completion, or at WAITQ/WAITP. So an
  instruction reading Q while a DIV is in flight reads the previous Q, as software-pipelined code expects.
- **MAC / status / clip flags**: FMAC ops and CLIPW write their flags with their result, 4 cycles after issue, in
  issue order. The lower unit's flag operations act at their own issue cycle: the reads (FSAND/FSEQ/FSOR,
  FMAND/FMEQ/FMOR, FCAND/FCEQ/FCOR/FCGET) see the registers as they are then, and FSSET and FCSET change them then,
  as do the divider's I/D bits when Q lands. So an upper write still in flight (the instruction's own upper op
  included) is not seen by a read and lands *after* a set:
  - a read sees the flags from before the earliest write in flight, but after any FSSET/FCSET or Q since;
  - FSSET under an FMAC op in flight: the op's sticky bits are set again when it lands (`fsset 0` does not clear them);
  - FCSET under a CLIPW in flight: the judgement shifts in after the set, so the set value moves up six bits and the
    judgement is the low six. tbg1's clipper relies on it: it writes a new corner's `clipw` at 0x0608, `fcset 0` at
    0x0620 and `fcget` at 0x0628, and stores what fcget gives as the corner's clip code. Applied in program order
    (the set last) the code was always 0, so corners made by clipping one plane were never clipped against the next,
    and the street drew as streaked slabs reaching across the screen (fixed 2026-12-23).
  The translator models this by making such a write *land late*: an upper op that something reads or sets under
  while it is in flight computes its flags into locals (`fm<j>`/`fs<j>`, or the judgement into `fc<j>`), which go
  into the registers just before the first instruction issued at or after its landing cycle (or at the block's
  end); a later write of the same flags issued before that lands late too, so writes keep their order. Every other
  write goes straight to the registers (the common, padded case costs nothing). The difftest's reference
  (`ref.cpp`) keeps every upper flag result in flight for its 4 cycles, and its hand-written cases (an FSSET under
  an FMAC op, a status read after FSSET or a clip read after FCSET under a write in flight, the divider's I bit
  landing under an FMAC op) each check the vi1 the model gives; program-order application gets all four wrong.
- **Block boundaries**: the schedule restarts at each entry and whatever is pending (Q, P) lands at the block's
  end. This is exact when a block boundary is preceded by enough cycles (the usual case: loops are longer than the
  latencies, and code waits before branching on flags); it is the one simplification of the model, and the
  difftest's reference states the same rule.
  `qilin vu` measures it (2026-12-23): for every edge into an entry it schedules the successor again with the
  predecessor's pipeline (VF fields, the divider and EFU busy, Q/P and flag results in flight) and reports the reads
  of Q, P, the status's I/D bits, MAC/status or clip (and FSSET/FCSET) made before such a result lands, which the
  translation gives the new value, and the stalls the successor makes on VF results in flight, which cost cycles
  only (the cycle count isn't used by the machine). A patched branch's edges go to the targets the game writes; a
  JR/JALR with anything in flight is scanned against every entry. Measured: tbg1 56 edges with a result in flight,
  **no** value hazard, 14 stalls (42 cycles), one JR with nothing it could misread at any entry; tbg2's five programs
  10-17 edges each, no value hazard, at most one 2-cycle stall. A program with a value hazard stops `qilin vu` with
  the list rather than being translated wrongly. The difftest's directed cases carry a DIV's I bit and an FMAC op's
  sticky status across a boundary, read once they have landed.
- **The integer branch rule**: a conditional branch or JR/JALR reads VI as the instruction just before left it
  (`VuLiftOptions::branch_reads_old_vi = false`). The alternative (the branch sees the VI from before the previous
  instruction's write) is implemented behind that option, but both games contradict it: tbg1's program dispatches
  with `ilw.x vi1, n(vi15)` immediately followed by `jr vi1` / `jalr vi7, vi1` (7 sites) and tbg2's clip tests are
  `fcor vi1, imm` immediately followed by `ibne vi1, vi0` (6 sites per program); both only work if the branch sees
  the new value. *Open*: confirm against the real machine (PCSX2 as a behaviour reference: run, don't read).
- **Not modelled**: the M bit (VU0 interrupt permission: VU0 micro mode is unused), the D/T bits (debug breaks: off
  unless the game enables them in FBRST; they are ignored), XGKICK's transfer running in parallel (the packet is
  handed to the GIF at once, so data memory must not be changed under a kick in flight: the hardware forbids it
  too), VU0/VU1 running in parallel with the EE (programs run synchronously when started; the machine decides).

Measured on the games' programs (`qilin vu` prints it): tbg1 has one FCSET under a CLIPW in flight (0x0620,
above) and 1 flag read that sees an older value (a `clipw`
three instructions before an `fcget` at 0x1fb8, in the vertex loop of the entry at 0x1f40; *open*: whether the
hardware gives that read the new judgement, the pictures look right either way so far), tbg2 none; no Q/P read before its result lands
(the programs `waitq` or are padded); 37 branches read a VI written by the instruction just before them (7 in tbg1, 6 in each of tbg2's programs: see the branch rule). The late-landing model (2026-12-23) changes neither game's behaviour: tbg2's five
translations are byte for byte the same, and tbg1's two sites compute what they did. The EFU (P) sets no flag.

## Arithmetic (`vu_ops.hpp`)

The VU's floats are not IEEE: exponent 255 is an ordinary exponent (no infinities, no NaNs), exponent 0 is zero
(no denormals: they read as zero). The core is part D's `vu_float.hpp` (`qilin::rt::vuf`), the one the EE's FPU
and COP2 macro mode use too, so micro and macro mode agree bit for bit (docs/ee-ops.md, "Float model"): results are
truncated; in add/sub the smaller operand is aligned to the larger one's ulp with the shifted-out bits dropped (so
`1 - 2^-24` is 1, `1 - 1.5*2^-23` is `1 - 2^-23` = `0x3f7ffffe`, where exact arithmetic truncated would give `0x3f7ffffd`); overflow gives +-max (`0x7fffffff`) with O, underflow +-0 with U
(and Z); `madd/msub` truncate the product, then the sum (the product's overflow carries into O); DIV by zero gives
+-max with D (0/0: I), SQRT/RSQRT of a negative use the magnitude and set I, RSQRT is `a / sqrt(b)` with both steps
truncated. MAX/MINI compare the bits as signed magnitudes (-0 < +0), FTOIn truncate and saturate, ITOFn truncate.
`vu_ops.hpp` maps each result to the MAC/status nibbles (Z, S from the value; U, O from the core). The EFU functions
(sin, atan, exp, ...) are not in the core: they are computed in double and truncated (the hardware's own polynomial
approximations are not reproduced bit for bit: *open*, compare with a capture of real results if anything visible
depends on it). `RNEXT`'s generator is a 23-bit shift register (taps 4 and 22, *a stated reading*: neither game uses
RNEXT/RINIT/RXOR/RGET).

Flags: MAC is four nibbles (Z, S, U, O; x the high bit of each), only for the dest fields; the status flag's
Z/S/U/O are the ORs, its sticky bits OR in; I/D come from the divider, with their sticky bits; CLIP shifts six bits
(+x -x +y -y +z -z against |w|) into its 24 bits.

**Registers by value** (`op::V`): an SSE2 register on x86-64, the four words elsewhere (ARM64: the compiler keeps
them in registers just the same). Under SSE2 `put` (a masked blend), `bc`, `lane`, `mr32`, `abs`, `max`/`mini` (the
sign-magnitude order as a signed compare: `x ^ ((x >> 31) & 0x7fffffff)`), `ftoiN` (zeros and denormals to 0,
exponent + N >= 158 saturated by the sign, the rest scaled by 2^N and truncated by the host, both exact there),
`itofN` (integers below 2^24 in magnitude convert exactly; others take the model) and `clip` work on whole
registers; the portable versions do the same one component at a time. The exact model of add/sub/mul/madd/msub is
out of line (`op::exact`): it runs for about 3% of tbg2's ops, and inline it made the program's function big.

**Fast path** (`vu_fast.hpp`, `vuf::fast`): add, sub, mul, madd and msub first try four lanes at once on the
host's own floats and fall back to the exact model above when any lane is outside the domain where the two agree
bit for bit. Each lane in doubles: a product of two 24-bit mantissas is exact in a double, then truncated to 24 bits
by masking (round toward zero); for add/sub the smaller exponent's operand first has the bits below the larger
one's ulp cleared (the hardware's alignment), then the sum is exact in a double and truncated the same way. A lane
is accepted only if no input has exponent 255 and the result is 0 or 2^-126 <= |r| < 2^128 (no overflow, underflow
or denormal), so O and U are clear and Z/S come from the bits. SSE2 on x86-64; elsewhere (ARM64) the same steps
one lane at a time in portable C++. madd keeps the product in a register between the two steps. `put`, `bc` and
`splat` move whole 16-byte registers under SSE2 (a vector load right after four word stores can't be forwarded).
`QILIN_VU_NO_SIMD` turns SSE2 off, `QILIN_VU_EXACT_ONLY` the fast path. tbg2's ops take it about 97% of the time.

**Part D**: `vu_ops.hpp` uses `vu_float.hpp` (`vuf::add/sub/mul/div/sqrt/rsqrt/to_int/from_int/bit_key/pack`,
`Res{v, flags}` with O/U/D/I). Nothing else is needed from D. The difftest's reference implements the same model
separately, on doubles.

## At run time (`tokyobus/src/vu_programs.*`)

`VuUnits` owns both units' state (`rt::vu::Vu`), data memory (VU0 4 KiB, VU1 16 KiB) and micro memory (4/16 KiB),
and is built with the game's `kVuPrograms`. The machine (part I) wires its ports (`Ports::vu_data`, `vu_code`,
`vu_run`, `vu_code_written`, `vu_tops` in `machine.hpp`) to `data()`, `code()`, `run()`, `code_written()`,
`tops()`, and sets `VuUnits::gif` to hand XGKICK's packets to the GS by PATH1.

- MPG writes micro memory (the VIF writes it and calls `code_written`, or calls `upload`); either bumps the unit's
  generation (`upload` only if the bytes changed: the same program uploaded every frame costs nothing).
- MSCAL/MSCALF (`run(unit, pc)`) and MSCNT (`run(unit, kVuRunContinue)`: from `tpc`) find the translation whose
  instructions are what micro memory holds over its range and that contains `pc`: the last match is cached until
  micro memory changes; otherwise every candidate's words are compared (`memcmp` of at most a few KiB).
- An unknown program stops the game: `rt::fatal` with the uploaded run of instructions around `pc`, its hash (as
  `qilin vu` names programs) and its load address.
- XGKICK on VU1 hands the GIF the data memory from the kicked quadword to the end (PATH1 stops at its EOP).
- VU0: the same machinery, but no VU0 program exists in either game; a VU0 MSCAL would stop the game as unknown.
  If one ever appears, VU0's registers in micro mode are COP2's (`ee::Cpu::vf/vi/vacc/...`): the machine would
  copy them to and from `vu(0)` around the run (*open*, not needed now).

## Branches the game patches

tbg1 rewrites one instruction of its VU1 program before each `MSCAL 0x2fd`: the EE (0x161dd8) builds a VIF `MPG`
of one instruction at 0x2fe whose lower word is `B (target - 0x2ff) & 0x7ff` (upper `NOP`), the target loaded from
a table indexed by a render mode (0x1c5da0: 0x300, 0x3b1, 0x352, 0x3e0). The ELF's program holds `B 0` there. So
micro memory never matches the program as found, and the branch goes wherever the game last wrote.

- **Derived, not listed**: `vu_branch_patches` (`vu_find.cpp`) follows constants through straight-line EE code
  (`lui/addiu/ori`; `addu` of a constant and an index; `lw` from that; `subu` of a constant; `andi 0x7ff`; `or`
  with `0x40000000`) to a `B` word built from a table, and keeps it only if the same code builds an `MPG` header of
  one instruction (`0x4a01xxxx`) for the branch's site. The table is read from the ELF up to the first word that is
  no instruction index. `qilin vu` prints each one found. tbg1: one (site 0x2fe, 4 targets); tbg2: none.
- **Translation**: `VuProgram::patched_branches` (site -> targets). The targets become entries; the `B` at the
  site is translated as `start = patched_branch_target(vu, hash, site, mask); goto dispatch;`, which reads the
  lower word from micro memory (`Vu::micro`), stops the game if it is no longer a `B`, and an offset to a place
  with no entry stops it too (`unknown_entry`). The delay slot runs first, as for any branch.
- **Matching**: `ProgramEntry::patched` lists the sites; `VuUnits::holds` accepts any `B` at a site (its upper
  word as translated) and compares every other word exactly, so any other change still stops the game.

## Tests

- `qilin_vu_test`: the decoder/disassembler on hand-encoded instructions of every format; the float core's edge
  cases (rounding toward zero, overflow, underflow, exponent 255, denormals, division by zero); the finder on a
  synthetic DMA/VIF packet and on a raw blob between code references; the lifter's entries, end, flag delay and the
  branch rule option on small programs.
- `qilin_vu_difftest`: 200 random programs (40-64 instructions: every upper op form with random dest masks over
  vf0-vf8 so results feed each other and stall, every non-branch lower op, divider/EFU with and without waits, flag
  reads right after writes, forward branches of every kind with random delay slots, a counted loop, a JR to an
  entry, the I bit, an end) translated by the lifter at build time, each run from 8 random states (normal, huge,
  tiny, zero, denormal and integer values) against `recomp/tests/vu_difftest/ref.cpp`, an interpreter written
  separately (arithmetic on doubles, dynamic cycle counting and pipeline state; it shares the decoder only):
  registers, ACC, Q/P/I/R, all flags, data memory, `tpc`, the cycle count and the XGKICK sequence must agree bit for
  bit.
- `qilin_vu_fast_test`: the fast path against the exact model, bit for bit: all pairs of edge values (zeros,
  denormals, exponent 1/254/255, max, ulp neighbours) and 8 million random pairs (close exponents, alignment
  shifts around 23-24 bits, cancellation, products near 2^128 and 2^-126), through the scalar and SSE2 versions
  and through `op::add/sub/mul/madd/msub` with several masks, MAC and status included (and left alone without
  flags); `op::max/mini/abs/ftoi/itof/clip` against the model's scalar functions on the same operands; at least 90%
  of ordinary operands must take the fast path. Mutations of the truncation mask, the alignment threshold and the range checks
  were each caught.
- `qilin_vu_difftest` also runs half its programs with the flags dead at the end, so the liveness above is checked
  against the interpreter (which always computes them).
- `TOKYOBUS_VU_RECORD=<file>,<every>,<max>` / `TOKYOBUS_VU_REPLAY=<file>` (development aids, `vu_programs.cpp`):
  record every n-th VU1 run of a game session (registers, data and micro memory before and after, the XGKICKs as
  hashes), then run the records again with another build's translations and compare bit for bit (exit 0: all the
  same). For checking a change to the arithmetic against real game data, which the game's own pictures can't do
  (they depend on host timing).
- `qilin_vu_programs_test`: upload, matching by content, MSCAL, MSCNT, re-upload without a new match, a different
  program at the same address, XGKICK reaching the GIF hook; a patched branch holding another `B` still matches
  (and its target is read from micro memory), any other change or a non-`B` there does not.

## Open

- The integer branch rule and the flag/Q latencies against the real machine (behaviour reference).
- EFU results bit for bit; the float core's rounding of add against hardware captures (round toward zero is the
  model).
- Programs started at an address that is not an entry: none known; unknown starts are fatal, so one would show.
- `tokyobus_machine` must add `tokyobus/src/vu_programs.cpp` and the generated `vu_*.cpp` + `vu_programs_table.cpp`
  (`QILIN_GEN_DIR_<KEY>`; 30-machine/40-game are part I's) and wire the ports.
- `TOKYOBUS_VU_DUMP=<file>` (a development aid): when no translation matches, micro memory is written to the file
  before the stop, to compare with the program `qilin vu` found.
