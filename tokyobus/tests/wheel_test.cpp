// The steering wheel (docs/wheels.md): the pure maths (pad_wheel), the [wheel] settings, and WheelInput against
// SDL virtual joysticks (a wheel with its own pedals, and a separate shifter), its rumble fallback for force, "Find
// it", and, on 64-bit Windows, the MOZA physical angle through a mock MOZA_SDK.dll.
// Usage: wheel_test [mock MOZA dll]
#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <limits>
#include <sstream>
#include <string>

#include "pad_wheel.hpp"
#include "pad_wheel_moza.hpp"
#include "pad_wheel_sdl.hpp"
#include "settings_wheel.hpp"

using namespace tokyobus;

namespace {

int failures = 0;
void check(bool ok, const char* what, int line) {
    if (ok) return;
    std::fprintf(stderr, "wheel_test:%d: %s\n", line, what);
    ++failures;
}
#define CHECK(x) check((x), #x, __LINE__)
bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

void test_release() {
    const WheelState turned{.connected = true, .steering = 0.6f, .accelerator = 1.0f, .brake = 0.12f, .buttons = 0x4001, .extra = 1};
    WheelRelease r;
    CHECK(r.pass(turned, 0.01f) == turned);  // (no menu was open)
    r.hold();
    WheelState w = r.pass(turned, 0.01f);
    CHECK(r.steering_held() && w == WheelState{.connected = true});
    // A pedal that never rests quite at 0 holds nothing else back: the accelerator let go and pressed again counts.
    w = turned, w.accelerator = 0.05f, w.buttons = 1;
    w = r.pass(w, 0.01f);
    CHECK(near(w.accelerator, 0.05f) && w.brake == 0 && w.buttons == 0);
    w = r.pass(turned, 0.01f);
    CHECK(near(w.accelerator, 1) && w.brake == 0 && w.buttons == 0x4000 && w.extra == 0 && w.steering == 0);
    // Pressed on from where it was, it counts too; the steering after a second.
    w = turned, w.brake = 0.4f;
    w = r.pass(w, 1.0f);
    CHECK(near(w.brake, 0.4f) && near(w.steering, 0.6f) && !r.steering_held());
    // Turned to the middle, the steering is the game's at once; a wheel gone meanwhile holds nothing.
    r.hold();
    w = r.pass({.connected = true, .steering = 0.1f}, 0.01f);
    CHECK(near(w.steering, 0.1f) && !r.steering_held());
    r.hold();
    CHECK(r.pass({}, 0.01f) == WheelState{} && r.pass(turned, 0.01f) == turned);
}

void test_maths() {
    // A 900-degree wheel: full axis is 450 degrees; 540 of them for the game's lock.
    CHECK(near(angle_of_axis(1.0f, 900, 0), 450));
    CHECK(near(angle_of_axis(-0.5f, 900, 0), -225));
    CHECK(near(angle_of_axis(0.1f, 900, 0.1f), 0));
    CHECK(near(steering_of_angle(270, 540, 0), 1));
    CHECK(near(steering_of_angle(-135, 540, 0), -0.5f));
    CHECK(near(steering_of_angle(400, 540, 0), 1));
    CHECK(steering_of_angle(2, 540, 3) == 0.0f);
    CHECK(near(steering_of_angle(3 + (270 - 3) * 0.5f, 540, 3), 0.5f));
    // Pedals: released at 1, floored at -1 (most wheels' pedals), dead zones at both ends.
    CHECK(pedal_travel(1.0f, 1.0f, -1.0f, 0.03f, 0.03f) == 0.0f);
    CHECK(near(pedal_travel(0.0f, 1.0f, -1.0f, 0.0f, 0.0f), 0.5f));
    CHECK(pedal_travel(-0.95f, 1.0f, -1.0f, 0.03f, 0.03f) == 1.0f);
    CHECK(pedal_travel(0.97f, 1.0f, -1.0f, 0.03f, 0.03f) == 0.0f);
    float a = 0, b = 0;
    split_combined_pedals(-1.0f, 0.0f, -1.0f, a, b);
    CHECK(a == 1.0f && b == 0.0f);
    split_combined_pedals(0.5f, 0.0f, -1.0f, a, b);
    CHECK(a == 0.0f && b > 0.45f && b < 0.5f);
    split_combined_pedals(1.0f, 0.3f, -1.0f, a, b);
    CHECK(a == 0.0f && b == 1.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(pedal_travel(nan, 1.0f, -1.0f, 0, 0) == 0.0f);
    CHECK(steering_of_angle(nan, 540, 0) == 0.0f);
    CHECK(angle_of_axis(nan, 900, 0) == 0.0f);

    // The wheel as the DualShock 2.
    WheelState w;
    PadState pad;
    pad.left_x = 100;
    CHECK(apply_wheel_to_pad(pad, w, {}) == pad);  // no wheel: the pad as it is
    w.connected = true;
    CHECK(apply_wheel_to_pad(pad, w, {}).left_x == 100);  // centred: the pad's stick
    w.steering = -1.0f;
    w.accelerator = 1.0f;
    w.brake = 0.5f;
    w.buttons = kPs2Triangle;
    const PadState p = apply_wheel_to_pad(pad, w, {});
    CHECK(p.left_x == 0);
    // (tbg1's pedals by default: R2 the accelerator, L2 the brake; tbg2's R1 and L1.)
    CHECK((p.buttons & kPs2R2) && (p.buttons & kPs2L2) && (p.buttons & kPs2Triangle) && !(p.buttons & kPs2Circle));
    CHECK(p.pressure[kPressR2] == 255 && p.pressure[kPressL2] >= 127 && p.pressure[kPressL2] <= 128);
    CHECK(default_pad_mapping(false) == WheelPadMapping{});
    {
        const PadState t = apply_wheel_to_pad(pad, w, default_pad_mapping(true));
        CHECK((t.buttons & kPs2R1) && (t.buttons & kPs2L1) && !(t.buttons & (kPs2R2 | kPs2L2)));
        CHECK(t.pressure[kPressR1] == 255 && t.pressure[kPressL1] >= 127 && t.pressure[kPressL1] <= 128);
    }
    CHECK(p.pressure[kPressTriangle] == 255);
    WheelPadMapping m;
    m.accelerator = kCtlCross;
    m.steering_gain = 2.0f;
    w.steering = 0.25f;
    const PadState q = apply_wheel_to_pad({}, w, m);
    CHECK((q.buttons & kPs2Cross) && q.pressure[kPressCross] == 255 && !(q.buttons & kPs2R2));
    CHECK(q.left_x == 128 + 64);
    {
        // tbg2's Driving Force shares its steering, pedals and paddles with the pad ("Analog"'s controls), not its
        // other buttons (LGDEV's alone).
        WheelState d;
        d.connected = true;
        d.steering = -1.0f;
        d.accelerator = 0.5f;
        d.buttons = kPs2Triangle | kPs2Up;
        d.extra = 2;
        const WheelState s = lgdev_pad_share(d);
        CHECK(s.connected && s.steering == -1.0f && s.accelerator == 0.5f && s.buttons == kPs2Down && s.extra == 0);
        const PadState t = apply_wheel_to_pad({}, s, default_pad_mapping(true));
        CHECK(t.left_x == 0 && (t.buttons & kPs2R1) && (t.buttons & kPs2Down) && !(t.buttons & (kPs2Triangle | kPs2Up)));
        d.extra = 1;
        CHECK(lgdev_pad_share(d).buttons == kPs2Up);
        CHECK(!lgdev_pad_share(WheelState{}).connected);
    }
    w.steering = w.accelerator = w.brake = nan;
    w.buttons = 0;
    CHECK(apply_wheel_to_pad(pad, w, {}) == pad);

    // Force: the player's spring and damper, the game's own replacing the spring, strength over all, inverted.
    ForceSettings s;
    s.strength = 0.5f;
    s.centring = 0.4f;
    s.damper = 0.2f;
    ForceMix f = mix_force({}, s);
    CHECK(near(f.spring, 0.2f) && near(f.damper, 0.1f) && f.constant == 0.0f && f.spring_centre == 0.0f);
    WheelForce g;
    g.spring_active = true;
    g.spring = 0.5f;
    g.spring_centre = 0.1f;
    g.spring_saturation = 0.8f;
    g.constant_active = true;
    g.constant = 0.6f;
    f = mix_force(g, s);
    CHECK(near(f.spring, 0.25f) && near(f.spring_centre, 0.1f) && near(f.spring_saturation, 0.8f) && near(f.constant, 0.3f));
    s.invert = true;
    f = mix_force(g, s);
    CHECK(near(f.constant, -0.3f) && near(f.spring_centre, -0.1f));
    s.game_forces = false;
    f = mix_force(g, s);
    CHECK(near(f.spring, 0.2f) && f.constant == 0.0f);
    s.strength = 0.0f;
    CHECK(mix_force(g, s) == ForceMix{});
    // Software: the spring pulls back to the centre, the damper against the turn.
    CHECK(software_force(ForceMix{0, 1, 0, 1, 0}, 0.5f, 0) < -0.49f);
    CHECK(software_force(ForceMix{0, 1, 0, 0.2f, 0}, 0.5f, 0) == -0.2f);
    CHECK(software_force(ForceMix{0, 0, 0, 1, 0.5f}, 0, 1.0f) == -0.5f);
    CHECK(software_force(ForceMix{0.9f, 1, 0, 1, 0}, -0.5f, 0) == 1.0f);
    s = {};
    s.strength = nan;
    CHECK(mix_force(g, s) == ForceMix{});
    CHECK(software_force(ForceMix{0.25f, 1, 0, 1, 1}, nan, nan) == 0.25f);
    // To the device: a software spring still centres the wheel with the axis read the other way (steering_invert)
    // or the motor turning the other way (force_invert): the game's +0.5 is the device's -0.5, pushed back to +.
    const ForceMix spring_only{0, 1, 0, 1, 0};
    CHECK(device_force(spring_only, false, false, 0.5f, 0, false, false).constant < -0.49f);
    CHECK(device_force(spring_only, false, false, 0.5f, 0, true, false).constant > 0.49f);
    CHECK(device_force(spring_only, false, false, 0.5f, 0, false, true).constant > 0.49f);
    CHECK(device_force(spring_only, false, false, 0.5f, 0, true, true).constant < -0.49f);
    // A native spring stays the driver's; the game's push and the spring's centre turn with the device.
    const ForceMix pushed{0.3f, 0.5f, 0.1f, 1, 0};
    CHECK((device_force(pushed, true, true, 0.5f, 0, false, false) == DeviceForce{0.3f, 0.1f}));
    CHECK((device_force(pushed, true, true, 0.5f, 0, true, false) == DeviceForce{-0.3f, -0.1f}));
    CHECK((device_force(pushed, true, true, 0.5f, 0, true, true) == DeviceForce{0.3f, 0.1f}));
}

void test_settings() {
    WheelBinding b = WheelBinding::parse("axis:03000000aabbccdd:2:-1");
    CHECK(b.kind == WheelBinding::Kind::axis && b.device == "03000000aabbccdd" && b.index == 2 && b.value == -1);
    CHECK(b.text() == "axis:03000000aabbccdd:2:-1");
    b.name = "G29";
    CHECK(b.describe() == "Axis 3 - on G29");
    CHECK(WheelBinding::parse("hat:x:0:4").describe() == "Hat 1 down");
    CHECK(WheelBinding::parse("button:x:7").text() == "button:x:7");
    CHECK(WheelBinding::parse("hat:x:0:3").empty());
    CHECK(WheelBinding::parse("axis:x:0:2").empty());
    CHECK(WheelBinding::parse("button::7").empty());
    CHECK(WheelBinding::parse("nonsense").empty());

    // Everything changed, written, read back the same.
    WheelSettings s;
    s.enabled = false;
    s.steering = WheelBinding::parse("axis:wheelguid:0:0");
    s.angle_source = "moza";
    s.moza_sdk = "C:/MOZA/MOZA_SDK.dll";
    s.rotation = 1080;
    s.steering_range = 450;
    s.steering_deadzone = 1.5f;
    s.steering_centre = 0.02f;
    s.steering_invert = true;
    s.combined_pedals = true;
    s.accelerator.axis = WheelBinding::parse("axis:pedals:1:0");
    s.accelerator.rest = 1.0f;
    s.accelerator.full = -1.0f;
    s.accelerator.deadzone_low = 5;
    s.brake.deadzone_high = 9;
    s.buttons[4] = WheelBinding::parse("button:shifter:0");
    s.buttons[16] = WheelBinding::parse("hat:wheelguid:0:1");
    s.default_buttons = false;
    s.force_feedback = false;
    s.force_strength = 55;
    s.centring = 12;
    s.damper = 34;
    s.game_forces = false;
    s.force_invert = true;
    s.tbg2_mode = "pad";
    s.pad.accelerator = kCtlR2;
    s.pad.brake = kCtlL2;
    s.pad.steering_gain = 1.5f;
    const std::string text = wheel_settings_text(s);
    WheelSettings r;
    std::istringstream in(text);
    std::string line, error;
    int lines = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t eq = line.find(" = ");
        CHECK(eq != std::string::npos);
        if (!set_wheel_setting(r, line.substr(0, eq), line.substr(eq + 3), error)) {
            std::fprintf(stderr, "wheel_test: %s\n", error.c_str());
            CHECK(false);
        }
        ++lines;
    }
    CHECK(lines > 30);
    CHECK(r == s);
    CHECK(wheel_settings_text(WheelSettings{}) != text);
    // Bad values are refused with a reason.
    CHECK(!set_wheel_setting(r, "rotation", "20", error) && !error.empty());
    CHECK(!set_wheel_setting(r, "force_strength", "101", error));
    CHECK(!set_wheel_setting(r, "button_nope", "none", error));
    CHECK(!set_wheel_setting(r, "steering", "axis:x", error));
    CHECK(!set_wheel_setting(r, "steering", "button:x:0", error) && r.steering == s.steering);
    CHECK(!set_wheel_setting(r, "accelerator", "axis:x:0:-1", error) && r.accelerator == s.accelerator);
    CHECK(!set_wheel_setting(r, "pad_accelerator", "extra1", error));
    CHECK(!set_wheel_setting(r, "tbg2_mode", "both", error));
    CHECK(!set_wheel_setting(r, "nope", "1", error));
    CHECK(set_wheel_setting(r, "steering", "none", error) && r.steering.empty());
    // The force settings in 0..1.
    WheelSettings d;
    const ForceSettings f = d.force();
    CHECK(near(f.strength, 0.7f) && near(f.centring, 0.3f) && near(f.damper, 0.1f) && f.game_forces && !f.invert);
    d.force_feedback = false;
    CHECK(d.force().strength == 0.0f);
}

// ---- A wheel and a shifter, as SDL virtual joysticks ----

struct Rumble {
    Uint16 low = 0, high = 0;
    int calls = 0;
};

bool SDLCALL on_rumble(void* user, Uint16 low, Uint16 high) {
    auto* r = static_cast<Rumble*>(user);
    r->low = low, r->high = high, ++r->calls;
    return true;
}

SDL_JoystickID attach(const char* name, SDL_JoystickType type, Uint16 product, int axes, int buttons, int hats,
                      Rumble* rumble) {
    SDL_VirtualJoystickDesc d;
    SDL_INIT_INTERFACE(&d);
    d.type = static_cast<Uint16>(type);
    d.vendor_id = 0x1234;
    d.product_id = product;
    d.naxes = static_cast<Uint16>(axes);
    d.nbuttons = static_cast<Uint16>(buttons);
    d.nhats = static_cast<Uint16>(hats);
    d.name = name;
    d.userdata = rumble;
    if (rumble) d.Rumble = on_rumble;
    return SDL_AttachVirtualJoystick(&d);
}

// A wheel whose first report comes late, its pedals resting at the bottom of their axes (-1): SDL says 0 until then. Taken
// for their rest, that made a pedal let go count as floored.
void test_late_report() {
    const SDL_JoystickID id = attach("Late Wheel", SDL_JOYSTICK_TYPE_WHEEL, 7, 3, 4, 0, nullptr);
    SDL_Joystick* const wheel = SDL_OpenJoystick(id);
    CHECK(wheel);
    if (!wheel) return;
    {
        WheelInput input(WheelSettings{});
        WheelState w = input.poll();
        CHECK(w.connected && w.accelerator == 0.0f && w.brake == 0.0f);
        input.listen(WheelInput::Listen::pedal);
        for (int a : {1, 2}) SDL_SetJoystickVirtualAxis(wheel, a, -32768);
        SDL_UpdateJoysticks();
        w = input.poll();
        CHECK(w.accelerator == 0.0f && w.brake == 0.0f);       // (both were 1)
        CHECK(input.pedal_candidate().empty());                // the report isn't a pedal pressed
        input.stop_listening();
        SDL_SetJoystickVirtualAxis(wheel, 2, 0);
        SDL_UpdateJoysticks();
        CHECK(near(input.poll().brake, 0.5f, 0.02f));
        SDL_SetJoystickVirtualAxis(wheel, 2, 32767);
        SDL_UpdateJoysticks();
        w = input.poll();
        CHECK(w.brake == 1.0f && w.accelerator == 0.0f);
        WheelSettings gentle;
        gentle.brake.gentle = 100;
        gentle.brake.deadzone_low = gentle.brake.deadzone_high = 0;
        SDL_SetJoystickVirtualAxis(wheel, 2, -32768);  // (let go: the settings' change takes the rest again)
        SDL_UpdateJoysticks();
        input.configure(gentle);
        CHECK(input.poll().brake == 0.0f);
        SDL_SetJoystickVirtualAxis(wheel, 2, 32767);
        SDL_UpdateJoysticks();
        CHECK(input.poll().brake == 1.0f);
        SDL_SetJoystickVirtualAxis(wheel, 2, 0);
        SDL_UpdateJoysticks();
        CHECK(near(input.poll().brake, 0.125f, 0.01f));
    }
    // Calibrated before (let go at -1, floored at 1): half pressed until the first report, with nobody's foot on it.
    SDL_CloseJoystick(wheel);
    SDL_DetachVirtualJoystick(id);
    const SDL_JoystickID again = attach("Late Wheel", SDL_JOYSTICK_TYPE_WHEEL, 7, 3, 4, 0, nullptr);
    {
        WheelInput first(WheelSettings{});
        WheelSettings s;
        const WheelBinding steer = first.steering_binding();
        s.accelerator.axis = {WheelBinding::Kind::axis, steer.device, "", 1, 0};
        s.accelerator.rest = -1.0f, s.accelerator.full = 1.0f;
        WheelInput input(s);
        CHECK(input.poll().accelerator == 0.0f);
    }
    SDL_DetachVirtualJoystick(again);
}

void test_sdl(const char* moza_dll) {
    if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK)) {
        std::fprintf(stderr, "wheel_test: SDL joystick: %s\n", SDL_GetError());
        CHECK(false);
        return;
    }
    test_late_report();
    Rumble rumble;
    const SDL_JoystickID wheel_id = attach("Test Wheel", SDL_JOYSTICK_TYPE_WHEEL, 1, 3, 14, 1, &rumble);
    const SDL_JoystickID shifter_id = attach("Test Shifter", SDL_JOYSTICK_TYPE_UNKNOWN, 2, 1, 8, 0, nullptr);
    CHECK(wheel_id != 0 && shifter_id != 0);
    SDL_Joystick* wheel = SDL_OpenJoystick(wheel_id);
    SDL_Joystick* shifter = SDL_OpenJoystick(shifter_id);
    CHECK(wheel && shifter);
    // Pedals released: their axes at the top.
    SDL_SetJoystickVirtualAxis(wheel, 1, 32767);
    SDL_SetJoystickVirtualAxis(wheel, 2, 32767);
    SDL_UpdateJoysticks();

    WheelSettings s;
    {
        WheelInput input(s);
        CHECK(input.devices().size() >= 2);
        const WheelBinding steer = input.steering_binding();
        CHECK(steer.kind == WheelBinding::Kind::axis && steer.name == "Test Wheel" && steer.index == 0);
        WheelState w = input.poll();
        CHECK(w.connected && w.steering == 0.0f && w.accelerator == 0.0f && w.brake == 0.0f);

        // Turned 135 degrees right on a 900-degree wheel, 540 degrees for the lock: half the lock. Accelerator half.
        SDL_SetJoystickVirtualAxis(wheel, 0, static_cast<Sint16>(std::lround(32767 * 135.0 / 450.0)));
        SDL_SetJoystickVirtualAxis(wheel, 1, 0);
        SDL_SetJoystickVirtualButton(wheel, 0, true);  // cross on a PlayStation wheel
        SDL_SetJoystickVirtualHat(wheel, 0, SDL_HAT_UP);
        SDL_UpdateJoysticks();
        w = input.poll();
        CHECK(near(w.steering, 0.5f, 0.01f) && near(input.angle(), 135, 0.5f));
        CHECK(near(w.accelerator, 0.5f, 0.01f) && w.brake == 0.0f);
        CHECK((w.buttons & kPs2Cross) && (w.buttons & kPs2Up));

        // Bound: the shifter's button 3 as R1, the wheel's hat as extra 1; the wheel's own buttons off.
        s.buttons[5] = WheelBinding{WheelBinding::Kind::button, input.devices()[1]->guid, "", 3, 0};
        s.buttons[16] = WheelBinding{WheelBinding::Kind::hat, steer.device, "", 0, SDL_HAT_UP};
        s.default_buttons = false;
        s.steering_invert = true;
        s.rotation = 1080;
        input.configure(s);
        SDL_SetJoystickVirtualButton(shifter, 3, true);
        SDL_UpdateJoysticks();
        w = input.poll();
        CHECK(w.buttons == kPs2R1 && w.extra == 1);
        CHECK(near(w.steering, -135.0f / 450.0f * 540.0f / 270.0f, 0.01f));  // 1080 degrees: the axis is 162 of them
        SDL_SetJoystickVirtualButton(shifter, 3, false);

        s.default_buttons = true;
        s.buttons[kCtlCross] = WheelBinding{WheelBinding::Kind::button, input.devices()[1]->guid, "", 4, 0};
        s.buttons[kCtlUp] = WheelBinding{WheelBinding::Kind::button, input.devices()[1]->guid, "", 5, 0};
        input.configure(s);
        SDL_UpdateJoysticks();
        CHECK((input.poll().buttons & (kPs2Cross | kPs2Up)) == 0);
        SDL_SetJoystickVirtualButton(shifter, 4, true);
        SDL_SetJoystickVirtualButton(shifter, 5, true);
        SDL_UpdateJoysticks();
        CHECK((input.poll().buttons & (kPs2Cross | kPs2Up)) == (kPs2Cross | kPs2Up));
        SDL_SetJoystickVirtualButton(shifter, 4, false);
        SDL_SetJoystickVirtualButton(shifter, 5, false);

        // Force: no motor on a virtual joystick, so its rumble carries the game's push; none when paused.
        WheelForce g;
        g.constant_active = true;
        g.constant = 1.0f;
        input.set_force(g);
        CHECK(rumble.calls > 0 && rumble.low > 40000 && rumble.low < 50000);  // 70% strength
        input.pause(true);
        CHECK(rumble.low == 0);
        input.pause(false);

        // Find it: steering, a pedal (with its range), a button.
        input.listen(WheelInput::Listen::steering);
        SDL_SetJoystickVirtualAxis(wheel, 0, -20000);
        SDL_UpdateJoysticks();
        input.poll();
        auto heard = input.heard();
        CHECK(heard && heard->kind == WheelBinding::Kind::axis && heard->device == steer.device && heard->index == 0);
        input.listen(WheelInput::Listen::pedal);
        SDL_SetJoystickVirtualAxis(wheel, 2, 0);
        SDL_UpdateJoysticks();
        input.poll();
        SDL_SetJoystickVirtualAxis(wheel, 2, -32768);
        SDL_UpdateJoysticks();
        input.poll();
        CHECK(input.pedal_candidate().index == 2 && near(input.pedal_range().first, 1.0f) && near(input.pedal_range().second, -1.0f));
        SDL_SetJoystickVirtualAxis(wheel, 2, 32767);
        SDL_SetJoystickVirtualAxis(wheel, 1, -16384);
        SDL_UpdateJoysticks();
        input.poll();
        CHECK(input.pedal_candidate().index == 2 && near(input.pedal_range().second, -1.0f));
        SDL_SetJoystickVirtualAxis(wheel, 2, -32768);
        input.stop_listening();
        input.listen(WheelInput::Listen::button);
        SDL_SetJoystickVirtualButton(shifter, 6, true);
        SDL_UpdateJoysticks();
        input.poll();
        heard = input.heard();
        CHECK(heard && heard->kind == WheelBinding::Kind::button && heard->index == 6 && heard->name == "Test Shifter");
        CHECK(!input.heard());
        SDL_SetJoystickVirtualButton(shifter, 6, false);

        // Calibrated brake on the wheel's axis 2, now floored.
        s.brake.axis = WheelBinding{WheelBinding::Kind::axis, steer.device, "", 2, 0};
        s.brake.rest = 1.0f;
        s.brake.full = -1.0f;
        input.configure(s);
        SDL_UpdateJoysticks();
        CHECK(input.poll().brake == 1.0f);

        // A configured axis vanished or cannot be read: never treat it as a half-pressed pedal.
        s.brake.axis.index = 9;
        input.configure(s);
        CHECK(input.poll().brake == 0.0f);
        s.steering = steer;
        s.steering.index = 9;
        s.steering_centre = 0.25f;
        input.configure(s);
        CHECK(!input.poll().connected && input.angle() == 0.0f);
        s.steering = steer;
        s.combined_pedals = true;
        s.accelerator.axis = {WheelBinding::Kind::axis, steer.device, "", 1, 0};
        s.accelerator.deadzone_low = 45;
        s.brake.deadzone_low = 0;
        s.brake.deadzone_high = 0;
        input.configure(s);
        SDL_SetJoystickVirtualAxis(wheel, 1, -8192);
        SDL_UpdateJoysticks();
        CHECK(input.poll().accelerator == 0.0f);
        SDL_SetJoystickVirtualAxis(wheel, 1, 8192);
        SDL_UpdateJoysticks();
        CHECK(near(input.poll().brake, 0.25f));

        // A 270-degree wheel left at the 540-degree range: the axis's end is the game's full lock (it was half).
        s.rotation = 270.0f;
        s.steering_range = 540.0f;
        s.steering_invert = false;
        s.steering_centre = 0.0f;
        input.configure(s);
        SDL_SetJoystickVirtualAxis(wheel, 0, 32767);
        SDL_UpdateJoysticks();
        CHECK(near(input.poll().steering, 1.0f));
        SDL_SetJoystickVirtualAxis(wheel, 0, -16384);
        SDL_UpdateJoysticks();
        CHECK(near(input.poll().steering, -0.5f, 0.01f));
        SDL_SetJoystickVirtualAxis(wheel, 0, 0);

        // Disabling the wheel takes effect before the next poll.
        input.set_force(g);
        CHECK(rumble.low > 0);
        s.enabled = false;
        input.configure(s);
        CHECK(rumble.low == 0);
        input.set_force(g);
        CHECK(rumble.low == 0 && !input.poll().connected);
    }

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
    if (moza_dll) {
        SDL_SharedObject* mock = SDL_LoadObject(moza_dll);
        CHECK(mock != nullptr);
        if (mock) {
            const auto set_angle = reinterpret_cast<void (*)(float)>(SDL_LoadFunction(mock, "mock_set_angle"));
            const auto set_error = reinterpret_cast<void (*)(int)>(SDL_LoadFunction(mock, "mock_set_error"));
            const auto installs = reinterpret_cast<int (*)()>(SDL_LoadFunction(mock, "mock_installs"));
            const auto removes = reinterpret_cast<int (*)()>(SDL_LoadFunction(mock, "mock_removes"));
            {
                MozaAngle moza;
                CHECK(moza.open(moza_dll) && installs() == 1);
                set_angle(-90.5f);
                CHECK(moza.read() && near(static_cast<float>(*moza.read()), -90.5f));
                set_error(5);  // missed samples: still an angle
                CHECK(moza.read().has_value());
                set_error(2);
                CHECK(!moza.read() && moza.status().find("error 2") != std::string::npos);
                set_error(0);
            }
            CHECK(removes() == 1);
            // The wheel's angle from MOZA, not its axis.
            WheelSettings m;
            m.angle_source = "moza";
            m.moza_sdk = moza_dll;
            WheelInput input(m);
            set_angle(135.0f);
            SDL_SetJoystickVirtualAxis(wheel, 0, 0);
            SDL_UpdateJoysticks();
            CHECK(near(input.poll().steering, 0.5f) && input.moza_status() == "MOZA physical angle is being read");
            set_error(2);
            SDL_SetJoystickVirtualAxis(wheel, 0, -9830);
            SDL_UpdateJoysticks();
            CHECK(near(input.poll().steering, -0.5f));
            set_error(0);
            m.moza_sdk += ".missing";
            input.configure(m);
            CHECK(near(input.poll().steering, -0.5f) && input.moza_status().find("could not load") != std::string::npos);
            m.moza_sdk = moza_dll;
            input.configure(m);
            CHECK(near(input.poll().steering, 0.5f));
            SDL_UnloadObject(mock);
        }
    }
