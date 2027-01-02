// The settings file and the controller from its bindings (settings.hpp). Runtime code: no std::format.
#include "settings.hpp"
#include "qilin/host/settings_storage.hpp"

#include <map>
#include <mutex>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <sstream>
#include <set>

#include "qilin/host/file_store.hpp"
#include "qilin/host/pad.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {
namespace host = qilin::host;

namespace {

constexpr const char* kControlNames[kControlCount] = {
    "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3", "start", "select",
    "up", "down", "left", "right",
    "left_stick_up", "left_stick_down", "left_stick_left", "left_stick_right",
    "right_stick_up", "right_stick_down", "right_stick_left", "right_stick_right", "mute", "screenshot"};
constexpr const char* kControlLabels[kControlCount] = {
    "Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3 (left stick, pressed)", "R3 (right stick, pressed)",
    "START", "SELECT", "D-pad up", "D-pad down", "D-pad left", "D-pad right",
    "Left stick up", "Left stick down", "Left stick left", "Left stick right",
    "Right stick up", "Right stick down", "Right stick left", "Right stick right", "Mute the sound", "Take a screenshot"};

// Each control's button as the DualShock 2 reports it (PadState): its bit, and its place among the pressures (or -1).
struct Ds2Button {
    uint16_t bit;
    int pressure;
};
constexpr Ds2Button kDs2[kButtonCount] = {
    {kPs2Cross, kPressCross}, {kPs2Circle, kPressCircle}, {kPs2Square, kPressSquare}, {kPs2Triangle, kPressTriangle},
    {kPs2L1, kPressL1}, {kPs2R1, kPressR1}, {kPs2L2, kPressL2}, {kPs2R2, kPressR2},
    {kPs2L3, -1}, {kPs2R3, -1}, {kPs2Start, -1}, {kPs2Select, -1},
    {kPs2Up, kPressUp}, {kPs2Down, kPressDown}, {kPs2Left, kPressLeft}, {kPs2Right, kPressRight},
};

constexpr const char* kColourAids[] = {"off", "red", "green", "blue"};  // (ColourAid's order: protan, deutan, tritan)

struct PadName {
    const char* name;   // in the file
    const char* label;  // in the menu
    uint32_t bit;
};
constexpr PadName kPadNames[] = {
    {"Up", "Pad Up", host::kPadUp},       {"Down", "Pad Down", host::kPadDown},  {"Left", "Pad Left", host::kPadLeft},
    {"Right", "Pad Right", host::kPadRight}, {"A", "Pad A", host::kPadA},           {"B", "Pad B", host::kPadB},
    {"X", "Pad X", host::kPadX},          {"Y", "Pad Y", host::kPadY},           {"Start", "Pad Start", host::kPadStart},
    {"Back", "Pad Back", host::kPadBack}, {"Guide", "Pad Guide", host::kPadGuide},
    {"LB", "Pad LB", host::kPadLB},       {"RB", "Pad RB", host::kPadRB},        {"LT", "Pad LT", host::kPadLT},
    {"RT", "Pad RT", host::kPadRT},       {"L3", "Pad L3", host::kPadL3},        {"R3", "Pad R3", host::kPadR3},
    {"Misc", "Pad Share", host::kPadMisc}, {"P1", "Pad paddle P1", host::kPadP1}, {"P2", "Pad paddle P2", host::kPadP2},
    {"P3", "Pad paddle P3", host::kPadP3}, {"P4", "Pad paddle P4", host::kPadP4}, {"Touchpad", "Pad touchpad", host::kPadTouchpad},
    {"RStickUp", "Pad right stick up", host::kPadRStickUp}, {"RStickDown", "Pad right stick down", host::kPadRStickDown},
    {"RStickLeft", "Pad right stick left", host::kPadRStickLeft}, {"RStickRight", "Pad right stick right", host::kPadRStickRight},
};

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
std::string lower(std::string s) {
    for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

// SDL's names of the keys that have a ',' or a '#' in them (",", "#" on a UK keyboard, the keypad's): the file spells
// them out, since a ',' separates a control's inputs and a '#' starts a comment. Written that way they read back; a
// "key:," the menu used to write left the control unreadable at the next start.
struct KeySpelling {
    const char* sdl;   // as SDL names it (Binding::key)
    const char* file;  // as the file writes it
};
constexpr KeySpelling kKeySpellings[] = {{",", "Comma"}, {"#", "Hash"}, {"Keypad ,", "Keypad Comma"}, {"Keypad #", "Keypad Hash"}};

std::string key_in_file(const std::string& name) {
    for (const KeySpelling& k : kKeySpellings)
        if (name == k.sdl) return k.file;
    return name;
}
std::string key_from_file(const std::string& name) {
    for (const KeySpelling& k : kKeySpellings)
        if (lower(name) == lower(k.file)) return k.sdl;
    return name;
}

bool parse_binding(const std::string& text, Binding& b, std::string& why) {
    const std::string t = trim(text);
    if (lower(t) == "mouse") {
        b = {Binding::kMouse, 0, {}};
        return true;
    }
    const size_t colon = t.find(':');
    if (colon == std::string::npos) {
        why = "'" + t + "' isn't an input: write pad:<button>, key:<key> or mouse";
        return false;
    }
    const std::string kind = lower(trim(t.substr(0, colon))), name = trim(t.substr(colon + 1));
    if (kind == "pad") {
        for (const PadName& p : kPadNames)
            if (lower(name) == lower(p.name)) {
                b = {Binding::kPad, p.bit, {}};
                return true;
            }
        why = "'" + name + "' isn't a pad button (Up Down Left Right A B X Y Start Back Guide LB RB LT RT L3 R3 Misc P1 P2 P3 P4 Touchpad RStickUp RStickDown RStickLeft RStickRight)";
        return false;
    }
    if (kind == "key") {
        if (name.empty()) {
            why = "key: needs a key's name";
            return false;
        }
        if (key_reserved(name)) {
            why = "key:" + name + " is kept for the program (Escape and F1 open the settings menu, F3 the frame times, F9 a capture, F11 is full screen)";
            return false;
        }
        b = {Binding::kKey, 0, key_from_file(name)};
        return true;
    }
    why = "'" + kind + "' isn't a kind of input (pad, key, mouse)";
    return false;
}

Binding pad(uint32_t bit) { return {Binding::kPad, bit, {}}; }
Binding key(const char* name) { return {Binding::kKey, 0, name}; }

const char* scaling_name(host::Scaling s) {
    switch (s) {
        case host::Scaling::integer: return "integer";
        case host::Scaling::stretch: return "stretch";
        case host::Scaling::fit: break;
    }
    return "fit";
}

}  // namespace

const char* control_name(Control c) { return kControlNames[c]; }
const char* control_label(Control c) { return kControlLabels[c]; }

const char* pad_button_name(uint32_t bit) {
    for (const PadName& p : kPadNames)
        if (p.bit == bit) return p.name;
    return nullptr;
}

bool key_reserved(const std::string& name) {
    const std::string l = lower(trim(name));
    return l == "escape" || l == "f1" || l == "f3" || l == "f9" || l == "f11";
}

std::string binding_text(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return "mouse";
        case Binding::kKey: return "key:" + key_in_file(b.key);
        case Binding::kPad:
            if (const char* n = pad_button_name(b.pad)) return std::string("pad:") + n;
    }
    return "?";
}

std::string binding_label(const Binding& b) {
    switch (b.kind) {
        case Binding::kMouse: return "Mouse";
        case Binding::kKey: return b.key;
        case Binding::kPad:
            for (const PadName& p : kPadNames)
                if (p.bit == b.pad) return p.label;
    }
    return "?";
}

namespace {
std::atomic<SettingsGame> g_settings_game{SettingsGame::tbg1};
}  // namespace

void set_settings_game(SettingsGame game) { g_settings_game.store(game, std::memory_order_relaxed); }
SettingsGame settings_game() { return g_settings_game.load(std::memory_order_relaxed); }

