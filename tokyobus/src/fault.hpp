// When the host stops the process for a bad memory access (or anything else it would otherwise end silently for),
// say so: which guest address was touched, on which guest thread, and through which lifted functions the thread got
// there. Then stop, as for every other unknown (exit 70). The report goes where every other message does: the console
// and the log (report.hpp's crash_line). An exception nothing caught (std::terminate) is reported the same way.
//
// The functions are found from the host's return addresses: a lifted function is host code, so the table of lifted
// functions (kEeFunctions, the lifter's), sorted by host address, names the function each return address is in.
//
// The machine (part I) owns guest memory and the threads; it gives this file what it needs through FaultContext, so
// that nothing here depends on the machine's headers.
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "qilin/rt/ee.hpp"

namespace tokyobus {

struct FaultContext {
    // The guest's memory as the host maps it: guest address a is at guest_base + a, for a < guest_size (the machine's
    // reservation; 4 GiB when it reserves the EE's whole address space).
    uint8_t* guest_base = nullptr;
    uint64_t guest_size = 0;
    // The lifted functions (the lifter's kEeFunctions, any order).
    std::span<const qilin::rt::ee::FunctionEntry> functions;
    // A fault on a guest page the runtime made unreadable or read-only on purpose (the GS renderer tracking texture
    // memory written by the EE, say): resolve it and return true, and the access is made again. Null, or false: a
    // real fault. Called in the fault handler: async-signal-safe work only on Linux and macOS.
    bool (*resolve)(uint32_t guest_address, bool write) = nullptr;
    // Prints what the machine knows of the guest thread that faulted (its id, the last instruction to touch memory,
    // its registers) with qilin::rt::crash_line. May be null.
    void (*describe_thread)() = nullptr;
    // The host layer's account of a fault, into `out` (qilin/host/crash_report.hpp): on Windows `info` is the
    // EXCEPTION_POINTERS*, elsewhere the siginfo_t* of `signal` with its context. Null: left out.
    void (*describe_host)(int signal, const void* info, const void* context, char* out, size_t size) = nullptr;
};

// At the program's start: an uncaught exception reported (before the game's code is known).
void report_uncaught();
// A stop past any exception filter (Windows: std::abort, an invalid argument to the C library, a pure virtual call):
// reported as a fault is, with what it was, and the end.
[[noreturn]] void report_stop(const char* what);
// Windows: the process at above-normal priority (QILIN_PRIORITY=normal leaves it normal), as the Dreamcast ports run
// (their dreamcast/src/program.cpp), so that a busy machine's other programs (a build, say) don't take the processor
// from the game's threads (the guest's, the clock's, VIF1's, the GS's, the sound's) for long stretches. Threads that
// lower themselves (the pipeline cache's writer, the texture packs' reader) stay below the game's. Nothing elsewhere:
// raising a priority there needs privileges.
void run_above_background();
// Windows: the system's timer at 1 ms for the run (timeBeginPeriod), so that the clock thread's and the other threads'
// waits wake when asked, not at the default tick's next 15.6 ms (before anything else raised it, every vertical blank
// of the first 0.6 s came 17 to 30 ms late). TOKYOBUS_FINE_TIMER=0 leaves the tick as it is. Nothing elsewhere.
void use_fine_timers();
// Once guest memory and the lifted functions are known: the fault handlers installed. TOKYOBUS_DUMP=<address>[,...]
// (hex; a development aid) prints 96 bytes of guest memory at each address with a report.
void report_faults(const FaultContext& context);
bool faults_handled();
// The lifted function a guest address is in (its start), or 0 before the first.
uint32_t lifted_function_at(uint32_t address);
// The host's page size: the unit guest_protect works in.
uint32_t host_page_size();
// Guest pages [from, to) made inaccessible (false) or readable and writable again (true); or read-only. Stops the
// program if the host refuses.
void guest_protect(uint64_t from, uint64_t to, bool access);
void guest_protect_writes(uint64_t from, uint64_t to);

}  // namespace tokyobus
