// TOKYOBUS_PROFILE's host threads (host_profile.hpp says what it does).
#include "host_profile.hpp"

#include "qilin/rt/report.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#define TOKYOBUS_HOST_PROFILE 1
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace tokyobus {

namespace {

std::atomic<uint64_t> g_blank{0};
uint64_t g_first = 0, g_last = UINT64_MAX;  // the vertical blanks sampled between (TOKYOBUS_PROFILE=<first>-<last>)

bool asked() {
    static const bool on = [] {
        const char* const v = std::getenv("TOKYOBUS_PROFILE");
        if (!v) return false;
        unsigned long long a = 0, b = 0;
        char end = 0;
        // 1: the whole run; <first>-<last>: those vertical blanks. Anything else stops with the forms (a mistyped
        // range was taken silently as the whole run, a profile of the wrong scene).
        if (std::string_view(v) == "1") return true;
        if (std::sscanf(v, "%llu-%llu%c", &a, &b, &end) != 2 || b <= a)
            qilin::rt::fatal("TOKYOBUS_PROFILE=%s: give 1 (the whole run) or <first>-<last> vertical blanks, first < last", v);
        g_first = a, g_last = b;
        return true;
    }();
    return on;
}

#ifdef TOKYOBUS_HOST_PROFILE

constexpr int kDepth = 48;

struct HostThread {
    std::string name;
    HANDLE handle;
    bool ended = false;  // the thread has ended: its samples kept for the report, its handle closed
    uint64_t samples = 0;
    // Its processor time and the wall clock at its first sample in the window and at its last (100 ns units): how much of
    // a core it took, whatever its samples say (a sample finds a thread in a wait as readily as at work).
    uint64_t cpu_first = 0, cpu_last = 0, wall_first = 0, wall_last = 0;
    std::unordered_map<uint64_t, uint64_t> self;   // by address: the function it was in
    std::unordered_map<uint64_t, uint64_t> under;  // by address: a function on its stack (each address once a sample)
    std::unordered_map<uint64_t, uint64_t> from;   // by address: where the function it was in was called from
};

std::mutex g_mutex;
std::deque<HostThread> g_threads;
std::once_flag g_started;

// The return addresses on a stopped thread's stack, the innermost first (no memory is allocated: the thread may hold the
// heap's lock).
int walk(HANDLE thread, uint64_t (&pcs)[kDepth]) {
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (!GetThreadContext(thread, &c)) return 0;
    int n = 0;
    while (n < kDepth && c.Rip) {
        pcs[n++] = c.Rip;
        DWORD64 base = 0;
        PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
        if (!entry) {
            if (n > 1) break;  // (only the innermost may be a leaf function without unwinding data: past it, the walk is lost)
            c.Rip = *reinterpret_cast<const DWORD64*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        PVOID handler_data = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, entry, &c, &handler_data, &frame, nullptr);
    }
    return n;
}

void sample() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        const uint64_t blank = g_blank.load(std::memory_order_relaxed);
        if (blank < g_first || blank > g_last) continue;
        const std::lock_guard lock(g_mutex);
        for (HostThread& t : g_threads) {
            if (t.ended) continue;
            // (A guest thread's host thread ends at its exit, and a start makes a new one: an ended one was suspended
            // and walked every millisecond for the rest of the run, its handle never closed.)
            if (WaitForSingleObject(t.handle, 0) == WAIT_OBJECT_0) {
                CloseHandle(t.handle);
                t.handle = nullptr;
                t.ended = true;
                continue;
            }
            uint64_t pcs[kDepth];
            if (SuspendThread(t.handle) == static_cast<DWORD>(-1)) continue;
            const int n = walk(t.handle, pcs);
            ResumeThread(t.handle);
            if (!n) continue;
            FILETIME created, ended, kernel, user, now;
            if (GetThreadTimes(t.handle, &created, &ended, &kernel, &user)) {
                GetSystemTimeAsFileTime(&now);
                const auto ticks = [](const FILETIME& f) { return (uint64_t{f.dwHighDateTime} << 32) | f.dwLowDateTime; };
                t.cpu_last = ticks(kernel) + ticks(user), t.wall_last = ticks(now);
                if (!t.samples) t.cpu_first = t.cpu_last, t.wall_first = t.wall_last;
            }
            ++t.samples;
            ++t.self[pcs[0]];
            if (n > 1) ++t.from[pcs[1] - 1];
            for (int i = 0; i < n; ++i) {
                const uint64_t pc = i ? pcs[i] - 1 : pcs[i];  // (a return address is past its call)
                bool again = false;
                for (int j = 0; j < i && !again; ++j) again = pcs[j] == pcs[i];
                if (!again) ++t.under[pc];
            }
        }
    }
}

