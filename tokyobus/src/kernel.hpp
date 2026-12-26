// The EE kernel, natively: its system calls (by number, kernel_syscalls.cpp), threads and semaphores (thread.hpp's
// scheduler), interrupt handlers (INTC causes and DMAC channels) and alarms, run as guest functions, and the clock
// thread that makes the vertical blank (59.94 Hz, NTSC; or a display's pace, set_vblank_hz), the timers' interrupts and
// the alarms happen.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "machine.hpp"
#include "thread.hpp"

namespace tokyobus::kernel {

// Guest memory the kernel keeps for itself (below the game's 0x100000): the interrupt handlers' stack, and the
// arguments SetupThread hands the game.
inline constexpr uint32_t kIrqStackTop = 0x0007F000;
inline constexpr uint32_t kIrqStackSize = 0x8000;
inline constexpr uint32_t kThreadContextBytes = 0x2A0;  // kept at the top of a thread's stack, as the kernel does

// The syscall instruction (Bus::syscall): v1 is the number (negative: the interrupt-context variant).
void syscall(Cpu& cpu, uint32_t pc);
// A point where the running thread can be interrupted (a hardware register access): delivers what is pending.
// One relaxed load when nothing is.
void delivery_point(Cpu& cpu);
// Bus::attend: a lifted loop's back-edge (at `pc`) while qilin::rt::ee::g_attention is set. Delivers as delivery_point
// does (nothing in a handler or with the guest's interrupts off), and counts the delivery by `pc`.
void loop_attend(Cpu& cpu, uint32_t pc);
// For the natives of functions that only wait (game_waits.cpp): the calling guest thread, whose code would spin there,
// sleeps until `done(cpu)` (null: never; else something the vertical blank or an interrupt brings) or the now_ns() time
// `until`. It wakes a little before the time, or the next blank, by what this computer's wakes have been late
// (wake_margin.hpp), and waits for the rest awake. Interrupts that come while it sleeps are the clock thread's to
// deliver, at once; it looks at `done` after each delivery and at every vertical blank. Once `done` was true the wait is
// over, even if it no longer is when the thread wakes (tbg1's flag stands for 1.4 ms): the caller doesn't look again.
// The thread keeps the core, as a spinning one does, but for a better one a handler makes ready.
// `pc` names the wait where an interrupt was pending already (loop_attend).
void idle_wait(Cpu& cpu, uint32_t pc, int64_t until, bool (*done)(const Cpu&));
// Whether lifted loops' back-edges are delivery points (TOKYOBUS_LOOP_CHECKS=0: off; tests).
void set_loop_checks(bool on);
// di/ei and the Status register's interrupt enable (EIE).
void set_interrupts_enabled(bool on);
bool interrupts_enabled();

// The interrupt handlers' Cpu (a handler's kernel calls are the i-variants whatever they were called as).
bool in_interrupt(const Cpu& cpu);
// The calling host thread runs at the interrupt's level: an interrupt or alarm handler (on the clock thread, or alongside
// a guest thread), or the kernel's own work at the vertical blank (SetVSyncFlag's CSR).
bool at_interrupt_level();

// Starts the game: the first thread (id 1, priority 0) at the boot image's entry, with argv, on a host thread of its
// own; the clock thread. Returns at once; wait_exit() waits for the game to end (Exit, or a fatal).
void boot(const BootImage& image, const std::vector<std::string>& argv);
int wait_exit();
void request_exit(int code);  // Exit / LoadExecPS2 of nothing / the window closed

// The vertical blanks' rate ([performance] frame_rate: the console's 59.94 Hz, or a display's near 60 Hz). A rate
// outside 50-65 Hz (a display's refresh not known, a mistake) leaves the console's. Takes effect from the next blank.
// Returns the rate now in use.
double set_vblank_hz(double hz);
double vblank_hz();

// The clock thread alone (tests: interrupts and alarms without booting a game).
void start_clock();
void stop_clock();

// Counts for the report and the tests.
struct Stats {
    uint64_t vblanks = 0, interrupts = 0, lent = 0, syscalls = 0, iop_lent = 0;
    // Vertical blanks raised 2 ms or more after their time (the clock thread held up), of them a whole period or more
    // (a frame's deadline missed), and the latest (machine ns).
    uint64_t idle_waits = 0;  // idle_wait's calls that slept, and how long in all (machine ns)
    int64_t idle_ns = 0;
    uint64_t late_vblanks = 0, missed_vblanks = 0;
    int64_t latest_vblank_ns = 0;
    // The handler calls counted in interrupts: by INTC cause (intc::Cause) and DMAC channel, and the alarms.
    uint64_t intc_calls[15] = {}, dmac_calls[10] = {}, alarm_calls = 0;
    // Deliveries at lifted loops' back-edges (loop_attend), and the loops with the most (the branch's address), the
    // ones not told apart (the table full).
    struct LoopCount {
        uint32_t pc = 0;
        uint64_t n = 0;
    };
    static constexpr unsigned kTopLoops = 8;
    uint64_t loop_delivered = 0, loop_other = 0;
    LoopCount loops[kTopLoops] = {};
};
Stats stats();

// For tests: the handlers and alarms forgotten.
void reset_for_tests();

// --- between kernel.cpp and kernel_syscalls.cpp ---------------------------------------------------------------------

void set_boot_args(const std::vector<std::string>& argv);
// A kernel call's name by its number for TOKYOBUS_TRACE's file (trace::set_call_namer), or nullptr.
const char* syscall_trace_name(uint32_t key);
uint64_t syscall_count();
int32_t add_handler(bool dmac, unsigned cause, uint32_t fn, int32_t next, uint32_t arg, uint32_t gp);
int32_t remove_handler(bool dmac, unsigned cause, int32_t id);
int32_t enable_handler(bool dmac, unsigned cause, int32_t id, bool on);
int32_t set_alarm(uint32_t hsyncs, uint32_t fn, uint32_t arg, uint32_t gp);
int32_t release_alarm(int32_t id);
void set_vsync_flag(uint32_t flag, uint32_t csr);
void set_gs_imr(uint64_t imr);
uint64_t gs_imr();

}  // namespace tokyobus::kernel
