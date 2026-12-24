# Sound (part H): the SPU2 and the IOP sound modules

Status: bring-up, 2026-12-10. The SPU2 (with libsd's reverb presets), tbg1's sound driver (SSD), tbg2's LIBSND2 (with a native SQ sequencer and HD/BD synth), LIBPCM and LIBSTM, and the host mixer thread are built natively and tested on synthetic data. tbg2's formats were then checked against a complete disc (SLPM-65982 1.02): its 33 banks' HD/BD/SQ chunks and the LIBSTM protocol were corrected from the files and the modules' code (see "tbg2's banks" and "Unverified" below), and tbg2 plays its menu music and sounds.

## Which sound modules each game loads (from the boot ELFs)

| Game | Loads (`cdrom0:\MODULES\...`) | RPC servers |
|---|---|---|
| tbg1 | `IOPRP213.IMG`, SIO2MAN, PADMAN, MCMAN, MCSERV, MCXMAN, MCXSERV, **LIBSD**, **SSD** | SSD `0x00022348` |
| tbg2 | **LIBSD, MODMIDI, MODMSIN, MODSEIN, MODSESQ, MODHSYN, SDHD, LIBSTM, LIBPCM, LIBSND2** (+ pad, mc, lgdev, usb) | LIBSND2 `0x00090004`, LIBSTM `0x00020005`, LIBPCM `0x00030002` |

Neither game loads SDRDRV (no `sceSdRemote`), CDVDSTM or LIBSND, though the files are on the disc. tbg1 also has MOD*.IRX files on its disc but never loads them. SDHD and the MOD* modules only export functions: none of them registers an RPC server. They matter only as the code LIBSND2 calls.

## The SPU2 (`tokyobus/src/spu2.*`)

- It has 2 cores with 24 voices each and 2 MiB of sound memory, and outputs 48 kHz stereo s16.
- The native modules drive it with **libsd's vocabulary and id encoding**:
  - voice parameter `(p<<8)|(voice<<1)|core`;
  - core parameter `(p<<8)|0x80|core`;
  - switch `(s<<8)|core`;
  - address ids;
  - `sceSdSetCoreAttr` `(attr<<1)|core`.
  
  The ids were checked against SSD's calls; for example, `0x1500` is KON, `0x2040` is SSA, `0x0f80` is the core's data-input volume and `0x0801` is MMIX.
- **ADPCM:** each 16-byte block holds 28 samples. Filters are (0,0), (60,0), (115,−52), (98,−55) and (122,−60), with the result `>>6` and rounded. Shift values above 12 are treated as 9. Flags: bit 0 = end (sets ENDX), bit 1 = repeat (jump to LSA, otherwise the voice stops), bit 2 = loop start (sets LSA unless LSAX was written since key-on).
- **Pitch:** a 12-bit-fraction counter stepped by PITCH, scaled under PMON by the previous voice's output (`step·(out + 0x8000) >> 15`, kept to 16 bits), then capped at `0x4000` (four samples an output).
- **Interpolation:** 4-point, through a 512-entry table: `out = (g[255-p]*s[-3] + g[511-p]*s[-2] + g[256+p]*s[-1] + g[p]*s[0]) >> 15`, p = the pitch counter's 12-bit fraction >> 4. The table is **computed, not copied**: a Gaussian with σ = 0.5 sample, normalised so each phase's four weights sum to `0x7fff`. It follows the hardware's tap layout and shape (a Gaussian low-pass that dulls the top octave a little, as the console does), but is not bit-exact with the console's ROM table: kept on purpose (no table copied from anywhere), and the difference is far below hearing (open only for bit-exact comparison).
- **ADSR:** rates `shift = r>>2` and `step = 7−(r&3)` (increase) or `−8+(r&3)` (decrease), scaled `<<(11−shift)` or slowed down by `1<<(shift−11)` cycles. Exponential increase above `0x6000` is 4× slower; exponential decrease scales the step by the level. Decay runs at rate `DR*4` down to `(SL+1)<<11`, then sustain, then release at `RR*4`. Volume sweeps use the same stepper.
- **Noise:** the public LFSR description, one generator a core, stepped once a sample by that core's own `NOISE_CLK` attribute (sceSdSetCoreAttr is per core; `sound_test`'s "noise" checks the rate and that the cores are apart).
- **Mixing:** voices go into dry and wet buses (VMIX*), each **saturated to 16 bits per core** before anything else is added (the hardware's voice mix is 16 bits; the port had carried the sums at full width into the core's mix). The core's data input (AutoDMA PCM, scaled by BVOL) and external input (AVOL) are added, gated by MMIX. MMIX in nibbles: bits 11-8 = the voices, 7-4 = the data input, 3-0 = the external input (core 0 has none: its low nibble is ignored); within each nibble, from the top, dry left, dry right, effect left, effect right (as the public SPU2 register descriptions and libsd's own init values have it). The port had the voices' and the external input's nibbles the other way round (with MMIX 0x0fff nothing showed; SSD's 0xfffc took the voices off the effect instead of the external input). The sum is saturated, reverb added, then MVOL. **Core 0's output is core 1's external input**, and core 1 drives the DAC.
- **Reverb:** the public PS1/PS2 algorithm (same-side and diff reflections, 4 combs, 2 all-passes), run at 24 kHz over ESA..EEA, between two 39-tap half-band low-pass filters as on the hardware: the 48 kHz input filtered and worked on every other sample, the outputs zero-stuffed back to 48 kHz and filtered again (gain 2). The filter is computed (a windowed sinc, Blackman window), not copied from any table.
  - **Presets** (`sceSdSetEffectAttr` modes 0-9: off, room, studio A/B/C, hall, space, echo, delay, pipe) are libsd's *data*, so they are not in the source: `SoundSystem::set_effect` reads them at run time from the disc's own `\MODULES\LIBSD.IRX` the first time a mode other than 0 is asked for (`find_effect_presets` finds the table by its structure: ten u32 work-area sizes in 8-byte units, then ten 0x44-byte records {u32 flags, 32 registers}, records 1-9 ending in vLIN = vRIN = 0x8000). Found in both games' LIBSD.IRX (tbg1 libsd 1.4 at file offset 0x3fe0, tbg2 libsd 3.3 at 0x4e90); a disc without it stops loudly.
  - What `set_effect_attr` does is libsd 3.3's `sceSdSetEffectAttr` (read from tbg2's LIBSD.IRX, 0xcb0..0xf60): the mode is `mode & 0xff` (past 9: fatal); the work area becomes `ESA = EEA - (size*8 - 1)` (EEA as set with `sceSdSetAddr`, a 128 KiB boundary's last byte); offsets go into the registers ×4 (libsd's 8-byte units as 16-bit words); for ECHO (7) and DELAY (8), with d = delay + 1 (delay 0-127): `mLSAME = (d<<6) - dAPF1`, `mRSAME = (d<<5) - dAPF2`, `dLSAME = dRSAME + (d<<5)`, `mLCOMB1 = mRCOMB1 + (d<<5)`, `mLAPF1 = mLAPF2 + (d<<5)`, `mRAPF1 = mRAPF2 + (d<<5)`, `vWALL = feedback × 258`; mode bit `0x100` clears the work area; depth L/R go to EVOL. The effect is heard only with the core's EFFECT_ENABLE attribute set and voices sent by VMIXEL/VMIXER (both register paths implemented).
  - tbg1 sets only mode 0 (SSD.IRX `0xb20`, at init: mode 0 with the area cleared, depth 0, EFFECT_ENABLE off; SSD makes no other effect call and writes no EVOL, so tbg1 has no reverb on a console either). tbg2's LIBSND2 starts each core with hall (`0x105`, depth 0xfff, area cleared), then its own "mode 0" (depth 0), and the game's effect command (op 13) chooses the mode later: hall, depth 0x30 left and 0 right (LIBSND2's details below).
- **IRQ:** a callback fires when a voice fetches the block at IRQA.
- **The `sceSdInit` state** (read from libsd 3.3's init in tbg2's LIBSD.IRX, `0x1694..0x1870`; tbg1's libsd 1.4 writes the same values): the games rely on it but never set it:
  - VMIXL, VMIXR, VMIXEL and VMIXER on for all voices;
  - MMIX `0xff0` on core 0 and `0xffc` on core 1: core 0's output reaches core 1 dry only (the port had `0x0fff` on both, feeding core 0's mix, its reverb with it, into core 1's reverb again);
  - AVOL `0x7fff` on core 1, 0 on core 0; MVOL, EVOL and BVOL 0;
  - ADSR1 `0x000f` and ADSR2 `0x1fc0` (hold at full; assumed, not read).

## tbg1: SSD.IRX (`tokyobus/src/sound_ssd.*`)

This is a game-specific driver, "SSD" (`ssd.c`, `vag.c`, `bstream.c`, `vstream.c`, `file.c`, `core.c`, `mem.c`), built on Mar 26 2001. It runs one RPC server, `0x22348`; the command is the RPC function number, the arguments are in the send buffer, and results come back in word 0 of the receive buffer. EE wrappers are at `0x13d4d0..0x13dec0` (send buffer `0x3a2340` or `0x3a2360`, receive buffer `0x3a2350`).

At start-up the module does the following:
- calls sceSdInit;
- sets every voice to VOL `0x3fff`, PITCH `0x1000`, SSA `0x5010` (a silent looping block);
- keys every voice off and sets PMON to 0;
- turns effects off with EEA `0x1fffff`/`0x1dffff`;
- sets MVOL `0x3fff` and core 1 MMIX `0xfffc`;
- sets the sound-memory heap to `0x5050` + `0x1bfffe`;
- starts a 4167 µs hard timer (240 Hz) for fades and voice streams.

| fn | Used | Send buffer | Action |
|---|---|---|---|
| `0x1` | yes | h0 mode | 1 = stereo (default), 0 = mono: voice volumes become max(L,R) and the BGM channels are averaged |
| `0x10` / `0x20` | 0x20 | w0 = core \| mask<<1 | KON / KOFF |
| `0x30` | yes | h0 = core\|voice<<1, h2 = pitch | set the voice's pitch |
| `0x40`, `0x50` | no | | pitch scaled or adjusted (fatal) |
| `0x60` | yes | h0 core, h1 voice, h2 L, h3 R | set voice volume (mono rule applies) |
| `0x70` | no | h0 core, h1 voice | returns the voice's ENDX bit |
| `0x80` | yes | w0 = core\|voice<<1, w1 = ticks, w2 = L \| R<<16 | linear volume fade over w1 + 1 ticks of 240 Hz, starting from the current VOLX; at most 48 fades |
| `0x300` | yes | w0 = −1 (by name) or LBA, w1 = size, name at +8 | load a .VAC bank into sound memory; returns the handle |
| `0x700` | **203 call sites** | w0 = core<<16 \| voice<<1, w1 = bank, w2 = entry | play bank entry: PITCH, SSA, KON |
| `0x1000` / `0x10000` | yes | | block-stream / voice-stream system init |
| `0x2000` | yes | w0 core, w1 autoplay, w2 = −1 (name) or LBA, w3 size, name at +0x10 | open BGM (state 3 = playing); returns the handle |
| `0x3000`/`0x4000`/`0x5000`/`0x7000`/`0x8000`/`0x9000` | 4000, 5000, 8000 | w0 handle (+ args) | play / close / stop / loop flag / volume L,R (BVOL) / status |
| `0x20000` | yes | h0 core, h1 voice, h2 autoplay, w2 = −1 or LBA, w3 size, name at +0x10 | open a VAG voice stream (states: 1 ready, 2 loading with autoplay, 4 starting, 5 playing, 0 stopped, −1 error) |
| `0x30000`…`0x90000` | 40000, 50000, 70000, 80000, 90000 | w0 handle (+ args) | play / close / stop / seek (not done) / loop / volume / status |
| | | | status of handle 0 (tbg1 asks it with no stream open, 0x12dc20): 0. SSD reads the word at handle + 4 unchecked (SSD.IRX 0x45e0), IOP kernel memory for 0; the game only tests for 2 and 5. Any other unknown handle stops the game. |
| `0x200`, `0x400`–`0x600`, `0x800`–`0xc00`, `0x6000`, `0x60000`, `0x7000000`, `0x8000000` | no | | other loaders, voice helpers, memory queries: these stop the game loudly with "not implemented" |

### Data formats

- **`.VAC`** (e.g. `SOUND/SYSTEMSE.VAC`: 63 entries):
  - Header: `"VACp"`, then u32 header length (counted from +0x10), u32 data bytes, u32 count.
  - Then count × 0x50-byte records, each a VAGp header (big-endian size at +0x0c, big-endian rate at +0x10, name at +0x20) followed by a u32 data offset at +0x40.
  - Data starts at `0x10 + header length` (SSD seeks forward from +0x10 after reading 16 bytes).
  - Pitch = `rate·4096/48000`; SE banks are at 22050 Hz.
  - The words at +0x44..+0x4c (`00405766`, `00410700`, `00008000`) are not used by SSD.
- **`.VAG`:** a standard 0x30-byte `VAGp` header, then ADPCM. Jingles and guide voices are at 44100 Hz.
  - Checked by decoding with an independent Python decoder in the scratchpad: `JIN01` is 4.34 s, peak 26694, no clipping, RMS 3200, spectral centroid 3.1 kHz; `GUID/01` is 21.0 s, peak 30853, no clipping.
- **`SOUND/BGM/*.INF`:** headerless 16-bit little-endian PCM at **48 kHz, stereo, in 512-byte blocks: 256 left samples then 256 right**. This is the SPU2 AutoDMA layout, and SSD averages the blocks pairwise in mono mode.
  - SSD reads 128 KiB halves into a 256 KiB IOP buffer and loops the file by default.
  - Checked in BGM03: the channels correlate at 0.82 and the peak is 29688. Read as LRLR samples instead, the data is much rougher.
  - BGM03 (20 MB) lasts 105 s.

### Native design

- VAC banks are uploaded through the same first-fit sound-memory heap.
- BGM is read ahead by a worker thread (1 s) and fed into the core's data input FIFO, scaled by BVOL.
- A voice stream ends at the VAG's first block with the end flag: the padding block VAG files carry after it (`00 07 77 77 ...`, a constant 0x7000 if played) is never copied into the ring (it was heard as a 0.6 ms pulse at the end of guide voices and jingles).
- A voice stream reads the whole VAG on the worker, then copies it into a 2 × 8 KiB ring in sound memory with its loop flags rewritten. The voice loops over the ring, and the 240 Hz tick refills the half the voice has left. The structure matches SSD's vstream; SSD's exact buffer sizes are not reproduced.

## tbg2: LIBSND2 / LIBSTM / LIBPCM

Analysed from the modules' code (all -O0 builds) and the EE's calls; built natively in `sound_snd2.*`, `synth_hd.*`, `synth_sq.*`, `sound_pcm.*`, `sound_stm.*`. The protocol facts first, then the native design, then what is unverified.

**LIBSND2 (`0x90004`)**
- There is one RPC call, `0x9010` init, with a 0x100-byte struct:
  - per-core reserved-voice masks;
  - the EE address of a 0x140-byte status block;
  - heap and effect parameters.
- Init returns the IOP address of a 0x400-byte command buffer. The EE then sends packed command words by SIF DMA: word 0 = serial, word count at +0x3ec. It sends only after the status serial (+0x104) matches.
- A 240 Hz thread runs the commands and DMAs the status back:
  - +0: 48 × {s16 handle, s8 state};
  - +0xc0: 16 port faders;
  - +0x100: load state;
  - +0x104: serial;
  - +0x108: load result.
- Opcodes (bits 31..28):

  | Op | Action |
  |---|---|
  | 2 | load bank from CD by LSN (into slot) |
  | 4 | unload |
  | 5 | attach bank to port |
  | 6 | play SE (port, SE number, volume, pan; EE-chosen 10-bit handle) |
  | 7 | stop handle with fade |
  | 8 | handle volume |
  | 10 | pitch |
  | 13 | effect mode, depth, delay, feedback per core |
  | 15 | stop group / port fade / output mode |

- Bank files are chunked: `SAF ` (SE table: type 0 SQ sequence via MODSESQ/MODHSYN, 4 HD/BD SE via SDHD, 5 PCM stream via LIBPCM), `HD  `, `BD  `, `SQ  `, `STRM`, `END `. **BGM and announcements are bank entries**, so a native LIBSND2 needs the SQ sequencer and the HD/BD synth (MODHSYN).

**LIBSTM (`0x20005`, `fn & ~0xf`)**
- 0x10 status area, 0x20 alloc, 0x30 close, 0x40/0x50 open by name/LSN, 0x60 seek, 0x70 queued read to EE memory, 0x80 position, 0xa0 abort, 0xd0 scatter read, 0xe0 parameter, 0xf0 flag, 0x100 seek+read.
- Read from LIBSTM.IRX (its RPC switch at 0x3fe8, the status writer 0x6040/0x5e94) and the EE library (0x1bb8a8..0x1bd300):
  - fn 0x10's EE area: the module's own 64 bytes, then a 64-byte record per stream slot at +0x40 + slot·64: {+0 handle, +4 file size, +8 bytes moved, +0xc buffer state, +0x10 stream state, +0x14 the last request's number (| 1 while it is worked on), +0x18 bytes available}. The EE waits for a request by comparing +0x14 with its number (EE `0x1bcb60`).
  - 0x70/0x100 read {handle, EE buffer, size, two 128-byte EE fix-up buffers, number[, offset, whence]} answers {bytes, fix-up count, fix-ups {source, offset, bytes, destination}}: the module moves the 64-byte-aligned middle itself and the unaligned head/tail through the fix-up buffers.
  - 0xd0 scatter read {handle, number, count, 0, then 16-byte entries from +0x10 {EE buffer, size, file offset or 0xffffffff (go on)}} answers 64 zero bytes.
- The game uses fn 0x20 as an IOP heap allocator (EE `0x1bbb90`).

**LIBPCM (`0x30002`)**
- 0x10 init (core, first voice, SPU address, counts), 0x20/0x30 open by name/LSN, 0x50 play with fade, 0x60 fade+pause, 0x70 stop, 0x90 close, 0xa0 volume, 0xb0 pan, 0xc0 L/R volume, 0xd0 output mode.
- It writes a 64-byte status per stream to EE `0x1E51E00` + slot·0x40.
- `PCM ` streams have a 0x800-byte header (rate +0xc, channels +0x10, loop +0x14, blocks +0x18, last-block bytes +0x1c, loop start +0x20, loop end +0x28), then ADPCM interleaved 0x800 bytes per channel.
- Voices use ADSR1 `0x170f` and ADSR2 `0x1fc6`.

**`SOUND.FPD`**
- Header: `"PACK"`, u16 count, u16 0x800, u32 header sectors. Then entries of {u32 sector offset, u32 bytes} from +0x10.
- An entry's LSN = FPD LSN + header sectors + offset.

### tbg2's banks (SOUND.FPD of SLPM-65982 1.02)

- 806 entries: 773 `PCM ` streams and 33 banks (entries 0xf7-0x111 and 0x19a-0x19f). The banks hold `SAF `, `HD  `, `BD  `, `SQ  ` (27 of them) and `END ` chunks; none has a `STRM` chunk, and the SAF entries are of types 0 (sequence) and 4 (HD/BD SE) only.
- **HD** (`synth_hd.hpp` has the whole layout): the Head chunk is {magic, type, size, u32 HD size (+0xc), u32 BD size (+0x10), then the Prog, Sset, Smpl and Vagi chunk offsets (+0x14..+0x20), seven more words all 0xffffffff}. The first reading had these 4 bytes too far on and stopped at "no Smpl chunk at 0x50". VAG info records are 8 bytes {offset, u16 rate, u8 attribute (bit 0 loop), 0xff}; samples 42 bytes (base note +11, pan +13 with 64 centre, volume +16, ADSR1/2 +18/+20); programs {u32 split offset 0x24, splits, split size 20, volume, pan, transpose, detune}; splits 20 bytes (sample set, note low +2, high +4, volume +16, pan +17, transpose +18, detune +19). Every bank's HD size and BD size match the chunks (fatal otherwise).
- **SQ** (`synth_sq.hpp`): Sequ {SQ size, -1, Midi chunk offset (at the chunk's +0x14, from the file's start), -1, -1}; Midi blocks {u32 data offset 6, u16 division 480}. MODMIDI's space savers: a note-off has one data byte; an event whose last data byte has bit 7 set has no delta time after it. Loops are NRPNs (MODMIDI `0x7c4`): 99 = 0 with data entry 6 = id marks a loop start; 99 = 1, 6 = id, 38 = count jumps back (count 0 for ever); 99 = 0x7f/98 = 0x7f resets; 99 = 0x10-0x12 (markers) are fatal when used. All 27 sequences parse to their end-of-track event exactly at the chunk's end.
- **SAF** entries as read from LIBSND2 (`0xa410` calls MODHSYN's note-on with port, id, SAF[1], SAF[2], SAF[4]·vol/127 and the instance's fields): byte 3 is the note range's width, which the driver does not use.

### LIBSND2 details read from the module (beyond the table above)

- Command words are walked by a handler table at module `0xcf50`; each handler consumes its words. Fields:
  op 2 `slot = w>>23 & 31, toggle = w>>22 & 1, LSN = w & 0x3fffff`, w1 the IOP temp buffer, w2 0; op 5 `port = w>>24 & 15, slot = w>>19 & 31, group base = w>>11 & 0xff, detach = w>>10 & 1`; op 6 `port = w>>24 & 15, SE = w>>15 & 0x1ff, vol = w>>8 & 0x7f, pan = w & 0xff`, handle = w1>>21 & 0x3ff; op 7 `handle = w>>14 & 0x3ff, fade = (w & 0x1ff)*4` ticks; op 8 `handle = w>>16 & 0x3ff, fade = (w>>7 & 0x1ff)*4, vol = w & 0x7f`; op 9 `handle = w>>18 & 0x3ff, fade = w>>8 & 0x1ff, pan = w & 0xff`; op 10 `handle = w>>14 & 0x3ff, value = w & 0x3fff (signed), bit 27 = cents`; op 13 `mode = w>>24 & 15, core = w>>9 & 1, delay = w>>17 & 0x3f, feedback = w>>10 & 0x3f`, w1 = depthL<<16 | depthR; op 15 `sub = w>>23 & 31`: 0 stop group `w & 0xff` (0xff all), 1 fader `w>>16 & 15` (the SAF entries' byte 9, not a port) fade `(w>>7 & 0x1ff)*4` vol `w & 0x7f`, 2 output mode `w & 15`.
- SE start (module `0x9580`): the SAF entry is 12 bytes at `SAF data + 0x10 + SE*12`; byte 0 type (0, 4, 5; others are not played), byte 1 program/sequence/stream, byte 2 note, byte 4 volume (×command volume/127 is SDHD's velocity for type 4, and nothing else: sequences and streams don't read it), byte 5 group (+ the port's group base), byte 8 a volume, byte 9 the fader (`0x5a14 + 16·byte 9`).
- **An instance's level** (read 2026-12-24, `0x9580`, the tick `0x9f68..0xa0b4`, the ramps `0x71f4`/`0x7340`/`0x72e8`, 16.16 with the whole part read): fader[byte 9] × volume (op 8, instance +0x1c, `0x9384`) × fade (op 7, +0x2c, `0x8fa8`; with no time the sound is stopped at once) × byte 8 / 127³, the two ramps at 127 at the start. The tick steps both ramps, stops a sounding instance whose fade is at 0 (`0xa304`, `0xa634`, `0xaa0c`) and, when the level changed (instance byte 2), hands it on: a sequence through `0x4898` → MODMIDI export 17 (`0x2064`, channel 0xff: the export table's entry 0 is the module's start at address 0, so 17 is `0x2064`, not `0x2154`), which sets the port's **context master** (+0x32, 0x80 unity; each channel's own master +0x4c stays at the attach's 0x80, LIBSND2 never sets it) to min(level×128/127, 128) and sends every channel's CC 7 again; MODMIDI sends each CC 7, the song's and these, as min(field × channel master × master >> 14, 127) (`0x1218`; the field +0x3c is the song's CC 7, 0x7f from the reset at a sequence's start, `0x1c90`), and passes CC 11 and the others as they are. Read 2026-12-24 (wave 14): the port had taken export 17 for `0x2154`, the field itself, so the level replaced the song's CC 7 and the song's next CC 7 replaced the level: 206 of tbg2's 233 sequence channels set CC 7 (50-127, mostly 100-127) before their first note, so they played with the music fader (41) ignored, about 10 dB too loud. (LIBSND2's sequence start, `0x4958`: export 17, then 14 (`0x1d50`, the song attached, reset), 16 (`0x1efc`, to tick 0) and 15 (`0x1bb4`, play). At the very first export 17 a channel's field still holds the port's previous song's value; the port uses 0x7f, as after every reset, which is what the 27 channels without a CC 7 of their own get at the first change of the level); an HD note through `0x4098` (below); a stream through LIBPCM export 10 as level·0x10000/127. Op 8 at 0 does not stop anything. The port had one volume for op 7 and op 8 (an op 8 during a fade-out cancelled the stop), the port's fader instead of byte 9's (tbg2's effects are fader 1, faded to 88 at the start, its music fader 2: the effects on port 0 followed fader 0), and byte 4 × op 6's volume as a factor on sequences and streams: all 27 of tbg2's music sequence entries have byte 4 at 0, so **its sequenced music was silent** from the first version (every music key-on had volume 0; a drive's 90-110 s, the music under faded-out loops, measured −54 dBFS, now −13).
- Bank loading (module `0x5c08..0x6800`): a 16-byte header {tag, u32 bytes, 2 words} then exactly that many bytes, until `END `; SAF/HD/SQ are kept in IOP memory, BD goes to sound memory (64-byte aligned, through the temp buffer), STRM's 64-byte entries from +0x10 have word 0 relocated by the chunk's address. Errors: -0x1e9 read, -0x1ea no memory.
- The effect at init (module `0x2954`): EEA per core, `sceSdSetEffectAttr(core, {mode 0x105, depth 0xfff/0xfff})`, MVOL 0x3fff, then the driver's own effect state to mode 0 (a 100-tick depth fade machine at `0x38f8`; natively the change is immediate).

### Native design (tbg2)

- **LIBSND2** (`Snd2Server`): init takes every voice **outside** the two masks as its own (the masks reserve voices for others: tbg2's are 0 and 0xf, core 1's voices 0-3, where LIBPCM's streams start), sets VMIXEL/VMIXER to `~mask` as the module does. Read from the modules (2026-12-23): LIBSND2 (`0x14d0`) counts the masks' set bits and gives MODHSYN's init 48 minus that many voices; MODHSYN's export 8 moves the masks' voices from its free list to a reserved list, and its allocator (`0x6cac`) takes only from the free list. Read the other way round, the module had four voices: half of tbg2's music and sound effect key ons cut a note still sounding, and LIBPCM's streams keyed on over its notes; with the masks as reserved, a boot-to-driving run keys on 3078 notes and none over a voice above half level (2026-12-23), the effect start above, the sound-memory heap (`base = +0x18, size = +0x10 + +0x14 - +0x18` if `+0x1c > 0`, else `+0x10`, `+0x14`) and allocates the 0x400-byte command buffer on the IOP heap (its address is the answer). A 240 Hz timer (200 samples of the mixer's time) takes the buffer when +0x3ec is non-zero (copies it, clears the count, sets the status serial), runs the commands, port fades, instance fades, the sequencers, frees voices that have ended, ends instances with nothing left sounding, and writes the status block to the EE when it changed. Bank loads run on the stream worker; the status's load word is busy until the bank is in. Voices (MODHSYN `0x6cac`, key-on `0x4268`): the HD sample's SPU attribute (its byte +41) decides: bit 4 core 0, bit 5 core 1, neither (or both) the core with more free voices, core 0 on a tie; there, the voice freed longest ago (its free list is first in, first out). With none free, MODHSYN's steals (read 2026-12-23): `0x6d50` over the playing voices of the allowed cores (both for a sample of either), core 1's first and each core's oldest first, takes the lowest state (released before held by the sustain pedal before held; the state bits are +0x10 & 0x300, set by the note-off at `0x5de4`), then the lowest priority not above the new note's (the sample's +15 and the port's base), then the lowest envelope (+0x12, ENVX as last read); it keys that voice off. Else `0x6f54` takes a voice still waiting for its key-on, the lowest priority not above the new note's; else the note is dropped. The tick (`0x393c`) keys a waiting voice on only once its ENVX is under 1000, so a stolen voice first releases. (The port took the oldest voice, a held note before a released one, and keyed the new note on over it at once.) The port's priority is the sample's alone: LIBSND2's port base is not read. Bits 0-3 are the voice's VMIXL, VMIXR, VMIXEL and VMIXER, set at each key-on. tbg2's 771 sample records (33 banks): 253 are `0x03` (dry only), 362 `0x0f` (dry and effect), 19 `0x0c` (effect only), 136 `0x23` (dry, core 1), 1 `0x1f`. The init's `~mask` sends had sent every note to the reverb.
- **Effect** (LIBSND2 op 13 at `0x8d4` → its effect state `0x38f8`, stepped each tick by `0x192c`, applied through MODHSYN's export 9): the mode is libsd's own (MODHSYN's mode table is 0-10 to themselves, 11-15 off); a new mode, delay or feedback fades the depth out over 100 ticks, waits 4 ticks at 0, sets the effect with the work area cleared (EFFECT_ENABLE on for any mode but 0) and fades back in over 100 ticks; a depth alone moves over 10 ticks; EVOL = depth × the fade / 256. At start the state is mode 0, set at the first tick. tbg2 sends one op 13 per core at boot: mode 5 (hall), delay 0, feedback 30, depth 0x0030 left and 0 right, so its reverb is on but at EVOL 0x30 (−57 dB below full scale) on the left only: on a console the menu music is in effect dry. The port had taken the mode as 1-based (hall played as studio C, mode 0 left the effect running) and set it at once.
- **HD/BD synth** (`HdBank`, `synth_hd.hpp`): parses the Vers/Head/Vagi/Smpl/Sset/Prog chunks; a note-on starts one voice per (split covering the note) × (sample of its set covering the velocity), as MODHSYN's note-on (`0x66ec`; voice set up at `0x3d2c`, registers at `0x4100`, `0x4598`, `0x47f0`) does:
  - `PITCH = rate·4096/48000 · 2^(semitones/12)`, semitones = note + transposes − base note + detunes/128: the detunes are in sceSdNote2Pitch's fine unit, 1/128 semitone (they were taken as cents). A bend (−8192..8191) adds bend × the split's range (+6 for a bend down, +8 up) >> 13 in the same unit (`0x479c`): tbg2's splits have 0x100 (2 semitones) both ways, 12 have 0 down and 0xc00 up (the port bent every split 2 semitones each way).
  - level `prog·split·sample volume × curve(velocity) >> 14` (+0x16), the curve by the sample set's byte 0 (`0x91a4`, table at `0xbb78`): 0 linear, 2 v²/127 (at least 1), 1, 3, 4, 5 the reversed and mirrored forms, 6-9 as 0-3; tbg2's sets are 641 linear and 128 squared (the port squared every velocity). Then × channel volume × expression >> 14, each `v·128/127` (`0x49ac`); a fresh channel is at 128 (`0x770`; the port had 100 of 127, and 27 of tbg2's sequences start a channel without setting it).
  - pan: the program's, split's and sample's summed about 128 and clamped to 0..127 (`0x4ba0`), the channel's pan (CC 10 − 64, at least −63) added, a linear law of 63 steps a side with 128 the full gain (`0x4c84`); CC 10 re-pans the channel's sounding voices (the port moved only notes started after it).
  - a sample's group (+14; tbg2: 62 samples in groups 1, 2 and 4) cuts the channel's voices of that group: ADSR2 `0xc021` (an instant release), key off, freed (`0x70b4`).
  - ADSR1/2 from the sample; start address `BD + VAG offset` (the VAG's own loop flags loop it). The key-follow pairs (ADSR, pitch, amplitude, pan) and velocity cross-fades are not applied: all of tbg2's 33 banks have them neutral (every amount 0, no cross-fade bit).
- **SQ player** (`SqPlayer`, `synth_sq.hpp`): Vers/…/Midi chunks, one MIDI track per sequence with running status; note on/off, program, controllers 7/10/11/120/123, pitch bend (±2 semitones), tempo meta, end meta; the NRPN loops above (8 open at once; fatal past that or for an end without its start). Advanced by 1/240 s per tick; notes go to the HD synth of the same bank.
- **LIBPCM** (`PcmServer`): 60 Hz timer; per stream a voice per channel (from init's first voice, two per stream) looping over a 4 × 0x800-byte ring at init's SPU address + (slot·2 + channel)·0x2000, refilled from blocks the worker reads ahead (32), the loop flags rewritten (ring start = loop start, ring end = end + repeat, data end = end); the stream's loop (loop flag, loop start/end blocks) is followed when reading; pause = pitch 0; volume/pan/L-R/fade ramps in ticks; 64-byte status per stream to EE.
  - **The volume law** (module `0x4e40..0x56f0`, read 2026-12-23), in 16.16: the level = volume × fade. A stream of separate channels (header +0x2c = 0: all 773 of tbg2's, all mono) has each channel at the pan gain (`0x48cc`: 0x3fff on the near side and at 64; left (127 − p) × 0x3fff / 63 above 64, right p × 0x3fff / 64 below) × the level **twice** (half volume is a quarter) × its own volume (fn 0xc0's first for channel 0, on both sides; the second, 0 at the start, for channel 1), each side `& 0x7fff`; the pan is signed, so one below 0 gives a negative gain: the voice's inverted phase. In mono (fn 0xd0 0; 1 is stereo and the module's start: the port had them the other way round) the pan is 64. A stereo picture (+0x2c set: none in the game) has its odd channel on the left alone and its even one on the right at the centre's gain, or both at half in mono, × channel 0's volume. The port had a linear level, a pan clamped to 0..127 and the two fn 0xc0 volumes as a left and a right. A full-volume stream is at 0x3fff on both sides either way (the drive's announcement at 53.5 s is).
- **LIBSTM** (`StmServer`): disc reads straight into EE memory with the call's answer (no IOP ring, nothing pending; read on part G's host thread through `SoundIop::ee_write_read`, never under the sound lock), so a read's answer has no fix-ups and its record (+0x14 = the request's number, +8 bytes moved) lands with the answer, after the data; scatter reads seek where an entry gives an offset; handles `(sequence << 4) | slot` over 16 slots; fn 0x20/0x30 serve the game's use as an IOP heap. The first version wrote the records at the wrong place, misread 0xd0 and never wrote +0x14: the game spun in its wait (227 million SignalSema/WaitSema calls from EE `0x1bcd98`).

- **MODHSYN's ports as LIBSND2 sets them** (read 2026-12-23): its context (`0xe2b0`) has eight ports, two buffers each (the message stream at `0x10e0c + n·0x408`, the port's data at `0xe34c + n·0x558`). MODSEIN's four outputs feed ports 0-3, MODMIDI's ports 4-7, and attaching a bank to LIBSND2 port n (`0x3098`, n < 4) loads it into MODHSYN ports n and n + 4. MODHSYN's init (`0x50`) gives every port priority base 0, 48 voices at most and volume 0x100; LIBSND2 then puts ports 0-3 in SE mode (data byte 2 = 1) with priority base 0x20, which the bank's attach sets back to 0 before any note can play, and sets every port's volume (export 10, `0x2878`) to **0x148**: notes are 1.28 × the level they had in the port (applied before the pan and the 0x3fff limit). Its loop before (`0x2824`, 0x100) passes MODMIDI's context to the same export, so it writes into MODMIDI's port data, not a synth port's. The 48-voice limit never binds (the module has 44). Export 19 gets LIBSND2's voice count less 8 (tbg2: 36): SE-mode notes (MODHSYN's SE note-on `0x7a74`, voice byte +0x57 = 1) hold at most that many voices; at the cap a new SE note takes one of the SE voices (`0x8618`: released before held, priority, envelope) even with others free, or is dropped; under it, with none free, it takes a music voice (`0x8840`), then a waiting one of either (`0x889c`). A music note's steals (`0x6d50`, `0x6f54`) skip the SE voices: the port let a music note take a sound effect's voice.

### Unverified (tbg2)

- **An HD note SE's volume** (read 2026-12-23): LIBSND2 (`0x3dec`) sends the note-on through MODSEIN's export 9 (an `0xa0` message: program, note, velocity, pan; MODHSYN `0x2a00` takes it to the SE note-on `0x854c`), then export 11 (an `0xb0` message, command 7) with the velocity × the instance's volume ×128/127 (at most 128); every tick after (`0xa000`) LIBSND2 recomputes fader × instance volume × SAF byte 8 / 127³ (tbg2's 667 HD note SEs all have bytes 4 and 8 at 127) and, when it changed, sends it again (`0x4098`). MODHSYN (`0x20f4` → `0xab34`) takes the value as a **new velocity**: through the set's curve (0 is taken as 1, `0x91a4`), the level recomputed and moved there in a tick, before the port volume and the 0x3fff limit. Ported so: an op 8 volume (the bus's six looping sounds get 860 in a drive) or a port fade is a velocity, not a factor after the limit (a squared-curve SE at half volume was at half, not a quarter; at volume 0 it sounds at velocity 1, about −40 dB). Op 6 and op 8 (read 2026-12-24): the note-on's velocity is byte 4 × op 6's volume / 127 (`0xa454`; 0 is a key-off in MODHSYN, `0x2ac0`, so no note), and the first volume message right after it is that × level·128/127 / 127 (`0x3dec`), so they multiply at the start; every later message (`0x4098`) is level·128/127 alone, which **replaces** the velocity: op 6's volume and byte 4 drop out at the first change of the level. At level 0 the velocity is 0 and MODHSYN's curve (`0x91a4`, the only place a 0 is looked at) takes it as 1: a looping SE at op 8 volume 0 does keep sounding at velocity 1 (about −40 dB), as the code reads; only op 7 stops it. MODHSYN's pan sum for an SE voice (`0x4ba0`) wraps about 128 rather than clamping, and a program with byte 12 bit 0 set pans in a circle, the phase inverted past the sides (`0x4c84`, voice +0x53, written as a negative volume at `0x4978`): no SE of tbg2's 33 banks sums past 0..127 and no program sets the bit, so neither is ported. All of the game's SE commands in a drive are at volume 127, pan 64.
- Some SEs of the banks at 0xfa.. name splits whose sample base note is far from the split's notes (likely unused entries): played as read.
- SAF entry bytes 6-11; type 5 (STRM) is in no bank of the game; type 0's sequence index = byte 1; sequence channels use the bank's HD programs.
- op 10 mode 0's unit (taken as 1/4096ths of the pitch: 0x400 = ×1.25); op 13's 6-bit delay/feedback passed to libsd unscaled (MODHSYN passes them on as they are; libsd's use of them is the reverb's); op 15/2 values (0 stereo, 1 mono); op 9's fade (pan is set at once; the game never sends op 9); init's +0x20/+0x24 as the cores' EEA.
- LIBPCM: the handle's form, fades counted in 60 Hz ticks, the descriptor table (allocated, left zero), the last block's byte count taken per channel, `open by name`'s first word (LIBSTM handle) ignored. fn 0x40 (open from EE-fed memory) is fatal.
- LIBSTM: the record's +0xc/+0x10/+0x18 states and the module's own 64 bytes (left zero; the game was not seen to read them); fns 0x80, 0x90, 0xc0 and 0x110 (0x80 takes four words in the module); open's first word (a handle to reuse if valid, else a new slot).

## Interfaces and what is open

- `SoundSystem` (`sound_system.hpp`): owns the SPU2, the lock, the module timers, the stream worker and the RPC servers; `SoundRpcServer {id, name, call(fn, send, receive)}`; `SoundDisc` (find by path, read by LBA); `SoundIop` (EE write = SIF DMA to the EE, IOP memory read/write, IOP heap alloc/free); `render(lr, frames)` is the mixer's source.
- **On part G's IOP** (`sound_iop.*`, `SoundModules`): `install()` registers LIBSD, MODHSYN, MODMIDI, MODMSIN, MODSEIN, MODSESQ, SDHD (libraries, no service), SSD, LIBSTM, LIBPCM, LIBSND2 with `Iop::register_module` (iopmod names as in the IRX files); a module's start creates its server and adds it with `Iop::add_server` (the handler calls `SoundSystem::call` with `RpcCall::send/recv`). `SoundIop` is implemented over `Iop::ee_ptr/iop_ptr/heap_alloc/heap_free`; `SoundDisc` opens its own `iop::Disc` on `Config::disc` (so the stream worker never shares the EE's file). Built as `tokyobus_sound_iop` only once part G's CMake target `tokyobus_iop` exists (33-sound.cmake checks `if(TARGET tokyobus_iop)`); compiled warning-free with MSVC-equivalent and zig clang already.
  - **For part G/I:** (1) the 240/60 Hz timers run on the mixer thread and write status blocks into EE memory and read LIBSND2's command buffer from IOP memory while the EE runs, as the console's DMA does. That is a data race in C++ terms on plain bytes; the protocol (serials, the count word written last by the EE's DMA) keeps it harmless on x86 and ARM in practice. If G prefers, give `Iop` a thread-safe "deliver this EE write at the next poll" queue and a hook called when `sif_set_dma` writes a watched IOP range; `SoundIop` is the one place to change. (2) The machine (I) creates `SoundModules` after `Iop`, calls `install()` before the game runs, and starts `SoundOutput` on `system().render`. (3) An IOP reboot (`add_reset_hook`) does not reset the sound servers yet (neither game reboots after loading them).
- **The mixer** (`sound_output.*`, `SoundOutput`): a thread at the host's mixer priority taking 256-frame blocks at 48 kHz paced by `qilin::host::AudioPacer` against the card's queue (target: half the card's request + one block, about 10 ms with a 512-frame card), primed with silence at the start and after a pause or stall; `output_settings(Settings)` gives volume, stereo (mono = average after the game's mix) and mute in background (`set_focused` from the window); the device by name through `make_host_sink(settings.sound_device)` (`sound_output_host.cpp`, library `tokyobus_sound_host`, QILIN_HOST only). Pause: `hold_while_paused(HoldPoint::sound)` before each block after `fade_out()`; end a pause before destroying the output. **5.1:** host's AudioOut opens a stereo stream; a 5.1 device gets stereo as the system maps it. The PS2 mixes stereo only (no Pro Logic matrix is decoded here), and there is no surround setting in `Settings`: a real 5.1 upmix would need part A to add a setting and AudioOut a channel count.
- **Not done yet:** whether the Gaussian table matches the hardware bit for bit; SSD's vstream seek (0x60000); the LIBSND2 effect's 100-tick fade between modes; the tbg2 items under "Unverified".
- **Tested** (`tokyobus/tests/sound_test.cpp`, `tokyobus_sound_test`, no game data):
  - ADPCM against an independent reference over 2000 random blocks; Gaussian table sums; envelope timing; voice loop flags, ENDX, key-off; data-input PCM;
  - the pitch step's 0x4000 top (PITCH 0xffff moves exactly ten blocks in 70 outputs);
  - SSD on a fake disc: VAC load, entry play and end, fade, BGM autoplay L/R, stop and close;
  - reverb: the preset finder on a made-up table (and rejecting junk), ESA from the size, the echo delay/feedback formulas, a reverb tail from a voice;
  - a hand-built HD (pitch an octave up = 0x2000, full volume centred, pan, missing program) and SQ (tempo, program, note on at 0, off after a quarter at 120 bpm, end);
  - LIBSND2 end to end on a fake disc and fake IOP: init, command buffer by "DMA", bank load by LSN (busy, then done, serial), attach, HD note SE (status handle and state, voice and pitch), stop, a sequence SE that plays then ends, the effect command; the fader the SAF entry names (byte 9) acting on a sound played on another port; op 8 at 0 leaving the sound at velocity 1 and playing; op 7's fade stopping it even with an op 8 after it; a sequence entry with byte 4 at 0 audible; op 8 on a sequence setting every channel's volume;
  - LIBPCM: init, open by LSN, autoplay, status in EE memory (handle, state 4, total), the end of a 3-block stream, close; LIBSTM: open by name (status word), read to EE with flag, seek, short read at the end, alloc, close;
  - the mixer on a null device: pace (blocks per 400 ms), mono downmix, volume, mute in background, pause holds (and fades) and resumes.
