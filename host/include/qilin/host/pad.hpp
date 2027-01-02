// The player's pad, as the host layer reports it (display.hpp).
#pragma once

#include <cstdint>

#include "qilin/host/analog.hpp"

namespace qilin::host {

// The pad's buttons, by an Xbox pad's names (any SDL gamepad maps onto them).
// The left stick counts as the D-pad past half way. The keyboard is read
// key by key (key_down), for the game's settings to bind.
enum PadButton : uint32_t {
    kPadUp = 1u << 0, kPadDown = 1u << 1, kPadLeft = 1u << 2, kPadRight = 1u << 3,
    kPadA = 1u << 4, kPadB = 1u << 5, kPadX = 1u << 6, kPadY = 1u << 7,
    kPadStart = 1u << 8, kPadBack = 1u << 9, kPadGuide = 1u << 10,
    kPadClick = 1u << 11,  // the mouse's left button
    kPadLB = 1u << 12, kPadRB = 1u << 13,  // the shoulder buttons
    kPadLT = 1u << 14, kPadRT = 1u << 15,  // the triggers, past half way
    kPadL3 = 1u << 16, kPadR3 = 1u << 17,  // the sticks, pressed in
    // The right stick pushed one way, for the bindings (the pad's state has its axes; no button says these).
    kPadRStickUp = 1u << 18, kPadRStickDown = 1u << 19, kPadRStickLeft = 1u << 20, kPadRStickRight = 1u << 21,
    // The extra buttons some pads have: Share or Capture, the paddles on the back (P1 the upper
    // right one, as an Xbox Elite's are numbered), the touch pad pressed in.
    kPadMisc = 1u << 26, kPadP1 = 1u << 27, kPadP2 = 1u << 28, kPadP3 = 1u << 29, kPadP4 = 1u << 30, kPadTouchpad = 1u << 31,
};

// The menu's half-travel threshold, with a lower release point so jitter
// doesn't repeatedly activate a direction or trigger. SDL stick y grows down.
inline uint32_t analog_pad_buttons(int x, int y, int left_trigger, int right_trigger, bool stick_as_dpad,
                                   uint32_t previous) {
    const auto held = [previous](int value, PadButton bit) -> uint32_t {
        return axis_pressed(value, 50, (previous & bit) != 0) ? bit : 0u;
    };
    uint32_t buttons = held(left_trigger, kPadLT) | held(right_trigger, kPadRT);
    if (stick_as_dpad)
        buttons |= held(-x, kPadLeft) | held(x, kPadRight) | held(-y, kPadUp) | held(y, kPadDown);
    return buttons;
}

}  // namespace qilin::host
