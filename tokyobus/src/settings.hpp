// The settings file: tokyobus.ini in the game's data folder (host/paths.hpp: qilin/tokyobus1 or qilin/tokyobus2, one
// for each game), as the other Qilin recomps keep theirs: [display], [performance], [controls], [sound] and [console]
// sections, written with every key and its comments the first time the game runs. The settings menu (F1 or Esc in the
// game, menu.hpp) changes them and saves them back; the file can be edited by hand too. A line that can't be read is
// said (on the screen and in the log) and goes back to its default; the file as it was is kept as tokyobus.ini.bad.
//
// Also here, for the other parts to consume (docs/settings.md has the contract):
// - RenderSettings (render_settings_of): what the GS renderer (part F) draws by. The renderer never reads Settings;
//   the main loop (part I) gives it a RenderSettings at the start and again whenever the menu changes one
//   (Menu::Hooks::render_changed).
// - PadState (compose): the DualShock 2 as the game reads it, for the pad service (part G).
// - rumble_strengths: the DualShock 2's two motors as the host's rumble (Display::rumble(low, high)).
// - frame_rate, game_frame_rate, stereo, volume, time_zone: read by the machine (part I) and the sound (part H) from
//   Settings itself.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "pad_state.hpp"
#include "qilin/host/picture.hpp"
#include "settings_wheel.hpp"
#include "steering.hpp"

