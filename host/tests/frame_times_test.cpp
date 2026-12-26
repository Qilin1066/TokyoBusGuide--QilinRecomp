// FrameTimes (averages, lows, the rolling window) and the sound queue's steering.
#include "qilin/host/frame_times.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/pause_rest.hpp"

#include <cmath>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

using qilin::host::FrameTimes;

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}
static bool near(double a, double b) { return std::fabs(a - b) < 1e-3; }

int main() {
    FrameTimes t;
    check(t.summary().frames == 0 && t.summary().fps == 0, "empty");
    t.add(std::nan(""));
    t.add(0);
    t.add(-1);
    t.add(std::numeric_limits<double>::denorm_min());
    t.add(std::numeric_limits<double>::infinity());
    t.add(std::numeric_limits<double>::max());
    check(t.size() == 0, "invalid frame times cannot poison the summary");

    // 990 frames at 16 ms and 10 at 50 ms: the 1% low is exactly the 50 ms frames.
    for (int i = 0; i < 990; ++i) t.add(16.0);
    for (int i = 0; i < 10; ++i) t.add(50.0);
    auto s = t.summary();
    check(s.frames == 1000, "count");
    check(near(s.average_ms, (990 * 16.0 + 500.0) / 1000.0), "average");
    check(near(s.low1_fps, 20.0), "1% low");
    check(near(s.low01_fps, 20.0), "0.1% low");
    check(near(s.worst_ms, 50.0), "worst");

    // Histories at both ends of the refresh-rate range cover the same playing time.
    t.clear();
    for (int i = 0; i < 800; ++i) t.add(32.0);
    check(t.summary().frames == 625 && near(t.summary().fps, 31.25), "a slow run expires old samples at twenty seconds");
    t.clear();
    t.add(150.0);
    for (int i = 0; i < 4999; ++i) t.add(4.0);
    check(t.summary().frames == 5000 && near(t.summary().worst_ms, 150.0),
          "a fast run keeps every sample ending in the last twenty seconds");
    t.add(4.0);
    s = t.summary();
    check(s.frames == 5000 && near(s.fps, 250.0) && near(s.low01_fps, 250.0) && near(s.worst_ms, 4.0),
          "the stall expires at the same twenty-second boundary at high refresh");
    check(t.recent(3) == std::vector<float>(3, 4.0f), "recent reads the duration-trimmed ring");

    t.clear();
    for (size_t i = 0; i < FrameTimes::kWindow + 4; ++i) t.add(0.5);
    check(t.summary().frames == FrameTimes::kWindow && near(t.summary().fps, 2000.0),
          "unlimited rendering still has a fixed sample cap");

    // One bad frame in a few: the 0.1% low takes at least one frame.
    t.clear();
    for (int i = 0; i < 9; ++i) t.add(10.0);
    t.add(40.0);
    s = t.summary();
    check(near(s.low01_fps, 25.0) && near(s.low1_fps, 25.0), "small sample lows");

    const auto r = t.recent(3);
    check(r.size() == 3 && r[0] == 10.0f && r[2] == 40.0f, "recent, oldest first");
    check(t.recent(100).size() == 10, "recent clamps");
    std::array<float, 3> graph;
    const auto graph_samples = t.recent(graph);
    check(graph_samples.data() == graph.data() && graph_samples.size() == 3 && graph[0] == 10.0f && graph[2] == 40.0f,
          "the graph fills caller-owned storage, oldest first");
    t.clear();
    check(t.recent(graph).empty(), "an empty timing window leaves the graph empty");

    // The sound queue's steering: on target plays at 1x; over plays faster,
    // under slower; never beyond 0.5%.
    using qilin::host::audio_rate_ratio;
    check(near(audio_rate_ratio(40, 40), 1.0), "sound on target");
    check(audio_rate_ratio(80, 40) > 1.0 && near(audio_rate_ratio(80, 40), 1.004), "sound over target");
    check(audio_rate_ratio(0, 40) < 1.0 && near(audio_rate_ratio(0, 40), 0.996), "sound under target");
    check(near(audio_rate_ratio(1000, 40), 1.005) && near(audio_rate_ratio(-1000, 40), 0.995), "sound speed bounded");
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const volatile double zero_target = 0;
    check(audio_rate_ratio(0, zero_target) == 1 && audio_rate_ratio(nan, 40) == 1 && audio_rate_ratio(80, nan) == 1,
          "invalid queue measurements leave the nominal rate alone");

    // The sound queue itself (frames of left and right; 40 aimed for, 80 the cap).
    {
        using qilin::host::AudioQueue;
        AudioQueue large_callback(40, 80);
        std::vector<int16_t> large_input(120), large_output(120);
        bool large_dry = false;
        large_callback.push(large_input.data(), 40);
        check(large_callback.pull(large_output.data(), 60, large_dry) == 0 && !large_dry, "large callback waits for a full first buffer");
        large_callback.push(large_input.data(), 20);
        check(large_callback.pull(large_output.data(), 60, large_dry) == 60 && !large_dry, "large callback starts without immediately underrunning");
        large_callback.clear();
        large_callback.push(large_input.data(), 40);
        large_output.resize(200);
        check(large_callback.pull(large_output.data(), 100, large_dry) == 40 && large_dry, "a callback over capacity still gets available sound");
        AudioQueue q(40, 80);
        std::vector<int16_t> in(400), out(400);
        for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<int16_t>(i);
        bool dry = false;
        // Nothing plays until the target's worth has gathered.
        check(q.push(in.data(), 30) == 0 && q.pull(out.data(), 10, dry) == 0 && !dry && !q.playing(), "sound waits for its cushion");
        check(q.push(in.data() + 60, 10) == 0 && q.pull(out.data(), 10, dry) == 10 && !dry && q.playing(), "sound starts at the target");
        check(out[0] == 0 && out[1] == 1 && out[19] == 19 && q.size() == 30, "sound comes out oldest first");
        // Steady: 5 in, 5 out, nothing lost and nothing dry.
        size_t dropped = 0, dries = 0;
        for (int i = 0; i < 1000; ++i) {
            dropped += q.push(in.data(), 5);
            q.pull(out.data(), 5, dry);
            dries += dry;
        }
        check(dropped == 0 && dries == 0 && q.size() == 30, "a steady sound queue keeps its length");
        // The device stops for a while (a dropout): the queue passes the cap once and comes back
        // to the target, instead of staying that much longer.
        dropped = 0;
        for (int i = 0; i < 20; ++i) dropped += q.push(in.data(), 5);
        check(dropped == 90 && q.size() == 40, "sound over the cap is dropped to the target");
        // The game stops for a while: the queue runs dry once, plays nothing until the cushion is
        // back, and a burst that catches up is cut to the target.
        size_t got = 0;
        dries = 0;
        for (int i = 0; i < 20; ++i) got += q.pull(out.data(), 5, dry), dries += dry;
        check(dries == 1 && !q.playing() && q.size() == 0, "the sound queue runs dry once");
        check(q.push(in.data(), 20) == 0 && q.pull(out.data(), 5, dry) == 0 && !dry, "after a gap, the cushion first");
        dropped = 0;
        for (int i = 0; i < 20; ++i) dropped += q.push(in.data(), 5);
        check(q.size() <= 80 && dropped > 0 && q.pull(out.data(), 5, dry) == 5, "a catching-up burst is cut to the target");
        (void)got;
    }

    {
        using qilin::host::AudioQueue;
        AudioQueue queue(4, 8);
        int16_t input[32], output[32]{};
        for (size_t i = 0; i < std::size(input); ++i) input[i] = static_cast<int16_t>(i + 1);
        bool dry = false;
        queue.push(input, 6);
        check(queue.pull(output, 4, dry) == 4 && !dry, "the ring advances by a partial pull");
        queue.push(input + 12, 4);
        size_t spans = 0, written = 0;
        const size_t drained = queue.drain(6, dry, [&](const int16_t* data, size_t frames) {
            ++spans;
            std::copy_n(data, frames * 2, output + written);
            written += frames * 2;
        });
        check(drained == 6 && spans == 2 && !dry && std::equal(output, output + 12, input + 8),
              "the SDL-style drain gets both sides of a wrapped ring in order");

        queue.clear();
        queue.push(input, 6);
        queue.pull(output, 4, dry);
        queue.push(input + 12, 3);
        queue.push(input + 18, 3);  // grow a ring that already wraps
        check(queue.pull(output, 8, dry) == 8 && !dry && std::equal(output, output + 16, input + 8),
              "ring growth preserves queued samples across the wrap");

        queue.clear();
        queue.push(input, 8);
        queue.pull(output, 3, dry);
        queue.set_limits(3, 4);
        check(queue.size() == 3 && queue.push(input + 16, 2) == 2,
              "lowering the cap discards stale audio before the next pull");
        check(queue.pull(output, 3, dry) == 3 && !dry && std::equal(output, output + 6, input + 14),
              "dropping stale samples keeps the newest old frame and the submitted frames");
    }

    // When the screen may go off while the game waits (pause_rest.hpp).
    {
        using qilin::host::PauseRest;
        constexpr uint64_t kSecond = 1'000'000'000;
        PauseRest rest;
        check(!rest.may(500 * kSecond, 0, false), "never while the game runs");
        check(!rest.may(600 * kSecond, 0, true) && !rest.may(659 * kSecond, 0, true) && rest.may(660 * kSecond, 0, true), "a minute after the pause began");
        check(!rest.may(661 * kSecond, 661 * kSecond, true) && !rest.may(720 * kSecond, 661 * kSecond, true) && rest.may(721 * kSecond, 661 * kSecond, true),
              "touched: a minute after that");
        check(!rest.may(722 * kSecond, 661 * kSecond, false) && !rest.may(723 * kSecond, 661 * kSecond, true), "a new pause begins a new minute");
    }
    if (failures) return EXIT_FAILURE;
    std::puts("frame_times_test: ok");
    return EXIT_SUCCESS;
}
