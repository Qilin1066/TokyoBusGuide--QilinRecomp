# The EE: decoder, control flow, lifter (part C)

Files: `recomp/src/ee.{hpp,cpp}` (decoder, disassembler), `recomp/src/ee_cfg.{hpp,cpp}` (control flow),
`recomp/src/ee_lift.{hpp,cpp}` (lifter and the commands `qilin insns`, `qilin cfg`, `qilin lift`, `qilin disasm`),
`recomp/tests/ee_test.cpp` (ctest `qilin_ee_test`), `recomp/tests/ee_progtest/{gen,run}.cpp` (ctest
`qilin_ee_progtest`), `tools/check/verify_ee_decoder.py`, `cmake/parts/11-ee.cmake`.

## Commands

| Command | What |
|---|---|
| `qilin insns <game>` | count per mnemonic over the main code area (reached code and all words), words that don't decode. Exit 1 if a reached word doesn't decode. |
| `qilin cfg <game> [--functions] [--disasm] [--dump lo:hi]` | the control-flow report: code areas, functions by origin, switches, indirect calls/jumps, every word accounted for. Exit 1 if any word is unknown. `--dump` prints every word of a range with `>` (function start) / `\|` (reached). |
| `qilin lift <game> --out <dir> [--per-file N]` | writes `ee_lifted.hpp`, `ee_NNN.cpp`, `ee_functions.cpp`, `ee_lift_report.txt`, and for a known disc `game_key.cpp` (`kTokyobusGameKey`, for the player kit's launcher, which compiles every `.cpp` there; the CMake build writes its own and compiles only `ee_*.cpp`). Exit 1 if a function can't be lifted. |
| `qilin disasm <game>` / `qilin disasm <words.bin> --base <hex>` | objdump-style text of the code areas / of raw little-endian words (the verifier's input). |

## The decoder

Table-driven by X-macro (`QILIN_EE_OPS`: id, mnemonic, operand form), nested switches per opcode table: SPECIAL,
REGIMM, MMI (and MMI0..3, pmfhl/pmthl), COP0 (incl. the debug/performance registers, eret, ei, di, tlb*), COP1
(single format, W format's cvt.s.w, the EE's adda/suba/mula/madd/msub/madda/msuba, rsqrt, max/min, c.f/eq/lt/le),
COP2 (qmfc2/qmtc2/cfc2/ctc2 with the interlock bit as `.i`, bc2x, and VU0 macro mode: special1 0x00–0x3B,
special2 indexed by bits 6–10 and the funct's low two bits). The R5900 has no ll/sc, no dmult/ddiv, no double
FPU: those decode as invalid. **Every reserved field must be zero** (the R5900 manual's 0 fields, sync's stype
only 0 or 0x10, mfc0's low bits, vnop/vwaitq operands, vclipw/vopmula/vopmsub's fixed xyz dest, vcallmsr's $vi27):
a word with a reserved bit set is invalid, the lifter refuses it.

Text follows objdump `-m mips:5900` with its default aliases (nop, ssnop, ehb, move for addu/daddu/or with zero,
negu/neg/dnegu/dneg, not, li for addiu/ori from zero, b, bal, beqz/bnez/beqzl/bnezl), o32 register names,
branch targets as bare hex, COP0 registers as `$n`, FPRs `$fn`, VU registers `$vfN<dest>`, `$ACC<dest>`, `$Q`,
`$I`, `$R`, `($viN++)`, `(--$viN)`. `mult`/`madd` (and the pipeline-1 forms) print `rd,rs,rt` when rd ≠ 0,
`div`-family `zero,rs,rt`.

### Verifying the decoder

`tools/check/verify_ee_decoder.py --qilin <qilin> --sweep` (CI, part A wires it) or `--game <game>` compares with
`OBJDUMP_EE` (default: `mips64el-linux-gnuabi64-objdump` and friends) run as
`-b binary -m mips:5900 -EL -M gpr-names=32,cp0-names=numeric,hwr-names=numeric`. **No MIPS objdump exists on the
owner's machine**, so it has not been run against binutils yet; the plumbing was tested with a mock objdump
(identity: 331,169 sweep words and all 218,994 code words of tbg2 parse and compare). Differences expected and
classified in `known_difference` (anything else fails):

- qilin invalid, binutils valid, mnemonic one qilin knows: reserved bits set (binutils masks fewer bits).
- instructions the R5900 lacks that binutils' table may still offer under mips:5900 (ll/sc, dmult, ldc1, ...).
- VU0 macro operand spelling, COP2 control/data register spelling, performance-counter operands: binutils'
  exact r5900 VU syntax was written from memory of its test suite, so these are the likeliest to differ.
  The first CI run settles them; then the rules should be narrowed to the exact difference.
- `div zero,a,b` vs older binutils' `div a,b`; sync's stype spelling.

Added after the first CI run (Ubuntu 24.04's `binutils-mips-linux-gnu`), each checked against the R5900 manuals:

- binutils decodes what the R5900 lacks: `jalx` (opcode 0x1D, no MIPS16), `cfc0`/`ctc0`, and the FPU's
  `round`/`trunc`/`ceil`/`floor` and `cvt.l.s`.
- binutils has no entry for the VU0 macro broadcast-Q/I forms (`vaddq` ... `vminii`), their ACC forms (`vaddaq` ...
  `vmsubai`) or `vsqrt`, and prints them as `c2 <imm25>`; it takes `vilwr`/`viswr` only with one field in dest.
- `sqrt.s fd,ft` on the R5900 (fs reserved) vs binutils' generic `sqrt.s fd,fs`; function 0x24 is `cvt.w.s` in the
  manuals and `trunc.w.s` in binutils.
- Spelling: shift amounts in decimal vs hex, `not rd,rs` vs `nor rd,rs,zero`, FCR0 as `$0` vs `c1_fir`.

## Control flow (`ee_cfg`)

The ELF has one RWX segment (`.text`, data, VU microcode packets, strings, ...), no symbols. The pass:

1. **Strong evidence** to a fixed point: the entry, `jal`/`bal` targets (calls), `j` targets outside the current
   function (tail calls). Each start is explored by recursive descent bounded by the next start. A conditional
   branch (or `b`) out of its function never makes a start (it means the bound is wrong). `jr ra` = return;
   `jr` through a register loaded from a table = **switch** (pattern: `sltiu c,i,N` … `sll s,i,2`, base from
   `lui/addiu` or gp, `addu`, `lw t,lo(b)`, `jr t`; the bound may be up to 256 words back and the index may be
   rewritten only in a likely branch's delay slot); other `jr` = indirect tail call; `jalr` = indirect call;
   `break` ends a path when nothing follows but padding.
2. **Main code area** = start of the range to the end of the last function found by strong evidence.
3. **Weak evidence**, in stages, each only when everything before it has settled, the strong pass re-run after
   each: (a) *gaps* in a code area: the first plausible start (after a `jr`/`j`/`b`/`eret` and padding),
   explored at once to see where the next gap starts; (b) *constants* (`lui`+`addiu`/`ori` pairs) to code;
   (c) *data words* holding code addresses. A weak start is dropped if it reaches a word that doesn't decode, or
   if a stronger function runs or branches into it (the whole run of weak starts its code covers goes at once).
4. **Islands** past the main area (tbg1's static-constructor code at 0x248b00): a constant/data-pointer target
   outside every area is accepted only if it makes a stack frame, follows a function's end, or follows padding and
   sits in a *pointer table* (a data word next to another code address), and explores cleanly: returns or tail
   calls, calls/jumps only into known code, no run of four zero words. Islands then get gap-filled like the main
   area.
5. **Accounting**: every word of the executable range is code, padding (zero), jump-table entry, data (outside
   the areas), dead (an unreached instruction inside a function's span, or the SDK's second `jr ra` after a
   return), or unknown.

## The lifter

One C++ function per guest function, `void ee_xxxxxxxx(Cpu& c)`, a label per branch target that is used, cycles
counted in a local `cy` (`+= n` at each block start, n = instructions in the block) added to `c.cycles` whenever
the machine can look.

### Loops' back-edges

A branch or jump to an address at or before its own, inside the function (every loop has one), is emitted as
`{ q::back_edge(c, <branch address>); goto L_...; }` (`ee.hpp`): one relaxed load of `qilin::rt::ee::g_attention` and a
branch, and only when the machine has set it (an interrupt waiting, the running thread to give up the core) a call to
`Bus::attend` with the branch's address. So a thread spinning on memory an interrupt handler writes, or on COP0's
performance counter, takes the interrupt in the loop, as the console would, instead of waiting for a kernel call or the
clock thread's lending (docs/machine.md). Nothing is written back first: the machine never looks at the thread's
registers there (handlers run on the kernel's own Cpu). tbg1 has 1,431 such branches, tbg2 4,357.

**Short counted loops go without it.** The check costs a cycle or two an iteration when nothing is pending: in a
micro-benchmark of three of tbg1's lifted loops (Clang -O2, three rounds), the 16-word copy at 0x249510 ran about 10%
slower with it and the byte walk at 0x125f00 about 15% (MSVC: the same direction, within the machine's noise). A loop
whose end depends only on a counter it steps itself, from a constant put in it just before, to a constant bound,
within 4,096 guest instructions, can't be waiting for an interrupt and can't hold one back for long; its back-edge is a
plain `goto` (`prove_short_loop`, which lists what it proves: one run with no call, system, COP0 or COP2 instruction
and no branch but forward exits, entered only by falling into its head, the counter written once by addiu/daddiu and
tested by slti/sltiu and bnez, or bgtz, or bnez on the counter itself). The lift says how many: tbg1 1,374 checked and
57 left unchecked, tbg2 4,287 and 70. `qilin_ee_test`'s `test_short_loops` holds the shapes it takes and refuses.

### Registers in locals

The low 64 bits of every GPR the function uses live in a local `uint64_t rN` (read from `c.gpr[N].d[0]` at entry);
the upper 64 bits stay in `c.gpr[N].d[1]` (only lq/sq, MMI, qmfc2/qmtc2 and the 128-bit move touch them). The
emitter tracks which locals are *dirty* (newer than `c.gpr`), a may-dataflow over the function: the function is
emitted repeatedly until the dirty set at every label is stable (the union over the gotos into it and the
fall-through). The Cpu is brought up to date only where something else can look at it:

- **full sync** (store every dirty local, `c.cycles += cy`; afterwards reload every used local) around calls
  (direct, `call_indirect`, tail calls and returns store only), syscall, break, traps that fire, COP0 (mfc0/mtc0,
  bc0x, eret, ...), the overflow trap, non-local jumps, and on return;
- **partial sync** around helpers that take register indices (MMI, multiply/divide with rd, qmfc2/qmtc2,
  mtsab/mtsah, the 128-bit move): the registers the helper reads are stored before, the ones it writes reloaded
  after;
- **no sync for memory**: loads and stores go through `eelift::ld/st` (RDRAM through a local copy of `c.ram`,
  everything else through `q::load/store` and so `Bus::read/write`). **The machine must not read or write Cpu
  GPRs inside `Bus::read`/`Bus::write` or `vu0_callms`** (they are stale there). A fatal report from inside them
  shows stale GPRs.

mfc1/mtc1 are inline (`rT = sx(c.fpr[S])`); lq/sq move the two halves as two 8-byte accesses.

### Instructions

- 32-bit ops sign-extend into the low 64 bits. Writes to `$zero` are dropped (loads to `$zero` still access
  memory).
- **add/addi/sub/dadd/daddi/dsub trap on overflow**: on overflow, rd is not written and the machine gets
  `c.bus->brk(c, pc, eelift::kOverflowCode)` (0x00100000, a code no break/trap instruction can carry). The games
  only have them in hand-written code (tbg1: 14 add, 46 addi, 1 sub in the VU/packet fragments; tbg2: 21 addi and
  the eh_return's `sub sp,sp,v0`), all loop counters and pointer steps that can't overflow; checked anyway so a
  wrong value fails loudly.
- Delay slots exactly: the branch condition (and `jr`/`jalr`'s target) is evaluated before the slot, then the
  slot, then the transfer; branch-likely runs the slot only when taken; `jal`/`bal`/`jalr` write the link before
  the slot, and **bltzall/bgezall write ra taken or not** (found by the program test). A branch *into* a delay
  slot gets the slot's code a second time behind its own label.
- `jal` → direct call (or `call_indirect` if the target isn't a start); `j`/branch out → `ee_T(c); return;`
  (into padding that runs into a function: that function); switch → `switch` over the table's targets,
  `call_indirect` + return for anything else; other `jr` → `call_indirect` + return; `jalr` → `call_indirect`;
  falling off the end into the next function → call it and return.
- **`jr ra`**: a forward must-dataflow (`RaProof`) proves per `jr ra` that ra holds the value the function was
  entered with: it tracks registers holding the entry ra, registers holding entry sp + k (sp, the frame pointer),
  stack slots and gp-relative words holding the entry ra, and keeps the callee-saved registers and the slots
  across calls (the ABI). Proven → `return`. Not proven → a **checked return**:
  `if (t != ra0) q::call_indirect(c, t); return;` (ra0 = ra at entry), which is right for both "return" and "jump
  where ra points" (tbg1: 4, tbg2: 6; e.g. the hand-written `move a2,ra; jal; move ra,a2` and `jr ra` with ra set
  to another function).
- syscall, break, traps (`brk`), mfc0/mtc0, every other COP0 op incl. **eret, ei, di**, tlb*, the debug and
  counter moves, `cache`, `sync` → `Bus` (with `c.pc` set). `pref` → nothing.
- **bc0f/bc0t**: condition = `c.bus->mfc0(c, 32) != 0` (COP0 "register 32" = CPCOND0). Used once each in tbg1.
- mult/div family, MMI, FPU, COP2 and the SA register through `qilin::rt::ee::<op>` helpers exactly as
  `docs/ee-ops.md` (D) lists them; `bc1x` → `fpu_cond`. Peephole: `paddub/paddw/paddh/paddb/pxor/por rd,rs,zero`
  and `por rd,zero,rt` (GCC's 128-bit move) → a copy.
- lwl/lwr/ldl/ldr/swl/swr/sdl/sdr, lqc2/sqc2 → small inline helpers in the generated `ee_lifted.hpp`.
- `ee_functions.cpp`: `kEeFunctions[]` (every function the pass found, in address order) and `kEeFunctionCount`.
- `game_key.cpp`: `kTokyobusGameKey` (`tbg1`, `tbg2`), main.cpp's choice of game, written only when its text changes.

### Non-local control (C++ exceptions)

Both games carry the SN/GCC C++ exception runtime. Its `__builtin_eh_return` epilogue (tbg2 0x101d90, tbg1
0x140c50: `lq s0-s8`, `lwc1 f20-f31`, `lw sp,28(a0)`, `lw v0,548(a0)`, `jr a2`, `sub sp,sp,v0`) jumps into a
*landing pad* of a function further up the stack. The pass marks a `jr` (not ra, not a switch) in a function that
loads sp from memory as a **non-local jump**, and finds **landing pads**: in a function with a frame pointer
(`move s8,sp` in its first 24 instructions), an unreached instruction right after an unconditional branch's delay
slot that explores cleanly (no bad words, nothing new falling through or branching out); pads are explored as part
of their function. tbg1: 7 pads in 7 functions (0x13effc, 0x13f03c, 0x13f09c, 0x13f13c, 0x13f1b4, 0x13fc54,
0x13fe34), non-local jump 0x140cac; tbg2: pads 0x10028c, 0x100cdc, non-local jump 0x101dec.

Lifted: a non-local jump stores the locals and throws `eelift::GuestJump{target, sp}` (derives from
`std::exception`; `what()` names it). A function with pads is lifted as `ee_X_body(Cpu&, entry, ra0)` plus
`ee_X(Cpu&)` = `eelift::run_with_pads(c, body, kPads)`, which catches a GuestJump whose target is one of its pads
and whose sp lies below the sp it was entered with (its own activation's frame or deeper), and runs the body again
from the pad with every local read from the Cpu; anything else is rethrown. The C++ frames in between unwind,
which is what the guest's frames do. An uncaught GuestJump reaches the machine as a `std::exception`.

Where it happens: tbg2's throw (0x101e00) is only called from dead pads (0x100dc8/0x100e60 in 0x100ca0, which only
pad 0x10028c of `operator delete` with a `throw()` spec reaches) — tbg2 never throws. tbg1 throws only from
`operator new` 0x13f1f0 when allocation fails (new_handler 0x13f100 throws bad_alloc); its pads are the
exception-spec handlers (calling 0x13fc20). So in both games a non-local jump means the game ran out of memory.
No libc setjmp/longjmp in either game (no reached store of ra to a non-sp base; the loads of ra/sp from other bases
are the eh_return, a hand-written VU fragment in tbg1 that restores ra saved at 0x17cac4 before `j 0x17c270`, and
tbg2's kernel exception dispatcher). tbg1's other 97 `jr` are virtual tail calls (`lw t,off(vtable); jr t`);
0x19b060 `jr t0` is an unreferenced gap function.

### Entries the game patches at run time

tbg1's pool set-up (0x199780) overwrites four libc entries with `j target; nop` once its pool exists, from a table
of {site, target} pairs at 0x1c91a0 (malloc 0x153a98 -> 0x199920, free 0x153ac0 -> 0x199c90, realloc 0x155a90 ->
0x199de0, calloc 0x153898 -> 0x199ab0), then FlushCache. Seen on the console's kernel (PCSX2 with the owner's BIOS,
through PINE): RDRAM at 0x153a98 then holds 0x08066648 and the game's objects are in its pool. The lifter finds such
entries from the patcher's shape (`ee_cfg` `find_entry_patches`: a function with `lui r, 0x0800`, `srl ..., 2`, `or`
and `sw`, and a `lui`/`addiu` address of a table of function-start pairs ended by a zero word): `Cfg::
patched_entries()`. Those functions alone start with `if (const q::GuestFn redirected = c.bus->redirect(site))
{ redirected(c); return; }` (no cost elsewhere). `ee_functions.cpp` also lists the code areas (`kEeCodeAreas`) and
the patched entries (`kEePatchedEntries`): the machine compares the code with the ELF's at every FlushCache,
redirects an entry that holds `j target; nop` and stops the game on any other change to code (docs/machine.md).
tbg2 has no such patcher.

### Entries the port replaces

`GameInfo::port_entries` (`recomp/src/identify.cpp`, per build) lists functions the port may run natively instead
(tbg2: `0x194fe0` and `0x1c3990`, its frame rate: docs/machine.md, "Frame rate"). `qilin lift` gives them the patched
entries' redirect check (`Cfg::set_port_entries`; an address that isn't a function start stops the lift) and lists
them in `ee_functions.cpp` as `kEePortEntries`/`kEePortEntryCount`; nothing else changes in the lifted code.

tbg2's two are also found by their shape (`find_frame_rate`, `recomp/src/frame_rate_find.hpp`: the setter by its
compare-and-store of n and its stores of the floats 1.0-6.0 in one word; the start of a frame as the main loop's call
after its wait, given n, and after asking the setter for 1). For the pinned build the fixed addresses are the
cross-check: a search that finds others stops the lift. For a build taken unchecked (`qilin lift --unchecked`,
docs/tools.md) the search is how they are found, and finding no single answer stops the lift with the disc's hashes.
On tbg2 1.02 it finds `0x194fe0` and `0x1c3990` (and the words `0x1e54740`, `0x1eaab8`), as fixed.

## Verification

- `qilin_ee_test`: decoder text, the control-flow pass and lifting shapes on small programs (switch, delay slot
  entered by a switch, landing pad + non-local jump + overflow check + checked return).
- **`qilin_ee_progtest`** (an executed differential test of lifted code): `qilin_ee_progtest_gen` writes random
  programs (160 by default; CMake cache `QILIN_PROGTEST_PROGRAMS`/`QILIN_PROGTEST_SEED`) into one image, runs them
  through `Cfg` and `lift_program` exactly as a game, and the lifted C++ is compiled into the runner at build time.
  Each program: main, mid, leaf, a trampoline (`jr ra` with ra pointing at leaf, ra restored in the slot) and a
  context restore (`ld s8; lw sp; jr a1`) that mid calls on a random bit to land on a pad in main (with a frame
  pointer). Bodies are random instructions of every kind the lifter handles, 64-bit random register values (32-bit
  sign extension), every load/store width incl. the unaligned ones and lq/sq/lqc2/sqc2 off a data area, MMI,
  multiply/divide, FPU, COP2 macro ops (vi fields 0-15), syscalls and mfc0/mtc0 (the test machine reads and
  writes GPRs there, so a missing sync shows), traps and the trapping adds; control: forward branches of every kind
  incl. likely, bc0x/bc1x, into delay slots, loops of one to three turns, jal/jalr/bltzal/bgezal(l), unconditional
  b/j. The runner runs every program from 40 random states against its own reference interpreter (written apart:
  steps through the words, delay slots, links, memory byte by byte; MMI/FPU/COP2/mult-div through D's
  `ee_difftest/ref.cpp`) and compares all GPRs (128 bits), hi/lo, SA, FPU and VU0 state, COP0, the data area, the
  stack and VU0 memory, and where a run ends by a trap. Default run: 6,400 runs, ~12 % ending in a trap, 163
  non-local jumps and 516 `jr ra` not to the caller taken, 0 mismatches, 0.4 s; 3 × 300 programs × 100 states with
  other seeds: 0 mismatches. It bites: it found the bltzall/bgezall link bug; dropping the reload after a syscall
  gives 1,308 mismatches, dropping the store before a helper 2,347.

## Measured (2026-12-09, both supported ELFs)

| | tbg1 | tbg2 |
|---|---|---|
| executable range | 0x100000–0x24d000 (340,992 words) | 0x100000–0x206200 (268,416 words) |
| main code area ends | 0x1a7218 | 0x1d5dc8 |
| islands | 0x248b00–0x24a4d4 (11 constructors, all in the ctor list at 0x24a4e0) | none |
| words: code / padding / tables / data / dead / **unknown** | 167,485 / 4,485 / 892 / 167,305 / 825 / **0** | 216,331 / 2,630 / 1,345 / 48,077 / 33 / **0** |
| reached words that don't decode | 0 | 0 |
| distinct mnemonics in code | 181 | 188 |
| functions (entry/call/tail/data ptr/gap) | 3,204 (1/1,240/516/11/1,436) | 2,301 (1/1,592/32/0/676) |
| switches (all bounds proven) | 76, 892 entries | 79, 1,345 entries |
| jalr / jr non-ra non-switch | 1,044 / 99 (98 virtual tail calls, 1 non-local: 0x140cac) | 175 / 1 (non-local: 0x101dec) |
| landing pads | 7 in 7 functions | 2 in 2 functions |
| `jr ra` not proven (checked returns) | 4 | 6 |
| cfg time | ~0.4 s | ~0.4 s |
| lift | 3,204/3,204 lifted, 23 files, 273k lines, 9.4 MB, 1.2 s | 2,301/2,301, 27 files, 328k lines, 11.0 MB, 1.2 s |
| MSVC `/O2 /bigobj`, the two largest files alone, peak working set / time | | before locals 555–585 MB / 11–25 s; with locals 287–424 MB / 11–12 s |

Speed (tbg2's own code, lifted before and after register caching, MSVC /O2, best of 7 × 50,000 calls, same final
state hash both ways; the machine was shared with other builds, so ±10 %): sprintf 0x121f80 2,368 → 2,163 ns,
memset 0x120188 4 KiB 336 → 285 ns, 13 B 27 → 24 ns, a string routine 0x1227d0 278 → 189 ns, the uleb reader
0x100670 8.5 → 9.5 ns. Code full of calls (sprintf) gains least: every call is a full sync. The whole tbg2 lift
built in 98–175 s with locals against 132 s before (MSBuild `/MP`, noisy).

Clang (zig, x86_64-linux and aarch64-macos, `-Wall -Wextra -Wpedantic -Wshadow -Werror`): part C's sources and
the program test clean; generated files compile clean.

Library routines (2026-12-24, `TOKYOBUS_PROFILE` with `-DTOKYOBUS_HOST_SYMBOLS=ON`, headless GPU renderer): on tbg2's
`Tbg2Drive` route (vertical blanks 3700-4300, about pictures 2000-2300: the menus before the bus select; the street
is still to be profiled so) the game's thread spent 34% waiting, 13% in the host's clock reads for
its own timer waits (`timer::read`), 28% under `dmac::sync` (its wait for VIF1, `0x103000`), and no lifted function
more than 1.2% of its own time (`0x107170` 1.2%, `0x105b50` 0.8%); on tbg1's logos only its vertical-blank flag spin
(`0x16a760`, a wait). No memcpy, memset or string routine shows, so none is replaced by a native one (as Ridge Racer
7's memcpy was): there is nothing to gain yet.

## Findings for other parts

- **tbg1 builds code at run time?** `0x172910`/`0x1737e0` memcpy hand-written fragments from 0x17c788–0x17cd18
  (non-GCC code: `add`, `addi`, `mult` with odd registers, `j 0x17c270` tails) into a buffer, counting words —
  likely a display-list/packet builder. If that buffer is ever *executed*, static recompilation needs a native
  replacement. The fragments are lifted as functions (gap starts) regardless. To be checked by I when it runs.
- **Kernel-mode code in user text**: tbg1 0x1420f0 and tbg2 0x110b3c/0x110d78/0x111674 end in `mtc0 …; eret`
  (the SDK's kernel-mode stubs entered through syscalls, `mtc0 ra,$30; eret`), and tbg2 0x110d7c/0x110b40 are
  exception dispatchers (`lui sp,0x21; jalr` through a table at 0x1e5e68/0x1e5e70, then `break`). They are lifted
  (eret → `cop0_op`, then return) and in the table; the machine must either emulate those syscalls natively (so
  they are never entered) or treat eret in them as "return to ErrorEPC/EPC".
- **tbg2 0x1e5ef8–0x1e61a8 is data, not code**: TLB entry sets (PageMask/EntryHi/EntryLo0/EntryLo1 quads; the
  three sets' addresses at 0x1e6178) and syscall tables ({number, handler} pairs at 0x1e5eb8 and 0x1e6950). The
  kernel-mode code is 0x1e5b38–0x1e5e68 (816 bytes) and 0x1e61a8–0x1e6950 (1,960 bytes): libkernel's `_InitSys`
  (0x111058) copies them into kernel memory and never runs them at their link address. (a) 0x110670, always:
  SetSyscall(0x5A, 0x110618 = a word copy), syscall 0x5A copies 0x1e5b38 → 0x80075000, FlushCache 0 and 2,
  SetSyscall(0x5B, 0x80075000), SetSyscall(0x54, 0x110b80), then for 0x55–0x59 SetSyscall(n, syscall 0x5B(n)),
  and stores syscall 0x5B(3) at 0x1e5eb0. (b) 0x111180, only if 0x111118 says the kernel is old (it sets bits 13–15
  of the OSD config with SetOsdConfigParam 0x4A and reads them back with GetOsdConfigParam 0x4B; zero = old
  kernel): SetSyscall(0x5A, 0x1110d0), copy 0x1e61a8 → 0x80074000, FlushCache, SetSyscall(0x5B, 0x80074000),
  SetSyscall(0xffffc402, syscall 0x5B(0xffffc402)). Nothing in user space jumps into any of it, so the lifter
  needs nothing. The machine must: serve 0x5A by calling the installed lifted copy routine (the copy lands in
  kernel RAM, harmless), answer 0x5B without running kernel code, treat 0x54–0x59 natively, and make
  Set/GetOsdConfigParam round-trip bits 13–15 so (b) is skipped as on a current kernel. Part I's
  `kernel_syscalls.cpp` does all of this today (g_osd_config keeps the whole word).
- **For the machine (part I)**: `Bus::read/write` and `vu0_callms` must not read or write Cpu GPRs (stale while
  the lifted code holds them in locals; fatal reports from inside them show stale GPRs); an overflow arrives as
  `brk` with code 0x00100000; a non-local jump no activation takes arrives as a `std::exception` (`GuestJump`)
  whose `what()` names it (fault.cpp catches std::exception). In practice that only happens when tbg1 runs out of
  memory (operator new's bad_alloc).

## Open

- Verifier run against real binutils (CI) and narrowing its known-difference rules.
- Per-function effects (which registers a callee can touch) would let calls sync fewer registers, RR7-style.
- What an integer-register field with its high bit set means in VU0 macro instructions (viadd/vilwr/... with
  `$vi16`+): the helpers and part D's reference disagree; no game uses it, the program test avoids it.
