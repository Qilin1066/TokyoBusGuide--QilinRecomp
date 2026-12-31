# The IOP (part G): SIF, loadfile, cdvd, fileio, pads, memory cards

The IOP's processor is not executed. What the EE sees of it is answered natively in `tokyobus/src` (library
`tokyobus_iop`, `cmake/parts/32-iop.cmake`): the SIF registers and DMA, the SIF command/RPC protocol, and the RPC
servers the games' EE libraries bind. The games' own lifted libkernel/libcdvd/libpad/libmc code runs unmodified
against it. Everything here was read from the two boot ELFs (no symbols) with throwaway scripts (capstone, a small
register tracker over `jal` sites); addresses below are the ELFs' virtual addresses.

| File | What |
|---|---|
| `sif.hpp` | register addresses, `sceSifGetReg` numbers, SMFLG bits, command ids, `SifReply`, `SifState` |
| `iop.hpp/.cpp` | `Iop`: SIF registers/syscalls, command handling, RPC registry (`IopServer`), module loader (loadfile 0x80000006), IOP heap (0x80000003), reboots |
| `cdvd.hpp/.cpp` | `Disc` (ISO 9660 image reader and lookup), `Cdvd`: cdvdfsv's servers 0x80000592-0x8000059C |
| `fileio.hpp/.cpp` | fileio 0x80000001 (cdrom0:, tty:, host0: refused) |
| `pad.hpp/.cpp` | padman 0x80000100/0x80000101, DualShock 2 |
| `memcard.hpp/.cpp` | mcserv 0x80000400 (folder-backed card), mcxserv 0x80000420 (no PocketStation) |
| `iop_lgdev.hpp/.cpp` | LGDEV 0x046D046D (Logitech wheel driver): no device |
| `tests/iop_test.cpp` | fake-EE protocol round trips, synthetic ISO, memory card folder |

## What each game loads and binds