// The DualShock 2's face buttons where they sit: cross at the bottom, circle on the right, square on the left, triangle
// at the top, which on an Xbox-style pad are A, B, X and Y; the game's pedals on the triggers, so that their pull is
// the pedal's pressure: L2 and R2 for tbg1 (its brake and accelerator), L1 and R1 for tbg2 (its brake and
// accelerator; L2 and R2 on the shoulder buttons there). The keyboard's layout, the sister projects': arrows the
// D-pad, Z cross, X circle, A square, S triangle, Q L1, W R1, 1 L2, 2 R2, Return START, Backspace SELECT; C and V the
// sticks pressed, I J K L the left stick, the keypad's 8 4 2 6 the right.
Settings default_settings() {
    Settings s;
    s.controls[kCtlCross] = {pad(host::kPadA), key("Z")};
    s.controls[kCtlCircle] = {pad(host::kPadB), key("X")};
    s.controls[kCtlSquare] = {pad(host::kPadX), key("A")};
    s.controls[kCtlTriangle] = {pad(host::kPadY), key("S")};
    s.controls[kCtlL1] = {pad(host::kPadLB), key("Q")};
    s.controls[kCtlR1] = {pad(host::kPadRB), key("W")};
    s.controls[kCtlL2] = {pad(host::kPadLT), key("1")};
    s.controls[kCtlR2] = {pad(host::kPadRT), key("2")};
    s.controls[kCtlL3] = {pad(host::kPadL3), key("C")};
    s.controls[kCtlR3] = {pad(host::kPadR3), key("V")};
    s.controls[kCtlStart] = {pad(host::kPadStart), key("Return")};
    s.controls[kCtlSelect] = {pad(host::kPadBack), key("Backspace")};
    s.controls[kCtlUp] = {pad(host::kPadUp), key("Up")};
    s.controls[kCtlDown] = {pad(host::kPadDown), key("Down")};
    s.controls[kCtlLeft] = {pad(host::kPadLeft), key("Left")};
    s.controls[kCtlRight] = {pad(host::kPadRight), key("Right")};
    s.controls[kCtlLeftUp] = {key("I")};
    s.controls[kCtlLeftDown] = {key("K")};
    s.controls[kCtlLeftLeft] = {key("J")};
    s.controls[kCtlLeftRight] = {key("L")};
    s.controls[kCtlRightUp] = {key("Keypad 8")};
    s.controls[kCtlRightDown] = {key("Keypad 2")};
    s.controls[kCtlRightLeft] = {key("Keypad 4")};
    s.controls[kCtlRightRight] = {key("Keypad 6")};
    if (settings_game() == SettingsGame::tbg2) {
        s.controls[kCtlL1] = {pad(host::kPadLT), key("Q")};
        s.controls[kCtlR1] = {pad(host::kPadRT), key("W")};
        s.controls[kCtlL2] = {pad(host::kPadLB), key("1")};
        s.controls[kCtlR2] = {pad(host::kPadRB), key("2")};
    }
    s.wheel.pad = default_pad_mapping(settings_game() == SettingsGame::tbg2);
    return s;
}

void default_control(Settings& s, Control c) {
    const auto own = default_settings().controls[c];
    for (auto& list : s.controls) std::erase_if(list, [&own](const Binding& b) { return std::find(own.begin(), own.end(), b) != own.end(); });
    s.controls[c] = own;
}

void default_picture(Settings& s) {
    const Settings d = default_settings();
    s.scaling = d.scaling;
    s.smooth = d.smooth;
    s.look = d.look;
    s.scanlines = d.scanlines;
    s.mask = d.mask;
    s.render_resolution = d.render_resolution;
    s.aspect_ratio = d.aspect_ratio;
    s.hud = d.hud;
    s.hud_placement = d.hud_placement;
    s.hud_inset_x = d.hud_inset_x;
    s.hud_inset_y = d.hud_inset_y;
    s.draw_distance = d.draw_distance;
    s.anisotropy = d.anisotropy;
    s.texture_packs = d.texture_packs;
    s.dump_textures = d.dump_textures;
    s.smaa = d.smaa;
    s.fsr = d.fsr;
    s.sharpness = d.sharpness;
    s.brightness = d.brightness, s.contrast = d.contrast, s.gamma = d.gamma, s.saturation = d.saturation;
    s.colour_aid = d.colour_aid, s.colour_aid_strength = d.colour_aid_strength;
    s.ease_off = d.ease_off;
}

void set_picture_preset(Settings& s, PicturePreset preset) {
    const bool light = preset == PicturePreset::light, best = preset == PicturePreset::best;
    s.render_resolution = light ? 1 : best ? 0 : 2;
    s.anisotropy = light ? 1 : best ? 16 : 4;
    s.smaa = best;
    s.fsr = !best;  // (best is drawn as large as the window holds: nothing to scale up)
}

void least_delay(Settings& s) {
    s.vsync = false;
    s.low_latency = true;  // (for when vsync is put back)
}

Settings eased(const Settings& s) {
    Settings e = s;
    e.smaa = e.fsr = false;
    e.frame_rate = kFrameRateOriginal;
    e.game_frame_rate = kGameFrameRateOriginal;  // (half the drawing, before the system slows the game itself)
    return e;
}

std::string touch_places_text(const TouchPlaces& places) {
    std::string out;
    for (size_t i = 0; i < places.size(); ++i)
        if (places[i] != TouchOffset{})
            out += (out.empty() ? "" : ", ") + std::string(kTouchPartNames[i]) + " " + std::to_string(places[i].in) + " " + std::to_string(places[i].up);
    return out.empty() ? "default" : out;
}

bool parse_touch_places(const std::string& text, TouchPlaces& places) {
    TouchPlaces read{};
    if (const std::string v = lower(trim(text)); !v.empty() && v != "default") {
        std::istringstream items(v);
        for (std::string item; std::getline(items, item, ',');) {
            std::istringstream words(item);
            std::string name, more;
            TouchOffset at;
            if (!(words >> name >> at.in >> at.up) || (words >> more) || std::abs(at.in) > 1000 || std::abs(at.up) > 1000) return false;
            size_t i = 0;
            while (i < read.size() && name != kTouchPartNames[i]) ++i;
            if (i == read.size()) return false;
            read[i] = at;
        }
    }
    places = read;
    return true;
}

void set_original_display(Settings& s, bool original) {
    if (original == bool(s.enhanced_display)) return;
    if (original) {
        s.enhanced_display = std::make_shared<Settings>(s);
        s.anisotropy = 1;
        s.smaa = false;
        s.fsr = false;
        s.smooth = false;
        s.look = qilin::host::Look::plain;
        s.render_resolution = 1;
        s.frame_rate = kFrameRateOriginal;
        s.texture_packs = false;
        s.aspect_ratio = "4:3";
        if (s.scaling == host::Scaling::stretch) s.scaling = host::Scaling::fit;
        s.game_frame_rate = kGameFrameRateOriginal;
        s.hud = Settings{}.hud;
        s.hud_placement = "original";
        s.draw_distance = 1;  // (the game's own far plane: a longer one shows what the console never drew)
        s.brightness = s.contrast = s.gamma = s.saturation = 100;  // (the aid for colour blindness stays: it is for the eye, not the picture)
        return;
    }
    const auto enhanced = std::move(s.enhanced_display);
    s.anisotropy = enhanced->anisotropy;
    s.smaa = enhanced->smaa;
    s.fsr = enhanced->fsr;
    s.smooth = enhanced->smooth;
    s.look = enhanced->look;
    s.render_resolution = enhanced->render_resolution;
    s.frame_rate = enhanced->frame_rate;
    s.texture_packs = enhanced->texture_packs;
    s.aspect_ratio = enhanced->aspect_ratio;
    s.scaling = enhanced->scaling;
    s.game_frame_rate = enhanced->game_frame_rate;
    s.hud = enhanced->hud;
    s.hud_placement = enhanced->hud_placement;
    s.draw_distance = enhanced->draw_distance;
    s.brightness = enhanced->brightness, s.contrast = enhanced->contrast;
    s.gamma = enhanced->gamma, s.saturation = enhanced->saturation;
}

// Expand preset keys from older settings files.
static bool read_legacy_preset(Settings& s, const std::string& name) {
    if (name == "original" || name == "low-end") {
        s.render_resolution = 1, s.anisotropy = 1, s.smaa = false, s.fsr = false;
    } else if (name == "desktop") {
        s.render_resolution = 3, s.anisotropy = 16, s.smaa = true, s.fsr = false;
    } else {
        return false;
    }
    return true;
}

host::Picture picture_of(const Settings& s) {
    host::Picture p;
    p.scaling = s.scaling;
    p.smooth = s.smooth;
    p.smaa = s.smaa, p.fsr = s.fsr, p.sharpness = float(s.sharpness) / 100.0f;
    p.look = s.look;
    p.scanlines = float(s.scanlines) / 100.0f;
    p.mask = float(s.mask) / 100.0f;
    p.vsync = s.vsync;
    p.low_latency = s.low_latency;
    p.match_refresh = s.match_refresh;
    p.variable_refresh = s.variable_refresh;
    p.brightness = static_cast<uint8_t>(s.brightness), p.contrast = static_cast<uint8_t>(s.contrast);
    p.gamma = static_cast<uint8_t>(s.gamma), p.saturation = static_cast<uint8_t>(s.saturation);
    p.colour_aid = s.colour_aid;
    p.colour_aid_strength = static_cast<uint8_t>(s.colour_aid_strength);
    return p;
}

