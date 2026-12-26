// The fault reports (fault.hpp). Runtime code: no std::format.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "fault.hpp"
#include "host_profile.hpp"
#include "qilin/host/thread_priority.hpp"
#include "qilin/host/writes_under_way.hpp"
#include "qilin/rt/report.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <timeapi.h>
#else
#include <csignal>
#include <ctime>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#if __has_include(<execinfo.h>)
#include <execinfo.h>
#define QILIN_HAS_BACKTRACE 1
#endif
#endif

namespace tokyobus {

namespace {

struct HostFunction {
    uintptr_t host;
    uint32_t guest;
};
std::vector<HostFunction> g_by_host;  // sorted by host address
std::vector<uint32_t> g_starts;       // the lifted functions' guest addresses, sorted
uintptr_t g_guest_base = 0;
bool g_installed = false;

FaultContext g_context;

// One report at a time. A fault inside the report's own code found the handler again, which began a report over the one
// under way: on Windows it recursed until the stack was gone and the program ended without a word. On the reporting
// thread that ends the process at once; another thread that faults meanwhile waits for the first to end it (its lines
// came in the middle of the first's), and ends it itself after ten seconds with no box on the screen.
std::atomic<bool> g_reporting{false}, g_telling{false};
std::atomic<uint64_t> g_reporter{0};
uint64_t this_thread_number() {
#if defined(_WIN32)
    return GetCurrentThreadId();
#else
    const pthread_t self = pthread_self();
    uint64_t number = 0;
    std::memcpy(&number, &self, std::min(sizeof number, sizeof self));
    return number;
#endif
}
void begin_report() {
    const uint64_t self = this_thread_number();
    if (!g_reporting.exchange(true)) {
        g_reporter = self;
        return;
    }
    for (int tenths = 0; g_reporter != self && tenths < 100;) {
#if defined(_WIN32)
        Sleep(100);
#else
        const timespec tenth{0, 100'000'000};
        nanosleep(&tenth, nullptr);  // (async-signal-safe)
#endif
        if (!g_telling) ++tenths;
    }
    std::_Exit(70);
}

// What stopped the game, as describe() said it, for the box where nobody sees the messages (rt::set_fatal_hook).
char g_what[1024] = "";
[[noreturn]] void end_report(bool tell = true) {
    std::fflush(nullptr);
    // A save or the settings another thread is writing: they were lost with the crash. (Two seconds at most.)
    (void)qilin::host::settle_writes();
    if (tell) {
        g_telling = true;
        qilin::rt::tell_stop(g_what);
    }
    std::_Exit(70);
}

// The guest address a host address is, if it is in the guest's memory.
bool to_guest(uintptr_t address, uint32_t& guest) {
    if (!g_guest_base || address < g_guest_base || address - g_guest_base >= g_context.guest_size) return false;
    guest = static_cast<uint32_t>(address - g_guest_base);
    return true;
}

// Prints the lifted functions these host addresses are in, innermost first (each line to the console and the log:
// report.hpp's crash_line).
void print_guest_stack(const uintptr_t* frames, size_t count) {
    if (g_context.describe_thread) g_context.describe_thread();
    // A development aid: TOKYOBUS_DUMP=<address>[,<address>...] in hex prints 96 bytes of guest memory at each.
    if (const char* list = g_guest_base ? std::getenv("TOKYOBUS_DUMP") : nullptr) {
        while (*list) {
            char* end = nullptr;
            const uint32_t at = static_cast<uint32_t>(std::strtoul(list, &end, 16));
            if (end == list) break;
            if (uint64_t{at} + 96 > g_context.guest_size) {
                list = *end == ',' ? end + 1 : end;
                continue;
            }
            std::string line;
            char byte[4];
            for (uint32_t i = 0; i < 96; ++i) {
                std::snprintf(byte, sizeof byte, "%s%02x", i % 4 == 0 ? " " : "", g_context.guest_base[at + i]);
                line += byte;
            }
            qilin::rt::crash_line("  memory at %08x:%s", at, line.c_str());
            list = *end == ',' ? end + 1 : end;
        }
    }
    // (Before the game's code is known, report_uncaught's case, only the runtime's own functions can be named.)
    const uintptr_t first = g_by_host.empty() ? 0 : g_by_host.front().host, last = g_by_host.empty() ? 0 : g_by_host.back().host + 0x100000;
    size_t shown = 0;
    for (size_t i = 0; i < count && shown < 24; ++i) {
        if (frames[i] < first || frames[i] >= last) continue;
        auto it = std::upper_bound(g_by_host.begin(), g_by_host.end(), frames[i], [](uintptr_t a, const HostFunction& f) { return a < f.host; });
        if (it == g_by_host.begin()) continue;
        --it;
        qilin::rt::crash_line("  %s the game's function %08x", shown == 0 ? "in" : "called from", it->guest);
        ++shown;
    }
    if (shown == 0) qilin::rt::crash_line("  (not in the game's code: in the runtime's own)");
    // The host's own frames, where the program has symbols (TOKYOBUS_HOST_SYMBOLS): the runtime's functions, and the
    // lifted ones by name, which the guest list above only places by address.
    bool named = false;
    for (size_t i = 0; i < count && i < 16; ++i)
        if (const std::string place = host_place(frames[i]); !place.empty()) {
            if (!named) qilin::rt::crash_line("  host frames:");
            named = true;
            qilin::rt::crash_line("    %s", place.c_str());
        }
}

// The report's first lines: the build (report.hpp's build_line: a report pasted on its own says what produced it), then
// what stopped the game.
void describe(const char* what, uintptr_t address, bool has_address) {
    if (const char* build = qilin::rt::build_line(); *build) qilin::rt::crash_line("%s", build);
    if (uint32_t guest = 0; has_address && to_guest(address, guest))
        std::snprintf(g_what, sizeof g_what, "%s at guest address %08x, which is not memory the game has", what, guest);
    else if (has_address)
        std::snprintf(g_what, sizeof g_what, "%s at host address %p, outside the guest's memory", what, reinterpret_cast<void*>(address));
    else
        std::snprintf(g_what, sizeof g_what, "%s", what);
    qilin::rt::crash_line("stopped: %s", g_what);
}

// The host's own account of it: which fault, where in which module (FaultContext::describe_host).
void describe_host(int signal, const void* info, const void* context) {
    if (!g_context.describe_host) return;
    static char text[768];  // (one report at a time; a used-up stack has little room)
    text[0] = 0;
    g_context.describe_host(signal, info, context, text, sizeof text);
    if (text[0]) qilin::rt::crash_line("  the host's: %s", text);
}

bool resolve(uint32_t guest, bool write) { return g_context.resolve && g_context.resolve(guest, write); }

#if defined(_WIN32)

// Before anything else sees an access violation: one on a page the runtime protected on purpose is its to resolve
// (FaultContext::resolve), and the access is made again.
LONG WINAPI on_first_chance(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    uint32_t guest = 0;
    if (record.ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record.NumberParameters < 2 || !to_guest(static_cast<uintptr_t>(record.ExceptionInformation[1]), guest))
        return EXCEPTION_CONTINUE_SEARCH;
    return resolve(guest, record.ExceptionInformation[0] == 1) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI on_exception(EXCEPTION_POINTERS* info) {
    begin_report();
    const EXCEPTION_RECORD& record = *info->ExceptionRecord;
    switch (record.ExceptionCode) {
    case EXCEPTION_ACCESS_VIOLATION:
        describe(record.ExceptionInformation[0] == 1 ? "a write" : "a read", static_cast<uintptr_t>(record.ExceptionInformation[1]), true);
        break;
    case EXCEPTION_STACK_OVERFLOW: describe("the host's stack is used up (the game's calls are too deep for it)", 0, false); break;
    case EXCEPTION_ILLEGAL_INSTRUCTION: describe("the host met an instruction it can't run", 0, false); break;
    case EXCEPTION_INT_DIVIDE_BY_ZERO: describe("a division by zero in host code", 0, false); break;
    default: {
        char what[48];
        std::snprintf(what, sizeof what, "the host raised exception %08lx", static_cast<unsigned long>(record.ExceptionCode));
        describe(what, 0, false);
        break;
    }
    }
    describe_host(0, info, nullptr);
    // Walk the stack from where it happened.
    CONTEXT context = *info->ContextRecord;
    uintptr_t frames[256];
    size_t count = 0;
    while (count < std::size(frames)) {
#if defined(_M_ARM64)
        const DWORD64 pc = context.Pc;
#else
        const DWORD64 pc = context.Rip;
#endif
        if (!pc) break;
        frames[count++] = static_cast<uintptr_t>(pc);
        DWORD64 image = 0;
        const PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(pc, &image, nullptr);
        if (!function) {
            // A leaf function has no unwinding data (a small lifted function, where a guest load faults, often is
            // one): its return address is where the caller left it. Only the innermost frame can be a leaf; past it
            // the walk is lost. (The report stopped at the faulting frame, naming none of the callers.)
            if (count > 1) break;
#if defined(_M_ARM64)
            context.Pc = context.Lr;
#else
            context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
            context.Rsp += 8;
#endif
            continue;
        }
        void* handler_data = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, pc, function, &context, &handler_data, &establisher, nullptr);
    }
    print_guest_stack(frames, count);
    end_report(record.ExceptionCode != EXCEPTION_STACK_OVERFLOW);  // (no room left for a box)
}

void install() {
    if (!AddVectoredExceptionHandler(1, on_first_chance)) qilin::rt::fatal("the host refused an exception handler");
    SetUnhandledExceptionFilter(on_exception);
    ULONG guarantee = 0x10000;  // room to report a used-up stack (this thread's; each guest thread's: the machine's)
    SetThreadStackGuarantee(&guarantee);
}

// The host's return addresses from here, innermost first.
size_t capture_frames(uintptr_t* frames, size_t room) {
    void* raw[62];
    const USHORT count = RtlCaptureStackBackTrace(1, static_cast<DWORD>(std::min<size_t>(room, std::size(raw))), raw, nullptr);
    for (USHORT i = 0; i < count; ++i) frames[i] = reinterpret_cast<uintptr_t>(raw[i]);
    return count;
}

#else

void on_signal(int signal, siginfo_t* info, void* context) {
    // (A page the runtime protected on purpose: its to resolve, and the access is made again when this returns. Which
    // access it was the signal doesn't say portably: resolve is told a write.)
    if (uint32_t guest = 0; (signal == SIGSEGV || signal == SIGBUS) && to_guest(reinterpret_cast<uintptr_t>(info->si_addr), guest) && resolve(guest, true))
        return;
    begin_report();
    describe(signal == SIGSEGV || signal == SIGBUS ? "an access"
             : signal == SIGILL                     ? "the host met an instruction it can't run"
             : signal == SIGABRT                    ? "the program was aborted (a check in one of the libraries it uses failed)"
             : signal == SIGTRAP                    ? "a check in host code failed"
                                                    : "an arithmetic fault in host code",
             reinterpret_cast<uintptr_t>(info->si_addr), signal == SIGSEGV || signal == SIGBUS);
    describe_host(signal, info, context);
#if defined(QILIN_HAS_BACKTRACE)
    void* raw[256];
    const int count = backtrace(raw, 256);
    uintptr_t frames[256];
    for (int i = 0; i < count; ++i) frames[i] = reinterpret_cast<uintptr_t>(raw[i]);
    print_guest_stack(frames, static_cast<size_t>(count));
#endif
    end_report(false);
}

size_t capture_frames([[maybe_unused]] uintptr_t* frames, [[maybe_unused]] size_t room) {
#if defined(QILIN_HAS_BACKTRACE)
    void* raw[62];
    const int count = backtrace(raw, static_cast<int>(std::min<size_t>(room, std::size(raw))));
    for (int i = 0; i < count; ++i) frames[i] = reinterpret_cast<uintptr_t>(raw[i]);
    return count > 0 ? static_cast<size_t>(count) : 0;
#else
    return 0;
#endif
}

void install() {
    // The handler on a stack of its own (SA_ONSTACK): a used-up stack is then reported, where it had no room to run and
    // the program ended without a word. This thread's here; each guest thread's is thread_host.cpp's.
    alignas(16) static char main_stack[256 * 1024];
    stack_t alternate{};
    alternate.ss_sp = main_stack;
    alternate.ss_size = sizeof main_stack;
    if (sigaltstack(&alternate, nullptr) != 0) qilin::rt::log("tokyobus: no signal stack for this thread: a used-up stack won't be reported");
    struct sigaction action {};
    action.sa_sigaction = on_signal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&action.sa_mask);
    for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP}) sigaction(signal, &action, nullptr);
}