#else
    (void)moza_dll;
#endif

    SDL_CloseJoystick(wheel);
    SDL_CloseJoystick(shifter);
    SDL_DetachVirtualJoystick(wheel_id);
    SDL_DetachVirtualJoystick(shifter_id);
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
}

void test_reconnect() {
    if (!SDL_InitSubSystem(SDL_INIT_JOYSTICK)) {
        CHECK(false);
        return;
    }
    const SDL_JoystickID wheel_id = attach("Two-axis wheel", SDL_JOYSTICK_TYPE_WHEEL, 5, 2, 0, 0, nullptr);
    const SDL_JoystickID duplicate = attach("Two-axis wheel", SDL_JOYSTICK_TYPE_WHEEL, 5, 2, 0, 0, nullptr);
    const SDL_JoystickID gas_id = attach("External accelerator", SDL_JOYSTICK_TYPE_UNKNOWN, 6, 1, 0, 0, nullptr);
    const SDL_JoystickID brake_id = attach("External brake", SDL_JOYSTICK_TYPE_UNKNOWN, 7, 1, 0, 0, nullptr);
    SDL_Joystick* wheel = SDL_OpenJoystick(wheel_id);
    SDL_Joystick* gas = SDL_OpenJoystick(gas_id);
    SDL_Joystick* brake = SDL_OpenJoystick(brake_id);
    CHECK(wheel && gas && brake && duplicate);
    if (wheel && gas && brake && duplicate) {
        SDL_SetJoystickVirtualAxis(wheel, 1, 32767);
        SDL_SetJoystickVirtualAxis(gas, 0, 32767);
        SDL_SetJoystickVirtualAxis(brake, 0, -32768);
        SDL_UpdateJoysticks();
        WheelSettings settings;
        WheelInput input(settings);
        CHECK(input.uses(wheel_id) && !input.uses(duplicate));
        input.poll();
        SDL_SetJoystickVirtualAxis(wheel, 1, -32768);
        SDL_UpdateJoysticks();
        CHECK(input.poll().accelerator == 1.0f && input.last().brake == 0.0f);
        for (const auto& device : input.devices()) {
            const WheelBinding axis{WheelBinding::Kind::axis, device->guid, device->name, 0, 0};
            if (device->id == gas_id) settings.accelerator.axis = axis;
            if (device->id == brake_id) settings.brake.axis = axis;
        }
        input.configure(settings);
        CHECK(input.poll().accelerator == 0.0f && input.last().brake == 0.0f);
        SDL_SetJoystickVirtualAxis(brake, 0, 0);
        SDL_CloseJoystick(gas);
        gas = nullptr;
        CHECK(SDL_DetachVirtualJoystick(gas_id));
        SDL_UpdateJoysticks();
        CHECK(input.poll().accelerator == 0.0f && near(input.last().brake, 0.5f));
        const SDL_JoystickID replacement = attach("External accelerator", SDL_JOYSTICK_TYPE_UNKNOWN, 6, 1, 0, 0, nullptr);
        SDL_Joystick* replugged = SDL_OpenJoystick(replacement);
        CHECK(replugged != nullptr);
        if (replugged) {
            SDL_SetJoystickVirtualAxis(replugged, 0, -32768);
            SDL_UpdateJoysticks();
            CHECK(input.poll().accelerator == 0.0f && near(input.last().brake, 0.5f));
            SDL_SetJoystickVirtualAxis(replugged, 0, 32767);
            SDL_UpdateJoysticks();
            CHECK(input.poll().accelerator == 1.0f && near(input.last().brake, 0.5f));
            SDL_CloseJoystick(replugged);
        }
        SDL_DetachVirtualJoystick(replacement);
    }
    if (gas) {
        SDL_CloseJoystick(gas);
        SDL_DetachVirtualJoystick(gas_id);
    }
    if (brake) SDL_CloseJoystick(brake);
    if (wheel) SDL_CloseJoystick(wheel);
    SDL_DetachVirtualJoystick(brake_id);
    SDL_DetachVirtualJoystick(wheel_id);
    SDL_DetachVirtualJoystick(duplicate);
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
}

}  // namespace

int main(int argc, char** argv) {
    test_maths();
    test_release();
    test_settings();
    test_sdl(argc > 1 ? argv[1] : nullptr);
    test_reconnect();
    SDL_Quit();
    if (failures) {
        std::fprintf(stderr, "wheel_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("wheel_test: all passed\n");
    return 0;
}
