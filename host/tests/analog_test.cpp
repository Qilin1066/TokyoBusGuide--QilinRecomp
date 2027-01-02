#include "qilin/host/analog.hpp"
#include "qilin/host/controller_key.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/host/tilt.hpp"
#include <cstdio>
#include <cmath>
#include <limits>
#include <utility>
int main() {
    using namespace qilin::host;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    {
        const auto near = [](float a, float b) { return std::abs(a - b) < 0.01f; };
        check(near(tilt_of(0, 9.8f, 0), 0) && near(tilt_of(0, 0, 9.8f), 0), "level, upright or flat");
        check(near(tilt_of(-4.9f, 8.487f, 0), 0.5236f) && near(tilt_of(4.9f, 0, 8.487f), -0.5236f), "the right side down 30 degrees, and the left");
        check(tilt_of(0, 0, 0) == 0 && tilt_of(std::numeric_limits<float>::quiet_NaN(), 1, 0) == 0, "no sample is no tilt");
        // A phone turned a quarter to the left: its right edge (+x) is up; then its top edge is the right side, down a little.
        float x = 9.8f, y = 0;
        turn_to_screen(x, y, 1);
        check(near(x, 0) && near(y, 9.8f), "a phone held across, level");
        x = 8.487f, y = 4.9f;
        turn_to_screen(x, y, 1);
        check(near(tilt_of(x, y, 0), 0.5236f), "a phone held across, its right side down");
        x = -8.487f, y = -4.9f;
        turn_to_screen(x, y, 3);
        check(near(tilt_of(x, y, 0), 0.5236f), "and held the other way round");
        TiltHand hand;
        check(near(hand.follow(0.5f, 1000), 0.5f) && hand.follow(0.0f, 1010) > 0.3f && near(hand.follow(0.0f, 1400), 0), "a tremble is smoothed, a turn followed");
    }
    {
        const std::map<std::string, std::string> known{{"model:n:previous:2", "HID#A"}};
        check(controller_key("model:n:new", "HID#A", {}, known) == "model:n:previous:2",
              "a changed controller name on the same path keeps its key");
        check(controller_key("model:s:serial", "HID#A", {}, known) == "model:n:previous:2",
              "a newly readable serial keeps its anonymous binding");
#if defined(_WIN32)
        check(controller_key("model:n:previous", "hid#a", {}, known) == "model:n:previous:2",
              "Windows HID path case does not change a controller key");
#endif
    }
    check(!axis_pressed(16000, 50, false), "resting below threshold");
    check(axis_pressed(17000, 50, false), "crossing press threshold");
    check(axis_pressed(15500, 50, true), "jitter does not release a held input");
    check(!axis_pressed(14000, 50, true), "releasing below hysteresis");
    check(!axis_pressed(15500, 50, false), "jitter cannot press it again");
    check(axis_pressed(32768, 95, false), "negative stick endpoint (negated INT16_MIN)");
    check(!axis_pressed(0, 5, true), "centre always releases");
    check(axis_pressed(900, 5, true) && !axis_pressed(800, 5, true) && axis_pressed(1700, 5, false),
          "the lowest threshold (5%) releases at 2.5%, not only at the centre (a drifting stick let go)");
    check(!axis_pressed(1500, 10, true) && axis_pressed(1700, 10, true), "10%: the usual 5% band");
    const auto stick = [](float x, float y, unsigned zone) {
        stick_deadzone(x, y, zone);
        return std::pair<float, float>(x, y);
    };
    const auto near = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };
    check(stick(0.2f, 0.1f, 25) == std::pair<float, float>(0.0f, 0.0f), "stick drift removed");
    check(near(stick(1.0f, 0.0f, 25).first, 1.0f) && near(stick(0.0f, -1.0f, 25).second, -1.0f), "both endpoints kept");
    check(near(stick(0.625f, 0.0f, 25).first, 0.5f), "half way from the dead zone's edge to the stick's is half");
    {
        const auto d = stick(0.5f, 0.5f, 25);
        check(near(d.first, d.second) && d.first > 0.0f, "a diagonal keeps its direction (a round dead zone)");
        const auto a = stick(0.3f, -0.6f, 15), b = stick(-0.3f, 0.6f, 15);
        check(near(a.first, -b.first) && near(a.second, -b.second), "symmetry");
        const auto over = stick(1.0f, 1.0f, 15);
        check(near(std::sqrt(over.first * over.first + over.second * over.second), 1.0f), "past the edge (a square gate's corner) is the edge");
    }
    check(near(stick(0.4f, 0.0f, 0).first, 0.4f), "no dead zone: the stick as it is");
    check(std::isfinite(stick(1.0f, 0.0f, 100).first) && std::isfinite(stick(0.0f, 0.0f, 0).first), "an invalid dead zone, or the centre, cannot divide by zero");
    const float huge = std::numeric_limits<float>::max();
    const auto large = stick(huge, -huge, 20);
    check(near(large.first, 0.70710678f) && near(large.second, -0.70710678f), "oversized finite vectors keep direction");
    const auto nan = stick(std::numeric_limits<float>::quiet_NaN(), 1.0f, 20);
    const auto inf = stick(1.0f, std::numeric_limits<float>::infinity(), 20);
    check(nan == std::pair<float, float>(0.0f, 0.0f) && inf == std::pair<float, float>(0.0f, 0.0f),
          "nonfinite controller samples return to centre");
    const auto active = analog_pad_buttons(-18000, 18000, 18000, 0, true, 0);
    check(active == (kPadLeft | kPadDown | kPadLT), "menu input presses past half travel");
    check(analog_pad_buttons(-15500, 15500, 15500, 0, true, active) == active,
          "menu buttons stay held through stick and trigger jitter");
    check(analog_pad_buttons(-15500, 15500, 15500, 0, true, 0) == 0,
          "menu buttons do not reactivate until the press threshold");
    check(analog_pad_buttons(-14000, 14000, 14000, 0, true, active) == 0,
          "menu buttons release below the hysteresis band");
    check(analog_pad_buttons(18000, -18000, 0, 18000, true, active) == (kPadRight | kPadUp | kPadRT),
          "a change of direction or trigger releases the previous inputs");
    check(analog_pad_buttons(-18000, 18000, 18000, 0, false, active) == kPadLT,
          "disabling stick navigation leaves the triggers available");

    std::map<std::string, std::string> paths;
    std::vector<std::string> open;
    const auto connect = [&](const char* family, const char* path) {
        auto key = controller_key(family, path, open, paths);
        open.push_back(key);
        if (path && *path) paths[key] = path;
        return key;
    };
    check(connect("controller", "usb1") == "controller:0" && connect("controller", "usb2") == "controller:1",
          "identical controllers initially get distinct numbers");
    open.clear();
    check(connect("controller", "usb2") == "controller:1" && connect("controller", "usb1") == "controller:0",
          "identical controllers keep their numbers when reconnected in reverse order");
    open.clear();
    check(connect("controller", nullptr) == "controller:2" && connect("controller", "usb1") == "controller:0",
          "missing paths do not consume numbers reserved for known paths");
    check(connect("another", "usb2") == "another:0", "a different controller family keeps its own numbers");
    return failures ? 1 : 0;
}