double display_paced_hz(unsigned frame_rate, double display_hz) {
    if (frame_rate != kFrameRateDisplay || !std::isfinite(display_hz) || display_hz <= 0.0) return 0.0;
    // A display near 60 Hz, or one refreshing a whole number of times for each (120 Hz, 240 Hz): its pace.
    for (int k = 1; k <= 4; ++k) {
        const double hz = display_hz / k;
        if (hz >= 59.5 && hz <= 60.5) return hz;
    }
    return 0.0;
}

const char* frame_rate_text(unsigned frame_rate) { return frame_rate == kFrameRateDisplay ? "display" : "original"; }
const char* game_frame_rate_text(unsigned game_frame_rate) { return game_frame_rate == kGameFrameRate60 ? "60" : "original"; }

namespace {

// Every line; a bad one stops it, or with keep_going is said and skipped (the rest still read).
bool parse_lines(const std::string& text, Settings& out, std::vector<std::string>& errors, bool keep_going) {
    Settings s = default_settings();
    std::istringstream in(text);
    std::string line, section;
    bool seen[kControlCount] = {};
    std::set<std::string> scalar_seen;
    for (int n = 1; std::getline(in, line); ++n) {
      const auto one = [&]() -> bool {
        const auto fail = [&](const std::string& why) {
            errors.push_back("line " + std::to_string(n) + ": " + why);
            return false;
        };
        if (line.find('\0') != std::string::npos) return fail("a setting contains a NUL character");
        if (n == 1 && line.starts_with("\xEF\xBB\xBF")) line.erase(0, 3);  // (a byte-order mark, as some editors save)
        // A # starts a comment, except inside a value written in double quotes (a display or a
        // sound device can be called "Speakers #2"); there, "" is a quote.
        std::string value;
        if (const size_t hash = line.find('#'), eq = line.find('='); eq != std::string::npos && (hash == std::string::npos || eq < hash)) {
            const std::string rest = trim(line.substr(eq + 1));
            if (!rest.empty() && rest.front() == '"') {
                size_t at = 1;
                for (;; ++at) {
                    if (at >= rest.size()) return fail("a value that opens with a quote needs its closing quote");
                    if (rest[at] != '"') value += rest[at];
                    else if (at + 1 < rest.size() && rest[at + 1] == '"') value += '"', ++at;
                    else break;
                }
                const std::string after = trim(rest.substr(at + 1));
                if (!after.empty() && after.front() != '#') return fail("unexpected text after the closing quote");
            } else {
                value = trim(rest.substr(0, rest.find('#')));
            }
            line.erase(eq + 1);
        } else if (hash != std::string::npos) {
            line.erase(hash);
        }
        line = trim(line);
        if (line.empty()) return true;
        if (line.front() == '[') {
            if (line.back() != ']') return fail("a section is written [name]");
            section = lower(trim(line.substr(1, line.size() - 2)));
            if (section != "display" && section != "performance" && section != "sound" && section != "controls" && section != "console" && section != "wheel")
                return fail("there's no section [" + section + "] (display, performance, controls, sound, console, wheel)");
            return true;
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return fail("expected name = value");
        const std::string name = lower(trim(line.substr(0, eq)));
        // (Each of the DualShock's controls is checked by its own below; rumble, rumble_strength and stick_deadzone, as
        // every other section's settings, here: a second line silently winning over the first was a mistake unsaid.)
        const bool scalar = section != "controls" || name == "stick_deadzone" || name == "rumble" || name == "rumble_strength" || name == "pause_on_disconnect" || name == "trigger_deadzone" ||
                            name == "steering_reach" || name == "steering_gentle" || name == "key_steering" || name == "key_pedals" || name == "key_pedals_most" || name == "trigger_gentle" ||
                            name == "tilt_steering" || name == "tilt_full" || name.starts_with("touch_") || name == "phone_rumble";
        if (!section.empty() && scalar && section != "?" && !scalar_seen.insert(section + "." + name).second)
            return fail("'" + name + "' is set twice");
        if (section.empty()) return fail("'" + name + "' comes before any [section]");
        if (section == "?") return true;  // under a section that isn't one (said once, at its line)
        const std::string v = lower(value);
        const auto boolean = [&](bool& to) {
            if (v == "true") to = true;
            else if (v == "false") to = false;
            else return fail(name + " is true or false");
            return true;
        };
        const auto number = [&](unsigned& to, unsigned lo, unsigned hi) {
            unsigned x = 0;
            bool ok = !v.empty() && v.size() <= 4;
            for (char ch : v) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
            if (!ok || x < lo || x > hi) return fail(name + " is a whole number from " + std::to_string(lo) + " to " + std::to_string(hi));
            to = x;
            return true;
        };
        if (section == "display") {
            if (name == "preset") {
                if (!read_legacy_preset(s, v)) return fail("the presets are original, low-end and desktop");
            } else if (name == "fullscreen") {
                if (!boolean(s.fullscreen)) return false;
            } else if (name == "monitor") {
                s.monitor = value;
            } else if (name == "window_width" || name == "window_height") {
                unsigned x = 0;
                if (v != "0" && !number(x, 200, 9999)) return false;
                (name == "window_width" ? s.window_width : s.window_height) = x;
            } else if (name == "window_x" || name == "window_y") {
                int& to = name == "window_x" ? s.window_x : s.window_y;
                if (v == "center") {
                    to = kWindowCentered;
                } else {
                    // A whole number, maybe negative (a display left of or above the main one).
                    const bool negative = !v.empty() && v.front() == '-';
                    const std::string digits = negative ? v.substr(1) : v;
                    bool good = !digits.empty() && digits.size() <= 5;
                    int x = 0;
                    for (char ch : digits) good = good && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + (ch - '0');
                    if (!good || x > 32767) return fail(name + " is center or a whole number from -32767 to 32767");
                    to = negative ? -x : x;
                }
            } else if (name == "window_maximized") {
                if (!boolean(s.window_maximized)) return false;
            } else if (name == "menu_language") {
                bool known = v == "system";
                if (known) s.menu_language = 0;
                for (unsigned i = 0; i < std::size(kMenuLanguages); ++i)
                    if (v == kMenuLanguages[i]) s.menu_language = i + 1, known = true;
                if (!known) return fail("menu_language is system, english, german, french, spanish or italian");
            } else if (name == "menu_size") {
                if (!number(s.menu_size, Settings::kMenuSizeLeast, Settings::kMenuSizeMost)) return false;
            } else if (name == "pause_unfocused") {
                if (!boolean(s.pause_unfocused)) return false;
            } else if (name == "pause_asleep") {
                if (!boolean(s.pause_asleep)) return false;
            } else if (name == "scaling") {
                if (v == "integer") s.scaling = host::Scaling::integer;
                else if (v == "fit") s.scaling = host::Scaling::fit;
                else if (v == "stretch") s.scaling = host::Scaling::stretch;
                else return fail("scaling is integer, fit or stretch");
            } else if (name == "smooth") {
                if (!boolean(s.smooth)) return false;
            } else if (name == "look") {
                if (v == "plain") s.look = host::Look::plain;
                else if (v == "crt") s.look = host::Look::crt;
                else return fail("look is plain or crt");
            } else if (name == "scanlines") {
                if (!number(s.scanlines, 0, 100)) return false;
            } else if (name == "mask") {
                if (!number(s.mask, 0, 100)) return false;
            } else if (name == "render_resolution") {
                if (v == "window") s.render_resolution = 0;
                else if (!number(s.render_resolution, 1, 4)) return fail("render_resolution is 1, 2, 3, 4 or window");
            } else if (name == "aspect_ratio") {
                if (v != "auto" && v != "4:3" && v != "16:9" && v != "16:10" && v != "21:9" && v != "64:27" && v != "32:9")
                    return fail("aspect_ratio is 4:3, 16:9, 16:10, 21:9, 32:9 or auto");
                s.aspect_ratio = v == "64:27" ? "21:9" : v;  // (what 21:9 was before, in old files)
            } else if (name == "hud") {
                if (v != "edges" && v != "middle" && v != "stretched") return fail("hud is edges, middle or stretched");
                s.hud = v;
            } else if (name == "hud_placement") {
                if (v != "original" && v != "custom") return fail("hud_placement is original or custom");
                s.hud_placement = v;
            } else if (name == "hud_inset_x") {
                if (!number(s.hud_inset_x, 0, 25)) return false;
            } else if (name == "hud_inset_y") {
                if (!number(s.hud_inset_y, 0, 25)) return false;
            } else if (name == "draw_distance") {
                unsigned multiplier = 1;
                if (!number(multiplier, 1, 16)) return false;
                if (multiplier & (multiplier - 1)) return fail("draw_distance is 1, 2, 4, 8 or 16");
                s.draw_distance = multiplier;
            } else if (name == "anisotropy") {
                unsigned a = 0;  // (not stored until it is known good: a refused 3 mustn't stay)
                if (!number(a, 1, 16)) return false;
                if (a & (a - 1)) return fail("anisotropy is 1, 2, 4, 8 or 16");
                s.anisotropy = a;
            } else if (name == "texture_packs") {
                if (!boolean(s.texture_packs)) return false;
            } else if (name == "dump_textures") {
                if (!boolean(s.dump_textures)) return false;
            } else if (name == "smaa") {
                if (!boolean(s.smaa)) return false;
            } else if (name == "fsr") {
                if (!boolean(s.fsr)) return false;
            } else if (name == "sharpness") {
                if (!number(s.sharpness, 0, 100)) return false;
            } else if (name == "brightness" || name == "contrast") {
                if (!number(name == "contrast" ? s.contrast : s.brightness, 50, 150)) return false;
            } else if (name == "gamma") {
                if (!number(s.gamma, 50, 200)) return false;
            } else if (name == "saturation") {
                if (!number(s.saturation, 0, 200)) return false;
            } else if (name == "colour_aid") {
                size_t i = 0;
                while (i < std::size(kColourAids) && v != kColourAids[i]) ++i;
                if (i == std::size(kColourAids)) return fail("colour_aid is off, red, green or blue");
                s.colour_aid = static_cast<host::ColourAid>(i);
            } else if (name == "colour_aid_strength") {
                if (!number(s.colour_aid_strength, 0, 100)) return false;
            } else if (name == "gpu") {
                s.gpu = value;
            } else {
                return fail("[display] has no '" + name +
                            "' (fullscreen monitor window_width window_height window_x window_y window_maximized menu_size menu_language pause_unfocused pause_asleep scaling smooth look scanlines mask render_resolution aspect_ratio hud "
                            "hud_placement hud_inset_x hud_inset_y draw_distance anisotropy texture_packs dump_textures smaa fsr sharpness brightness contrast gamma saturation colour_aid colour_aid_strength gpu)");
            }
            return true;
        }
        if (section == "performance") {
            if (name == "frame_rate") {
                if (v == "original") s.frame_rate = kFrameRateOriginal;
                else if (v == "display") s.frame_rate = kFrameRateDisplay;
                else return fail("frame_rate is original or display");
            } else if (name == "game_frame_rate") {
                if (v == "original") s.game_frame_rate = kGameFrameRateOriginal;
                else if (v == "60") s.game_frame_rate = kGameFrameRate60;
                else return fail("game_frame_rate is original or 60");
            } else if (name == "vsync") {
                if (!boolean(s.vsync)) return false;
            } else if (name == "low_latency") {
                if (!boolean(s.low_latency)) return false;
            } else if (name == "match_refresh") {
                if (!boolean(s.match_refresh)) return false;
            } else if (name == "variable_refresh") {
                if (!boolean(s.variable_refresh)) return false;
            } else if (name == "performance_overlay") {
                if (!boolean(s.performance_overlay)) return false;
            } else if (name == "ease_off") {
                if (!boolean(s.ease_off)) return false;
            } else {
                return fail("[performance] has no '" + name + "' (frame_rate game_frame_rate vsync low_latency match_refresh variable_refresh performance_overlay ease_off)");
            }
            return true;
        }
        if (section == "sound") {
            if (name == "volume") {
                if (!number(s.volume, 0, 100)) return false;
            } else if (name == "stereo") {
                if (!boolean(s.stereo)) return false;
            } else if (name == "muted") {
                if (!boolean(s.muted)) return false;
            } else if (name == "night_mode") {
                if (!boolean(s.night_mode)) return false;
            } else if (name == "balance") {
                const bool left = v.starts_with('-');
                unsigned x = 0;
                const std::string digits = left ? v.substr(1) : v;
                bool good = !digits.empty() && digits.size() <= 3;
                for (char ch : digits) good = good && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
                if (!good || x > 100) return fail("balance is a whole number from -100 to 100");
                s.balance = left ? -static_cast<int>(x) : static_cast<int>(x);
            } else if (name == "mute_unfocused") {
                if (!boolean(s.mute_unfocused)) return false;
            } else if (name == "device") {
                s.sound_device = value;
            } else {
                return fail("[sound] has no '" + name + "' (volume stereo balance night_mode muted mute_unfocused device)");
            }
            return true;
        }
        if (section == "wheel") {
            std::string why;
            // (A file's path as written: on Linux and macOS its case matters. Every other [wheel] value is a word or a
            // device's GUID, read in lower case.)
            if (!set_wheel_setting(s.wheel, name, name == "moza_sdk" ? std::string_view(value) : std::string_view(v), why)) return fail(why);
            return true;
        }
        if (section == "console") {
            if (name == "time_zone") {
                const bool minus = !v.empty() && v.front() == '-';
                unsigned x = 0;
                const std::string digits = v.substr(!v.empty() && (v.front() == '-' || v.front() == '+') ? 1 : 0);
                bool ok = !digits.empty() && digits.size() <= 3;
                for (char ch : digits) ok = ok && std::isdigit(static_cast<unsigned char>(ch)), x = x * 10 + unsigned(ch - '0');
                const int minutes = minus ? -int(x) : int(x);
                if (!ok || minutes < -720 || minutes > 840) return fail("time_zone is minutes from UTC, -720 to 840 (540: Japan)");
                s.time_zone = minutes;
            } else {
                return fail("[console] has no '" + name + "' (time_zone)");
            }
            return true;
        }
        // [controls]
        if (name == "stick_deadzone") return number(s.stick_deadzone, 0, 50);
        if (name == "trigger_deadzone") return number(s.trigger_deadzone, 0, 50);
        if (name == "steering_reach") return number(s.steering_reach, 20, 100);
        if (name == "steering_gentle") return number(s.steering_gentle, 0, 100);
        if (name == "key_steering") return number(s.key_steering, 0, 1000);
        if (name == "key_pedals") return number(s.key_pedals, 0, 2000);
        if (name == "key_pedals_most") return number(s.key_pedals_most, 30, 100);
        if (name == "trigger_gentle") return number(s.trigger_gentle, 0, 100);
        if (name == "tilt_steering") return boolean(s.tilt_steering);
        if (name == "tilt_full") return number(s.tilt_full, 10, 60);
        if (name == "rumble") return boolean(s.rumble);
        if (name == "pause_on_disconnect") return boolean(s.pause_on_disconnect);
        if (name == "rumble_strength") return number(s.rumble_strength, 0, 100);
        if (name == "touch_controls") {
            if (v == "auto") s.touch = TouchMode::automatic;
            else if (v == "always") s.touch = TouchMode::always;
            else if (v == "off") s.touch = TouchMode::off;
            else return fail("touch_controls is auto, always or off");
            return true;
        }
        if (name == "touch_size") return number(s.touch_size, Settings::kTouchSizeLeast, Settings::kTouchSizeMost);
        if (name == "touch_opacity") return number(s.touch_opacity, Settings::kTouchOpacityLeast, 100);
        if (name == "touch_left_handed") return boolean(s.touch_left_handed);
        if (name == "touch_feel") return boolean(s.touch_feel);
        if (name == "phone_rumble") return boolean(s.phone_rumble);
        if (name == "touch_places")
            return parse_touch_places(value, s.touch_places) || fail("touch_places is default, or a control, how far in and how far up (gas -20 35, pad 0 10)");
        unsigned c = 0;
        while (c < kControlCount && name != kControlNames[c]) ++c;
        if (c == kControlCount)
            return fail("'" + name + "' isn't one of the DualShock 2's controls (cross circle square triangle l1 r1 l2 r2 l3 r3 "
                        "start select up down left right, left_stick_up/down/left/right, right_stick_up/down/left/right), mute, screenshot "
                        "or rumble, rumble_strength, pause_on_disconnect, stick_deadzone, trigger_deadzone, steering_reach, steering_gentle, "
                        "key_steering, key_pedals, key_pedals_most, trigger_gentle, tilt_steering, tilt_full, touch_controls, touch_size, touch_opacity, "
                        "touch_left_handed, touch_places, touch_feel, phone_rumble");
        if (seen[c]) return fail("'" + name + "' is set twice");
        seen[c] = true;
        std::vector<Binding> bindings;  // (the control's own are kept if the line doesn't read)
        std::istringstream items(value);
        for (std::string item; std::getline(items, item, ',');) {
            if (trim(item).empty()) continue;
            Binding b;
            std::string why;
            if (!parse_binding(item, b, why)) return fail(why);
            if (std::find(bindings.begin(), bindings.end(), b) != bindings.end())
                return fail(binding_text(b) + " is given to '" + name + "' twice");
            bindings.push_back(b);
        }
        s.controls[c] = std::move(bindings);
        return true;
      };
        if (!one()) {
            if (!keep_going) return false;
            // (A section that isn't one: what follows it belongs to none, until the next.)
            if (!line.empty() && line.front() == '[') section = "?";
        }
    }
    // Circle and cross for the wheel's pedals were the defaults written to every tokyobus.ini before; neither game has
    // its pedals there in any layout (pad_wheel.hpp), so that pair, as saved, takes this game's pedals instead.
    if (s.wheel.pad.accelerator == kCtlCircle && s.wheel.pad.brake == kCtlCross) {
        const WheelPadMapping pedals = default_pad_mapping(settings_game() == SettingsGame::tbg2);
        s.wheel.pad.accelerator = pedals.accelerator;
        s.wheel.pad.brake = pedals.brake;
    }
    // tbg2's shoulders as saved before its pedals moved to the triggers (L1 LB, R1 RB, L2 LT, R2 RT, the keys Q W 1 2,
    // all four untouched): the accelerator was a bumper, all or nothing, so they take today's defaults.
    if (settings_game() == SettingsGame::tbg2 && s.controls[kCtlL1] == std::vector<Binding>{pad(host::kPadLB), key("Q")} &&
        s.controls[kCtlR1] == std::vector<Binding>{pad(host::kPadRB), key("W")} &&
        s.controls[kCtlL2] == std::vector<Binding>{pad(host::kPadLT), key("1")} &&
        s.controls[kCtlR2] == std::vector<Binding>{pad(host::kPadRT), key("2")}) {
        const Settings defaults = default_settings();
        for (int c : {kCtlL1, kCtlR1, kCtlL2, kCtlR2}) s.controls[c] = defaults.controls[c];
    }
    out = std::move(s);
    return errors.empty();
}

}  // namespace

bool parse_settings(const std::string& text, Settings& out, std::string& error) {
    std::vector<std::string> errors;
    Settings s;
    if (!parse_lines(text, s, errors, false)) {
        error = errors.empty() ? std::string("unreadable") : errors.front();
        return false;
    }
    error.clear();
    out = std::move(s);
    return true;
}

Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors) {
    errors.clear();
    Settings s;
    parse_lines(text, s, errors, true);
    return s;
}

