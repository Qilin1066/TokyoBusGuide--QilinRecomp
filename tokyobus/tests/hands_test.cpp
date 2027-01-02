// Between the player's hands and the bus: the triggers' dead zone, keys that press a pedal as a foot does and turn the
// wheel over a time, the right stick as a control, a wheel's pedals in tbg1's three layouts, tilting, what each control
// does; and the low batteries' notices and the log of the run before. No game and no window.
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "battery_notice.hpp"
#include "control_jobs.hpp"
#include "qilin/host/pad.hpp"
#include "run_end.hpp"
#include "settings.hpp"

using namespace tokyobus;
namespace host = qilin::host;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "hands_test: %s\n", what);
    ++failures;
}
constexpr uint64_t kMs = 1'000'000;

// The game's defaults, its keys' codes their first letters.
ControlTable table(SettingsGame game, const char* more = "") {
    set_settings_game(game);
    Settings s;
    std::string error;
    check(parse_settings(std::string("[controls]\n") + more, s, error), error.c_str());
    std::vector<std::string> unknown;
    return control_table(s, [](const std::string& k) { return k.size() == 1 ? int(k[0]) : 1000 + int(k.size()); }, unknown);
}
HostInput key(char k) {
    HostInput in;
    in.key_down = [k](int code) { return code == int(k); };
    return in;
}

void test_triggers() {
    const ControlTable t = table(SettingsGame::tbg1);
    HostInput in;
    in.left_trigger = 0.055f;  // (a worn trigger's rest)
    check(compose(t, in) == PadState{}, "a trigger inside its dead zone brakes nothing");
    in.left_trigger = 0.07f;
    PadState p = compose(t, in);
    check(p.buttons == kPs2L2 && p.pressure[kPressL2] >= 1 && p.pressure[kPressL2] <= 4, "the brake begins at a touch, not at a sixteenth of its way");
    int last = 0;
    bool even = true;
    for (int i = 60; i <= 1000; ++i) {
        in.left_trigger = float(i) / 1000.0f;
        const int now = compose(t, in).pressure[kPressL2];
        even &= now >= last && now <= last + 1;
        last = now;
    }
    check(even && last == 255, "the brake follows the trigger without a step, to the floor");
    const ControlTable wide = table(SettingsGame::tbg1, "trigger_deadzone = 30\n");
    in.left_trigger = 0.29f;
    check(compose(wide, in) == PadState{}, "a wider dead zone");
    const ControlTable gentle = table(SettingsGame::tbg1, "trigger_deadzone = 0\ntrigger_gentle = 100\n");
    in.left_trigger = 0.5f;
    check(compose(gentle, in).pressure[kPressL2] == 32, "gentler at the start: half a pull is an eighth of the brake");
    in.left_trigger = 1.0f;
    check(compose(gentle, in).pressure[kPressL2] == 255, "and its end the floor");
}

void test_key_pedals() {
    const ControlTable t = table(SettingsGame::tbg2);
    KeyTravel keys;
    keys.set_pedals(default_pad_mapping(true), true, 0);
    const auto at = [&](const HostInput& in, uint64_t ms) {
        keys.now_ns = ms * kMs;
        return compose(t, in, &keys);
    };
    check(at(key('W'), 1000).pressure[kPressR1] == 255, "at once: the key floors the accelerator, as always");
    keys = {};
    keys.pedals_ms = 1000;
    keys.set_pedals(default_pad_mapping(true), true, 0);
    PadState p = at(key('W'), 5000);
    check((p.buttons & kPs2R1) && p.pressure[kPressR1] > 20 && p.pressure[kPressR1] < 40, "a light touch at once");
    for (uint64_t ms = 5010; ms <= 5500; ms += 10) p = at(key('W'), ms);
    check(p.pressure[kPressR1] > 130 && p.pressure[kPressR1] < 170, "half a second: about half way");
    const int half = p.pressure[kPressR1];
    for (uint64_t ms = 5510; ms <= 5600; ms += 10) p = at({}, ms);
    check((p.buttons & kPs2R1) && p.pressure[kPressR1] < half && p.pressure[kPressR1] > 60, "let go: the foot comes up, not off");
    p = at(key('Q'), 5610);
    check(!(p.buttons & kPs2R1) && (p.buttons & kPs2L1), "the brake: the accelerator is let go at once");
    for (uint64_t ms = 5620; ms <= 7000; ms += 10) p = at(key('Q'), ms);
    check(p.pressure[kPressL1] == 255, "held: to the floor");
    p = at({}, 9000);
    check(p == PadState{}, "after a while away the pedals are at rest");
    // Another button isn't a pedal, and a trigger pulled further goes first.
    check(at(key('Z'), 9010).pressure[kPressCross] == 255, "cross is pressed all the way");
    HostInput both;
    both.right_trigger = 0.9f;
    check(at(both, 9020).pressure[kPressR1] > 220, "a trigger is its own foot");
    KeyTravel most;
    most.pedals_most = 80;
    most.set_pedals(default_pad_mapping(true), true, 0);
    check(compose(t, key('W'), &most).pressure[kPressR1] == 204 && compose(t, key('Z'), &most).pressure[kPressCross] == 255, "a key that never floors the pedal; other buttons as ever");
    // tbg1 takes either shoulder of a side.
    KeyTravel one;
    one.pedals_ms = 1000;
    one.now_ns = 1000 * kMs;
    one.set_pedals(WheelPadMapping{}, false, 0);
    check(compose(table(SettingsGame::tbg1), key('W'), &one).pressure[kPressR1] < 40, "tbg1: R1 is the accelerator too");
}

