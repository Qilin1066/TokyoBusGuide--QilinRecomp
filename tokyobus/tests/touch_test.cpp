// The controls drawn on the screen (touch_controls.hpp) and the menu under a finger (menu_touch.hpp).
#include "touch_controls.hpp"

#include <cmath>
#include <cstdio>
#include <utility>
#include <vector>

#include "menu_touch.hpp"

namespace {

int g_failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::printf("FAIL line %d: %s\n", line, what);
    ++g_failures;
}
#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

bool close_to(double a, double b) { return std::fabs(a - b) < 0.01; }

using namespace tokyobus;
using Show = TouchControls::Show;
using enum TouchShoulders;

// All of them inside the safe area and none over another, on phones, tablets and small or odd
// windows, at every size, for either hand; the triggers the largest.
void layouts() {
    struct Screen {
        float w, h, unit;
        TouchArea safe;
    };
    const Screen screens[] = {{2400, 1080, 2.625f, {90, 0, 2220, 1040}}, {844, 390, 1, {47, 0, 750, 369}}, {1024, 768, 1, {0, 0, 1024, 748}},
                              {2560, 1600, 2, {0, 0, 2560, 1600}},      {640, 480, 1, {0, 0, 640, 480}},  {320, 240, 1, {0, 0, 320, 240}},
                              {3440, 1440, 1, {0, 0, 3440, 1440}},      {1080, 1200, 2.6f, {20, 60, 1040, 1100}}};
    for (const Screen& screen : screens)
        for (const unsigned size : {50u, 100u, 150u, 900u})
            for (const auto& [left, shoulders] : {std::pair{false, None}, std::pair{true, None}, std::pair{false, Two}, std::pair{true, Two}, std::pair{false, Four}, std::pair{true, Four}}) {
                const TouchLayout l = touch_layout(screen.safe, screen.unit, size, left, shoulders);
                std::vector<TouchSpot> all;
                for (const TouchSpot& s : l.spots)
                    if (s.w > 0) all.push_back(s);
                CHECK(all.size() == kTouchKeys - (shoulders == None ? 4 : shoulders == Two ? 2 : 0));
                all.push_back(l.stick);
                bool inside = true, apart = true;
                for (size_t i = 0; i < all.size(); ++i) {
                    const TouchSpot& a = all[i];
                    inside &= a.w > 0 && a.x - a.w >= screen.safe.x && a.x + a.w <= screen.safe.x + screen.safe.w && a.y - a.h >= screen.safe.y &&
                              a.y + a.h <= screen.safe.y + screen.safe.h;
                    for (size_t j = i + 1; j < all.size(); ++j) {
                        const TouchSpot& b = all[j];
                        apart &= i < 4 && j < 4 ? std::hypot(a.x - b.x, a.y - b.y) >= a.w + b.w
                                                : std::fabs(a.x - b.x) >= a.w + b.w || std::fabs(a.y - b.y) >= a.h + b.h;
                    }
                }
                CHECK(inside);
                CHECK(apart);
                CHECK(l.at(TouchKey::Gas).w > l.at(TouchKey::Cross).w && (size < 100 || l.at(TouchKey::Cross).w > l.at(TouchKey::Settings).w));
                CHECK(l.at(TouchKey::Settings).w >= touch_layout(screen.safe, screen.unit, 100, left, shoulders).at(TouchKey::Settings).w);  // never too small to hit
                CHECK((l.stick.x < l.middle) != left && (l.at(TouchKey::Gas).x > l.middle) != left);
                CHECK(l.at(TouchKey::Square).x < l.at(TouchKey::Circle).x && l.at(TouchKey::Triangle).y < l.at(TouchKey::Cross).y);  // the diamond isn't turned round
            }
}