std::string settings_text(const Settings& s) {
    if (s.enhanced_display) {
        Settings saved = s;
        set_original_display(saved, false);
        return settings_text(saved);
    }
    const auto b = [](bool v) { return v ? "true" : "false"; };
    // A value as the file holds it: in quotes where it has a # (else a comment), opens with a
    // quote, or begins or ends with white space (a tab too), which reading would trim. A line
    // break can't be kept in a line: a name with one (from a driver) is written with spaces.
    const auto q = [](std::string v) {
        std::replace_if(v.begin(), v.end(), [](char ch) { return ch == '\n' || ch == '\r'; }, ' ');
        const auto space = [](char ch) { return std::isspace(static_cast<unsigned char>(ch)) != 0; };
        if (v.find('#') == std::string::npos && (v.empty() || (v.front() != '"' && !space(v.front()) && !space(v.back())))) return v;
        std::string out = "\"";
        for (char ch : v) out += ch == '"' ? std::string("\"\"") : std::string(1, ch);
        return out + "\"";
    };
    std::string t =
        "# The Tokyo Bus Guide QilinRecomp settings. The settings menu (F1 or Esc in the game) changes these and\n"
        "# saves them here; any text editor works too. Delete the file to get the defaults back.\n"
        "# Each line is name = value; # starts a comment. A value with a # in it is written in double\n"
        "# quotes (device = \"Speakers #2\"), and a quote inside those twice.\n"
        "\n"
        "[display]\n"
        "# Borderless full screen (F11 or Alt+Enter switch it), and on which display (its name; empty: the main one).\n"
        "fullscreen = " + std::string(b(s.fullscreen)) + "\n"
        "monitor = " + q(s.monitor) + "\n"
        "# The window, as last left (not in full screen): its size (0: the program's own), where it is (center, or\n"
        "# the top left corner's place on the desktop) and whether it's maximized.\n"
        "window_width = " + std::to_string(s.window_width) + "\n"
        "window_height = " + std::to_string(s.window_height) + "\n"
        "window_x = " + (s.window_x == kWindowCentered ? std::string("center") : std::to_string(s.window_x)) + "\n"
        "window_y = " + (s.window_y == kWindowCentered ? std::string("center") : std::to_string(s.window_y)) + "\n"
        "window_maximized = " + b(s.window_maximized) + "\n"
        "# The settings menu's and the overlays' size, 60 to 200 percent.\n"
        "menu_size = " + std::to_string(s.menu_size) + "\n"
        "# The menu's own language: system, english, german, french, spanish or italian.\n"
        "menu_language = " + std::string(s.menu_language >= 1 && s.menu_language <= std::size(kMenuLanguages) ? kMenuLanguages[s.menu_language - 1] : "system") + "\n"
        "# Pause the game while another window has the focus (it goes on when this one has it again); and when\n"
        "# the computer slept (the settings menu is open when it wakes).\n"
        "pause_unfocused = " + b(s.pause_unfocused) + "\n"
        "pause_asleep = " + b(s.pause_asleep) + "\n"
        "# The picture's size: integer (whole multiples of the game's, the sharpest), fit (the largest that\n"
        "# keeps its shape) or stretch (the whole window). smooth: filtered; false: nearest pixel.\n"
        "scaling = " + scaling_name(s.scaling) + "\n"
        "smooth = " + b(s.smooth) + "\n"
        "# Its look: plain, or crt (a CRT television: raster lines and phosphor stripes). For crt, how dark the\n"
        "# gaps between lines are and how strong the stripes, 0 to 100.\n"
        "look = " + (s.look == host::Look::crt ? "crt" : "plain") + "\n"
        "scanlines = " + std::to_string(s.scanlines) + "\n"
        "mask = " + std::to_string(s.mask) + "\n"
        "# render_resolution: the game drawn 1 to 4 times its own resolution each way (2: 1280 by 896), or window\n"
        "# (as many times as the window's height holds). Applies at once.\n"
        "render_resolution = " + (s.render_resolution == 0 ? std::string("window") : std::to_string(s.render_resolution)) + "\n"
        "# aspect_ratio: 4:3 (the game's), 16:9, 16:10, 21:9 (exactly that), 32:9, or auto (the screen's own\n"
        "# shape, at least 4:3): the streets seen wider, not stretched. Applies at once.\n"
        "aspect_ratio = " + s.aspect_ratio + "\n"
        "# hud: on a picture wider than 4:3, where the 2D goes: edges (each part of the driving HUD at the nearer\n"
        "# side; the menus stay in the middle), middle (all of it in the middle 4:3) or stretched (the whole width,\n"
        "# as the game draws it). hud_placement custom moves the HUD in from the picture's edges by hud_inset_x\n"
        "# percent of its width, and the parts at the top or bottom by hud_inset_y percent of its height (0 to 25\n"
        "# each); original leaves it where the game puts it.\n"
        "hud = " + s.hud + "\n"
        "hud_placement = " + s.hud_placement + "\n"
        "hud_inset_x = " + std::to_string(s.hud_inset_x) + "\n"
        "hud_inset_y = " + std::to_string(s.hud_inset_y) + "\n"
        "# draw_distance: 1 (original), 2, 4, 8 or 16.\n"
        "draw_distance = " + std::to_string(s.draw_distance) + "\n"
        "# anisotropy: texture filtering at least 1 (the game's own), 2, 4, 8 or 16: sharper roads at a slant.\n"
        "anisotropy = " + std::to_string(s.anisotropy) + "\n"
        "# texture_packs: replacements from textures/load in the data folder; dump_textures: every texture drawn\n"
        "# saved once to textures/dump (<width>x<height>_<hash>.png), to make a pack from. Both apply at once.\n"
        "texture_packs = " + b(s.texture_packs) + "\n"
        "dump_textures = " + b(s.dump_textures) + "\n"
        "# smaa: SMAA anti-aliasing (smooths jagged edges). fsr: AMD FSR 1 upscaling where the picture is shown\n"
        "# larger than it's drawn (not at whole multiples), with its sharpening, 0 to 100.\n"
        "smaa = " + b(s.smaa) + "\n"
        "fsr = " + b(s.fsr) + "\n"
        "sharpness = " + std::to_string(s.sharpness) + "\n"
        "# The picture's colours, in percent: brightness and contrast 50 to 150, gamma 50 to 200 (higher: lighter\n"
        "# shadows), saturation 0 (grey) to 200. All at 100 they are the game's own.\n"
        "brightness = " + std::to_string(s.brightness) + "\n"
        "contrast = " + std::to_string(s.contrast) + "\n"
        "gamma = " + std::to_string(s.gamma) + "\n"
        "saturation = " + std::to_string(s.saturation) + "\n"
        "# An aid for colour blindness: off, or the colour the eye sees weakly: red, green or blue. What it misses\n"
        "# goes into colours it tells apart, 0 to 100 percent of it.\n"
        "colour_aid = " + kColourAids[static_cast<size_t>(s.colour_aid)] + "\n"
        "colour_aid_strength = " + std::to_string(s.colour_aid_strength) + "\n"
        "# The graphics device, by name (empty: the best one). From the next start.\n"
        "gpu = " + q(s.gpu) + "\n"
        "\n"
        "[performance]\n"
        "# frame_rate: original (an NTSC console's 59.94 frames a second) or display (paced by a display near\n"
        "# 60 Hz instead: no judder there, the game 0.1% faster).\n"
        "frame_rate = " + frame_rate_text(s.frame_rate) + "\n"
        "# game_frame_rate: original (the game's own: Tokyo Bus Guide 2 drives at 30 frames a second) or 60\n"
        "# (Tokyo Bus Guide 2 drives at 60 too, by its own frame-rate setting; Tokyo Bus Guide has its own only).\n"
        "game_frame_rate = " + game_frame_rate_text(s.game_frame_rate) + "\n"
        "# vsync: true, no tearing; false, the lowest latency. low_latency: with vsync, at most one frame\n"
        "# waiting for the display.\n"
        "vsync = " + b(s.vsync) + "\n"
        "low_latency = " + b(s.low_latency) + "\n"
        "# Fullscreen on a display whose refresh isn't a multiple of 60 Hz (75, 144, 165 Hz): switch to the\n"
        "# highest refresh at the same resolution that is (120 Hz on a 144 Hz monitor), so frames are even.\n"
        "match_refresh = " + b(s.match_refresh) + "\n"
        "# A G-Sync, FreeSync or VRR display with it on in its driver: no switch and no locking to the refresh.\n"
        "variable_refresh = " + b(s.variable_refresh) + "\n"
        "# Frame rate, 1% and 0.1% lows and a graph of recent frame times in a corner (F3 switches it).\n"
        "performance_overlay = " + b(s.performance_overlay) + "\n"
        "# On a phone or tablet that is hot, or told to save its battery: the console's own pace and no anti-aliasing\n"
        "# or upscaling until that is over.\n"
        "ease_off = " + b(s.ease_off) + "\n"
        "\n"
        "[controls]\n"
        "# rumble: the DualShock 2's motors on the controller, at rumble_strength percent.\n"
        "rumble = " + b(s.rumble) + "\n"
        "rumble_strength = " + std::to_string(s.rumble_strength) + "\n"
        "# Open the settings menu, the game paused, when a controller that was playing is disconnected.\n"
        "pause_on_disconnect = " + b(s.pause_on_disconnect) + "\n"
        "# The sticks' dead zone: this much of their travel from the centre, 0 to 50, reads as the centre.\n"
        "stick_deadzone = " + std::to_string(s.stick_deadzone) + "\n"
        "# The triggers' dead zone, 0 to 50 percent: a trigger that doesn't come back all the way presses nothing. The\n"
        "# rest of its pull is the whole pedal, from a light touch to the floor.\n"
        "trigger_deadzone = " + std::to_string(s.trigger_deadzone) + "\n"
        "# The left stick: how much of its travel turns the steering wheel the whole way (20 to 100 percent), and how\n"
        "# much gentler it is near its middle (0 to 100).\n"
        "steering_reach = " + std::to_string(s.steering_reach) + "\n"
        "steering_gentle = " + std::to_string(s.steering_gentle) + "\n"
        "# Keys on the left stick turn it over this many milliseconds (0: at once; up to 1000), and a key or a button\n"
        "# on the accelerator or the brake presses it over this many (0: to the floor at once; up to 2000).\n"
        "key_steering = " + std::to_string(s.key_steering) + "\n"
        "key_pedals = " + std::to_string(s.key_pedals) + "\n"
        "# How far they press it, 30 to 100 percent (the games scold a driver who floors a pedal).\n"
        "key_pedals_most = " + std::to_string(s.key_pedals_most) + "\n"
        "# A trigger's light pulls lighter: 0 as it is, to 100.\n"
        "trigger_gentle = " + std::to_string(s.trigger_gentle) + "\n"
        "# A controller with motion sensors, or a phone or tablet, steers the bus by being tilted like a wheel, while it\n"
        "# is driven; tilt_full: the degrees that turn it the whole way, 10 to 60.\n"
        "tilt_steering = " + b(s.tilt_steering) + "\n"
        "tilt_full = " + std::to_string(s.tilt_full) + "\n"
        "# The controls drawn on the screen for fingers: auto (on a phone or tablet, once it is touched with no\n"
        "# controller connected), always, or off. Their size, 50 to 150 percent, how solid they are, 10 to 100\n"
        "# percent, and whether the bus is steered on the right.\n"
        "touch_controls = " + (s.touch == TouchMode::always ? "always" : s.touch == TouchMode::off ? "off" : "auto") + "\n"
        "touch_size = " + std::to_string(s.touch_size) + "\n"
        "touch_opacity = " + std::to_string(s.touch_opacity) + "\n"
        "touch_left_handed = " + b(s.touch_left_handed) + "\n"
        "# Where they are: default, or each moved one (gas, brake, buttons, pad, l2, r2, l1, r1, start, select,\n"
        "# settings) with how far, in thousandths of the screen: away from its edge, then up. The settings menu\n"
        "# moves them with a finger.\n"
        "touch_places = " + touch_places_text(s.touch_places) + "\n"
        "# A short tick of the phone's motor at each press; and, with no controller connected, the rumble on it.\n"
        "touch_feel = " + b(s.touch_feel) + "\n"
        "phone_rumble = " + b(s.phone_rumble) + "\n"
        "# The DualShock 2. Each of its controls takes a list of inputs, separated by commas; an empty list\n"
        "# leaves it unused. The settings menu's Controls page sets them by pressing them.\n"
        "#   pad:<button>  a controller's button by an Xbox pad's names: Up Down Left Right A B X Y Start Back\n"
        "#                 Guide LB RB LT RT L3 R3 (LT and RT give the button the button their pull as its pressure);\n"
        "#                 Misc (Share), P1 P2 P3 P4 (the paddles) and Touchpad where it has them; RStickUp RStickDown\n"
        "#                 RStickLeft RStickRight (the right stick, which presses a pedal as far as it is pushed)\n"
        "#   key:<name>    a key, as SDL names it: A-Z, 0-9, Up, Down, Left, Right, Space, Return, Backspace,\n"
        "#                 Tab, Left Shift, Keypad 8 ... (not Escape, F1, F3, F9 or F11: they're the program's)\n"
        "#   mouse         the mouse's left button\n"
        "# The face buttons are where they sit on the DualShock: cross at the bottom (an Xbox pad's A), circle on\n"
        "# the right (B). A controller's sticks are the DualShock's sticks; the left_stick_ and right_stick_ lines\n"
        "# are keys for them, each pushing its stick all the way. The pressure-sensitive buttons are pressed all\n"
        "# the way by a button or a key, part way by a trigger. mute and screenshot are the program's own: the sound off\n"
        "# and on, and the picture to a file (as F12 does).\n";
    for (unsigned c = 0; c < kControlCount; ++c) {
        t += kControlNames[c];
        t += " =";
        for (size_t i = 0; i < s.controls[c].size(); ++i) t += (i ? ", " : " ") + binding_text(s.controls[c][i]);
        t += "\n";
    }
    t += "\n"
         "[sound]\n"
         "# How loud, 0 to 100; stereo (false: mono); silent while another window has the keyboard\n"
         "# (mute_unfocused); and the playback device, by name (empty: the system's default).\n"
         "volume = " + std::to_string(s.volume) + "\n"
         "stereo = " + b(s.stereo) + "\n"
         "# The balance, -100 (left alone) to 100 (right alone); night mode: quiet things louder, loud ones held down;\n"
         "# muted: silent, the volume kept (the control mute switches it).\n"
         "balance = " + std::to_string(s.balance) + "\n"
         "night_mode = " + b(s.night_mode) + "\n"
         "muted = " + b(s.muted) + "\n"
         "mute_unfocused = " + b(s.mute_unfocused) + "\n"
         "device = " + q(s.sound_device) + "\n"
         "\n"
         "[console]\n"
         "# The console's clock: the time zone, in minutes from UTC (540: Japan, as a Japanese console keeps it;\n"
         "# 0: London; -300: New York). From the next start.\n"
         "time_zone = " + std::to_string(s.time_zone) + "\n";
    t += "\n[wheel]\n" + wheel_settings_text(s.wheel);
    return t;
}

