// The INTC and the DMAC's interrupt status (intc.hpp).
#include "intc.hpp"

namespace tokyobus::intc {

namespace {

std::atomic<uint32_t> g_stat{0}, g_mask{0}, g_dstat{0};
std::atomic<bool> g_pending{false};
void (*g_notify)() = nullptr;

constexpr uint32_t kCisBits = 0x3FFu;

bool compute() {
    const uint32_t d = g_dstat.load(std::memory_order_acquire);
    return (g_stat.load(std::memory_order_acquire) & g_mask.load(std::memory_order_acquire)) != 0 ||
           ((d & kCisBits) & (d >> 16) & kCisBits) != 0;
}

void update() {
    const bool p = compute();
    g_pending.store(p, std::memory_order_release);
    if (p && g_notify) g_notify();
}

}  // namespace

const char* cause_name(unsigned cause) {
    static const char* const kNames[kCauseCount] = {"GS", "SBUS", "VBLANK start", "VBLANK end", "VIF0", "VIF1", "VU0", "VU1",
                                                    "IPU", "timer 0", "timer 1", "timer 2", "timer 3", "SFIFO", "VU0 watchdog"};
    return cause < kCauseCount ? kNames[cause] : "?";
}

bool pending() { return g_pending.load(std::memory_order_relaxed); }

void raise(unsigned cause) {
    g_stat.fetch_or(1u << cause, std::memory_order_acq_rel);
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
    g_dstat.fetch_or(1u << channel, std::memory_order_acq_rel);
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
    g_pending.store(compute(), std::memory_order_release);
    return taken;
}

uint32_t take_dmac() {
    uint32_t old = g_dstat.load(std::memory_order_relaxed);
    uint32_t taken = 0;
    for (;;) {
        taken = old & (old >> 16) & kCisBits;
        if (!taken || g_dstat.compare_exchange_weak(old, old & ~taken, std::memory_order_acq_rel)) break;
    }
    g_pending.store(compute(), std::memory_order_release);
    return taken;
}

void set_notify(void (*fn)()) { g_notify = fn; }

void reset() {
    g_stat = 0;
    g_mask = 0;
    g_dstat = 0;
    g_pending = false;
}

}  // namespace tokyobus::intc
