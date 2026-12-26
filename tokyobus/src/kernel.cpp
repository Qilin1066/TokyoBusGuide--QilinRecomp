// The EE kernel: interrupt delivery, handlers, alarms, the clock thread, the first thread (kernel.hpp).
#include "kernel.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "dev_clock.hpp"
#include "fine_condition.hpp"
#include "host_profile.hpp"
#include "intc.hpp"
#include "precise_sleep.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/rt/ee.hpp"
#include "qilin/rt/report.hpp"
#include "timer.hpp"
#include "trace.hpp"
#include "wake_margin.hpp"

namespace tokyobus::kernel {

namespace {

struct Handler {
    int32_t id;
    uint32_t fn, arg, gp;
    bool enabled;
};

struct Alarm {
    int32_t id;
    uint32_t fn, arg, gp;
    uint32_t hsyncs;
    int64_t due_ns;
};

// Under g_kmutex: the handler lists and alarms (never taken while guest code runs).
std::mutex g_kmutex;
std::vector<Handler> g_intc[intc::kCauseCount];
std::vector<Handler> g_dmac[10];
std::vector<Alarm> g_alarms;
int32_t g_next_handler = 1, g_next_alarm = 1;
uint32_t g_vsync_flag = 0, g_vsync_csr = 0;
std::atomic<uint64_t> g_gs_imr{0xFF00};

// Interrupt service: one at a time (a guest thread at a delivery point, or the clock thread).
std::mutex g_service;
Cpu g_irq_cpu{};
std::atomic<bool> g_enabled{true};
std::atomic<int64_t> g_pending_since{-1};
std::atomic<bool> g_alarm_due{false};
// Interrupts were delivered alongside a running thread (the clock thread's lending): a thread their handlers made ready
// may be better than the running one, which then gives up the core at its next delivery point, as the console switches
// at the interrupt's end. (It waited for a kernel call of its own that happened to reschedule: PollSema, a register
// access, a GetThreadId spin never did.)
std::atomic<bool> g_preempt{false};

// The clock thread.
std::mutex g_clock_mutex;
std::condition_variable g_clock_cv;
bool g_clock_poke = false, g_clock_stop = false;
GuestThread g_clock;
bool g_clock_running = false;

// The end.
std::mutex g_exit_mutex;
std::condition_variable g_exit_cv;
bool g_exited = false;
int g_exit_code = 0;

std::atomic<uint64_t> g_vblanks{0}, g_interrupts{0}, g_lent{0};
// The handler calls in g_interrupts, by INTC cause and DMAC channel, and the alarms (Stats, the end of a run).
std::atomic<uint64_t> g_intc_calls[intc::kCauseCount]{}, g_dmac_calls[10]{}, g_alarm_calls{0};
// The vertical blank's period (set_vblank_hz), read by the clock thread at each blank.
std::atomic<int64_t> g_vblank_period_ns{static_cast<int64_t>(1e9 / kVblankHz)};

// An interrupt pending this long while a guest thread runs without a delivery point is delivered alongside it. Well
// under the vertical blank (22.5 lines, 1.43 ms): tbg1 spins on a flag its VBLANK_START handler sets and its
// VBLANK_END handler clears (0x16a760); delivered together, the two cancelled and the game saw the flag rarely
// (its logos lasted half a minute). Counted from the pending pass's due time (a timer's, an alarm's), not from when the
// clock thread saw it, and the clock thread wakes for that moment rather than every 150 us.
constexpr int64_t kLendAfterNs = 300'000;

// Loops' back-edges (ee.hpp's g_attention): set while an interrupt waits for a delivery point, or the running thread is
// to give up the core, so a lifted loop takes it at its own back-edge (loop_attend). TOKYOBUS_LOOP_CHECKS=0 leaves it
// clear: the clock thread's lending alone, as before.
std::atomic<bool> g_loop_checks{true};
std::atomic<uint64_t> g_loop_delivered{0};
// The deliveries at back-edges by the branch's address (open addressing; the end of a run names the commonest).
constexpr unsigned kLoopSlots = 256;
std::atomic<uint32_t> g_loop_pc[kLoopSlots]{};
std::atomic<uint64_t> g_loop_n[kLoopSlots]{};
std::atomic<uint64_t> g_loop_other{0};  // the table full

// idle_wait: a guest thread asleep where its code spins. The clock thread runs the interrupts' handlers meanwhile, at
// once (as when every thread waits), and wakes it only when what it waits for has come or a better thread is ready.
struct Idle {
    std::mutex mutex;  // the rest but the counts, and what `asleep` says
    FineCondition cv;
    bool poke = false;
    bool met = false;  // `done` was true, seen by the clock thread: it may be over again when the sleeper wakes
    std::atomic<bool> asleep{false};
    Thread* thread = nullptr;
    const Cpu* cpu = nullptr;
    bool (*done)(const Cpu&) = nullptr;
    WakeMargin margin;  // (in the host's time)
    std::atomic<uint64_t> waits{0};
    std::atomic<int64_t> ns{0};
} g_idle;
constexpr int64_t kIdleLookNs = 50'000'000;  // looked at again at least so often (machine time), whatever happens
// The next vertical blank's start (the clock thread's; machine time): what a wait for the blank wakes ahead of. One that
// hasn't come this long after its time (the game paused, the computer stalled) is waited for asleep again.
std::atomic<int64_t> g_next_blank{INT64_MAX};
constexpr int64_t kBlankOverdueNs = 3'000'000;

constexpr int64_t kIopLendAfterNs = 1'000'000;  // IOP work overdue this long while a guest thread runs: done alongside
std::atomic<uint64_t> g_late_vblanks{0}, g_missed_vblanks{0};
std::atomic<int64_t> g_latest_vblank_ns{0};
std::atomic<uint64_t> g_iop_lent{0};  // a running thread that delivers nothing for 4 ms has them delivered alongside

#if defined(_WIN32)
// The clock thread sleeps on a fine timer (precise_sleep.hpp), not the condition variable, whose wait wakes on the
// system's 1 ms tick: 1-2 ms late, so a quarter of tbg1's vertical blanks came 2 ms or more late at TOKYOBUS_SPEED=2
// (296 of 1400); in the player kit's C++ library (libc++) a wait's last millisecond spins besides. A poke or the stop
// sets this event too, which ends that sleep at once.
const HANDLE g_clock_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // auto-reset
#endif

// A moment awake in a wait's last stretch: the processor's hint for a spin, not a yield (which gives the core away for
// a whole turn of another program's).
void pause_awake() {
    for (int k = 0; k < 16; ++k) {
#if defined(_MSC_VER) && !defined(__clang__)
        YieldProcessor();
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ __volatile__("yield");
#endif
    }
}

void poke_clock() {
    {
        const std::lock_guard lk(g_clock_mutex);
        g_clock_poke = true;
    }
    g_clock_cv.notify_one();
#if defined(_WIN32)
    if (g_clock_event) SetEvent(g_clock_event);
#endif
}

// The moment something became pending: a timer's oldest pending pass's due time, else now.
int64_t pending_time() {
    const int64_t now = now_ns();
    const int64_t due = intc::oldest_due();
    return due >= 0 && due < now ? due : now;
}

// g_pending_since lowered to `at` (it is the oldest pending thing's time).
void note_pending_since(int64_t at) {
    int64_t cur = g_pending_since.load(std::memory_order_relaxed);
    while ((cur < 0 || at < cur) && !g_pending_since.compare_exchange_weak(cur, at, std::memory_order_acq_rel)) {
    }
}

// Something to deliver: lifted loops look at their back-edges. (The fence pairs with refresh_attention's: a raise that
// refresh_attention's look missed sets the word after its clear.)
void want_attention() {
    if (!g_loop_checks.load(std::memory_order_relaxed) || !g_enabled.load(std::memory_order_relaxed)) return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    qilin::rt::ee::g_attention.store(1, std::memory_order_relaxed);
}

void on_pending() {
    note_pending_since(pending_time());
    want_attention();
    poke_clock();
}

thread_local unsigned t_handlers = 0;  // at_interrupt_level()

int32_t call_guest(uint32_t fn, uint32_t gp, uint32_t a0, uint32_t a1, uint32_t a2) {
    Machine& m = machine();
    const GuestFn f = m.find(fn);
    if (!f) qilin::rt::fatal("an interrupt or alarm handler at %08x has no lifted function", fn);
    Cpu& c = g_irq_cpu;
    c.gpr[4].d[0] = a0;
    c.gpr[5].d[0] = a1;
    c.gpr[6].d[0] = a2;
    c.gpr[28].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(gp)));
    c.gpr[29].d[0] = kIrqStackTop - 0x10;
    c.gpr[31].d[0] = 0;
    c.pc = fn;
    ++t_handlers;
    struct Leave {
        ~Leave() { --t_handlers; }  // (a GuestJump out of the handler too)
    } leave;
    f(c);
    return c.gpr[2].sw[0];
}

