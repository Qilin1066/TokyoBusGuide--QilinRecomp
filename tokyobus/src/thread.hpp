// The EE kernel's threads and the scheduler.
//
// The EE has one core; its kernel runs the ready thread of best priority (0 best, 127 worst), the longest ready first
// among equals, with no time slices: a thread keeps the core until it waits, until it makes a thread of better
// priority ready (a kernel call), or until an interrupt handler does (preemption at the interrupt's end).
//
// Here every guest thread is a host thread, and exactly one of them runs guest code at a time: the one the scheduler
// has made `current`. The others wait on their own condition variables. The decisions are the console's, taken at the
// same points: a kernel call, and the delivery of an interrupt. Guest code between kernel calls can't be interrupted
// here, so interrupts are delivered at the next kernel call or hardware register access of the running thread
// (deliver_interrupts), or by the clock thread when no guest thread runs (all wait: the console's idle thread). A
// thread that runs for long without either (a loop polling memory an interrupt handler writes) gets its interrupts
// delivered by the clock thread alongside it after kLendAfter: counted and reported, never silent.
//
// Interrupt handlers run on a Cpu of their own (the kernel's interrupt stack) on whichever host thread delivers them.
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

#include "machine.hpp"
#include "thread_host.hpp"

namespace tokyobus {

enum class ThreadState : uint8_t { Free, Dormant, Ready, Running, Wait, Suspend, WaitSuspend };
enum class WaitKind : uint8_t { None, Sleep, Sema };

// The status words ReferThreadStatus gives.
inline constexpr int32_t kThsRun = 1, kThsReady = 2, kThsWait = 4, kThsSuspend = 8, kThsWaitSuspend = 12, kThsDormant = 16;

// Thrown on a guest thread's host thread to end it (ExitThread, or terminated by another): caught at its start.
struct ThreadExit {};

inline constexpr int kMaxThreads = 256;
inline constexpr int kMaxSemas = 256;

struct Thread {
    int id = 0;
    ThreadState state = ThreadState::Free;
    int32_t priority = 0, init_priority = 0;
    uint32_t entry = 0, stack = 0, stack_size = 0, gp = 0, attr = 0, option = 0;
    uint32_t start_arg = 0;
    int32_t wakeups = 0;
    WaitKind wait = WaitKind::None;
    int wait_id = 0;
    int32_t wait_result = 0;  // what a wait returns (the semaphore's id, or -1 released)
    int64_t seq = 0;          // the order among the ready of a priority
    uint32_t generation = 0;  // a new one per start: an older host thread of this id ends when it wakes
    std::condition_variable cv;
    Cpu cpu{};
    bool has_host = false;
};

struct Sema {
    bool used = false;
    int32_t count = 0, max = 0, init = 0;
    uint32_t attr = 0, option = 0;
    std::deque<Thread*> waiters;  // FIFO
};

class Scheduler {
public:
    Scheduler();

    std::mutex m;  // the kernel's state (threads, semaphores, the ready order, current)

    Thread* thread(int id) { return id > 0 && id < kMaxThreads && threads_[id] ? threads_[id].get() : nullptr; }
    Thread* new_thread();  // a free slot, Dormant (under m); nullptr when all are used
    void free_thread(Thread* t);
    Thread* current() const { return current_; }
    // The calling host thread's guest thread (nullptr for the clock thread or a host thread of the runtime).
    static Thread* self();

    Sema* sema(int id) { return id > 0 && id < kMaxSemas && semas_[id].used ? &semas_[id] : nullptr; }
    int new_sema();

    // Under m. `t` becomes ready (at the back of its priority, or at the front: a preempted thread).
    void make_ready(Thread* t, bool front = false);
    // Under m. The running thread `self` has stopped being runnable (it waits, sleeps, ended, or was suspended) or a
    // better thread may be ready: the best ready thread gets the core. When that isn't `self`, `self` (if still
    // runnable: it is made ready at the front of its priority) waits until it gets it back. Throws ThreadExit if `self`
    // was terminated meanwhile (lk released).
    void reschedule(std::unique_lock<std::mutex>& lk, Thread* self);
    // Under m. Whether reschedule(lk, self) would take the core from the running thread `self`.
    bool gives_way(const Thread* self);
    // Under m. A thread waits: its state set (Wait, and its wait kind), it gives up the core until it's ready and chosen.
    // Returns its wait_result.
    int32_t block(std::unique_lock<std::mutex>& lk, Thread* self);

    // Under m. The running thread `self` has ended (Dormant or freed): the core goes to the best ready thread. The
    // caller's host thread then ends (it throws ThreadExit, or returns from its body).
    void leave(std::unique_lock<std::mutex>& lk, Thread* self);

    // Starts `t` (Dormant, with entry/stack/gp set) on a new host thread: ready, made to run when chosen.
    void start(std::unique_lock<std::mutex>& lk, Thread* t);
    // The calling host thread becomes `t`'s (the first thread, made by the machine): it runs once the core is given.
    void adopt(Thread* t);
    // Under m. `t` (not the caller) ends: Dormant, off every queue; its host thread ends when it wakes.
    void terminate(Thread* t);
    // Under m. `t` leaves the semaphore queue it waits in (if any).
    void unqueue(Thread* t);

    // When no thread is ready: nullptr. The clock thread delivering interrupts holds the core as kInterrupt.
    static Thread* const kInterrupt;

    // Under m: the clock thread takes the core if nobody runs (true), or gives it to the best ready thread.
    bool take_idle_core(std::unique_lock<std::mutex>& lk);
    void give_idle_core(std::unique_lock<std::mutex>& lk);

    uint64_t switches() const { return switches_; }
    // What each thread is doing, a line each, for the log (it only reads; the lock not to be had: says so).
    std::string describe();
    // A thread waits for something that will never come (no thread ready, no interrupt source): tests use this.
    bool idle() const { return current_ == nullptr; }

    // For tests: everything back to nothing (no thread may be running).
    void reset_for_tests();

private:
    void dispatch(std::unique_lock<std::mutex>& lk);
    Thread* best_ready();
    void wait_turn(std::unique_lock<std::mutex>& lk, Thread* self, uint32_t generation);

    std::unique_ptr<Thread> threads_[kMaxThreads];
    Sema semas_[kMaxSemas];
    Thread* current_ = nullptr;
    int64_t back_seq_ = 0, front_seq_ = 0;
    uint64_t switches_ = 0;
};

Scheduler& scheduler();

// Called (under the scheduler's lock) when no guest thread is left ready: kernel.cpp's clock thread looks at what is
// pending.
extern void (*g_scheduler_idle_hook)();

// The guest code a started thread runs: set by the kernel (calls the lifted function at t->entry with its Cpu).
void set_thread_body(void (*body)(Thread* t));

}  // namespace tokyobus
