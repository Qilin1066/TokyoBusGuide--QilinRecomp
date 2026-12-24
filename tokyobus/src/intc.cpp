// The INTC and the DMAC's interrupt status (intc.hpp).
#include "intc.hpp"

#include <algorithm>
#include <initializer_list>

#include "timer.hpp"

namespace tokyobus::intc {

namespace {

std::atomic<uint32_t> g_stat{0}, g_mask{0}, g_dstat{0};
std::atomic<void (*)()> g_notify{nullptr};

constexpr uint32_t kCisBits = 0x3FFu;

// counts(): relaxed, as only the end of a run reads them.
std::atomic<uint64_t> g_raised[kCauseCount]{}, g_latched[kCauseCount]{}, g_taken[kCauseCount]{};
std::atomic<uint64_t> g_dma_raised[10]{}, g_dma_latched[10]{}, g_dma_taken[10]{};

// raise_events: each cause's passes owed, the due time of the pass its bit holds (-1: none known), and the counts.
std::atomic<uint64_t> g_owed[kCauseCount]{}, g_owed_total[kCauseCount]{};
std::atomic<int64_t> g_since[kCauseCount]{};
std::atomic<uint64_t> g_late_n[kCauseCount]{}, g_late_sum[kCauseCount]{}, g_late_ms[kCauseCount]{};
std::atomic<int64_t> g_late_max[kCauseCount]{};
// The lateness in its two parts: due to raised (the clock thread's look), raised to taken (waiting for a delivery
// point). g_raised_at: when the pass g_since names was raised (-1: not known).
std::atomic<int64_t> g_raised_at[kCauseCount]{};
std::atomic<uint64_t> g_look_sum[kCauseCount]{}, g_look_ms[kCauseCount]{}, g_wait_sum[kCauseCount]{}, g_wait_ms[kCauseCount]{};
std::atomic<int64_t> g_look_max[kCauseCount]{}, g_wait_max[kCauseCount]{};
std::atomic<bool (*)()> g_accepting{nullptr};
std::atomic<bool> g_owing{true};

void add_late(int64_t late, std::atomic<uint64_t>& sum, std::atomic<uint64_t>& ms, std::atomic<int64_t>& most) {
    sum.fetch_add(static_cast<uint64_t>(late), std::memory_order_relaxed);
    if (late >= 1'000'000) ms.fetch_add(1, std::memory_order_relaxed);
    int64_t m = most.load(std::memory_order_relaxed);
    while (late > m && !most.compare_exchange_weak(m, late, std::memory_order_relaxed)) {
    }
}

void note_late(unsigned cause, int64_t now) {
    const int64_t since = g_since[cause].exchange(-1, std::memory_order_acq_rel);
    const int64_t raised_at = g_raised_at[cause].exchange(-1, std::memory_order_acq_rel);
    if (since < 0) return;
    const int64_t late = now > since ? now - since : 0;
    g_late_n[cause].fetch_add(1, std::memory_order_relaxed);
    add_late(late, g_late_sum[cause], g_late_ms[cause], g_late_max[cause]);
    // The two parts (a raise time before the due time, as a test's, counts as a look on time).
    const int64_t at = raised_at < 0 ? now : std::clamp(raised_at, since, std::max(since, now));
    add_late(at - since, g_look_sum[cause], g_look_ms[cause], g_look_max[cause]);
    add_late(now > at ? now - at : 0, g_wait_sum[cause], g_wait_ms[cause], g_wait_max[cause]);
}

// One owed pass taken off (false: none owed).
bool take_owed(unsigned cause) {
    uint64_t o = g_owed[cause].load(std::memory_order_relaxed);
    while (o && !g_owed[cause].compare_exchange_weak(o, o - 1, std::memory_order_acq_rel)) {
    }
    return o != 0;
}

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
        if (!(old & (1u << cause))) {
            g_latched[cause].fetch_add(1, std::memory_order_relaxed);
            g_since[cause].store(-1, std::memory_order_relaxed);
        }
    }
    update();
}

