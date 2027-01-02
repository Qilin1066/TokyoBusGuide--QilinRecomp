// The DualShock 2 drawn on the screen of a phone or tablet as a bus driver needs it: where each control is, which
// finger is on what, and what they make of the pad. No window and no drawing here: the settings menu (menu.cpp) passes
// the fingers in and draws what this says; main.cpp gives the state to the game's pad. (From Toy Commander's.)
//
// Both games drive with two pedals held part way, so these are the largest: upright bars under the right thumb,
// pressed further the higher the thumb is on them. Cross, circle, square and triangle (the doors, the indicators, the
// announcements) lie just above, and a thumb that slides from a pedal onto one holds both. The steering is under the
// other thumb: it is dragged from wherever it lands. The D-pad is above it; Start, SELECT and the settings are small
// at the top, and beside them L2 and R2 in tbg2, whose pedals are L1 and R1. tbg1's pedals are both pairs in its first
// controller layout; in its other two (tbg1_pad_layout) all four are buttons, and drawn.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include "pad_wheel.hpp"
#include "settings.hpp"

namespace tokyobus {

enum class TouchKey : uint8_t { Cross, Circle, Square, Triangle, Brake, Gas, Start, Select, L2, R2, L1, R1, Pad, Settings, Count };
inline constexpr size_t kTouchKeys = size_t(TouchKey::Count);

// The shoulder buttons drawn: L2 and R2, or L1 and R1 too.
enum class TouchShoulders : uint8_t { None, Two, Four };
constexpr TouchShoulders touch_shoulders(bool tbg2, unsigned layout) {
    return tbg2 ? TouchShoulders::Two : layout ? TouchShoulders::Four : TouchShoulders::None;
}

struct TouchArea {
    float x = 0, y = 0, w = 0, h = 0;
};

// A control's middle and half its size (0: it isn't there); round where the two halves are the same.
struct TouchSpot {
    float x = 0, y = 0, w = 0, h = 0;
    bool operator==(const TouchSpot&) const = default;
};

struct TouchLayout {
    std::array<TouchSpot, kTouchKeys> spots{};
    float unit = 1;     // a hundred and sixtieth of an inch, at 100%, in the window's units
    TouchSpot face;     // the four buttons' circle: a finger in it is always on one of them
    TouchSpot stick;    // the stick's place while nobody holds it (w: how far it goes)
    float middle = 0;   // the steering's side of the window ends here
    bool left_handed = false;
    const TouchSpot& at(TouchKey k) const { return spots[size_t(k)]; }
    bool operator==(const TouchLayout&) const = default;
};

// What the fingers make of the pad: its buttons (Ps2Button), the left stick (-1 to 1, right and down positive) and the
// pedals, 0 to 1.
struct TouchState {
    uint16_t buttons = 0;
    float x = 0, y = 0, brake = 0, gas = 0;
    bool operator==(const TouchState&) const = default;
};

// The pad with the fingers' controls on it: the pedals on the controls the game reads them from, `mapping`'s or, in
// tbg1's other two controller layouts, `layout`'s (tbg1_pad_layout; 0 for tbg2).
inline PadState touched_pad(PadState pad, const TouchState& t, const WheelPadMapping& mapping, unsigned layout) {
    if (t == TouchState{}) return pad;
    if (t.y != 0) pad.left_y = static_cast<uint8_t>(std::clamp(128.0f + t.y * 127.5f, 0.0f, 255.0f));
    WheelState w;
    w.connected = true;
    w.steering = t.x, w.buttons = t.buttons;
    if (layout == 2) {  // the right stick, down and up; both at once is the brake
        if (t.brake > 0) pad.right_y = static_cast<uint8_t>(std::clamp(128.0f - t.brake * 128.0f, 0.0f, 255.0f));
        else if (t.gas > 0) pad.right_y = static_cast<uint8_t>(std::clamp(128.0f + t.gas * 127.0f, 0.0f, 255.0f));
        return apply_wheel_to_pad(pad, w, {});
    }
    w.accelerator = t.gas, w.brake = t.brake;
    return apply_wheel_to_pad(pad, w, layout == 1 ? WheelPadMapping{kCtlCross, kCtlSquare, 1.0f} : WheelPadMapping{mapping.accelerator, mapping.brake, 1.0f});
}

// What the player can move (settings.hpp's TouchPart), as keys: the four buttons go together (Cross stands for them).
constexpr TouchKey touch_part_key(TouchPart p) {
    constexpr TouchKey kKeys[] = {TouchKey::Gas, TouchKey::Brake, TouchKey::Cross, TouchKey::Pad, TouchKey::L2, TouchKey::R2,
                                  TouchKey::L1, TouchKey::R1, TouchKey::Start, TouchKey::Select, TouchKey::Settings};
    return kKeys[size_t(p)];
}
inline const TouchSpot& touch_part(const TouchLayout& l, TouchPart p) { return p == TouchPart::Buttons ? l.face : l.at(touch_part_key(p)); }
// Whether its own place is counted from the left edge (the steering's side; the top row's isn't mirrored).
constexpr bool touch_part_left(TouchPart p, bool left_handed) {
    switch (p) {
        case TouchPart::Gas: case TouchPart::Brake: case TouchPart::Buttons: return left_handed;
        case TouchPart::Pad: return !left_handed;
        case TouchPart::R2: case TouchPart::R1: case TouchPart::Start: return false;
        default: return true;
    }
}
// The part under a point (Count: none).
inline TouchPart touch_part_at(const TouchLayout& l, float x, float y) {
    for (size_t i = size_t(TouchPart::Count); i-- > 0;) {
        const TouchPart part = static_cast<TouchPart>(i);
        const TouchSpot& s = touch_part(l, part);
        if (s.w <= 0) continue;  // (tbg1 has no shoulders drawn)
        if (part == TouchPart::Buttons ? std::hypot(x - s.x, y - s.y) <= s.w : std::fabs(x - s.x) <= s.w + 8 * l.unit && std::fabs(y - s.y) <= s.h + 8 * l.unit) return part;
    }
    return TouchPart::Count;
}
// One part's place, moved by a finger from `start` (its offset then) by dx, dy in the window's units.
inline TouchOffset touch_moved(TouchPart p, TouchOffset start, const TouchArea& safe, bool left_handed, float dx, float dy) {
    if (safe.w <= 0 || safe.h <= 0) return start;
    const auto part = [](float v) { return static_cast<int>(std::lround(std::clamp(v, -1000.0f, 1000.0f))); };
    const int in = part(dx / safe.w * 1000), up = part(-dy / safe.h * 1000);
    return {std::clamp(start.in + (touch_part_left(p, left_handed) ? in : -in), -1000, 1000), std::clamp(start.up + up, -1000, 1000)};
}

// The layout in `safe` (the window less its cut-out, rounded corners and the
// edges the system's gestures start from). `unit`: a 160th of an inch in the
// window's units (Android's dp, iOS's point). `size`: the settings'
// percentage, as far as the whole still fits. `places`: what the player moved,
// and how far (settings.hpp); none of it past the safe area.
inline TouchLayout touch_layout(const TouchArea& safe, float unit, unsigned size, bool left_handed, TouchShoulders shoulders,
                                const TouchPlaces& places = {}) {
    TouchLayout l;
    l.left_handed = left_handed;
    // What the controls take at 1: 480 across, 330 down (with L1 and R1 the top row lies above the four faces: 366).
    const float most = std::min(safe.w / 480.0f, safe.h / (shoulders == TouchShoulders::Four ? 366.0f : 330.0f));
    const float u = std::max(0.05f, std::min(unit * float(std::clamp(size, Settings::kTouchSizeLeast, Settings::kTouchSizeMost)) / 100.0f, most));
    l.unit = u;
    l.middle = safe.x + safe.w / 2;
    // A tablet is held further up its sides than its corners.
    const float lift = std::clamp((safe.h / u - 420.0f) * 0.25f, 0.0f, 120.0f);
    const float bottom = safe.y + safe.h - lift * u;
    // From the steering's side (the left) or the other, in u; from the bottom.
    const auto put = [&](bool steering, float in, float up, float w, float h) {
        const bool left = steering != left_handed;
        return TouchSpot{left ? safe.x + in * u : safe.x + safe.w - in * u, bottom - up * u, w * u, h * u};
    };
    const auto set = [&](TouchKey k, const TouchSpot& s) { l.spots[size_t(k)] = s; };
    set(TouchKey::Gas, put(false, 50, 86, 40, 72));
    set(TouchKey::Brake, put(false, 138, 86, 40, 72));
    l.face = put(false, 94, 242, 80, 80);
    const auto face = [&](TouchKey k, float x, float y) { set(k, {l.face.x + x * 50 * u, l.face.y + y * 50 * u, 29 * u, 29 * u}); };
    face(TouchKey::Cross, 0, 1);
    face(TouchKey::Circle, 1, 0);
    face(TouchKey::Square, -1, 0);
    face(TouchKey::Triangle, 0, -1);
    l.stick = put(true, 104, 96, 66, 66);
    set(TouchKey::Pad, put(true, 66, 214, 44, 44));
    // At the top, in the middle: the settings, SELECT and Start, no smaller than at 100%.
    const float v = std::max(u, std::min(unit, most)), y = safe.y + 24 * v;
    set(TouchKey::Settings, {l.middle - 72 * v, y, 18 * v, 18 * v});
    set(TouchKey::Select, {l.middle - 14 * v, y, 32 * v, 16 * v});
    set(TouchKey::Start, {l.middle + 58 * v, y, 32 * v, 16 * v});
    if (shoulders != TouchShoulders::None) {
        set(TouchKey::L2, {safe.x + 34 * v, y, 28 * v, 18 * v});
        set(TouchKey::R2, {safe.x + safe.w - 34 * v, y, 28 * v, 18 * v});
    }
    if (shoulders == TouchShoulders::Four) {
        set(TouchKey::L1, {safe.x + 104 * v, y, 28 * v, 18 * v});
        set(TouchKey::R1, {safe.x + safe.w - 104 * v, y, 28 * v, 18 * v});
    }
    for (size_t i = 0; i < places.size(); ++i) {
        const TouchPart part = static_cast<TouchPart>(i);
        const TouchSpot box = touch_part(l, part);
        if (places[i] == TouchOffset{} || box.w <= 0) continue;
        const float in = static_cast<float>(places[i].in) / 1000 * safe.w, up = static_cast<float>(places[i].up) / 1000 * safe.h;
        const float x = box.x + (touch_part_left(part, left_handed) ? in : -in);
        // (Not std::clamp: a window smaller than the control has no such range.)
        const float to_x = std::max(safe.x + box.w, std::min(x, safe.x + safe.w - box.w));
        const float to_y = std::max(safe.y + box.h, std::min(box.y - up, safe.y + safe.h - box.h));
        const auto shift = [&](TouchSpot& s) { s.x += to_x - box.x, s.y += to_y - box.y; };
        if (part == TouchPart::Buttons) {
            shift(l.face);
            for (const TouchKey k : {TouchKey::Cross, TouchKey::Circle, TouchKey::Square, TouchKey::Triangle}) shift(l.spots[size_t(k)]);
        } else {
            shift(l.spots[size_t(touch_part_key(part))]);
        }
    }
    return l;
}

class TouchControls {
public:
    enum class Show : uint8_t { None, SettingsOnly, All };
    struct Stick {
        bool held = false;
        float x = 0, y = 0;        // its middle: where the finger landed
        float at_x = 0, at_y = 0;  // the finger, never further than it goes
        bool operator==(const Stick&) const = default;
    };
    static constexpr uint64_t kSettingsShownMs = 4000;
    static constexpr uint64_t kTapMs = 80;  // a tap presses at least this long: a game that reads 30 times a second sees it

