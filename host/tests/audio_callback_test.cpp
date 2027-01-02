// Actual SDL callbacks run concurrently with producers; ctest bounds hangs.
#include "qilin/host/audio.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
int main() {
    using qilin::host::AudioOut;
    // The stats from now on, added up: over at least `least_ms`, then until the device has called back (and, with
    // `want_pushes`, the game has pushed), for at most 5 s more. (A fixed wait failed under load: the device's
    // thread can get no time for 100 ms and more, so the callbacks read 0. Nothing is pushed here: the pushes are
    // counted, and pushing with no callback for a second would take the device for lost.) Only time the process
    // ran counts: each look counts for at most 50 ms, so a machine that stops the whole process for seconds (paging
    // it out under memory pressure: every thread, the device's too, gets nothing) can't use up the wait in one
    // sleep and end it with nothing seen. ctest's TIMEOUT still bounds a real hang.
    const auto stats_after = [](AudioOut& out, unsigned least_ms, bool want_pushes = false) {
        AudioOut::Stats total{};
        double queued_ms = 0;
        const uint64_t least = uint64_t(least_ms) * 1'000'000, most = least + 5'000'000'000;
        uint64_t ran = 0, last = SDL_GetTicksNS();
        while (ran < least || ((total.callbacks == 0 || (want_pushes && total.pushes == 0)) && ran < most)) {
            SDL_Delay(10);
            const uint64_t now = SDL_GetTicksNS();
            ran += std::min<uint64_t>(now - last, 50'000'000);
            last = now;
            const auto s = out.take_stats();
            queued_ms += s.average_ms * s.pushes;
            total.max_ms = s.max_ms > total.max_ms ? s.max_ms : total.max_ms;
            total.ratio = s.ratio;
            total.dropped_ms += s.dropped_ms;
            total.pushes += s.pushes, total.empty += s.empty, total.dropped += s.dropped, total.callbacks += s.callbacks;
            total.open_failures += s.open_failures, total.recoveries += s.recoveries, total.outage_ms += s.outage_ms;
        }
        total.average_ms = total.pushes ? queued_ms / total.pushes : 0;
        return total;
    };
    // A missing backend must not terminate the game. Real SDL initialisation
    // fails, samples are dropped, then the same object recovers on a retry.
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "qilin-invalid-audio-driver", SDL_HINT_OVERRIDE);
    {
        AudioOut out;
        std::vector<int16_t> silence(4096 * 2, 0);
        out.set_volume(25, true);  // retained during the outage
        out.push(silence.data(), 1600, 32000);
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
        SDL_Delay(1100);
        out.push(silence.data(), 4096, 32000);
        const auto stats = stats_after(out, 100);
        if (stats.open_failures == 0 || stats.recoveries != 1 || stats.outage_ms < 49 || stats.callbacks == 0) {
            std::printf("FAIL outage failures=%u recoveries=%u lost_ms=%.1f callbacks=%u\n",
                        stats.open_failures, stats.recoveries, stats.outage_ms, stats.callbacks);
            return 1;
        }
    }
    if (SDL_WasInit(SDL_INIT_AUDIO)) { std::puts("FAIL leaked audio subsystem after recovery"); return 1; }
    // Do not release another owner's reference when this AudioOut closes.
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return 1;
    { AudioOut out; }
    if (!SDL_WasInit(SDL_INIT_AUDIO)) { std::puts("FAIL lost another owner's audio subsystem"); return 1; }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    for (int cycle = 0; cycle < 3; ++cycle) {
        AudioOut out;
        std::vector<int16_t> samples(8192 * 2, 1000);
        std::thread producer([&] {
            for (int i = 0; i < 300; ++i) {
                const unsigned rate = i % 2 ? 48000u : 32000u;
                out.push(samples.data(), 4096, rate);
                SDL_Delay(1);
            }
        });
        std::thread second([&] { for (int i = 0; i < 100; ++i) { out.push(samples.data(), 160, 32000); SDL_Delay(2); } });
        for (unsigned i = 0; i < 200; ++i) { out.set_volume(i % 101, i % 3 == 0); SDL_Delay(1); }
        producer.join(); second.join();
        out.push(samples.data(), 8192, 32000);
        const auto stats = stats_after(out, 60);
        if (stats.callbacks == 0 || stats.dropped == 0 || stats.pushes != 401 || stats.ratio < .995 || stats.ratio > 1.005) {
            std::printf("FAIL callbacks=%u drops=%u pushes=%u ratio=%f\n", stats.callbacks, stats.dropped, stats.pushes, stats.ratio);
            return 1;
        }
        out.push(nullptr, 0, 0);
    }
    {
        // A device that stops asking for sound (unplugged) is left for the default, while the game pushes on.
        AudioOut out;
        std::vector<int16_t> samples(160 * 2, 1000);
        std::atomic<bool> stop{false};
        std::string note;
        std::atomic<bool> early{false}, replaced{false}, gave_up{false};
        // keep_playing is the pushing thread's, as in the game.
        std::thread producer([&] {
            for (int i = 0; i < 240 && note.empty(); ++i) {  // 1.2 s of a live device
                out.push(samples.data(), 160, 32000);
                note = out.keep_playing();
                SDL_Delay(5);
            }
            early.store(!note.empty());
            if (early.load()) return;
            out.stop_device_for_test();
            for (int i = 0; i < 800 && note.empty(); ++i) {
                out.push(samples.data(), 160, 32000);
                note = out.keep_playing();
                SDL_Delay(5);
            }
            const bool playing_again = note.find("playing again") != std::string::npos;
            out.take_stats();  // (before it is said: the replacement's stats from here)
            replaced.store(playing_again);
            gave_up.store(!playing_again);
            while (!stop.load()) {
                out.push(samples.data(), 160, 32000);
                SDL_Delay(5);
            }
        });
        // Until the producer has its answer (its own loops count pushes, not time: a stalled machine slows
        // them, it doesn't cut them short), and the new device's calls and pushes after it.
        while (!early.load() && !replaced.load() && !gave_up.load()) SDL_Delay(10);
        const auto stats = replaced.load() ? stats_after(out, 300, true) : AudioOut::Stats{};
        stop.store(true);
        producer.join();
        if (early.load()) {
            std::printf("FAIL a playing device was taken for lost: %s%c", note.c_str(), 10);
            return 1;
        }
        if (!replaced.load()) {
            std::printf("FAIL a silent device wasn't replaced (%s)%c", note.c_str(), 10);
            return 1;
        }
        if (stats.callbacks == 0 || stats.pushes == 0) {
            std::printf("FAIL the new device doesn't play: callbacks=%u pushes=%u%c", stats.callbacks, stats.pushes, 10);
            return 1;
        }
    }
    {
        // SDL opens a new default device with the old one held, for as long as that takes (a Bluetooth headset): the thread
        // that feeds the sound mustn't wait for it, nor take the output for lost. (Here a second stream on the same device
        // whose mix takes 1.8 s: SDL holds the device meanwhile.)
        AudioOut out;
        const std::vector<int16_t> silence(160 * 2, 0);
        std::string lost;
        const auto play_for = [&](Uint64 ms) {  // the longest turn
            Uint64 longest = 0;
            for (const Uint64 end = SDL_GetTicks() + ms; SDL_GetTicks() < end; SDL_DelayPrecise(5'000'000)) {
                const Uint64 from = SDL_GetTicks();
                out.push(silence.data(), 160, 32000);
                if (const std::string note = out.keep_playing(); !note.empty()) lost = note;
                longest = std::max(longest, SDL_GetTicks() - from);
            }
            return longest;
        };
        play_for(400);
        static std::atomic<bool> held{false};
        SDL_AudioStream* other = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr, nullptr, nullptr);
        const bool set = other && SDL_SetAudioPostmixCallback(SDL_GetAudioStreamDevice(other), [](void*, const SDL_AudioSpec*, float*, int) {
            if (!held.exchange(true)) SDL_Delay(1800);
        }, nullptr) && SDL_ResumeAudioStreamDevice(other);
        const Uint64 longest = play_for(2100);
        SDL_DestroyAudioStream(other);
        if (!set || !held.load() || longest > 700 || !lost.empty()) {
            std::printf("FAIL a device held for 1.8 s: %sheld, the longest turn %d ms, \"%s\"\n", held.load() ? "" : "not ", static_cast<int>(longest),
                        lost.c_str());
            return 1;
        }
        std::printf("a device held for 1.8 s: the longest turn %d ms\n", static_cast<int>(longest));
    }
    {
        // Why the queue ran dry: the sound late, the game standing still, or nothing to come.
        AudioOut out;
        const std::vector<int16_t> sound(960 * 2, 1000);
        AudioOut::Stats sum{};
        uint32_t called = 0;  // the device's requests in the gap
        const auto gap = [&](unsigned ms, bool rest) {
            called = 0;
            for (const Uint64 end = SDL_GetTicks() + 300; SDL_GetTicks() < end; SDL_Delay(5)) out.push(sound.data(), 960, 48000);  // (more than is played: a turn can take 15 ms)
            (void)out.take_stats();
            if (rest) out.rest();
            SDL_Delay(ms);
            // (The queue runs dry as the device plays it, not as time goes by: on a busy computer its thread can get no
            // time for a second. 30 requests are more than is queued.)
            for (const Uint64 end = SDL_GetTicks() + 10'000; (called += out.take_stats().callbacks) < 30 && SDL_GetTicks() < end;) SDL_Delay(10);
            out.push(sound.data(), 480, 48000);
            sum = out.take_stats();
        };
        gap(900, false);
        if (sum.stalls != 1 || sum.empty != 0 || sum.stall_ms < 890) {
            std::printf("FAIL a game that stood still: stalls=%u (%.0f ms) empty=%u, %u requests of the device\n", sum.stalls, sum.stall_ms, sum.empty, called);
            return 1;
        }
        gap(900, true);
        if (sum.stalls != 0 || sum.empty != 0) {
            std::printf("FAIL a pause is counted: stalls=%u empty=%u\n", sum.stalls, sum.empty);
            return 1;
        }
        // Another device while it plays; one that isn't there; and back.
        const auto devices = AudioOut::playback_devices();
        out.choose_device("A device that isn't there");
        if (!out.playing() || !out.device().empty()) { std::puts("FAIL a device that isn't there stops the sound"); return 1; }
        if (!devices.empty()) {
            out.choose_device(devices.front());
            if (!out.playing() || out.device() != devices.front()) { std::puts("FAIL the named device isn't taken while it plays"); return 1; }
            out.choose_device("");
            if (!out.playing() || !out.device().empty()) { std::puts("FAIL back to the default device"); return 1; }
        }
    }
    std::puts("outage recovery, subsystem ownership, concurrent callbacks, formats, volume, shutdown and a device that stops: passed");
    return 0;
}
