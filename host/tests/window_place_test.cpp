// The window's place (qilin/host/window_place.hpp), the names of devices alike
// (device_names.hpp), the sound's cushion (audio_cushion.hpp) and Linux's list of input devices
// (linux_pads.hpp): no window, no sound.
#include "qilin/host/audio_cushion.hpp"
#include "qilin/host/device_names.hpp"
#include "qilin/host/linux_pads.hpp"
#include "qilin/host/window_place.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) ++failures;
}

void placement() {
    using namespace qilin::host;
    int w = 1280, h = 960;
    fit_window(w, h, 1920, 1040);
    check(w == 1280 && h == 960, "a window that fits, if only just, keeps its size");
    fit_window(w, h, 1680, 990);
    check(w == 1188 && h == 891, "one whose title bar wouldn't fit is made smaller, its shape kept");
    w = 1280, h = 720;
    fit_window(w, h, 1920, 1040);
    check(w == 1280 && h == 720, "one that fits stays as it is");
    w = 1280, h = 960;
    fit_window(w, h, 911, 472);
    check(h == 424 && w == 566, "a small laptop's screen");
    w = 1280, h = 960;
    fit_window(w, h, 0, 0);
    check(w == 1280 && h == 960, "a display that doesn't say changes nothing");
    w = 1280, h = 960;
    fit_window(w, h, 200, 100);
    check(w == kLeastWindowWidth && h == kLeastWindowHeight, "never under the least size");

    const std::vector<WindowRect> two{{0, 0, 1920, 1080}, {1920, 0, 1280, 1024}};
    check(window_in_reach({100, 100, 1280, 960}, two), "a window on the first display");
    check(window_in_reach({2000, 50, 1280, 960}, two), "one on the second");
    check(!window_in_reach({2000, 50, 1280, 960}, {two[0]}), "the second unplugged: out of reach");
    check(!window_in_reach({100, 1070, 1280, 960}, two), "its title bar under the screen: out of reach");
    check(!window_in_reach({100, -500, 1280, 960}, two), "its title bar above the screen: out of reach");
    check(window_in_reach({-900, 100, 1280, 960}, two), "partly off the left, enough of it left");
    check(!window_in_reach({-1250, 100, 1280, 960}, two), "nearly all of it off the left");
    check(!window_in_reach({0, 0, 0, 0}, two) && !window_in_reach({0, 0, 640, 480}, {}), "no window, no display");
    check(!window_in_reach({2147483000, 100, 1280, 960}, two), "a nonsense place");
}

void names() {
    using qilin::host::numbered_names;
    const std::vector<std::string> alike{"Headset", "Speakers", "Headset", "Headset (2)", "Headset"};
    const auto out = numbered_names(alike);
    check(out == std::vector<std::string>({"Headset", "Speakers", "Headset (3)", "Headset (2)", "Headset (4)"}) ||
              out == std::vector<std::string>({"Headset", "Speakers", "Headset (3)", "Headset (2)", "Headset (5)"}),
          "names alike are numbered, the first and a real \"(2)\" kept");
    check(out[2] != out[4], "and each is different");
    check(numbered_names({}).empty() && numbered_names({"A", "B"}) == std::vector<std::string>({"A", "B"}), "different names stay");
}

void cushion() {
    using qilin::host::AudioCushion;
    // Three dry moments within ten seconds add 10 ms, four times at most.
    AudioCushion c;
    check(c.ms(0) == 0, "no cushion at first");
    check(!c.dry(1'000, 60) && !c.dry(5'000, 60) && c.ms(5'000) == 0, "two dry moments add nothing");
    check(c.dry(9'000, 60) && c.ms(9'000) == 10, "the third within ten seconds adds 10 ms");
    check(!c.dry(9'100, 60) && !c.dry(9'200, 60) && c.dry(9'300, 60), "counted afresh after each");
    for (uint64_t i = 0; i < 20; ++i) c.dry(9'400 + i, 60);
    check(c.ms(9'500) == AudioCushion::kMostMs, "40 ms at most");
    check(c.ms(69'000) == 40 && c.ms(69'500) == 30 && c.ms(100'000) == 30, "a calm minute takes 10 ms back");
    c.dry(100'000, 60), c.dry(100'100, 60);
    check(c.dry(100'200, 60) && c.ms(100'200) == 40, "too soon: back again");
    check(c.ms(161'000) == 40 && c.ms(220'200) == 30, "and the next wait is longer");
    AudioCushion apart;
    bool grew = false;
    for (uint64_t t = 0; t < 100'000; t += 6'000) grew |= apart.dry(t, 60);
    for (uint64_t t = 200'000; t < 201'000; t += 100) grew |= apart.dry(t, 400);
    check(!grew && apart.ms(201'000) == 0, "dry moments apart, and stalls, add nothing");
}

void pads() {
    const auto found = qilin::host::listed_pads(
        "I: Bus=0003 Vendor=045e Product=028e Version=0114\nN: Name=\"Microsoft X-Box 360 pad\"\nH: Handlers=event7 js0 \n"
        "B: EV=20000b\nB: KEY=7cdb000000000000 0 0 0 0\n\n"
        "I: Bus=0003 Vendor=1b1c Product=1b13 Version=0111\nN: Name=\"A \"gaming\" keyboard\"\nH: Handlers=sysrq kbd event3 js1 \n"
        "B: KEY=1000000000007 ff9f207ac14057ff febeffdfffefffff fffffffffffffffe\n\n"
        "I: Bus=0003 Vendor=046d Product=c52b Version=0111\nN: Name=\"A mouse\"\nH: Handlers=mouse0 event5 \nB: KEY=ffff0000 0 0 0 0\n");
    check(found.size() == 1 && found[0].name == "Microsoft X-Box 360 pad" && found[0].event == "event7", "a pad, not a keyboard that says it is one");
    check(qilin::host::listed_pads("").empty(), "an empty list");
}
}  // namespace

int main() {
    placement();
    names();
    cushion();
    pads();
    std::printf("%s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