void run_handlers(std::vector<Handler>& list, unsigned cause, std::atomic<uint64_t>& calls) {
    std::vector<Handler> copy;
    {
        const std::lock_guard lk(g_kmutex);
        copy = list;
    }
    for (const Handler& h : copy) {
        if (!h.enabled) continue;
        g_interrupts.fetch_add(1, std::memory_order_relaxed);
        calls.fetch_add(1, std::memory_order_relaxed);
        if (call_guest(h.fn, h.gp, cause, h.arg, 0) != 0) break;  // a handler returning other than 0 ends the chain
    }
}

void run_due_alarms() {
    const int64_t now = now_ns();
    for (;;) {
        Alarm a{};
        {
            const std::lock_guard lk(g_kmutex);
            auto it = std::min_element(g_alarms.begin(), g_alarms.end(), [](const Alarm& x, const Alarm& y) { return x.due_ns < y.due_ns; });
            if (it == g_alarms.end() || it->due_ns > now) break;
            a = *it;
            g_alarms.erase(it);
        }
        g_interrupts.fetch_add(1, std::memory_order_relaxed);
        g_alarm_calls.fetch_add(1, std::memory_order_relaxed);
        call_guest(a.fn, a.gp, static_cast<uint32_t>(a.id), a.hsyncs & 0xFFFFu, a.arg);
    }
    g_alarm_due.store(false, std::memory_order_relaxed);
}