#endif

// An exception nothing caught (a std::bad_alloc, a container's range check, a path the standard library couldn't
// convert): what it says, where the thread was, and the end, where the C++ runtime alone would end the program without
// a word in the log.
[[noreturn]] void on_terminate() {
    begin_report();
    std::string what = "an error nothing caught (std::terminate)";
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::bad_alloc&) {
            what = "the computer has no memory left for the game: close other programs, or lower the render resolution in the settings";
        } catch (const std::exception& x) {
            what = std::string("an exception nothing caught: ") + x.what();
        } catch (...) {
            what = "an exception nothing caught";
        }
    }
    describe(what.c_str(), 0, false);
    uintptr_t frames[62];
    print_guest_stack(frames, capture_frames(frames, std::size(frames)));
    end_report();
}

}  // namespace

void report_uncaught() { std::set_terminate(on_terminate); }

void report_stop(const char* what) {
    begin_report();
    describe(what, 0, false);
    uintptr_t frames[62];
    print_guest_stack(frames, capture_frames(frames, std::size(frames)));
    end_report();
}

void report_faults(const FaultContext& context) {
    g_context = context;
    g_guest_base = reinterpret_cast<uintptr_t>(context.guest_base);
    g_by_host.clear();
    g_by_host.reserve(context.functions.size());
    for (const qilin::rt::ee::FunctionEntry& f : context.functions) g_by_host.push_back({reinterpret_cast<uintptr_t>(f.fn), f.address});
    std::ranges::sort(g_by_host, {}, &HostFunction::host);
    g_starts.clear();
    g_starts.reserve(context.functions.size());
    for (const qilin::rt::ee::FunctionEntry& f : context.functions) g_starts.push_back(f.address);
    std::ranges::sort(g_starts);
    install();
    g_installed = true;
}

