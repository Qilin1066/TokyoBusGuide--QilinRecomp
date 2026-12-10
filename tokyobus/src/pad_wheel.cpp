// The wheel as a DualShock 2, and the input's and the force's arithmetic (pad_wheel.hpp).
#include "pad_wheel.hpp"

#include <algorithm>
#include <cmath>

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

uint8_t to_byte(float x) { return static_cast<uint8_t>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f)); }

}  // namespace

PadState apply_wheel_to_pad(const PadState& pad, const WheelState& wheel, const WheelPadMapping& mapping) {
    if (!wheel.connected) return pad;
    PadState out = pad;
    const float x = std::clamp(wheel.steering * mapping.steering_gain, -1.0f, 1.0f);
    // The stick: 0-255, 128 the middle (127 steps to the right, 128 to the left). A wheel at its centre leaves the
    // stick to the pad.
    if (x != 0.0f)
        out.left_x = static_cast<uint8_t>(std::clamp<long>(128 + std::lround(x * (x > 0 ? 127.0f : 128.0f)), 0, 255));
    auto pedal = [&](Control c, float travel) {
        if (c >= 16 || travel < 1.0f / 16.0f) return;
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

float angle_of_axis(float axis, float rotation, float centre) {
    // The axis's two halves each span half the rotation from the centre's reading.
    const float a = std::clamp(axis, -1.0f, 1.0f), c = std::clamp(centre, -0.99f, 0.99f);
    const float half = rotation * 0.5f;
    return a >= c ? (a - c) / (1.0f - c) * half : (a - c) / (1.0f + c) * half;
}

float steering_of_angle(float degrees, float range, float deadzone) {
    const float half = std::max(range * 0.5f, 1.0f);
    const float dz = std::clamp(deadzone, 0.0f, half * 0.5f);
    const float m = std::fabs(degrees);
    if (m <= dz) return 0.0f;
    return std::copysign(std::min((m - dz) / (half - dz), 1.0f), degrees);
}

float pedal_travel(float axis, float rest, float full, float deadzone_low, float deadzone_high) {
    if (rest == full) return 0.0f;
    float t = (axis - rest) / (full - rest);
    const float lo = std::clamp(deadzone_low, 0.0f, 0.45f), hi = std::clamp(deadzone_high, 0.0f, 0.45f);
    t = (t - lo) / (1.0f - lo - hi);
    return std::clamp(t, 0.0f, 1.0f);
}

void split_combined_pedals(float axis, float rest, float accelerator_end, float& accelerator, float& brake) {
    const float brake_end = 2.0f * rest - accelerator_end;  // the other side of the middle, as far again
    accelerator = pedal_travel(axis, rest, accelerator_end, 0.03f, 0.0f);
    brake = pedal_travel(axis, rest, brake_end, 0.03f, 0.0f);
}

ForceMix mix_force(const WheelForce& game, const ForceSettings& s) {
    ForceMix m;
    const float k = std::clamp(s.strength, 0.0f, 1.0f);
    if (k == 0.0f) return m;
    const bool game_spring = s.game_forces && game.spring_active;
    m.spring = (game_spring ? std::clamp(game.spring, 0.0f, 1.0f) : std::clamp(s.centring, 0.0f, 1.0f)) * k;
    m.spring_centre = game_spring ? std::clamp(game.spring_centre, -1.0f, 1.0f) : 0.0f;
    m.spring_saturation = game_spring ? std::clamp(game.spring_saturation, 0.0f, 1.0f) : 1.0f;
    m.damper = std::clamp(s.damper, 0.0f, 1.0f) * k;
    if (s.game_forces && game.constant_active) m.constant = std::clamp(game.constant, -1.0f, 1.0f) * k;
    if (s.invert) {
        m.constant = -m.constant;
        m.spring_centre = -m.spring_centre;
    }
    return m;
}

float software_force(const ForceMix& m, float position, float velocity) {
    const float spring = std::clamp(-m.spring * (position - m.spring_centre), -m.spring_saturation, m.spring_saturation);
    const float damper = -m.damper * std::clamp(velocity, -1.0f, 1.0f);
    return std::clamp(m.constant + spring + damper, -1.0f, 1.0f);
}

}  // namespace tokyobus