// A function's name by an address in it: its symbol, or its module and the offset there.
std::string name_of(uint64_t pc) {
    static const bool symbols = [] {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        return SymInitialize(GetCurrentProcess(), nullptr, TRUE) != FALSE;
    }();
    char buffer[sizeof(SYMBOL_INFO) + 512];
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
    symbol->SizeOfStruct = sizeof(SYMBOL_INFO), symbol->MaxNameLen = 511;
    DWORD64 offset = 0;
    char module_path[MAX_PATH] = "?";
    HMODULE module = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCSTR>(pc), &module))
        GetModuleFileNameA(module, module_path, MAX_PATH);
    const char* module_name = std::max(std::strrchr(module_path, '\\'), std::strrchr(module_path, '/'));
    module_name = module_name ? module_name + 1 : module_path;
    // The symbol only if the address is within it: past its size it is the nearest name before code that has none of its
    // own (the lifted code is built without symbols). A public symbol has no size: taken within 64 KiB.
    if (symbols && SymFromAddr(GetCurrentProcess(), pc, &offset, symbol)) {
        if (symbol->Size ? offset < symbol->Size : offset < 0x10000) return std::string(module_name) + "!" + symbol->Name;
    }
    char s[MAX_PATH + 32];
    std::snprintf(s, sizeof s, "%s+%llx", module_name, static_cast<unsigned long long>(pc - reinterpret_cast<uint64_t>(module)));
    // (Without symbols, the function's start, so a function's addresses count together.)
    DWORD64 base = 0;
    if (const PRUNTIME_FUNCTION entry = RtlLookupFunctionEntry(pc, &base, nullptr))
        std::snprintf(s, sizeof s, "%s+%llx", module_name, static_cast<unsigned long long>(base + entry->BeginAddress - reinterpret_cast<uint64_t>(module)));
    return s;
}

// The source line an address is from, after its function's name ("" without symbols for it).
std::string line_of(uint64_t pc) {
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof line;
    DWORD displacement = 0;
    name_of(pc);  // (symbols loaded)
    if (!SymGetLineFromAddr64(GetCurrentProcess(), pc, &displacement, &line) || !line.FileName) return name_of(pc);
    const char* file = std::max(std::strrchr(line.FileName, '\\'), std::strrchr(line.FileName, '/'));
    char s[64];
    std::snprintf(s, sizeof s, " %s:%lu", file ? file + 1 : line.FileName, static_cast<unsigned long>(line.LineNumber));
    return name_of(pc) + s;
}

void report(const char* what, const std::unordered_map<uint64_t, uint64_t>& by_address, uint64_t samples, size_t most, bool lines = false) {
    std::map<std::string, uint64_t> by_name;
    for (const auto& [pc, n] : by_address) by_name[lines ? line_of(pc) : name_of(pc)] += n;
    std::vector<std::pair<std::string, uint64_t>> top(by_name.begin(), by_name.end());
    std::ranges::sort(top, [](const auto& a, const auto& b) { return a.second > b.second; });
    for (size_t i = 0; i < top.size() && i < most; ++i)
        qilin::rt::log("profile:   %s %5.1f%% %s", what, 100.0 * static_cast<double>(top[i].second) / static_cast<double>(samples), top[i].first.c_str());
}

#endif

}  // namespace

void profile_host_thread([[maybe_unused]] const char* name) {
    if (!asked()) return;
#ifdef TOKYOBUS_HOST_PROFILE
    HANDLE handle = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &handle,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION | SYNCHRONIZE, FALSE, 0))
        return;
    {
        const std::lock_guard lock(g_mutex);
        HostThread& t = g_threads.emplace_back();
        t.name = name, t.handle = handle;
    }
    std::call_once(g_started, [] { std::thread(sample).detach(); });
#endif
}

std::string host_place([[maybe_unused]] uintptr_t pc) {
#ifdef TOKYOBUS_HOST_PROFILE
    return line_of(pc);
#else
    return {};
#endif
}

double process_cpu_seconds() {
#if defined(_WIN32)
    FILETIME created{}, ended{}, kernel_time{}, user_time{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel_time, &user_time)) return -1.0;
    const auto seconds = [](const FILETIME& f) {
        return static_cast<double>((static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 1e-7;  // 100 ns units
    };
    return seconds(kernel_time) + seconds(user_time);
#else
    rusage r{};
    if (getrusage(RUSAGE_SELF, &r) != 0) return -1.0;
    return static_cast<double>(r.ru_utime.tv_sec) + static_cast<double>(r.ru_stime.tv_sec) +
           (static_cast<double>(r.ru_utime.tv_usec) + static_cast<double>(r.ru_stime.tv_usec)) * 1e-6;
#endif
}

void profile_vblank(uint64_t blank) { g_blank.store(blank, std::memory_order_relaxed); }

void host_profile_report() {
#ifdef TOKYOBUS_HOST_PROFILE
    if (!asked()) return;
    const std::lock_guard lock(g_mutex);
    for (const HostThread& t : g_threads) {
        if (t.samples < 100) continue;
        const double core = t.wall_last > t.wall_first ? 100.0 * static_cast<double>(t.cpu_last - t.cpu_first) / static_cast<double>(t.wall_last - t.wall_first) : 0.0;
        qilin::rt::log("profile: host thread %s, %llu samples, %.0f%% of a core; by its own time, then by the time under each:", t.name.c_str(),
                       static_cast<unsigned long long>(t.samples), core);
        report("own  ", t.self, t.samples, 30);
        report("under", t.under, t.samples, 40);
        // TOKYOBUS_PROFILE_LINES: by source line too (its own time, and the calls a line makes).
        if (std::getenv("TOKYOBUS_PROFILE_LINES")) {
            report("line ", t.self, t.samples, 60, true);
            report("calls", t.under, t.samples, 80, true);
            report("from ", t.from, t.samples, 40, true);  // (the line that called where it was: an inlined operation's out-of-line part's caller)
        }
    }
#endif
}

}  // namespace tokyobus
