// TOKYOBUS_SPEED=<n> (a development aid, headless runs only; docs/machine.md): the machine's clock runs n times as
// fast as the host's (1 to 8, digits with at most one decimal point; unset: 1). Everything the game times by goes
// with it: the vertical blanks, the EE's timers and COUNT, the kernel's alarms, the IOP's work (CD reads), the sound
// mixer's pace and the null card it plays to, and the picture clock TOKYOBUS_PRESS and TOKYOBUS_SHOT_AT count. So a
// scripted run reaches the same screens in a fraction of the time, as long as the host keeps up (the game's own
// frame pacing then shows as fewer flips per picture, not as a different game).
//
// Runtime code: no std::format.
#pragma once

#include <cstdlib>

#include "qilin/rt/report.hpp"

namespace tokyobus {

inline double clock_speed() {
    static const double speed = [] {
        const char* e = std::getenv("TOKYOBUS_SPEED");
        if (!e || !*e) return 1.0;
        // Digits with at most one decimal point (as TOKYOBUS_SECONDS's), 1 to 8.
        double v = 0, scale = 0;
        bool ok = true;
        for (const char* c = e; *c; ++c) {
            if (*c == '.' && scale == 0) scale = 1;
            else if (*c >= '0' && *c <= '9') scale ? (scale /= 10, v += (*c - '0') * scale) : (v = v * 10 + (*c - '0'));
            else ok = false;
        }
        if (!ok || v < 1.0 || v > 8.0) qilin::rt::fatal("TOKYOBUS_SPEED=%s: a speed from 1 to 8 (digits, at most one decimal point)", e);
        return v;
    }();
    return speed;
}

}  // namespace tokyobus
