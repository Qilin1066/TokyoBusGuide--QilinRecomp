// A steering wheel, as the games can use one (docs/wheels.md):
// - tbg2 knows Logitech's USB wheels through LGDEV.IRX (iop_lgdev.hpp): the wheel is presented there as a Driving
//   Force (device type 0x12) with its steering, two pedals, buttons, D-pad and force feedback.
// - tbg1 has no wheel driver: a wheel stands in for the DualShock 2 (apply_wheel_to_pad: steering on the left
//   stick, the pedals on two pressure-sensitive buttons). Also tbg2's option when its LGDEV is not wanted.
//
// WheelState is what the machine gives the IOP side each frame (beside PadState), made by the host's wheel input
// (pad_wheel_sdl.hpp) from any wheel, pedals and buttons (settings_wheel.hpp). The arithmetic the input and the
// force feedback use is here, free of SDL, for the tests.
//
// Runtime code: no std::format here.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "pad_state.hpp"

namespace tokyobus {

// The wheel as the game reads it.
struct WheelState {
    bool connected = false;
    float steering = 0.0f;     // -1 (the game's full left lock) to 1 (full right)
    float accelerator = 0.0f;  // 0 (released) to 1 (floored)
    float brake = 0.0f;
    // The Driving Force's buttons by the DualShock's names (Ps2Button bits, 1 = pressed); the D-pad bits are its
    // hat. `extra` bit 0 and bit 1: its two buttons past the DualShock's (tbg2 reads them: gear paddles).
    uint16_t buttons = 0;
    uint8_t extra = 0;
    bool operator==(const WheelState&) const = default;
};

// After the settings menu, what is held on the wheel stays out of the game until it is let go, each part by itself: a
// pedal whose rest isn't quite 0, or a button that sticks, held the whole wheel back for good. A pedal counts as let go
// under a tenth of its way, or once it has moved a quarter of it since; the steering near its middle, once it has moved
// likewise, and after a second at the most (where the wheel stands is where the bus is steered).
class WheelRelease {
public:
    void hold() { fresh_ = true; }  // the menu is open, or another window has the keyboard
    // The wheel as the game may have it. `seconds`: since the last call.
    WheelState pass(WheelState w, float seconds) {
        if (!w.connected) {
            fresh_ = false, held_ = WheelState{};
            steering_ = accelerator_ = brake_ = false;
            return w;
        }
        if (fresh_) fresh_ = false, held_ = w, steering_ = accelerator_ = brake_ = true, waited_ = 0;
        waited_ += seconds;
        const auto let_go = [](float now, float then, float rest) { return std::fabs(now) <= rest || std::fabs(now - then) >= 0.25f; };
        if (let_go(w.steering, held_.steering, 0.15f) || waited_ >= 1.0f) steering_ = false;
        if (let_go(w.accelerator, held_.accelerator, 0.10f)) accelerator_ = false;
        if (let_go(w.brake, held_.brake, 0.10f)) brake_ = false;
        held_.buttons = static_cast<uint16_t>(held_.buttons & w.buttons), held_.extra = static_cast<uint8_t>(held_.extra & w.extra);
        if (steering_) w.steering = 0;
        if (accelerator_) w.accelerator = 0;
        if (brake_) w.brake = 0;
        w.buttons = static_cast<uint16_t>(w.buttons & ~held_.buttons), w.extra = static_cast<uint8_t>(w.extra & ~held_.extra);
        return w;
    }
    // Whether the steering is still held back (the wheel's motor rests as long).
    bool steering_held() const { return fresh_ || steering_; }

private:
    WheelState held_;
    float waited_ = 0;
    bool fresh_ = false, steering_ = false, accelerator_ = false, brake_ = false;
};

// What the game's force effects (tbg2's LGDEV, LgDev::force) ask of the wheel's motor now, in the wheel's own
// strength (1 = all of it), positive turning it to the right:
// - `constant`: the effects that push (constant, ramp, periodic), added up at this moment;
// - `spring`: the condition effects (the game's centring spring): coefficient (force at full lock), centre and
//   saturation, as one spring.
struct WheelForce {
    float constant = 0.0f;
    bool constant_active = false;
    float spring = 0.0f, spring_centre = 0.0f, spring_saturation = 1.0f;
    bool spring_active = false;
    bool operator==(const WheelForce&) const = default;
};

// How a wheel stands in for the DualShock 2 (tbg1; tbg2 with lgdev off).
struct WheelPadMapping {
    // The pedals press these controls with their travel as the pressure, past the pedal's own dead zone. The
    // defaults are tbg1's own pedals in its default controller layout: it reads the larger of R1's and R2's pressures
    // as the accelerator and of L1's and L2's as the brake (0x1323d0, layout 0; layout 1 has them on cross and square,
    // layout 2 on the right stick). Circle and cross are never its pedals. tbg2's are default_pad_mapping(true)'s.
    Control accelerator = kCtlR2;
    Control brake = kCtlL2;
    float steering_gain = 1.0f;  // the stick's deflection for the wheel's turn (1: full lock is full stick)
    bool operator==(const WheelPadMapping&) const = default;
};

// The pedals as each game's default DualShock layout has them: tbg1 R2 and L2 (above); tbg2 (its "Analog" key
// configuration, the table at 0x1e571d0 its actions 6 and 7 read through 0x1ce0b0) R1 and L1, whose pressures it
// reads as the accelerator and the brake (R2 and L2 are other controls there).
WheelPadMapping default_pad_mapping(bool tbg2);

// tbg1's controller layout, 0 to 2, as its options leave it in its memory (this byte; the game takes it by 3, 0x1323e0;
// 0 on a new file). Its pedals (0x1323d0): 0 the shoulders (above), 1 the accelerator cross and the brake square, 2 the
// right stick, down the accelerator and up the brake. In 1 and 2 its table (0x131ee0) puts what square, circle, triangle
// and cross do in 0 on L1, R1, R2 and L2: the doors are cross in 0 and L2 in the others.
inline constexpr uint32_t kTbg1PadLayoutAddress = 0x2580bc;
constexpr unsigned tbg1_pad_layout(uint8_t byte) { return byte < 0x80 ? byte % 3u : 0; }

// The controls the game reads its pedals from now: `mapping`'s, or in tbg1's other two layouts that layout's (`layout` 0
// for tbg2): a wheel's pedals, left on R2 and L2 there, did triangle's job and worked the doors, and drove nothing.
constexpr WheelPadMapping pedal_controls(const WheelPadMapping& mapping, unsigned layout) {
    if (layout == 1) return {kCtlCross, kCtlSquare, mapping.steering_gain};
    if (layout == 2) return {kCtlRightDown, kCtlRightUp, mapping.steering_gain};
    return mapping;
}

// The DualShock 2 the wheel makes: `pad` (the keyboard's and the controller's) with the wheel's steering on the left
// stick, its pedals on the mapping's controls (the right stick's up and down too; the brake goes first there) and its
// buttons added.
PadState apply_wheel_to_pad(const PadState& pad, const WheelState& wheel, const WheelPadMapping& mapping);

// Whether the accelerator or the brake, on `pedals`, is pressed enough to drive by.
bool pedals_pressed(const PadState& pad, const WheelPadMapping& pedals);
// The left stick turned by a tilt of so many radians, `full` degrees the whole way, where the bus is `driving`: in the
// games' menus it would move the choice. A stick pushed further goes first.
void steer_by_tilt(PadState& pad, float radians, unsigned full, bool driving);

// tbg2 with the wheel as its Driving Force (LGDEV): what the DualShock in port 1 is given as well. tbg2 reads its
// controls through the key configuration chosen in its options ("Analog", "GT Force" or "GT Force Pro", the table at
// 0x1e571d0), and the default, "Analog", reads only the DualShock: the Driving Force's steering and pedals came to
// nothing until the player found that option. So the pad also gets the steering and pedals (through `mapping`, R1
// and L1 by default) and the two extra buttons (the paddles) as Up and Down, "Analog"'s and "GT Force"'s forward
// and reverse gear (actions 14 and 15; "GT Force Pro" reads them from LGDEV, as its codes 0x22 and 0x23). The
// wheel's other buttons stay LGDEV's alone; "GT Force" and "GT Force Pro" bind none of these pad controls otherwise.
WheelState lgdev_pad_share(const WheelState& wheel);

// ---- The arithmetic of the input ----

// The game's steering (-1..1) from the wheel's angle in degrees from the centre: `range` degrees of wheel, lock to
// lock, give the game's full lock (a 900-degree wheel with range 450 reaches full lock at a quarter turn each way);
// `deadzone` degrees around the centre read as the centre.
float steering_of_angle(float degrees, float range, float deadzone);
// The wheel's angle from its axis (-1..1, SDL's reading): the axis spans `rotation` degrees lock to lock (the
// wheel's own setting: 900 for a G29 as shipped), `centre` the reading at the centre (calibration).
float angle_of_axis(float axis, float rotation, float centre);
// A pedal's travel (0..1) from its axis reading: `rest` the reading released, `full` floored (calibration, either
// way round); `deadzone_low`/`deadzone_high` fractions of the travel cut at each end (a pedal that never quite
// returns, or never quite reaches the floor).
float pedal_travel(float axis, float rest, float full, float deadzone_low, float deadzone_high);
// One axis for both pedals (combined, as some wheels report them): -1..1 with `rest` the middle; the accelerator one
// way (towards `accelerator_end`), the brake the other.
void split_combined_pedals(float axis, float rest, float accelerator_end, float& accelerator, float& brake,
                           float accelerator_low = 0.03f, float accelerator_high = 0.0f,
                           float brake_low = 0.03f, float brake_high = 0.0f);

// ---- The arithmetic of the force ----

struct ForceSettings {
    float strength = 1.0f;      // 0..1 of everything
    float centring = 0.3f;      // 0..1: the player's centring spring
    float damper = 0.1f;        // 0..1: resistance to turning quickly
    bool game_forces = true;    // tbg2: the game's own effects
    bool invert = false;        // a motor that turns the other way
};
// What the motor is asked: SDL's spring and damper conditions and a constant force, each -1..1 / 0..1 of its
// strength. The game's spring takes the player's centring spring's place while it plays.
struct ForceMix {
    float constant = 0.0f;
    float spring = 0.0f, spring_centre = 0.0f, spring_saturation = 1.0f;
    float damper = 0.0f;
    bool operator==(const ForceMix&) const = default;
};
ForceMix mix_force(const WheelForce& game, const ForceSettings& s);
// For a wheel whose driver has a constant force and no spring or damper: all of it as one constant force at the
// wheel's `position` (-1..1) turning at `velocity` (full lock per second).
float software_force(const ForceMix& m, float position, float velocity);
// What the device is sent: `m` in the game's direction (mix_force with ForceSettings::invert off), the spring and the
// damper its driver hasn't (`native_spring`, `native_damper` false) made into the push from the wheel's `position`
// and `velocity` (the game's direction too), then all of it turned to the device's: an axis that reads the other way
// (`axis_inverted`, steering_invert) and a motor that turns the other way (`motor_inverted`, force_invert) each flip
// the push and the spring's centre. (Flipping the game's push alone would leave a software spring pushing the wheel
// away from the centre, to its lock.)
struct DeviceForce {
    float constant = 0.0f;       // -1..1, the device's direction
    float spring_centre = 0.0f;  // for a native spring, the device's direction
    bool operator==(const DeviceForce&) const = default;
};
DeviceForce device_force(const ForceMix& m, bool native_spring, bool native_damper, float position, float velocity,
                         bool axis_inverted, bool motor_inverted);

}  // namespace tokyobus