namespace tokyobus {

// One input that presses a control.
struct Binding {
    enum Kind { kPad, kKey, kMouse } kind = kPad;
    uint32_t pad = 0;  // kPad: a qilin::host::PadButton bit
    std::string key;   // kKey: the key's name, as SDL names keys ("X", "Space", "Left")
    bool operator==(const Binding&) const = default;
};
// As the file writes it ("pad:A", "key:Space", "mouse"), and as the menu shows it ("Pad A", "Space", "Mouse").
std::string binding_text(const Binding& b);
std::string binding_label(const Binding& b);
// The pad buttons that can be bound, by the file's names (null if it isn't one).
const char* pad_button_name(uint32_t bit);
// Keys kept for the program: Escape and F1 (the menu), F3 (frame times), F9 (a capture for a report), F11 (full screen).
bool key_reserved(const std::string& name);

// frame_rate's choices: the console's own (an NTSC console's 59.94 vertical blanks a second), or the display's refresh
// where it is near 60 Hz (the vertical blanks paced by the display: no judder on a 60 Hz screen, the game 0.1% faster).
inline constexpr unsigned kFrameRateOriginal = 0, kFrameRateDisplay = 1;
// game_frame_rate's choices: the game's own pictures a second (Tokyo Bus Guide 2: 30 while driving, 60 in the menus),
// or 60 throughout (tbg2's driving too, its timing following its own frame-rate setting: frame_rate.hpp; tbg1 has no
// such setting and keeps its own).
inline constexpr unsigned kGameFrameRateOriginal = 0, kGameFrameRate60 = 1;
// Settings::window_x and window_y for a window centred on its display (qilin::host::Display::Options).
inline constexpr int kWindowCentered = INT32_MIN;

// Whether a computer's sleep is the settings' to act on (pause_asleep). Not on a phone or tablet: the system pauses the
// app as the screen goes dark, and it goes on where it was.
#if defined(__ANDROID__) || defined(QILIN_IOS)
inline constexpr bool kSleepPauses = false;
#else
inline constexpr bool kSleepPauses = true;
#endif

// The controls drawn on the screen for fingers: by themselves on a phone or tablet once it is touched with no controller
// connected, always, or not at all.
enum class TouchMode : uint8_t { automatic, always, off };
// What the player can move of them, and how far each is from its own place, in thousandths of the screen's width (away
// from the edge its side of the controller is at, so that left-handed mirrors it) and height (up).
enum class TouchPart : uint8_t { Gas, Brake, Buttons, Pad, L2, R2, L1, R1, Start, Select, Settings, Count };
inline constexpr const char* kTouchPartNames[size_t(TouchPart::Count)] = {"gas", "brake", "buttons", "pad", "l2", "r2", "l1", "r1", "start", "select", "settings"};
struct TouchOffset {
    int in = 0, up = 0;
    bool operator==(const TouchOffset&) const = default;
};
using TouchPlaces = std::array<TouchOffset, size_t(TouchPart::Count)>;

// [display] menu_language's names (menu_text.hpp's languages).
inline constexpr const char* kMenuLanguages[] = {"english", "german", "french", "spanish", "italian"};

struct Settings {
    // [wheel]: a steering wheel, its pedals and force feedback (settings_wheel.hpp, docs/wheels.md).
    WheelSettings wheel;
    // [display]
    static constexpr unsigned kMenuSizeLeast = 60, kMenuSizeMost = 200;
    std::shared_ptr<const Settings> enhanced_display;  // set only during Original comparison
    bool fullscreen = false;          // borderless, at the desktop's mode (F11 or Alt+Enter switch it)
    std::string monitor;              // the display's name (empty: the main one)
    // The window as last left, not full screen: its size (0: the program's own) and place.
    unsigned window_width = 0, window_height = 0;
    int window_x = kWindowCentered, window_y = kWindowCentered;
    bool window_maximized = false;
    unsigned menu_language = 0;       // the settings menu's own words: 0 the system's language, else 1 + its place in kMenuLanguages
    unsigned menu_size = 100;         // this menu's text and controls, percent (kMenuSizeLeast to kMenuSizeMost)
#if defined(__ANDROID__)
    bool pause_unfocused = true;      // the game held while another app has the focus (split screen, the notifications, a call's screen)
#else
    bool pause_unfocused = false;     // the game held while another window has the focus
#endif
    bool pause_asleep = true;         // the menu open when the computer wakes
    qilin::host::Scaling scaling = qilin::host::Scaling::fit;
    bool smooth = true;               // bilinear; off: nearest pixel
    qilin::host::Look look = qilin::host::Look::plain;
    unsigned scanlines = 60;          // CRT: the gaps between raster lines, 0-100 (percent dark)
    unsigned mask = 30;               // CRT: the phosphor stripes, 0-100
    // The GS's pictures drawn 1-4 times the game's size each way; 0 (the file's "window"): as many times as the
    // window's height holds (at least 1). From the next start.
    unsigned render_resolution = 1;
    // The picture's shape: 4:3 (the game's), 16:9, 16:10, 21:9 (exactly that), 32:9, or auto (the screen's, at
    // least 4:3). Wider than 4:3: the 3D seen wider (the renderer widens its projection), not stretched. Applies at once.
    std::string aspect_ratio = "4:3";
    // Where the 2D (the HUD, the menus) goes on a picture wider than 4:3: edges (each part of the driving HUD at the
    // nearer side), middle (all of it in the middle 4:3) or stretched (as the game draws it, the whole width).
    std::string hud = "middle";
    // custom: the HUD moved in from the picture's edges by hud_inset_x percent of its width, the parts at the top or
    // bottom by hud_inset_y percent of its height (0-25 each); original: where the game puts it.
    std::string hud_placement = "original";
    unsigned hud_inset_x = 0, hud_inset_y = 0;
    unsigned draw_distance = 1;       // world projection's far plane, 1 to 16
    unsigned anisotropy = 1;          // texture filtering at least: 1 (the game's own), 2, 4, 8 or 16
    bool texture_packs = true;        // replacements from textures/load in the data folder (texture_packs.hpp)
    bool dump_textures = false;       // every texture drawn saved to textures/dump, once
    bool smaa = false;                // SMAA 1x anti-aliasing
    bool fsr = false;                 // AMD FSR 1 where the picture is shown larger than it's drawn
    unsigned sharpness = 80;          // FSR's sharpening, 0-100
    // The finished picture's colours, percent: at 100, and with no aid, they are the game's to the bit.
    unsigned brightness = 100, contrast = 100, gamma = 100, saturation = 100;
    qilin::host::ColourAid colour_aid = qilin::host::ColourAid::none;  // for eyes that tell red, green or blue apart less well
    unsigned colour_aid_strength = 100;
    std::string gpu;                  // the graphics device's name (empty: the best one); from the next start
    // [performance]
    unsigned frame_rate = kFrameRateOriginal;
    unsigned game_frame_rate = kGameFrameRateOriginal;  // applies at once (the game's next frame)
    bool vsync = true;                // at the display's refresh (no tearing); off: the lowest latency
    bool low_latency = true;          // with vsync: at most one frame waiting for the display
    bool match_refresh = true;        // fullscreen: a refresh that's a multiple of 60 Hz when the desktop's isn't
    bool variable_refresh = false;    // a G-Sync/FreeSync/VRR display: no mode switch, no locking to the refresh
    bool performance_overlay = false; // frame rate, lows and the frame-time graph in a corner (F3 switches it)
    bool ease_off = false;            // a phone or tablet that is hot or saves its battery: the console's pace, no extras on the picture
    // [controls]
    bool rumble = true;               // the DualShock 2's motors on the controller
    unsigned rumble_strength = 100;   // percent
    bool pause_on_disconnect = false; // the menu opens when a controller that plays goes away
    unsigned stick_deadzone = 15;     // both sticks: this much of their travel from the centre reads as the centre, 0-50
    unsigned trigger_deadzone = 6;    // a trigger's play at its rest, 0-50 percent; the rest of its pull is the whole pedal
    unsigned steering_reach = 100;    // the left stick: this much of its travel is the whole way, 20-100 percent
    unsigned steering_gentle = 0;     // and how much gentler it is near its middle, 0-100
    unsigned key_steering = 0;        // keys bound to the left stick turn it over this many ms, 0 (at once) to 1000
    unsigned trigger_gentle = 0;      // 0 as the trigger has it, to 100: light pulls much lighter (gentle braking)
    unsigned key_pedals_most = 100;   // how far a key or a button presses a pedal, 30-100 percent (the games scold a floored one)
    unsigned key_pedals = 0;          // a key or a button on a pedal presses it over this many ms, 0 (at once) to 2000
    bool tilt_steering = false;       // a tilted controller (or phone) turns the left stick while the bus is driven
    unsigned tilt_full = 30;          // the degrees that turn it the whole way, 10 to 60
    std::array<std::vector<Binding>, kControlCount> controls;
    // The controls drawn on the screen for fingers (touch_controls.hpp).
    static constexpr unsigned kTouchSizeLeast = 50, kTouchSizeMost = 150, kTouchOpacityLeast = 10;
    TouchMode touch = TouchMode::automatic;
    unsigned touch_size = 100, touch_opacity = 60;  // percent: its size, and how solid it is
    bool touch_left_handed = false;                 // steered on the right
    TouchPlaces touch_places{};                     // moved by the player
    bool touch_feel = false;                        // a short tick of the phone's motor at each press
    bool phone_rumble = false;                      // with no controller connected, the phone's own motor plays the rumble
    // [sound]
    unsigned volume = 100;            // 0-100
    bool stereo = true;               // false: mono (both sides the same)
    int balance = 0;                  // -100 (left alone) to 100 (right alone)
    bool night_mode = false;          // quiet things louder, loud ones held down
    bool muted = false;               // silent until it is switched back; the volume stays as it is
    bool mute_unfocused = false;      // silent while another window has the keyboard
    std::string sound_device;         // the playback device by its name; empty: the system's default
    // [console]
    int time_zone = 540;              // minutes from UTC, -720 to 840, for the console's clock (540: Japan, the console's)

