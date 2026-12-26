# The machine (part I)

Memory, the Bus, the hardware register map, the EE kernel and its threads, DMAC, VIF0/VIF1, INTC, timers, the main
loop and the game executables. Files: `tokyobus/src/{machine,bus,kernel,kernel_syscalls,thread,thread_host,intc,timer,dmac,vif,main}.*`,
`tokyobus/tests/machine_*`, `cmake/parts/30-machine.cmake` (`tokyobus_machine`), `cmake/parts/40-game.cmake`
(`tokyobus_tbg1`, `tokyobus_tbg2`).

## Design

**Memory.** 32 MiB of RDRAM with 64 KiB of guard after it, and the 16 KiB scratchpad, both host allocations (64-byte
aligned). `ee.hpp`'s fast paths reach them directly; everything else comes to the Bus (`bus.cpp`).

**Ports.** The machine reaches the other parts only through `Ports` (machine.hpp): function objects `main.cpp` sets
(GS: privileged registers, GIF paths, vblank, SetGsCrt, GS-to-host readback; VU: memories, run, code written, TOP/ITOP;
IOP: SIF registers, the SIF kernel calls, poll and next-due). `tokyobus_machine` and its tests build and run without
any other part; an empty port that gets used stops the game naming the part.

**Hardware map** (`bus.cpp`): timers (`timer.cpp`), GIF registers (STAT reports idle and the PATH3 masks), VIF0/VIF1
registers and FIFOs (`vif.cpp`), GIF FIFO (PATH3), DMAC channels and D_* registers incl. D_ENABLER/W (`dmac.cpp`),
INTC I_STAT/I_MASK (`intc.cpp`), SIO's KPUTCHAR 0x1000F180 (the EE's own printf, logged as `EE: ...`), SIF registers
0x1000F200-0x1000F26F (part G), VU memories 0x11000000-0x1100FFFF (part E; VU0's 4 KiB mirrored through its window),
GS privileged registers 0x12000000-0x12001FFF (part F; narrower stores merged with the register's value). The BIOS area
and anything else stop the game naming the address, the access size and value, the pc and the lifted function.
`TOKYOBUS_TRACE_HW=1` logs every access. Byte/halfword register writes are merged into the 32-bit register, but for
the bits a 1 written to clears or toggles (I_STAT, I_MASK, D_STAT, a timer's EQUF/OVFF; the GS's CSR SIGNAL, FINISH,
HSINT, VSINT, EDWINT, FLUSH, RESET): the bytes the store didn't reach write 0 there, as the hardware's byte lanes do.

**COP0.** Count (reg 9) is the host clock at 294.912 MHz; Status's EIE/IE follow ei/di; cache and sync are no-ops;
bc0f/bc0t's CPCOND0 (mfc0 "register 32") is true while every channel D_PCR.CPC names is idle; eret is the SDK's kernel-mode stubs' (Status.ERL or EXL raised, a privileged store, `mtc0 ra, ErrorEPC/EPC; eret`): it
clears ERL (else EXL) and must lead to the function's own return address, which the lifted `return` after it reaches;
any other eret target stops the game. Anything else (TLB instructions) stops the game.

**Threads and the scheduler** (`thread.*`, after RR7's kernel_sched/guest_thread). The EE has one core and the kernel
runs the best-priority ready thread (0 best), the longest ready first among equals, without time slices. Every guest
thread is a host thread (8 MiB stack); exactly one runs guest code at a time: the scheduler's `current`. Decisions are
taken where the console takes them: at kernel calls and at interrupt delivery. A preempted thread goes to the front of
its priority; RotateThreadReadyQueue moves the caller to the back. Semaphores wake in FIFO order. ExitThread and
TerminateThread end a thread's host thread by an exception (`ThreadExit`) unwinding its lifted call stack; a thread
started again gets a new host thread (generation counter).

**Interrupts** (`kernel.cpp`). The INTC causes and the DMAC channels' completion (D_STAT CIS & CIM) are delivered by
running the handlers the game registered (AddIntcHandler/AddDmacHandler, in their order; `next` 0 = first, -1 = last;
a handler returning non-zero ends the chain), on a Cpu of the kernel's (stack at 0x7F000, the gp of the registering
code). Delivery points: every kernel call and every hardware register access of the running thread, and every lifted
loop's back-edge while something waits to be delivered (`q::back_edge`, docs/ee-lift.md: the kernel sets
`qilin::rt::ee::g_attention` when an interrupt is raised or an alarm falls due with the guest taking interrupts, and
clears it once nothing waits, so a loop otherwise pays one relaxed load and a branch); when no guest thread runs (all
wait: the console's idle), the clock thread takes the core and delivers. A handler's own loops and a guest with its
interrupts off (di, Status) take nothing there, as on the console. A thread that runs 0.3 ms from the oldest pending
pass's due time (a timer's, an alarm's) without a delivery point has its interrupts delivered by the clock thread
alongside it, which wakes for that moment: counted in the end line ("delivered alongside") and logged, never silent.
`TOKYOBUS_LOOP_CHECKS=0` leaves the back-edges out (the lending alone, as before; the word stays clear, so the
load and branch stay in the code, and short counted loops have none at all, docs/ee-lift.md). The end of a run gives
`delivery points: N at loops' back-edges (the commonest loops: branch address, its function, count), N lent by the
clock thread; the process used X s of CPU in Y s`. Each interrupting timer's line is followed by `timer N lateness:
due to raised ... raised to taken ...`: how late its passes were taken, split at the raise into the clock thread's
look (from the due time) and the wait for a delivery point (to the take), each the mean, the latest and the count
1 ms or more. Handlers' kernel calls never switch threads; the
switch a handler makes due happens as the delivery ends; after a delivery alongside a running thread, at that thread's
next delivery point. di/ei (and Status) hold delivery off.

**Code the game changes** (`machine.cpp` `check_code`, at FlushCache/iFlushCache): the lifter's code areas are
compared with the ELF's bytes. An entry the lifter lists as patched (`kEePatchedEntries`; tbg1's malloc, free,
realloc, calloc) that now holds `j target; nop` is redirected through `Bus::redirect` to the function lifted at the
target (and back if restored); any other change to code stops the game naming the address.

**Functions the port replaces** (`Machine::set_port_entries`, `replace`, `call_game`): the lifter gives the functions
a game's `GameInfo::port_entries` lists (`recomp/src/identify.cpp`; `kEePortEntries` in `ee_functions.cpp`) the same
redirect check as the patched entries. `Machine::replace(address, native)` makes the check run the native instead
(only for a listed entry: any other address stops the game, naming the lifter as out of date), and the native calls
the game's own function with `call_game`, which lets that one call through. A game lifted without the entry
(an older `qilin`) stops at `replace` rather than running without the native.

**The games' waits** (`game_waits.cpp`, `kernel::idle_wait`; 2026-12-26). Both games spin until a picture's time has come:
tbg1 on PCR0 (`0x139180`: 14.2 ms in the menus, 26.25 driving) and on the vertical blank's flag (`0x16a760`); tbg2 on
timer 1's lines (`0x12faf0`) and on INTC_STAT's VBLANK bit (`0x107170`, the SDK's). Each took a core of the computer for
most of every picture. These functions are port entries too (`GameInfo::wait_entries`; `Machine::replace`), and their
natives sleep first: until the counter's time (`perf_reaches_ns`, `timer::reaches_ns`), then the game's own function runs
and finds its wait over; or until a look at the flag says so (`0x16a760` and `0x107170`, native whole: the first's flag
stands for 1.4 ms only, the second clears the bit first). tbg2's loading loops on `sceSifCheckStatRpc` (`0x10ae28`) sleep
alike, told by their return addresses.
The sleeping thread keeps the core, as a spinning one does. The clock thread runs the interrupts' handlers meanwhile, at
once, and wakes it when they changed what it waits for or made a better thread ready; none runs alongside its code.
**A computer that wakes it late** costs no picture: it asks to be woken ahead of its time, or of the next vertical blank,
by what its wakes have lately been late (`wake_margin.hpp`: 0.2 to 2 ms), and waits for the last stretch awake; and a
flag that was up when the clock thread looked counts, though it is down again when the sleeper wakes. The clock thread
runs at a raised priority (`raise_clock_priority`), and gives the blank's end no sooner than a whole blank after its
start as it came: both late and delivered as one, tbg1's flag was up and down before anyone looked. Without these a
computer at full load lost most pictures (tbg1's two waits in a loop, 8 ms of work a picture, no game: 2 a second); with
them 29.3 to 30.1 of 30, 27.8 to 30.0 with every wake 1 to 2 ms late besides, against 29.3 to 30.0 spinning.
Measured headless on the GPU renderer, 30 s from the start (GTX 1080 Ti, a shared PC): **tbg1 114% of a core to 25%, tbg2 110%
to 16%**, as many pictures composed (1,790 and 1,789; 1,774 and 1,778), the logos' and the title's pictures equal byte
for byte. tbg2's fade to its title, 120 pictures of each run: every picture both runs had reached is the same. A
profile that counts only work done never shows such waits: `the process used X s of CPU` does. `TOKYOBUS_IDLE_WAITS=0`
spins as before; the run's end says how many waits were slept through and for how long. A build lifted `--unchecked` has
no such entries and spins.

**Clock** (`kernel.cpp`, `timer.cpp`): the vertical blank from the host clock at 59.94 Hz (VBLANK start, the GS's
vsync (present) and the IOP's frame work (pads) first; VBLANK end 22.5 lines later), the timers' compare/overflow
interrupts (counters computed from the host clock at BUSCLK, /16, /256 or HBLANK; gating stops the game), alarms
(SetAlarm in HBLANK lines: 15734.26 Hz), and the IOP's timed work (part G's `poll`/`next_due`) while every thread waits.
The IOP is polled at every kernel call; IOP work overdue 1 ms while a guest thread runs without a kernel call (sceSifInitRpc
spins on a word the IOP's SIF0 transfer writes) is done by the clock thread alongside it, counted in the end line ("IOP
polls alongside"). main.cpp's ports to the IOP all take one lock (`g_iop_mutex`), as the Iop is not thread-safe.
SetVSyncFlag's words are written at each VBLANK start.

**DMAC** (`dmac.cpp`): a transfer runs when CHCR.STR is written with the DMAC enabled (or when D_CTRL.DMAE / D_ENABLEW
let a waiting one go), synchronously to its end; completion sets D_STAT's bit at once. Normal and source chain (refe,
cnt, next, ref, refs, call, ret, end; ASR0/1; TTE sending the tag's upper 64 bits to the VIFs; IRQ with TIE ends the
transfer), interleave for the scratchpad channels (D_SQWC), SPR_TO chain. GIF transfers are gathered and handed to the
GS as one PATH3 transfer; a GIF transfer started while VIF1 MSKPATH3 masks PATH3 waits for the unmask. VIF1 to memory
(DIR 0) reads the GS's host-local transfer. SIF channels go to part G. Not implemented (stop the game): MFIFO, the IPU
channels, VIF1-to-memory in chain mode. Not documented (stop the game rather than guess): a normal or interleave
transfer started with QWC 0 (nothing moved, or 0x10000 quadwords if the 16-bit count wraps: no public description
says which), interleave with D_SQWC.TQWC 0.

**VIF** (`vif.cpp`): commands buffered with their data (any split across DMA tags), then executed: NOP, STCYCL, OFFSET,
BASE, ITOP, STMOD, MSKPATH3, MARK, FLUSHE/FLUSH/FLUSHA (nothing is ever in flight), MSCAL/MSCALF/MSCNT (TOP/ITOP and
VIF1's double buffer, then part E runs the program to its end), STMASK, STROW, STCOL, MPG (micro memory written, part E
told), DIRECT/DIRECTHL (PATH2), UNPACK in every format (S/V2/V3/V4 of 32/16/8 bits, V4-5) with sign/zero extension,
masking, the offset and difference modes, skip and fill writing, FLG (+TOPS), addresses wrapping in VU memory. The
interrupt bit raises the VIF's INTC cause and stalls the VIF (and its DMA channel) until FBRST.STC, except after MARK
(ps2tek: "the VIF stalls on the following command except for the MARK command"); STC clears VSS, VFS, VIS, INT, ER0
and ER1, not MRK (a write of VIFn_MARK does). FBRST.RST resets the VIF and its FIFO, MSKPATH3 included (the mask is
the VIF's: PATH3 data held for it then goes on to the GS); ROW and COL are kept. Stated readings
(undefined on the console): V2's z,w are x,y; V3's w is 0; a filled vector's fields with no data get the row register.

**IPU**: not used by either game (no IPU register or IPU DMA channel reference in either ELF, no MPEG/PSS file on
either disc listing, no MPEG library strings). Left out: an IPU register access or IPU DMA stops the game.

## Frame rate

`[performance] game_frame_rate` (`original`, `60`; `frame_rate.{hpp,cpp}`): the game's own pictures a second, or 60
throughout where the game can do it. Neither game measures time: each steps its world by a fixed amount a picture.

**tbg2: possible, by its own setting.** `SetFrameRate(n)` (EE `0x194fe0`, 11 callers) stores n, the vertical blanks
a picture, at `0x1e54740` (the main loop `0x1c38f0` passes it to its wait `0x12faf0`: timer 1 until `table[n] - 30`
lines, the table at `0x1f16b0` = 0, 260, 524, ...; then `0x1c3990` waits for the GS paths and sceGsSyncV and starts
the frame's VIF1 chain), n as a float at `0x1eaab8` (1.0-6.0 through a jump table; anything else 1.0), and calls
`0x1c3850` when n changes. The menus ask for 1, driving for 2. The float is read in 77 places in 26 functions (the
most in `0x1676b0`, 19, and `0x163380`, 11): the game's timing is written for any n. At 60 both are natives:
- `0x194fe0`: the game's own, given 1 where the game asks for 2-6, returning the n the game asked for before (callers
  keep it to put it back: the scenes' records at +136, +176, +548, +6476);
- `0x1c3990`: the game's own, then a changed choice applied through the game's setter (from the menu: at the next
  frame, logged), then, while the game asked for more than 1 and runs at 1, the float set to the vertical blanks
  the last frame took (counted at each frame's start, at least 1, at most what the game asked for). A frame that
  takes two blanks is stepped two blanks' worth, so a PC that can't keep 60 still runs the game at its own speed
  instead of slower.

Measured (tbg2 1.02, the window, GTX 1080 Ti, Tbg2Drive's inputs to the street; the in-game clock (HUD "NOW") read
from the game's pictures against the shots' wall times, one-second resolution):

| | street, game frames a second (VIF1 chains) | in-game clock over 27 s of wall time |
|---|---|---|
| original, two runs | 22-23.6 (with the HUD clock: 20 s, the game 26% slow, its 2-blank frames often taking 3); another 28.8-30 | |
| 60, two runs | 30.6-31.8 | 26-27 s, 27 s |
| original, switched to 60 from the menu at 100 s and back at 115 s (`TOKYOBUS_MENU set=`) | 29.8-30 throughout | |

The street is bound by VU1 on this PC (docs/vu.md), so at 60 it makes 30-31 game frames a second (frames of one
and two blanks), stepped by the blanks they took; the menus run at 60 either way. The switch is logged ("frame
rate: the game asked for a picture every 2 vertical blanks, runs at 1", then "at 2"). A street at 60 game frames a
second needs the VU1 program about twice as fast; that, not the game, is what is left.
The bus's physics follows the float: accelerating from the stop (R1 held 8 s from picture 8300), both read about
38-40 km/h at the same in-game second (12:04:35) with the distance covered about the same (18.6 m at 40 km/h,
20.7 m at 38 km/h), though `original` made 23 frames a second and `60` 31 of mixed one- and two-blank steps.

**tbg1: not possible without rewriting its timing.** It paces itself (`0x139180`, once a frame from the main loop
`0x11e1a0`): with the byte at `0x30a7d0` 1 (driving) it spins on PCR0 (`0x139174`) until 0x762400 cycles (26.25 ms),
with 0 (menus) until 0x400000 (14.2 ms), then flips at the next vertical blank (30 and 60 pictures a second). Nothing
else reads PCR0; the VBLANK counter its handler keeps (`gp-0x6e84`, set by `0x16a7b0`) is only waited on for the next
blank (`0x16a760`, `0x168404`), never subtracted; there is no per-frame time float (none of 1/30, 1/60 or the frame
count as a float in its code or data, no store of 1.0/2.0 to one place as tbg2's setter does). The mode byte's only
other readers are the fades (`0x10f820`, `0x10f9a0`), which take a duration in pictures and double it in the menus:
the game counts its time in pictures and adjusts by hand where it changes rate. Running it at 60 would mean finding
and halving every per-picture step of the bus, the traffic, the passengers, the clock and the animations.
Checked by running its driving at its menus' pace (a temporary native at `0x139180` clearing the mode byte for the
call): 60 flips a second while driving, and the HUD clock went on 10 s every 300 pictures in both runs, so 2x
real time at 60 (10 s of game time in 5 s of wall time) against 1x at 30.

## Kernel calls

Found by scanning both ELFs for `addiu v1, zero, N; syscall` (libkernel's stubs: 142 in tbg1, 169 in tbg2) and the
`jal`s to each stub (numbers in hex; negative: the interrupt-context variant):

- tbg1: 0x02, 0x04, 0x10-0x19, -0x1A..-0x1F, 0x20, 0x22, 0x24, 0x29, 0x2B, 0x2F, 0x30, 0x32, 0x33, -0x34, 0x37, -0x38,
  0x3E, 0x40, 0x41, 0x42, -0x43, 0x44, 0x45, 0x64, -0x68, 0x6B, 0x71, 0x73, 0x75, 0x76-0x7A, -0x77, -0x78, 0x7C, and
  crt0's inline 0x3C, 0x3D.
- tbg2: 0x02, 0x04, 0x06, 0x07, 0x0D, 0x0E, 0x10-0x17, -0x1A..-0x1D, 0x20, 0x22, 0x24, 0x29, 0x2B, 0x2F, 0x30, 0x32,
  0x33, -0x34, 0x37, -0x38, 0x3E, 0x40-0x42, -0x43, 0x44, 0x45, 0x4A, 0x4B, 0x64, 0x6B, 0x71, 0x73, 0x76, 0x77, -0x77,
  0x78, -0x78, 0x79, 0x7A, 0x7B, 0x7C, 0x7F, 0x80, 0x82; libkernel's patch code: 0x56, 0x5A, 0x5B, 0x74, 0x83; crt0's
  0x3C, 0x3D.

All of these are implemented in `kernel_syscalls.cpp` (with the rest of the thread and semaphore family);
LoadExecPS2/ExecPS2 stop the game naming the file (running another executable is not done); anything else stops the
game naming the number.

tbg2's libkernel installs kernel patches at start (its `_InitSys` at 0x111058): `SetSyscall(0x5A, memcpy)`, copies its
TLB code into kernel memory 0x80075000, `SetSyscall(0x83, find-word)`, searches kernel memory for its own entries to
find the syscall table, then (with 32 MiB) writes the standard TLB map with PutTLBEntry (0x56). Here: SetSyscall writes
a real table at kernel address 0x80002000 (so the search finds it) and records the handler; a number the native
kernel doesn't serve and the game installed a lifted handler for is called through it (0x5A, 0x83, 0x54); the TLB calls
(0x55-0x59, 0x5B, 0x82) are no-ops because the memory map is fixed and is the console's standard one.

## Tests

`tokyobus_machine_test` (ctest): the scheduler through the kernel's calls with C++ "guest functions" (priority
preemption at StartThread and SignalSema, same-priority order and RotateThreadReadyQueue, sleep/wakeup, an alarm, a
VBLANK handler signalling a semaphore, ReferThreadStatus, TerminateThread/DeleteThread, SetupThread/SetupHeap and argv,
Exit); a port entry's native run in place of the function, calling the game's own once through `call_game`, and
the function's own again once the native is taken away; a DMA source chain through cnt/next/ref/call/cnt/ret/end, IRQ+TIE, normal mode, SPR interleave; 4000 random VIF
UNPACKs (every format, mask, mode, cycle, FLG, split at random word boundaries) against `machine_vif_ref.hpp`, written
separately (a bit-stream reader and an explicit write-cycle walk); a VIF1 chain with TTE, OFFSET/BASE double buffering,
MPG, MSCAL with the interrupt bit (stall, FBRST.STC, the chain goes on), DIRECT.

## Running the games

```
qilin lift <disc.iso> --out build/gen/tbg1 && qilin vu <disc.iso> --out build/gen/tbg1
cmake -B build -DQILIN_GEN_DIR_TBG1=build/gen/tbg1 -DQILIN_GEN_DIR_TBG2=build/gen/tbg2
tokyobus_tbg1 <disc.iso>      (TOKYOBUS_HEADLESS=1, TOKYOBUS_SECONDS=n, TOKYOBUS_TRACE_HW=1)
```

- `TOKYOBUS_HEADLESS=1`: no window, the software renderer. `TOKYOBUS_HEADLESS=gpu`: no window, the Vulkan renderer on
  a device of its own (no surface: it works where Vulkan has no headless surface, most Windows drivers), the shots
  read back from it (`GsVk::read_picture`), at about the window's speed. `TOKYOBUS_HEADLESS=display`: all of the window's
  part (its loop, presentation, sound; no menu), drawing for a screen that isn't there: for checking what `gpu`, which
  has its own short loop, doesn't run (a lost graphics device, docs/gs.md). Any other value stops the run naming them.

- `TOKYOBUS_TRACE_SYSCALL=1`: every kernel call logged with its arguments, pc, ra and thread.
- `TOKYOBUS_TRACE_HW=1`: every hardware register access.
- `TOKYOBUS_TRACE_RPC=1`: every SIF transfer from the EE and every RPC call (server, function, first words, time).
- `TOKYOBUS_IOP_TIMES=1`: how long the IOP's work holds each thread. Every RPC handler is timed on the guest's thread
  (`rpc`), every host task on the IOP's host thread (`host`, `mcserv`), and the waits for the IOP's lock by the guest's
  SIF calls and the clock thread's polls; one of 1 ms or more is logged as it happens, a vertical blank raised a whole
  period late too (`kernel: vertical blank ... late`), and the end of the run gives a table per server function (calls,
  calls of 1 ms or more, total and longest ms) and the late vertical blanks. The sound mixer's late wakes of 5 ms or
  more and the card running short are logged too (`sound: ... into the mixer's run`, from `sound: the mixer's run
  starts at`), and a block that took 3 ms or more to make, the sound lock's wait included (`a block took`). A part of
  the clock thread's round that took 8 ms or more of machine time is named (`kernel: the clock thread spent ... in the
  GS's vertical blank`, `... the interrupts' handlers`, ...), and a GS register access that waited 8 ms or more for
  the GS thread's queue (`gs: a read of 12001000 waited ...`): what held a late vertical blank.
  At the end, `gs times:` gives the game threads' CSR reads and the machine time they waited for the GS thread in
  all, the most vertical blanks' pictures queued at once, and the GS register writes the interrupts' handlers made
  (with their waits, which a CSR acknowledgement there would show). tbg1's title at `TOKYOBUS_SPEED=2` (2026-12-24):
  1,210 CSR reads waited 358 ms, at most 5 pictures queued, no handler writes. Letting a CSR read wait only for the
  queued packets that can set SIGNAL or FINISH was tried and gave 329 ms, the long waits (60-77 ms at start-up)
  unchanged: tbg1's frames end in FINISH, which is what its reads wait for, so it was not kept.
- At every run's end, after the totals line, `interrupts by cause:` gives each INTC cause and DMAC channel that came:
  `r` times raised, `l` of them setting the status bit (the rest merged into one already pending, as the INTC's
  latch does), `t` taken by the kernel and `h` handler calls (the `interrupts` total is the `h`s plus the alarms).
  `gs interrupts:` splits the GS interrupt by its source: each CSR flag's rise with its IMR mask clear, IMR writes that
  unmasked a flag already set, the flags that rose masked, and the IMR writes. tbg1's title on the GPU renderer at
  `TOKYOBUS_SPEED=2` (2026-12-24, 1,248 blanks): 13,537 interrupts, of them 10,537 timer 0 (raised 18,826 times, 8,288
  merged while one was pending), 1,238 each VBLANK start and end, 488 SIF0 and 36 alarms; no GS interrupt at all (its
  FINISH rises masked, 1,209 times; 2 IMR writes, none unmasking a set flag). The run-to-run change in the total is
  timer 0's merging, which grows as the machine runs faster than the host delivers (speed 1 on the software renderer
  gave about 23.7k), not the GS.
- Timer passes merging into one still pending (`intc::raise_events`). tbg1 programs timer 0 as `MODE 0x1C2`
  (BUSCLK/256, zero return, compare interrupt; no gate) with COMP 585: 982.9 Hz. Its handler (`0x15ec90`, the SDK's
  performance meter) adds a step to a 64-bit tick count at every interrupt and samples the VIF1, GIF and VU busy bits,
  so each pass it misses is a tick lost. On the console the handler runs microseconds after the compare and every pass
  is taken; here the clock thread raises the pass and a guest thread with no delivery point gets it only when the
  clock thread lends it (300 us pending), so at speed 1 on the GPU renderer (tbg1's title, 30 s, 2026-12-24) a latched
  pass was taken 0.82 ms late on average, 2.07 ms at most, 8,134 of 24,921 by a millisecond or more, and **15.0% of
  the 29,334 passes came while the one before was still pending** (44% at `TOKYOBUS_SPEED=2`). A late look also saw
  several passes and raised them as one (they weren't counted before). Now every pass is counted, and a pass that
  merges while the cause is unmasked and the guest takes interrupts (Status.IE, `kernel::interrupts_enabled`) is
  owed: each take of the cause latches the next one owed, so the kernel's next round calls the handler again (at most
  16 owed at once, so a host stall gives no long burst). With the cause masked or the guest's interrupts off the passes
  merge as the console's latch does. That run: 4,412 owed, 0 merged, 29,333 handler calls for 29,334 passes (one
  pending at the end). The run's end gives `timer N: MODE, COMP, rate; passes, latched, owed, merged; taken late`.
  `TOKYOBUS_TIMER_OWED=0` merges them as before.
- The lateness itself came from where tbg1's threads spend the time between kernel calls: 24,727 of the run's
  deliveries were in one loop (the branch at 0x1391e4 in 0x139180) that calls a function reading COP0's performance
  counter until it passes a count, and 5,250 in the vertical blank flag's spin (0x16a768 in 0x16a760); a COP0 read is
  no delivery point. With interrupts taken at lifted loops' back-edges and the lending timed from the pass's due time,
  the same run (tbg1's title, speed 1, GPU renderer, 30 s, 2026-12-24): a latched timer 0 pass taken **0.32 ms late on
  average (was 0.82), 1.90 ms at most (2.07), 137 of 29,247 by a millisecond or more (8,134 of 24,921)**; 124 passes
  owed (4,412: 0.4% of the passes merged before owing, was 15.0%); 30,310 deliveries at back-edges and 626 lent (22,361);
  1,789 frames composed in both runs.
- At every run's end, `sound: N blocks mixed; the card ran short ...` (`SoundOutput::stats`): the card's underruns
  (takes that found less queued than they take: a gap in the sound) and the frames missing, the mixer's wakes 1 ms or
  more after a block was due and the latest, blocks taken before the game's sound was ready, and restarts after a
  stall: the sound's deadlines, as the late vertical blanks are the frames'. Headless, the null card's mixer sleeps on
  a high-resolution timer to 0.2 ms before each block and spins the rest (`precise_sleep.hpp`), and runs at the
  priority the window's mixer has (time-critical): with the standard sleep it woke a millisecond late at nearly every
  block (4,082 of 4,283 on tbg1's title), and at the usual priority a busy machine held it from its blocks 5-6 ms at a
  time (tbg2's Options save, every CPU busy: 31 underruns, none of its blocks 3 ms to make; time-critical: 0, the
  latest wake 12.7 -> 4.3 ms).
- The clock thread's waits end on a high-resolution timer for their last 2 ms (Windows; a poke sets an event that ends
  it at once), not the condition variable, which wakes on the 1 ms tick, 1-2 ms late: on tbg1's title at
  `TOKYOBUS_SPEED=2`, 296 vertical blanks of 1,400 came 2 ms or more late, 17 after (that run with the GS's picture
  also off the clock thread, below; the 17 were all the picture's waits, none of them a tick's).
- The vertical blank's GS part (2026-12-24): the field and CSR.VSINT turn at the blank on the clock thread
  (`Gs::vblank_signal`, CSR's bits are atomics), and the picture (`Gs::vblank_picture`: composed, presented) is an
  item in the GS thread's queue after the packets before it. A CSR read at the interrupt's level (a handler, or
  SetVSyncFlag's copy at the blank) gives the GS's state as it is, without waiting for the queue or the GS's lock, as
  the console's GS answers at once; a guest thread's still waits for the packets before it (SIGNAL, FINISH). Before,
  the clock thread composed or presented the picture itself under the GS's lock (`TOKYOBUS_IOP_TIMES`: 8-50 ms a blank
  while tbg1's software picture showed, 164 ms at its first GPU frames), and once that moved, tbg1's vertical blank
  handler's CSR read waited for the GS's backlog instead (20-91 ms). tbg1's title at `TOKYOBUS_SPEED=2`: vertical
  blanks 2 ms or more late 296 -> 0, a period or more 8 -> 0, the latest 149 ms -> none; tbg2's Options save: 1-6
  late by 2-4 ms, none a period.
- `TOKYOBUS_FINE_TIMER=0` (Windows): the system's timer left at its usual 15.6 ms tick instead of 1 ms for the run
  (`use_fine_timers`). With the tick, until something else in the process raised it (about 0.7 s in, as the
  graphics device was made), the clock thread's waits woke a tick late: tbg1's first 0.7 s had 19 vertical blanks a
  whole period late (17 to 31 ms), and the null card ran short 4 times in the run.
- `TOKYOBUS_IOP_HOST_THREAD=0`: the disc reads (sceCdRead, sceCdReadChain, fileio's cdrom0:, LIBSTM's) and the memory
  card's calls are done inside the RPC call on the guest's thread, as before the host thread (docs/iop.md, "The host
  thread"). `TOKYOBUS_IOP_HOST_WAIT=1`: they stay on the host thread, but an answer whose time has come waits for its
  work there, so every answer lands at its own time whatever the host's speed (the tests run so).
- `TOKYOBUS_TRACE_GIF=1`: every transfer to the GS (path, size, first quadword).
- `TOKYOBUS_TRACE=<first blank>-<last blank>` (`trace.hpp`): from the first vertical blank to the last, each guest
  thread's kernel calls (Enter/Leave with the call's number and a0), its waits on SleepThread and WaitSema, the threads'
  starts, the vertical blanks, the DMA channels' starts and ends and the pictures composed, to `trace.bin` in the current
  folder at the last blank (or at the run's end). `TOKYOBUS_TRACE_EVENTS=<n>` sizes its buffer (8 Mi events, 1 to 2^28).
- `TOKYOBUS_SHOTS=<prefix>`: every `TOKYOBUS_SHOT_EVERY`th picture (default 120) to `<prefix>_<n>.bmp`; with a
  window, the GPU renderer's picture (`GsVk::read_picture`, the game's frame only, no menu).
- `TOKYOBUS_PRESS` (headless: a pad in port 1; with a window: added to the player's input; `frame_tools.hpp`,
  18 Wheeler's design): events by picture, `<control>[=<value>]@<when>[,...]`, all valid or the run stops naming the
  bad one. Controls: the DualShock 2's `cross circle square triangle l1 r1 l2 r2 l3 r3 start select up down left right`
  (bare: pressed all the way; the pressure-sensitive ones take `=<0-255>`), its sticks `lx ly rx ry=<0-255>` (128 the
  middle), and a steering wheel (`WheelState`, to pad_wheel's DualShock mapping or tbg2's LGDEV as `[wheel]` says):
  `steer=<-100-100>` (percent of lock), `accel`, `brake` (bare: floored; `=<0-100>`), `wheel-<button>`,
  `wheel-extra1`, `wheel-extra2`. `<when>`: `<first>` (ten pictures), `<first>+<length>`, or
  `<first>-<last>/<every>[+<length>]` (every at least 20). Pictures are the picture clock: the game's flips, and 60 a
  second after a second without one (the clock TOKYOBUS_CLOCK=frames uses, counted whichever clock is chosen). Buttons
  add to the player's, active values replace theirs. Without an `@` the older form still works:
  `<from>-<to>:<buttons hex>[/<period>][,...]`, Ps2Button bits held between two times in seconds, or tapped a quarter
  second each period. E.g. `start@1500-1700/40,circle@1800-2600/40,accel=80@3200+900,steer=-40@3700+200`.
- `TOKYOBUS_SHOT_AT=<picture>[,...]` (with TOKYOBUS_SHOTS): the game's own picture at each of those pictures (the
  renderer's: never the window or the desktop) to `<prefix>_<picture>.bmp`, instead of every SHOT_EVERY'th.
- `TOKYOBUS_PICTURES=<n>`: the run ends (exit 0) once the picture clock reaches n and the shots asked for are taken
  (five seconds at most), logging `TOKYOBUS_PICTURES: reached <n>`.
- `tools/check/run_smoke.ps1 -Runtime <exe> -Disc <iso> -OutputDirectory <new folder> -Mode Title|Practice|Wheel|Save
  [-Headless [-Gpu]] [-DataFolder <folder>] [-CaptureAudio]`: a scripted run in a data folder of its own with these switches
  (and no other TOKYOBUS_ one from the shell), failing if the game fails, hangs or misses a picture; the frames in
  `<out>/frames`, the logs beside them.
- `TOKYOBUS_CLOCK=frames`: TOKYOBUS_PRESS, TOKYOBUS_MENU and the shots timed by the game's flips (DISPFB changes, 60 to
  a second; host time added while no flip comes for over a second) instead of the host's clock, so a slow software run
  and a fast GPU run reach the same screens at the same "times". `TOKYOBUS_CLOCK=chains`: the same, counting the
  game's VIF1 chains (one a frame) instead of its flips; for tbg2, which never flips DISPFB and so otherwise runs its
  scripts by the host's clock (60 a second in its menus, 30 while it drives). Its scripts then land on the same
  screens whether the host keeps up or not: two tbg2 runs at TOKYOBUS_SPEED=2 by the host's clock reached the title
  some hundred pictures apart; by chains, five runs reached the same menus at the same pictures (one whose card
  already held a save got there about 150 pictures sooner).
- `TOKYOBUS_SPEED=<n>` (headless only, 1 to 8; `dev_clock.hpp`): the machine's clock runs n times the host's: the
  vertical blanks, the EE's timers, COUNT and the performance counters, the kernel's alarms, the IOP's work (CD reads)
  and the mixer with its null card, and the picture clock's host part. A run gets as far in less time as long as the
  host keeps up; when it doesn't the game drops frames (its logic goes by its frames), so script by
  `TOKYOBUS_CLOCK=frames` (tbg1) or `chains` (tbg2). Measured on the GPU renderer (2026-12-23): tbg2 at 2 and chains
  from boot to driving and its pause menu (4250 pictures) in 61-69 s, to the Options save in 37 s; tbg1's Practice to
  its pause (4620 pictures) in 63 s. At 3 and 4 the host fell behind (about 1.3 times real time while driving).
- `TOKYOBUS_SECONDS=<n>`: the run ends after n seconds of host time (either clock). It, `TOKYOBUS_FPS` and
  `TOKYOBUS_MENU`'s times are seconds as digits with at most one decimal point (`frame_tools::seconds`): anything else
  (`10s`, `-1`, `1e3`) stops the run saying so, rather than reading as 0 (no end, no reports).
- `TOKYOBUS_MENU=<t>:<action>[,...]` (window): the F1 menu driven by script (`Menu::script`): `open`, `close`,
  `capture` (F9), `page=Picture|Performance|Play|Wheel`, `set=<section>.<key>=<value>` (a settings line changed and
  applied as the menu's own controls do), `window_shot` (the window as shown, menu included, at the next present, to
  TOKYOBUS_SHOTS's prefix as `_1<time in sixtieths>.bmp`; `Display::read_window_next`, the swapchain image only).
- `TOKYOBUS_FPS=<s>` (window): every s seconds the presented frame rate and frame times, the pictures composed, the
  game's flips and how many vertical blanks lay between them (1, 2, 3, 4+), and GsVk's counters (batches, draws,
  shader-blend copies, target uploads, write-backs, texture uploads and those found unchanged, new pipelines), its
  passes with what they load (and whether a sprite over every pixel begins them, which would make the load needless), and
  the VIF1 chains started (`dmac::starts`): tbg2 never changes DISPFB, so its frames are counted by those (one a
  frame) and `TOKYOBUS_CLOCK=frames` falls back to the host's clock with it.
- `TOKYOBUS_WAV=<file>`: the mixer's output (48 kHz stereo) also written to a WAV file, with the window or headless
  (the null card pulls the mixer at the card's rate, TOKYOBUS_SPEED times it, so the file holds the game's own 48 kHz
  either way; `run_smoke.ps1 -Headless -CaptureAudio`). Headless sound checks (2026-12-23, 21:9, speed 2): tbg1 boot to
  the pause (181 s of sound) and tbg2 boot to driving off the first stop (126 s): no dropouts (no 2.7 ms block silent
  between loud ones), no clipping in tbg1; tbg2 reached the SPU2's clamp in 230 samples (its menu music's loudest
  moments, the mix over full scale before the master volume, as the console clamps it). Both oddities found then are
  explained and fixed (TOKYOBUS_SOUND_TRACE, 2026-12-23): tbg1's 0.6 ms pulse at 19195 was a voice stream playing its
  VAG's padding block (`docs/sound.md`, SSD); tbg2's hard stops were LIBSND2 notes keyed on over notes still sounding,
  its init masks having been read as its only four voices (`docs/sound.md`, LIBSND2). Pitch: tbg2's 773 PCM streams are
  all 48 kHz mono and start at PITCH 0x1000; its HD samples' rates are 11025-48000 Hz values, notes at equal-tempered
  steps from them (0x0eb3 = 44100 Hz, 0x1285 four semitones up); tbg1's SE banks are 22050 Hz (0x0759), its guide
  voices and jingles 44100 Hz (0x0eb3), its BGM 48 kHz into the data input. Nothing found off.
- `TOKYOBUS_SOUND_TRACE=<file>`: the SPU2's key ons (address, pitch, ADSR, volumes, and the level the voice had, which
  the key on cuts), key offs, voices ended by their data's end flag, volumes or pitches written to 0 on a sounding voice,
  the data input's volume and clears, the sound modules' RPC calls (first four words) and LIBSND2's command words, each
  line led by the mixer's output frame: the frame of TOKYOBUS_WAV's file, so a click in the WAV is found in the trace.
  LIBSND2's lines also give, at each note's key-on, the voices it owns and how many are sound effects' (`busy`, `se`),
  each voice it steals (whose, for whom, its envelope, held or released) and each note it drops (and whether the SE
  cap dropped it).
- `TOKYOBUS_SOUND_MUTE=music,se,stream` (any of the three): LIBSND2's sequences, HD note sound effects or PCM streams
  written at volume 0, with their voices, steals and caps as they are, to measure one part of tbg2's mix alone in a
  TOKYOBUS_WAV recording.
- `QILIN_PRIORITY=normal`: the priorities stay the system's. Otherwise on Windows the process raises itself to above normal
  at the start (`fault.hpp`'s `run_above_background`, as the Dreamcast ports do), so other programs keeping every core
  busy don't take the processor from the game's threads; the texture packs' reader and the pipeline cache's writer
  lower themselves to the lowest level within it, which is other programs' normal. Elsewhere the threads a picture waits
  for are raised one by one (`host/`'s `thread_priority.hpp`): the class for what the user waits for on macOS; the
  priority Android's own drawing has, with a performance hint session told the busiest thread's work at each vertical
  blank; on Linux what the user's limits allow, or else through the desktop (RealtimeKit or its portal, at most half of
  what it serves a user), and for the clock thread a short time slice.
- `TOKYOBUS_RAM_AT_EXIT=<file>`: RDRAM written to the file when the game exits or the run ends.
- `TOKYOBUS_SHOT_RAM=1` (with `TOKYOBUS_SHOT_AT`): RDRAM also written at each of those pictures, to
  `<prefix>_<picture>.ram` beside its `.bmp`, to compare a game's state between pictures of one run. Copied on the
  GS's thread, written on threads of their own (waited for at the run's end): written on the GS's thread, each 32 MiB
  file held the GS long enough for the game to drop frames, and a scripted run with the dumps went to other screens
  than the same script without them (tbg1's Practice script ended in the passengers' talk instead of driving). The
  pictures are written the same way (2026-12-23): each write ends with a flush to the disk, and behind the dumps' flushes
  a picture took up to 1.6 s, the GS fell behind the game's picture clock and a tbg2 run at 4:3 with dumps every 10
  pictures stopped with "requested pictures were not captured". The run's end also counts a picture saved as progress,
  so a renderer still working through its frames is given its five seconds from its last shot.
- `TOKYOBUS_POKE=<address>=<byte>@<picture>[,...]` (address and byte in hex): the byte written into RDRAM once the
  picture clock reaches the picture, for test shots of screens a short run doesn't reach. It is written from the
  host's thread while the EE runs. tbg2's scene manager (2026-12-23, from the EE code) is at 0x2a6790: +4 its state,
  +5 the current scene, +6 the next one asked for (−1 none); scenes are registered by id with a name and four
  callbacks (0x1398f0) and asked for by 0x139690. Ids: Boot 3, Logo 4, Title 5, NewGame 6, Game 7, GameResult 8,
  Option 9, Save 10, Load 11, NowLoading 13, ModeSelect 14, DriverMode 18 (the driver mode's menu), CarSelect 19,
  SetGame 25, SetSound 30, BusStop 34. A poke of the next scene alone does not change the scene: the manager waits for
  the screen's fade (0x188690, floats at 0x1d1605c/0x1d16060) that the asking code starts. The pause menu's
  リタイア goes back to DriverMode, not to the results; GameResult is asked for only at a course's end (0x14c0a8).
  The fade's state (0x188690): speed (0x1d16060) below 0 is 2, above 0 is 4; at 0 the level (0x1d1605c) at or below 0
  is 1, under 90.0 is 0, else 3. So the results can be reached for a test shot: `2a6796=08` with the level 90.0
  (`1d1605c..f` = 00 00 b4 42) and the speed 0 (`1d16060..3` = 00), all at one picture, while driving (picture 3800 of
  `Tbg2Drive`'s presses): GameResult shows (all points 0). At 21:9 it stays whole in the middle 4:3, as a menu.
  CarSelect's first confirm opens the control-type dialog (ノーマル / シンプル, 0x155e30) in the driver mode (0) and
  mode 6; `run_smoke.ps1 -Mode Tbg2Drive`'s presses open it at about picture 2200 and take ノーマル at 2260.
- `TOKYOBUS_VU_DUMP=<file>`: VU micro memory written to the file when no translation matches it.
- `-DTOKYOBUS_HOST_SYMBOLS=ON` (MSVC) with `TOKYOBUS_PROFILE=1`: the guest threads and the clock thread are sampled and
  the log names the lifted functions they spend their time in (`ee_00145098`): where a thread that stopped making
  kernel calls is spinning.
  `TOKYOBUS_PROFILE=<first>-<last>` samples between those vertical blanks only (one scene; any other value than 1 or
  such a range, first below last, stops with the forms); a crash report lists the
  host frames too ("host frames:") when the symbols are there.

## Progress

**tbg1** (headless, 2026-12-10): the boot, the IOP reboot with IOPRP213 and the module loads run; the game patches its
allocator entries (above, "Code the game changes") and gets its memory pool; then the SUCCESS and FORTYFIVE logos, the
opening (the bus driving in) and the title screen ("PRESS START BUTTON") draw correctly; then, with Start and Circle tapped (TOKYOBUS_PRESS), the memory card
slot select (slot 1), FILE SELECT (new file), MODE SELECT, the practice menu with the instructor, the course card,
and a practice course in the bus: the cab and passenger view with its HUD (clock, speed), passengers boarding, the
pause menu (CONTINUE / RETIRE). On the GPU renderer headless (`TOKYOBUS_HEADLESS=gpu`, 2026-12-23) Practice reaches the bus at
picture 3300 in under 90 s, and the Save mode's script writes the card (`BISLPM-65032BUS001`); the bus stays at its
first stop at speed 0 with Circle held (pictures 3900-5400): Circle is not tbg1's accelerator. Its pedals are R2 (or R1)
and L2 (or L1) by pressure (docs/wheels.md); with the course's talk tapped through by Circle (to 5100) and R2 held
from 5200 the bus drives off at once, 10 to 17 km/h within two seconds (the game's penalties for a sudden start and for
doors left open: Cross shuts the doors first), and L2 brings it back to a stop (2026-12-23). The view at the first stop
looked like a dark canopy over streaked blue glass, the camera looking up, on both renderers: VU1's clipper never
clipped (docs/vu.md, "MAC / status / clip flags"). Fixed, picture 4700 is the bus seen from behind at
the stop under its shelter, the exhibition hall's station ahead, and with R2 alone the bus drives straight on at
33 km/h by picture 5450 while the road bends right: the kerb it meets is the game's (steer), not the camera. Choosing RETIRE stopped at an SSD voice-stream status of handle 0 (now answered,
docs/sound.md). What it took, beyond the allocator patches:

- D_CTRL starts with DMAE set, as the kernel leaves it (tbg1 never writes D_CTRL; its VIF1 chains waited).
- The performance counters (COP0 25: mtps/mtpc/mfps/mfpc): PCR0/PCR1 count processor cycles (event 1) from the host's
  clock; any other event stops the game. tbg1 paces its frames with PCR0 (0x142098 sets it, 0x139174 reads it).
- Status: mfc0 reports EIE from the kernel's interrupt switch and the rest (IE included) from the thread's own
  Status. Folding IE into "off" made 0x142098's `di; mfc0; ori; or EIE; mtc0; eret` write IE 0 and leave interrupts
  off for good (its VBLANK handler stopped after 44 runs).
- Interrupts are delivered alongside a thread that polls memory after 0.3 ms (was 4 ms): tbg1 spins on a flag its
  VBLANK_START handler sets and its VBLANK_END handler clears 1.43 ms later; delivered together they cancelled.
- The VU1 branch the game rewrites before each `MSCAL 0x2fd` (docs/vu.md, "Branches the game patches").

Headless runs use the GS's software renderer, which is slow on this game's full-screen layers: the game makes about 5
frames a second there, so its logos last tens of seconds (it counts frames). The window's GPU renderer is the one to
judge speed by.

**tbg1 in the window** (GPU renderer, 2026-12-10, part J): boot to driving at 60 presented frames a second at 1x, 2x
and 4x on a GTX 1080 Ti, the game at its own 60 (menus) and 30 (driving) flips a second; numbers and what it took in
docs/gs.md, "Measured". Checked with the development aids above, without touching the desktop (TOKYOBUS_SHOTS for
the game's pictures, `window_shot` for the window with the menu):
- The GPU pictures match the software renderer's at the same points (slot select, pause menu, driving; 1x).
- The F1 menu opens over the paused game and draws all four pages (Picture, Performance, Play, Wheel) through
  `TOKYOBUS_MENU`; render resolution 1/2/4, aspect ratio (4:3 <-> 16:9), HUD placement, SMAA, FSR, the CRT look and
  anisotropy all apply while the game runs (`render_changed`; render resolution and aspect ratio were "from the next
  start" before).
- Pause holds the game and the sound: with the menu open the game's flips stop and the mixer's output
  (`TOKYOBUS_WAV`) stops growing (a 330 s run with 36 s of menu gave 293 s of sound); both go on after it closes.
- Sound through the host mixer: SSD's BGM streams (fn 0x2000, the `SOUND/BGM/*.INF` PCM, from the title on), its
  bank load (0x300) and bank entry plays (0x700) were seen with `TOKYOBUS_TRACE_RPC`, and the WAV carries them
  (RMS 1,000-4,000 through menus and driving, silent at the logos).
- Widescreen: docs/gs.md, "Widescreen".
- Soak: 40 minutes in the window (TOKYOBUS_CLOCK=frames, the accelerator tapped, Start every 150 s, Triangle every 37 s)
  went round practice course -> result -> menu about ten times (the in-game date 9/1 to 9/9, experience 0 to 350
  points) without a stop: 143,859 vertical blanks, every 60 s period 59.9 fps presented (1% low 43-53), the game at
  60/30 flips. Headless it is too slow for this (the software renderer: about 5 flips a second).
- Fixed on the way: the clock thread presented pictures while the main thread drew the menu (ImGui is one thread's:
  crashes in `ee_0010fa20`'s callees); the display's descriptor pool ran out while driving; the run's end hung
  (the mixer's thread held at the pause point and joined) and then crashed (the game's thread drawing through the
  Vulkan renderer after it was destroyed: it goes back to the software one first).

**tbg2** (SLPM-65982 1.02, a complete image): boots, shows the card check, SUCCESS, VOLTEX and the title, and goes
through the menus by scripted input (`tools/check/run_smoke.ps1 -Mode Tbg2Title` / `Tbg2Drive`): Start at about
picture 1300, then Circle through the game select (a new game), the mascot's words, the mode select, Driver Mode's
departure, the course (反96 五反田駅行き) and the bus, "Now Loading" (about picture 3400), the first stop with its
three-panel boarding view, and out on the street behind the bus with traffic, the HUD and the clock running. No
stop in runs of up to 8400 pictures. Measured (TOKYOBUS_FPS, window, GPU renderer):
- The window presents 59-60 pictures a second throughout. tbg2 never changes DISPFB (it draws into one frame buffer
  and the GS shows it), so the flip counter stays at 1; its frames are counted by its VIF1 chains instead (one a
  frame, logged as "VIF1 chains started").
- The game asks for 60 (menus) or 30 (driving) frames a second: its main loop (EE `0x1c38f0`) resets timer 1
  (HBLANK), runs the frame, and waits for `table[n] - 30` lines (`0x12faf0`, n at `0x1e54740` = 1 or 2), then
  waits for the GS paths (`0x103000` polls VIF1's and GIF's CHCR), for the vertical blank, and starts the next
  frame's VIF1 chain (`0x1302f0`). On the console that chain draws while the next frame's logic runs.
- Game frames a second (VIF1 chains per 5 s / 5, Tbg2Drive to picture 7800, window, GPU renderer):

  | | menus | boarding view | street |
  |---|---|---|---|
  | before | 28-57 | 8.3 | 7.3 |
  | flags only where read | | 8.3 | 7.6 |
  | + the SIMD fast path | 30-55 | 10-10.6 | 9-9.4 |
  | + VIF1 on its own thread | 46-58 | 15-16 | 14-15.8 |
  | + GS on its own thread, block-row texture uploads, fused madd, whole-register moves | 53-58 | 21-23 | 24-26 |
  | + VU registers in locals, VIF unpack fast path | 51-60 | 29-30 | 29.8-30 (the game's own rate) |

- Why it was slow: the game's own CPU work is about 2 ms a frame; VU1 runs 4.3 million cycles a frame on the street
  (one program, `vu1_25a0bef16c1964a2`), with the GIF/GS next. The translated VU code with the bit-exact integer
  float model ran about 3x slower than the hardware, all of it on the game's thread after CHCR's write, so a frame
  took the game's 31 ms wait plus the drawing.
- What changed (docs/vu.md, docs/gs.md): the VU programs compute MAC/status only where they can be read (tbg2:
  nowhere), and add/sub/mul/madd/msub take a 4-wide path bit-identical to the exact model (about 97% of ops). VIF1
  chains run on a worker thread ("VIF1 alongside the EE", dmac.hpp): the EE waits for the chain only when it touches
  what the chain does (VIF1's/GIF's channel registers, D_CTRL/D_ENABLEW written, the VIFs/GIF/GS registers, VU
  memory); the scratchpad's and SIF's channels go on meanwhile (syncing on every DMAC register cost a wait at
  SPR_FROM's QWC each frame and no gain). GIF packets go through a queue to a GS thread (main.cpp `GsThread`):
  the guest's GS register accesses, SetGsCrt and readbacks first wait for the packets queued before them, so the
  GS sees the same calls in the same order. T8/T4 uploads covering whole rows of blocks write each word once
  (gs.cpp; uploads are about 3.3 MB a frame on the street).
- Measured on the street with a timeline before the GS thread: a VIF1 chain took about 50 ms (kick to end) and the
  EE waited about 18 ms of it at `0x103000`. The VIF1 thread was then about 48% VU program, 25-33% GIF/GS
  (texture uploads 18% before the block path), 6-9% unpack.
- Profiled on the street before the last row (TOKYOBUS_PROFILE=5400-5950): the VIF1 thread was 89% busy, 63% of it
  the street program (`vu1_25a0bef16c1964a2` 52%, its out-of-line `to_int`, `clip`, `div` the rest) and 17% UNPACK;
  the GS thread waited 41-49% of its time and the game's thread spins in its own frame wait, so VIF1 set the pace.
  The translated VU programs now keep every register in locals (docs/vu.md, "Registers in locals") and do ftoi, clip,
  max/mini and the flag nibbles on whole SSE2 registers; UNPACK without mask or row mode and with CL >= WL copies
  each vector straight to data memory (no division or per-field switch per vector). The VIF1 chain now fits the
  game's 30-frame budget.
- `TOKYOBUS_VIF1_SYNC=1` and `TOKYOBUS_GS_SYNC=1` run the chains and the GS on the starting thread as before.
- Pictures checked from the game's own captures (menu, boarding view, street with traffic and HUD): unchanged.
- Sound: the title is silent until Start; then music and SEs in the menus (RMS 2,200-2,500 in the WAV) and the
  boarding view's (400-1,300). On the street the WAV is silent: the game starts SEs on port 3 (likely the engine) at op 8
  volume 0 and sends no volume change in the 25 s it stood at the stop with no accelerator. Whether the real game
  is silent there was not checked.
- The F1 menu opens over tbg2 and pauses it (no VIF1 chain while open); the window shot shows "Tokyo Bus Guide 2 -
  settings (the game is paused)".
- The attract demo (from about picture 5600 when the title is left alone) showed its caption strip (the title's
  "press the Start button", a 512x32 CT32 texture at TBP 0x3985 that decodes correctly) as noise, and one flat colour
  between its shots. Found headless (2026-12-17, software renderer: the same noise, so not the GPU renderer): the
  caption's PACKED packet is PRIM, RGBA, then ST (Q 1.0) and XYZ2 per corner, and the GS held a packed ST's Q until
  the next RGBA, so the sprite took the previous 3D packet's Q (about 0.0044, a 1/w) and sampled texels hundreds
  apart. A packed ST's Q is now the vertex's Q at once (docs/gs.md, "GIF"); the fades' full-screen sprites, drawn the
  same way, were the flat colours.
- Headless (TOKYOBUS_HEADLESS) tbg2 waited for good before its first picture: its sound driver's timers run in the
  mixer (SoundSystem::render), which only the window started. Headless runs drive the mixer into a silent device.
- Widescreen: not supported for tbg2 (docs/gs.md).
- Not checked: the memory card's save and load (a new game writes nothing up to the street), wheels (LGDEV) with
  the game. The software renderer (headless) draws the logos, the title and the attract demo; it makes far fewer
  frames a second than the window, so the attract starts much later in pictures.
- Headless on the GPU renderer (`TOKYOBUS_HEADLESS=gpu`, 2026-12-23): Tbg2Drive reaches the street at picture 6000
  in about 110 s. With a scripted wheel (LGDEV, `accel`/`steer` from the start) the menus still go by the pad's
  Circle and the stop is reached the same. Circle is not tbg2's accelerator: its "Analog" key configuration
  (docs/wheels.md) reads the accelerator from R1's pressure and the brake from L1's. Held from picture 8300 (once the
  boarding is over and the doors have shut on their own), R1 drives the bus off the stop: 20 km/h at picture 8500
  (with the game's penalty for a sudden start at full pressure), the distance to the next stop down from 184 m
  to 153 m by 8900 (2026-12-23). R1 held from before that point does nothing (not traced further). A new game writes
  nothing to the card up to the first stop.