void test_steering() {
    const ControlTable t = table(SettingsGame::tbg1, "steering_reach = 50\nsteering_gentle = 100\nkey_steering = 400\n");
    HostInput in;
    in.left_x = 0.5f;
    check(compose(t, in).left_x == 255, "half the stick's travel is the whole way");
    in.left_x = 0.25f;
    check(compose(t, in).left_x == 143, "gentler near the middle: an eighth at the half");
    KeyTravel keys;
    keys.steering_ms = 400;
    PadState p;
    for (uint64_t ms = 1000; ms <= 1200; ms += 10) keys.now_ns = ms * kMs, p = compose(t, key('L'), &keys);
    check(p.left_x > 180 && p.left_x < 200, "a key turns the wheel over: half way in half the time");
    for (uint64_t ms = 1210; ms <= 1260; ms += 10) keys.now_ns = ms * kMs, p = compose(t, {}, &keys);
    check(p.left_x > 128 && p.left_x < 170, "let go: on its way back to the middle");
    for (uint64_t ms = 1270; ms <= 1400; ms += 10) keys.now_ns = ms * kMs, p = compose(t, {}, &keys);
    check(p.left_x == 128, "and there");
    check(compose(t, key('J')).left_x == 0, "at once without a time");
}

void test_right_stick() {
    // tbg2's pedals on the right stick, pressed as far as it is pushed; the stick is no longer the game's up and down.
    const ControlTable t = table(SettingsGame::tbg2, "r1 = pad:RStickUp\nl1 = pad:RStickDown, key:Q\nscreenshot = pad:RStickLeft\n");
    HostInput in;
    in.right_y = 0.55f;
    PadState p = compose(t, in);
    check(p.buttons == kPs2R1 && p.pressure[kPressR1] == 128 && p.right_y == 128, "half up: the accelerator half way");
    in.right_y = -1.0f, in.right_x = -0.4f;
    p = compose(t, in);
    check(p.buttons == kPs2L1 && p.pressure[kPressL1] == 255 && !control_pressed(t, in, kCtlScreenshot), "down: the brake; a slip aside takes no picture");
    in.right_x = -0.9f;
    check(control_pressed(t, in, kCtlScreenshot), "pushed aside: a picture");
    const ControlTable plain = table(SettingsGame::tbg2);
    in.right_x = 0.5f, in.right_y = 0;
    check(compose(plain, in).right_x == 191, "bound to nothing it is the DualShock's own");
    // tbg1's third layout has its pedals on the right stick: a trigger bound there presses them part of the way.
    const ControlTable third = table(SettingsGame::tbg1, "trigger_deadzone = 0\nright_stick_down = pad:RT\n");
    HostInput pull;
    pull.right_trigger = 0.5f;
    check(compose(third, pull).right_y == 191, "a trigger on a stick's direction pushes it as far as it is pulled");
}

void test_wheel_layouts() {
    WheelState w;
    w.connected = true, w.accelerator = 0.5f;
    const auto drive = [&w](unsigned layout) { return apply_wheel_to_pad({}, w, pedal_controls(WheelPadMapping{}, layout)); };
    check(drive(0).pressure[kPressR2] == 128 && drive(0).buttons == kPs2R2, "tbg1's standard controls: R2");
    check(drive(1).pressure[kPressCross] == 128 && drive(1).buttons == kPs2Cross, "its second: cross, and not what R2 does there");
    check(drive(2).right_y == 192 && drive(2).buttons == 0, "its third: the right stick down");
    w.accelerator = 0.02f;
    check(drive(0).pressure[kPressR2] == 5, "a pedal's first touch counts");
    w.accelerator = 0, w.brake = 1.0f;
    check(drive(0).pressure[kPressL2] == 255 && drive(1).pressure[kPressSquare] == 255 && drive(2).right_y == 0, "the brake in each");
}