    // Session state, never written to the INI. A failed recovery must not
    // let a later menu save or autosave discard the original file.
    bool save_allowed = true;
    // No settings file was there: the game's first start.
    bool first_start = false;
};

// Which game's defaults default_settings() gives: main sets it from the disc before the settings are read (each game
// has its own folder and tokyobus.ini). The two games' DualShock layouts put the pedals on different buttons: tbg1
// reads R2 (or R1) as the accelerator and L2 (or L1) as the brake, tbg2 R1 and L1 (pad_wheel.hpp).
enum class SettingsGame : uint8_t { tbg1, tbg2 };
void set_settings_game(SettingsGame game);
SettingsGame settings_game();

Settings default_settings();
// One control back to its default keys and buttons, taken from any control that has one of them now.
void default_control(Settings& s, Control c);
// The picture as the display takes it.
qilin::host::Picture picture_of(const Settings& s);

// Read settings from text. On a problem: false, with `error` saying what and where ("line 12: ...").
bool parse_settings(const std::string& text, Settings& out, std::string& error);
// The same, reading on past problems: each bad line said in `errors` and left out (its setting stays the default),
// every good one kept.
Settings parse_settings_keeping_going(const std::string& text, std::vector<std::string>& errors);
void set_original_display(Settings& s, bool original);
// The Picture page's settings as a new file has them; the window, the display and the graphics device stay as they are.
void default_picture(Settings& s);
// The picture's quality in one step: what a weak, a usual and a strong graphics card manage. The window, the aspect
// ratio, the look, the colours and the game's pace stay.
enum class PicturePreset : uint8_t { light, balanced, best };
void set_picture_preset(Settings& s, PicturePreset preset);
// A press shows as soon as the computer can: no vsync, at most one frame waiting.
void least_delay(Settings& s);
// The settings as they count while a phone or tablet is hot or saves its battery (ease_off).
Settings eased(const Settings& s);
// touch_places as the file writes it ("default", or "gas -20 35, pad 0 10"); false for a text that isn't that.
std::string touch_places_text(const TouchPlaces& places);
bool parse_touch_places(const std::string& text, TouchPlaces& places);
// The file's text for the given settings, with comments explaining each part.
std::string settings_text(const Settings& s);
// The vertical blanks' pace for frame_rate (Hz): with display, the display's refresh where it is near 60 Hz (59.5 to 60.5,
// or a whole multiple of such: a 120 Hz display paces at 60); 0 for the console's own (original, or a display that
// isn't near 60 Hz: 75, 144 Hz, or not known).
double display_paced_hz(unsigned frame_rate, double display_hz);
// frame_rate as the file writes it ("original", "display").
const char* frame_rate_text(unsigned frame_rate);
// game_frame_rate as the file writes it ("original", "60").
const char* game_frame_rate_text(unsigned game_frame_rate);

// tokyobus.ini in `folder`: read it, or write the defaults there if it's missing (a folder that can't be written: the
// defaults, said in the log). Lines that don't read are left at their defaults: the file as it was is copied to
// tokyobus.ini.bad, the rest written back, and what was wrong added to `problems` (for the screen) and the log. A file
// that is there but can't be read at all (another program has it, a failing disk): the defaults, with saving turned
// off for the run (Settings::save_allowed) so that it isn't overwritten, and said in `problems` and the log. A file that
// reads whole is kept as tokyobus.ini.last; one a power cut left empty, cut short or full of zeros is put aside as
// tokyobus.ini.damaged and that one read in its place.
Settings load_settings(const std::filesystem::path& folder, std::vector<std::string>* problems = nullptr);
// Write it back (through a temporary file, flushed to the disk before it takes the old one's place, so a failure leaves
// the old one); false if it can't be written.
bool save_settings(const std::filesystem::path& folder, const Settings& s);
// The settings that aren't the defaults', on one line for the log and reports ("smaa = true, volume = 60"), or "none".
// The names of the player's own devices are left out ("(set)"), and the window's place.
std::string changed_settings(const Settings& s);
std::filesystem::path settings_file(const std::filesystem::path& folder);

// ---- What the GS renderer draws by (part F's input; docs/settings.md) ----

enum class HudMode : uint8_t { edges, middle, stretched };

struct RenderSettings {
    // The render targets' scale, each way: 1-4 times the game's own (its frame buffer, 640 by 448 or as the game sets
    // the CRT), or 0: as many times as the window's height holds (the renderer picks, at least 1).
    unsigned scale = 1;
    // The picture's width over 4:3's (1: the game's own shape; 16:9 is 4/3). The renderer widens the 3D's projection
    // by it and the display shows the picture at 4:3 times it.
    float widescreen = 1.0f;
    float aspect = 4.0f / 3.0f;  // the picture's shape, width / height: 4:3 times `widescreen`
    // Where the 2D goes when widescreen > 1, and how far the HUD is moved in from the edges (fractions of the
    // picture's width and height, 0-0.25 each; 0, 0 for the original placement).
    HudMode hud = HudMode::middle;
    float hud_inset_x = 0.0f, hud_inset_y = 0.0f;
    unsigned draw_distance = 1;
    unsigned anisotropy = 1;     // 1, 2, 4, 8 or 16: the least anisotropic filtering of filtered textures
    bool texture_packs = true;   // texture_packs.hpp's load folder in use
    bool dump_textures = false;  // and its dump folder
    bool operator==(const RenderSettings&) const = default;
};
// `screen_aspect`: the window's (or the screen's) width over its height, for aspect_ratio = auto (0: not known, 4:3).
RenderSettings render_settings_of(const Settings& s, float screen_aspect);
// How many times wider than 4:3 the aspect_ratio setting makes the picture (1 for 4:3; auto: the screen's shape,
// never narrower than 4:3, at most 4 times as wide).
float widescreen_factor(const Settings& s, float screen_aspect);

// ---- The controller, from the bindings ----

// The bindings made ready for each poll: pad buttons as one mask a control, keys as the window's codes. `key_code`
// gives a key's code by its name, or -1 for a name the window system doesn't know: those are listed in `unknown`.
struct ControlTable {
    struct Entry {
        uint32_t pad = 0;        // host::PadButton bits
        bool mouse = false;      // the mouse's left button
        std::vector<int> keys;   // key codes
    };
    std::array<Entry, kControlCount> entries;
    unsigned trigger_deadzone = 0, trigger_gentle = 0, steering_reach = 100, steering_gentle = 0;  // [controls]'s
    bool right_stick_x = false, right_stick_y = false;  // the right stick, sideways or up and down, is bound to a control
};
ControlTable control_table(const Settings& s, const std::function<int(const std::string&)>& key_code,
                           std::vector<std::string>& unknown);

// What the host has, as of one poll (the main loop fills it from host::Display).
struct HostInput {
    uint32_t buttons = 0;                  // host::PadButton bits (and kPadClick)
    std::function<bool(int)> key_down;     // by code; may be empty (no keyboard)
    float left_x = 0, left_y = 0, right_x = 0, right_y = 0;  // -1 to 1, y up, dead zone already removed
    float left_trigger = 0, right_trigger = 0;               // 0 to 1
};
// What keys and buttons do over a time: turn the left stick, and press the game's two pedals (pedal_controls). One is
// kept from poll to poll; `now_ns` any clock that goes on with the game.
struct KeyTravel {
    unsigned steering_ms = 0, pedals_ms = 0, pedals_most = 100;  // Settings::key_steering, key_pedals, key_pedals_most
    // The controls the game has its accelerator (the first two) and its brake on now (kControlCount: none).
    Control pedals[4] = {kControlCount, kControlCount, kControlCount, kControlCount};
    uint64_t now_ns = 0;
    KeySteering turn;
    PressedPedal foot[4];
    void set_pedals(const WheelPadMapping& on, bool tbg2, unsigned layout);  // (`on`: pedal_controls')
};
// The DualShock 2 as the game reads it. A control bound to a trigger (pad:LT, pad:RT) or to a push of the right stick
// takes its pressure from it, past the dead zone; any other input presses its button all the way (pressure 255), or as
// `keys` has it. An input on a stick's direction pushes that stick as far as it is pressed itself. A right stick bound to
// a control is no longer the DualShock's on that axis.
PadState compose(const ControlTable& t, const HostInput& in, KeyTravel* keys = nullptr);
// Whether a control is pressed (the program's own too: kCtlMute, kCtlScreenshot).
bool control_pressed(const ControlTable& t, const HostInput& in, Control c);

// The DualShock 2's motors as the host's rumble (Display::rumble(low, high)), with the settings' rumble and strength:
// `small` the small motor (on or off), `large` the large motor's speed (0-255, as the game sets it).
void rumble_strengths(const Settings& s, bool small, uint8_t large, float& low, float& high);
// A motor's strength as it is sent on: a knock is felt for at least 40 ms, however soon the game ends it (one begun and
// ended between two looks was hardly felt, or not at all).
class FeltRumble {
public:
    static constexpr uint64_t kLeastMs = 40;
    float next(float asked, uint64_t now_ms) {
        if (asked > strength_) strength_ = asked, since_ = now_ms;
        else if (now_ms - since_ >= kLeastMs) strength_ = asked, since_ = now_ms - kLeastMs;
        return strength_;
    }
    void stop() { strength_ = 0, since_ = 0; }

private:
    float strength_ = 0;
    uint64_t since_ = 0;
};

}  // namespace tokyobus
