// Where the runtime's messages go, and how it stops.
//
// Everything goes to stderr and, once a log file is set, to it too: on
// Windows the game's console closes with it, so the file is what is left to
// read. `fatal` is how the runtime fails loudly: one message saying what
// was asked of it that it can't do, and the process ends with exit code 70.
//
// Runtime code: no std::format here (printf-style, checked by the compiler
// where it can).
#pragma once

#include <cstdio>

#if defined(__GNUC__) || defined(__clang__)
#define QILIN_PRINTF(format_index, first_argument) __attribute__((format(printf, format_index, first_argument)))
#else
#define QILIN_PRINTF(format_index, first_argument)
#endif

namespace qilin::rt {

// Which build this is: "<title> QilinRecomp <version> (<system> <processor>)", e.g. "Ridge Racer 7 QilinRecomp 0.16.4
// (Windows x86-64)", the system and processor those this file was compiled for. Said at once (the first line, before
// anything else is logged), again at the top of a log file set after it, and before every report of a stop (fatal's, and
// the fault reporter's through build_line), so that a log or a report pasted on its own says what produced it.
void set_build(const char* title, const char* version);

// That line ("" until set_build).
const char* build_line();

// Mirror the messages to `file` (open for writing; nullptr: stderr only). The build's line is its first.
void set_log_file(std::FILE* file);

// One line (the newline is added).
void log(const char* format, ...) QILIN_PRINTF(1, 2);

// One line from a crash handler: as log, but it waits only briefly for a line another thread is writing (the thread
// that holds the lock may be the one that crashed, and the program is ending either way).
void crash_line(const char* format, ...) QILIN_PRINTF(1, 2);

// The build's line and one line, then the end: exit code 70.
[[noreturn]] void fatal(const char* format, ...) QILIN_PRINTF(1, 2);
// Run once by fatal, after its message and before the end: what must still reach the disk (the settings changed a
// moment before, on the file writer's thread). It mustn't call fatal or wait for the thread that stopped.
void set_before_fatal_end(void (*before_end)());

// Where nobody sees stderr (an iPad's app; a Windows program started by a double click): `show` is given fatal's message
// and the build's line before the process ends (a message box). tell_stop gives it another stop's (the fault reporter's).
void set_fatal_hook(void (*show)(const char* message));
void tell_stop(const char* message);

}  // namespace qilin::rt
