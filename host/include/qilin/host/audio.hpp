// Sound out: interleaved 16-bit stereo through an SDL audio stream on the
// default playback device (or one chosen by name). Two ways to give it sound:
//
// push(): the guest makes sound by the host's clock. The sound waits in a
// queue of our own (AudioQueue), which the device's thread empties as it
// plays (SDL asks for what it needs: the stream itself holds next to
// nothing), so what is queued is known exactly, and it stays bounded whatever
// happens on either side:
// - The guest makes sound by the host's clock and the sound card plays it by
//   its own crystal; the two differ by up to a few hundred parts per million,
//   so a plain queue slowly fills (latency creeps up) or drains (gaps).
//   push() keeps it near the target by playing up to 0.5% faster or slower (a
//   pitch change far below hearing), steered by the queue's smoothed length.
// - Whenever one side stops for a moment (the game for a long disc read, the
//   sound device for a dropout under load) the queue is left longer by that
//   much once both run again, and at 0.5% that takes minutes to play off: heard
//   as sound that lags the picture. Past the cap, the oldest sound is dropped
//   down to the target: the time is already lost, and the lag isn't kept.
// - Run dry, it plays nothing until the target's worth has gathered again,
//   one gap rather than many small ones.
//
// put(): a producer that paces itself by the card (audio_pacer.hpp) hands its
// blocks to the stream as they are: nothing is steered or dropped, and the
// card's requests are watched for finding the queue short (underruns).
// Switching between push and put discards the previous mode's backlog.
//
// Nothing here stops the game: with no playback device at the start, or one
// that fails or is unplugged later, the sound given is let go, the output says
// so (take_notes, keep_playing) and opens a device again when it can (every
// second). Every member may be called from any thread.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <iterator>
#include <mutex>
#include <numbers>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "qilin/host/audio_cushion.hpp"
#include "qilin/host/playing_device.hpp"

struct SDL_AudioStream;

namespace qilin::host {

// The queue's rules, on their own (no device): frames are left/right pairs.
class AudioQueue {
public:
    AudioQueue(size_t target_frames, size_t cap_frames) { set_limits(target_frames, cap_frames); }

    size_t size() const { return queued_; }
    bool playing() const { return playing_; }
    void set_limits(size_t target_frames, size_t cap_frames) {
        target_ = std::max(size_t{1}, target_frames);
        cap_ = std::max(cap_frames, target_);
        if (queued_ > cap_) advance(queued_ - retain_frames());
    }

    // Add sound. Over the cap, the oldest goes, down to the target.
    size_t push(const int16_t* lr, size_t frames) {
        if (!frames) return 0;
        size_t dropped = 0;
        if (frames > cap_ || queued_ > cap_ - frames) {
            const size_t retain = retain_frames();
            dropped = queued_ + frames - retain;
            if (frames >= retain) {
                lr += (frames - retain) * 2;
                frames = retain;
                head_ = queued_ = 0;
            } else {
                advance(dropped);
            }
        }
        const size_t needed = queued_ + frames;
        if (needed > capacity()) {
            std::vector<int16_t> larger(std::min(cap_, std::max(needed, capacity() * 2)) * 2);
            size_t offset = 0;
            segments(queued_, [&](const int16_t* src, size_t n) {
                std::memcpy(larger.data() + offset * 2, src, n * 2 * sizeof(int16_t));
                offset += n;
            });
            data_.swap(larger);
            head_ = 0;
        }
        const size_t tail = wrap(head_ + queued_);
        const size_t first = std::min(frames, capacity() - tail);
        std::memcpy(data_.data() + tail * 2, lr, first * 2 * sizeof(int16_t));
        if (first < frames) std::memcpy(data_.data(), lr + first * 2, (frames - first) * 2 * sizeof(int16_t));
        queued_ = needed;
        return dropped;
    }

