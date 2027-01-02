// The development switches that script a run by the game's pictures (18 Wheeler's dreamcast/src/frame_tools.hpp design,
// for the DualShock 2 and the steering wheel): TOKYOBUS_PRESS's events, TOKYOBUS_SHOT_AT's pictures and
// TOKYOBUS_PICTURES's end. main.cpp counts the pictures: the game's own (its flips, a new DISPFB1/2), and 60 a second
// while the screen doesn't change for over a second (a menu waiting for a button), so a press waiting for that screen
// still comes (docs/machine.md).
//
// Runtime code: no std::format.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pad_state.hpp"
#include "pad_wheel.hpp"

namespace tokyobus::frame_tools {

// A whole decimal number, nothing before or after it (a sign only for signed_number).
bool number(std::string_view text, uint64_t& value);
bool signed_number(std::string_view text, int64_t& value);
// A time in seconds as the switches take it (TOKYOBUS_SECONDS, TOKYOBUS_FPS, TOKYOBUS_MENU's times): digits with at most
// one decimal point ("30", "2.5", ".5"), nothing before or after. False, `value` untouched, for anything else.
bool seconds(std::string_view text, double& value);
// Count complete idle ticks without rounding the integer flip count through seconds.
uint64_t picture_ticks(uint64_t flips, double idle_seconds);

enum class FrameLimit { none, graphics, processor };

// GS fences account for GPU stalls. Low idle time only counts as a CPU signal when
// the emulated VBlank scheduler has missed deadlines too. A game's deliberate
// half-rate scenes can produce fewer pictures without either of those delays.
constexpr FrameLimit frame_limit(uint64_t pictures, double seconds, double hz, double card_seconds,
                                 double idle_seconds, uint64_t missed_vblanks) {
    if (seconds <= 0 || hz <= 0 || pictures < 2 || double(pictures) >= 0.95 * hz * seconds) return FrameLimit::none;
    if (card_seconds >= 0.15 * seconds) return FrameLimit::graphics;
    if (double(missed_vblanks) >= 0.05 * hz * seconds && idle_seconds >= 0 && idle_seconds <= 0.15 * seconds)
        return FrameLimit::processor;
    return FrameLimit::none;
}

// TOKYOBUS_PRESS with events (any '@' in it): comma-separated <control>[=<value>]@<when>, all valid or none taken.
//   DualShock 2: cross circle square triangle l1 r1 l2 r2 l3 r3 start select up down left right. A bare button is
//     pressed all the way (255); a pressure-sensitive one (the D-pad, the face buttons, L1 R1 L2 R2) takes =<0-255> for
//     part way (pressed from 1). Sticks: lx ly rx ry =<0-255> (128 the middle; x to the right, y down).
//   Steering wheel (pad_wheel.hpp's WheelState, as pad_wheel's DualShock mapping or tbg2's LGDEV takes it): steer=<-100-100>
//     (percent of full lock, right positive), accel and brake (bare: floored; =<0-100> percent), wheel-<button> (the
//     DualShock's names: wheel-cross, wheel-up...) and wheel-extra1, wheel-extra2 (the two buttons past them). Any wheel
//     event connects the wheel for the whole run.
//   <when>: <first> (ten pictures), <first>+<length>, or <first>-<last>/<every>[+<length>]: a press every <every>
//     pictures (at least 20) from <first> while <last> isn't passed, each <length> long (10 if not given).
// Buttons add to the player's; an active value replaces the player's (a later event over an earlier one).
class InputScript {
public:
    // Replaces the script only when the whole text is valid; else an error message (the script kept).
    std::string load(std::string_view text);
    bool empty() const { return presses_.empty(); }
    bool drives_wheel() const { return wheel_; }
    void apply(uint64_t picture, PadState& pad) const;
    void apply(uint64_t picture, WheelState& wheel) const;

private:
    enum class Target : uint8_t { button, left_x, left_y, right_x, right_y, steer, accel, brake, wheel_button, wheel_extra };
    struct Press {
        uint64_t first = 0, last = 0, interval = 0, length = 10;
        Target target = Target::button;
        uint16_t bits = 0;      // Ps2Button bits (button, wheel_button), extra bits (wheel_extra)
        int pressure = -1;      // Ps2Pressure index for a pressure-sensitive button
        int32_t value = 255;    // 0-255 (button pressure, sticks); -100-100 (steer); 0-100 (accel, brake)
    };
    bool active(const Press& p, uint64_t picture) const;
    std::vector<Press> presses_;
    bool wheel_ = false;
};

// TOKYOBUS_PRESS as it was (no '@'): <from>-<to>:<buttons hex>[/<period>][,...], Ps2Button bits held between two times
// in seconds (main.cpp's clock), or with a period pressed for a quarter second at the start of each period. Kept so
// that older scripts run; events by picture are the way to write new ones.
struct TimedPress {
    double from = 0, to = 0;
    uint16_t buttons = 0;
    double period = 0;
};
std::string parse_timed_presses(std::string_view text, std::vector<TimedPress>& out);
void apply_timed_presses(const std::vector<TimedPress>& presses, double seconds, PadState& pad);

// TOKYOBUS_SHOT_AT=<picture>[,...]: the pictures to save, sorted, each once. False for anything else.
bool parse_pictures(std::string_view text, std::vector<uint64_t>& out);

class ShotSchedule {
public:
    // Configure before rendering starts. Only the rendering thread checks and marks shots;
    // the main thread can query pending() to decide when to exit.
    bool set_exact(std::string_view text);
    std::optional<uint64_t> due(uint64_t picture_clock, uint64_t periodic_picture, uint64_t every) const;
    void saved(uint64_t key);
    bool pending() const;
    uint64_t last_exact() const { return exact_.empty() ? 0 : exact_.back(); }
    size_t saved_count() const { return next_.load(std::memory_order_acquire); }  // exact pictures saved so far
private:
    std::vector<uint64_t> exact_;
    std::atomic<size_t> next_{0};
    uint64_t last_periodic_ = 0;
};

// Encode a bottom-up 24-bit BMP. An empty result means the input or BMP size is invalid.
std::string encode_bmp(std::span<const uint8_t> rgba, uint32_t width, uint32_t height);

// A RIFF header for 48 kHz, 16-bit stereo. RIFF's 32-bit size includes the rest of the header.
inline constexpr uint32_t kMaxWavFrames = (UINT32_MAX - 36) / 4;
std::optional<std::array<uint8_t, 44>> wav_header(uint64_t frames);

// "It froze" is all a player can say: whether the game has drawn nothing new for kSeconds (said once, and again when it
// goes on). `drawn` counts what the game draws; `paused`: under the settings menu, or the computer slept meanwhile.
class StillWatch {
public:
    enum class Say : uint8_t { nothing, still, again };
    static constexpr double kSeconds = 15.0;
    Say look(double now, uint64_t drawn, bool paused) {
        if (drawn != drawn_ || drawn == 0 || paused || now - last_ > 5.0) {
            const bool again = said_ && drawn != drawn_;
            if (drawn != drawn_) said_ = false;
            drawn_ = drawn, since_ = last_ = now;
            return again ? Say::again : Say::nothing;
        }
        last_ = now;
        if (said_ || now - since_ < kSeconds) return Say::nothing;
        said_ = true;
        return Say::still;
    }

private:
    uint64_t drawn_ = 0;
    double since_ = 0, last_ = 0;
    bool said_ = false;
};

// "It stutters here and there": a stop of 0.1 to 2 seconds in the middle of play, with what took time meanwhile, for the
// log. (A longer one is a load of the game's.) Milliseconds since the start: `shaders_ms` making shader pipelines, `disc_ms`
// waiting for the disc image, `card_ms` for the graphics card; `loop_ms`: this loop's own longest pass is told by `now`.
class Hitches {
public:
    struct Spent {
        double shaders_ms = 0, disc_ms = 0, card_ms = 0;
    };
    static constexpr double kLeast = 0.1, kMost = 2.0;
    static constexpr unsigned kTold = 40;  // the log's lines at most; the rest are counted
    // The line for the log, or nothing. Every pass of the window's loop.
    std::string look(double now, uint64_t drawn, bool paused, const Spent& spent);
    // The count at the end: nothing when there was none.
    std::string summary() const;

private:
    uint64_t drawn_ = 0;
    double since_ = 0, steady_from_ = 0, last_ = 0, longest_ = 0;
    Spent then_;
    unsigned count_ = 0, shaders_ = 0, disc_ = 0, card_ = 0;
};

}  // namespace tokyobus::frame_tools