    void place(const TouchLayout& layout) { layout_ = layout; }
    const TouchLayout& layout() const { return layout_; }

    // Once a picture. `touch_device`: a phone or tablet; elsewhere they are
    // there only with Always. `controller`: one is connected.
    void update(TouchMode mode, bool touch_device, bool controller, uint64_t now) {
        mode_ = mode, touch_device_ = touch_device, controller_ = controller;
        if (mode != TouchMode::automatic || controller || !touch_device) touched_ = false;
        std::erase_if(taps_, [&](const Tap& t) { return now >= t.until; });
        const Show was = show_;
        if (mode == TouchMode::always || touched_) show_ = Show::All;
        else show_ = touch_device && now < settings_until_ ? Show::SettingsOnly : Show::None;
        if (was == Show::All && show_ != Show::All) release();
    }
    Show show() const { return show_; }

    // A finger, in the window's units. The one that brings the controls up
    // presses none of them: nobody has seen yet where they are. With a
    // controller connected, or the controls off, a touch brings up the
    // settings button alone for a moment, so the menu is never out of reach
    // (some phones list a controller that isn't one).
    void down(uint64_t id, float x, float y, uint64_t now) {
        up(id, false, now);
        if (show_ != Show::All) {
            const bool on_settings = show_ == Show::SettingsOnly && within(TouchKey::Settings, x, y, 14);
            if (!touch_device_) return;
            if (mode_ == TouchMode::automatic && !controller_) touched_ = true, show_ = Show::All;
            else settings_until_ = now + kSettingsShownMs, show_ = Show::SettingsOnly;
            if (!on_settings) return;
        }
        Finger f{id, Use::None, TouchKey::Count, TouchKey::Count, 0, x, y, x, y, now};
        for (const TouchKey k : {TouchKey::Settings, TouchKey::Start, TouchKey::Select, TouchKey::L2, TouchKey::R2, TouchKey::L1, TouchKey::R1})
            if (within(k, x, y, 8)) f.use = Use::Alone, f.key = k;
        if (f.use == Use::None && show_ == Show::All) {
            const TouchSpot& cross = layout_.at(TouchKey::Pad);
            if (trigger_under(x, y) != TouchKey::Count || buttons_under(x, y)) {
                f.use = Use::Buttons;
                pull(f);
            } else if (std::fabs(x - cross.x) <= cross.w && std::fabs(y - cross.y) <= cross.h) {
                f.use = Use::Pad;
            } else if ((x < layout_.middle) != layout_.left_handed &&
                       std::none_of(fingers_.begin(), fingers_.end(), [](const Finger& o) { return o.use == Use::Stick; })) {
                f.use = Use::Stick;  // (one finger: a second on that side is nobody's)
            }
        }
        press_ |= f.use != Use::None && f.use != Use::Stick;
        fingers_.push_back(f);
    }
    void move(uint64_t id, float x, float y) {
        for (Finger& f : fingers_) {
            if (f.id != id) continue;
            f.x = x, f.y = y;
            if (f.use == Use::Buttons) pull(f);
            if (f.use != Use::Stick) continue;
            // Past the stick's edge its middle comes along, so turning back
            // answers at once however far the thumb has wandered.
            const float dx = x - f.from_x, dy = y - f.from_y, length = std::hypot(dx, dy), reach = layout_.stick.w;
            if (length > reach) f.from_x = x - dx / length * reach, f.from_y = y - dy / length * reach;
        }
    }
    // `lifted`: by the player. Not lifted, it was cancelled (the system took
    // it for a gesture of its own): the settings button isn't pressed.
    void up(uint64_t id, bool lifted, uint64_t now) {
        for (const Finger& f : fingers_) {
            if (f.id != id || !lifted) continue;
            if (f.key == TouchKey::Settings && within(f.key, f.x, f.y, 14)) settings_ = true;
            if (now < f.since + kTapMs) {
                Tap tap{f.since + kTapMs, 0, 0};
                press(f, tap.keys, tap.pad);
                tap.keys &= ~(bit(TouchKey::Brake) | bit(TouchKey::Gas) | bit(TouchKey::Settings));
                if (tap.keys) taps_.push_back(tap);
            }
        }
        std::erase_if(fingers_, [&](const Finger& f) { return f.id == id; });
    }
    // Everything let go: the app left, the menu open. A finger still down is
    // nobody's until it comes down again.
    void release() { fingers_.clear(), taps_.clear(); }
    // A finger came down on a control since the last call (for a tick of the phone's motor).
    bool take_press() { return std::exchange(press_, false); }
    // The settings button was pressed since the last call.
    bool take_settings() {
        const bool was = settings_;
        settings_ = false;
        return was;
    }