void test_tilt() {
    PadState pad;
    WhileDriving driving;
    const WheelPadMapping pedals;
    const float right = 0.3f;  // (17 degrees)
    steer_by_tilt(pad, right, 30, driving.follow(pedals_pressed(pad, pedals), false, 1000 * kMs));
    check(pad.left_x == 128, "in a menu a tilt does nothing");
    pad.pressure[kPressR2] = 100;
    steer_by_tilt(pad, right, 30, driving.follow(pedals_pressed(pad, pedals), false, 1100 * kMs));
    check(pad.left_x > 185 && pad.left_x < 205, "while driving it steers");
    PadState coasting;
    steer_by_tilt(coasting, -1.0f, 30, driving.follow(false, false, 4000 * kMs));
    check(coasting.left_x == 0, "still, a moment after the pedal is let go; tilted further than the whole way");
    PadState stick;
    stick.left_x = 250;
    steer_by_tilt(stick, right, 30, true);
    check(stick.left_x == 250, "a stick pushed further goes first");
}

void test_jobs() {
    check(tbg1_control_jobs(0)[kCtlCross].drive == std::string("Doors") && tbg1_control_jobs(1)[kCtlCross].drive == std::string("Accelerator") &&
              tbg1_control_jobs(1)[kCtlL2].drive == std::string("Doors") && tbg1_control_jobs(2)[kCtlRightUp].drive == std::string("Brake") &&
              tbg1_control_jobs(0)[kCtlSquare].drive == std::string("Left indicator") && tbg1_control_jobs(1)[kCtlR1].drive == std::string("Right indicator"),
          "tbg1's controls in its three layouts");
    check(touch_caption("Right indicator") == std::string("Indicator") && touch_caption("Doors") == std::string("Doors") && !touch_caption("Another view") && !touch_caption(nullptr),
          "the words on the buttons drawn on a phone's screen");
    std::vector<uint8_t> ram(32u << 20);
    const auto put = [&ram](uint32_t at, uint32_t v) { std::memcpy(ram.data() + at, &v, 4); };
    check(tbg2_control_jobs(ram.data())[kCtlR1].drive == nullptr, "before the game has made its table: nothing is said of R1");
    put(kTbg2OptionsPointer, 0x00300000), put(0x00300000, 2u << 12);
    for (unsigned a = 0; a < 31; ++a) put(kTbg2KeyTable + 2 * 128 + 4 + 4 * a, 0x2a);
    put(kTbg2KeyTable + 2 * 128 + 4 + 4 * 6, 9);           // the accelerator on R1
    put(kTbg2KeyTable + 2 * 128 + 4 + 4 * 21, 0);          // the right indicator on circle
    put(kTbg2KeyTable + 2 * 128 + 4 + 4 * 9, 0x12), put(kTbg2KeyTable + 2 * 128 + 4 + 4 * 16, 0x14);  // the steering, a mirror
    put(kTbg2KeyTable + 2 * 128 + 4 + 4 * 11, 10 | 1u << 16);  // the horn on L2, switched off
    const ControlJobs jobs = tbg2_control_jobs(ram.data());
    check(jobs[kCtlR1].drive == std::string("Accelerator") && jobs[kCtlCircle].drive == std::string("Right indicator") &&
              jobs[kCtlCircle].menu == std::string("OK") && !jobs[kCtlL2].drive && !jobs[kCtlCross].drive &&
              jobs[kCtlLeftLeft].drive == std::string("Steering") && jobs[kCtlRightUp].drive == std::string("Mirror: below the front"),
          "tbg2's controls by the key configuration it has now");
}

void test_batteries() {
    LowBatteries low;
    check(low.controller(0, "Pad", 60, false).empty() && low.controller(0, "Pad", 9, false) == "The battery of Pad is at 9%" &&
              low.controller(0, "Pad", 8, false).empty() && !low.controller(0, "Pad", 4, false).empty() && low.controller(0, "Pad", 3, true).empty() &&
              !low.controller(0, "Pad", 9, false).empty(),
          "a controller's battery: at a tenth, at a twentieth, and again once it was charged");
    check(low.computer(9, false).empty() && low.computer(9, true) == "The computer's battery is at 9%" && low.computer(8, true).empty(), "the computer's");
}

void test_last_log() {
    const std::filesystem::path dir = "hands_test_log";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    const auto run = [&dir](const std::string& text) {
        std::ofstream(dir / "tokyobus.log", std::ios::binary) << text;
        return keep_last_log(dir);
    };
    check(keep_last_log(dir) == RunEnd::well, "no run before");
    check(run("Tokyo Bus Guide QilinRecomp\nsettings\nthe program ends here\n") == RunEnd::well, "a run that ended well");
    check(run("Tokyo Bus Guide QilinRecomp\n" + std::string(100000, 'x') + "\nstopped: the disc is gone\n") == RunEnd::error, "a stop");
    check(std::filesystem::exists(dir / "tokyobus.old.log") && !std::filesystem::exists(dir / "tokyobus.log"), "its log kept beside");
    check(run("Tokyo Bus Guide QilinRecomp\nthe game draws\n") == RunEnd::unexplained, "one cut off");
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    test_triggers();
    test_key_pedals();
    test_steering();
    test_right_stick();
    test_wheel_layouts();
    test_tilt();
    test_jobs();
    test_batteries();
    test_last_log();
    if (failures == 0) std::printf("hands_test: all good\n");
    return failures ? 1 : 0;
}
