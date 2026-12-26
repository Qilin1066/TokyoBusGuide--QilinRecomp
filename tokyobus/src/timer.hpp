// The EE's four timers (0x10000000, 0x10000800, 0x10001000, 0x10001800: Tn_COUNT +0, Tn_MODE +0x10, Tn_COMP +0x20,
// Tn_HOLD +0x30 for timers 0 and 1) and the machine's clock.
//
// The counters are not stepped: a counter's value is computed from the host's clock when it is read (BUSCLK
// 147.456 MHz, /16, /256, or the NTSC HBLANK at 15734.26 Hz). Compare and overflow interrupts are found by the clock
// thread (kernel.cpp), which asks for the time of the next one (next_event_ns) and has the events since the last
// look raised (poll), every pass counted with the first one's time (intc::raise_events). Gating (MODE bits 2-5
// with GATE on) is not used by the games and stops the game.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>

namespace tokyobus {

// Nanoseconds since the machine started (a steady clock; TOKYOBUS_SPEED times as fast, dev_clock.hpp), without the time
// the computer slept (or the process was held for seconds); and the clock rates.
int64_t now_ns();
// Whether it has slept since the last call (the window's thread asks now and then).
bool computer_slept();
void set_host_clock_for_tests(int64_t (*clock)());  // (null: the host's own again)
inline constexpr double kBusClock = 147456000.0;
inline constexpr double kEeClock = 294912000.0;
inline constexpr double kHblankHz = 15734.264;        // NTSC: 525 lines at 29.97 frames per second
inline constexpr double kVblankHz = 59.94005994;      // NTSC fields per second
}  // namespace tokyobus

namespace tokyobus::timer {

uint32_t read(uint32_t address);           // address & 0x1FFF, within 0x10000000-0x10001FFF
void write(uint32_t address, uint32_t value);
bool handles(uint32_t address);            // a timer register

// The now_ns() time timer `n`'s count first reads `count` or more: now when it does; INT64_MAX when it never will (it is
// stopped, or starts again from 0 before that).
int64_t reaches_ns(unsigned n, uint32_t count);

// The next compare/overflow event of a timer with its interrupt enabled, in now_ns() time; INT64_MAX for none.
int64_t next_event_ns();
// Raises (intc) the timers' events up to `now`.
void poll(int64_t now);

// A timer's MODE, COMP and counting rate (Hz), for the run's end line.
struct State {
    uint32_t mode = 0, comp = 0;
    double rate = 0;
};
State state(unsigned n);

void reset();

}  // namespace tokyobus::timer
