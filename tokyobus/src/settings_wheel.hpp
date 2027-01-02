// The steering wheel's settings: the [wheel] section of tokyobus.ini (docs/wheels.md). Kept apart from settings.hpp
// (part A's) so either can change without the other; settings.cpp hands the section's lines here:
//     parse:  a line in [wheel]  ->  set_wheel_setting(s.wheel, key, value, error)
//     write:  settings_text      ->  "[wheel]\n" + wheel_settings_text(s.wheel)
// (and `WheelSettings wheel;` in Settings). The F1 menu's Wheel page is menu_wheel.hpp.
//
// Any device can do anything: the wheel's axis, each pedal, each button (a shifter's gates, a handbrake, a button
// box) is a WheelBinding naming its device by SDL's GUID, so a wheel and pedals and a shifter on three USB plugs
// work together, and survive replugging.
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

#include "pad_wheel.hpp"

namespace tokyobus {

// Where an input comes from.
struct WheelBinding {
    enum class Kind { none, button, axis, hat };
    Kind kind = Kind::none;
    std::string device;  // the joystick's GUID (SDL_GUIDToString)
    std::string name;    // the device's name when bound, to show
    int index = 0;       // the button, axis or hat number
    int value = 0;       // an axis as a button: +1 or -1 (0 for an axis read as one); a hat: its SDL_HAT_* bit

    bool empty() const { return kind == Kind::none; }
    std::string text() const;  // the file's: "none", "button:<guid>:3", "axis:<guid>:1:0", "hat:<guid>:0:1"
    static WheelBinding parse(std::string_view text);  // none for anything that isn't one
    std::string describe() const;                      // the menu's: "Axis 2 on Logitech G29"
    bool operator==(const WheelBinding&) const = default;
};

// A pedal: its axis and its calibration (readings -1..1; rest == full: not calibrated, then the reading when the
// device is first seen is taken as released and the far end of the axis as floored).
struct PedalSettings {
    WheelBinding axis;
    float rest = 0.0f, full = 0.0f;
    unsigned deadzone_low = 3, deadzone_high = 3;  // percent of the travel
    unsigned gentle = 0;  // 0 as the pedal has it, to 100: light presses much lighter, the floor where it was (steering.hpp)
    bool calibrated() const { return rest != full; }
    bool operator==(const PedalSettings&) const = default;
};

// The controls a wheel's buttons can press: the DualShock's 16 (settings.hpp's Control order, kCtlCross..
// kCtlRight), then the Driving Force's two extra buttons (tbg2: its gear paddles).
inline constexpr unsigned kWheelButtonCount = 18;
const char* wheel_button_name(unsigned i);   // as the file names it: "cross", ..., "extra1", "extra2"
const char* wheel_button_label(unsigned i);  // as the menu shows it

struct WheelSettings {
    bool enabled = true;  // off: no wheel at all (the games play with the pad)
    // The steering: an axis (absolute, with lock-to-lock stops), or MOZA's physical angle (MOZA_SDK.dll, Windows).
    WheelBinding steering;        // empty: the first controller SDL calls a wheel, its axis 0
    std::string angle_source = "axis";  // axis | moza
    std::string moza_sdk;         // empty: MOZA_SDK.dll beside the program
    float rotation = 900.0f;      // degrees the axis spans lock to lock (the wheel's own setting)
    float steering_range = 540.0f;  // degrees of wheel, lock to lock, for the game's full lock
    float steering_deadzone = 0.0f; // degrees around the centre
    float steering_centre = 0.0f;   // the axis reading at the centre (calibration)
    bool steering_invert = false;
    // The pedals: two axes (split), or one axis for both (combined: `accelerator` is the axis, its `full` the
    // accelerator's end, its `rest` the middle).
    bool combined_pedals = false;
    PedalSettings accelerator, brake;
    std::array<WheelBinding, kWheelButtonCount> buttons;  // empty: the wheel's own default (below)
    bool default_buttons = true;  // the steering device's buttons 0-11 as cross, square, circle, triangle, R1, L1,
                                  // R2, L2, select, start, R3, L3 and its hat as the D-pad, where not bound
    // Force feedback (SDL haptics on the steering device).
    bool force_feedback = true;
    unsigned force_strength = 70;  // percent
    unsigned centring = 30;        // percent: the centring spring (tbg1 always; tbg2 when the game has none playing)
    unsigned damper = 10;          // percent
    bool game_forces = true;       // tbg2: the game's own effects through LGDEV
    bool force_invert = false;
    // tbg2: lgdev (the game's own wheel support) or pad (the wheel as the DualShock, as in tbg1).
    std::string tbg2_mode = "lgdev";
    WheelPadMapping pad;           // tbg1, and tbg2 in pad mode

    ForceSettings force() const;
    bool operator==(const WheelSettings&) const = default;
};

// One [wheel] key of tokyobus.ini: false, with `error`, for an unknown key or a bad value (the setting unchanged).
bool set_wheel_setting(WheelSettings& s, std::string_view key, std::string_view value, std::string& error);
// The [wheel] section's lines (key = value, with comments), without the header.
std::string wheel_settings_text(const WheelSettings& s);

}  // namespace tokyobus
