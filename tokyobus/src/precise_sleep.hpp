// A sleep to within a fraction of a millisecond, for the threads that keep the machine's deadlines (the clock thread's
// vertical blanks, the null sound card's mixer). std::this_thread::sleep_until and a condition variable's timed wait
// wake on the system's tick on Windows (1 ms at best, with timeBeginPeriod), so they woke 1-2 ms late as a rule.
// There a high-resolution waitable timer (Windows 10 1803 on) sleeps to `spin` before the time and the rest is spun
// out yielding; where the system refuses that timer, and on other systems (whose sleeps are that precise already),
// std::this_thread::sleep_until. One per thread: it is not shared.
//
// Runtime code: no std::format.
#pragma once

#include <chrono>
#include <cstdint>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#elif defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tokyobus {

class PreciseSleep {
public:
    using Clock = std::chrono::steady_clock;
    explicit PreciseSleep([[maybe_unused]] std::chrono::nanoseconds spin = std::chrono::nanoseconds(0)) {
#if defined(_WIN32)
        spin_ = spin;
#endif
    }
    PreciseSleep(const PreciseSleep&) = delete;
    PreciseSleep& operator=(const PreciseSleep&) = delete;
    ~PreciseSleep() {
#if defined(_WIN32)
        if (timer_) CloseHandle(timer_);
#endif
    }

    void until(Clock::time_point when) {
#if defined(_WIN32)
        if (!timer_ && !tried_) {
            tried_ = true;
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        }
        if (!timer_) return std::this_thread::sleep_until(when);
        const int64_t left = std::chrono::duration_cast<std::chrono::nanoseconds>(when - Clock::now() - spin_).count();
        if (left > 0) {
            LARGE_INTEGER due;
            due.QuadPart = -static_cast<LONGLONG>(left / 100 > 0 ? left / 100 : 1);  // relative, in 100 ns units
            if (SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) WaitForSingleObject(timer_, INFINITE);
            else std::this_thread::sleep_until(when - spin_);
        }
        while (Clock::now() < when) std::this_thread::yield();
#else
        std::this_thread::sleep_until(when);
#endif
    }

#if defined(_WIN32)
    // Until `when` (without the spin), or until `event` (a Windows event handle) is signalled: true if it was.
    bool until_or(Clock::time_point when, HANDLE event) {
        if (!timer_ && !tried_) {
            tried_ = true;
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        }
        const int64_t left = std::chrono::duration_cast<std::chrono::nanoseconds>(when - Clock::now()).count();
        if (left <= 0) return false;
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(left / 100 > 0 ? left / 100 : 1);
        if (!timer_ || !SetWaitableTimerEx(timer_, &due, 0, nullptr, nullptr, nullptr, 0)) {
            // (No fine timer: the event, or the system's tick.)
            return WaitForSingleObject(event, static_cast<DWORD>((left + 999'999) / 1'000'000)) == WAIT_OBJECT_0;
        }
        const HANDLE both[2] = {event, timer_};
        return WaitForMultipleObjects(2, both, FALSE, INFINITE) == WAIT_OBJECT_0;
    }
#endif

private:
#if defined(_WIN32)
    std::chrono::nanoseconds spin_{0};
    HANDLE timer_ = nullptr;
    bool tried_ = false;
#endif
};

// The calling thread's priority raised as the host's sound mixer's is (host/'s set_audio_thread_priority: SDL's
// time-critical), for the null card's mixer: at the usual priority a busy machine kept it from its blocks for 5-6 ms at
// a time. False where the system refuses or has no such call here (Linux, macOS: the usual priority).
inline bool raise_mixer_priority() {
#if defined(_WIN32)
    return SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL) != FALSE;
#else
    return false;
#endif
}

// The calling thread's priority raised for the machine's clock: little work, and all of it due at a time. At the usual one,
// with every thread of the game asleep, its vertical blanks came 2 ms late or more on a computer kept busy by other
// programs. Where the system refuses (Linux, most often) it stays as it is.
inline void raise_clock_priority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#elif defined(__linux__)
    (void)setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), -8);  // (per thread; Android lets an app)
#endif
}

}  // namespace tokyobus
