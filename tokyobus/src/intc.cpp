// The INTC and the DMAC's interrupt status (intc.hpp).
#include "intc.hpp"

#include <initializer_list>

namespace tokyobus::intc {

namespace {

std::atomic<uint32_t> g_stat{0}, g_mask{0}, g_dstat{0};
std::atomic<void (*)()> g_notify{nullptr};

constexpr uint32_t kCisBits = 0x3FFu;

// counts(): relaxed, as only the end of a run reads them.
std::atomic<uint64_t> g_raised[kCauseCount]{}, g_latched[kCauseCount]{}, g_taken[kCauseCount]{};
std::atomic<uint64_t> g_dma_raised[10]{}, g_dma_latched[10]{}, g_dma_taken[10]{};

void count_taken(std::atomic<uint64_t>* to, uint32_t taken, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (taken & (1u << i)) to[i].fetch_add(1, std::memory_order_relaxed);
}

bool compute() {
    const uint32_t d = g_dstat.load(std::memory_order_acquire);
    return (g_stat.load(std::memory_order_acquire) & g_mask.load(std::memory_order_acquire)) != 0 ||
           ((d & kCisBits) & (d >> 16) & kCisBits) != 0;
}

void update() {
    const auto notify = g_notify.load(std::memory_order_acquire);
    if (notify && compute()) notify();
}

}  // namespace

const char* cause_name(unsigned cause) {
    static const char* const kNames[kCauseCount] = {"GS", "SBUS", "VBLANK start", "VBLANK end", "VIF0", "VIF1", "VU0", "VU1",
                                                    "IPU", "timer 0", "timer 1", "timer 2", "timer 3", "SFIFO", "VU0 watchdog"};
    return cause < kCauseCount ? kNames[cause] : "?";
}

bool pending() { return compute(); }

void raise(unsigned cause) {
    const uint32_t old = g_stat.fetch_or(1u << cause, std::memory_order_acq_rel);
    if (cause < kCauseCount) {
        g_raised[cause].fetch_add(1, std::memory_order_relaxed);
        if (!(old & (1u << cause))) g_latched[cause].fetch_add(1, std::memory_order_relaxed);
    }
    update();
}

uint32_t i_stat() { return g_stat.load(std::memory_order_acquire); }
uint32_t i_mask() { return g_mask.load(std::memory_order_acquire); }

void write_i_stat(uint32_t v) {
    g_stat.fetch_and(~v, std::memory_order_acq_rel);
    update();
}

void write_i_mask(uint32_t v) {
    g_mask.fetch_xor(v & 0x7FFFu, std::memory_order_acq_rel);
    update();
}

void set_mask_bit(unsigned cause, bool on) {
    if (on) g_mask.fetch_or(1u << cause, std::memory_order_acq_rel);
    else g_mask.fetch_and(~(1u << cause), std::memory_order_acq_rel);
    update();
}

void dma_done(unsigned channel) {
    const uint32_t old = g_dstat.fetch_or(1u << channel, std::memory_order_acq_rel);
    if (channel < 10) {
        g_dma_raised[channel].fetch_add(1, std::memory_order_relaxed);
        if (!(old & (1u << channel))) g_dma_latched[channel].fetch_add(1, std::memory_order_relaxed);
    }
    update();
}

uint32_t d_stat() { return g_dstat.load(std::memory_order_acquire); }

void write_d_stat(uint32_t v) {
    uint32_t old = g_dstat.load(std::memory_order_relaxed);
    for (;;) {
        const uint32_t clear = v & 0xE3FFu;   // CIS, SIS, MEIS, BEIS
        const uint32_t toggle = v & 0x63FF0000u;  // CIM, SIM, MEIM
        const uint32_t next = (old & ~clear) ^ toggle;
        if (g_dstat.compare_exchange_weak(old, next, std::memory_order_acq_rel)) break;
    }
    update();
}

void set_dma_mask_bit(unsigned channel, bool on) {
    const uint32_t bit = 1u << (channel + 16);
    if (on) g_dstat.fetch_or(bit, std::memory_order_acq_rel);
    else g_dstat.fetch_and(~bit, std::memory_order_acq_rel);
    update();
}

uint32_t take_intc() {
    uint32_t old = g_stat.load(std::memory_order_relaxed);
    uint32_t taken = 0;
    for (;;) {
        taken = old & g_mask.load(std::memory_order_acquire);
        if (!taken || g_stat.compare_exchange_weak(old, old & ~taken, std::memory_order_acq_rel)) break;
    }
    count_taken(g_taken, taken, kCauseCount);
    return taken;
}

uint32_t take_dmac() {
    uint32_t old = g_dstat.load(std::memory_order_relaxed);
    uint32_t taken = 0;
    for (;;) {
        taken = old & (old >> 16) & kCisBits;
        if (!taken || g_dstat.compare_exchange_weak(old, old & ~taken, std::memory_order_acq_rel)) break;
    }
    count_taken(g_dma_taken, taken, 10);
    return taken;
}

void set_notify(void (*fn)()) { g_notify.store(fn, std::memory_order_release); }

Counts counts() {
    Counts c;
    for (unsigned i = 0; i < kCauseCount; ++i) {
        c.raised[i] = g_raised[i].load(std::memory_order_relaxed);
        c.latched[i] = g_latched[i].load(std::memory_order_relaxed);
        c.taken[i] = g_taken[i].load(std::memory_order_relaxed);
    }
    for (unsigned i = 0; i < 10; ++i) {
        c.dma_raised[i] = g_dma_raised[i].load(std::memory_order_relaxed);
        c.dma_latched[i] = g_dma_latched[i].load(std::memory_order_relaxed);
        c.dma_taken[i] = g_dma_taken[i].load(std::memory_order_relaxed);
    }
    return c;
}

void reset() {
    g_stat = 0;
    g_mask = 0;
    g_dstat = 0;
    for (auto* a : {g_raised, g_latched, g_taken})
        for (unsigned i = 0; i < kCauseCount; ++i) a[i].store(0, std::memory_order_relaxed);
    for (auto* a : {g_dma_raised, g_dma_latched, g_dma_taken})
        for (unsigned i = 0; i < 10; ++i) a[i].store(0, std::memory_order_relaxed);
}

}  // namespace tokyobus::intc
