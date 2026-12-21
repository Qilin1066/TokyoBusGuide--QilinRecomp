// Analogue inputs without SDL: shared by the host and regression tests.
#pragma once
#include <algorithm>
#include <cmath>

namespace qilin::host {
// Separate press and release thresholds prevent a noisy axis repeatedly
// pressing a button at the threshold. Percentages of full travel. The band is
// 5% of travel, or half the press point below 10%: a 5% threshold releases at
// 2.5%, not at 0 (where any drift off the centre kept a direction held).
inline bool axis_pressed(int value, unsigned threshold, bool held) {
    const int press = static_cast<int>(std::clamp(threshold, 5u, 95u)) * 32767 / 100;
    const int release = press - std::min(32767 * 5 / 100, press / 2);
    return value > (held ? release : press);
}
// A stick with its dead zone removed: inside `deadzone` percent of its travel
// from the centre it reads as the centre, and from there to the edge it runs
// from 0 to 1 again, in the same direction (a round dead zone, not one per
// axis: a diagonal isn't pulled towards an axis). Past the edge: the edge.
inline void stick_deadzone(float& x, float& y, unsigned deadzone) {
    if (!std::isfinite(x) || !std::isfinite(y)) {
        x = y = 0.0f;
        return;
    }
    const float zone = float(std::min(deadzone, 95u)) / 100.0f;
    // Widen before squaring so even oversized coordinates preserve direction.
    const double r = std::sqrt(double(x) * x + double(y) * y);
    if (r <= zone || r <= 0.0) {
        x = y = 0.0f;
        return;
    }
    const double k = std::min((r - zone) / (1.0 - zone), 1.0) / r;
    x = static_cast<float>(x * k);
    y = static_cast<float>(y * k);
}
}  // namespace qilin::host
