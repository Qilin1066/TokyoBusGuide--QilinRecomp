// The wheel as a DualShock 2, and the input's and the force's arithmetic (pad_wheel.hpp).
#include "pad_wheel.hpp"

#include <algorithm>
#include <cmath>

#include "steering.hpp"

namespace tokyobus {

namespace {

// The DualShock's buttons in Control order (kCtlCross..kCtlRight), with their pressure byte (-1: none).
struct ButtonBit {
    uint16_t bit;
    int pressure;
};
constexpr ButtonBit kButtons[16] = {
    {kPs2Cross, kPressCross}, {kPs2Circle, kPressCircle}, {kPs2Square, kPressSquare}, {kPs2Triangle, kPressTriangle},
    {kPs2L1, kPressL1},       {kPs2R1, kPressR1},         {kPs2L2, kPressL2},         {kPs2R2, kPressR2},
    {kPs2L3, -1},             {kPs2R3, -1},               {kPs2Start, -1},            {kPs2Select, -1},
    {kPs2Up, kPressUp},       {kPs2Down, kPressDown},     {kPs2Left, kPressLeft},     {kPs2Right, kPressRight},
};

float bounded(float value, float lo, float hi) {
    return std::isfinite(value) ? std::clamp(value, lo, hi) : 0.0f;
}

uint8_t to_byte(float x) { return static_cast<uint8_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f)); }

}  // namespace

WheelPadMapping default_pad_mapping(bool tbg2) {
    WheelPadMapping m;
    if (tbg2) {
        m.accelerator = kCtlR1;
        m.brake = kCtlL1;
    }
    return m;
}

PadState apply_wheel_to_pad(const PadState& pad, const WheelState& wheel, const WheelPadMapping& mapping) {
    if (!wheel.connected) return pad;
    PadState out = pad;
    const float x = bounded(wheel.steering * mapping.steering_gain, -1.0f, 1.0f);
    // The stick: 0-255, 128 the middle (127 steps to the right, 128 to the left). A wheel at its centre leaves the
    // stick to the pad.
    if (x != 0.0f)
        out.left_x = static_cast<uint8_t>(std::clamp<long>(128 + std::lround(x * (x > 0 ? 127.0f : 128.0f)), 0, 255));
    auto pedal = [&](Control c, float travel) {
        if (!std::isfinite(travel) || to_byte(travel) == 0) return;
        if (c == kCtlRightDown || c == kCtlRightUp) {
            out.right_y = static_cast<uint8_t>(std::clamp<long>(128 + std::lround(std::min(travel, 1.0f) * (c == kCtlRightDown ? 127.0f : -128.0f)), 0, 255));
            return;
        }
        if (c >= 16) return;
        out.buttons |= kButtons[c].bit;
        if (kButtons[c].pressure >= 0) {
            uint8_t& p = out.pressure[static_cast<size_t>(kButtons[c].pressure)];
            p = std::max(p, to_byte(travel));
        }
    };
    pedal(mapping.accelerator, wheel.accelerator);
    pedal(mapping.brake, wheel.brake);
    out.buttons |= wheel.buttons;
    for (const ButtonBit& b : kButtons)  // the wheel's buttons are digital: pressed all the way
        if ((wheel.buttons & b.bit) && b.pressure >= 0) out.pressure[static_cast<size_t>(b.pressure)] = 255;
    return out;
}

bool pedals_pressed(const PadState& pad, const WheelPadMapping& pedals) {
    const auto pressed = [&pad](Control c) {
        if (c == kCtlRightDown) return pad.right_y > 148;
        if (c == kCtlRightUp) return pad.right_y < 108;
        return c < 16 && kButtons[c].pressure >= 0 && pad.pressure[static_cast<size_t>(kButtons[c].pressure)] > 20;
    };
    return pressed(pedals.accelerator) || pressed(pedals.brake);
}

void steer_by_tilt(PadState& pad, float radians, unsigned full, bool driving) {
    if (!driving) return;
    const float by = tilted(radians, full) * 127.5f;
    if (std::abs(by) > std::abs(static_cast<float>(pad.left_x) - 128.0f)) pad.left_x = static_cast<uint8_t>(std::clamp(128.0f + by, 0.0f, 255.0f));
}