bool something_pending() { return intc::pending() || g_alarm_due.load(std::memory_order_relaxed); }

// The back-edges' word cleared unless something still waits to be delivered (cleared first, then looked at: a raise
// in between sets it again).
void refresh_attention() {
    if (!g_loop_checks.load(std::memory_order_relaxed)) return;
    auto& word = qilin::rt::ee::g_attention;
    word.store(0, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (g_enabled.load(std::memory_order_relaxed) && (g_preempt.load(std::memory_order_relaxed) || something_pending()))
        word.store(1, std::memory_order_relaxed);
}

void count_loop(uint32_t pc) {
    g_loop_delivered.fetch_add(1, std::memory_order_relaxed);
    unsigned i = ((pc >> 2) * 2654435761u) >> 24;
    for (unsigned k = 0; k < kLoopSlots; ++k, i = (i + 1) & (kLoopSlots - 1)) {
        uint32_t cur = g_loop_pc[i].load(std::memory_order_relaxed);
        if (cur == 0 && g_loop_pc[i].compare_exchange_strong(cur, pc, std::memory_order_relaxed)) cur = pc;
        if (cur == pc) {
            g_loop_n[i].fetch_add(1, std::memory_order_relaxed);
            return;
        }
    }
    g_loop_other.fetch_add(1, std::memory_order_relaxed);
}

// After what may have changed: the thread in idle_wait woken if its wait is over, or if `anyway`.
void settle_idle(bool anyway) {
    if (!g_idle.asleep.load()) return;
    {
        const std::lock_guard lk(g_idle.mutex);
        if (!g_idle.asleep.load()) return;
        if (g_idle.done && g_idle.done(*g_idle.cpu)) g_idle.met = true;
        if (!g_idle.met && !anyway) return;
        g_idle.poke = true;
    }
    g_idle.cv.notify_one();
}

// Runs every pending handler (the caller holds g_service).
void service() {
    for (int round = 0; round < 16; ++round) {
        const uint32_t causes = intc::take_intc();
        const uint32_t channels = intc::take_dmac();
        const bool alarms = g_alarm_due.load(std::memory_order_relaxed);
        if (!causes && !channels && !alarms) break;
        g_pending_since.store(-1, std::memory_order_relaxed);
        for (unsigned c = 0; c < intc::kCauseCount; ++c)
            if (causes & (1u << c)) {
                run_handlers(g_intc[c], c, g_intc_calls[c]);
                settle_idle(false);  // (after each: the next one's handler may take back what the sleeper waits for)
            }
        for (unsigned ch = 0; ch < 10; ++ch)
            if (channels & (1u << ch)) run_handlers(g_dmac[ch], ch, g_dmac_calls[ch]);
        if (alarms) run_due_alarms();
    }
    if (intc::pending()) g_pending_since.store(pending_time(), std::memory_order_relaxed);
    refresh_attention();
}

// TOKYOBUS_IOP_TIMES (a development aid): a part of the clock thread's round that took 8 ms or more of machine time,
// logged with what it was, so a late vertical blank names what held the thread.
struct SlowParts {
    bool on = [] {
        const char* e = std::getenv("TOKYOBUS_IOP_TIMES");
        return e && *e && *e != '0';
    }();
    int64_t since = 0;
    void start() {
        if (on) since = now_ns();
    }
    void mark(const char* what) {
        if (!on) return;
        const int64_t t = now_ns();
        if (t - since >= 8'000'000)
            qilin::rt::log("kernel: the clock thread spent %.2f ms in %s at %.3f s (machine time)", static_cast<double>(t - since) / 1e6, what,
                           static_cast<double>(t) / 1e9);
        since = t;
    }
};
SlowParts g_slow;  // (the clock thread's)

// The vertical blank's start: the kernel's own part (SetVSyncFlag), the GS's, then the INTC.
void vblank_start() {
    Machine& m = machine();
    trace::at_vblank(g_vblanks.fetch_add(1, std::memory_order_relaxed) + 1);
    if (m.ports().vblank) m.ports().vblank();
    g_slow.mark("the GS's vertical blank");
    uint32_t flag, csr;
    {
        const std::lock_guard lk(g_kmutex);
        flag = g_vsync_flag;
        csr = g_vsync_csr;
    }
    if (flag) {
        const uint32_t one = 1;
        if (uint8_t* p = m.host(flag, 4)) std::memcpy(p, &one, 4);
        if (csr && m.ports().gs_read) {
            ++t_handlers;  // (the GS's state at the blank, as a handler reads it: main.cpp's gs_read waits for nothing)
            const uint64_t v = m.ports().gs_read(0x12001000);
            --t_handlers;
            if (uint8_t* p = m.host(csr, 8)) std::memcpy(p, &v, 8);
        }
    }
    intc::raise(intc::kVblankStart);
    settle_idle(false);  // (a game polling the bit has the cause masked: no delivery wakes it)
}

// The clock thread's: the pending handlers run for the thread asleep in idle_wait. (It leaves idle_wait only once a
// delivery under way is over: they never run alongside its code.)
void serve_idle() {
    if (!g_enabled.load(std::memory_order_relaxed) || !g_service.try_lock()) return;
    bool wake = false;
    if (g_idle.asleep.load()) {
        service();
        Scheduler& s = scheduler();
        const std::lock_guard lk(s.m);
        if (g_idle.asleep.load() && s.gives_way(g_idle.thread)) g_preempt.store(true, std::memory_order_release), wake = true;
    }
    g_service.unlock();
    if (wake) want_attention();
    settle_idle(wake);
}

void clock_main() {
    profile_host_thread("clock");
    // Little work, and all of it due at a time: at the usual priority, with every thread of the game asleep, its vertical
    // blanks came 2 ms late or more on a computer kept busy by other programs.
    (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::clock);
#if defined(_WIN32)
    PreciseSleep fine_sleep;
#endif
    trace::t_thread = trace::kVblankThread;
    int64_t period = g_vblank_period_ns.load(std::memory_order_relaxed);
    const int64_t blank = static_cast<int64_t>(22.5 / kHblankHz * 1e9);  // the vertical blank: 22.5 lines
    int64_t next_start = now_ns() + period, next_end = INT64_MAX;
    g_next_blank.store(next_start, std::memory_order_relaxed);
    Scheduler& s = scheduler();
    for (;;) {
        int64_t now = now_ns();
        g_slow.start();
        if (now >= next_start) {
            if (const int64_t late = now - next_start; late >= 2'000'000) {
                g_late_vblanks.fetch_add(1, std::memory_order_relaxed);
                if (late >= period) {
                    g_missed_vblanks.fetch_add(1, std::memory_order_relaxed);
                    // (TOKYOBUS_IOP_TIMES: when, beside the IOP's long calls in the log)
                    static const bool say = [] {
                        const char* e = std::getenv("TOKYOBUS_IOP_TIMES");
                        return e && *e && *e != '0';
                    }();
                    if (say)
                        qilin::rt::log("kernel: vertical blank %.2f ms late at %.3f s (machine time)",
                                       static_cast<double>(late) / 1e6, static_cast<double>(now) / 1e9);
                }
                if (late > g_latest_vblank_ns.load(std::memory_order_relaxed))
                    g_latest_vblank_ns.store(late, std::memory_order_relaxed);
            }
            vblank_start();
            g_slow.mark("the vertical blank's CSR and INTC");
            // The blank's end a whole blank after its start as it came: were both late and delivered as one, a game that
            // waits for the flag between them (tbg1) would miss it and lose a picture.
            next_end = std::max(next_start, now_ns()) + blank;
            period = g_vblank_period_ns.load(std::memory_order_relaxed);  // (a new pace from this blank on)
            qilin::host::report_game_work(period);
            next_start += period;
            if (now > next_start + 4 * period) next_start = now + period;  // (a debugger's stop: no burst after)
            g_next_blank.store(next_start, std::memory_order_relaxed);
        }
        if (now >= next_end) {
            intc::raise(intc::kVblankEnd);
            next_end = INT64_MAX;
        }
        timer::poll(now);
        g_slow.mark("the blank's end and the timers");
        int64_t alarm_at = INT64_MAX;
        {
            const std::lock_guard lk(g_kmutex);
            for (const Alarm& a : g_alarms) alarm_at = std::min(alarm_at, a.due_ns);
        }
        if (alarm_at <= now) {
            g_alarm_due.store(true, std::memory_order_relaxed);
            note_pending_since(alarm_at);
            want_attention();
        }

        Ports& ports = machine().ports();
        const int64_t iop_due = ports.iop_next_due_ns ? ports.iop_next_due_ns() : INT64_MAX;
        if (iop_due <= now && ports.iop_poll) {
            // The IOP's work due while every guest thread waits (a CD read finishing): done here, with the core.
            std::unique_lock lk(s.m);
            if (s.take_idle_core(lk)) {
                lk.unlock();
                ports.iop_poll();
                lk.lock();
                s.give_idle_core(lk);
            } else if (now - iop_due > kIopLendAfterNs) {
                // A guest thread runs without a kernel call while the IOP has work due: most often it spins on a
                // word the IOP is to write (sceSifInitRpc's wait for the IOP's registers). The IOP works alongside
                // it, as the real one does (its port is locked against the guest's own SIF calls).
                lk.unlock();
                g_iop_lent.fetch_add(1, std::memory_order_relaxed);
                ports.iop_poll();
            }
        }

        g_slow.mark("the alarms and the IOP's work");
        if (something_pending()) {
            std::unique_lock lk(s.m);
            if (s.take_idle_core(lk)) {
                lk.unlock();
                {
                    const std::lock_guard sv(g_service);
                    service();
                }
                lk.lock();
                s.give_idle_core(lk);
            } else {
                lk.unlock();
                const int64_t since = g_pending_since.load(std::memory_order_relaxed);
                if (g_idle.asleep.load()) {
                    serve_idle();
                } else if (since >= 0 && now - since >= kLendAfterNs && g_enabled.load(std::memory_order_relaxed)) {
                    if (g_service.try_lock()) {
                        const uint64_t n = g_lent.fetch_add(1, std::memory_order_relaxed);
                        if (n < 4 || (n & (n - 1)) == 0)
                            qilin::rt::log("kernel: a thread ran %.1f ms without a kernel call or a hardware access; its interrupts were delivered alongside it (%llu times so far)",
                                           static_cast<double>(now - since) / 1e6, static_cast<unsigned long long>(n + 1));
                        service();
                        g_service.unlock();
                        g_preempt.store(true, std::memory_order_release);
                        want_attention();  // (the running thread gives up the core at its next back-edge)
                    }
                }
            }
        }

        g_slow.mark("the interrupts' handlers");
        now = now_ns();
        int64_t wake = std::min({next_start, next_end, timer::next_event_ns(), alarm_at, std::max(iop_due, now + 200'000)});
        if (something_pending()) {
            // The lend's moment (from the oldest pending pass's due time); past it (the lend was refused: the guest's
            // interrupts off, a delivery under way), looked at again as before.
            const int64_t since = g_pending_since.load(std::memory_order_relaxed);
            const int64_t lend_at = since >= 0 ? since + kLendAfterNs : now;
            wake = std::min(wake, lend_at > now ? lend_at : now + kLendAfterNs / 2);
        }
        std::unique_lock ck(g_clock_mutex);
        if (g_clock_stop) return;
        if (!g_clock_poke && wake > now) {
            // (now_ns() runs TOKYOBUS_SPEED times as fast as the host's clock the wait is in)
            const auto host_wait = static_cast<int64_t>(static_cast<double>(wake - now) / clock_speed());
            bool waited = false;
#if defined(_WIN32)
            if (g_clock_event) {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(host_wait);
                while (!g_clock_poke && !g_clock_stop && std::chrono::steady_clock::now() < deadline) {
                    ck.unlock();
                    fine_sleep.until_or(deadline, g_clock_event);  // (an earlier poke's event: one early wake, then again)
                    ck.lock();
                }
                waited = true;
            }
#endif
            if (!waited)
                g_clock_cv.wait_for(ck, std::chrono::nanoseconds(std::max<int64_t>(host_wait, 1)), [] { return g_clock_poke || g_clock_stop; });
        }
        g_clock_poke = false;
        if (g_clock_stop) return;
    }
}

void thread_body(Thread* t) {
    {
        char name[32];
        std::snprintf(name, sizeof name, "guest thread %d", t->id);
        profile_host_thread(name);
    }
    trace::t_thread = static_cast<uint32_t>(t->id);
    trace::note(trace::Kind::Thread, static_cast<uint32_t>(t->priority));
    Machine& m = machine();
    const GuestFn f = m.find(t->entry);
    if (!f) qilin::rt::fatal("thread %d starts at %08x, where nothing is lifted", t->id, t->entry);
    f(t->cpu);
    // Returning from the thread's function is ExitThread.
    Scheduler& s = scheduler();
    std::unique_lock lk(s.m);
    t->state = ThreadState::Dormant;
    s.leave(lk, t);  // this host thread ends: a dormant thread is only started anew (on a new host thread)
}

}  // namespace

bool in_interrupt(const Cpu& cpu) { return &cpu == &g_irq_cpu; }
bool at_interrupt_level() { return t_handlers != 0; }

namespace {

// delivery_point's work: true when it ran handlers.
bool deliver(Cpu& cpu) {
    const bool preempt = g_preempt.load(std::memory_order_relaxed);
    if ((!preempt && !something_pending()) || !g_enabled.load(std::memory_order_relaxed) || in_interrupt(cpu)) [[likely]] return false;
    Scheduler& s = scheduler();
    Thread* self = Scheduler::self();
    if (!self || s.current() != self) return false;
    bool served = false;
    if (something_pending()) {
        if (!g_service.try_lock()) return false;
        service();
        g_service.unlock();
        served = true;
    }
    g_preempt.store(false, std::memory_order_relaxed);
    refresh_attention();
    std::unique_lock lk(s.m);
    s.reschedule(lk, self);
    return served;
}

}  // namespace

void delivery_point(Cpu& cpu) { (void)deliver(cpu); }

void loop_attend(Cpu& cpu, uint32_t pc) {
    // A handler's own loop: its interrupt's end comes first, as on the console. (The guest's interrupts off: deliver
    // refuses, and the word is cleared until EI.)
    if (in_interrupt(cpu)) return;
    if (deliver(cpu)) count_loop(pc);
    refresh_attention();  // (nothing left, the guest's interrupts off: the loop runs on unchecked)
}

void idle_wait(Cpu& cpu, uint32_t pc, int64_t until, bool (*done)(const Cpu&)) {
    const int64_t began = now_ns();
    bool slept = false;
    for (;;) {
        if (done && done(cpu)) break;
        if (g_enabled.load(std::memory_order_relaxed) && (g_preempt.load(std::memory_order_relaxed) || something_pending())) {
            loop_attend(cpu, pc);
            if (done && done(cpu)) break;
        }
        const int64_t now = now_ns();
        if (now >= until) break;
        // The time to be awake at: its own, or the vertical blank's (the handlers' work, or the bit). The last stretch is
        // waited for awake, so that a computer that wakes it late doesn't cost the picture.
        const int64_t blank = done ? g_next_blank.load(std::memory_order_relaxed) : INT64_MAX;
        const int64_t awake_at = std::min(until, blank);
        const auto margin = static_cast<int64_t>(static_cast<double>(g_idle.margin.ns()) * clock_speed());  // (this thread's: no other is in here)
        if (now >= awake_at - margin && now < awake_at + kBlankOverdueNs) {
            pause_awake();
            continue;
        }
        const int64_t wake = std::min(now >= awake_at ? INT64_MAX : awake_at - margin, now + kIdleLookNs);
        bool met = false;
        {
            std::unique_lock lk(g_idle.mutex);
            g_idle.thread = Scheduler::self(), g_idle.cpu = &cpu, g_idle.done = done;
            g_idle.poke = g_idle.met = false;
            g_idle.asleep.store(true);
            // (Looked at once more: what changed since the look above woke nobody. An interrupt raised since is the clock
            // thread's to deliver: it was poked, or lends it 0.3 ms on at the latest and finds this thread asleep.)
            if (!(done && done(cpu))) {
                const auto at = FineCondition::Clock::now() +
                                std::chrono::nanoseconds(static_cast<int64_t>(static_cast<double>(wake - now) / clock_speed()));
                slept = true;
                (void)g_idle.cv.wait_until(lk, at, [] { return g_idle.poke; });
                if (!g_idle.poke) g_idle.margin.woke(std::chrono::duration_cast<std::chrono::nanoseconds>(FineCondition::Clock::now() - at).count());
            }
            met = g_idle.met;
            g_idle.asleep.store(false);
        }
        {
            const std::lock_guard served(g_service);  // (a delivery that began while it slept ends first)
        }
        if (met) break;
    }
    if (!slept) return;
    g_idle.waits.fetch_add(1, std::memory_order_relaxed);
    g_idle.ns.fetch_add(now_ns() - began, std::memory_order_relaxed);
}

void set_interrupts_enabled(bool on) {
    g_enabled.store(on, std::memory_order_relaxed);
    refresh_attention();
}
bool interrupts_enabled() { return g_enabled.load(std::memory_order_relaxed); }

int32_t add_handler(bool dmac, unsigned cause, uint32_t fn, int32_t next, uint32_t arg, uint32_t gp) {
    if (cause >= (dmac ? 10u : static_cast<unsigned>(intc::kCauseCount)))
        qilin::rt::fatal("Add%sHandler for cause %u, which isn't one", dmac ? "Dmac" : "Intc", cause);
    const std::lock_guard lk(g_kmutex);
    auto& list = dmac ? g_dmac[cause] : g_intc[cause];
    const Handler h{g_next_handler++, fn, arg, gp, true};
    if (next == 0) list.insert(list.begin(), h);
    else if (next < 0) list.push_back(h);
    else {
        auto it = std::find_if(list.begin(), list.end(), [&](const Handler& x) { return x.id == next; });
        list.insert(it, h);
    }
    return h.id;
}

int32_t remove_handler(bool dmac, unsigned cause, int32_t id) {
    if (cause >= (dmac ? 10u : static_cast<unsigned>(intc::kCauseCount))) return -1;
    const std::lock_guard lk(g_kmutex);
    auto& list = dmac ? g_dmac[cause] : g_intc[cause];
    const auto it = std::find_if(list.begin(), list.end(), [&](const Handler& x) { return x.id == id; });
    if (it == list.end()) return -1;
    list.erase(it);
    return static_cast<int32_t>(list.size());
}

int32_t enable_handler(bool dmac, unsigned cause, int32_t id, bool on) {
    if (cause >= (dmac ? 10u : static_cast<unsigned>(intc::kCauseCount))) return -1;
    const std::lock_guard lk(g_kmutex);
    auto& list = dmac ? g_dmac[cause] : g_intc[cause];
    for (Handler& h : list) {
        if (h.id == id) {
            h.enabled = on;
            return 0;
        }
    }
    return -1;
}

int32_t set_alarm(uint32_t hsyncs, uint32_t fn, uint32_t arg, uint32_t gp) {
    int32_t id;
    {
        const std::lock_guard lk(g_kmutex);
        if (g_alarms.size() >= 64) return -1;
        id = g_next_alarm++;
        if (g_next_alarm > 0x7FFF) g_next_alarm = 1;
        const int64_t due = now_ns() + static_cast<int64_t>(static_cast<double>(hsyncs & 0xFFFFu) / kHblankHz * 1e9);
        g_alarms.push_back(Alarm{id, fn, arg, gp, hsyncs, due});
    }
    poke_clock();
    return id;
}

int32_t release_alarm(int32_t id) {
    const std::lock_guard lk(g_kmutex);
    const auto it = std::find_if(g_alarms.begin(), g_alarms.end(), [&](const Alarm& a) { return a.id == id; });
    if (it == g_alarms.end()) return -1;
    g_alarms.erase(it);
    return 0;
}

double set_vblank_hz(double hz) {
    if (!(hz >= 50.0 && hz <= 65.0)) hz = kVblankHz;  // (NaN too)
    g_vblank_period_ns.store(static_cast<int64_t>(1e9 / hz), std::memory_order_relaxed);
    return hz;
}

double vblank_hz() { return 1e9 / static_cast<double>(g_vblank_period_ns.load(std::memory_order_relaxed)); }

void set_vsync_flag(uint32_t flag, uint32_t csr) {
    const std::lock_guard lk(g_kmutex);
    g_vsync_flag = flag;
    g_vsync_csr = csr;
}

void set_gs_imr(uint64_t imr) {
    g_gs_imr.store(imr, std::memory_order_relaxed);
    Machine& m = machine();
    if (m.ports().gs_write) m.ports().gs_write(0x12001010, imr);
}
uint64_t gs_imr() { return g_gs_imr.load(std::memory_order_relaxed); }

void start_clock() {
    if (g_clock_running) return;
    intc::set_notify(on_pending);
    // A timer pass merging only because the host delivered late is owed while the guest takes interrupts (intc.hpp);
    // TOKYOBUS_TIMER_OWED=0 merges them, as before.
    intc::set_accepting([] { return g_enabled.load(std::memory_order_relaxed); });
    if (const char* e = std::getenv("TOKYOBUS_TIMER_OWED"); e && *e == '0') intc::set_owing(false);
    // Interrupts taken at lifted loops' back-edges; TOKYOBUS_LOOP_CHECKS=0: only at kernel calls and hardware accesses,
    // and the clock thread's lending (as before).
    if (const char* e = std::getenv("TOKYOBUS_LOOP_CHECKS"); e && *e == '0') set_loop_checks(false);
    g_scheduler_idle_hook = poke_clock;
    {
        const std::lock_guard lk(g_clock_mutex);
        g_clock_stop = false;
    }
    machine().init_cpu(g_irq_cpu, nullptr);
    g_clock = GuestThread(clock_main);
    g_clock_running = true;
}

void stop_clock() {
    if (!g_clock_running) return;
    {
        const std::lock_guard lk(g_clock_mutex);
        g_clock_stop = true;
    }
    g_clock_cv.notify_one();
#if defined(_WIN32)
    if (g_clock_event) SetEvent(g_clock_event);
#endif
    g_clock.join();
    g_clock_running = false;
}

void boot(const BootImage& image, const std::vector<std::string>& argv) {
    Machine& m = machine();
    set_thread_body(thread_body);
    set_boot_args(argv);
    Scheduler& s = scheduler();
    Thread* t;
    {
        const std::lock_guard lk(s.m);
        t = s.new_thread();
        t->priority = t->init_priority = 0;
        t->entry = image.entry;
        t->gp = image.gp;
        m.init_cpu(t->cpu, t);
        t->cpu.gpr[28].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(image.gp)));
        t->has_host = true;
    }
    start_clock();
    GuestThread host([t] {
        try {
            profile_host_thread("guest thread 1");
            (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game);
            trace::t_thread = static_cast<uint32_t>(t->id);
            trace::note(trace::Kind::Thread, static_cast<uint32_t>(t->priority));
            scheduler().adopt(t);
            const GuestFn f = machine().find(t->entry);
            if (!f) qilin::rt::fatal("the boot ELF's entry %08x has no lifted function", t->entry);
            f(t->cpu);
            qilin::rt::log("kernel: the first thread returned from the entry point");
            request_exit(0);
        } catch (const ThreadExit&) {
        }
    });
    host.detach();
}

void request_exit(int code) {
    // Told under the lock: wait_exit can't return (and the host end the process, destroying g_exit_cv) while this
    // thread is still notifying it.
    const std::lock_guard lk(g_exit_mutex);
    if (g_exited) return;
    g_exited = true;
    g_exit_code = code;
    g_exit_cv.notify_all();
}

int wait_exit() {
    std::unique_lock lk(g_exit_mutex);
    g_exit_cv.wait(lk, [] { return g_exited; });
    return g_exit_code;
}

Stats stats() {
    Stats s;
    s.vblanks = g_vblanks.load();
    s.interrupts = g_interrupts.load();
    s.lent = g_lent.load();
    s.iop_lent = g_iop_lent.load();
    s.idle_waits = g_idle.waits.load();
    s.idle_ns = g_idle.ns.load();
    s.late_vblanks = g_late_vblanks.load();
    s.missed_vblanks = g_missed_vblanks.load();
    s.latest_vblank_ns = g_latest_vblank_ns.load();
    s.syscalls = syscall_count();
    for (unsigned i = 0; i < intc::kCauseCount; ++i) s.intc_calls[i] = g_intc_calls[i].load(std::memory_order_relaxed);
    for (unsigned i = 0; i < 10; ++i) s.dmac_calls[i] = g_dmac_calls[i].load(std::memory_order_relaxed);
    s.alarm_calls = g_alarm_calls.load(std::memory_order_relaxed);
    s.loop_delivered = g_loop_delivered.load(std::memory_order_relaxed);
    s.loop_other = g_loop_other.load(std::memory_order_relaxed);
    for (unsigned i = 0; i < kLoopSlots; ++i) {
        const Stats::LoopCount l{g_loop_pc[i].load(std::memory_order_relaxed), g_loop_n[i].load(std::memory_order_relaxed)};
        if (!l.pc || !l.n) continue;
        // Kept in order, commonest first.
        unsigned at = Stats::kTopLoops;
        while (at > 0 && s.loops[at - 1].n < l.n) --at;
        if (at == Stats::kTopLoops) continue;
        for (unsigned j = Stats::kTopLoops - 1; j > at; --j) s.loops[j] = s.loops[j - 1];
        s.loops[at] = l;
    }
    return s;
}

void set_loop_checks(bool on) {
    g_loop_checks.store(on, std::memory_order_relaxed);
    if (on) refresh_attention();
    else qilin::rt::ee::g_attention.store(0, std::memory_order_relaxed);
}

void reset_for_tests() {
    const std::lock_guard lk(g_kmutex);
    for (auto& l : g_intc) l.clear();
    for (auto& l : g_dmac) l.clear();
    g_alarms.clear();
    g_vsync_flag = g_vsync_csr = 0;
    g_enabled = true;
    g_pending_since = -1;
    g_alarm_due = false;
    g_preempt = false;
    qilin::rt::ee::g_attention.store(0, std::memory_order_relaxed);
    g_loop_delivered = 0;
    g_loop_other = 0;
    for (unsigned i = 0; i < kLoopSlots; ++i) {
        g_loop_pc[i].store(0, std::memory_order_relaxed);
        g_loop_n[i].store(0, std::memory_order_relaxed);
    }
    {
        const std::lock_guard ek(g_exit_mutex);
        g_exited = false;
    }
}

}  // namespace tokyobus::kernel