// Moved by the player: each by itself, the four buttons together, mirrored for the other hand, never off the screen.
void places() {
    const TouchArea safe{40, 10, 1000, 480};
    for (const bool left : {false, true}) {
        const TouchLayout own = touch_layout(safe, 1, 100, left, Four);
        CHECK(touch_layout(safe, 1, 100, left, Four, TouchPlaces{}) == own);
        for (size_t i = 0; i < size_t(TouchPart::Count); ++i) {
            const TouchPart part = TouchPart(i);
            CHECK(touch_part_at(own, touch_part(own, part).x, touch_part(own, part).y) == part);
            TouchPlaces moved{};
            moved[i] = touch_moved(part, {}, safe, left, -30, 24);
            const TouchLayout l = touch_layout(safe, 1, 100, left, Four, moved);
            for (size_t k = 0; k < kTouchKeys; ++k) {
                const bool goes = part == TouchPart::Buttons ? k < 4 : TouchKey(k) == touch_part_key(part);
                const float dx = l.spots[k].x - own.spots[k].x, dy = l.spots[k].y - own.spots[k].y;
                // (Those at an edge go only as far as it.)
                CHECK(goes ? dx <= 0 && dx >= -30.01f && dy >= 0 && dy <= 24.01f && (dx < 0 || dy > 0) : dx == 0 && dy == 0);
            }
            for (const TouchOffset far_off : {TouchOffset{1000, 1000}, TouchOffset{-1000, -1000}}) {
                moved[i] = far_off;
                const TouchSpot s = touch_part(touch_layout(safe, 1, 100, left, Four, moved), part);
                CHECK(s.x - s.w >= safe.x - 0.01f && s.x + s.w <= safe.x + safe.w + 0.01f && s.y - s.h >= safe.y - 0.01f && s.y + s.h <= safe.y + safe.h + 0.01f);
            }
        }
        // The same offsets for the other hand: the mirror image.
        TouchPlaces pedal{};
        pedal[size_t(TouchPart::Brake)] = {50, 60};
        const TouchSpot a = touch_layout(safe, 1, 100, left, None, pedal).at(TouchKey::Brake), b = touch_layout(safe, 1, 100, !left, None, pedal).at(TouchKey::Brake);
        CHECK(close_to(a.x - safe.x, safe.x + safe.w - b.x) && close_to(a.y, b.y));
        // Shoulders that aren't drawn stay away, wherever they were moved.
        pedal[size_t(TouchPart::L1)] = {50, -60};
        CHECK(touch_layout(safe, 1, 100, left, Two, pedal).at(TouchKey::L1) == TouchSpot{});
    }
    const TouchLayout l = touch_layout(safe, 1, 100, false, None);
    CHECK(touch_part_at(l, l.middle, safe.y + safe.h / 2) == TouchPart::Count);
    TouchControls t;
    t.place(l);
    t.update(TouchMode::always, true, false, 0);
    t.down(1, l.at(TouchKey::Cross).x, l.at(TouchKey::Cross).y, 0);
    CHECK(t.take_press() && !t.take_press());
    t.down(2, l.stick.x, l.stick.y, 0);
    CHECK(!t.take_press());  // (steering doesn't tick)
}

