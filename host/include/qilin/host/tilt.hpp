// Steering by tilting: a controller, or a phone held across, turned like a steering wheel. From an
// accelerometer, which at rest says which way is up.
#pragma once

#include <cmath>
#include <cstdint>

namespace qilin::host {

// How far the right side is down, in radians (-pi/2 to pi/2), whether it is held upright or lies flat. SDL's
// axes: x to the right, y up, z towards the player, in any unit. 0 for a sample that says nothing.
inline float tilt_of(float x, float y, float z) {
    const float across = std::hypot(y, z);
    if (!std::isfinite(x) || !std::isfinite(across) || (across == 0 && x == 0)) return 0.0f;
    return std::atan2(-x, across);
}

// A phone's sensor keeps the axes of the phone as it is normally held: turned to the screen's, `quarters` the
// quarter turns to the left the phone is held at from there.
inline void turn_to_screen(float& x, float& y, int quarters) {
    const float a = x, b = y;
    switch (quarters & 3) {
    case 1: x = -b, y = a; break;
    case 2: x = -a, y = -b; break;
    case 3: x = b, y = -a; break;
    default: break;
    }
}

// The hand's tremble and the knocks of a press smoothed over some 50 ms.
class TiltHand {
public:
    float follow(float tilt, uint64_t now_ms) {
        const uint64_t since = now_ms - last_ms_;
        if (!started_ || since > 500) at_ = tilt, started_ = true;  // (just picked up, or not asked for a while)
        else at_ += (tilt - at_) * (1.0f - std::exp(-float(since) / 50.0f));
        last_ms_ = now_ms;
        return at_;
    }

private:
    float at_ = 0;
    uint64_t last_ms_ = 0;
    bool started_ = false;
};

}  // namespace qilin::host
