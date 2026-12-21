// The EE's DMA controller: ten channels (0 VIF0, 1 VIF1, 2 GIF, 3 IPU_FROM, 4 IPU_TO, 5 SIF0, 6 SIF1, 7 SIF2,
// 8 SPR_FROM, 9 SPR_TO), each CHCR +0, MADR +0x10, QWC +0x20, TADR +0x30, ASR0 +0x40, ASR1 +0x50, SADR +0x80 at
// 0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400, 0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000,
// 0x1000D400; and D_CTRL, D_STAT (intc.hpp), D_PCR, D_SQWC, D_RBSR, D_RBOR, D_STADR at 0x1000E000.., D_ENABLER
// 0x1000F520, D_ENABLEW 0x1000F590.
//
// A transfer runs when it is started (CHCR.STR written 1 with the DMAC enabled), at once and to its end: normal,
// source chain (refe, cnt, next, ref, refs, call, ret, end; TTE; the tag's IRQ with TIE) and interleave (SPR). Its
// completion sets the channel's D_STAT bit at once. A VIF that stalls on an interrupt stops its channel until the
// game ends the stall; a GIF transfer started while PATH3 is masked (VIF1 MSKPATH3) waits for the unmask.
//
// VIF1 alongside the EE: a VIF1 chain from memory (VIF1's unpacks, MPGs, the VU1 programs it starts and their
// XGKICKs, its DIRECT packets) runs on a thread of its own, as the hardware's DMAC, VIF1 and VU1 run beside the EE,
// instead of on the EE's thread before CHCR's write returns. Nothing the EE can see changes before it looks: every
// access of the EE's to what that work touches waits for the chain's end first (sync(): VIF1's and GIF's channel
// registers, D_CTRL and D_ENABLEW written; the VIFs', GIF's and GS's registers, the FIFOs, VU memory in bus.cpp), so
// the GS sees the same packets in the same order. The scratchpad's and SIF's channels go on meanwhile (the chain
// doesn't hold the DMAC's lock). Only when the work happens changes (the game's frame logic runs while VIF1 draws),
// and when the chain's D_STAT bit and interrupt come: reading D_STAT doesn't wait, as on the console.
// TOKYOBUS_VIF1_SYNC=1 runs the chains on the starting thread as before.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>

namespace qilin::rt::ee { union U128; }

namespace tokyobus::dmac {

enum Channel : unsigned { kVif0, kVif1, kGif, kIpuFrom, kIpuTo, kSif0, kSif1, kSif2, kSprFrom, kSprTo, kChannels };
const char* channel_name(unsigned ch);

// Waits until a VIF1 chain running alongside is done (at once on the chain's own thread, or with none running).
void sync();

bool handles(uint32_t address);  // a DMAC register (physical address)
uint32_t read(uint32_t address);
void write(uint32_t address, uint32_t value);

// The channel's registers (tests; part G reads SIF channels' when it is handed one).
struct Regs {
    uint32_t chcr = 0, madr = 0, qwc = 0, tadr = 0, asr0 = 0, asr1 = 0, sadr = 0;
};
Regs& regs(unsigned ch);
// A channel part G finished (SIF): STR cleared, D_STAT set.
void finish(unsigned ch);

// From the VIFs: a stall ended (the channel goes on), PATH3 unmasked (a GIF transfer waiting starts).
void vif_resumed(unsigned unit);
void path3_unmasked();
uint32_t gif_mode();
uint32_t gif_status();
void set_gif_mode(uint32_t value);
void gif_write_fifo(const qilin::rt::ee::U128& value);

// Transfers started on a channel since the start (TOKYOBUS_FPS: tbg2 never changes DISPFB, so its frames are counted
// by its VIF1 chains, one a frame). Any thread.
uint64_t starts(unsigned ch);

// COP0's CPCOND0 (bc0f/bc0t): true when every channel D_PCR's CPC bits name is idle (not started or done).
bool cpcond0();

void reset();

}  // namespace tokyobus::dmac