    // Bit k: TouchKey k is pressed (the D-pad's: a finger is on it).
    uint32_t pressed() const { return held().keys; }
    // The D-pad's directions (Ps2Button).
    uint16_t pad() const { return held().pad; }
    // How far a trigger is pressed, 0 to 1.
    float trigger(TouchKey k) const {
        float most = 0;
        for (const Finger& f : fingers_)
            if (f.trigger == k) most = std::max(most, f.pressure);
        return most;
    }
    Stick stick() const {
        for (const Finger& f : fingers_)
            if (f.use == Use::Stick) return {true, f.from_x, f.from_y, f.x, f.y};
        return {};
    }
    TouchState state() const {
        TouchState s;
        const Held now = held();
        s.buttons = now.pad;
        constexpr struct {
            TouchKey key;
            uint16_t button;
        } kButtons[] = {{TouchKey::Cross, kPs2Cross}, {TouchKey::Circle, kPs2Circle}, {TouchKey::Square, kPs2Square},
                        {TouchKey::Triangle, kPs2Triangle}, {TouchKey::Start, kPs2Start}, {TouchKey::Select, kPs2Select},
                        {TouchKey::L2, kPs2L2}, {TouchKey::R2, kPs2R2}, {TouchKey::L1, kPs2L1}, {TouchKey::R1, kPs2R1}};
        for (const auto& b : kButtons)
            if (now.keys & bit(b.key)) s.buttons = uint16_t(s.buttons | b.button);
        s.brake = trigger(TouchKey::Brake), s.gas = trigger(TouchKey::Gas);
        // A finger never rests quite still: the first twelfth of the way is the middle.
        const Stick at = stick();
        const float dx = at.at_x - at.x, dy = at.at_y - at.y, reach = std::max(layout_.stick.w, 1e-3f), length = std::hypot(dx, dy) / reach;
        constexpr float kRest = 1.0f / 12;
        if (at.held && length > kRest) {
            const float scale = std::min(1.0f, (length - kRest) / (1 - kRest)) / (length * reach);
            s.x = std::clamp(dx * scale, -1.0f, 1.0f), s.y = std::clamp(dy * scale, -1.0f, 1.0f);
        }
        return s;
    }

private:
    enum class Use : uint8_t { None, Stick, Buttons, Pad, Alone };  // Alone: the small ones at the top: never slid onto
    struct Finger {
        uint64_t id;
        Use use;
        TouchKey key;      // Alone's
        TouchKey trigger;  // the one it holds, also once it has slid off it, until it is on the other
        float pressure;
        float x, y, from_x, from_y;
        uint64_t since;  // when it landed
    };
    struct Tap {  // a short one, pressed for a little after its finger has gone
        uint64_t until;
        uint32_t keys;
        uint16_t pad;
    };
    struct Held {
        uint32_t keys = 0;
        uint16_t pad = 0;
    };

