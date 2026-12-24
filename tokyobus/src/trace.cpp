// TOKYOBUS_TRACE (trace.hpp says what it records): the start, the window of vertical blanks, and the file.
#include "trace.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <time.h>
#endif

#include "frame_tools.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::trace {

namespace {

uint64_t g_first = 0, g_last = 0;
std::atomic<bool> g_written{false};
std::mutex g_names_mutex;
std::map<std::string, uint32_t> g_names;  // (numbered from 1)
const char* (*g_namer)(uint32_t) = nullptr;

}  // namespace

void start() {
    const char* const asked = std::getenv("TOKYOBUS_TRACE");
    if (!asked || !*asked) return;
    // Whole numbers only: "10-20x" or "abc-20" were taken as something else than asked (strtoull stops quietly).
    const std::string_view text = asked;
    const size_t dash = text.find('-');
    if (dash == text.npos || !frame_tools::number(text.substr(0, dash), g_first) ||
        !frame_tools::number(text.substr(dash + 1), g_last) || g_last <= g_first)
        qilin::rt::fatal("TOKYOBUS_TRACE is <first blank>-<last blank>, the last after the first (it is \"%s\")", asked);
    g_buffer.capacity = uint64_t{8} << 20;
    if (const char* const events = std::getenv("TOKYOBUS_TRACE_EVENTS")) {
        // (0 recorded nothing; a number past memory ended the program with an exception nobody caught.)
        if (!frame_tools::number(events, g_buffer.capacity) || g_buffer.capacity == 0 || g_buffer.capacity > (uint64_t{1} << 28))
            qilin::rt::fatal("TOKYOBUS_TRACE_EVENTS=%s: a number of events, 1 to %llu", events, static_cast<unsigned long long>(uint64_t{1} << 28));
    }
    g_buffer.events = new Event[g_buffer.capacity];  // (its pages are touched only as events fill it)
    g_buffer.start = std::chrono::steady_clock::now();
    qilin::rt::log("trace: vertical blanks %llu to %llu, at most %llu events, to trace.bin", static_cast<unsigned long long>(g_first), static_cast<unsigned long long>(g_last),
                   static_cast<unsigned long long>(g_buffer.capacity));
}

void set_call_namer(const char* (*namer)(uint32_t key)) { g_namer = namer; }

void at_vblank(uint64_t blank) {
    if (!g_buffer.events || g_written.load(std::memory_order_relaxed)) return;
    // From the first blank on (a run that starts past it, or blank 0, which is never counted, still records), to the last.
    if (blank >= g_first && blank < g_last) g_buffer.on.store(true, std::memory_order_relaxed);
    note(Kind::Vblank, 0, static_cast<uint32_t>(blank));
    if (blank >= g_last && g_buffer.on.exchange(false, std::memory_order_relaxed)) {
        // (On a thread of its own, a moment later: an event begun just before the stop is then in place. A system
        // that refuses the thread: the run's end writes it (main.cpp), not an exception ending the clock thread.)
        try {
            std::thread([] {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                write();
            }).detach();
        } catch (const std::system_error& e) {
            qilin::rt::log("trace: the writer's thread can't be started (%s); trace.bin is written at the run's end", e.what());
        }
    }
}

uint64_t thread_cpu_ns() {
#if defined(_WIN32)
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) return 0;
    const auto ticks = [](const FILETIME& f) { return (uint64_t{f.dwHighDateTime} << 32) | f.dwLowDateTime; };
    return (ticks(kernel) + ticks(user)) * 100;
#else
    timespec t{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return static_cast<uint64_t>(t.tv_sec) * 1000000000u + static_cast<uint64_t>(t.tv_nsec);
#endif
}

uint32_t name(const char* text) {
    const std::lock_guard lock(g_names_mutex);
    return g_names.try_emplace(text, static_cast<uint32_t>(g_names.size() + 1)).first->second;
}

void write() {
    if (!g_buffer.events || g_written.exchange(true)) return;
    g_buffer.on.store(false, std::memory_order_relaxed);
    const uint64_t taken = g_buffer.next.load();
    const uint64_t count = std::min(taken, g_buffer.capacity);
    std::FILE* f = std::fopen("trace.bin", "wb");
    if (!f) {
        qilin::rt::log("trace: trace.bin couldn't be written");
        return;
    }
    // The names: the calls' (space 0: a syscall's number, or kRpc | a service's id) and the table's (space 1).
    struct Named {
        uint32_t space, key;
        std::string text;
    };
    std::vector<Named> named;
    std::set<uint32_t> calls;
    for (uint64_t i = 0; i < count; ++i)
        if (g_buffer.events[i].kind == Kind::Enter) calls.insert(g_buffer.events[i].key);
    for (const uint32_t key : calls) {
        const char* n = g_namer ? g_namer(key) : nullptr;
        if (n) named.push_back({0, key, n});
        else if (key & kRpc) named.push_back({0, key, "service " + std::to_string(key & ~kRpc)});
        else named.push_back({0, key, "syscall " + std::to_string(key)});
    }
    {
        const std::lock_guard lock(g_names_mutex);
        for (const auto& [text, number] : g_names) named.push_back({1, number, text});
    }
    const auto put32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    const auto put64 = [f](uint64_t v) { std::fwrite(&v, 8, 1, f); };
    std::fwrite("TBGTRACE", 1, 8, f);
    put32(1);  // (the format's version)
    put32(static_cast<uint32_t>(named.size()));
    put64(count);
    put64(taken - count);  // (events lost to a full buffer)
    for (const Named& n : named) {
        put32(n.space), put32(n.key), put32(static_cast<uint32_t>(n.text.size()));
        std::fwrite(n.text.data(), 1, n.text.size(), f);
    }
    std::fwrite(g_buffer.events, sizeof(Event), count, f);
    std::fclose(f);
    qilin::rt::log("trace: %llu events written to trace.bin (%llu lost to a full buffer)", static_cast<unsigned long long>(count),
                   static_cast<unsigned long long>(taken - count));
}

}  // namespace tokyobus::trace
