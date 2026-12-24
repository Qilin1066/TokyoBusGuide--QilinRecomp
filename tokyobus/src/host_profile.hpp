// TOKYOBUS_PROFILE's host threads: the runtime's own threads (the vertical blank's, the renderer's, the sound's)
// sampled by their host call stacks: every millisecond a registered thread is stopped for a moment, its stack walked,
// and the functions on it counted. The report (in the log at the end) names each thread's commonest functions, by its
// own time and by the time under it: where its frame goes, our code's or the driver's.
//
// Windows on x64 only, where the system unwinds a stopped thread's stack itself (elsewhere nothing is sampled). Names
// come from the program's symbols (DbgHelp): built with TOKYOBUS_HOST_SYMBOLS (MSVC, part I's 40-game) they are every
// function's; without, a function is its module and offset.
//
// TOKYOBUS_PROFILE=1 samples the whole run; TOKYOBUS_PROFILE=<first blank>-<last blank> only between those vertical
// blanks (as TOKYOBUS_TRACE); TOKYOBUS_PROFILE_LINES adds source lines.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <string>

namespace tokyobus {

// The calling thread sampled from now on, under `name` (only when TOKYOBUS_PROFILE is set).
void profile_host_thread(const char* name);
// The vertical blank's thread at each blank (the window of blanks sampled).
void profile_vblank(uint64_t blank);
// The report, into the log (at the program's end).
void host_profile_report();
// The process's CPU time so far, user and system, every thread (seconds; -1 if the system won't say): the end of a run.
double process_cpu_seconds();
// A host function's name and source line by an address in it ("" where there are no symbols for it): fault.cpp's.
std::string host_place(uintptr_t pc);

}  // namespace tokyobus
