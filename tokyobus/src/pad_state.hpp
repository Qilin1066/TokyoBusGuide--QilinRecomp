// The DualShock 2 as the game reads it: its controls, buttons, pressures and PadState. Apart from settings.hpp
// so the wheel's headers (pad_wheel.hpp, settings_wheel.hpp) can use it without including the settings.
#pragma once

#include <array>
#include <cstdint>

namespace tokyobus {

// ---- The DualShock 2 ----

// Its controls, and its sticks' four directions as keys can press them (a controller's own sticks move the
// DualShock's sticks as they are).
enum Control : unsigned {
    kCtlCross, kCtlCircle, kCtlSquare, kCtlTriangle, kCtlL1, kCtlR1, kCtlL2, kCtlR2, kCtlL3, kCtlR3, kCtlStart, kCtlSelect,
    kCtlUp, kCtlDown, kCtlLeft, kCtlRight,
    kCtlLeftUp, kCtlLeftDown, kCtlLeftLeft, kCtlLeftRight,
    kCtlRightUp, kCtlRightDown, kCtlRightLeft, kCtlRightRight,
    kCtlMute,  // the program's own: the sound off and on, its volume kept (nothing presses it until the player chooses)
    kCtlScreenshot,  // and the picture to a file, as F12 does
    kControlCount
};
inline constexpr unsigned kButtonCount = kCtlLeftUp;  // the controls before the stick directions
const char* control_name(Control c);   // as the file names it: "l2"
const char* control_label(Control c);  // as the menu shows it: "L2"

// The DualShock 2's buttons as the console's pad library reports them: the 16-bit word of a pad's report, bit by bit
// (the wire sends it inverted, 0 for pressed: the pad service (part G) inverts PadState::buttons for the game).
enum Ps2Button : uint16_t {
    kPs2Select = 1u << 0, kPs2L3 = 1u << 1, kPs2R3 = 1u << 2, kPs2Start = 1u << 3,
    kPs2Up = 1u << 4, kPs2Right = 1u << 5, kPs2Down = 1u << 6, kPs2Left = 1u << 7,
    kPs2L2 = 1u << 8, kPs2R2 = 1u << 9, kPs2L1 = 1u << 10, kPs2R1 = 1u << 11,
    kPs2Triangle = 1u << 12, kPs2Circle = 1u << 13, kPs2Cross = 1u << 14, kPs2Square = 1u << 15,
};
// The pressure-sensitive buttons' places in PadState::pressure: the order of the report's pressure bytes (DualShock 2
// in its analog mode with pressures on).
enum Ps2Pressure : unsigned {
    kPressRight, kPressLeft, kPressUp, kPressDown, kPressTriangle, kPressCircle, kPressCross, kPressSquare,
    kPressL1, kPressR1, kPressL2, kPressR2, kPressureCount
};

// The DualShock 2 as the game reads it, made from the host's input by compose().
struct PadState {
    uint16_t buttons = 0;  // Ps2Button bits, 1 = pressed (active high; the wire's word is ~buttons)
    // The sticks, 0-255 each way, 128 the middle; x to the right, y down (the console's).
    uint8_t right_x = 128, right_y = 128, left_x = 128, left_y = 128;
    // How hard each pressure-sensitive button is pressed, 0-255 (Ps2Pressure order). The host's buttons are digital,
    // so a button pressed is 255; a control bound to a trigger (pad:LT, pad:RT) takes the trigger's pull, so that a
    // pedal can be held part way.
    std::array<uint8_t, kPressureCount> pressure{};
    bool operator==(const PadState&) const = default;
};

}  // namespace tokyobus
