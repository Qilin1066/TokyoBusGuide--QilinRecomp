// The EE's timers (timer.hpp).
#include "timer.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <thread>

#include "dev_clock.hpp"
#include "intc.hpp"
#include "pause.hpp"
#include "qilin/rt/report.hpp"

#if defined(__linux__)
#include <time.h>
#endif

namespace tokyobus {

namespace {

// The computer's sleep left out of the machine's clock (as the Dreamcast ports' clock.cpp): the clock thread reads it
// at every vertical blank, so a gap of two seconds between readings is no game running but a computer asleep (or a
// process held). Windows' and macOS's steady clocks go on meanwhile: the game woke up hours later, every timer's
// passes since owed to it.
std::atomic<int64_t (*)()> g_host_clock{nullptr};  // (tests)
std::atomic<int64_t> g_left_out{0};  // host ns taken off so far
std::atomic<int64_t> g_seen{-1};     // the newest host reading, to within kNote; -1: none yet; -2: a gap being left out
std::atomic<uint32_t> g_seen_pauses{0};  // pauses_ended() then: the settings menu's pause is no gap, and counts as before
std::atomic<unsigned> g_gaps{0};
std::mutex g_gap_mutex;
constexpr int64_t kNote = 50'000'000, kGap = 2'000'000'000;

int64_t host_ns() {
    if (int64_t (*const clock)() = g_host_clock.load(std::memory_order_acquire)) return clock();
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
}

void leave_out_gap() {
    const std::lock_guard lk(g_gap_mutex);
    int64_t seen = g_seen.load();
    const int64_t now = host_ns();
    if (seen < 0 || now - seen < kGap) return;    // (another thread has done it)
    if (!g_seen.compare_exchange_strong(seen, -2)) return;  // (another reading was noted meanwhile: looked at again)
    const uint32_t pauses = pauses_ended();
    if (!pause_requested() && g_seen_pauses.load() == pauses) {
        // (Less what readings since the one noted may have given out: the clock never goes back.)
        g_left_out.fetch_add(now - seen - 2 * kNote);
        g_gaps.fetch_add(1);
    }
    g_seen_pauses.store(pauses);
    g_seen.store(now);  // (after g_left_out: who sees this one sees that too)
}

}  // namespace

int64_t now_ns() {
    int64_t ns = 0;
    for (;;) {
        const int64_t left_out = g_left_out.load();
        int64_t seen = g_seen.load();  // (before the clock: a reading from before a gap, used after it, is none)
        if (seen == -2) {
            std::this_thread::yield();
            continue;
        }
        const int64_t host = host_ns();
        if (seen >= 0 && host - seen >= kGap) {
            leave_out_gap();
            continue;
        }
        if (seen < 0 || host - seen >= kNote) {
            if (!g_seen.compare_exchange_strong(seen, host)) continue;
            g_seen_pauses.store(pauses_ended());
        }
        if (g_left_out.load() != left_out) continue;
        ns = host - left_out;
        break;
    }
    const double speed = clock_speed();  // (TOKYOBUS_SPEED: the machine's clock faster than the host's)
    return speed == 1.0 ? ns : static_cast<int64_t>(static_cast<double>(ns) * speed);
}

bool computer_slept() {
    static std::atomic<unsigned> told{0};
    const unsigned gaps = g_gaps.load();
    bool slept = told.exchange(gaps) != gaps;
#if defined(__linux__)
    // Its steady clock stands still while it sleeps: no gap to see there; another one counts on.
    timespec steady{}, boot{};
    if (clock_gettime(CLOCK_MONOTONIC, &steady) == 0 && clock_gettime(CLOCK_BOOTTIME, &boot) == 0) {
        static std::atomic<int64_t> ahead{-1};
        const int64_t now = (int64_t{boot.tv_sec} - int64_t{steady.tv_sec}) * 1000 + (int64_t{boot.tv_nsec} - int64_t{steady.tv_nsec}) / 1'000'000;
        const int64_t before = ahead.exchange(now);
        slept |= before >= 0 && now - before >= 2000;
    }
#endif
    return slept;
}

void set_host_clock_for_tests(int64_t (*clock)()) {
    const std::lock_guard lk(g_gap_mutex);
    g_host_clock.store(clock, std::memory_order_release);
    g_left_out.store(0);
    g_seen.store(-1);
}

}  // namespace tokyobus

