// Room for a crash report on the calling thread: a used-up stack leaves its
// handler nothing to run on, and the program ends without a word. On Windows
// SetThreadStackGuarantee keeps `bytes` back for the exception filter; on the
// other systems the thread gets an alternate signal stack of its own (made
// once per thread and kept for its life: a stack the handler may still be
// running on is never freed), which a handler installed with SA_ONSTACK uses.
// Each thread that can crash calls it once at its start (the main thread
// through its program's crash set-up). False: not given, the thread's
// crashes are still reported unless it is the stack that ran out.
// Header-only; iOS reports signals its own way and gets nothing here.
#pragma once

#include <cstddef>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif !defined(QILIN_IOS)
#include <signal.h>
#include <cstdlib>
#endif

namespace qilin::host {

inline bool keep_crash_stack(std::size_t bytes = std::size_t{64} << 10) {
#if defined(_WIN32)
    ULONG reserve = static_cast<ULONG>(bytes);
    return SetThreadStackGuarantee(&reserve) != 0;
#elif !defined(QILIN_IOS)
    thread_local bool given = false;
    if (given) return true;
    // At least the system's minimum for a signal stack.
    if (bytes < static_cast<std::size_t>(MINSIGSTKSZ)) bytes = static_cast<std::size_t>(MINSIGSTKSZ);
    void* memory = std::malloc(bytes);  // (kept: the thread may crash at any moment of its life)
    if (!memory) return false;
    stack_t alternate{};
    alternate.ss_sp = memory;
    alternate.ss_size = bytes;
    if (sigaltstack(&alternate, nullptr) != 0) {
        std::free(memory);
        return false;
    }
    given = true;
    return true;
#else
    (void)bytes;
    return false;
#endif
}

}  // namespace qilin::host
