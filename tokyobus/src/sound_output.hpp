// The sound's way out: a mixer thread that takes the SPU2's output (SoundSystem::render) 256 frames at a time at
// 48 kHz, paced by the sound card (host/'s AudioPacer, as Ridge Racer 7's mixer is), and hands it to the card
// (host/'s AudioOut) with little queued: the card's request plus one block.
//
// From the settings ([sound]): the volume, stereo or mono (a downmix here, after the game's own mix), silence when
// the player says so (muted) and while the window is in the background (mute_unfocused), the balance and night mode, and the playback device. The PS2 makes stereo only, and host/'s
// AudioOut plays stereo: a 5.1 card gets the stereo as the system spreads it (there is no 5.1 setting; docs/sound.md).
// The pause (pause.hpp): the thread holds before taking a block, after fading the card's queue out, and starts its
// schedule again afterwards.
//
// The card is an AudioSink, so a test runs the thread on a null device (make_null_sink) without SDL.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace tokyobus {
struct Settings;
}

namespace tokyobus::sound {

class AudioSink {
public:
    virtual ~AudioSink() = default;
    // AudioOut::put: `frames` stereo frames; silence first up to `prime_frames` queued.
    virtual void put(const int16_t* left_right, size_t frames, size_t prime_frames) = 0;
    // The card's queue (frames), or nullopt with no device playing (the host's clock alone paces then).
    virtual std::optional<size_t> queued_frames() = 0;
    virtual size_t pull_frames() const = 0;
    virtual void fade_out() = 0;
    // Another playback device from now on ("": the system's default); may take as long as one takes to open.
    virtual void choose_device(const std::string& name) { (void)name; }
    virtual void set_volume(unsigned percent, bool muted) = 0;
    // The balance, -100 (left alone) to 100 (right alone), and night mode (quiet things louder, loud ones held down).
    virtual void set_shape(int balance, bool night) { (void)balance, (void)night; }
    // Since the last call (the mixer's thread): the card's takes, how many found less queued than they take (an
    // underrun: the card played silence or a gap there), and the frames they were short by.
    struct Shortfalls {
        uint32_t pulls = 0, underruns = 0;
        uint64_t short_frames = 0;
    };
    virtual Shortfalls take_shortfalls() { return {}; }
    // The mixer thread's own setup (its priority) and its precise sleep.
    virtual void on_mixer_thread() {}
    virtual void sleep_until(std::chrono::steady_clock::time_point when) { std::this_thread::sleep_until(when); }
};

// A card that plays nothing at the nominal rate: it takes `pull` frames every `pull`/48000 s of the host's clock.
// For tests (and a quiet run): `played` counts what it took, `last` holds the last block put.
struct NullSinkState {
    std::atomic<uint64_t> frames_put{0};
    std::atomic<unsigned> volume{100};
    std::atomic<bool> muted{false};
    std::atomic<int> balance{0};
    std::atomic<bool> night{false};
    std::atomic<int16_t> last_left{0}, last_right{0};
    std::atomic<uint32_t> fades{0}, devices{0};  // (devices chosen)
};
std::unique_ptr<AudioSink> make_null_sink(std::shared_ptr<NullSinkState> state, size_t pull = 512);

// The host's sound card (sound_output_host.cpp; only built with QILIN_HOST): the device by name ("" the default).
std::unique_ptr<AudioSink> make_host_sink(const std::string& device);

struct OutputSettings {
    unsigned volume = 100;    // 0-100
    bool stereo = true;
    bool mute_unfocused = false;
    bool muted = false;
    int balance = 0;  // -100 to 100
    bool night = false;
};
OutputSettings output_settings(const Settings& s);

class SoundOutput {
public:
    static constexpr unsigned kRate = 48000;
    static constexpr size_t kBlock = 256;
    using Source = std::function<void(int16_t* left_right, size_t frames)>;

    // Starts the mixer thread.
    SoundOutput(Source source, std::unique_ptr<AudioSink> sink, OutputSettings settings, std::string device = {});
    ~SoundOutput();  // stops it
    // Asks the mixer to stop: false if it hasn't within `limit` (a thread of the game that waits for the disc holds the sound
    // modules' lock), and then this must be left as it is, as its end would wait for good.
    [[nodiscard]] bool stop_within(std::chrono::milliseconds limit);
    SoundOutput(const SoundOutput&) = delete;
    SoundOutput& operator=(const SoundOutput&) = delete;

    // Any thread (the menu's, the window's).
    void set_settings(const OutputSettings& s);
    // The playback device by its name, taken by the mixer before its next block (after a pause, where there is one).
    void choose_device(const std::string& name) {
        const std::lock_guard lock(device_mutex_);
        if (name == device_) return;
        device_ = name, device_changed_ = true;
    }
    void set_focused(bool focused) { focused_.store(focused, std::memory_order_relaxed); }

    uint64_t blocks() const { return blocks_.load(std::memory_order_relaxed); }

    // How the mixer kept its deadlines since it started, as kernel::stats() counts the vertical blanks (any thread):
    // the card running short (an underrun: a gap in the sound), the mixer waking a millisecond or more after a block
    // was due and the latest, a block taken before the game's sound was ready (forced), and the schedule started again
    // after falling more than 100 ms behind.
    struct Stats {
        uint64_t blocks = 0, card_pulls = 0, underruns = 0, short_frames = 0;
        uint64_t late_wakes = 0, forced = 0, resyncs = 0;
        int64_t latest_ns = 0;
    };
    Stats stats() const;

private:
    void run();

    Source source_;
    std::unique_ptr<AudioSink> sink_;
    std::atomic<unsigned> volume_;
    std::atomic<bool> stereo_, mute_unfocused_, muted_, night_, focused_{true}, stop_{false}, stopped_{false};
    std::atomic<int> balance_;
    std::atomic<uint64_t> blocks_{0};
    std::atomic<uint64_t> card_pulls_{0}, underruns_{0}, short_frames_{0}, late_wakes_{0}, forced_{0}, resyncs_{0};
    std::atomic<int64_t> latest_ns_{0};
    std::mutex device_mutex_;
    std::string device_;
    std::atomic<bool> device_changed_{false};
    std::thread thread_;
};

}  // namespace tokyobus::sound
