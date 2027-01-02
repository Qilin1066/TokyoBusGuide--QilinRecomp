// When to say that a battery runs low: a full-screen game hides the system's own notice, and a controller just stops.
#pragma once

#include <array>
#include <cstdio>
#include <string>

namespace tokyobus {

// Once at a tenth and once more at a twentieth; again only after it was charged.
class BatteryNotice {
public:
    // `percent` left, or -1 where nobody knows just now (what was said still counts). Whether to say so now.
    bool low(int percent) {
        if (percent > 15) charged();
        if (percent < 0) return false;
        const int step = percent <= 5 ? 5 : percent <= 10 ? 10 : 100;
        if (step >= said_) return false;
        said_ = step;
        return true;
    }
    // On the charger, or another battery: the next time it runs low is said again.
    void charged() { said_ = 100; }

private:
    int said_ = 100;
};

// The controllers' (by their places, 0 to 3) and the computer's: the notice to show, or none.
class LowBatteries {
public:
    // Each controller in turn, then round_done(): a port nobody named has no controller any more.
    std::string controller(int port, const std::string& name, int percent, bool charging) {
        if (port < 0 || port >= 4) return {};
        const auto p = static_cast<size_t>(port);
        seen_[p] = true;
        if (charging) pads_[p].charged();
        if (charging || !pads_[p].low(percent)) return {};
        char text[256];
        std::snprintf(text, sizeof text, "The battery of %s is at %d%%", name.c_str(), percent);
        return text;
    }
    void round_done() {
        for (size_t p = 0; p < pads_.size(); ++p)
            if (!seen_[p]) pads_[p].charged();
        seen_ = {};
    }
    // `percent`: -1 while it isn't on its battery, or doesn't know.
    std::string computer(int percent, bool on_battery) {
        if (!on_battery) own_.charged();
        if (!on_battery || !own_.low(percent)) return {};
        char text[64];
        std::snprintf(text, sizeof text, "The computer's battery is at %d%%", percent);
        return text;
    }

private:
    std::array<BatteryNotice, 4> pads_;
    std::array<bool, 4> seen_{};
    BatteryNotice own_;
};

}  // namespace tokyobus