std::filesystem::path settings_file(const std::filesystem::path& folder) { return folder / "tokyobus.ini"; }

namespace {
// Each settings file's bytes as last read or written here (any thread: the file writer's saves too).
std::mutex g_seen_lock;
std::map<std::filesystem::path, std::string>& last_seen() {
    static auto* const files = new std::map<std::filesystem::path, std::string>;
    return *files;
}
void seen(const std::filesystem::path& file, const std::string& bytes) {
    const std::lock_guard lock(g_seen_lock);
    last_seen()[file] = bytes;
}
}  // namespace

bool save_settings(const std::filesystem::path& folder, const Settings& s) {
    if (!s.save_allowed) return false;
    const auto text = settings_text(s);
    if (text.size() > qilin::settings_io::max_settings_bytes) return false;
    const std::filesystem::path file = settings_file(folder);
    std::string there;
    if (bool missing = false; qilin::settings_io::read_text(file, there, missing)) {
        if (there == text) {
            seen(file, text);
            return true;
        }
        bool edited = false;
        {
            const std::lock_guard lock(g_seen_lock);
            const auto at = last_seen().find(file);
            edited = at != last_seen().end() && at->second != there;
        }
        if (edited) {
            std::filesystem::path aside = file;
            aside += ".edited";
            if (host::atomic_write(aside, there))
                qilin::rt::log("settings: %s was changed while the game ran: that copy is kept as %s", qilin::utf8_path(file).c_str(),
                               qilin::utf8_path(aside.filename()).c_str());
        }
    }
    std::filesystem::path path = file;
    std::error_code ec;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, ec)) && !ec)
        if (const std::filesystem::path target = std::filesystem::canonical(path, ec); !ec) path = target;
    if (!host::atomic_write(path, text)) return false;
    seen(file, text);
    return true;
}