void fingers() {
    const TouchLayout l = touch_layout({0, 0, 900, 420}, 1, 100, false, TouchShoulders::Four);
    const auto ready = [&](TouchControls& t) {
        t.place(l);
        t.update(TouchMode::always, true, false, 0);
    };
    const auto on = [&](TouchControls& t, uint64_t id, TouchKey k, uint64_t now = 0) { t.down(id, l.at(k).x, l.at(k).y, now); };
    const auto top = [&](TouchKey k) { return l.at(k).y - l.at(k).h; };
    const auto foot = [&](TouchKey k) { return l.at(k).y + l.at(k).h; };
    {  // Each button is its own, and let go with its finger.
        constexpr struct {
            TouchKey key;
            uint16_t button;
        } kKeys[] = {{TouchKey::Cross, kPs2Cross}, {TouchKey::Circle, kPs2Circle}, {TouchKey::Square, kPs2Square}, {TouchKey::Triangle, kPs2Triangle}, {TouchKey::Start, kPs2Start},
                     {TouchKey::Select, kPs2Select}, {TouchKey::L2, kPs2L2}, {TouchKey::R2, kPs2R2}, {TouchKey::L1, kPs2L1}, {TouchKey::R1, kPs2R1}};
        for (const auto& k : kKeys) {
            TouchControls t;
            ready(t);
            on(t, 1, k.key);
            TouchState want;
            want.buttons = k.button;
            CHECK(t.state() == want);
            t.up(1, true, 500);
            CHECK(t.state() == TouchState{});
        }
        TouchControls t;
        ready(t);
        on(t, 1, TouchKey::Start);
        t.move(1, l.at(TouchKey::Cross).x, l.at(TouchKey::Cross).y);  // Start doesn't slide onto the others
        CHECK(t.state() == TouchState{});
    }
    {  // A tap is pressed long enough for a game to read, a cancelled one not.
        TouchControls t;
        ready(t);
        on(t, 1, TouchKey::Cross, 1000);
        t.up(1, true, 1010);
        CHECK(t.state().buttons == kPs2Cross);
        t.update(TouchMode::always, true, false, 1000 + TouchControls::kTapMs - 1);
        CHECK(t.state().buttons == kPs2Cross);
        t.update(TouchMode::always, true, false, 1000 + TouchControls::kTapMs);
        CHECK(t.state() == TouchState{});
        on(t, 1, TouchKey::Cross, 2000);
        t.up(1, false, 2010);
        CHECK(t.state() == TouchState{});
        on(t, 1, TouchKey::Cross, 3000);
        t.up(1, true, 3010);
        t.release();  // the menu opened
        CHECK(t.state() == TouchState{});
    }
    {  // The triggers: further the higher the thumb is; held as it slides onto a button, past the edge, or to the other.
        TouchControls t;
        ready(t);
        const TouchSpot &r = l.at(TouchKey::Gas), &brake = l.at(TouchKey::Brake), &a = l.at(TouchKey::Cross);
        t.down(1, r.x, foot(TouchKey::Gas), 0);
        CHECK(close_to(t.state().gas, 0.08) && t.state().brake == 0);
        t.move(1, r.x, r.y);
        CHECK(t.state().gas > 0.65f && t.state().gas < 0.75f);
        t.move(1, r.x, top(TouchKey::Gas));
        CHECK(t.state().gas == 1 && t.state().buttons == 0);
        t.move(1, a.x, a.y);
        CHECK(t.state().gas == 1 && t.state().buttons == kPs2Cross);
        t.move(1, r.x, top(TouchKey::Gas));
        CHECK(t.state().gas == 1 && t.state().buttons == 0);
        t.move(1, r.x + 2 * r.w, r.y);
        CHECK(t.state().gas > 0.65f);
        t.move(1, brake.x, top(TouchKey::Brake));
        CHECK(t.state().gas == 0 && t.state().brake == 1);
        t.down(2, r.x, top(TouchKey::Gas), 0);
        CHECK(t.state().gas == 1 && t.state().brake == 1);
        t.up(1, true, 10);
        CHECK(t.state().gas == 1 && t.state().brake == 0);
        // One that began on a button takes the trigger it slides onto, not before.
        t.up(2, true, 500);
        on(t, 3, TouchKey::Cross);
        CHECK(t.state().gas == 0 && t.state().brake == 0);
        t.move(3, r.x, r.y);
        CHECK(t.state().gas > 0.65f && t.state().buttons == 0);
    }
    {  // Several at once: steering, the gas and a button; a thumb between two buttons presses both.
        TouchControls t;
        ready(t);
        t.down(1, 160, 300, 0);
        on(t, 2, TouchKey::Gas);
        on(t, 3, TouchKey::Cross);
        t.move(1, 160 + l.stick.w, 300);
        CHECK(t.state().x == 1 && t.state().y == 0 && t.state().gas > 0.65f && t.state().buttons == kPs2Cross);
        const auto &a = l.at(TouchKey::Cross), &b = l.at(TouchKey::Circle);
        t.move(3, (a.x + b.x) / 2, (a.y + b.y) / 2);
        CHECK(t.state().buttons == (kPs2Cross | kPs2Circle));
        t.move(3, l.face.x - 200, l.face.y);
        CHECK(t.state().buttons == 0);
        t.release();
        CHECK(t.state() == TouchState{});
        t.move(1, 200, 200);  // still down: nobody's until it lands again
        CHECK(t.state() == TouchState{});
    }
    {  // The stick: where the thumb lands is its middle; down is positive; a thumb gone too far turns back at once.
        TouchControls t;
        ready(t);
        t.down(1, 200, 250, 0);
        t.move(1, 202, 250);
        CHECK(t.state().x == 0);  // at rest
        t.move(1, 200, 250 - l.stick.w / 2);
        CHECK(t.state().y < -0.4f && t.state().y > -0.5f);
        t.move(1, 200, 250 - 3 * l.stick.w);
        CHECK(t.state().y == -1);
        t.move(1, 200, 250 - 2 * l.stick.w);
        CHECK(t.state().y == 0);
        t.down(2, 180, 330, 0);  // a second finger on that side doesn't take it
        t.move(2, 0, 330);
        CHECK(t.state().x == 0);
        t.down(3, 500, 250, 0);  // the other side steers nothing
        t.move(3, 600, 250);
        CHECK(t.state().x == 0);
    }
    {  // The D-pad: eight ways, and none in the middle.
        TouchControls t;
        ready(t);
        const auto& p = l.at(TouchKey::Pad);
        t.down(1, p.x, p.y, 0);
        CHECK(t.state().buttons == 0);
        t.move(1, p.x, p.y - 40);
        CHECK(t.state().buttons == kPs2Up);
        t.move(1, p.x + 30, p.y + 30);
        CHECK(t.state().buttons == (kPs2Down | kPs2Right));
        t.move(1, p.x - 200, p.y + 10);  // slid well past its edge
        CHECK(t.state().buttons == kPs2Left);
    }
    {  // Steering on the right, for the left-handed.
        TouchControls t;
        t.place(touch_layout({0, 0, 900, 420}, 1, 100, true, TouchShoulders::Four));
        t.update(TouchMode::always, true, false, 0);
        t.down(1, 700, 300, 0);
        t.move(1, 600, 300);
        CHECK(t.state().x == -1);
    }
    {  // By themselves: none until a phone is touched, by a touch that presses nothing; gone with a controller.
        TouchControls t;
        t.place(l);
        t.update(TouchMode::automatic, true, false, 0);
        CHECK(t.show() == Show::None);
        on(t, 1, TouchKey::Cross);
        CHECK(t.show() == Show::All && t.state() == TouchState{});
        t.up(1, true, 0);
        t.update(TouchMode::automatic, true, false, 60000);
        CHECK(t.show() == Show::All);
        on(t, 1, TouchKey::Cross);
        CHECK(t.state().buttons == kPs2Cross);
        t.update(TouchMode::automatic, true, true, 60016);
        CHECK(t.show() == Show::None && t.state() == TouchState{});
        // With one connected a touch brings up the settings button alone, for a while.
        t.down(2, 300, 300, 61000);
        t.update(TouchMode::automatic, true, true, 61016);
        CHECK(t.show() == Show::SettingsOnly && t.state() == TouchState{});
        on(t, 3, TouchKey::Cross);
        CHECK(t.state() == TouchState{} && !t.take_settings());
        t.down(4, l.at(TouchKey::Settings).x, l.at(TouchKey::Settings).y, 62000);
        CHECK(!t.take_settings());
        t.up(4, true, 62010);
        CHECK(t.take_settings() && !t.take_settings());
        t.update(TouchMode::automatic, true, true, 70000);
        CHECK(t.show() == Show::None);
        // The controller gone, they wait for the next touch.
        t.update(TouchMode::automatic, true, false, 70016);
        CHECK(t.show() == Show::None);
        // Off: the settings button all the same, on a phone.
        t.update(TouchMode::off, true, false, 80000);
        t.down(5, 300, 300, 80000);
        CHECK(t.show() == Show::SettingsOnly);
    }
    {  // On a desktop: never by themselves, whatever touches it; there with Always.
        TouchControls t;
        t.place(l);
        for (const TouchMode mode : {TouchMode::automatic, TouchMode::off}) {
            t.update(mode, false, false, 1000);
            on(t, 1, TouchKey::Settings);
            t.up(1, true, 0);
            CHECK(t.show() == Show::None && !t.take_settings());
        }
        t.update(TouchMode::always, false, true, 2000);
        CHECK(t.show() == Show::All);
        on(t, 1, TouchKey::Settings);
        t.move(1, 300, 300);  // off it before it is let go
        t.up(1, true, 0);
        CHECK(!t.take_settings());
        on(t, 1, TouchKey::Settings);
        t.up(1, false, 0);  // cancelled
        CHECK(!t.take_settings());
    }
}

