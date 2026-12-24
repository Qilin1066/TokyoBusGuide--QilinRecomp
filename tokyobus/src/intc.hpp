// The EE's interrupt controller (INTC: I_STAT 0x1000F000, I_MASK 0x1000F010) and the DMAC's interrupt status
// (D_STAT 0x1000E010), which together are what the kernel's interrupt dispatch looks at.
//
// I_STAT: a bit per cause, set by the hardware, cleared by writing 1. I_MASK: a bit per cause, toggled by writing 1.
// D_STAT: bits 0-9 channel done (CIS, cleared by writing 1), 13 SIS, 14 MEIS, 15 BEIS (likewise), 16-25 the channels'
// masks (CIM), 29 SIM, 30 MEIM (toggled by writing 1). The DMAC interrupts the EE (its INT1) while some CIS & CIM.
//
// Thread-safe: raised from any host thread (the clock thread, a DMA transfer, a part's thread).
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <cstdint>

namespace tokyobus::intc {

enum Cause : unsigned {
    kGs = 0, kSbus = 1, kVblankStart = 2, kVblankEnd = 3, kVif0 = 4, kVif1 = 5, kVu0 = 6, kVu1 = 7, kIpu = 8,
    kTimer0 = 9, kTimer1 = 10, kTimer2 = 11, kTimer3 = 12, kSfifo = 13, kVu0Watchdog = 14, kCauseCount = 15,
};
const char* cause_name(unsigned cause);

// Something to deliver: (I_STAT & I_MASK) != 0 or (D_STAT CIS & CIM) != 0.
bool pending();

void raise(unsigned cause);
// A timer's compare/overflow events since the last look: `n` of them (a late look sees several), the first due at
// `due_ns` (now_ns() time). The status bit takes the first. On the console the timer's handler, microseconds long, has
// run before the next pass, so a pass merging into one still pending is the host's lateness, not the game's: while the
// cause is unmasked and the guest takes interrupts (set_accepting), each such pass is owed, and each take of the cause
// sets its bit again for the next one owed (at most kMaxOwed at once). With the cause masked or the guest's interrupts
// off they merge, as the console's latch does.
inline constexpr uint64_t kMaxOwed = 16;
void raise_events(unsigned cause, uint64_t n, int64_t due_ns);
void set_accepting(bool (*fn)());  // whether the guest takes interrupts now (the kernel's Status.IE); none: always
void set_owing(bool on);           // off (TOKYOBUS_TIMER_OWED=0): passes merge as one, as before
uint64_t owed(unsigned cause);
// The due time of the oldest timer pass pending and unmasked (raise_events' due_ns), or -1: the kernel's lending is
// timed from it.
int64_t oldest_due();
uint32_t i_stat();
uint32_t i_mask();
void write_i_stat(uint32_t v);   // clears the bits written 1
void write_i_mask(uint32_t v);   // toggles the bits written 1
void set_mask_bit(unsigned cause, bool on);  // the kernel's EnableIntc/DisableIntc

void dma_done(unsigned channel);  // a channel's CIS
uint32_t d_stat();
void write_d_stat(uint32_t v);
void set_dma_mask_bit(unsigned channel, bool on);  // EnableDmac/DisableDmac

// What the kernel takes to deliver: the causes pending and unmasked, each cleared as it is taken.
uint32_t take_intc();
uint32_t take_dmac();

// Called (on any thread) when something becomes pending: the kernel wakes whoever delivers it.
void set_notify(void (*fn)());

// Counts since the start (the end-of-run line, main.cpp): per INTC cause and per DMAC channel, how often it was raised,
// how often that set its status bit (raised while already set: merged into the one interrupt), and how often the
// kernel took it to deliver. For the timers (raise_events): the passes owed (merged only by the host's lateness,
// delivered again), and how late a latched pass was taken (from its due time: the count, the total and the latest ns,
// and how many a millisecond or more).
struct Counts {
    uint64_t raised[kCauseCount] = {}, latched[kCauseCount] = {}, taken[kCauseCount] = {};
    uint64_t owed[kCauseCount] = {}, late_n[kCauseCount] = {}, late_sum_ns[kCauseCount] = {}, late_max_ns[kCauseCount] = {},
             late_ms[kCauseCount] = {};
    // That lateness in two parts: from the due time to the raise (look: the clock thread's), and from the raise to the
    // take (wait: for a delivery point); each the total and latest ns and the count a millisecond or more.
    uint64_t look_sum_ns[kCauseCount] = {}, look_max_ns[kCauseCount] = {}, look_ms[kCauseCount] = {};
    uint64_t wait_sum_ns[kCauseCount] = {}, wait_max_ns[kCauseCount] = {}, wait_ms[kCauseCount] = {};
    uint64_t dma_raised[10] = {}, dma_latched[10] = {}, dma_taken[10] = {};
};
Counts counts();

void reset();  // tests

}  // namespace tokyobus::intc