    // Deliver up to two contiguous spans, oldest first. The sink consumes
    // the samples by return, without retaining pointers into the queue.
    template <class Sink>
    size_t drain(size_t frames, bool& ran_dry, Sink&& sink) {
        ran_dry = false;
        if (!frames) return 0;
        last_request_ = frames;
        if (!playing_) {
            // An oversized callback can exceed the queue's capacity after
            // a device change. Start with available audio in that case.
            const size_t minimum = frames <= cap_ ? std::max(target_, frames) : target_;
            if (queued_ < minimum) return 0;
            playing_ = true;
        }
        const size_t count = std::min(frames, queued_);
        segments(count, sink);
        advance(count);
        if (count < frames) playing_ = false, ran_dry = true;
        return count;
    }

    size_t pull(int16_t* out, size_t frames, bool& ran_dry) {
        return drain(frames, ran_dry, [&](const int16_t* src, size_t n) {
            std::memcpy(out, src, n * 2 * sizeof(int16_t));
            out += n * 2;
        });
    }

    void clear() { last_request_ = head_ = queued_ = 0, playing_ = false; }

private:
    std::vector<int16_t> data_;
    size_t head_ = 0, queued_ = 0;  // in stereo frames
    size_t target_, cap_;
    size_t last_request_ = 0;

    size_t retain_frames() const {
        // A trim must leave enough to start the most recent callback.
        return last_request_ <= cap_ ? std::max(target_, last_request_) : target_;
    }
    bool playing_ = false;

    size_t capacity() const { return data_.size() / 2; }
    size_t wrap(size_t at) const { return at < capacity() ? at : at - capacity(); }

    void advance(size_t frames) {
        queued_ -= frames;
        head_ = queued_ ? wrap(head_ + frames) : 0;
    }