// What the game's pad gets: the pedals' pressures on each game's own controls, the stick, and nothing of its own.
void pad() {
    PadState held;
    held.buttons = kPs2Up;
    CHECK(touched_pad(held, {}, default_pad_mapping(false), 0) == held);
    TouchState t;
    t.gas = 1, t.brake = 0.5f, t.x = 1, t.buttons = kPs2Cross;
    const PadState one = touched_pad(held, t, default_pad_mapping(false), 0);
    CHECK(one.buttons == (kPs2Up | kPs2Cross | kPs2R2 | kPs2L2) && one.left_x == 255 && one.left_y == 128);
    CHECK(one.pressure[kPressR2] == 255 && one.pressure[kPressL2] > 120 && one.pressure[kPressL2] < 135 && one.pressure[kPressCross] == 255);
    const PadState two = touched_pad(held, t, default_pad_mapping(true), 0);
    CHECK(two.buttons == (kPs2Up | kPs2Cross | kPs2R1 | kPs2L1) && two.pressure[kPressR1] == 255 && two.pressure[kPressR2] == 0);
    t = {};
    t.y = -1;
    CHECK(touched_pad({}, t, default_pad_mapping(false), 0).left_y == 0);
    // tbg1's other two controller layouts: cross and square, then the right stick, down and up.
    CHECK(tbg1_pad_layout(0) == 0 && tbg1_pad_layout(1) == 1 && tbg1_pad_layout(2) == 2 && tbg1_pad_layout(4) == 1 && tbg1_pad_layout(0xff) == 0);
    t = {};
    t.gas = 1, t.brake = 0.5f, t.x = -1, t.buttons = kPs2L2;
    const PadState cross = touched_pad({}, t, default_pad_mapping(false), 1);
    CHECK(cross.buttons == (kPs2Cross | kPs2Square | kPs2L2) && cross.pressure[kPressCross] == 255 && cross.pressure[kPressR2] == 0 && cross.left_x == 0);
    CHECK(cross.pressure[kPressSquare] > 120 && cross.pressure[kPressSquare] < 135 && cross.right_y == 128);
    PadState stick = touched_pad({}, t, default_pad_mapping(false), 2);
    CHECK(stick.buttons == kPs2L2 && stick.right_y == 64 && stick.right_x == 128 && stick.left_x == 0);
    t.brake = 0;
    CHECK(touched_pad({}, t, default_pad_mapping(false), 2).right_y == 255);
    t.gas = 0, t.brake = 1;
    CHECK(touched_pad({}, t, default_pad_mapping(false), 2).right_y == 0);
    CHECK(touch_shoulders(true, 0) == TouchShoulders::Two && touch_shoulders(false, 0) == TouchShoulders::None);
    CHECK(touch_shoulders(false, 1) == TouchShoulders::Four && touch_shoulders(false, 2) == TouchShoulders::Four);
}

