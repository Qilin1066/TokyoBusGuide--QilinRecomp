// The run's scripting switches (frame_tools.hpp).
#include "frame_tools.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <string>
#include <utility>

namespace tokyobus::frame_tools {
namespace {

std::string_view split(std::string_view& text, char separator) {
    const size_t at = text.find(separator);
    const auto value = text.substr(0, at);
    text = at == text.npos ? std::string_view{} : text.substr(at + 1);
    return value;
}

bool range(std::string_view text, uint64_t& first, uint64_t& last) {
    if (text.find('-') == text.npos) return false;
    const auto begin = split(text, '-');
    return number(begin, first) && number(text, last) && first <= last;
}

struct ButtonName {
    std::string_view name;
    uint16_t bit;
    int pressure;  // Ps2Pressure, or -1
};
constexpr ButtonName kButtons[] = {
    {"cross", kPs2Cross, kPressCross},       {"circle", kPs2Circle, kPressCircle}, {"square", kPs2Square, kPressSquare},
    {"triangle", kPs2Triangle, kPressTriangle}, {"l1", kPs2L1, kPressL1},       {"r1", kPs2R1, kPressR1},
    {"l2", kPs2L2, kPressL2},                {"r2", kPs2R2, kPressR2},             {"l3", kPs2L3, -1},
    {"r3", kPs2R3, -1},                      {"start", kPs2Start, -1},             {"select", kPs2Select, -1},
    {"up", kPs2Up, kPressUp},                {"down", kPs2Down, kPressDown},       {"left", kPs2Left, kPressLeft},
    {"right", kPs2Right, kPressRight},
};
const ButtonName* button_named(std::string_view name) {
    const auto* it = std::find_if(std::begin(kButtons), std::end(kButtons), [name](const ButtonName& b) { return b.name == name; });
    return it == std::end(kButtons) ? nullptr : it;
}

}  // namespace

bool number(std::string_view text, uint64_t& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

bool signed_number(std::string_view text, int64_t& value) {
    if (text.empty() || text[0] == '+') return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

std::string InputScript::load(std::string_view text) {
    std::vector<Press> parsed;
    bool wheel = false;
    while (!text.empty()) {
        const bool more = text.find(',') != text.npos;
        auto item = split(text, ',');
        const auto invalid = [item] { return "TOKYOBUS_PRESS: invalid input event \"" + std::string(item) + "\""; };
        auto name = split(item, '@');
        const bool has_value = name.find('=') != name.npos;
        const auto control = split(name, '=');
        int64_t value = 0;
        if (has_value && !signed_number(name, value)) return invalid();
        Press press;
        const auto in = [&](int64_t low, int64_t high) { return value >= low && value <= high; };
        if (const ButtonName* b = button_named(control)) {
            press.target = Target::button, press.bits = b->bit, press.pressure = b->pressure;
            if (has_value && (b->pressure < 0 || !in(0, 255))) return invalid();
            press.value = has_value ? static_cast<int32_t>(value) : 255;
            if (press.value == 0) press.bits = 0;  // (a pressure of 0: not pressed)
        } else if (control == "lx" || control == "ly" || control == "rx" || control == "ry") {
            if (!has_value || !in(0, 255)) return invalid();
            press.target = control == "lx" ? Target::left_x : control == "ly" ? Target::left_y : control == "rx" ? Target::right_x : Target::right_y;
            press.value = static_cast<int32_t>(value);
        } else if (control == "steer") {
            if (!has_value || !in(-100, 100)) return invalid();
            press.target = Target::steer, press.value = static_cast<int32_t>(value);
        } else if (control == "accel" || control == "brake") {
            if (has_value && !in(0, 100)) return invalid();
            press.target = control == "accel" ? Target::accel : Target::brake;
            press.value = has_value ? static_cast<int32_t>(value) : 100;
        } else if (control == "wheel-extra1" || control == "wheel-extra2") {
            if (has_value) return invalid();
            press.target = Target::wheel_extra, press.bits = control == "wheel-extra1" ? 1 : 2;
        } else if (control.starts_with("wheel-") && button_named(control.substr(6))) {
            if (has_value) return invalid();
            press.target = Target::wheel_button, press.bits = button_named(control.substr(6))->bit;
        } else {
            return invalid();
        }
        wheel = wheel || press.target == Target::steer || press.target == Target::accel || press.target == Target::brake ||
                press.target == Target::wheel_button || press.target == Target::wheel_extra;

        if (item.find('/') != item.npos) {
            const auto limits = split(item, '/');
            const bool held = item.find('+') != item.npos;
            const auto every = split(item, '+');
            if (!range(limits, press.first, press.last) || !number(every, press.interval) || press.interval < 20 ||
                (held && (!number(item, press.length) || press.length == 0)))
                return invalid();
        } else if (item.find('+') != item.npos) {
            const auto start = split(item, '+');
            if (!number(start, press.first) || !number(item, press.length) || press.length == 0) return invalid();
            press.last = press.first;
        } else {
            if (!number(item, press.first)) return invalid();
            press.last = press.first;
        }
        parsed.push_back(press);
        if (!more) break;
        if (text.empty()) return "TOKYOBUS_PRESS: an empty event after the last ','";
    }
    presses_ = std::move(parsed);
    wheel_ = wheel;
    return {};
}

bool InputScript::active(const Press& p, uint64_t picture) const {
    if (picture < p.first) return false;
    const uint64_t elapsed = picture - p.first;
    const uint64_t start = p.interval ? std::min(elapsed / p.interval, (p.last - p.first) / p.interval) * p.interval : 0;
    return elapsed - start < p.length;
}

void InputScript::apply(uint64_t picture, PadState& pad) const {
    for (const Press& p : presses_) {
        if (!active(p, picture)) continue;
        const auto byte = static_cast<uint8_t>(p.value);
        switch (p.target) {
        case Target::button:
            pad.buttons |= p.bits;
            if (p.pressure >= 0) pad.pressure[static_cast<size_t>(p.pressure)] = byte;
            break;
        case Target::left_x: pad.left_x = byte; break;
        case Target::left_y: pad.left_y = byte; break;
        case Target::right_x: pad.right_x = byte; break;
        case Target::right_y: pad.right_y = byte; break;
        default: break;
        }
    }
}

void InputScript::apply(uint64_t picture, WheelState& wheel) const {
    if (!wheel_) return;
    wheel.connected = true;
    for (const Press& p : presses_) {
        if (!active(p, picture)) continue;
        switch (p.target) {
        case Target::steer: wheel.steering = static_cast<float>(p.value) / 100.0f; break;
        case Target::accel: wheel.accelerator = static_cast<float>(p.value) / 100.0f; break;
        case Target::brake: wheel.brake = static_cast<float>(p.value) / 100.0f; break;
        case Target::wheel_button: wheel.buttons |= p.bits; break;
        case Target::wheel_extra: wheel.extra = static_cast<uint8_t>(wheel.extra | p.bits); break;
        default: break;
        }
    }
}

std::string parse_timed_presses(std::string_view text, std::vector<TimedPress>& out) {
    std::vector<TimedPress> parsed;
    const std::string all(text);
    const char* list = all.c_str();
    while (*list) {
        TimedPress pr;
        unsigned buttons = 0;
        int used = 0;
        if (std::sscanf(list, "%lf-%lf:%x%n", &pr.from, &pr.to, &buttons, &used) != 3 || buttons > 0xFFFF)
            return "TOKYOBUS_PRESS: can't read \"" + std::string(list) + "\" (<from>-<to>:<buttons hex>[/<period>][,...], or events <control>@<picture>)";
        pr.buttons = static_cast<uint16_t>(buttons);
        list += used;
        if (*list == '/') {
            char* end = nullptr;
            pr.period = std::strtod(list + 1, &end);
            if (end == list + 1 || pr.period < 0.5) return "TOKYOBUS_PRESS: a period of at least 0.5 s after '/'";
            list = end;
        }
        if (*list && *list != ',') return "TOKYOBUS_PRESS: can't read \"" + std::string(list) + "\"";
        parsed.push_back(pr);
        if (*list == ',') ++list;
    }
    out = std::move(parsed);
    return {};
}

void apply_timed_presses(const std::vector<TimedPress>& presses, double seconds, PadState& pad) {
    uint16_t held = 0;
    for (const TimedPress& pr : presses) {
        if (seconds < pr.from || seconds >= pr.to) continue;
        if (pr.period > 0 && std::fmod(seconds - pr.from, pr.period) >= 0.25) continue;
        held |= pr.buttons;
    }
    pad.buttons |= held;
    for (const ButtonName& b : kButtons)  // pressure-sensitive ones pressed all the way
        if ((held & b.bit) && b.pressure >= 0) pad.pressure[static_cast<size_t>(b.pressure)] = 255;
}

bool parse_pictures(std::string_view text, std::vector<uint64_t>& out) {
    std::vector<uint64_t> parsed;
    for (;;) {
        const bool more = text.find(',') != text.npos;
        uint64_t picture = 0;
        if (!number(split(text, ','), picture)) return false;
        parsed.push_back(picture);
        if (!more) break;
    }
    std::sort(parsed.begin(), parsed.end());
    parsed.erase(std::unique(parsed.begin(), parsed.end()), parsed.end());
    out = std::move(parsed);
    return true;
}

}  // namespace tokyobus::frame_tools