    template <class Sink>
    void segments(size_t count, Sink&& sink) const {
        if (!count) return;
        const size_t first = std::min(count, capacity() - head_);
        sink(data_.data() + head_ * 2, first);
        if (first < count) sink(data_.data(), count - first);
    }
};

// No click where the queue runs out and where it comes back: the last sound goes to silence over 5 ms instead of
// stopping where its wave stood, and the first after a gap comes in over 5 ms (the menu opening and closing, a load).
class AudioEdges {
public:
    void set_rate(unsigned rate) { frames_ = std::max(size_t{1}, size_t{rate} / 200), reset(); }
    // Other sound follows, from silence.
    void reset() { rise_ = 0, last_ = {}; }
    size_t fade_frames() const { return frames_; }
    bool rising() const { return rise_ < frames_; }
    void play(int16_t* lr, size_t frames) {
        for (size_t i = 0; i < frames && rise_ < frames_; ++i) {
            const float gain = float(++rise_) / float(frames_);
            lr[2 * i] = static_cast<int16_t>(float(lr[2 * i]) * gain), lr[2 * i + 1] = static_cast<int16_t>(float(lr[2 * i + 1]) * gain);
        }
        if (frames) last_ = {lr[2 * frames - 2], lr[2 * frames - 1]};
    }
    // The queue ran out: what is played after its last frame (fade_frames() of it), or nothing where that was silent.
    bool fall(std::vector<int16_t>& out) {
        const auto last = std::exchange(last_, {});
        rise_ = 0;
        if (last[0] == 0 && last[1] == 0) return false;
        out.resize(frames_ * 2);
        for (size_t i = 0; i < frames_; ++i) {
            const float gain = 1.0f - float(i + 1) / float(frames_);
            out[2 * i] = static_cast<int16_t>(float(last[0]) * gain), out[2 * i + 1] = static_cast<int16_t>(float(last[1]) * gain);
        }
        return true;
    }

private:
    size_t frames_ = 240, rise_ = 0;
    std::array<int16_t, 2> last_{};
};

// What a device of a low rate can't play, taken out before SDL makes its rate of the sound. SDL's resampler has no such
// filter: on a Bluetooth headset whose microphone is in use (16 or 24 kHz, "hands-free") everything above half its rate
// came back mirrored, as loud as it was. Eight poles at 0.42 of the device's rate; for devices of 40 kHz and more nothing
// is done, the samples pass untouched (what is mirrored there lies above 17 kHz). (Captain Toad's.)
class AudioBandLimit {
public:
    void set(unsigned rate, unsigned device_rate) {
        const bool needed = rate && device_rate && device_rate < 40000 && uint64_t{device_rate} * 100 < uint64_t{rate} * 95;
        if (!needed) device_rate = 0;
        if (rate == rate_ && device_rate == device_rate_) return;
        rate_ = rate, device_rate_ = device_rate;
        reset();
        if (!needed) return;
        const double w = 2 * std::numbers::pi * 0.42 * double(device_rate) / double(rate), c = std::cos(w);
        for (size_t s = 0; s < kSections; ++s) {
            const double q = 1 / (2 * std::cos(std::numbers::pi * double(2 * s + 1) / double(4 * kSections)));
            const double alpha = std::sin(w) / (2 * q), a0 = 1 + alpha;
            sections_[s] = {(1 - c) / 2 / a0, -2 * c / a0, (1 - alpha) / a0};
        }
    }
    void reset() { state_ = {}; }  // other sound follows
    bool idle() const { return device_rate_ == 0; }
    // Left/right pairs, from `in` to `out` (which may be `in`).
    void process(const int16_t* in, int16_t* out, size_t frames) {
        if (idle()) {
            if (out != in) std::memcpy(out, in, frames * 2 * sizeof(int16_t));
            return;
        }
        for (size_t c = 0; c < 2; ++c) {
            auto state = state_[c];
            for (size_t i = 0; i < frames; ++i) {
                double x = in[2 * i + c];
                for (size_t s = 0; s < kSections; ++s) {
                    const Section& f = sections_[s];
                    auto& [z1, z2] = state[s];
                    const double y = f.b * x + z1;
                    z1 = 2 * f.b * x - f.a1 * y + z2;
                    z2 = f.b * x - f.a2 * y;
                    x = y;
                }
                out[2 * i + c] = static_cast<int16_t>(std::lround(std::clamp(x, -32768.0, 32767.0)));
            }
            // (Silence: not left to fade through numbers too small for the processor to be quick with.)
            for (auto& [z1, z2] : state) {
                if (std::fabs(z1) < 1e-15) z1 = 0;
                if (std::fabs(z2) < 1e-15) z2 = 0;
            }
            state_[c] = state;
        }
    }

private:
    static constexpr size_t kSections = 4;
    struct Section {
        double b = 0, a1 = 0, a2 = 0;
    };
    unsigned rate_ = 0, device_rate_ = 0;
    std::array<Section, kSections> sections_{};
    std::array<std::array<std::pair<double, double>, kSections>, 2> state_{};
};

// What the player asked of the finished mix (settings): one channel for both ears (a single earbud, hearing on one
// side), the sides' balance, and a night mode that brings loud moments down and quiet ones up. As the game mixed it
// by default: the samples then pass untouched.
struct AudioShape {
    bool mono = false, night = false;
    int balance = 0;  // -100 (left only) to 100 (right only)
    float volume = 1.0f;  // 0 to 1, after the rest (the night mode hears the game's own levels)
    bool operator==(const AudioShape&) const = default;
};

// AudioShape on the samples, a change taken over 10 ms. Layouts: 1, 2, or 6 (FL FR FC LFE RL RR);
// in others only the first pair has sides.
class AudioShaper {
public:
    void set_rate(unsigned rate) {
        rate_ = std::max(rate, 1000u);
        step_ = 1.0f / float(rate_ / 100);
    }
    void set(const AudioShape& s) {
        const float b = float(std::clamp(s.balance, -100, 100)) / 100.0f;
        want_[kLeft] = std::min(1.0f, 1.0f - b);
        want_[kRight] = std::min(1.0f, 1.0f + b);
        want_[kMono] = s.mono ? 1.0f : 0.0f;
        want_[kNight] = s.night ? 1.0f : 0.0f;
        want_[kVolume] = std::clamp(s.volume, 0.0f, 1.0f);
    }
    void jump(const AudioShape& s) {
        set(s);
        std::copy(std::begin(want_), std::end(want_), std::begin(now_));
        level_ = 0;
        night_gain_ = 1;
    }
    bool idle() const {
        return now_[kLeft] == 1 && now_[kRight] == 1 && now_[kVolume] == 1 && now_[kMono] == 0 && now_[kNight] == 0 &&
               std::equal(std::begin(want_), std::end(want_), std::begin(now_));
    }
    // T: int16_t, or float in the same units.
    template <class T>
    void process(T* data, size_t frames, unsigned channels = 2) {
        if (idle()) return;
        const unsigned ch = std::max(channels, 1u);
        const unsigned pairs = ch < 2 ? 0 : ch == 6 ? 2 : 1;
        for (size_t at = 0; at < frames; at += kBlock) {
            const size_t n = std::min(kBlock, frames - at);
            // The balance and mono move with every sample: block by block they went in steps of a fifteenth, a crackle
            // while the balance was moved.
            float was[kValues], by_sample[kValues];
            for (unsigned k = 0; k < kValues; ++k) {
                was[k] = now_[k];
                const float by = step_ * float(n);
                now_[k] = now_[k] < want_[k] ? std::min(want_[k], now_[k] + by) : std::max(want_[k], now_[k] - by);
                by_sample[k] = (now_[k] - was[k]) / float(n);
            }
            T* const block = data + at * ch;
            float from = night_gain_, to = 1.0f;
            if (now_[kNight] > 0) {
                // The level follows within 5 ms: a loud sound after a quiet moment went through them at twice its
                // height, cut off flat. The gain is down already where the sound (as far as it is known) would pass
                // full scale; only what is raised is held, not what the game made that loud.
                const float peak = peak_of(block, n * ch);
                to = 1.0f + (follow(peak, n) - 1.0f) * now_[kNight];
                const float next = at + n < frames ? peak_of(block + n * ch, std::min(kBlock, frames - at - n) * ch) : 0.0f;
                from = std::min(from, most_gain(peak));
                to = std::min(to, most_gain(std::max(peak, next)));
            }
            night_gain_ = to;
            for (size_t i = 0; i < n; ++i) {
                T* const f = block + i * ch;
                const float done = float(i + 1);
                const float gain = (from + (to - from) * done / float(n)) * (was[kVolume] + by_sample[kVolume] * done);
                const float left = was[kLeft] + by_sample[kLeft] * done, right = was[kRight] + by_sample[kRight] * done,
                            mono = was[kMono] + by_sample[kMono] * done;
                float v[2 * 2] = {};  // (GCC 14 can't tell that `pairs` is the same in both loops)
                for (unsigned p = 0; p < pairs; ++p) {
                    const float l = f[p * 4], r = f[p * 4 + 1], middle = (l + r) * 0.5f;
                    v[p * 2] = (l + (middle - l) * mono) * left * gain;
                    v[p * 2 + 1] = (r + (middle - r) * mono) * right * gain;
                }
                if (gain != 1.0f)
                    for (unsigned c = 0; c < ch; ++c) f[c] = sample<T>(float(f[c]) * gain);
                for (unsigned p = 0; p < pairs; ++p) f[p * 4] = sample<T>(v[p * 2]), f[p * 4 + 1] = sample<T>(v[p * 2 + 1]);
            }
        }
    }
private:
    enum { kLeft, kRight, kMono, kNight, kVolume, kValues };
    static constexpr size_t kBlock = 32;
    // Night mode: a third of the change in level over -20 dB, everything twice as loud. The level rises within 5 ms
    // and falls over half a second, so the gain doesn't pump with every note.
    static constexpr float kKnee = 0.1f, kMakeUp = 2.0f;
    template <class T>
    static T sample(float v) {
        v = std::clamp(v, -32768.0f, 32767.0f);
        if constexpr (std::is_same_v<T, float>) return v;
        else return static_cast<T>(v + (v < 0 ? -0.49f : 0.49f));
    }
    template <class T>
    static float peak_of(const T* data, size_t samples) {
        float peak = 0;
        for (size_t i = 0; i < samples; ++i) peak = std::max(peak, std::fabs(float(data[i])));
        return peak / 32768.0f;
    }
    static float most_gain(float peak) { return peak * kMakeUp > 0.99f ? std::max(0.99f / peak, 1.0f) : kMakeUp; }
    float follow(float now, size_t frames) {
        const float seconds = float(frames) / float(rate_);
        level_ += (now - level_) * std::min(1.0f, seconds / (now > level_ ? 0.005f : 0.5f));
        return level_ <= kKnee ? kMakeUp : kMakeUp * std::pow(level_ / kKnee, -2.0f / 3.0f);
    }
    unsigned rate_ = 48000;
    float step_ = 1.0f / 480, level_ = 0, night_gain_ = 1;
    float now_[kValues] = {1, 1, 0, 0, 1}, want_[kValues] = {1, 1, 0, 0, 1};
};

class AudioOut {
public:
    // Queued sound aimed for by push(), the latency it adds: 40 ms, or more where the device takes
    // its sound in pieces too large for that (twice a piece and 10 ms). The cap is twice the target.
    static constexpr double kTargetMs = 40.0;