void raise_events(unsigned cause, uint64_t n, int64_t due_ns) {
    if (!n || cause >= kCauseCount) return;
    const uint32_t bit = 1u << cause;
    const uint32_t old = g_stat.fetch_or(bit, std::memory_order_acq_rel);
    const bool fresh = !(old & bit);
    g_raised[cause].fetch_add(n, std::memory_order_relaxed);
    if (fresh) {
        g_latched[cause].fetch_add(1, std::memory_order_relaxed);
        g_raised_at[cause].store(now_ns(), std::memory_order_relaxed);
        g_since[cause].store(due_ns, std::memory_order_release);
    }
    const uint64_t merged = fresh ? n - 1 : n;
    const auto accepting = g_accepting.load(std::memory_order_acquire);
    if (merged && g_owing.load(std::memory_order_relaxed) && (g_mask.load(std::memory_order_acquire) & bit) &&
        (!accepting || accepting())) {
        uint64_t o = g_owed[cause].load(std::memory_order_relaxed), next = 0;
        do {
            next = o + merged < kMaxOwed ? o + merged : kMaxOwed;
        } while (next > o && !g_owed[cause].compare_exchange_weak(o, next, std::memory_order_acq_rel));
        if (next > o) g_owed_total[cause].fetch_add(next - o, std::memory_order_relaxed);
    }
    update();
}

void set_accepting(bool (*fn)()) { g_accepting.store(fn, std::memory_order_release); }
void set_owing(bool on) { g_owing.store(on, std::memory_order_relaxed); }
uint64_t owed(unsigned cause) { return cause < kCauseCount ? g_owed[cause].load(std::memory_order_relaxed) : 0; }

int64_t oldest_due() {
    const uint32_t live = g_stat.load(std::memory_order_acquire) & g_mask.load(std::memory_order_acquire);
    int64_t best = -1;
    for (unsigned c = kTimer0; c <= kTimer3; ++c) {
        if (!(live & (1u << c))) continue;
        const int64_t d = g_since[c].load(std::memory_order_acquire);
        if (d >= 0 && (best < 0 || d < best)) best = d;
    }
    return best;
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
    if (taken) {
        // A timer's pass taken: how late (from its due time), and the next one owed latched again behind it (its
        // handler runs in the kernel's next round).
        const int64_t now = now_ns();
        uint32_t again = 0;
        for (unsigned c = kTimer0; c <= kTimer3; ++c) {
            if (!(taken & (1u << c))) continue;
            note_late(c, now);
            if (take_owed(c)) again |= 1u << c;
        }
        if (again) g_stat.fetch_or(again, std::memory_order_acq_rel);
    }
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
        c.owed[i] = g_owed_total[i].load(std::memory_order_relaxed);
        c.late_n[i] = g_late_n[i].load(std::memory_order_relaxed);
        c.late_sum_ns[i] = g_late_sum[i].load(std::memory_order_relaxed);
        c.late_max_ns[i] = static_cast<uint64_t>(g_late_max[i].load(std::memory_order_relaxed));
        c.late_ms[i] = g_late_ms[i].load(std::memory_order_relaxed);
        c.look_sum_ns[i] = g_look_sum[i].load(std::memory_order_relaxed);
        c.look_max_ns[i] = static_cast<uint64_t>(g_look_max[i].load(std::memory_order_relaxed));
        c.look_ms[i] = g_look_ms[i].load(std::memory_order_relaxed);
        c.wait_sum_ns[i] = g_wait_sum[i].load(std::memory_order_relaxed);
        c.wait_max_ns[i] = static_cast<uint64_t>(g_wait_max[i].load(std::memory_order_relaxed));
        c.wait_ms[i] = g_wait_ms[i].load(std::memory_order_relaxed);
    }
    for (unsigned i = 0; i < 10; ++i) {
        c.dma_raised[i] = g_dma_raised[i].load(std::memory_order_relaxed);
        c.dma_latched[i] = g_dma_latched[i].load(std::memory_order_relaxed);
        c.dma_taken[i] = g_dma_taken[i].load(std::memory_order_relaxed);
    }
    return c;
}

void reset() {
    g_owing = true;
    g_stat = 0;
    g_mask = 0;
    g_dstat = 0;
    for (auto* a : {g_raised, g_latched, g_taken, g_owed, g_owed_total, g_late_n, g_late_sum, g_late_ms, g_look_sum, g_look_ms, g_wait_sum,
                    g_wait_ms})
        for (unsigned i = 0; i < kCauseCount; ++i) a[i].store(0, std::memory_order_relaxed);
    for (unsigned i = 0; i < kCauseCount; ++i) {
        g_since[i].store(-1, std::memory_order_relaxed);
        g_late_max[i].store(0, std::memory_order_relaxed);
        g_look_max[i].store(0, std::memory_order_relaxed);
        g_wait_max[i].store(0, std::memory_order_relaxed);
        g_raised_at[i].store(-1, std::memory_order_relaxed);
    }
    for (auto* a : {g_dma_raised, g_dma_latched, g_dma_taken})
        for (unsigned i = 0; i < 10; ++i) a[i].store(0, std::memory_order_relaxed);
}

}  // namespace tokyobus::intc
