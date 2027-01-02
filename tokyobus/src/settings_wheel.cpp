// The [wheel] section of tokyobus.ini (settings_wheel.hpp).
#include "settings_wheel.hpp"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <vector>

namespace tokyobus {

namespace {

constexpr const char* kNames[kWheelButtonCount] = {
    "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3", "start", "select",
    "up", "down", "left", "right", "extra1", "extra2"};
constexpr const char* kLabels[kWheelButtonCount] = {
    "Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3", "R3", "Start", "Select",
    "Up", "Down", "Left", "Right", "Extra 1 (tbg2: Driving Force paddle)", "Extra 2 (tbg2: Driving Force paddle)"};

// SDL's hat bits (SDL_HAT_UP, RIGHT, DOWN, LEFT), without SDL here.
constexpr int kHatUp = 1, kHatRight = 2, kHatDown = 4, kHatLeft = 8;

std::optional<int> to_int(std::string_view v) {
    int x = 0;
    const auto r = std::from_chars(v.data(), v.data() + v.size(), x);
    if (r.ec != std::errc() || r.ptr != v.data() + v.size()) return std::nullopt;
    return x;
}

std::optional<float> to_float(std::string_view v) {
    const std::string s(v);
    char* end = nullptr;
    const float x = std::strtof(s.c_str(), &end);
    if (s.empty() || end != s.c_str() + s.size() || !std::isfinite(x)) return std::nullopt;
    return x;
}

std::optional<bool> to_bool(std::string_view v) {
    if (v == "on" || v == "true" || v == "yes" || v == "1") return true;
    if (v == "off" || v == "false" || v == "no" || v == "0") return false;
    return std::nullopt;
}

std::string num(float x) {
    char b[32];
    std::snprintf(b, sizeof b, "%g", static_cast<double>(x));
    return b;
}

// A free text value (moza_sdk's path) as the file reads it back (settings.cpp's rule): in double quotes, a quote in it
// doubled, when it has a # (else a comment), opens with a quote, or begins or ends with white space.
std::string quoted(std::string v) {
    for (char& ch : v)
        if (ch == '\n' || ch == '\r') ch = ' ';
    const auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\v' || ch == '\f'; };
    if (v.find('#') == std::string::npos && (v.empty() || (v.front() != '"' && !space(v.front()) && !space(v.back())))) return v;
    std::string out = "\"";
    for (char ch : v) out += ch == '"' ? std::string("\"\"") : std::string(1, ch);
    return out + "\"";
}

int button_index(std::string_view name) {
    for (unsigned i = 0; i < kWheelButtonCount; ++i)
        if (name == kNames[i]) return static_cast<int>(i);
    return -1;
}

}  // namespace

const char* wheel_button_name(unsigned i) { return i < kWheelButtonCount ? kNames[i] : ""; }
const char* wheel_button_label(unsigned i) { return i < kWheelButtonCount ? kLabels[i] : ""; }

// ---- Bindings ----

std::string WheelBinding::text() const {
    switch (kind) {
    case Kind::button: return "button:" + device + ":" + std::to_string(index);
    case Kind::axis: return "axis:" + device + ":" + std::to_string(index) + ":" + std::to_string(value);
    case Kind::hat: return "hat:" + device + ":" + std::to_string(index) + ":" + std::to_string(value);
    default: return "none";
    }
}

WheelBinding WheelBinding::parse(std::string_view text) {
    std::vector<std::string_view> parts;
    for (size_t at = 0;;) {
        const size_t colon = text.find(':', at);
        parts.push_back(text.substr(at, colon == std::string_view::npos ? std::string_view::npos : colon - at));
        if (colon == std::string_view::npos) break;
        at = colon + 1;
    }
    WheelBinding b;
    if (parts.size() < 3 || parts[1].empty()) return b;
    const auto index = to_int(parts[2]);
    if (!index || *index < 0 || *index > 255) return b;
    if (parts[0] == "button" && parts.size() == 3) {
        b.kind = Kind::button;
    } else if ((parts[0] == "axis" || parts[0] == "hat") && parts.size() == 4) {
        const auto value = to_int(parts[3]);
        if (!value) return {};
        if (parts[0] == "axis" && (*value < -1 || *value > 1)) return {};
        if (parts[0] == "hat" && *value != kHatUp && *value != kHatDown && *value != kHatLeft && *value != kHatRight)
            return {};
        b.kind = parts[0] == "axis" ? Kind::axis : Kind::hat;
        b.value = *value;
    } else {
        return b;
    }
    b.device = parts[1];
    b.index = *index;
    return b;
}

std::string WheelBinding::describe() const {
    const std::string on = name.empty() ? std::string() : " on " + name;
    switch (kind) {
    case Kind::button: return "Button " + std::to_string(index + 1) + on;
    case Kind::axis:
        return "Axis " + std::to_string(index + 1) + (value > 0 ? " +" : value < 0 ? " -" : "") + on;
    case Kind::hat:
        return "Hat " + std::to_string(index + 1) +
               (value == kHatUp ? " up" : value == kHatDown ? " down" : value == kHatLeft ? " left" : " right") + on;
    default: return "(none)";
    }
}

ForceSettings WheelSettings::force() const {
    ForceSettings f;
    f.strength = force_feedback ? static_cast<float>(force_strength) / 100.0f : 0.0f;
    f.centring = static_cast<float>(centring) / 100.0f;
    f.damper = static_cast<float>(damper) / 100.0f;
    f.game_forces = game_forces;
    f.invert = force_invert;
    return f;
}

// ---- The file ----

bool set_wheel_setting(WheelSettings& s, std::string_view key, std::string_view value, std::string& error) {
    auto bad = [&](const char* what) {
        error = std::string(key) + ": " + what;
        return false;
    };
    auto binding = [&](WheelBinding& b, bool analog = false) {
        WheelBinding p = WheelBinding::parse(value);
        if (p.empty() && value != "none" && !value.empty()) return bad("none, button:<device>:<n>, axis:<device>:<n>:<dir> or hat:<device>:<n>:<dir>");
        if (analog && !p.empty() && (p.kind != WheelBinding::Kind::axis || p.value != 0))
            return bad("none or an analog axis (axis:<device>:<n>:0)");
        b = p;
        return true;
    };
    auto boolean = [&](bool& b) {
        const auto v = to_bool(value);
        if (!v) return bad("on or off");
        b = *v;
        return true;
    };
    auto percent = [&](unsigned& u) {
        const auto v = to_int(value);
        if (!v || *v < 0 || *v > 100) return bad("0-100 (percent)");
        u = static_cast<unsigned>(*v);
        return true;
    };
    auto real = [&](float& f, float lo, float hi, const char* what) {
        const auto v = to_float(value);
        if (!v || *v < lo || *v > hi) return bad(what);
        f = *v;
        return true;
    };
    if (key == "enabled") return boolean(s.enabled);
    if (key == "steering") return binding(s.steering, true);
    if (key == "angle_source") {
        if (value != "axis" && value != "moza") return bad("axis or moza");
        s.angle_source = value;
        return true;
    }
    if (key == "moza_sdk") { s.moza_sdk = value; return true; }
    if (key == "rotation") return real(s.rotation, 90, 3600, "90-3600 (degrees)");
    if (key == "steering_range") return real(s.steering_range, 30, 3600, "30-3600 (degrees)");
    if (key == "steering_deadzone") return real(s.steering_deadzone, 0, 45, "0-45 (degrees)");
    if (key == "steering_centre") return real(s.steering_centre, -0.5f, 0.5f, "-0.5 to 0.5 (axis reading)");
    if (key == "steering_invert") return boolean(s.steering_invert);
    if (key == "combined_pedals") return boolean(s.combined_pedals);
    for (PedalSettings* p : {&s.accelerator, &s.brake}) {
        const std::string_view base = p == &s.accelerator ? "accelerator" : "brake";
        if (!key.starts_with(base)) continue;
        const std::string_view rest = key.substr(base.size());
        if (rest.empty()) return binding(p->axis, true);
        if (rest == "_rest") return real(p->rest, -1, 1, "-1 to 1 (axis reading)");
        if (rest == "_full") return real(p->full, -1, 1, "-1 to 1 (axis reading)");
        if (rest == "_deadzone_low") return percent(p->deadzone_low);
        if (rest == "_deadzone_high") return percent(p->deadzone_high);
        if (rest == "_gentle") return percent(p->gentle);
    }
    if (key.starts_with("button_")) {
        const int i = button_index(key.substr(7));
        if (i < 0) return bad("no such button");
        return binding(s.buttons[static_cast<size_t>(i)]);
    }
    if (key == "default_buttons") return boolean(s.default_buttons);
    if (key == "force_feedback") return boolean(s.force_feedback);
    if (key == "force_strength") return percent(s.force_strength);
    if (key == "centring") return percent(s.centring);
    if (key == "damper") return percent(s.damper);
    if (key == "game_forces") return boolean(s.game_forces);
    if (key == "force_invert") return boolean(s.force_invert);
    if (key == "tbg2_mode") {
        if (value != "lgdev" && value != "pad") return bad("lgdev or pad");
        s.tbg2_mode = value;
        return true;
    }
    if (key == "pad_accelerator" || key == "pad_brake") {
        const int i = button_index(value);
        if (i < 0 || i >= 16) return bad("a DualShock button (circle, cross, r2, ...)");
        (key == "pad_accelerator" ? s.pad.accelerator : s.pad.brake) = static_cast<Control>(i);
        return true;
    }
    if (key == "pad_steering_gain") return real(s.pad.steering_gain, 0.25f, 4.0f, "0.25-4");
    return bad("no such setting");
}

std::string wheel_settings_text(const WheelSettings& s) {
    std::string t;
    auto line = [&](const std::string& key, const std::string& value) { t += key + " = " + value + "\n"; };
    auto onoff = [](bool b) { return std::string(b ? "on" : "off"); };
    t += "# A steering wheel, pedals, a shifter: any device (docs/wheels.md). off: none.\n";
    line("enabled", onoff(s.enabled));
    t += "# The wheel's axis (none: the first wheel there is), or MOZA's physical angle (angle_source = moza).\n";
    line("steering", s.steering.text());
    line("angle_source", s.angle_source);
    line("moza_sdk", quoted(s.moza_sdk));
    t += "# Degrees the wheel turns lock to lock (as its own software is set), and how many of them give the\n"
         "# game's full lock; a dead zone (degrees) at the centre; the centre's reading.\n";
    line("rotation", num(s.rotation));
    line("steering_range", num(s.steering_range));
    line("steering_deadzone", num(s.steering_deadzone));
    line("steering_centre", num(s.steering_centre));
    line("steering_invert", onoff(s.steering_invert));
    t += "# The pedals: an axis each (or one for both: combined_pedals), released and floored readings, dead zones, gentler at the start.\n";
    line("combined_pedals", onoff(s.combined_pedals));
    for (const PedalSettings* p : {&s.accelerator, &s.brake}) {
        const std::string base = p == &s.accelerator ? "accelerator" : "brake";
        line(base, p->axis.text());
        line(base + "_rest", num(p->rest));
        line(base + "_full", num(p->full));
        line(base + "_deadzone_low", std::to_string(p->deadzone_low));
        line(base + "_deadzone_high", std::to_string(p->deadzone_high));
        line(base + "_gentle", std::to_string(p->gentle));
    }
    t += "# The controller's buttons from any device (a shifter's gates, a handbrake, a button box).\n";
    for (unsigned i = 0; i < kWheelButtonCount; ++i) line(std::string("button_") + kNames[i], s.buttons[i].text());
    line("default_buttons", onoff(s.default_buttons));
    t += "# Force feedback: strength, centring spring, damper (percent); tbg2's own effects; a motor turning the\n"
         "# other way.\n";
    line("force_feedback", onoff(s.force_feedback));
    line("force_strength", std::to_string(s.force_strength));
    line("centring", std::to_string(s.centring));
    line("damper", std::to_string(s.damper));
    line("game_forces", onoff(s.game_forces));
    line("force_invert", onoff(s.force_invert));
    t += "# Tokyo Bus Guide 2: lgdev (its own wheel support) or pad (the wheel as the controller, as in the first game).\n";
    line("tbg2_mode", s.tbg2_mode);
    t += "# The wheel as the controller: the pedals' buttons and the stick's gain.\n";
    line("pad_accelerator", kNames[s.pad.accelerator < 16 ? s.pad.accelerator : kCtlR2]);
    line("pad_brake", kNames[s.pad.brake < 16 ? s.pad.brake : kCtlL2]);
    line("pad_steering_gain", num(s.pad.steering_gain));
    return t;
}

}  // namespace tokyobus