std::string changed_settings(const Settings& s) {
    const auto lines = [](const Settings& of) {
        std::vector<std::string> out;
        std::istringstream in(settings_text(of));
        for (std::string line; std::getline(in, line);)
            if (!line.empty() && line.front() != '#' && line.front() != '[') out.push_back(line);
        return out;
    };
    const std::vector<std::string> now = lines(s), defaults = lines(default_settings());
    std::string out;
    for (size_t i = 0; i < now.size() && i < defaults.size(); ++i) {  // (the same names in the same order)
        if (now[i] == defaults[i] || now[i].starts_with("window_")) continue;
        const std::string name = now[i].substr(0, now[i].find(' '));
        // (A device's name, or a file's path, is the player's own.)
        const bool own = name == "monitor" || name == "gpu" || name == "moza_sdk" || name.find("device") != std::string::npos;
        out += (out.empty() ? "" : ", ") + (own ? name + " = (set)" : now[i]);
    }
    return out.empty() ? "none" : out;
}

float widescreen_factor(const Settings& s, float screen_aspect) {
    constexpr float k43 = 4.0f / 3.0f;
    if (s.aspect_ratio == "16:9") return (16.0f / 9.0f) / k43;
    if (s.aspect_ratio == "16:10") return (16.0f / 10.0f) / k43;
    if (s.aspect_ratio == "21:9") return (21.0f / 9.0f) / k43;
    if (s.aspect_ratio == "32:9") return (32.0f / 9.0f) / k43;
    if (s.aspect_ratio == "auto" && screen_aspect > 0.0f) return std::clamp(screen_aspect / k43, 1.0f, 4.0f);
    return 1.0f;
}

