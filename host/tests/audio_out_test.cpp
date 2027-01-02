// The sound output when there is nothing to play on, and when what it plays on
// stops: the program goes on, says so once, and plays again when it can.
// SDL's "dummy" driver stands for the sound card (it takes sound in real time
// and plays it to nowhere), so no sound card is needed and nothing is heard.
#include <SDL3/SDL.h>

#include <cstdio>
#include <string>
#include <vector>

#include "qilin/host/audio.hpp"

namespace {
int g_failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
bool said(const std::vector<std::string>& notes, const char* text) {
    for (const std::string& note : notes)
        if (note.find(text) != std::string::npos) return true;
    return false;
}
// The paced stats since the last read, once the device has asked for samples: SDL's dummy driver asks from its own
// thread, which a computer busy with builds can keep from a core for far longer than a fixed wait. Waits at least
// `at_least_ms`, then until a pull, for up to 30 s (a bound on a hang, not a measure).
qilin::host::AudioOut::PacedStats paced_stats_after(qilin::host::AudioOut& out, Uint32 at_least_ms) {
    SDL_Delay(at_least_ms);
    qilin::host::AudioOut::PacedStats sum = out.take_paced_stats();
    for (const Uint64 until = SDL_GetTicks() + 30'000; sum.pulls == 0 && SDL_GetTicks() < until;) {
        SDL_Delay(5);
        const auto more = out.take_paced_stats();
        sum.pulls += more.pulls, sum.underruns += more.underruns, sum.short_frames += more.short_frames;
    }
    return sum;
}
}  // namespace

