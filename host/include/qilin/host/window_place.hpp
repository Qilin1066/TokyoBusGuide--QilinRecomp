// Where the window goes, in the window system's units, y down. No SDL here: window_place_test.cpp
// checks it.
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace qilin::host {

struct WindowRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool operator==(const WindowRect&) const = default;
};
constexpr int kLeastWindowWidth = 320, kLeastWindowHeight = 240;

// A window of w by h that doesn't fit in what a display has free (less the taskbar or the menu bar),
// its title bar with it, made nine tenths of that, its shape kept: on a 1366x768 laptop at 125% or
// 150% (1093x614 or 911x512 in the window's units) it opened larger than the screen, its title bar
// and an edge off it. One that fits, or an unknown display (0), is left as it is.
inline void fit_window(int& w, int& h, int free_w, int free_h) {
    if (w <= 0 || h <= 0 || free_w <= 0 || free_h <= 0) return;
    constexpr int kTitleBar = 40;
    if (w <= free_w && h <= free_h - kTitleBar) return;
    const double fit = std::min({1.0, 0.9 * free_w / double(w), 0.9 * free_h / double(h)});
    w = std::max(kLeastWindowWidth, int(std::floor(w * fit)));
    h = std::max(kLeastWindowHeight, int(std::floor(h * fit)));
}

// Whether a window kept from an earlier run can be used where it was: enough of the strip its
// title bar is in lies on a display there now to take hold of it (a monitor unplugged since, or a
// resolution lowered, would leave it out of reach).
inline bool window_in_reach(const WindowRect& window, const std::vector<WindowRect>& displays) {
    if (window.w <= 0 || window.h <= 0) return false;
    constexpr int kWide = 100, kHigh = 30;
    for (const WindowRect& d : displays) {
        const long long left = std::max<long long>(window.x, d.x), right = std::min<long long>((long long)window.x + window.w, (long long)d.x + d.w);
        if (right - left >= std::min(kWide, window.w) && window.y >= d.y - kHigh && (long long)window.y + kHigh <= (long long)d.y + d.h) return true;
    }
    return false;
}

}  // namespace qilin::host
