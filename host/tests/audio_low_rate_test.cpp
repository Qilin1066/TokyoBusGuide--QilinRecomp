// A device of a low rate: a Bluetooth headset whose microphone is in use plays at 16 or 24 kHz. A tone above half that rate
// can't be played there; SDL's resampler gave it back mirrored, as loud as it was. SDL's "disk" driver stands for the
// device: what it would play goes to a file, so nothing is heard.
#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "qilin/host/audio.hpp"

namespace fs = std::filesystem;

namespace {
int g_failures = 0;
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_failures;
}

constexpr double kLoud = 10000;
constexpr size_t kBlock = 480;
constexpr unsigned kRate = 48000;

std::vector<int16_t> tone(double hz) {  // two seconds, both sides
    std::vector<int16_t> samples(size_t{2} * 2 * kRate);
    for (size_t i = 0; i < samples.size() / 2; ++i)
        samples[2 * i] = samples[2 * i + 1] = static_cast<int16_t>(std::lround(kLoud * std::sin(6.283185307179586 * hz * double(i) / kRate)));
    return samples;
}

// The loudest 20 ms of a tone as a device of `device_rate` plays it, against the tone's own level. Only the tone counts, or
// what it is mirrored to: where a busy machine lets the sound run dry, its end is faded over 5 ms, which is no tone. (SDL's
// drivers for tests have no device below 44.1 kHz: what the file got is put through SDL's own conversion to the low rate
// here.) `told`: the rate the sound is given for.
double played(const fs::path& file, unsigned device_rate, double hz, bool paced, unsigned told) {
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, file.string().c_str(), SDL_HINT_OVERRIDE);
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return -1;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, static_cast<int>(kRate)};
    const SDL_AudioDeviceID device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);  // (at 48 kHz for all of it)
    if (!device) {
        std::printf("the device can't be opened (%s)\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    {
        const std::vector<int16_t> samples = tone(hz);
        qilin::host::AudioOut out(kRate);
        out.take_device_rate_for_test(told);
        constexpr size_t kPlayed = size_t{kRate} * 6 / 10;  // 0.6 s
        for (size_t at = 0; at + kBlock <= kPlayed; at += kBlock) {
            if (paced) {  // (all of it ahead: a machine too busy to keep a pace makes no gaps)
                out.put(samples.data() + 2 * at, kBlock);
            } else {
                out.push(samples.data() + 2 * at, kBlock, kRate);
                SDL_Delay(10);
            }
        }
        for (const Uint64 until = SDL_GetTicks() + 20'000; paced && out.queued_frames() && SDL_GetTicks() < until;) SDL_Delay(10);
    }
    SDL_CloseAudioDevice(device);
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    std::ifstream in(file, std::ios::binary);
    const std::string bytes(std::istreambuf_iterator<char>(in), {});
    const SDL_AudioSpec low{SDL_AUDIO_S16, 2, static_cast<int>(device_rate)};
    Uint8* sound = nullptr;
    int length = 0;
    if (!SDL_ConvertAudioSamples(&spec, reinterpret_cast<const Uint8*>(bytes.data()), static_cast<int>(bytes.size() / 4 * 4), &low, &sound, &length))
        return -1;
    const size_t window = device_rate / 50;  // (whole waves of every tone here)
    const double heard = hz * 2 > device_rate ? device_rate - hz : hz, turn = 6.283185307179586 * heard / device_rate;
    double loudest = 0;
    for (size_t at = 0; (at + window) * 4 <= static_cast<size_t>(length); at += window) {
        double with_cos = 0, with_sin = 0;
        for (size_t i = at; i < at + window; ++i) {
            int16_t left = 0;
            std::memcpy(&left, sound + i * 4, 2);
            with_cos += double(left) * std::cos(turn * double(i - at)), with_sin += double(left) * std::sin(turn * double(i - at));
        }
        loudest = std::max(loudest, 2 * std::hypot(with_cos, with_sin) / double(window));
    }
    SDL_free(sound);
    return loudest / kLoud;
}
}  // namespace

int main() {
    // The filter on its own.
    {
        qilin::host::AudioBandLimit limit;
        const auto level = [&](double hz) {
            const std::vector<int16_t> samples = tone(hz);
            std::vector<int16_t> given(samples.size());
            for (size_t at = 0; at < size_t{kRate}; at += kBlock) limit.process(samples.data() + 2 * at, given.data() + 2 * at, kBlock);
            double sum = 0;
            for (size_t i = kRate / 2; i < kRate; ++i) sum += double(given[2 * i]) * double(given[2 * i]);
            return std::sqrt(sum / (kRate / 2)) / (kLoud / std::sqrt(2.0));
        };
        for (const unsigned device : {16000u, 24000u, 32000u}) {
            limit.set(kRate, device);
            check(!limit.idle() && std::fabs(level(1000) - 1) < 0.01 && level(device * 0.35) > 0.9 && level(device * 0.65) < 0.025,
                  "a device of " + std::to_string(device) + " Hz: what it can play stays, what it can't goes");
        }
        for (const unsigned device : {0u, 40000u, 44100u, 48000u, 96000u, 192000u}) {
            limit.set(kRate, device);
            const std::vector<int16_t> samples = tone(18000);
            std::vector<int16_t> given(samples.size());
            limit.process(samples.data(), given.data(), samples.size() / 2);
            check(limit.idle() && given == samples, "a device of " + std::to_string(device) + " Hz gets every sample as it was");
        }
        limit.set(32000, 32000);
        check(limit.idle(), "nothing is done where the rates are the same");
    }
    // What the device plays, both ways of giving it sound.
    SDL_SetHintWithPriority(SDL_HINT_AUDIO_DRIVER, "disk", SDL_HINT_OVERRIDE);
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        std::printf("SDL has no disk driver here (%s): the filter alone was looked at\n", SDL_GetError());
        return g_failures ? 1 : 0;
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    const fs::path file = fs::temp_directory_path() /
                          ("qilin_low_rate_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".raw");
    for (const bool paced : {false, true}) {
        const std::string way = paced ? "put: " : "push: ";
        const double low = played(file, 16000, 1000, paced, 16000), high = played(file, 16000, 11000, paced, 16000),
                     full = played(file, 48000, 11000, paced, 48000), untold = played(file, 16000, 11000, paced, 48000);
        std::printf("%s1 kHz at 16 kHz %.3f, 11 kHz at 16 kHz %.3f (%.3f with nothing taken out), 11 kHz at 48 kHz %.3f\n", way.c_str(), low, high, untold, full);
        check(low > 0.95 && low < 1.05, way + "a 16 kHz device plays a 1 kHz tone as it is");
        check(high >= 0 && high < 0.05, way + "and an 11 kHz one not at all, rather than mirrored at 5 kHz");
        check(untold > 0.5, way + "which this test would hear");
        check(full > 0.95 && full < 1.05, way + "a 48 kHz device plays it");
    }
    std::error_code ec;
    fs::remove(file, ec);
    std::puts(g_failures ? "audio_low_rate_test: FAILED" : "audio_low_rate_test: passed");
    return g_failures ? 1 : 0;
}