bool faults_handled() { return g_installed; }

uint32_t lifted_function_at(uint32_t address) {
    const auto it = std::ranges::upper_bound(g_starts, address);
    return it == g_starts.begin() ? 0 : *std::prev(it);
}

uint32_t host_page_size() {
    static const uint32_t size = [] {
#if defined(_WIN32)
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        return static_cast<uint32_t>(info.dwPageSize);
#else
        return static_cast<uint32_t>(sysconf(_SC_PAGESIZE));
#endif
    }();
    return size;
}

namespace {
bool protect_read_only(uint64_t from, uint64_t to, bool read_only) {
    void* const at = g_context.guest_base + from;
#if defined(_WIN32)
    DWORD old = 0;
    return VirtualProtect(at, static_cast<SIZE_T>(to - from), read_only ? PAGE_READONLY : PAGE_READWRITE, &old) != 0;
#else
    return mprotect(at, static_cast<size_t>(to - from), read_only ? PROT_READ : PROT_READ | PROT_WRITE) == 0;
#endif
}
}  // namespace

void guest_protect_writes(uint64_t from, uint64_t to) {
    if (!protect_read_only(from, to, true))
        qilin::rt::fatal("the host refused to make guest pages %08llx to %08llx read-only", static_cast<unsigned long long>(from), static_cast<unsigned long long>(to));
}