    static constexpr uint32_t bit(TouchKey k) { return 1u << unsigned(k); }
    bool within(TouchKey k, float x, float y, float slack) const {
        const TouchSpot& s = layout_.at(k);
        return s.w > 0 && std::fabs(x - s.x) <= s.w + slack * layout_.unit && std::fabs(y - s.y) <= s.h + slack * layout_.unit;
    }
    TouchKey trigger_under(float x, float y) const {
        for (const TouchKey k : {TouchKey::Gas, TouchKey::Brake})
            if (within(k, x, y, 3)) return k;
        return TouchKey::Count;
    }
    // A finger on a trigger, or slid off the one it holds: pressed as far as
    // it is up the bar, a light touch at its foot (a quarter was no gentle stop), all the way from three quarters up.
    void pull(Finger& f) const {
        if (const TouchKey on = trigger_under(f.x, f.y); on != TouchKey::Count) f.trigger = on;
        if (f.trigger == TouchKey::Count) return;
        const TouchSpot& s = layout_.at(f.trigger);
        const float up = (s.y + s.h - f.y) / (2 * s.h);
        f.pressure = std::clamp(0.08f + up * 1.25f, 0.08f, 1.0f);
    }
    // The buttons a finger that slides over them presses there. Each reaches
    // a little past its edge, so a thumb between two presses both.
    uint32_t buttons_under(float x, float y) const {
        uint32_t bits = 0;
        TouchKey nearest = TouchKey::Cross;
        float least = 1e9f;
        for (const TouchKey k : {TouchKey::Cross, TouchKey::Circle, TouchKey::Square, TouchKey::Triangle}) {
            const TouchSpot& s = layout_.at(k);
            const float past = std::hypot(x - s.x, y - s.y) - s.w;
            if (past <= 12 * layout_.unit) bits |= bit(k);
            if (past < least) least = past, nearest = k;
        }
        if (trigger_under(x, y) != TouchKey::Count) return 0;  // (the triggers come first where the two are close)
        if (!bits && std::hypot(x - layout_.face.x, y - layout_.face.y) <= layout_.face.w) bits = bit(nearest);
        return bits;
    }
    void press(const Finger& f, uint32_t& keys, uint16_t& ways) const {
        if (f.use == Use::Buttons) {
            keys |= buttons_under(f.x, f.y);
            if (f.trigger != TouchKey::Count) keys |= bit(f.trigger);
        } else if (f.use == Use::Alone) {
            if (within(f.key, f.x, f.y, 14)) keys |= bit(f.key);
        } else if (f.use == Use::Pad) {
            keys |= bit(TouchKey::Pad);
            const TouchSpot& s = layout_.at(TouchKey::Pad);
            const float dx = f.x - s.x, dy = f.y - s.y, ax = std::fabs(dx), ay = std::fabs(dy);
            if (std::max(ax, ay) < s.w * 0.2f) return;
            // (Eight ways: both where neither is much the larger, 22.5 degrees either side of the slope.)
            if (ax > ay * 0.4142f) ways = uint16_t(ways | (dx < 0 ? kPs2Left : kPs2Right));
            if (ay > ax * 0.4142f) ways = uint16_t(ways | (dy < 0 ? kPs2Up : kPs2Down));
        }
    }
    Held held() const {
        Held h;
        for (const Finger& f : fingers_) press(f, h.keys, h.pad);
        for (const Tap& t : taps_) h.keys |= t.keys, h.pad = uint16_t(h.pad | t.pad);
        return h;
    }

    TouchLayout layout_;
    std::vector<Finger> fingers_;
    std::vector<Tap> taps_;
    TouchMode mode_ = TouchMode::automatic;
    Show show_ = Show::None;
    bool touch_device_ = false, controller_ = false, touched_ = false, settings_ = false, press_ = false;
    uint64_t settings_until_ = 0;
};

}  // namespace tokyobus
