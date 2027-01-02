// The settings file (settings.hpp): what's written reads back the same, a line that can't be read is refused with its
// number (and, loading the file, left at its default with the rest kept), the DualShock 2 is built from the bindings as
// the console reports it, the renderer's settings and the rumble follow the settings, and the pause (pause.hpp) holds a
// thread and lets it go. No game and no window.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <random>
#include <string>
#include <thread>

#include "pause.hpp"
#include "qilin/host/pad.hpp"
#include "settings.hpp"
#include "widescreen.hpp"
#include <array>
#include <cstring>

using namespace tokyobus;
namespace host = qilin::host;

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    std::fprintf(stderr, "settings_test: %s\n", what);
    ++failures;
}

bool refused(const std::string& text, const char* line) {
    Settings s;
    std::string error;
    return !parse_settings(text, s, error) && error.starts_with(line);
}

// Key codes for the test: a name's place in this list, or -1.
constexpr const char* kKeys[] = {"Z", "X", "A", "S", "Q", "W", "1", "2", "C", "V", "Return", "Backspace", "Up", "Down", "Left", "Right",
                                 "I", "K", "J", "L", "Keypad 8", "Keypad 2", "Keypad 4", "Keypad 6", "Left Shift", "M"};
int code_of(const std::string& name) {
    for (int i = 0; i < int(std::size(kKeys)); ++i)
        if (name == kKeys[i]) return i;
    return -1;
}
ControlTable table(const Settings& s) {
    std::vector<std::string> unknown;
    ControlTable t = control_table(s, code_of, unknown);
    check(unknown.empty(), "every default key has a code");
    return t;
}
HostInput keys(std::initializer_list<const char*> held) {
    HostInput in;
    std::vector<int> codes;
    for (const char* h : held) codes.push_back(code_of(h));
    in.key_down = [codes](int code) {
        for (const int c : codes)
            if (c == code) return true;
        return false;
    };
    return in;
}

#include "settings_cross_regressions.inc"

}  // namespace