void guest_protect(uint64_t from, uint64_t to, bool access) {
    void* const at = g_context.guest_base + from;
#if defined(_WIN32)
    DWORD old = 0;
    if (!VirtualProtect(at, static_cast<SIZE_T>(to - from), access ? PAGE_READWRITE : PAGE_NOACCESS, &old))
        qilin::rt::fatal("the host refused to make guest pages %08llx to %08llx %s (error %lu)", static_cast<unsigned long long>(from), static_cast<unsigned long long>(to),
                         access ? "readable" : "unreadable", static_cast<unsigned long>(GetLastError()));
#else
    if (mprotect(at, static_cast<size_t>(to - from), access ? PROT_READ | PROT_WRITE : PROT_NONE) != 0)
        qilin::rt::fatal("the host refused to make guest pages %08llx to %08llx %s", static_cast<unsigned long long>(from), static_cast<unsigned long long>(to),
                         access ? "readable" : "unreadable");
#endif
}

void run_above_background() {
#if defined(_WIN32)
    if (!qilin::host::priorities_raised()) return;
    if (!SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS))
        qilin::rt::log("tokyobus: the process's priority stays normal (error %lu)", static_cast<unsigned long>(GetLastError()));
#else
    (void)qilin::host::raise_this_thread(qilin::host::ThreadRole::game);
#endif
}

void use_fine_timers() {
#if defined(_WIN32)
    const char* e = std::getenv("TOKYOBUS_FINE_TIMER");
    if (e && std::strcmp(e, "0") == 0) return;
    // (Windows 11 lets a process with no window in sight keep the coarse tick despite the request, unless told not to.)
#if defined(PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)
    PROCESS_POWER_THROTTLING_STATE state{};
    state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    state.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    state.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);  // (older systems: no matter)
#endif
    if (timeBeginPeriod(1) != TIMERR_NOERROR)
        qilin::rt::log("tokyobus: the system kept its timer at its usual tick (about 16 ms): waits may wake late");
#endif
}

}  // namespace tokyobus
