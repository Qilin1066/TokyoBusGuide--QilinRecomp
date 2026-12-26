// The EE kernel's scheduler (thread.hpp).
#include "thread.hpp"

#include <cstdio>
#include <memory>
#include <utility>

#include "qilin/host/thread_priority.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {

namespace {

thread_local Thread* t_self = nullptr;
void (*g_body)(Thread*) = nullptr;
Thread g_interrupt_marker;

}  // namespace

Thread* const Scheduler::kInterrupt = &g_interrupt_marker;

void (*g_scheduler_idle_hook)() = nullptr;  // kernel.cpp: the clock thread looks at what is pending

Scheduler::Scheduler() = default;

Scheduler& scheduler() {
    static Scheduler s;
    return s;
}

void set_thread_body(void (*body)(Thread* t)) { g_body = body; }

Thread* Scheduler::self() { return t_self; }

Thread* Scheduler::new_thread() {
    for (int id = 1; id < kMaxThreads; ++id) {
        if (!threads_[id]) {
            threads_[id] = std::make_unique<Thread>();
            threads_[id]->id = id;
        }
        Thread* t = threads_[id].get();
        if (t->state == ThreadState::Free) {
            t->state = ThreadState::Dormant;
            t->wakeups = 0;
            t->wait = WaitKind::None;
            return t;
        }
    }
    return nullptr;
}

void Scheduler::free_thread(Thread* t) {
    t->state = ThreadState::Free;
    ++t->generation;
}

int Scheduler::new_sema() {
    for (int id = 1; id < kMaxSemas; ++id) {
        if (!semas_[id].used) {
            semas_[id] = Sema{};
            semas_[id].used = true;
            return id;
        }
    }
    return -1;
}

void Scheduler::make_ready(Thread* t, bool front) {
    t->state = ThreadState::Ready;
    t->wait = WaitKind::None;
    t->seq = front ? --front_seq_ : ++back_seq_;
}

Thread* Scheduler::best_ready() {
    Thread* best = nullptr;
    for (const auto& p : threads_) {
        Thread* t = p.get();
        if (!t || t->state != ThreadState::Ready) continue;
        if (!best || t->priority < best->priority || (t->priority == best->priority && t->seq < best->seq)) best = t;
    }
    return best;
}

void Scheduler::dispatch(std::unique_lock<std::mutex>&) {
    Thread* best = best_ready();
    if (best) {
        best->state = ThreadState::Running;
        current_ = best;
        ++switches_;
        best->cv.notify_all();
    } else {
        current_ = nullptr;
        if (g_scheduler_idle_hook) g_scheduler_idle_hook();
    }
}

void Scheduler::wait_turn(std::unique_lock<std::mutex>& lk, Thread* self, uint32_t generation) {
    self->cv.wait(lk, [&] { return current_ == self || self->generation != generation; });
    if (self->generation != generation) {
        lk.unlock();
        throw ThreadExit{};
    }
}

void Scheduler::reschedule(std::unique_lock<std::mutex>& lk, Thread* self) {
    if (!self || current_ != self) return;  // an interrupt handler's call, or a host thread's: no switch here
    if (self->state == ThreadState::Running) {
        const Thread* best = best_ready();
        if (!best || best->priority >= self->priority) return;
        make_ready(self, true);
    }
    const uint32_t generation = self->generation;
    dispatch(lk);
    if (current_ != self) wait_turn(lk, self, generation);
}

bool Scheduler::gives_way(const Thread* self) {
    if (!self || current_ != self) return false;
    if (self->state != ThreadState::Running) return true;
    const Thread* best = best_ready();
    return best && best->priority < self->priority;
}

int32_t Scheduler::block(std::unique_lock<std::mutex>& lk, Thread* self) {
    if (!self || current_ != self) qilin::rt::fatal("a wait in the kernel from outside a running thread (an interrupt handler?)");
    const uint32_t generation = self->generation;
    dispatch(lk);
    if (current_ != self) wait_turn(lk, self, generation);
    return self->wait_result;
}

void Scheduler::leave(std::unique_lock<std::mutex>& lk, Thread* self) {
    if (current_ == self) dispatch(lk);
}

void Scheduler::start(std::unique_lock<std::mutex>& lk, Thread* t) {
    const uint32_t generation = ++t->generation;
    make_ready(t);
    t->has_host = true;
    GuestThread host([this, t, generation] {
        t_self = t;
        (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game);
        try {
            {
                std::unique_lock inner(m);
                wait_turn(inner, t, generation);
            }
            g_body(t);
        } catch (const ThreadExit&) {
        }
    });
    host.detach();
    (void)lk;
}

std::string Scheduler::describe() {
    const std::unique_lock lk(m, std::try_to_lock);
    if (!lk.owns_lock()) return "  (the game's threads are being switched: not looked at)\n";
    std::string out;
    char line[160];
    for (const auto& t : threads_) {
        if (!t || t->state == ThreadState::Free || t->state == ThreadState::Dormant) continue;
        const char* const state = t.get() == current_              ? "running"
                                  : t->state == ThreadState::Ready   ? "ready to run"
                                  : t->state == ThreadState::Suspend ? "suspended"
                                  : t->wait == WaitKind::Sema        ? "waiting for a semaphore"
                                  : t->wait == WaitKind::Sleep       ? "asleep until it is woken"
                                                                     : "waiting";
        std::snprintf(line, sizeof line, "  thread %d (from %08x, priority %d): %s", t->id, t->entry, static_cast<int>(t->priority), state);
        out += line;
        if (t->wait == WaitKind::Sema) out += " (" + std::to_string(t->wait_id) + ")";
        out += '\n';
    }
    return out.empty() ? "  (no thread of the game's runs)\n" : out;
}

void Scheduler::adopt(Thread* t) {
    t_self = t;
    std::unique_lock lk(m);
    const uint32_t generation = t->generation;
    if (t->state == ThreadState::Dormant) make_ready(t);
    if (current_ == nullptr) dispatch(lk);
    if (current_ != t) wait_turn(lk, t, generation);
}

void Scheduler::unqueue(Thread* t) {
    if (t->wait == WaitKind::Sema) {
        if (Sema* s = sema(t->wait_id)) {
            for (auto it = s->waiters.begin(); it != s->waiters.end(); ++it) {
                if (*it == t) {
                    s->waiters.erase(it);
                    break;
                }
            }
        }
    }
    t->wait = WaitKind::None;
}

void Scheduler::terminate(Thread* t) {
    unqueue(t);
    t->state = ThreadState::Dormant;
    ++t->generation;
    t->cv.notify_all();
}

bool Scheduler::take_idle_core(std::unique_lock<std::mutex>&) {
    if (current_ != nullptr) return false;
    current_ = kInterrupt;
    return true;
}

void Scheduler::give_idle_core(std::unique_lock<std::mutex>& lk) {
    if (current_ == kInterrupt) dispatch(lk);
}

void Scheduler::reset_for_tests() {
    const std::lock_guard lk(m);
    for (auto& t : threads_) {
        if (t) {
            ++t->generation;
            t->state = ThreadState::Free;
            t->cv.notify_all();
        }
    }
    for (Sema& s : semas_) s = Sema{};
    current_ = nullptr;
    back_seq_ = front_seq_ = 0;
}

}  // namespace tokyobus
