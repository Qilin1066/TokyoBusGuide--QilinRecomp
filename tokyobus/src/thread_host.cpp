// Host threads that run the game's code (thread_host.hpp): _beginthreadex with the size as the reservation on
// Windows (as the linker's /STACK and --stack set the main thread's), pthread attributes elsewhere.
#include "thread_host.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <utility>

#include "qilin/host/short_memory.hpp"
#include "qilin/rt/report.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <process.h>
#else
#include <csignal>
#include <cstdlib>
#endif

namespace tokyobus {

namespace {

#if !defined(_WIN32)
// The thread's own stack for the fault handler (fault.cpp installs it with SA_ONSTACK): once this thread's stack is used
// up (lifted calls nest as deeply as the game's), the report of it needs room of its own, or the program ends without a
// word. SetThreadStackGuarantee is Windows' (below).
class SignalStack {
public:
    SignalStack() {
        memory_ = std::malloc(kBytes);
        if (!memory_) return;
        stack_t alternate{};
        alternate.ss_sp = memory_;
        alternate.ss_size = kBytes;
        if (sigaltstack(&alternate, nullptr) != 0) {
            std::free(memory_);
            memory_ = nullptr;
        }
    }
    ~SignalStack() {
        if (!memory_) return;
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        sigaltstack(&off, nullptr);
        std::free(memory_);
    }
    SignalStack(const SignalStack&) = delete;
    SignalStack& operator=(const SignalStack&) = delete;

private:
    static constexpr size_t kBytes = size_t{256} << 10;
    void* memory_ = nullptr;
};
#endif

#if defined(_WIN32)
unsigned __stdcall entry(void* arg) {
#else
void* entry(void* arg) {
#endif
    const std::unique_ptr<std::function<void()>> fn(static_cast<std::function<void()>*>(arg));
#if defined(_WIN32)
    // Room left for the fault handler once this stack is used up (lifted calls nest as deeply as the game's): without
    // it the report of the overflow would overflow again and the program end without a word. Each thread's own.
    ULONG guarantee = 0x10000;
    SetThreadStackGuarantee(&guarantee);
#else
    const SignalStack signal_stack;
#endif
    (*fn)();
    return {};
}

}  // namespace

GuestThread::GuestThread(std::function<void()> fn) {
    // Microsoft's runtime keeps the terminate handler per thread, so the new thread takes its maker's: an exception
    // nothing catches is then reported from a guest thread as from the first one.
    auto arg = std::make_unique<std::function<void()>>([handler = std::get_terminate(), fn = std::move(fn)] {
        std::set_terminate(handler);
        fn();
    });
#if defined(_WIN32)
    uintptr_t h = 0;
    do {  // (refused for want of memory: tried again for a moment)
        h = _beginthreadex(nullptr, static_cast<unsigned>(kGuestStackBytes), entry, arg.get(), STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    } while (!h && qilin::host::wait_for_memory());
    if (!h) qilin::rt::fatal("the host won't start a thread with a %zu-byte stack: %s", kGuestStackBytes, std::strerror(errno));
    handle_ = reinterpret_cast<void*>(h);
#else
    pthread_attr_t attr;
    if (const int e = pthread_attr_init(&attr)) qilin::rt::fatal("pthread_attr_init: %s", std::strerror(e));
    int e = pthread_attr_setstacksize(&attr, kGuestStackBytes);
    if (!e) {
        do {  // (refused for want of memory or threads: tried again for a moment)
            e = pthread_create(&handle_, &attr, entry, arg.get());
        } while ((e == EAGAIN || e == ENOMEM) && qilin::host::wait_for_memory());
    }
    pthread_attr_destroy(&attr);
    if (e) qilin::rt::fatal("the host won't start a thread with a %zu-byte stack: %s", kGuestStackBytes, std::strerror(e));
#endif
    arg.release();  // the thread owns it now
    joinable_ = true;
}

GuestThread::GuestThread(GuestThread&& other) noexcept : handle_(std::exchange(other.handle_, {})), joinable_(std::exchange(other.joinable_, false)) {}

GuestThread& GuestThread::operator=(GuestThread&& other) noexcept {
    if (joinable_) std::terminate();  // as std::thread's
    handle_ = std::exchange(other.handle_, {});
    joinable_ = std::exchange(other.joinable_, false);
    return *this;
}

GuestThread::~GuestThread() {
    if (joinable_) std::terminate();  // as std::thread's
}

void GuestThread::join() {
    if (!joinable_) qilin::rt::fatal("a host thread is joined that can't be");
#if defined(_WIN32)
    WaitForSingleObject(handle_, INFINITE);
    CloseHandle(handle_);
#else
    if (const int e = pthread_join(handle_, nullptr)) qilin::rt::fatal("pthread_join: %s", std::strerror(e));
#endif
    handle_ = {};
    joinable_ = false;
}

void GuestThread::detach() {
    if (!joinable_) qilin::rt::fatal("a host thread is detached that can't be");
#if defined(_WIN32)
    CloseHandle(handle_);
#else
    if (const int e = pthread_detach(handle_)) qilin::rt::fatal("pthread_detach: %s", std::strerror(e));
#endif
    handle_ = {};
    joinable_ = false;
}

size_t current_stack_bytes() {
#if defined(_WIN32)
    ULONG_PTR low = 0, high = 0;
    GetCurrentThreadStackLimits(&low, &high);
    return static_cast<size_t>(high - low);
#elif defined(__APPLE__)
    return pthread_get_stacksize_np(pthread_self());
#elif defined(__linux__)
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr)) return 0;
    void* low = nullptr;
    size_t size = 0;
    if (pthread_attr_getstack(&attr, &low, &size)) size = 0;
    pthread_attr_destroy(&attr);
    return size;
#else
    return 0;
#endif
}

}  // namespace tokyobus