namespace tokyobus::timer {

namespace {

// MODE bits.
constexpr uint32_t kClks = 3u, kGate = 1u << 2, kZret = 1u << 6, kCue = 1u << 7, kCmpe = 1u << 8, kOvfe = 1u << 9,
                   kEquf = 1u << 10, kOvff = 1u << 11;

struct Timer {
    uint32_t mode = 0, comp = 0, hold = 0;
    uint64_t base_count = 0;  // the count at base_ns (not wrapped)
    int64_t base_ns = 0;
    uint64_t seen = 0;        // ticks (from base) up to which events were raised
};

std::mutex g_mutex;
Timer g_t[4];

double rate(const Timer& t) {
    switch (t.mode & kClks) {
        case 0: return kBusClock;
        case 1: return kBusClock / 16.0;
        case 2: return kBusClock / 256.0;
        default: return kHblankHz;
    }
}

uint64_t ticks(const Timer& t, int64_t now) {
    if (!(t.mode & kCue) || now <= t.base_ns) return 0;
    return static_cast<uint64_t>(static_cast<double>(now - t.base_ns) * 1e-9 * rate(t));
}

uint32_t period(const Timer& t) { return (t.mode & kZret) && t.comp ? t.comp + 1u : 0x10000u; }

uint32_t count(const Timer& t, int64_t now) { return static_cast<uint32_t>((t.base_count + ticks(t, now)) % period(t)); }

// Rebase: the count frozen at `now` becomes base_count (before a change of mode or count).
void rebase(Timer& t, int64_t now) {
    t.base_count = count(t, now);
    t.base_ns = now;
    t.seen = 0;
}

// The now_ns() time the timer's count reaches `count` (unwrapped, >= base_count).
int64_t time_of(const Timer& t, uint64_t count) {
    return t.base_ns + static_cast<int64_t>(std::ceil(static_cast<double>(count - t.base_count) / rate(t) * 1e9));
}

// Raise the events between seen and `upto` ticks: every pass with its interrupt enabled, with the first one's time
// (intc::raise_events: a look late by several periods sees several).
void events(unsigned n, Timer& t, uint64_t upto) {
    if (upto <= t.seen) return;
    const uint64_t from = t.base_count + t.seen, to = t.base_count + upto;  // counts (unwrapped) in (from, to]
    uint64_t passes = 0;
    int64_t first = INT64_MAX;
    if (t.mode & kZret && t.comp) {
        // Each pass through comp (count == comp at unwrapped values k*period + comp).
        const uint64_t p = period(t);
        const uint64_t a = (from + p - t.comp) / p, b = (to + p - t.comp) / p;  // floor((x - comp)/p) + 1
        if (b > a) {
            t.mode |= kEquf;
            if (t.mode & kCmpe) {
                passes += b - a;
                first = time_of(t, a * p + t.comp);
            }
        }
    } else {
        const uint64_t a = from / 0x10000u, b = to / 0x10000u;
        if (b > a) {
            t.mode |= kOvff;
            if (t.mode & kOvfe) {
                passes += b - a;
                first = time_of(t, (a + 1) * 0x10000u);
            }
        }
        // Compare without zero return: count == comp once per 0x10000. With comp 0 that is the overflow's own tick: one
        // edge on the INTC line, one interrupt (tbg2's timer 2, MODE 0x382: its handler ran twice a wrap, the second
        // owed), so it adds no pass of its own while the overflow interrupt is enabled.
        const uint64_t c = t.comp & 0xFFFFu;
        const uint64_t ca = (from + 0x10000u - c) / 0x10000u, cb = (to + 0x10000u - c) / 0x10000u;
        if (cb > ca) {
            t.mode |= kEquf;
            if ((t.mode & kCmpe) && !(c == 0 && (t.mode & kOvfe))) {
                passes += cb - ca;
                first = std::min(first, time_of(t, ca * 0x10000u + c));
            }
        }
    }
    t.seen = upto;
    if (passes) intc::raise_events(intc::kTimer0 + n, passes, first);
}

}  // namespace

bool handles(uint32_t address) {
    const uint32_t a = address & 0x1FFFFFFFu;
    if (a < 0x10000000u || a >= 0x10002000u) return false;
    const uint32_t r = a & 0x7FFu;
    const unsigned n = (a >> 11) & 3u;
    return r == 0 || r == 0x10 || r == 0x20 || (r == 0x30 && n < 2);
}

uint32_t read(uint32_t address) {
    const std::lock_guard lock(g_mutex);
    const unsigned n = (address >> 11) & 3u;
    Timer& t = g_t[n];
    switch (address & 0x7FFu) {
        case 0x00: return count(t, now_ns());
        case 0x10:
            // EQUF and OVFF as of now: a game polling them (its interrupts off) saw them only once the clock thread had
            // looked, up to a vertical blank later, or never with no clock thread running.
            events(n, t, ticks(t, now_ns()));
            return t.mode;
        case 0x20: return t.comp;
        default: return t.hold;
    }
}

void write(uint32_t address, uint32_t value) {
    const std::lock_guard lock(g_mutex);
    const unsigned n = (address >> 11) & 3u;
    Timer& t = g_t[n];
    const int64_t now = now_ns();
    events(n, t, ticks(t, now));
    switch (address & 0x7FFu) {
        case 0x00:
            t.base_count = value & 0xFFFFu;
            t.base_ns = now;
            t.seen = 0;
            break;
        case 0x10: {
            if (value & kGate) qilin::rt::fatal("timer %u: gated counting (Tn_MODE %08x) is not implemented", n, value);
            rebase(t, now);
            const uint32_t flags = (t.mode & (kEquf | kOvff)) & ~(value & (kEquf | kOvff));  // written 1: cleared
            t.mode = (value & 0x3FFu) | flags;
            break;
        }
        case 0x20:
            rebase(t, now);
            t.comp = value & 0xFFFFu;
            break;
        default:
            t.hold = value & 0xFFFFu;
            break;
    }
}

int64_t reaches_ns(unsigned n, uint32_t want) {
    const std::lock_guard lock(g_mutex);
    const Timer& t = g_t[n & 3u];
    const int64_t now = now_ns();
    const uint32_t c = count(t, now);
    if (c >= want) return now;
    if (!(t.mode & kCue) || want >= period(t)) return INT64_MAX;
    return time_of(t, t.base_count + ticks(t, now) + (want - c));
}

int64_t next_event_ns() {
    const std::lock_guard lock(g_mutex);
    int64_t best = INT64_MAX;
    for (const Timer& t : g_t) {
        if (!(t.mode & kCue) || !(t.mode & (kCmpe | kOvfe))) continue;
        const uint64_t at = t.base_count + t.seen;
        uint64_t next;  // unwrapped count of the next event > at
        const uint64_t p = period(t);
        if (t.mode & kZret && t.comp) {
            next = (at / p) * p + t.comp;
            if (next <= at) next += p;
        } else {
            next = (at / 0x10000u + 1) * 0x10000u;
            if (t.mode & kCmpe) {
                uint64_t c = (at / 0x10000u) * 0x10000u + (t.comp & 0xFFFFu);
                if (c <= at) c += 0x10000u;
                if (c < next) next = c;
            }
        }
        const double ns = static_cast<double>(next - t.base_count) / rate(t) * 1e9;
        const int64_t when = t.base_ns + static_cast<int64_t>(std::ceil(ns));
        if (when < best) best = when;
    }
    return best;
}

void poll(int64_t now) {
    const std::lock_guard lock(g_mutex);
    for (unsigned n = 0; n < 4; ++n) events(n, g_t[n], ticks(g_t[n], now));
}

State state(unsigned n) {
    const std::lock_guard lock(g_mutex);
    const Timer& t = g_t[n & 3u];
    return {t.mode, t.comp, rate(t)};
}

void reset() {
    const std::lock_guard lock(g_mutex);
    for (Timer& t : g_t) t = Timer{};
}

}  // namespace tokyobus::timer
