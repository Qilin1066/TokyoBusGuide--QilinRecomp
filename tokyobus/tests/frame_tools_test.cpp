// TOKYOBUS_PRESS's events by picture, the old timed presses and TOKYOBUS_SHOT_AT's list (frame_tools.hpp).
#include "frame_tools.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>
#include <vector>

namespace {
int failures = 0;
void check(bool value, const char* message) {
    if (value) return;
    std::fprintf(stderr, "FAIL %s\n", message);
    ++failures;
}
bool near(float a, float b) { return std::fabs(a - b) < 1e-6f; }
}  // namespace

int main() {
    using namespace tokyobus;
    using namespace tokyobus::frame_tools;
    uint64_t unsigned_value = 77;
    int64_t signed_value = -77;
    check(!number("1suffix", unsigned_value) && unsigned_value == 77 &&
          !signed_number("-1suffix", signed_value) && signed_value == -77 &&
          signed_number("-1", signed_value) && signed_value == -1,
          "failed decimal parses keep the caller's value");
    double parsed_time = -1;
    check(seconds("30", parsed_time) && parsed_time == 30 && seconds("2.5", parsed_time) && parsed_time == 2.5 && seconds(".5", parsed_time) && parsed_time == 0.5,
          "seconds: whole and decimal times");
    check(!seconds("", parsed_time) && !seconds(".", parsed_time) && !seconds("1.2.3", parsed_time) && !seconds("-1", parsed_time) &&
              !seconds(" 5", parsed_time) && !seconds("5s", parsed_time) && !seconds("1e3", parsed_time) && !seconds("inf", parsed_time) &&
              !seconds("0x10", parsed_time) && parsed_time == 0.5,
          "seconds: anything but digits and one point is refused, the value kept");
    for (uint64_t flip = 0; flip < 10000; ++flip) {
        check(picture_ticks(flip, 0) == flip, "each flip maps to its own integer tick");
    }
    check(picture_ticks(123, 0.1) == 129 && picture_ticks(UINT64_MAX - 1, 0.1) == UINT64_MAX &&
          picture_ticks(20, std::numeric_limits<double>::quiet_NaN()) == 20,
          "idle time adds whole ticks without overflow");
    InputScript script;
    check(script.load("cross@10,circle@15+2,r2@14,l2=85@16+2,lx=220@15-76/20,ly=4@15,start@20").empty(),
          "buttons, pressures and sticks accepted");
    check(!script.drives_wheel(), "no wheel event: the wheel isn't touched");
    const auto pad_at = [&](uint64_t picture) {
        PadState pad;
        script.apply(picture, pad);
        return pad;
    };
    check(pad_at(9).buttons == 0 && pad_at(10).buttons == kPs2Cross, "a press starts at its picture");
    check((pad_at(19).buttons & kPs2Cross) && !(pad_at(20).buttons & kPs2Cross), "a press lasts ten pictures");
    check(pad_at(15).buttons == (kPs2Cross | kPs2Circle | kPs2R2) && pad_at(17).buttons == (kPs2Cross | kPs2R2 | kPs2L2),
          "held buttons combine and end");
    check(pad_at(10).pressure[kPressCross] == 255 && pad_at(14).pressure[kPressR2] == 255, "a bare pressure button is pressed all the way");
    check(pad_at(16).pressure[kPressL2] == 85 && (pad_at(16).buttons & kPs2L2) && pad_at(18).pressure[kPressL2] == 0,
          "a pressure part way, and pressed");
    check(pad_at(15).left_x == 220 && pad_at(15).left_y == 4 && pad_at(25).left_x == 128 && pad_at(25).left_y == 128,
          "the sticks' axes apart, back to the middle");
    check(pad_at(34).left_x == 128 && pad_at(35).left_x == 220 && pad_at(84).left_x == 220 && pad_at(85).left_x == 128,
          "repeats start no later than <last>, the last one held to its end");
    PadState live;
    live.buttons = kPs2Triangle, live.left_x = 30, live.pressure[kPressTriangle] = 200;
    script.apply(16, live);
    check(live.buttons == (kPs2Triangle | kPs2Cross | kPs2Circle | kPs2R2 | kPs2L2) && live.left_x == 220 &&
              live.pressure[kPressTriangle] == 200,
          "added to the player's buttons, active values over theirs");
    script.apply(1000, live);
    check(live.left_x == 220, "an inactive script leaves the player's values");
    check(script.load("l1=40@0,l1=0@0+1").empty() && pad_at(0).pressure[kPressL1] == 0 &&
          !(pad_at(0).buttons & kPs2L1) && (pad_at(1).buttons & kPs2L1),
          "zero pressure releases an earlier scripted press for the duration of the override");
    PadState held;
    held.buttons = kPs2L1;
    script.apply(0, held);
    check(held.buttons & kPs2L1, "a scripted release preserves the live digital input");

    // The wheel.
    check(script.load("steer=-50@10+5,accel@12,brake=30@20,wheel-cross@30,wheel-extra2@40,cross@40").empty() && script.drives_wheel(),
          "wheel events accepted");
    const auto wheel_at = [&](uint64_t picture) {
        WheelState w;
        script.apply(picture, w);
        return w;
    };
    check(wheel_at(0).connected && wheel_at(0) == WheelState{true, 0, 0, 0, 0, 0}, "a scripted wheel is connected from the start, centred");
    check(near(wheel_at(10).steering, -0.5f) && near(wheel_at(15).steering, 0.0f), "steering by percent of lock");
    check(near(wheel_at(12).accelerator, 1.0f) && near(wheel_at(20).brake, 0.3f), "pedals floored or part way");
    check(wheel_at(30).buttons == kPs2Cross && wheel_at(40).extra == 2 && wheel_at(40).buttons == 0, "the wheel's buttons apart from the pad's");
    check(pad_at(40).buttons == kPs2Cross, "the pad's still the pad's");

    constexpr std::string_view invalid[] = {"q@1",          "cross",        "cross@",        "cross@-1",     "cross@+1",
                                            "cross@1oops",  "cross@1+0",    "cross@1+",      "cross@40-20/20", "cross@1-20/19",
                                            "cross@1-20/",  "cross@18446744073709551616", "cross@1,", ",cross@1", "lx@1",
                                            "lx=256@1",     "l2=@1",        "start=100@1",   "l3=5@1",       "steer@1",
                                            "steer=101@1",  "steer=+5@1",   "accel=101@1",   "brake=-1@1",   "wheel-extra1=1@1",
                                            "wheel-x@1",    "wheel-cross=3@1", "1:cross@1"};
    check(script.load("cross@7").empty(), "a valid script");
    for (const auto value : invalid) check(!script.load(value).empty(), "invalid input refused");
    check(pad_at(7).buttons == kPs2Cross && !script.drives_wheel(), "a refused script leaves the one before");
    check(script.load("cross@0-18446744073709551615/20,circle@18446744073709551614+10").empty() &&
              pad_at(UINT64_MAX).buttons == kPs2Circle,
          "long repeats and holds at the counter's end don't overflow");
    check(script.load("cross@100-200/40+5").empty() && pad_at(99).buttons == 0 && pad_at(104).buttons == kPs2Cross &&
              pad_at(105).buttons == 0 && pad_at(180).buttons == kPs2Cross && pad_at(185).buttons == 0 && pad_at(220).buttons == 0,
          "repeats with a hold");
    check(script.load("").empty() && script.empty(), "an empty text clears the script");

    // The old timed presses.
    std::vector<TimedPress> timed;
    check(parse_timed_presses("1-2:4000,3.5-10:8/1", timed).empty() && timed.size() == 2, "timed presses read");
    PadState p;
    apply_timed_presses(timed, 1.5, p);
    check(p.buttons == kPs2Cross && p.pressure[kPressCross] == 255, "held between two times, all the way");
    p = {};
    apply_timed_presses(timed, 4.8, p);
    check(p.buttons == 0, "a period's press is a quarter second");
    p = {};
    apply_timed_presses(timed, 5.6, p);
    check(p.buttons == kPs2Start, "pressed at the start of each period");
    check(!parse_timed_presses("1-2", timed).empty() && !parse_timed_presses("1-2:8/0.1", timed).empty() &&
              !parse_timed_presses("1-2:8x", timed).empty() && timed.size() == 2,
          "bad timed presses refused, the list kept");
    for (const auto bad : {"nan-2:8", "1-inf:8", "1-2:8/nan", "1-2:8/inf", "2-1:8", "1-2: -0", "1-2:ffffffffffffffffffffffff", "1-2:8,"})
        check(!parse_timed_presses(bad, timed).empty() && timed.size() == 2, "invalid legacy timing or buttons leave the script intact");
    const std::string_view embedded_null("1-2:8\0,3-4:4", 12);
    check(!parse_timed_presses(embedded_null, timed).empty() && timed.size() == 2, "a null byte cannot cut the script short");

    p = {};
    apply_timed_presses(timed, std::numeric_limits<double>::quiet_NaN(), p);
    check(p.buttons == 0, "an invalid clock sample does not activate timed presses");

    // The pictures to save.
    std::vector<uint64_t> pictures;
    check(parse_pictures("600,120,600,2400", pictures) && pictures == std::vector<uint64_t>{120, 600, 2400}, "pictures sorted, once each");
    check(!parse_pictures("", pictures) && !parse_pictures("1,,2", pictures) && !parse_pictures("1,x", pictures) &&
              pictures.size() == 3,
          "bad lists refused");
    ShotSchedule shots;
    check(!shots.due(0, 3, 0) && !shots.due(0, 3, 4) && shots.due(0, 4, 4) == 4 &&
          shots.due(0, 5, 4) == 4, "a periodic shot stays due until it is saved");
    shots.saved(4);
    check(!shots.due(0, 5, 4), "a saved periodic shot is not scheduled again");
    check(shots.set_exact("8,0") && shots.pending() && shots.due(0, 0, 0) == 0,
          "explicit frame zero is scheduled ahead of later requests");
    shots.saved(8);
    check(shots.pending() && shots.due(9, 9, 4) == 0, "an unrelated output cannot claim an exact request");
    shots.saved(0);
    check(shots.pending() && !shots.due(7, 7, 4) && shots.due(9, 9, 4) == 8,
          "a missed readback retries the same request on the next available picture");
    shots.saved(8);
    check(!shots.pending() && !shots.due(10, 10, 4), "the last saved request permits the run to end");
    const uint8_t rgba[] = {1, 2, 3, 255, 4, 5, 6, 0};
    const auto bmp = encode_bmp(rgba, 1, 2);
    const std::string_view body("\x06\x05\x04\x00\x03\x02\x01\x00", 8);
    check(bmp.size() == 62 && bmp.starts_with("BM") && bmp[2] == 62 && bmp[10] == 54 && bmp[28] == 24 &&
              std::string_view(bmp).substr(54) == body,
          "BMP rows are bottom-up with BGR pixels and padding");
    check(encode_bmp(rgba, 2, 2).empty() && encode_bmp({}, 0, 0).empty(), "BMP rejects an unexpected pixel count");
    const auto wav = wav_header(3);
    check(wav && (*wav)[0] == 'R' && (*wav)[4] == 48 && (*wav)[24] == 0x80 && (*wav)[25] == 0xBB && (*wav)[40] == 12,
          "WAV header describes the captured 48 kHz PCM frames");
    check(wav_header(kMaxWavFrames).has_value() && !wav_header(uint64_t(kMaxWavFrames) + 1), "WAV rejects sizes that exceed RIFF limits");
    {
        using Say = StillWatch::Say;
        StillWatch watch;
        int still = 0, again = 0;
        const auto run = [&](double from, double to, uint64_t drawn, bool paused) {
            for (double t = from; t < to; t += 0.5) {
                const Say s = watch.look(t, drawn, paused);
                still += s == Say::still, again += s == Say::again;
            }
        };
        run(0, 40, 0, false);
        check(still == 0, "before the first picture nothing is said");
        run(40, 50, 1, false), run(50, 90, 1, true), run(90, 104, 1, false);
        check(still == 0, "a pause isn't a standstill, nor are 14 seconds after it");
        run(104, 200, 1, false);
        check(still == 1 && again == 0, "a standstill is said once");
        run(200, 201, 2, false);
        check(still == 1 && again == 1, "and that it goes on");
        run(5000, 5010, 2, false);
        check(still == 1, "nor is a computer's sleep one");
    }
    {
        Hitches h;
        uint64_t drawn = 1;
        double t = 0;
        const auto play = [&](double seconds) {
            std::string said;
            for (const double end = t + seconds; t < end; t += 1.0 / 60) said += h.look(t, ++drawn, false, {});
            return said;
        };
        const auto stop = [&](double seconds, bool paused, Hitches::Spent spent) {
            for (const double end = t + seconds; t < end; t += 1.0 / 60) h.look(t, drawn, paused, {});
            return h.look(t, ++drawn, false, spent);
        };
        check(play(3).empty() && h.summary().empty(), "steady play has no stops");
        const std::string shaders = stop(0.3, false, {200, 5, 0});
        check(shaders.find("still for 3") != shaders.npos && shaders.ends_with("shaders being made"), shaders.c_str());
        check(play(0.5).empty() && stop(0.2, false, {}).empty(), "a second stop right after is a slow screen's");
        play(3);
        check(stop(5, false, {}).empty(), "a load isn't a stop");
        play(3);
        check(stop(0.4, true, {}).empty(), "nor is a pause");
        play(3);
        check(stop(0.2, false, {0, 150, 0}).ends_with("the disc image"), "the disc image's");
        play(3);
        check(stop(0.2, false, {}).find("the game itself") != std::string::npos, "nobody's");
        check(h.summary().find("play 3 times") != std::string::npos && h.summary().find("1 by shaders, 1 by the disc image, 0 by") != std::string::npos, h.summary().c_str());
    }
    check(frame_limit(0, 0, 60, 0, 0, 0) == FrameLimit::none &&
          frame_limit(58, 1, 60, .9, 0, 4) == FrameLimit::none, "invalid samples and an on-time display have no diagnosis");
    check(frame_limit(40, 1, 60, .3, .02, 4) == FrameLimit::graphics, "the GPU wait explains a missed target");
    check(frame_limit(40, 1, 60, .05, .02, 4) == FrameLimit::processor, "CPU pressure requires missed VBlanks and little idle time");
    check(frame_limit(30, 1, 60, .05, .02, 0) == FrameLimit::none &&
          frame_limit(30, 1, 60, .05, .4, 4) == FrameLimit::none, "a slower game or an idle guest does not blame the CPU");
    if (failures) return 1;
    std::printf("frame tools: ok\n");
    return 0;
}