RenderSettings render_settings_of(const Settings& s, float screen_aspect) {
    RenderSettings r;
    r.scale = std::min(s.render_resolution, 4u);
    r.widescreen = widescreen_factor(s, screen_aspect);
    r.aspect = 4.0f / 3.0f * r.widescreen;
    r.hud = s.hud == "edges" ? HudMode::edges : s.hud == "stretched" ? HudMode::stretched : HudMode::middle;
    const bool custom = s.hud_placement == "custom";
    r.hud_inset_x = custom ? static_cast<float>(std::min(s.hud_inset_x, 25u)) / 100.0f : 0.0f;
    r.hud_inset_y = custom ? static_cast<float>(std::min(s.hud_inset_y, 25u)) / 100.0f : 0.0f;
    r.draw_distance = s.draw_distance;
    r.anisotropy = s.anisotropy;
    r.texture_packs = s.texture_packs;
    r.dump_textures = s.dump_textures;
    return r;
}

void rumble_strengths(const Settings& s, bool small, uint8_t large, float& low, float& high) {
    const float strength = s.rumble ? static_cast<float>(std::min(s.rumble_strength, 100u)) / 100.0f : 0.0f;
    low = strength * static_cast<float>(large) / 255.0f;
    high = small ? strength : 0.0f;
}

Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems) {
    const std::filesystem::path file = settings_file(folder);
    const std::string name = qilin::utf8_path(file);
    std::string text;
    bool missing = false;
    if (qilin::settings_io::read_text(file, text, missing)) {
        seen(file, text);
        // Damaged (a power cut as it was written: nothing in it, zeros, or only its beginning), every setting was at its default, the controls
        // too: the file as it was at the last good start instead, the damaged one kept aside.
        const auto beside = [&file](const char* ending) {
            std::filesystem::path p = file;
            p += ending;
            return p;
        };
        const auto damaged = [](const std::string& t) {
            return t.find('\0') != std::string::npos || t.find_first_not_of(" \t\r\n") == std::string::npos;
        };
        // Cut short: it stops in the middle of a line, before the last section, which the good copy has. (A file somebody
        // wrote by hand, however short, ends its last line, or isn't the beginning of that copy.)
        const auto cut_short = [](const std::string& t, const std::string& whole) {
            return t.back() != '\n' && t.find("[wheel]") == std::string::npos && whole.find("[wheel]") != std::string::npos &&
                   (t.size() >= 4096 || whole.starts_with(t));
        };
        const std::filesystem::path good = beside(".last");
        bool no_last = false;
        if (std::string last; (damaged(text) || text.back() != '\n') && qilin::settings_io::read_text(good, last, no_last) &&
                              !damaged(last) && (damaged(text) || cut_short(text, last))) {
            const bool aside = host::atomic_write(beside(".damaged"), text);
            qilin::rt::log("settings: %s was damaged%s: the settings of the last start are used", name.c_str(),
                           aside ? " (kept beside it, .damaged)" : "");
            if (problems) problems->push_back("tokyobus.ini was damaged: the settings of the last start are used.");
            text = std::move(last);
            if (host::atomic_write(file, text)) seen(file, text);
        }
        Settings s;
        std::string error;
        if (parse_settings(text, s, error)) {
            qilin::rt::log("settings: read %s", name.c_str());
            // (Written only when it changed since: most starts write nothing.)
            if (std::string last; !damaged(text) && (!qilin::settings_io::read_text(good, last, no_last) || last != text))
                (void)host::atomic_write(good, text);
            return s;
        }
        // A mistake in the file (an edit, a setting from another version) needn't stop the game: the
        // lines that read are kept, the others go back to their defaults, and the file as it was is
        // kept beside it as tokyobus.ini.bad.
        std::vector<std::string> errors;
        s = parse_settings_keeping_going(text, errors);
        const auto bad = qilin::settings_io::keep_bad_copy(file, text);
        const bool backed_up = !bad.empty();
        if (!backed_up)
            qilin::rt::log("settings: cannot back up %s; the original file was kept", name.c_str());
        for (const std::string& e : errors) qilin::rt::log("settings: %s, %s: left at its default", name.c_str(), e.c_str());
        s.save_allowed = backed_up;
        const bool kept = save_settings(folder, s);
        qilin::rt::log("settings: %zu line%s of %s didn't read%s", errors.size(), errors.size() == 1 ? "" : "s", name.c_str(),
                       kept ? " (the original is kept beside it; the rest is kept)" : "");
        if (problems) {
            problems->push_back("tokyobus.ini: " + std::to_string(errors.size()) + (errors.size() == 1 ? " line" : " lines") +
                                " didn't read and went back to the default" + (backed_up ? " (the old file is " + qilin::utf8_path(bad.filename()) + ")" : "") + ":");
            if (!kept) problems->push_back("  The settings file could not be repaired on disk.");
            for (size_t i = 0; i < errors.size() && i < 3; ++i) problems->push_back("  " + errors[i]);
            if (errors.size() > 3) problems->push_back("  ... (the log has the rest)");
            if (!s.save_allowed) problems->push_back("  Settings changes won't be saved this run.");
        }
        return s;
    }
    // There, but it can't be read (another program has it, or the disk failed): stopping keeps it,
    // where going on would write the defaults over it.
    if (!missing) {
        Settings s = default_settings();
        s.save_allowed = false;
        qilin::rt::log("settings: cannot read %s; using defaults and preserving the file", qilin::utf8_path(file).c_str());
        if (problems)
            problems->push_back(qilin::utf8_path(file.filename()) + " can't be read: playing with defaults, and changes won't be saved");
        return s;
    }
    Settings s = default_settings();
    s.first_start = true;
    // A folder that can't be written (read-only, full) needn't stop the game: the defaults, said so.
    if (!save_settings(folder, s)) {
        qilin::rt::log("settings: %s can't be written (a read-only or full folder?): playing with the defaults, and changes "
                       "made in the menu won't be kept", name.c_str());
        if (problems) problems->push_back("tokyobus.ini can't be written. Settings changes won't be saved.");
    } else {
        qilin::rt::log("settings: wrote the defaults to %s", name.c_str());
    }
    return s;
}