// The menu under a finger: taps press, drags up and down scroll and press
// nothing, drags sideways and long presses move sliders.
void menu_touch() {
    using tokyobus::MenuTouch;
    {
        MenuTouch t;
        t.down(1, 100, 100, 10, 1000);
        CHECK(!t.step(1000).pointer);
        t.move(1, 103, 104);
        t.up(1);
        auto s = t.step(1016);
        CHECK(s.pointer && s.button && close_to(s.x, 100) && close_to(s.y, 100));
        s = t.step(1032);
        CHECK(s.pointer && !s.button && close_to(s.x, 100) && close_to(s.y, 100));
        CHECK(t.step(1048).leave);
        s = t.step(1064);
        CHECK(!s.pointer && !s.leave && !s.scrolls);
    }
    {  // Scrolled, and running on after; another touch stops it and presses nothing.
        MenuTouch t;
        t.down(1, 100, 300, 10, 1000);
        uint64_t now = 1000;
        float moved = 0;
        for (int k = 1; k <= 10; ++k) {
            t.move(1, 100, 300 - 12.0f * float(k));
            const auto s = t.step(now += 16);
            CHECK(!s.pointer);
            moved += s.scroll;
        }
        CHECK(close_to(moved, -120));
        t.up(1);
        const auto s = t.step(now += 16);
        CHECK(s.scrolls && s.scroll < -3);
        t.down(2, 50, 50, 10, now);
        t.up(2);
        for (int k = 0; k < 4; ++k) {
            const auto after = t.step(now += 16);
            CHECK(!after.pointer && close_to(after.scroll, 0));
        }
        // Left alone, it ends by itself.
        t.down(1, 100, 300, 10, now);
        t.move(1, 100, 200);
        t.step(now += 16);
        t.up(1);
        for (int k = 0; k < 400; ++k) t.step(now += 16);
        CHECK(!t.step(now).scrolls);
    }
    {  // A slider: pressed where the finger landed, then dragged.
        MenuTouch t;
        t.down(1, 100, 100, 10, 1000);
        t.move(1, 130, 105);
        auto s = t.step(1016);
        CHECK(s.pointer && s.button && close_to(s.x, 100));
        s = t.step(1032);
        CHECK(s.button && close_to(s.x, 130));
        t.down(2, 500, 500, 10, 1040);  // a second finger does nothing
        t.move(2, 600, 500);
        CHECK(close_to(t.step(1048).x, 130));
        t.cancel();
        s = t.step(1064);  // taken by the system: let go where nothing is
        CHECK(s.pointer && !s.button && s.x < -1000);
        CHECK(t.step(1080).leave);
    }
    {  // Held still: pressed too.
        MenuTouch t;
        t.down(1, 100, 100, 10, 1000);
        CHECK(!t.step(1000 + MenuTouch::kHoldMs - 1).pointer && t.step(1000 + MenuTouch::kHoldMs).button);
    }
}

}  // namespace

int main() {
    layouts();
    places();
    fingers();
    pad();
    menu_touch();
    if (g_failures) std::printf("%d failed\n", g_failures);
    else std::printf("all passed\n");
    return g_failures ? 1 : 0;
}