    // On the playback device of that name (empty: the system's default, followed when it changes),
    // opened at `rate` Hz; one that isn't there now is reported and the default used, as is a named
    // one that stops later. With no playback device at all it is silent (playing() is false) and
    // tries again every second; the game keeps running.
    explicit AudioOut(std::string device, unsigned initial_rate = 32000);
    explicit AudioOut(unsigned rate, const std::string& device = {}) : AudioOut(device, rate) {}
    AudioOut() : AudioOut(std::string(), 32000) {}
    // The playback devices' names, for choosing one (the settings menu); two alike are "Name" and
    // "Name (2)" (device_names.hpp).
    static std::vector<std::string> playback_devices();
    ~AudioOut();
    AudioOut(const AudioOut&) = delete;
    AudioOut& operator=(const AudioOut&) = delete;

    // Whether there is a device playing what is given. While there is none,
    // queued_frames() is 0 and means nothing.
    bool playing() const;
    // Another device than the one asked for so far ("": the system's default), while it plays: the old one goes on until
    // the new one has started. One that isn't there is taken when it comes. Waits for the device to open: not for a
    // thread that draws.
    void choose_device(const std::string& name);
    // The device in use, by its name ("" when it's the system's default).
    std::string device() const;

    // Queue `frames` left/right pairs at `rate` Hz (steered, see above).
    void push(const int16_t* left_right, size_t frames, unsigned rate);