Module paths are in the ELFs' data; the modules on the discs (`MODULES/`) are a superset: tbg1's disc carries
ILINK, ILSOCK, INET, PPP, AN986, IOPMEM, MSIFRPC, MTAPMAN, USBD, USBMLOAD and tbg2's CDVDSTM, LIBSND, USBKB,
USBMLOAD, **but no code in either ELF names them**, so they are not loaded (leftovers of the SDK's sample set). A load
of any of them stops the game with the module's name.

| | tbg1 (SLPM-65032) | tbg2 (SLPM-65982) |
|---|---|---|
| reboot | `rom0:UDNL cdrom0:\MODULES\IOPRP213.IMG` (`sceSifRebootIop` 0x1475d0) | `...\IOPRP300.IMG;1` |
| modules (paths in the ELF) | SIO2MAN, PADMAN (also built as `cdrom0:\` + name by the AisBase framework), MCMAN, MCSERV, MCXMAN, MCXSERV, LIBSD, SSD | SIO2MAN, PADMAN, MCMAN, MCSERV, USBD, LGDEV, LIBSD, MODMIDI, MODMSIN, MODSEIN, MODSESQ, MODHSYN, SDHD, LIBSTM, LIBPCM, LIBSND2 |
| libraries | libpad "2130", libmc, libmcx (PocketStation), libcdvd (incl. sceCdSt*), libkernel (old fileio) | libpad "3020", libmc, libcdvd, libkernl "3000" (new fileio), liblgdev 1.11.036 |
| `sceSifBindRpc` / `sceSifCallRpc` | 0x1455b0 / 0x145780 | 0x10aa48 / 0x10ac28 |
| servers bound | 0x80000001 fileio, 0x80000006 loadfile, 0x80000592/593/595/596/597/59A cdvd, 0x80000100/101 padman, 0x80000400 mcserv, 0x80000420 mcxserv, **0x00022348** (SSD, sound) | 0x80000001, 0x80000003 heap, 0x80000006, 0x80000592/593/595/597/59A/59C, 0x80000100/101, 0x80000400, **0x046D046D** LGDEV, **0x00020005, 0x00030002, 0x00090004** (sound modules) |
| module versions (IRX .iopmod) | PADMAN 0x402, MCSERV 0x20B, MCMAN 0x212, MCXSERV/MCXMAN 0x201 | PADMAN 0x422, MCSERV 0x210, MCMAN 0x230, LGDEV 0x10B |

Sound servers (SSD 0x22348 with function codes 0x1..0x90000 as bit flags, the tbg2 ones) are part H's: they
register into `Iop` (below).

## The SIF as libkernel drives it (both ELFs, same code)

- `sceSifInitCmd` (tbg1 0x144838): if software register 0 (`GetReg(0x80000000)`) is set it sends CHANGE_SADDR,
  else it waits for SMFLG bit 0x20000, reads SMCOM (the IOP's command buffer), stores it in software registers 0/1,
  and sends INIT_CMD (0x80000002, opt 0) whose word 0x10 is its receive buffer. It registers a DMAC channel 5
  handler (0x144d50) and arms the channel with `sceSifSetDChain` if D5_CHCR isn't running.
- Packets (`sceSifSendCmd` 0x144b98): a 16-byte header {psize | dsize<<8, dest, cid, opt} and up to 0x70 bytes, sent
  with `sceSifSetDma` to the IOP's command buffer (attr 0x44), preceded by the extra data transfer (src -> dest,
  dsize) if any.
- Receiving: the channel 5 handler copies the packet (size in byte 0) out of the receive buffer, re-arms the channel
  (`isceSifSetDChain`) and calls the handler by command id: system (bit 31) ones from a table, the rest the user's.
- `sceSifInitRpc` (0x144f40): registers handlers for 0x80000008 (RPC end), 0x80000009, 0x8000000A, 0x8000000C
  (requests *to* EE servers, unused by these games), then sends INIT_CMD opt 1 and waits for its software register 0
  (`sceSifGetSreg(0)`, set by a SET_SREG packet from the IOP) before `SetReg(0x80000002, 1)`.
- RPC packets (offsets): 0x10 rec_id, 0x14 pkt_addr, 0x18 rpc_id, 0x1C client; bind 0x20 sid; call 0x20 fn,
  0x24 send size, 0x28 receive address, 0x2C receive size, 0x30 rmode, 0x34 server; the send data goes to the
  server's `buff` (from the bind answer) as the packet's extra data. Rdata (sceSifGetOtherData) 0x1C recvbuf,
  0x20 IOP src, 0x24 EE dest, 0x28 size.
- RPC end (0x80000008) as the EE's handler 0x145240 reads it: 0x20 the request's cid; bind: 0x24 server, 0x28 buff,
  0x2C cbuff (the library loops on `client.server == 0`); call: the client's end function, then the semaphore;
  the packet is freed (so `sceSifCheckStatRpc` turns idle) only by the end: **every call gets an end**, whatever its rmode.
- Reboot (`sceSifResetIop` 0x147430): RESET (0x80000003) packet {0x10 arg length, 0x14 mode, 0x18 "rom0:UDNL ..."}
  straight to the command buffer, then the EE clears SMFLG 0x10000|0x20000 and software registers 0 and 2, and
  `sceSifSyncIop` waits for SMFLG 0x40000.

### Native side

`Iop::sif_set_dma` copies each transfer into the IOP's 2 MiB and handles a packet landing on the command buffer
(`kIopCmdBuffer` 0x1F000, which SMCOM holds) at once. Answers queue as `SifReply` (EE memory writes, then a packet)
with a due time; `Iop::poll()` writes the next due one into the EE's receive buffer when the channel is armed and
latches the channel 5 interrupt (`Host::sif0_irq`): one packet per interrupt, as the hardware chain does. Calls are
answered in order (a slow disc read holds back later answers, like the IOP's one RPC thread). A reboot drops servers,
modules, queued answers and the heap, restarts the ROM services (fileio, loadfile, heap, cdvdfsv) and sets SMFLG's
three bits `reboot_cycles` later (they must come after the EE cleared them).

Unknown SIF commands, binds of an id nobody registered, unknown function numbers: `rt::fatal` with the number.

## Services

**loadfile 0x80000006**: fn 0 `sceSifLoadModule` {arg_len, modres, path[252] @8, args[252] @0x104} -> [0] id,
[4] modres (tbg2 receives 8 bytes); fn 6 `LoadModuleBuffer` (IRX already in IOP memory: identified by its
.iopmod name); 0xFF init (sceSifLoadFileInit) -> the booted IOPRP image's LOADFILE version, 4 ASCII bytes ("IOPRPnnn"
gives "nnn0": "2130" for tbg1, "3000" for tbg2), which libsif compares with its own; asked before any IOPRP reboot it
stops the game. Modules are known by file name (`module_name_of`: device, folders, extension and ";1"
dropped, upper case); a sound module nobody registered says so.

**IOP heap 0x80000003** (tbg2): 1 alloc(size) -> address (64-byte blocks in 0x100000-0x1F0000), 2 free.

**cdvd** (libcdvd at tbg1 0x147560..0x14a400): 0x80000592 init (-> 1). 0x80000593 S-commands: 1 ReadClock (BCD,
the console's clock: the settings' [console] time_zone, as the memory card's dates), 3 disk type (0x14 DVD / 0x12 CD by size), 4 error, 5 tray, 0xC status (0x0A paused), 0x16 break,
0x22 mmode, 0x23 thread priority. 0x80000595 N-commands: 1 **Read** {lsn, sectors, EE buffer, mode (data pattern
@0xE must be 0: 2048-byte sectors), EE align record @0x10, EE word @0x14}: the data is written straight to the
buffer and the align record's two size words zeroed (the end function 0x147780 then has nothing to fix up); answered
after `read_cycles` (DVD 4x 5.54 MB/s, CD 24x 3.6 MB/s + 0.5 ms; `Config::instant_cd` for none). 5-8 seek/standby/
stop/pause, 0xE disk ready (-> 2). 0x80000597 search file: tbg1 sends 0x124 bytes {sceCdlFILE (0x20), name @0x20,
EE result address @0x120}, tbg2 0x12C {sceCdlFILE (0x24), name @0x24, address @0x124, layer @0x128}; -> 1 found and
the sceCdlFILE {lsn, size, name[16], date {0,s,m,h,day,month,year16}} written there. 0x8000059A blocking disk-ready
(-> 2). 0x80000596 fn 1 (tbg1's `sceCdInit`, 0x147c98: nowait, no data, end function 0x147780 with argument 0xB)
is ended at once with nothing written (its semaphore has a maximum of 1; the callback it would arm is never called by
the game). 0x8000059C fn 0 {mode} (tbg2's libcdvd 3.0 `sceCdDiskReady`, called at boot; it falls back to 0x8000059A
when the server is missing) -> 2 (complete); other functions fatal. N-command **0xF ReadChain** (tbg1 0x148308,
called by the game at 0x1985e0): {lsn, sectors, buffer} x up to 64 ending with lsn -1, mode @0x30C (data pattern
@0x30E must be 0), EE status word @0x310 (zeroed by the EE, never read back: not written); a buffer with bit 0 set is
IOP memory; answered after the chain's read time. Stream reads (N-command 9, `sceCdSt*`): tbg1's wrappers are
unreachable from its code, tbg2 uses only N-commands 1 and 0xE: still fatal if used.

The disc image is opened at the first disc access (after main.cpp has read SYSTEM.CNF and the boot ELF from it). No
image and a read (Read, ReadChain, fileio) past the image's end are fatal: the game's own disc is always in the drive
here, so "no disc" or "not ready" would only leave the game waiting with nothing said. An image the host can't read or
open just now is opened anew and tried again for two seconds; then the player is asked, with the game paused, and the
read waits for the answer (disc_wait.hpp; the sound modules' reads too). From the first failed try, or once the
system has left a read unanswered for a second, the main loop pauses the game (DiscWait::trouble), so that what is read
ahead doesn't play on. Without a window it is fatal. A seek past the
end sets error 0x20.

`Disc` reads the ISO (64-bit offsets), finds paths case-insensitively with or without ";1" (a record written without
a version is version 1), caches directories; the
sound part can use `iop.cdvd().disc()` for its streaming (`find`, `read`).

**fileio 0x80000001**: tbg1 (old protocol, libkernel at 0x145f00..): 0 open {mode, ?, name[1024] @8}, 1 close {fd},
2 read {fd, buf, size, EE align record} (align record zeroed as above), 3 write {fd, buf, size, head, head[16]}
(only tty: -> the log), 4 lseek {fd, offset, whence}, 0xFF init. cdrom0: from the disc, tty: to the log, host0:
-> -19 (no such device), rom0:ROMVER (below); any other device (or none) -> -19, as ioman answers. A disc read is
answered after the drive's time for the whole sectors it reads (`read_cycles`), as in the 3000 protocol: the old
protocol's RPC is synchronous, so the EE thread waits as it would for the console's drive. **tbg2** (libkernl "3000"): called at boot for
`rom0:ROMVER` (libgraph's date check: `atoi` of the date must be > 20010608) and `cdrom0:\SYSTEM.CNF;1`; the game's
own data goes through sceCd. 0xFF init {EE completion area, its second block} -> "3000" + mode 0 (one completion
block; the version check at 0x10bd70 needs both). Every request starts {semaphore, EE result address, result size
(4), fd or mode}: 0 open (mode @0xC, name[1024] @0x14, EE file slot @0x414; 0x8000 asynchronous: fatal), 1 close
{fd @0xC}, 2 read {fd @0xC, EE buffer @0x10, size @0x14}, 4 lseek {fd @0xC, offset @0x10, whence @0x14}. The RPC
answers [0] = 1 (accepted); the result comes as SIF command **0x80000011** (libkernl's handler 0x10b630), sent first,
with the completion block {sema, function, result address, size, result, head size @0x14, tail size @0x18, ...}
(0x24 bytes) written to the completion area: the handler copies the result to its address and signals the semaphore.
Disc reads are answered after the read's time. Other functions (up to 0x1A) and 0x80000013 (a callback command) are
fatal. `rom0:ROMVER` reads "0170JC20030206\n" and a NUL (16 bytes): a Japanese 2003 console ROM 1.70, as
inferred, not read from a BIOS.

**padman 0x80000100** (libpad 0x19f680.. in tbg1): a 0x80-byte record per call, command at word 0:
0x10 init, 0x12 module version (-> PADMAN.IRX's, libpad checks the major: 4), 0x01 port open {port @4, slot @8,
EE buffer @0x10} (-> @0xC 1, @0x14 an IOP address the EE DMAs its actuator record to), 0x0E close, 0x0F end,
0x06 main mode {mode @0xC, lock @0x10} (-> @0x14), 0x08 act align (6 bytes @0xC, -> @0x14), 0x0A button info
(pressures, mask @0xC, -> @0x10), 0x0B vref (-> @0x1C), 0x0C port max (2), 0x0D slot max (1), 0x14 (unknown,
answered 0 @8, logged). The EE buffer is two 0x80 halves; `vsync()` writes the next one with a higher frame count:
data @0 {0, id 0x41/0x73/0x79, buttons (inverted, little-endian), rx, ry, lx, ly, 12 pressures}, mode table u16[]
@0x50 {4, 7}, frame @0x58, length @0x60 (4/8/20), modeConfig 2 @0x64, mode id @0x65, model 2 @0x66 (DualShock 2:
pressures), ready @0x67, 2 modes @0x68, mode offset @0x69, 2 actuators @0x6A (info @0x30), 1 combination @0x6B
(@0x40), state 6 (stable) @0x70, request state 0 (complete) @0x71, task 1 @0x72, pressure button mask @0x79.
Those offsets are where libpad's scePadRead/GetState/InfoMode/InfoAct/InfoPressMode read them. Input comes from
`Pads::set_input(port, PadState)` (settings.hpp's compose(); any thread); `Pads::rumble(port)` gives the motors
from the actuator record the EE DMAs ([4] = 1, bytes @12, mapped by act align). 0x80000101 binds; calls are fatal
(none seen). tbg2's libpad (3020) was checked at its call sites and field reads: the same commands, record offsets
and buffer fields as tbg1's; its new command 0x18 and SIF command 0x80000019 are reached only from 0x117228, which
nothing calls. No multitap (MTAPMAN is not loaded): slot 1+ fails to open.

**mcserv 0x80000400** (libmc 0x14a400..0x14b700 in tbg1; nowait calls with `sceMcSync` polling): descriptor
record (0x30) {fd @0, port @4, slot @8, size/flag @0xC, offset/flag @0x10, origin/flag/head @0x14, EE buffer @0x18,
EE record @0x1C, data[16] @0x20}; name record (0x414) {port, slot, flags, maxent, EE table @0x10, name[1024] @0x14}.
0xFE init (-> versions @4/@8, libmc refuses < 0x20A/0x20E), 1 GetInfo (-> type @record+0, free @+4, format @+0x90;
result -1 "new card" the first time, then 0), 2 Open (flags 1/2/3, 0x200 create, 0x40 mkdir), 3 Close, 4 Seek,
5 Read (data straight to the buffer, the fix-up record's sizes zeroed), 6 Write (head bytes from the record, the
rest read from EE memory), 0xA Flush, 0xC ChDir (old directory written to the EE buffer @0x10), 0xD GetDir
(mode 0 starts, 1 continues; 64-byte sceMcTblGetDir entries, "." and ".." in subdirectories; attributes 0x8427 dir,
0x8497 file), 0xE SetFileInfo (0x10: rename to the EE table entry's name), 0xF Delete (-6 if not empty), 0x10/0x11
Format/Unformat (empties the card), 0x12 GetEntSpace, 0x14 thread priority, 0x15 (blocking, port @4: taken as the
slot count, 1). tbg2's 0x35 (`sceMcUdCheckNewCard`'s) is unreachable from its code and stays fatal.

*Storage*: a card is a folder, `Config::memory_cards/card0` (port 1); port 2 is empty (-10). Folders are card
directories, files are files, so players can copy saves by hand. Free space is counted as the console does (1 KiB
clusters, two entries per cluster, 8000 free on an empty card). Times come from the host files. Before the first
change in a run (a folder or file made, a write, a rename, a delete, a format) `MemoryCards::set_before_change`'s
callback runs: main.cpp's copies the card into the saves' history (`save_history.hpp`, docs/settings.md); if it fails
the change is refused with -5 (denied), and asked again at the next change. A file is never written in place: a
handle's first write (or an open with the create flag over an existing file, which empties it) works on a copy,
`Config::memory_cards/.qilin-mc-pending-<port>-<n>`, flushed to the disk and renamed over the file at sceMcClose or
sceMcFlush; every handle's reads and seeks see the copy meanwhile. An I/O error or a full card closes the handle and
drops its copy (the file keeps its last save); so does the end of the run with the handle still open, and a copy a
killed run left is dropped when mcserv next starts. The copy reaches the disk itself (F_FULLFSYNC on macOS, where fsync
stops at the drive's cache) and so does its rename (written through on Windows, the folder flushed elsewhere). A
format cut short by the end of a run (the card moved into `.qilin-mc-format-*` and the empty one not yet in its place)
is undone when mcserv next starts, the card put back; a leftover stage is removed. The host's own clutter in a card's
folders (`.DS_Store`, `._*`, `Thumbs.db`, `desktop.ini`) and names the card can't hold are not the game's: GetDir
doesn't list them, the free space and GetEntSpace don't count them, a directory's seek to its end counts the entries
GetDir lists, and Delete of a folder holding only clutter removes it with the folder (anything else in it keeps it, -6). An IOP reboot keeps what was written (the copies are renamed).
Names the host can't store as they are (control characters, `\ / : * ? " < > |`, bytes that aren't UTF-8) are
answered -4 (no entry).

**mcxserv 0x80000420** (tbg1, PocketStation): init answers the versions (0x201); every other request answers -10
(no device).

**LGDEV 0x046D046D** (tbg2, liblgdev at 0x1c5d18; LGDEV.IRX read for the effect layouts): every request is one
0x240-byte record, [0] the result (bit 31 an error: 0x80000003 no device, 0x80000004 bad parameter). 0xC init
{EE hint word @0x5C} -> @4 0x010B2400 (the exact version liblgdev wants, else it halts); 1 enumerate {index @4} ->
descriptor @0x70 (0x18 bytes: +0 type 0x12 Driving Force, +8 flags 4, +0xC 1); 2 open {index @4} -> handle @8;
3 close; 4/5 get/set property {handle @8, property @0x58, value @0x5C} (the game sets 5=1, 2=0, and 4=1 on a 0x12
with flag bit 2); 6 read/ARead {handle @8, mode @0x60} -> position @0x70; 0xE ReadMulti {count @0x5C, handles
@8+4i} -> positions @0x70+0x18i; 7 download {handle @8, effect @0x70 (0x3C)} -> id @0x18; 0xD update; 8/9/0xA
start/stop/destroy {id @0x18}; 0xF/0x10 start/stop multi {count @0x5C, ids @0x18+4i}; 0x11 prepare for IOP reboot,
0x12 after one -> 0. Position: +2 steering s16, +0xE accelerator u16 (the game treats it as circle), +0x10 brake u16
(cross), +0x12 hat (0 up, clockwise to 7; 8 none), +0x14 buttons (0x12's: cross 0x10000, square 0x20000, circle
0x40000, triangle 0x80000, start 0x100000, select 0x200000, L1 0x400000, R1 0x800000, L2 0x1000000, R2 0x2000000,
L3 0x4000000, R3 0x8000000, 0x10000000/0x20000000 two more (the gear paddles), derived from the game's conversion
at 0x183e88 and its pad path at 0x1838f0). **Hot plug**: liblgdev's `lgDevEnumHint` reads and clears the EE word
init gave; `LgDev::vsync` writes 1 there when the host's wheel comes or goes, and the game (0x133180) closes and
enumerates again. Effects as the game makes them: 1 ramp, 3 sine (period @0x28), 0 constant, 7 condition (spring,
coefficients 0x80 or 0x28); `LgDev::force()` adds the playing ones up (conditions as the spring, the rest as a
constant force) for the host (docs/wheels.md). Effect types 8+ are fatal. Without a wheel every call answers "no
device" and the game plays with the pad.

## For the machine (part I)

```cpp
tokyobus::iop::Iop iop(config, {ee_ram, sif0_irq_latch, ee_cycles_now, user});
// SIF registers 0x1000F200-0x1000F260: iop.sif_reg_read / sif_reg_write
// syscalls: 0x77 sceSifSetDma -> iop.sif_set_dma(list, count); 0x76 sceSifDmaStat -> iop.sif_dma_stat(id) (always done);
//           0x78 sceSifSetDChain (and isce) -> iop.sif_set_dchain(); 0x79/0x7a SetReg/GetReg -> iop.sif_set_reg/get_reg
// often (and while every guest thread waits; next_due() says when anything is due): iop.poll()
// each frame: iop.pads().set_input(0, compose(...)); iop.vsync(); host rumble from iop.pads().rumble(0)
// the wheel (docs/wheels.md): iop.lgdev().set_input(wheel) and iop.lgdev().force() (tbg2), or
//           iop.pads().set_wheel(0, wheel, settings.wheel.pad) (tbg1, tbg2's pad mode)
```
`sif0_irq` must only latch the DMAC channel 5 interrupt (it can be called from inside a syscall); D5_CHCR should read
"running" after `sceSifSetDChain` (libkernel tests bit 0x100 at init). The IOP is not thread-safe: one guest thread
at a time, as the machine runs them.

## The host thread

What an answer needs of the host's disks runs on the IOP's host thread (`Config::host_thread`), not inside the call:
sceCdRead's and sceCdReadChain's sectors, fileio's cdrom0: reads (both protocols), LIBSTM's reads and scatter reads,
every mcserv call whole (the card's state is the host thread's: open, read, write, close's flush and rename,
GetInfo's free space), and tbg1's SSD bank loads (command 0x300 through `SoundIop::host_then`: the handle taken at the
call, the bank read and put in sound memory on the host thread, the handle in the answer). A handler hands the bytes over with `RpcCall::ee_write_host`/`iop_write_host` (a placeholder in
its place among the answer's writes) or the whole work with `host_then` (its EE writes in `HostTask::late_writes`, its
receive buffer filled by `after`). The answer keeps its time (the drive's `read_cycles`, or none) and its place in the
queue; `poll()` delivers it once its time has come and its work is done. So the EE sees the same answers in the same
order, at the same times while the host keeps up, and a slow host (a cold disc, a card on a busy drive) puts the
answer off in the guest's time instead of stopping the guest, its other threads and the clock thread's interrupts.
`next_due()` asks again in half a millisecond for such an answer. A reboot, the sound modules' end and `~Iop` wait for
the thread; a read that fails stops the game at delivery with the same message as before. The program's end, which
doesn't destroy the Iop (`_Exit`), waits for the work handed over so far (`wait_host_done`: 10 s at the exit, 2 s at
a fatal stop), so a save just made is written whole; a crash, which can take no lock, waits 2 s at most for the same
work by its count (`host/include/qilin/host/writes_under_way.hpp`). If the system won't start the thread, the work is done inside
the calls (as `TOKYOBUS_IOP_HOST_THREAD=0`).

Measured on Tokyo Bus Guide 2's Options save (run_smoke.ps1 -Mode Tbg2Card, TOKYOBUS_SPEED=2, a disc image copied
just before without the system's cache, 2026-12-24): LIBSTM's scatter reads (fn 0xd0) held the guest's thread 3.9 s
in all (69 calls, up to 228 ms each), mcserv 1.4 s (1039 GetInfo polls up to 37 ms, the save's write and close up to
110 and 131 ms), sceCdRead up to 13 ms; the clock thread waited for the IOP's lock up to 224 ms (2.1 s in all) and
the vertical blanks came up to 433 ms late. With the host thread the guest's longest RPC call was 3.9 ms (LIBSND2's
bank load start); the tables are in the wave's report.

Tokyo Bus Guide's title (run_smoke.ps1 -Mode Title, the same way, 2026-12-24): SSD's one bank load held the guest's
thread 41 ms, four vertical blanks late behind it; on the host thread its call takes 0.2 ms. The directory lookups
(sceCdSearchFile, loadfile's module paths, SSD's and LIBSTM's opens by name) cost at most 0.2 ms each the first time on
the same cold images (each directory is read once and kept), so they stay inside the call. A disc image's reads
take its lock 64 sectors at a time (`Disc::try_read`), and the sound modules' disc is locked only to open it, so a
lookup doesn't wait for the whole of another thread's long read.

## For the sound part (H)

`iop.register_module("SDRDRV", "sdr_driver", start)` for each module (name as the file, `iopmod` as its .iopmod
section, for LoadModuleBuffer); `start` calls `iop.add_server({id, buffer_size, handler, "sdrdrv"})`. A handler gets
an `RpcCall`: `send` (the bytes the EE sent), `recv` (to fill; the EE's receive size), `delay` (EE cycles until the
answer), `reply = false` to leave a call pending, `ee_write()` for EE memory written with the answer. IOP memory
(`iop.ram()`, `iop_ptr`) holds what the EE DMAs (sound data to heap blocks from `sceSifAllocIopHeap`).
`iop.add_reset_hook` runs at a reboot; `iop.cdvd().disc()` reads the disc for streaming.

For modules that run on their own (LIBSND2's and LIBPCM's 240/60 Hz work, SSD's status), `Iop` has:
- `ee_write_now(ee, bytes)` / `ee_write32_now` (the guest's context: at once), `ee_write_later(ee, bytes, cycles)`
  (in order with the replies), `after(cycles, action)` (a timed action on the IOP's poll);
- `send_command(cid, payload, opt, writes, delay)`: a SIF command to the EE (its handler runs at the DMAC channel 5
  interrupt), with EE writes landing just before it, as the IOP's DMA would;
- `watch_dma(begin, end, on_dma)` / `unwatch_dma(begin)`: called after `sif_set_dma` copied EE data into that IOP
  range (e.g. a command buffer the EE sends with `sceSifSetDma`), with the address and size;
- **from another thread** (the mixer's timers): `ee_write_async(ee, bytes)` queues an EE write that lands at the
  next `poll()`/`vsync()` in order; `iop_read_async`/`iop_write_async` read and write IOP memory under the lock
  `sif_set_dma` copies under. `sound_iop.cpp`'s `SoundIop` uses these three.

## Verified, and open

Verified by `iop_test` (MSVC /W4 /WX; Clang 19 via zig for x86-64 Linux and arm64 macOS, -Werror): the init and
RPC-init handshakes, bind/call/end round trips with send data through the server buffer, receive data and EE
writes, sceSifGetOtherData, a reboot with IOPRP213 (flags drop then return, modules gone, ROM servers back), module
loading by path, padman open/mode/pressure reports, cdvd search and read on a synthetic ISO (read answered later),
fileio open/seek/read/close and host0: refusal, the heap, the memory card (info, mkdir, create, write with head
bytes, seek, read, getdir with continuation, rename, chdir, relative paths, delete); LGDEV without and with a wheel
(init, hint on plug and unplug, enumerate, open, properties, read and read-multi positions, effects downloaded,
started, timed out, stopped, destroyed, and their force); tbg2's fileio 3000 (init, rom0:ROMVER, a disc file with
lseek/read/close, the 0x80000011 completion); cdvd 0x8000059C, 0x80000596, ReadChain into EE and IOP memory; the
sound hooks (DMA watch, async EE write landing at the next poll, async IOP memory, a later write, a command with
writes); the wheel as the DualShock 2 through padman.

Running games: tbg1 plays (docs/machine.md). tbg2 1.02 on a complete image boots through the IOPRP300 reboot, its
modules (LIBSD, the MOD* sound libraries, SDHD, LIBSTM, LIBPCM, LIBSND2, pad, mc, USBD, LGDEV) and the card check to
the menus and driving (docs/machine.md, "tbg2") with no IOP call left unanswered: its sound servers' protocols were
corrected on the way (LIBSTM's status records and scatter reads; docs/sound.md). tbg2's card (2026-12-23, headless,
`run_smoke.ps1 -Mode Tbg2Card`): Options > Save on an empty card lists five free slots, "Yes" on slot 1 writes
`BISLPM-65982/` (the save 62,544 bytes, `icon.sys` 964, `icon.ico` 33,112) and says the save is done; the list then
shows it (total points, courses) and asks before overwriting it. In the next run Options > Load lists it beside four
empty slots and loads it back to the mode select. Not exercised with tbg2: a save made at a course's end, and LGDEV
with a wheel connected. Open:
- Results whose meaning was inferred: mc "no card" -10, mkdir of an existing directory -4, mcserv 0x15 = slot count,
  padman 0x14, mcxserv's "no device", cdvd 0x80000596/0x8000059C, ROMVER's text, the LGDEV descriptor's flags and
  the paddle bits, the sign of LGDEV's forces (docs/wheels.md).
- Not implemented (fatal if used): cdvd streaming (N 9), raw-sector reads, GetToc, tbg2's fileio functions other
  than 0/1/2/4/0xFF and its async open, loadfile 1-5, 7-0xA, the IOP heap's 3-9, mcserv 0x35, LGDEV effect types 8+.
- `iop_test` once crashed in build-a (2026-12-09 21:24): its `tokyobus_iop.lib` was from 21:04 and its test object
  from 21:16, built against a newer `iop.hpp` (a different `Iop` layout) while this part was being edited. A full
  rebuild of the current sources passes; nothing in the code was at fault.