int main() {
    using qilin::host::AudioOut;
    constexpr size_t kBlock = 256, kPrime = 1024;
    const std::vector<int16_t> block(kBlock * 2, 1000);
    // No sound system at all (a driver SDL doesn't have): silent, said once, and nothing stops.
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "no-such-driver", SDL_HINT_OVERRIDE);
    {
        AudioOut out(48000);
        check(!out.playing(), "no sound system: the output is made all the same, silent");
        check(said(out.take_notes(), "goes on without sound"), "and says so");
        for (int i = 0; i < 20; ++i) out.put(block.data(), kBlock, i == 0 ? kPrime : 0);
        const double paced_outage = out.take_stats().outage_ms;
        check(paced_outage > 106.0 && paced_outage < 107.0,
              "discarded producer-paced blocks count toward outage time");
        check(out.take_stats().outage_ms == 0, "reading outage time resets the interval");
        out.set_volume(50);
        out.fade_out();
        check(out.queued_frames() == 0 && !out.playing() && out.take_notes().empty(), "sound put to it is let go, without another word");
        // Retry when the device appears, even before the producer has new samples.
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
        std::string recovery;
        for (int i = 0; i < 600 && !out.playing(); ++i) {
            recovery += out.keep_playing();
            SDL_Delay(10);
        }
        check(out.playing(), "a device that appears later opens even before new samples");
        check(recovery.find("playing again") != std::string::npos, "and that is said");
        out.take_paced_stats();
        for (int i = 0; i < 60; ++i) {
            out.put(block.data(), kBlock);
            SDL_Delay(5);
        }
        check(paced_stats_after(out, 0).pulls > 0, "the card takes what is put");
    }
    {
        // An idle probe can recover the device without consuming its remembered prime.
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "no-such-driver", SDL_HINT_OVERRIDE);
        AudioOut out(48000);
        out.put(nullptr, 0, kPrime);
        out.set_paused(true);
        SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
        SDL_Delay(1100);
        out.put(nullptr, 0);
        check(out.playing() && out.queued_frames() == 0, "an empty put can reopen the device without queueing audio");
        out.put(block.data(), kBlock);
        check(out.queued_frames() == 0, "an audio block produced while paused is discarded");
        out.set_paused(false);
        out.stop_device_for_test();
        out.put(block.data(), kBlock);
        check(out.queued_frames() == kPrime, "the first block after resume still uses the remembered prime");
    }
    {
        AudioOut out(48000);
        out.put(nullptr, 0, kBlock);
        for (unsigned i = 0; i < 20; ++i) {
            out.put(nullptr, 0);
            SDL_Delay(10);
        }
        const auto idle = paced_stats_after(out, 0);
        check(idle.pulls > 0 && idle.underruns == 0 && idle.short_frames == 0, "idle probes and a silence-only prime do not count underruns");
    }
    {
        AudioOut out(48000);
        out.stop_device_for_test();  // freeze playback without suppressing producer input
        const std::vector<int16_t> backlog(2 * kPrime, 2000);
        out.push(backlog.data(), kPrime, 48000);
        check(out.queued_frames() == kPrime, "the pushed queue has a backlog");
        out.put(block.data(), kBlock);
        check(out.queued_frames() == kBlock && out.take_stats().ratio == 1.0, "paced audio replaces the pushed backlog at the nominal rate");
        out.push(block.data(), kBlock, 48000);
        check(out.queued_frames() == kBlock, "pushing discards old paced frames too");
        out.fade_out();
        check(out.queued_frames() == kBlock, "a previous paced frame does not create a fade in push mode");

        out.push(block.data(), kBlock, 24000);
        const auto pushed_request = out.pull_frames();
        out.put(block.data(), kBlock);
        const auto paced_request = out.pull_frames();
        check(pushed_request > 0 && paced_request + 1 >= pushed_request * 2 &&
                  paced_request <= pushed_request * 2 + 1 && out.queued_frames() == kBlock,
              "paced audio restores the constructor rate after variable-rate pushes");
    }
    {
        // An intentional pause and resume must give the device a full new watchdog interval.
        AudioOut out(48000);
        // Live callbacks seen before simulating silence (550 ms alone wasn't always enough under load).
        check(paced_stats_after(out, 550).pulls > 0, "the device asks for samples");
        out.keep_playing();  // observe live callbacks before simulating silence
        out.stop_device_for_test();
        SDL_Delay(550);
        out.keep_playing();  // first quiet interval
        out.set_paused(true);
        SDL_Delay(550);
        out.set_paused(false);
        out.stop_device_for_test();
        check(out.keep_playing().empty() && out.take_stats().recoveries == 0,
              "the watchdog rebases its clock and silent-count on resume");
    }
    {
        const auto devices = AudioOut::playback_devices();
        check(!devices.empty(), "the dummy driver provides a named playback device");
        if (!devices.empty()) {
            AudioOut out(48000, devices.front());
            check(out.playing() && out.device() == devices.front() && out.pull_frames() > 0, "the named playback device opens");
            out.stop_device_for_test();
            SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "no-such-driver", SDL_HINT_OVERRIDE);
            for (int i = 0; i < 400 && out.playing(); ++i) {
                out.put(nullptr, 0);
                SDL_Delay(5);
            }
            check(!out.playing() && out.device().empty() && out.pull_frames() == 0,
                  "a lost device exposes neither its old name nor its old request size");
            SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "dummy", SDL_HINT_OVERRIDE);
        }
    }
    {
        // Another device while it plays.
        const auto devices = AudioOut::playback_devices();
        AudioOut out(48000);
        check(out.playing() && out.device().empty(), "the system's default at first");
        if (!devices.empty()) {
            out.choose_device(devices.front());
            check(out.playing() && out.device() == devices.front(), "the device chosen while it plays is used at once");
        }
        out.choose_device("A device that isn't there");
        check(out.playing() && out.device().empty(), "one that isn't there: the default");
        out.choose_device("");
        check(out.playing() && out.device().empty(), "and the default again");
    }
    {
        // A device asked for by a name nothing has: the system's default.
        AudioOut out(48000, "A device that isn't there");
        check(out.playing() && out.device().empty(), "a device that isn't connected: the system's default");
    }
    {
        AudioOut out(48000);
        out.stop_device_for_test();
        out.put(block.data(), kBlock);
        const auto before = out.queued_frames();
        out.fade_out();
        const auto faded = out.queued_frames();
        out.fade_out();
        check(faded > before && out.queued_frames() == faded, "a stream fades only once until given new samples");
    }
    {
        // A device that stops asking for sound (unplugged) is left for the default, while the game puts on.
        AudioOut out(48000);
        check(out.playing(), "a device at the start");
        out.take_notes();
        for (int i = 0; i < 240; ++i) {  // 1.2 s of a live device
            out.put(block.data(), kBlock, i == 0 ? kPrime : 0);
            SDL_Delay(5);
        }
        check(out.playing() && out.take_notes().empty(), "a playing device isn't taken for lost");
        out.stop_device_for_test();
        std::vector<std::string> notes;
        for (int i = 0; i < 800 && notes.empty(); ++i) {
            out.put(nullptr, 0);
            notes = out.take_notes();
            SDL_Delay(5);
        }
        check(said(notes, "stopped taking sound"), "a device that goes silent is noticed within a few seconds");
        check(said(notes, "playing again") && out.playing(), "and another is opened in its place");
        check(out.take_stats().recoveries == 1, "watchdog-driven device recovery counts once");
        out.take_paced_stats();
        check(paced_stats_after(out, 300).pulls > 0, "the new device asks for samples");
        out.stop_device_for_test();
        const auto restored = out.queued_frames();
        out.fade_out();
        check(out.queued_frames() == restored, "a replacement device does not fade samples from the old stream");
    }
    std::printf("audio_out_test: %s\n", g_failures ? "FAILED" : "passed");
    return g_failures ? 1 : 0;
}