WheelState lgdev_pad_share(const WheelState& wheel) {
    WheelState out;
    out.connected = wheel.connected;
    out.steering = wheel.steering;
    out.accelerator = wheel.accelerator;
    out.brake = wheel.brake;
    out.buttons = static_cast<uint16_t>(((wheel.extra & 1u) ? unsigned{kPs2Up} : 0u) | ((wheel.extra & 2u) ? unsigned{kPs2Down} : 0u));
    return out;
}

float angle_of_axis(float axis, float rotation, float centre) {
    // The axis's two halves each span half the rotation from the centre's reading.
    const float a = std::clamp(axis, -1.0f, 1.0f), c = std::clamp(centre, -0.99f, 0.99f);
    if (!std::isfinite(axis) || !std::isfinite(rotation) || !std::isfinite(centre)) return 0.0f;
    const float half = rotation * 0.5f;
    return a >= c ? (a - c) / (1.0f - c) * half : (a - c) / (1.0f + c) * half;
}

float steering_of_angle(float degrees, float range, float deadzone) {
    if (!std::isfinite(degrees) || !std::isfinite(range)) return 0.0f;
    const float half = std::max(range * 0.5f, 1.0f);
    const float dz = bounded(deadzone, 0.0f, half * 0.5f);
    const float m = std::fabs(degrees);
    if (m <= dz) return 0.0f;
    return std::copysign(std::min((m - dz) / (half - dz), 1.0f), degrees);
}

float pedal_travel(float axis, float rest, float full, float deadzone_low, float deadzone_high) {
    if (rest == full || !std::isfinite(axis) || !std::isfinite(rest) || !std::isfinite(full)) return 0.0f;
    const double t = (static_cast<double>(axis) - rest) / (static_cast<double>(full) - rest);
    const float lo = bounded(deadzone_low, 0.0f, 0.45f), hi = bounded(deadzone_high, 0.0f, 0.45f);
    return static_cast<float>(std::clamp((t - lo) / (1.0 - lo - hi), 0.0, 1.0));
}

void split_combined_pedals(float axis, float rest, float accelerator_end, float& accelerator, float& brake,
                           float accelerator_low, float accelerator_high, float brake_low, float brake_high) {
    // The mirrored endpoint can land beyond the axis range with an off-centre rest.
    const float brake_end = std::clamp(2.0f * rest - accelerator_end, -1.0f, 1.0f);
    accelerator = pedal_travel(axis, rest, accelerator_end, accelerator_low, accelerator_high);
    brake = pedal_travel(axis, rest, brake_end, brake_low, brake_high);
}

ForceMix mix_force(const WheelForce& game, const ForceSettings& s) {
    ForceMix m;
    const float k = bounded(s.strength, 0.0f, 1.0f);
    if (k == 0.0f) return m;
    const bool game_spring = s.game_forces && game.spring_active;
    m.spring = bounded(game_spring ? game.spring : s.centring, 0.0f, 1.0f) * k;
    m.spring_centre = game_spring ? bounded(game.spring_centre, -1.0f, 1.0f) : 0.0f;
    m.spring_saturation = game_spring ? bounded(game.spring_saturation, 0.0f, 1.0f) : 1.0f;
    m.damper = bounded(s.damper, 0.0f, 1.0f) * k;
    if (s.game_forces && game.constant_active) m.constant = bounded(game.constant, -1.0f, 1.0f) * k;
    if (s.invert) {
        m.constant = -m.constant;
        m.spring_centre = -m.spring_centre;
    }
    return m;
}

float software_force(const ForceMix& m, float position, float velocity) {
    const float limit = bounded(m.spring_saturation, 0.0f, 1.0f);
    const float spring = bounded(-m.spring * (position - m.spring_centre), -limit, limit);
    const float damper = -bounded(m.damper, 0.0f, 1.0f) * bounded(velocity, -1.0f, 1.0f);
    return std::clamp(bounded(m.constant, -1.0f, 1.0f) + spring + damper, -1.0f, 1.0f);
}

DeviceForce device_force(const ForceMix& m, bool native_spring, bool native_damper, float position, float velocity,
                         bool axis_inverted, bool motor_inverted) {
    ForceMix soft = m;
    if (native_spring) soft.spring = 0.0f;
    if (native_damper) soft.damper = 0.0f;
    const float sign = axis_inverted != motor_inverted ? -1.0f : 1.0f;
    DeviceForce out;
    out.constant = sign * software_force(soft, position, velocity);
    out.spring_centre = sign * bounded(m.spring_centre, -1.0f, 1.0f);
    return out;
}

}  // namespace tokyobus