    // Loudness, 0 to 100% of the sound as made, or silent (`muted`).
    // Never waits for a device being opened (half a second and more, with some): it takes effect then.
    void set_volume(unsigned percent, bool muted = false);
    // Mono, balance and night mode (AudioShape), from the next sound given; the default leaves the samples as they are.
    void set_shape(const AudioShape& shape);

    // What happened to the output since the last call, for the log: no
    // device, one missing or lost, one found again. put() and push() look
    // after the device themselves (a device that stopped asking for sound for
    // a second, unplugged or lost, is left for the system's default).
    std::vector<std::string> take_notes();
    // Now and then from the thread that pushes: that look, then take_notes()
    // as one text, a line each (empty: nothing changed).
    std::string keep_playing();
    // Tests: the device stops asking for sound, as an unplugged one does.
    void stop_device_for_test();
    // For tests: the device taken for one of this rate (SDL's own test drivers have none below 44.1 kHz).
    void take_device_rate_for_test(unsigned rate);
    // SDL removed device `which` (its event watch, any thread): if the stream plays on it, it is
    // moved to the system's default at the next ready().
    void device_removed(uint32_t which);
    // The device stopped (true) or playing again: for an app sent to the
    // background (iPadOS). A device opened again meanwhile stays as asked.
    void set_paused(bool paused);
    // No sound comes for now, on purpose (the game stands still, its menu is open): the queue running out is no fault.
    // Until the next push().
    void rest() { resting_.store(true, std::memory_order_relaxed); }

    double target_ms() const { const std::lock_guard lock(device_mutex_); return target_ms_; }
    // Of it, what a queue that kept running dry has added for now (audio_cushion.hpp), 0 to 40.
    int cushion_ms() const { return cushion_shown_.load(std::memory_order_relaxed); }