int main() {
    {
        using qilin::rt::vu::Vu;
        constexpr float near_w = 1.0f, stock_far = 101.0f;
        constexpr float slope = (stock_far + near_w) / (stock_far - near_w);
        constexpr float intercept = -2.0f * stock_far * near_w / (stock_far - near_w);
        auto perspective = [](Vu& vu, int at, float direction) {
            vu.vf[at + 2].f[2] = direction * slope;
            vu.vf[at + 2].f[3] = 1.0f;
            vu.vf[at + 3].f[2] = direction * intercept;
        };
        auto depth = [](const Vu& vu, unsigned at, float eye_w) {
            return vu.vf[at + 2].f[2] + vu.vf[at + 3].f[2] / eye_w;
        };
        Vu first;
        perspective(first, 1, 1.0f);
        Widescreen original("tbg1");
        original.set_draw_distance(16);
        original.after_vu_run(first, 1, 0x0720 / 8);
        check(std::fabs(depth(first, 1, near_w) + 1.0f) < 1e-6f, "the first game's near plane stays at the same depth");
        check(std::fabs(depth(first, 1, 16.0f * stock_far) - 1.0f) < 1e-6f, "the first game clips at 16 times the original far plane");

        Vu second;
        perspective(second, 13, -1.0f);
        for (int i = 0; i < 4; ++i) {
            second.vf[1 + i].f[2] = second.vf[13 + i].f[2] * 50.0f + second.vf[13 + i].f[3] * 60.0f;
            second.vf[1 + i].f[3] = second.vf[13 + i].f[3];
        }
        std::array<uint8_t, 4 * sizeof(second.vf[0])> screen{};
        second.mem = screen.data();
        second.mem_qwords = 4;
        std::memcpy(screen.data(), second.vf + 1, screen.size());
        Widescreen sequel("tbg2");
        sequel.set_draw_distance(8);
        sequel.after_vu_run(second, 1, 0);
        check(std::fabs(depth(second, 13, 8.0f * stock_far) + 1.0f) < 1e-6f, "the sequel extends a reversed depth clip plane");
        check(std::fabs(depth(second, 1, near_w) - 110.0f) < 1e-4f &&
                  std::fabs(depth(second, 1, 8.0f * stock_far) - 10.0f) < 1e-4f,
              "the sequel's screen depth follows both clip planes");
        check(std::memcmp(screen.data(), second.vf + 1, screen.size()) == 0, "the sequel keeps the saved screen matrix in sync");

        // tbg1's boarding view: a perspective view whose viewport centre (vf12.x, loaded at 0x0788) is off the
        // screen's 2048 is a panel, drawn as at 4:3 and placed as 2D; the game loads the viewport and the matrix in
        // either order, and the full-screen view after a panel is widened again.
        {
            Vu v;
            for (int r = 1; r <= 4; ++r) v.vf[r].f[0] = 0.5f * static_cast<float>(r), v.vf[r].f[3] = r == 3 ? 1.0f : 0.0f;
            Widescreen w("tbg1");
            w.set_factor(4.0f / 3.0f);
            v.vf[12].f[0] = 1840.0f;
            w.after_vu_run(v, 1, 0x0788 / 8);
            w.after_vu_run(v, 1, 0x0720 / 8);
            check(v.vf[1].f[0] == 0.5f && v.vf[4].f[0] == 2.0f && w.vu1_flat(), "a panel (viewport first) is not widened, and is 2D");
            v.vf[12].f[0] = 2048.0f;
            w.after_vu_run(v, 1, 0x0788 / 8);
            check(v.vf[1].f[0] == 0.375f && v.vf[4].f[0] == 1.5f && !w.vu1_flat(), "the full-screen view is widened");
            v.vf[12].f[0] = 2128.0f;
            w.after_vu_run(v, 1, 0x0788 / 8);
            check(v.vf[1].f[0] == 0.5f && v.vf[4].f[0] == 2.0f && w.vu1_flat(), "a panel after it (matrix first) is put back");
            for (int r = 1; r <= 4; ++r) v.vf[r].f[0] = 0.25f;
            w.after_vu_run(v, 1, 0x0720 / 8);
            check(v.vf[2].f[0] == 0.25f && w.vu1_flat(), "a new matrix under a panel's viewport stays as made");
        }

        // tbg2's entry 0: the full-screen view (screen x = 320 clip x + 2048 w) narrowed about its centre in both
        // matrices; a view centred elsewhere (the boarding view's panels: 199, 2129) left alone and placed as 2D.
        {
            const auto views = [](Vu& v, float sx, float cx) {
                for (int i = 0; i < 4; ++i) {
                    v.vf[13 + i].f[0] = 0.25f * static_cast<float>(i + 1);
                    v.vf[13 + i].f[3] = v.vf[1 + i].f[3] = i == 2 ? 1.0f : 0.0f;
                    v.vf[1 + i].f[0] = sx * v.vf[13 + i].f[0] + cx * v.vf[13 + i].f[3];
                }
            };
            Widescreen w2("tbg2");
            w2.set_factor(4.0f / 3.0f);
            Vu full;
            views(full, 320.0f, 2048.0f);
            w2.after_vu_run(full, 1, 0);
            bool widened = !w2.vu1_flat();
            for (int i = 0; i < 4; ++i) {
                const float c = 0.1875f * static_cast<float>(i + 1), want = 320.0f * c + (i == 2 ? 2048.0f : 0.0f);
                widened = widened && std::fabs(full.vf[13 + i].f[0] - c) < 1e-6f && std::fabs(full.vf[1 + i].f[0] - want) < 1e-3f;
            }
            check(widened, "tbg2: the full-screen view narrowed about its centre, clip and screen matrices alike");
            Vu panel;
            views(panel, 199.0f, 2129.0f);
            const float before = panel.vf[4].f[0];
            w2.after_vu_run(panel, 1, 0);
            check(panel.vf[4].f[0] == before && panel.vf[16].f[0] == 1.0f && w2.vu1_flat(), "tbg2: a panel left alone, and 2D");
        }

        // A sprite over the whole screen stays full width, whether its right edge is 640 or the last pixel, 639
        // (tbg1's backdrop and Z clear); one that stops short is 2D placed like the HUD.
        check(!original.sprite_keeps_shape(0, 640 * 16, 0) && !original.sprite_keeps_shape(0, 639 * 16, 0) &&
                  !original.sprite_keeps_shape(639 * 16 + 8, 8, 0),
              "a full-screen sprite stays full width, edges given either way");
        check(original.sprite_keeps_shape(0, 600 * 16, 0) && original.sprite_keeps_shape(40 * 16, 640 * 16, 0),
              "a sprite short of either edge keeps its shape");

        Settings parsed, back;
        std::string error;
        check(parse_settings("[display]\ndraw_distance = 16\n", parsed, error) &&
                  parse_settings(settings_text(parsed), back, error) &&
                  render_settings_of(back, 0).draw_distance == 16,
              "the draw distance is saved and supplied to the renderer");
    }
    {
        tokyobus::Settings display;
        display.render_resolution = 3;
        display.anisotropy = 8;
        display.scaling = host::Scaling::stretch;
        display.draw_distance = 8;
        const std::string saved = tokyobus::settings_text(display);
        tokyobus::set_original_display(display, true);
        check(display.render_resolution == 1 && display.anisotropy == 1, "Original uses native resolution and filtering");
        check(display.scaling == host::Scaling::fit, "Original preserves the picture's aspect ratio");
        check(display.draw_distance == 1 && render_settings_of(display, 0).draw_distance == 1,
              "Original draws as far as the console did");
        check(tokyobus::settings_text(display) == saved, "Original does not change the saved picture settings");
        tokyobus::set_original_display(display, false);
        check(display.render_resolution == 3 && display.anisotropy == 8, "leaving Original restores the enhanced settings");
        check(display.scaling == host::Scaling::stretch, "leaving Original restores window fill");
        check(display.draw_distance == 8, "leaving Original restores the draw distance");
    }
    test_cross_game_settings();
    // ---- The file ----
    const Settings d = default_settings();
    const std::string text = settings_text(d);
    Settings back;
    std::string error;
    check(parse_settings(text, back, error), ("the defaults don't read back: " + error).c_str());
    check(settings_text(back) == text, "the defaults read back differently");
    for (unsigned c = 0; c < kControlCount; ++c) check(d.controls[c].empty() == (c >= kCtlMute), "the DualShock's controls have a default, the program's own have none");
    check(parse_settings("", back, error) && settings_text(back) == text, "an empty file is the defaults");

    Settings changed = d;
    changed.fullscreen = true;
    changed.monitor = "DELL U2720Q";
    changed.scaling = host::Scaling::integer;
    changed.smooth = false;
    changed.smaa = true, changed.fsr = true, changed.sharpness = 35, changed.anisotropy = 8, changed.render_resolution = 3;
    changed.texture_packs = false, changed.dump_textures = true, changed.aspect_ratio = "21:9", changed.frame_rate = kFrameRateDisplay;
    changed.game_frame_rate = kGameFrameRate60;
    changed.hud = "stretched", changed.hud_placement = "custom", changed.hud_inset_x = 12, changed.hud_inset_y = 25;
    changed.look = host::Look::crt;
    changed.scanlines = 45, changed.mask = 0;
    changed.vsync = false, changed.low_latency = false, changed.match_refresh = false, changed.variable_refresh = true;
    changed.gpu = "NVIDIA GeForce RTX 4070";
    changed.performance_overlay = true;
    changed.touch = TouchMode::always, changed.touch_size = 120, changed.touch_opacity = 45, changed.touch_left_handed = true;
    changed.stick_deadzone = 10, changed.rumble = false, changed.rumble_strength = 40;
    changed.volume = 35, changed.stereo = false, changed.mute_unfocused = true, changed.sound_device = "Speakers (Realtek(R) Audio)";
    changed.time_zone = -300;
    changed.brightness = 90, changed.contrast = 120, changed.gamma = 150, changed.saturation = 0;
    changed.colour_aid = host::ColourAid::deutan, changed.colour_aid_strength = 70, changed.ease_off = true;
    changed.muted = true, changed.balance = -35, changed.night_mode = true;
    changed.touch_feel = true, changed.phone_rumble = true;
    changed.touch_places[size_t(TouchPart::Gas)] = {-20, 35}, changed.touch_places[size_t(TouchPart::Settings)] = {0, -100};
    changed.controls[kCtlMute] = {{Binding::kKey, 0, "M"}};
    changed.controls[kCtlScreenshot] = {{Binding::kPad, host::kPadRStickLeft, {}}};
    changed.trigger_deadzone = 12, changed.steering_reach = 70, changed.steering_gentle = 40, changed.key_steering = 350, changed.key_pedals = 1200;
    changed.tilt_steering = true, changed.tilt_full = 45;
    changed.controls[kCtlCross] = {{Binding::kMouse, 0, {}}, {Binding::kKey, 0, "Left Shift"}};
    changed.controls[kCtlR3].clear();
    check(parse_settings(settings_text(changed), back, error), ("changed settings don't read back: " + error).c_str());
    check(settings_text(back) == settings_text(changed), "changed settings read back differently");
    check(back.fullscreen && back.monitor == "DELL U2720Q" && back.scaling == host::Scaling::integer && !back.smooth &&
              back.look == host::Look::crt && back.scanlines == 45 && back.mask == 0 && back.smaa && back.fsr && back.sharpness == 35 &&
              back.anisotropy == 8 && back.render_resolution == 3 && !back.texture_packs && back.dump_textures && back.aspect_ratio == "21:9" && back.frame_rate == kFrameRateDisplay &&
              back.game_frame_rate == kGameFrameRate60 && d.game_frame_rate == kGameFrameRateOriginal,
          "the window and the picture");
    check(!back.vsync && !back.low_latency && !back.match_refresh && back.variable_refresh && back.gpu == "NVIDIA GeForce RTX 4070" && back.performance_overlay,
          "vsync, the refresh, the device, the frame times");
    check(back.hud == "stretched" && back.hud_placement == "custom" && back.hud_inset_x == 12 && back.hud_inset_y == 25, "the HUD's place");
    check(back.touch == TouchMode::always && back.touch_size == 120 && back.touch_opacity == 45 && back.touch_left_handed, "the controls on the screen");
    check(back.stick_deadzone == 10 && !back.rumble && back.rumble_strength == 40, "the sticks' dead zone, the rumble");
    check(back.volume == 35 && !back.stereo && back.mute_unfocused && back.sound_device == "Speakers (Realtek(R) Audio)", "the sound");
    check(back.controls[kCtlR3].empty() && back.controls[kCtlCross].size() == 2, "the controls");
    check(back.brightness == 90 && back.contrast == 120 && back.gamma == 150 && back.saturation == 0 && back.colour_aid == host::ColourAid::deutan &&
              back.colour_aid_strength == 70 && back.ease_off && !d.ease_off,
          "the colours, easing off");
    check(back.muted && back.balance == -35 && back.night_mode && !d.muted && d.balance == 0 && !d.night_mode, "the sound's switch, balance and night mode");
    check(back.touch_feel && back.phone_rumble && !d.touch_feel && !d.phone_rumble && back.touch_places == changed.touch_places, "the touch controls' feel and places");
    check(back.controls[kCtlMute] == changed.controls[kCtlMute] && back.controls[kCtlScreenshot] == changed.controls[kCtlScreenshot], "the mute key, the screenshot's");
    check(back.trigger_deadzone == 12 && back.steering_reach == 70 && back.steering_gentle == 40 && back.key_steering == 350 && back.key_pedals == 1200 &&
              back.tilt_steering && back.tilt_full == 45 && !d.tilt_steering && d.key_steering == 0 && d.key_pedals == 0,
          "the steering and the pedals");
    check(refused("[controls]\nkey_pedals = 1\nkey_pedals = 2\n", "line 3:") && refused("[controls]\nsteering_reach = 10\n", "line 2:"), "a pedal's time given twice, a wheel that hardly turns");
    {
        Settings one = default_settings();
        one.controls[kCtlCross] = one.controls[kCtlL2], one.controls[kCtlL2].clear(), one.controls[kCtlSquare] = {{Binding::kKey, 0, "M"}};
        default_control(one, kCtlL2);
        check(one.controls[kCtlL2] == d.controls[kCtlL2] && one.controls[kCtlCross].empty() && one.controls[kCtlSquare].size() == 1,
              "one control back to its default, its keys taken back, the others as they are");
    }
    {
        ControlTable t;
        t.entries[kCtlMute].pad = host::kPadMisc;
        HostInput in;
        check(!control_pressed(t, in, kCtlMute), "mute, not pressed");
        in.buttons = host::kPadMisc;
        check(control_pressed(t, in, kCtlMute) && compose(t, in) == PadState{}, "mute is the program's own: the game sees nothing of it");
    }
    {
        TouchPlaces p{};
        check(parse_touch_places("default", p) && p == TouchPlaces{} && touch_places_text(p) == "default", "touch_places: none moved");
        check(!parse_touch_places("gas 1", p) && !parse_touch_places("horn 1 2", p) && !parse_touch_places("gas 1 2 3", p) && !parse_touch_places("gas 1001 0", p), "touch_places: refused");
        Settings t;
        check(!parse_settings("[sound]\nbalance = 101\n", t, error) && !parse_settings("[display]\ngamma = 20\n", t, error) &&
                  !parse_settings("[display]\ncolour_aid = pink\n", t, error),
              "out of range");
    }
    {
        const host::Picture p = picture_of(d), q = picture_of(back);
        check(p.brightness == 100 && p.contrast == 100 && p.gamma == 100 && p.saturation == 100 && p.colour_aid == host::ColourAid::none, "the game's own colours by default");
        check(q.brightness == 90 && q.gamma == 150 && q.colour_aid == host::ColourAid::deutan && q.colour_aid_strength == 70, "the player's colours reach the display");
        Settings o = back;
        set_original_display(o, true);
        check(picture_of(o).gamma == 100 && picture_of(o).colour_aid == host::ColourAid::deutan, "Original has the game's colours, and keeps the aid");
        set_original_display(o, false);
        check(o.gamma == 150 && settings_text(o) == settings_text(back), "and back");
    }
    {
        Settings s = d;
        set_picture_preset(s, PicturePreset::best);
        check(s.render_resolution == 0 && s.anisotropy == 16 && s.smaa && !s.fsr && s.game_frame_rate == d.game_frame_rate && s.frame_rate == d.frame_rate, "Best, the game's pace kept");
        set_picture_preset(s, PicturePreset::light);
        check(s.render_resolution == 1 && s.anisotropy == 1 && !s.smaa && s.fsr, "Light");
        least_delay(s);
        check(!s.vsync && s.low_latency, "Least delay");
        s.game_frame_rate = kGameFrameRate60, s.frame_rate = kFrameRateDisplay, s.smaa = true;
        const Settings e = eased(s);
        check(!e.smaa && !e.fsr && e.frame_rate == kFrameRateOriginal && e.game_frame_rate == kGameFrameRateOriginal, "eased off");
    }
    {
        FeltRumble r;
        check(r.next(0.5f, 1000) == 0.5f && r.next(0, 1002) == 0.5f && r.next(0, 1039) == 0.5f && r.next(0, 1040) == 0, "a knock is felt for 40 ms");
        check(r.next(0.2f, 2000) == 0.2f && r.next(0.9f, 2005) == 0.9f && r.next(0.2f, 2010) == 0.9f && r.next(0.2f, 2045) == 0.2f && r.next(0, 2046) == 0, "a stronger one at once; a long one ends when the game says");
    }
    check(back.time_zone == -300 && d.time_zone == 540, "the console's clock (Japan's by default)");
    {
        const host::Picture p = picture_of(back);
        check(p.scaling == host::Scaling::integer && !p.smooth && p.look == host::Look::crt && p.scanlines == 0.45f && p.mask == 0.0f &&
                  !p.vsync && !p.match_refresh && p.variable_refresh && p.smaa && p.fsr && p.sharpness == 0.35f && !p.low_latency,
              "the picture as the display takes it");
    }
    {
        Settings t;
        check(parse_settings("[display]\npreset = desktop\nanisotropy = 4\n", t, error) && t.render_resolution == 3 &&
                  t.smaa && t.anisotropy == 4,
              "a preset, and a key after it overriding it");
        check(!parse_settings("[display]\npreset = ultra\n", t, error), "an unknown preset");
    }
    {
        Settings t;
        check(parse_settings("[console]\ntime_zone = +540\n", t, error) && t.time_zone == 540, "a time zone with a plus");
        check(parse_settings("[controls]\ncross = PAD:a , KEY:Space,\n", t, error) && t.controls[kCtlCross].size() == 2 &&
                  t.controls[kCtlCross][0] == Binding{Binding::kPad, host::kPadA, {}} && t.controls[kCtlCross][1].key == "Space",
              "inputs in any case, with spaces and a trailing comma");
        check(parse_settings("[controls]\nstart =\n", t, error) && t.controls[kCtlStart].empty(), "an empty list: unused");
        check(parse_settings("[PERFORMANCE] # a comment\nVsync = FALSE\n", t, error) && !t.vsync, "names and values in any case, comments");
        check(parse_settings("[display]\nrender_resolution = window\n", t, error) && t.render_resolution == 0 &&
                  settings_text(t).find("render_resolution = window") != std::string::npos,
              "the render resolution from the window, read and written");
    }
    check(refused("vsync = true\n", "line 1:"), "a key before any section");
    check(refused("[network]\n", "line 1:"), "a section there isn't");
    check(refused("[performance]\nvsync = yes\n", "line 2:"), "a switch that isn't true or false");
    check(refused("[display]\nvsync = true\n", "line 2:"), "vsync is [performance]'s now, not [display]'s");
    check(refused("[performance]\nframe_rate = 120\n", "line 2:"), "a frame rate there isn't");
    check(refused("[performance]\ngame_frame_rate = 120\n", "line 2:"), "a game frame rate there isn't");
    check(refused("[display]\nrender_resolution = 5\n", "line 2:"), "a render resolution over 4");
    check(refused("[controls]\nrumble_strength = 101\n", "line 2:"), "a rumble over 100%");
    check(refused("[display]\n\nscanlines = 101\n", "line 3:"), "scanlines over 100");
    check(refused("[display]\nscaling = zoom\n", "line 2:"), "a scaling there isn't");
    check(refused("[display]\naspect_ratio = 5:4\n", "line 2:"), "a picture narrower than the game's");
    check(refused("[display]\nhud = corners\n", "line 2:"), "a HUD place there isn't");
    check(refused("[display]\nhud_inset_x = 26\n", "line 2:"), "an inset over 25%");
    {
        // The picture's shape, as a factor of 4:3: 16:9 is 4/3 of it, 21:9 exactly 7/4 (what was 64:27 before), 32:9 8/3; auto, the screen's,
        // never narrower than 4:3.
        Settings w;
        std::string why;
        check(parse_settings("[display]\naspect_ratio = 64:27\n", w, why) && w.aspect_ratio == "21:9", "64:27 read as 21:9");
        check(std::fabs(widescreen_factor(w, 0.0f) - 7.0f / 4.0f) < 1e-6f && std::fabs(render_settings_of(w, 0.0f).aspect - 21.0f / 9.0f) < 1e-6f, "21:9 is exactly 21:9");
        w.aspect_ratio = "16:9";
        check(std::fabs(widescreen_factor(w, 1.0f) - 4.0f / 3.0f) < 1e-6f, "16:9: 4/3 of 4:3");
        w.aspect_ratio = "32:9";
        check(std::fabs(widescreen_factor(w, 1.0f) - 8.0f / 3.0f) < 1e-6f, "32:9: 8/3 of 4:3");
        w.aspect_ratio = "4:3";
        check(widescreen_factor(w, 3.0f) == 1.0f, "4:3 whatever the screen");
        w.aspect_ratio = "auto";
        check(std::fabs(widescreen_factor(w, 16.0f / 9.0f) - 4.0f / 3.0f) < 1e-6f, "auto: the screen's shape");
        check(widescreen_factor(w, 5.0f / 4.0f) == 1.0f && widescreen_factor(w, 0.0f) == 1.0f, "auto on a narrower (or unknown) screen: 4:3");
        // The renderer's settings.
        RenderSettings r = render_settings_of(w, 16.0f / 9.0f);
        check(r.scale == 1 && std::fabs(r.aspect - 16.0f / 9.0f) < 1e-5f && r.hud == HudMode::middle && r.hud_inset_x == 0.0f &&
                  r.hud_inset_y == 0.0f && r.anisotropy == 1 && r.texture_packs && !r.dump_textures,
              "the renderer's settings by default, auto on a 16:9 screen");
        w.hud = "edges", w.hud_placement = "custom", w.hud_inset_x = 10, w.hud_inset_y = 25, w.render_resolution = 0, w.anisotropy = 8;
        w.texture_packs = false, w.dump_textures = true;
        r = render_settings_of(w, 0.0f);
        check(r.scale == 0 && r.widescreen == 1.0f && r.hud == HudMode::edges && std::fabs(r.hud_inset_x - 0.10f) < 1e-6f &&
                  std::fabs(r.hud_inset_y - 0.25f) < 1e-6f && r.anisotropy == 8 && !r.texture_packs && r.dump_textures,
              "custom insets as fractions, the window's resolution, filtering and packs");
        w.hud_placement = "original";
        r = render_settings_of(w, 0.0f);
        check(r.hud_inset_x == 0.0f && r.hud_inset_y == 0.0f, "original placement: no insets");
        w.hud = "stretched";
        check(render_settings_of(w, 0.0f).hud == HudMode::stretched, "a stretched HUD");
    }
    {
        // The rumble: the large motor's speed and the small one's switch, at the strength set, or none.
        Settings r;
        float low = -1, high = -1;
        rumble_strengths(r, true, 255, low, high);
        check(low == 1.0f && high == 1.0f, "both motors all the way");
        rumble_strengths(r, false, 51, low, high);
        check(std::fabs(low - 0.2f) < 1e-6f && high == 0.0f, "the large motor at its speed, the small one off");
        r.rumble_strength = 50;
        rumble_strengths(r, true, 255, low, high);
        check(std::fabs(low - 0.5f) < 1e-6f && std::fabs(high - 0.5f) < 1e-6f, "at half strength");
        r.rumble = false;
        rumble_strengths(r, true, 255, low, high);
        check(low == 0.0f && high == 0.0f, "rumble off: none");
    }
    check(refused("[display]\ninternal_scale = 2\n", "line 2:"), "a key there isn't");
    check(refused("[console]\nlanguage = english\n", "line 2:"), "a PS3 console setting the PS2 hasn't");
    check(refused("[console]\ntime_zone = 900\n", "line 2:"), "a time zone past +14 hours");
    check(refused("[console]\ntime_zone = -12x\n", "line 2:"), "a time zone that isn't a number");
    check(refused("[controls]\n\ncross = key:Escape\n", "line 3:"), "a key the program keeps");
    check(refused("[controls]\ncross = key:F11\n", "line 2:"), "full screen's key");
    check(refused("[controls]\nhome = pad:Guide\n", "line 2:"), "a control the DualShock 2 doesn't have");
    check(refused("[controls]\ncross = pad:Z\n", "line 2:"), "a pad button there isn't");
    check(refused("[controls]\ncross = joystick:1\n", "line 2:"), "a kind of input there isn't");
    check(refused("[controls]\ncross = pad:A\ncross = pad:B\n", "line 3:"), "a control set twice");
    check(refused("[controls]\ncross = pad:A, pad:A\n", "line 2:"), "an input given to one control twice");

    // Saved and loaded through a file (in a folder of the test's own).
    {
        const std::filesystem::path folder = (std::filesystem::temp_directory_path() / "tokyobus_settings_test").concat("-" + std::to_string(std::random_device{}()));
        std::error_code ec;
        std::filesystem::remove_all(folder, ec);
        std::filesystem::create_directories(folder, ec);
        check(!ec, "the test's folder");
        const Settings first = load_settings(folder);  // missing: the defaults, written
        check(settings_text(first) == text && std::filesystem::exists(settings_file(folder)), "a missing file is written with the defaults");
        check(settings_file(folder).filename() == "tokyobus.ini", "the file's name");
        check(save_settings(folder, changed), "saved");
        check(settings_text(load_settings(folder)) == settings_text(changed), "loaded as saved");
        check(!std::filesystem::exists(settings_file(folder).string() + ".tmp"), "no temporary file left");
        // Damaged by a power cut (zeros, or nothing): the settings of the last good start, the damaged file kept aside.
        for (const std::string& left : {std::string(500, '\0'), std::string()}) {
            { std::ofstream(settings_file(folder), std::ios::binary) << left; }
            std::vector<std::string> said;
            check(settings_text(load_settings(folder, &said)) == settings_text(changed) && said.size() == 1, "a damaged file: the last start's settings, said");
            check(std::filesystem::file_size(settings_file(folder).string() + ".damaged", ec) == left.size(), "the damaged file is kept aside");
            check(settings_text(load_settings(folder)) == settings_text(changed), "and the file is whole again");
        }
        {  // Cut short in the middle of a line: likewise. One that somebody wrote by hand, however short, is as it is.
            { std::ofstream(settings_file(folder), std::ios::binary) << settings_text(changed).substr(0, settings_text(changed).find("smaa = ") + 6); }
            std::vector<std::string> said;
            check(settings_text(load_settings(folder, &said)) == settings_text(changed) && said.size() == 1, "a file cut short: the last start's settings, said");
            { std::ofstream(settings_file(folder), std::ios::binary) << "[sound]\nvolume = 12"; }
            said.clear();
            const Settings own = load_settings(folder, &said);
            check(own.volume == 12 && !own.fullscreen && said.empty(), "a short file of the player's own is read as it is");
            check(save_settings(folder, changed) && settings_text(load_settings(folder)) == settings_text(changed), "the changed settings again");
        }
        {   // The picture's settings back to the defaults: nothing else of the player's.
            Settings s = changed;
            s.gpu = "A card", s.monitor = "A display", s.fullscreen = true, s.volume = 7, s.render_resolution = 4, s.fsr = true;
            default_picture(s);
            check(s.render_resolution == 1 && !s.fsr && s.gpu == "A card" && s.monitor == "A display" && s.fullscreen && s.volume == 7 &&
                      s.controls == changed.controls,
                  "the picture's settings go back, the window, the card, the sound and the controls stay");
        }
        std::filesystem::remove_all(folder, ec);
    }

    // ---- The DualShock 2 from the bindings ----
    {
        const ControlTable t = table(d);
        HostInput in = keys({});
        PadState p = compose(t, in);
        check(p == PadState{}, "nothing held: no buttons, no pressure, the sticks in the middle");
        check(p.left_x == 128 && p.left_y == 128 && p.right_x == 128 && p.right_y == 128, "the sticks' middle is 128");
        in.buttons = host::kPadA | host::kPadStart | host::kPadLeft;
        p = compose(t, in);
        check(p.buttons == (kPs2Cross | kPs2Start | kPs2Left), "pad A is cross, Start START, Left the D-pad's left");
        check(p.buttons == 0x4088, "the report's bits: cross 0x4000, start 0x0008, left 0x0080");
        check(p.pressure[kPressCross] == 255 && p.pressure[kPressLeft] == 255 && p.pressure[kPressRight] == 0,
              "a pressure-sensitive button pressed all the way");
        in = keys({"Z", "Q", "Backspace", "Up"});
        p = compose(t, in);
        check(p.buttons == (kPs2Cross | kPs2L1 | kPs2Select | kPs2Up) && p.pressure[kPressL1] == 255 && p.pressure[kPressUp] == 255,
              "keys: Z cross, Q L1, Backspace SELECT, Up the D-pad");
        in = keys({"A", "S", "W", "X", "C", "V", "Down", "Right"});
        p = compose(t, in);
        check(p.buttons == (kPs2Square | kPs2Triangle | kPs2R1 | kPs2Circle | kPs2L3 | kPs2R3 | kPs2Down | kPs2Right) &&
                  p.pressure[kPressSquare] == 255 && p.pressure[kPressTriangle] == 255 && p.pressure[kPressR1] == 255 &&
                  p.pressure[kPressCircle] == 255 && p.pressure[kPressDown] == 255 && p.pressure[kPressRight] == 255,
              "the other buttons, and L3 and R3 with no pressure of their own");
        // The triggers: held past their dead zone, with the rest of their pull as their pressure; the digital bit alone is not it.
        in = keys({});
        in.right_trigger = 0.5f, in.left_trigger = 0.05f;
        p = compose(t, in);
        check(p.buttons == kPs2R2 && p.pressure[kPressR2] == 119 && p.pressure[kPressL2] == 0, "RT half way: R2 near half pressure; LT in its dead zone");
        in.buttons = host::kPadLT;
        in.left_trigger = 0.04f;
        p = compose(t, in);
        check(!(p.buttons & kPs2L2), "the trigger's past-half-way bit doesn't press L2 on its own");
        in = keys({"1"});
        in.left_trigger = 0.25f;
        p = compose(t, in);
        check((p.buttons & kPs2L2) && p.pressure[kPressL2] == 255, "a key on L2 presses it all the way, whatever the trigger");
        // The sticks: the controller's as they are, y down; keys push them all the way.
        in = keys({});
        in.left_x = -1.0f, in.left_y = 1.0f, in.right_x = 0.5f;
        p = compose(t, in);
        check(p.left_x == 0 && p.left_y == 0 && p.right_x == 191 && p.right_y == 128, "the controller's sticks");
        in = keys({"L", "K", "Keypad 4"});
        p = compose(t, in);
        check(p.left_x == 255 && p.left_y == 255 && p.right_x == 0 && p.right_y == 128 && p.buttons == 0, "keys for the sticks, pressing no button");
        // The mouse, when bound; and the changed layout.
        const ControlTable t2 = table(changed);
        in = keys({"Left Shift"});
        check(compose(t2, in).buttons == kPs2Cross, "Left Shift is cross now");
        in = keys({});
        in.buttons = host::kPadClick;
        check(compose(t2, in).buttons == kPs2Cross && compose(t, in).buttons == 0, "the mouse presses cross where it's bound, and nothing by default");
        in.buttons = host::kPadR3;
        check(compose(t2, in).buttons == 0 && compose(t, in).buttons == kPs2R3, "R3 unbound, and by default pad R3");
        // A key the window system doesn't know is reported, by name.
        Settings odd = d;
        odd.controls[kCtlSquare].push_back({Binding::kKey, 0, "Hyper"});
        std::vector<std::string> unknown;
        control_table(odd, code_of, unknown);
        check(unknown.size() == 1 && unknown[0] == "Hyper", "an unknown key's name");
    }

    // ---- Values in quotes, a byte-order mark ----
    {
        Settings t;
        check(parse_settings("\xEF\xBB\xBF[performance]\nvsync = false\n", t, error) && !t.vsync, "a file saved with a byte-order mark");
        check(parse_settings("[sound]\ndevice = Speakers (USB Audio #2)\n", t, error) && t.sound_device == "Speakers (USB Audio",
              "a # outside quotes starts a comment");
        check(parse_settings("[sound]\ndevice = \"Speakers (USB Audio #2)\"   # the second one\n[display]\nmonitor = \"  LG \"\"27\"\" #1 \"\n", t, error) &&
                  t.sound_device == "Speakers (USB Audio #2)" && t.monitor == "  LG \"27\" #1 ",
              "a value in quotes keeps its #, its quotes and its spaces");
        check(refused("[sound]\ndevice = \"Speakers #2\n", "line 2: a value that opens with a quote needs its closing quote"), "a quote left open");
        check(refused("[sound]\ndevice = \"Speakers\" 2\n", "line 2: unexpected text after the closing quote"), "text after a closing quote");
        Settings named = d;
        named.sound_device = "Speakers (Realtek Audio) #2", named.monitor = " DELL #1", named.gpu = "\"Quoted\" GPU";
        check(parse_settings(settings_text(named), t, error) && t.sound_device == named.sound_device && t.monitor == named.monitor && t.gpu == named.gpu,
              "names with a #, a quote or a space at an end read back as they were");
        check(!parse_settings("[display]\nanisotropy = 3\n", t, error) && t.gpu == named.gpu, "a file that doesn't read leaves the settings given untouched");
    }
    // ---- Keys named ',' or '#', the [controls] settings set twice, the MOZA SDK's path, frame_rate = display ----
    {
        // The menu binds a key by SDL's name: the comma key is ",", a UK keyboard's # key "#". Written as such, the list
        // split at the comma and the # began a comment: the control didn't read at the next start.
        Settings keyed = d;
        keyed.controls[kCtlCross] = {{Binding::kKey, 0, ","}, {Binding::kKey, 0, "Keypad #"}, {Binding::kPad, host::kPadA, {}}};
        keyed.controls[kCtlCircle] = {{Binding::kKey, 0, "#"}, {Binding::kKey, 0, "Keypad ,"}};
        Settings t;
        check(parse_settings(settings_text(keyed), t, error) && t.controls[kCtlCross] == keyed.controls[kCtlCross] &&
                  t.controls[kCtlCircle] == keyed.controls[kCtlCircle],
              "keys named ',' or '#' read back as they were bound");
        check(settings_text(keyed).find("\ncross = key:Comma, key:Keypad Hash, pad:A\n") != std::string::npos, "and are spelt out in the file");
        check(parse_settings("[controls]\ncross = key:comma\n", t, error) && t.controls[kCtlCross] == std::vector<Binding>{{Binding::kKey, 0, ","}},
              "a spelt-out key in any case");
        check(binding_label({Binding::kKey, 0, ","}) == ",", "the menu shows the key as SDL names it");
        check(refused("[controls]\nrumble = true\nrumble = false\n", "line 3: 'rumble' is set twice"), "rumble set twice");
        check(refused("[controls]\nstick_deadzone = 10\nstick_deadzone = 20\n", "line 3:"), "stick_deadzone set twice");
        check(refused("[controls]\nrumble_strength = 10\nrumble_strength = 20\n", "line 3:"), "rumble_strength set twice");
        // A path keeps its case (Linux and macOS tell them apart) and a # in it.
        check(parse_settings("[wheel]\nmoza_sdk = /opt/MOZA/libMOZA_SDK.so\n", t, error) && t.wheel.moza_sdk == "/opt/MOZA/libMOZA_SDK.so",
              "moza_sdk keeps its case");
        Settings moza = d;
        moza.wheel.moza_sdk = "C:\\Games #1\\MOZA\\MOZA_SDK.dll";
        check(parse_settings(settings_text(moza), t, error) && t.wheel.moza_sdk == moza.wheel.moza_sdk, "a moza_sdk path with a # reads back");
        check(parse_settings("[wheel]\nangle_source = MOZA\n", t, error) && t.wheel.angle_source == "moza", "the wheel's words still in any case");
        // Each game's pedals: tbg1 R2/L2 on the triggers, tbg2 R1/L1 (the triggers too); the old circle/cross pair as
        // saved becomes the game's, any other choice is kept.
        {
            const Settings one = default_settings();
            check(one.controls[kCtlR2].front() == Binding{Binding::kPad, host::kPadRT, {}} && one.wheel.pad.accelerator == kCtlR2 &&
                      one.wheel.pad.brake == kCtlL2,
                  "tbg1: RT is R2, the wheel's pedals R2 and L2");
            set_settings_game(SettingsGame::tbg2);
            const Settings two = default_settings();
            check(two.controls[kCtlR1].front() == Binding{Binding::kPad, host::kPadRT, {}} &&
                      two.controls[kCtlL1].front() == Binding{Binding::kPad, host::kPadLT, {}} &&
                      two.controls[kCtlR2].front() == Binding{Binding::kPad, host::kPadRB, {}} && two.controls[kCtlR1][1].key == "W" &&
                      two.wheel.pad.accelerator == kCtlR1 && two.wheel.pad.brake == kCtlL1,
                  "tbg2: RT is R1 and LT L1, its pedals; the wheel's pedals R1 and L1");
            check(parse_settings("[wheel]\npad_accelerator = circle\npad_brake = cross\npad_steering_gain = 2\n", t, error) &&
                      t.wheel.pad.accelerator == kCtlR1 && t.wheel.pad.brake == kCtlL1 && t.wheel.pad.steering_gain == 2.0f,
                  "tbg2: the old circle/cross pedals become R1/L1");
            check(parse_settings("[wheel]\npad_accelerator = cross\npad_brake = square\n", t, error) &&
                      t.wheel.pad.accelerator == kCtlCross && t.wheel.pad.brake == kCtlSquare,
                  "another choice of pedals is kept");
            Settings old_shoulders = two;  // tbg2's shoulders as saved before: L1 LB, R1 RB, L2 LT, R2 RT
            old_shoulders.controls[kCtlL1] = {Binding{Binding::kPad, host::kPadLB, {}}, Binding{Binding::kKey, 0, "Q"}};
            old_shoulders.controls[kCtlR1] = {Binding{Binding::kPad, host::kPadRB, {}}, Binding{Binding::kKey, 0, "W"}};
            old_shoulders.controls[kCtlL2] = {Binding{Binding::kPad, host::kPadLT, {}}, Binding{Binding::kKey, 0, "1"}};
            old_shoulders.controls[kCtlR2] = {Binding{Binding::kPad, host::kPadRT, {}}, Binding{Binding::kKey, 0, "2"}};
            check(parse_settings(settings_text(old_shoulders), t, error) && t.controls[kCtlR1] == two.controls[kCtlR1] &&
                      t.controls[kCtlL2] == two.controls[kCtlL2],
                  "tbg2: the old shoulder defaults become the triggers' pedals");
            old_shoulders.controls[kCtlR2] = {Binding{Binding::kPad, host::kPadRT, {}}};
            check(parse_settings(settings_text(old_shoulders), t, error) && t.controls[kCtlR1] == old_shoulders.controls[kCtlR1],
                  "tbg2: shoulders changed by the player are kept");
            set_settings_game(SettingsGame::tbg1);
            check(parse_settings("[wheel]\npad_accelerator = circle\npad_brake = cross\n", t, error) &&
                      t.wheel.pad.accelerator == kCtlR2 && t.wheel.pad.brake == kCtlL2,
                  "tbg1: the old circle/cross pedals become R2/L2");
        }
        // frame_rate = display: the vertical blanks paced by a display near 60 Hz; otherwise the console's own (0).
        check(display_paced_hz(kFrameRateOriginal, 60.0) == 0.0, "original: the console's pace");
        check(display_paced_hz(kFrameRateDisplay, 60.0) == 60.0 && display_paced_hz(kFrameRateDisplay, 59.94) == 59.94,
              "display: a 60 Hz display's pace");
        check(display_paced_hz(kFrameRateDisplay, 120.0) == 60.0 && display_paced_hz(kFrameRateDisplay, 239.76) == 59.94,
              "display: a multiple of 60 Hz paces at its 60");
        check(display_paced_hz(kFrameRateDisplay, 144.0) == 0.0 && display_paced_hz(kFrameRateDisplay, 75.0) == 0.0 &&
                  display_paced_hz(kFrameRateDisplay, 50.0) == 0.0 && display_paced_hz(kFrameRateDisplay, 0.0) == 0.0 &&
                  display_paced_hz(kFrameRateDisplay, std::numeric_limits<double>::quiet_NaN()) == 0.0,
              "display: one not near 60 Hz (or not known) leaves the console's pace");
    }
    // ---- The file in the data folder ----
    {
        // (Named outside the code page, as a Japanese or accented user name makes the data folder's.)
        const std::filesystem::path dir = (std::filesystem::temp_directory_path() / u8"tokyobus_settings_test_設定_Ærø").concat("-" + std::to_string(std::random_device{}()));
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
        const auto file_text = [&](const char* name) {
            std::ifstream in(dir / name, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const Settings s = load_settings(dir);
        check(settings_text(s) == text && std::filesystem::exists(dir / "tokyobus.ini"), "a missing tokyobus.ini is written with the defaults");
        Settings edited = s;
        edited.look = host::Look::crt;
        edited.controls[kCtlCross] = {{Binding::kKey, 0, "Q"}};
        { std::ofstream(dir / "tokyobus.ini.tmp") << "existing file"; }
        const Settings again = save_settings(dir, edited) ? load_settings(dir) : s;
        check(again.look == host::Look::crt && settings_text(again) == settings_text(edited), "saving, then loading, keeps a change");
        check(file_text("tokyobus.ini.tmp") == "existing file", "saving does not reuse an existing temporary file");
        // A folder nothing can be written in (here: "inside" a file): the defaults, and the game goes on.
        { std::ofstream(dir / "not-a-folder") << "x"; }
        std::vector<std::string> unwritable_notes;
        const Settings unwritable = load_settings(dir / "not-a-folder", &unwritable_notes);
        check(settings_text(unwritable) == text, "a folder that can't be written: the defaults, without stopping");
        check(unwritable_notes.size() == 1 && unwritable_notes.front().find("can't be written") != std::string::npos,
              "a settings folder that can't be written reports that changes won't be saved");
        check(!save_settings(dir / "not-a-folder", edited), "and saving there says it failed");
        // A file with mistakes: the game starts, the good lines kept, the bad ones at their defaults.
        const std::string broken = "[display]\nlook = crt\nvsync = maybe\nanisotropy = 3\n[nonsense]\nvolume = 3\n[sound]\nvolume = 40\n"
                                   "[controls]\ncross = key:Q, pad:Nope\ncircle = key:W\nwarp = key:E\n";
        { std::ofstream(dir / "tokyobus.ini", std::ios::binary) << broken; }
        std::vector<std::string> problems;
        const Settings kept = load_settings(dir, &problems);
        check(kept.look == host::Look::crt && kept.vsync == d.vsync && kept.anisotropy == d.anisotropy && kept.volume == 40 &&
                  kept.controls[kCtlCross] == d.controls[kCtlCross] && kept.controls[kCtlCircle] == std::vector<Binding>{{Binding::kKey, 0, "W"}},
              "a file with mistakes keeps every line that reads; the others (and a whole unknown section) are the defaults");
        check(!problems.empty() && problems[0].find("5 lines") != std::string::npos && problems[0].find("tokyobus.ini.bad") != std::string::npos,
              "and the problems are told: five of them");
        check(problems.size() == 5 && problems[1].find("line 3:") != std::string::npos, "the first three by their lines, and that the log has the rest");
        check(file_text("tokyobus.ini.bad") == broken, "the file as it was is kept as tokyobus.ini.bad");
        Settings reread;
        check(parse_settings(file_text("tokyobus.ini"), reread, error) && settings_text(reread) == settings_text(kept), "and tokyobus.ini is written back clean");
        std::vector<std::string> errors;
        const Settings going = parse_settings_keeping_going(broken, errors);
        check(errors.size() == 5 && settings_text(going) == settings_text(kept), "reading on past mistakes gives the same, with each mistake said");
        std::filesystem::remove_all(dir);
    }

    // ---- The pause ----
    static_assert(waits_unfocused(true, false, false, true, false) && waits_unfocused(true, false, false, false, true), "another window in front: paused");
    static_assert(!waits_unfocused(true, false, false, false, false), "not before the first picture");
    static_assert(!waits_unfocused(false, false, false, true, true) && !waits_unfocused(true, true, false, true, true) &&
                  !waits_unfocused(true, false, true, true, true), "nor where it isn't wanted, the window is in front, or the renderer was just made again");
    {
        check(!pause_requested() && !hold_while_paused(HoldPoint::vertical_blank), "no pause: a hold point goes straight on");
        request_pause(true);
        std::atomic<bool> through{false}, waited{false};
        std::thread blank([&] {
            waited = hold_while_paused(HoldPoint::vertical_blank);
            through = true;
        });
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!held_at(HoldPoint::vertical_blank) && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(held_at(HoldPoint::vertical_blank) && frames_held() && !held_at(HoldPoint::sound), "the vertical blank is held, and only it");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        check(!through, "held while the pause lasts");
        request_pause(false);
        blank.join();
        check(through && waited && !frames_held(), "let go when it ends, saying it waited");
    }

    {   // The window as it was left, the pauses, the extra pad buttons; and what a report says of the settings.
        Settings placed = default_settings(), read;
        std::string why;
        check(changed_settings(placed) == "none", "the defaults: nothing changed");
        placed.window_width = 1600, placed.window_height = 900, placed.window_x = -1200, placed.window_y = 40, placed.window_maximized = true;
        placed.pause_unfocused = placed.pause_on_disconnect = true, placed.pause_asleep = false;
        placed.monitor = "My own display", placed.volume = 60, placed.menu_size = 150, placed.menu_language = 3;
        placed.controls[0] = {{Binding::kPad, host::kPadP1, {}}, {Binding::kPad, host::kPadTouchpad, {}}};
        check(parse_settings(settings_text(placed), read, why) && read.window_width == 1600 && read.window_height == 900 && read.window_x == -1200 &&
                  read.window_y == 40 && read.window_maximized && read.pause_unfocused && !read.pause_asleep && read.pause_on_disconnect && read.menu_size == 150 && read.menu_language == 3 &&
                  read.controls[0] == placed.controls[0],
              "the window's place, the pauses and the paddles are read back");
        const std::string differ = changed_settings(placed);
        check(differ.find("volume = 60") != std::string::npos && differ.find("monitor = (set)") != std::string::npos &&
                  differ.find("My own") == std::string::npos && differ.find("window_") == std::string::npos,
              "the changed settings, without the display's name");
        check(!parse_settings("[display]\nmenu_language = klingon\n", read, why), "a language the menu doesn't have");
        check(parse_settings("[display]\nwindow_x = center\nwindow_width = 0\n", read, why) && read.window_x == kWindowCentered &&
                  !parse_settings("[display]\nwindow_width = 20\n", read, why) && !parse_settings("[display]\nwindow_x = 1.5\n", read, why),
              "the window's place is checked");
    }

    if (failures) return 1;
    std::puts("settings_test: all passed");
    return 0;
}