ControlTable control_table(const Settings& s, const std::function<int(const std::string&)>& key_code, std::vector<std::string>& unknown) {
    ControlTable t;
    t.trigger_deadzone = s.trigger_deadzone, t.trigger_gentle = s.trigger_gentle, t.steering_reach = s.steering_reach, t.steering_gentle = s.steering_gentle;
    for (unsigned c = 0; c < kControlCount; ++c)
        for (const Binding& b : s.controls[c]) {
            ControlTable::Entry& e = t.entries[c];
            switch (b.kind) {
                case Binding::kPad:
                    e.pad |= b.pad;
                    t.right_stick_x |= (b.pad & (host::kPadRStickLeft | host::kPadRStickRight)) != 0;
                    t.right_stick_y |= (b.pad & (host::kPadRStickUp | host::kPadRStickDown)) != 0;
                    break;
                case Binding::kMouse: e.mouse = true; break;
                case Binding::kKey:
                    if (const int code = key_code(b.key); code >= 0) e.keys.push_back(code);
                    else unknown.push_back(b.key);
                    break;
            }
        }
    return t;
}

// How far a control is pressed, 0 to 1, and whether by something that is only on or off (a key, a button, the mouse).
struct Press {
    float down = 0;
    bool whole = false;
};
static Press pressed_by(const ControlTable& t, unsigned control, const HostInput& in) {
    constexpr uint32_t kTriggers = host::kPadLT | host::kPadRT;
    const ControlTable::Entry& e = t.entries[control];
    if (e.pad & in.buttons & ~kTriggers) return {1.0f, true};
    if (e.mouse && (in.buttons & host::kPadClick)) return {1.0f, true};
    if (in.key_down)
        for (const int code : e.keys)
            if (in.key_down(code)) return {1.0f, true};
    float pull = 0;
    if (e.pad & host::kPadLT) pull = steered(trigger_travel(in.left_trigger, t.trigger_deadzone), 100, t.trigger_gentle);
    if (e.pad & host::kPadRT) pull = std::max(pull, steered(trigger_travel(in.right_trigger, t.trigger_deadzone), 100, t.trigger_gentle));
    for (const uint32_t way : kRightStickWays)
        if (e.pad & way) pull = std::max(pull, right_stick_push(way, in.right_x, -in.right_y));
    return {pull, false};
}

// (The program's own, mute and screenshot, by a trigger or the right stick: from a good half of the way, not at a touch.)
bool control_pressed(const ControlTable& t, const HostInput& in, Control c) {
    const Press p = pressed_by(t, c, in);
    return p.down > (c == kCtlMute || c == kCtlScreenshot ? 0.5f : 0.0f);
}

void KeyTravel::set_pedals(const WheelPadMapping& on, bool tbg2, unsigned layout) {
    pedals[0] = on.accelerator, pedals[2] = on.brake;
    // tbg1 in its standard controls takes either shoulder of each side.
    const bool both = !tbg2 && layout == 0;
    pedals[1] = !both ? kControlCount : on.accelerator == kCtlR2 ? kCtlR1 : kCtlR2;
    pedals[3] = !both ? kControlCount : on.brake == kCtlL2 ? kCtlL1 : kCtlL2;
}

PadState compose(const ControlTable& t, const HostInput& in, KeyTravel* keys) {
    std::array<Press, kControlCount> press;
    for (unsigned c = 0; c < kControlCount; ++c) press[c] = pressed_by(t, c, in);
    // A key's or a button's foot: down over a time (a trigger pulled further than it has come goes first).
    if (keys) {
        bool held[2] = {};
        for (int i = 0; i < 4; ++i) held[i / 2] |= keys->pedals[i] < kControlCount && press[keys->pedals[i]].down > 0;
        for (int i = 0; i < 4; ++i) {
            if (keys->pedals[i] >= kControlCount) continue;
            Press& p = press[keys->pedals[i]];
            const float foot = keys->foot[i].press(p.whole, held[1 - i / 2], keys->pedals_ms, keys->now_ns) * float(std::clamp(keys->pedals_most, 30u, 100u)) / 100.0f;
            p.down = p.whole ? foot : std::max(p.down, foot);
        }
    }
    PadState pad;
    for (unsigned c = 0; c < kButtonCount; ++c) {
        const float a = press[c].down;
        if (a <= 0) continue;
        const Ds2Button& d = kDs2[c];
        pad.buttons |= d.bit;
        if (d.pressure >= 0) {
            const auto p = static_cast<uint8_t>(std::max(1L, std::lround(a * 255.0f)));  // (a button held has a pressure)
            pad.pressure[static_cast<size_t>(d.pressure)] = std::max(pad.pressure[static_cast<size_t>(d.pressure)], p);
        }
    }
    float lx = steered(in.left_x, t.steering_reach, t.steering_gentle), ly = in.left_y;
    float rx = t.right_stick_x ? 0.0f : in.right_x, ry = t.right_stick_y ? 0.0f : in.right_y;
    // (Keys for both ways at once: the second of each pair goes first, as it always has.)
    const auto push = [&press](float& axis, Control up, Control down) {
        if (press[up].down > 0) axis = press[up].down;
        if (press[down].down > 0) axis = -press[down].down;
    };
    push(ly, kCtlLeftUp, kCtlLeftDown);
    if (const Press &l = press[kCtlLeftLeft], &r = press[kCtlLeftRight]; keys && keys->steering_ms && !(l.down > 0 && !l.whole) && !(r.down > 0 && !r.whole)) {
        const float turned = keys->turn.turn(int(r.whole) - int(l.whole), keys->steering_ms, keys->now_ns);
        if (std::abs(turned) > std::abs(lx) || l.whole || r.whole) lx = turned;
    } else {
        if (l.down > 0) lx = -l.down;
        if (r.down > 0) lx = r.down;
    }
    push(ry, kCtlRightUp, kCtlRightDown);
    if (press[kCtlRightLeft].down > 0) rx = -press[kCtlRightLeft].down;
    if (press[kCtlRightRight].down > 0) rx = press[kCtlRightRight].down;
    // 0 to 255, 128 the middle, y down.
    const auto axis = [](float v) { return static_cast<uint8_t>(std::clamp(128.0f + v * 127.5f, 0.0f, 255.0f)); };
    pad.left_x = axis(lx), pad.left_y = axis(-ly);
    pad.right_x = axis(rx), pad.right_y = axis(-ry);
    return pad;
}

}  // namespace tokyobus