    // Since the last call (any thread): how much was queued on average and at
    // most, the playback speed, how often the queue ran dry, and how often and
    // how much of it was dropped for being over the cap.
    struct Stats {
        double average_ms = 0, max_ms = 0, ratio = 1, dropped_ms = 0;
        uint32_t pushes = 0, empty = 0, dropped = 0, callbacks = 0;
        // `empty` by what was behind it, known once sound comes again: it came late (this thread woken late: the
        // computer busy), or in time and the card took more than was queued. Not in `empty`: the game stood still
        // (`stalls`, and how long the longest was), or there was no sound to come (rest()).
        uint32_t late = 0, card = 0, stalls = 0;
        double stall_ms = 0;
        uint32_t open_failures = 0, recoveries = 0;
        double outage_ms = 0;  // submitted sound discarded while no stream was available
    };
    Stats take_stats();

    // ---- Paced by the producer (audio_pacer.hpp) ----
    // Queue `frames` left/right pairs at the rate opened with; silence first, if fewer than `prime_frames` would be
    // queued with them, to make that many (the producer asks for it at its start, after a pause, after a stall).
    void put(const int16_t* left_right, size_t frames, size_t prime_frames = 0);
    size_t queued_frames();
    // How much the card takes at a time, in this stream's frames: its last request, or its buffer's size until then.
    size_t pull_frames() const;
    // Before a pause: a ramp from the last sample put down to silence (so the stop doesn't click); the card running
    // dry after it is not an underrun.
    void fade_out();
    // Since the last call (any thread): the card's requests, how many found the queue short and by how many frames.
    struct PacedStats {
        uint32_t pulls = 0, underruns = 0;
        uint64_t short_frames = 0;
    };
    PacedStats take_paced_stats();

private:
    enum class QueueMode { idle, pushing, paced };
    bool switch_mode(QueueMode mode);  // lifecycle and stream locks held
    bool set_stream_rate(unsigned rate);  // lifecycle and stream locks held
    void feed(SDL_AudioStream* stream, int additional, int total);
    // The stream given sound, less what the device can't play: every sample goes through here (stream lock held, or the
    // stream not being fed by its callback).
    bool give(SDL_AudioStream* stream, const int16_t* lr, size_t frames);
    bool try_open();  // construction or device_mutex_ held
    SDL_AudioStream* start_stream(uint32_t device);
    void adopt_stream(SDL_AudioStream* replacement);
    void try_preferred_device();
    void close();     // device_mutex_ held; destroy waits for the callback
    bool ready();     // device_mutex_ held: a stream to play on, looked after first
    void check_alive();  // device_mutex_ held
    void follow_device_period();  // device_mutex_ held, before taking the stream lock
    void lost(const char* why, bool with_sdl_error = true);  // device_mutex_ held, stream unlocked
    void unavailable(const char* reason);
    void mark_failed(const char* reason);
    void note(std::string text);
    void set_target(uint64_t now_ms);  // lifecycle and stream locks held: the target with the cushion
    mutable std::mutex device_mutex_;  // pointer/lifecycle, then SDL stream lock
    bool audio_initialized_ = false, warned_ = false, paused_ = false;
    std::chrono::steady_clock::time_point retry_at_{};
    std::atomic<bool> failed_{false};
    std::atomic<uint32_t> open_failures_{0}, recoveries_{0};
    std::atomic<uint64_t> outage_us_{0};

    SDL_AudioStream* stream_ = nullptr;
    std::atomic<SDL_AudioStream*> callback_stream_{nullptr};
    uint64_t preferred_probe_ns_ = 0;
    std::string device_;          // the device asked for by name; empty: the default
    std::string using_;           // the device asked for by name and opened; empty: the default
    bool device_missing_ = false;  // it wasn't there (reported once)
    bool fallback_ = false;  // keep trying the default after a named device is lost
    std::atomic<uint64_t> feeds_{0};  // the device's callbacks so far
    // The device the stream plays on (SDL's id, 0 with none), and whether SDL has said it was
    // removed (an event watch, audio.cpp): a device chosen by name and unplugged goes on taking
    // sound and throwing it away, so its callback alone never shows the loss.
    std::atomic<uint32_t> stream_device_{0};
    std::atomic<bool> removed_{false};
    PlayingDevice card_;  // its format, as its callbacks last had it (feed)
    uint64_t feeds_seen_ = 0, checked_ns_ = 0;  // check_alive's own
    unsigned silent_ = 0;
    const unsigned paced_rate_;          // the producer-paced format requested at construction
    unsigned requested_rate_;           // the latest producer format, including while unavailable
    unsigned rate_ = 0;                  // the live stream format
    double target_ms_ = kTargetMs, device_period_ms_ = 0;
    double base_target_ms_ = kTargetMs;  // the target without the cushion
    AudioCushion cushion_;               // SDL stream lock
    uint64_t last_push_ms_ = 0;          // SDL stream lock: when sound last came, for the cushion
    std::atomic<int> cushion_shown_{0};
    std::chrono::nanoseconds preferred_backoff_{std::chrono::seconds(1)};
    double smoothed_ms_ = kTargetMs, ratio_ = 1.0;  // the pushing thread's own
    // SDL stream lock protects the queue, format and resampler state, including callbacks.
    std::atomic<unsigned> volume_{100};  // as asked for, percent
    unsigned applied_volume_ = 100;      // as shaper_ has it
    AudioQueue queue_{0, 0};
    AudioBandLimit band_limit_;       // for a device of a low rate (give)
    std::atomic<unsigned> shape_{100};  // as asked for: the balance and 100, 256 for mono, 512 for night mode
    unsigned applied_shape_ = 100;      // as shaper_ has it
    AudioShaper shaper_;
    AudioEdges edges_;                // push()'s (stream lock)
    std::vector<int16_t> edged_;      // feed's
    bool dry_ = false;                // ran out, and no sound since (stream lock)
    std::atomic<bool> resting_{false};
    std::atomic<uint32_t> late_{0}, card_short_{0}, stalls_{0}, stall_most_ms_{0};
    std::vector<int16_t> limited_;    // give's
    unsigned device_rate_ = 0;        // the device's own (0: not known)
    unsigned test_device_rate_ = 0;   // take_device_rate_for_test's
    QueueMode mode_ = QueueMode::idle;
    std::atomic<uint64_t> sum_us_{0}, dropped_us_{0};
    std::atomic<uint32_t> max_us_{0}, pushes_{0}, empty_{0}, dropped_{0}, ratio_ppm_{1000000}, callbacks_{0};

    // put()'s: the card's requests as its thread sees them (feed), and what was put.
    std::atomic<bool> expecting_{false};  // sound is being put: the queue running dry is an underrun
    std::atomic<uint32_t> pulls_{0}, underruns_{0}, last_pull_{0};
    std::atomic<uint64_t> short_frames_{0};
    size_t device_frames_ = 0;  // the card's buffer, in this stream's frames
    bool fresh_ = true;         // the stream was just opened: its queue is still to be primed
    size_t primed_ = 0;         // what put() was last asked to prime the queue to
    std::array<int16_t, 2> last_{};  // the last frame put
    bool started_ = false;
    std::vector<int16_t> silence_;

    std::mutex notes_mutex_;  // last of the locks: taken by the device's thread too
    std::vector<std::string> notes_;
};

// The playback speed for a queue of `smoothed_ms` against `target_ms`: up to
// 0.5% faster when over, slower when under; 0.4% per target's worth of error,
// so 40 ms too much drains in about 10 s.
inline double audio_rate_ratio(double smoothed_ms, double target_ms) {
    if (!std::isfinite(smoothed_ms) || !std::isfinite(target_ms) || target_ms <= 0.0) return 1.0;
    const double err = (smoothed_ms - target_ms) / target_ms;
    return 1.0 + std::clamp(0.004 * err, -0.005, 0.005);
}

// ---- The threads that make sound ----
enum class AudioThread {
    mixer,   // wakes on time and does little: the host's highest priority short of real time (and on Windows the
             // multimedia scheduler's "Pro Audio" class)
    worker,  // makes the sound the mixer waits for (a guest's sound core): above the other threads, below the mixer
};
// For the calling thread. False if the system refused (on Linux without the rights to): it runs on as it was.
bool set_audio_thread_priority(AudioThread role);

// Sleeps until `when`, to within a fraction of a millisecond (on Windows a high-resolution waitable timer: a plain
// sleep there is 1 ms at best, 15.6 ms when the system's timer resolution isn't raised).
void sleep_precisely_until(std::chrono::steady_clock::time_point when);

}  // namespace qilin::host
