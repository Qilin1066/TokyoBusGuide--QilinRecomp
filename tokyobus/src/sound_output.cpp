// The mixer thread (sound_output.hpp).
#include "sound_output.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <system_error>
#include <thread>

#include "dev_clock.hpp"
#include "pause.hpp"
#include "precise_sleep.hpp"
#include "qilin/host/audio_cushion.hpp"
#include "qilin/host/audio_pacer.hpp"
#include "qilin/rt/report.hpp"
#include "settings.hpp"

namespace tokyobus::sound {

namespace {

using Clock = std::chrono::steady_clock;
// The mixer's clock: the host's, TOKYOBUS_SPEED times as fast (dev_clock.hpp), so the sound modules' timers keep pace
// with the machine's; host_time turns one of its times back into the host's, to sleep until.
int64_t now_ns() {
    const int64_t ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
    return clock_speed() == 1.0 ? ns : static_cast<int64_t>(static_cast<double>(ns) * clock_speed());
}
Clock::time_point host_time(int64_t t) {
    const int64_t ns = clock_speed() == 1.0 ? t : static_cast<int64_t>(static_cast<double>(t) / clock_speed());
    return Clock::time_point(std::chrono::duration_cast<Clock::duration>(std::chrono::nanoseconds(ns)));
}

class NullSink final : public AudioSink {
public:
    NullSink(std::shared_ptr<NullSinkState> s, size_t pull) : s_(std::move(s)), pull_(pull), start_(Clock::now()) {}
    void sleep_until(Clock::time_point when) override { sleep_.until(when); }
    void on_mixer_thread() override { raise_mixer_priority(); }
    void put(const int16_t* lr, size_t frames, size_t prime) override {
        drain();
        expecting_ = true;
        queued_ = std::max(queued_ + frames, prime);
        s_->frames_put += frames;
        if (frames) s_->last_left = lr[2 * frames - 2], s_->last_right = lr[2 * frames - 1];
    }
    std::optional<size_t> queued_frames() override {
        drain();
        return queued_;
    }
    size_t pull_frames() const override { return pull_; }
    void fade_out() override {
        drain();
        expecting_ = false;  // (the card running dry in a pause is no underrun)
        ++s_->fades;
    }
    Shortfalls take_shortfalls() override {
        drain();
        const Shortfalls s = short_;
        short_ = {};
        return s;
    }
    void choose_device(const std::string&) override { ++s_->devices; }
    void set_volume(unsigned percent, bool muted) override { s_->volume = percent, s_->muted = muted; }
    void set_shape(int balance, bool night) override { s_->balance = balance, s_->night = night; }

private:
    // The card takes `pull` frames at a time by the clock.
    void drain() {
        auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start_).count();
        if (clock_speed() != 1.0) elapsed = static_cast<decltype(elapsed)>(static_cast<double>(elapsed) * clock_speed());
        // In microseconds: nanoseconds x 48000 wrap 64 bits after 4.4 days (a long headless run), and the card would
        // then stop taking frames, stalling the mixer and the sound modules' timers with it.
        const auto pulls = static_cast<uint64_t>(elapsed) / 1000 * SoundOutput::kRate / pull_ / 1'000'000;
        for (; taken_ < pulls; ++taken_) {
            // Short by more than a resampler's margin while sound was being put, as host/'s AudioOut counts them.
            if (expecting_) {
                ++short_.pulls;
                if (pull_ > queued_ + kMarginFrames) ++short_.underruns, short_.short_frames += pull_ - queued_;
            }
            queued_ = queued_ > pull_ ? queued_ - pull_ : 0;
        }
    }
    static constexpr size_t kMarginFrames = 32;
    bool expecting_ = false;
    Shortfalls short_;
    std::shared_ptr<NullSinkState> s_;
    size_t pull_, queued_ = 0;
    uint64_t taken_ = 0;
    Clock::time_point start_;
    // (The mixer's thread only.) Headless, sleep_until woke 1 ms or more late at nearly every block, so the late-wake
    // count said nothing; to 0.2 ms before the time, then spun out.
    PreciseSleep sleep_{std::chrono::microseconds(200)};
};

double target_for(size_t pull) { return double(pull) / 2 + SoundOutput::kBlock; }

}  // namespace

std::unique_ptr<AudioSink> make_null_sink(std::shared_ptr<NullSinkState> state, size_t pull) {
    return std::make_unique<NullSink>(std::move(state), std::max<size_t>(pull, 1));
}

OutputSettings output_settings(const Settings& s) {
    return {std::min(s.volume, 100u), s.stereo, s.mute_unfocused, s.muted, std::clamp(s.balance, -100, 100), s.night_mode};
}

SoundOutput::SoundOutput(Source source, std::unique_ptr<AudioSink> sink, OutputSettings s, std::string device)
    : source_(std::move(source)), sink_(std::move(sink)), volume_(s.volume), stereo_(s.stereo), mute_unfocused_(s.mute_unfocused),
      muted_(s.muted), night_(s.night), balance_(s.balance), device_(std::move(device)) {
    if (!sink_) qilin::rt::fatal("sound: the mixer was given no output");
    // A system short of threads or memory for a moment: tried again a few times, 20 ms apart and longer. The sound
    // modules' timers run in the mixer, so the game can't go on without it (tbg2 waits for its sound driver for
    // good): still refused, the run stops with the reason (its saves waited for), not std::terminate from here.
    for (int attempt = 0;; ++attempt) {
        try {
            thread_ = std::thread([this] { run(), stopped_ = true; });
            return;
        } catch (const std::system_error& e) {
            if (attempt == 4) qilin::rt::fatal("sound: the mixer's thread can't be started (%s)", e.what());
            qilin::rt::log("sound: the mixer's thread can't be started (%s); trying again", e.what());
            std::this_thread::sleep_for(std::chrono::milliseconds(20 << attempt));
        }
    }
}

SoundOutput::Stats SoundOutput::stats() const {
    Stats s;
    s.blocks = blocks_.load(std::memory_order_relaxed);
    s.card_pulls = card_pulls_.load(std::memory_order_relaxed);
    s.underruns = underruns_.load(std::memory_order_relaxed);
    s.short_frames = short_frames_.load(std::memory_order_relaxed);
    s.late_wakes = late_wakes_.load(std::memory_order_relaxed);
    s.forced = forced_.load(std::memory_order_relaxed);
    s.resyncs = resyncs_.load(std::memory_order_relaxed);
    s.latest_ns = latest_ns_.load(std::memory_order_relaxed);
    return s;
}

SoundOutput::~SoundOutput() {
    stop_ = true;
    thread_.join();
}

bool SoundOutput::stop_within(std::chrono::milliseconds limit) {
    stop_ = true;
    for (const auto until = Clock::now() + limit; !stopped_ && Clock::now() < until;) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return stopped_;
}

void SoundOutput::set_settings(const OutputSettings& s) {
    volume_ = std::min(s.volume, 100u);
    stereo_ = s.stereo;
    mute_unfocused_ = s.mute_unfocused;
    muted_ = s.muted, night_ = s.night;
    balance_ = std::clamp(s.balance, -100, 100);
}

void SoundOutput::run() {
    sink_->on_mixer_thread();
    size_t pull = sink_->pull_frames();
    qilin::host::AudioPacer::Config config;
    config.period_ns = int64_t{1'000'000'000} * kBlock / kRate;
    config.block_frames = kBlock;
    config.target_frames = target_for(pull);
    qilin::host::AudioPacer pacer(config);
    qilin::rt::log("sound: out at %u Hz in blocks of %zu; the card takes %zu frames at a time; %.0f frames (%.1f ms) kept queued",
                   kRate, kBlock, pull, config.target_frames, config.target_frames * 1000.0 / kRate);
    std::array<int16_t, kBlock * 2> block{};
    unsigned volume = ~0u;
    bool muted = false, prime = true, night = false;
    int balance = 0;
    qilin::host::AudioCushion cushion;  // (more kept queued while the card keeps running dry)
    int cushion_ms = 0;
    pacer.reset(now_ns());
    const int64_t started = now_ns();
    const bool times = [] {
        const char* e = std::getenv("TOKYOBUS_IOP_TIMES");
        return e && *e && *e != '0';
    }();
    while (!stop_.load(std::memory_order_relaxed)) {
        if (pause_requested()) {
            sink_->fade_out();
            // Held here (in none of the game's code, no lock held) until the pause ends: end a pause before
            // destroying the output.
            if (hold_while_paused(HoldPoint::sound)) {
                pacer.reset(now_ns());
                prime = true;
            }
            continue;
        }
        if (device_changed_.exchange(false)) {
            std::string name;
            {
                const std::lock_guard lock(device_mutex_);
                name = device_;
            }
            sink_->choose_device(name);
        }
        const auto step = pacer.step(now_ns(), true);  // the SPU2 is always ready: it is computed on demand
        if (step.kind == qilin::host::AudioPacer::Step::Kind::wait) {
            // At most 10 ms at a time, so a stop is noticed.
            const int64_t until = std::min(step.until, now_ns() + 10'000'000);
            sink_->sleep_until(host_time(until));
            continue;
        }
        const unsigned v = volume_.load(std::memory_order_relaxed);
        const bool m = muted_.load(std::memory_order_relaxed) || (mute_unfocused_.load(std::memory_order_relaxed) && !focused_.load(std::memory_order_relaxed));
        if (v != volume || m != muted) volume = v, muted = m, sink_->set_volume(volume, muted);
        const int b = balance_.load(std::memory_order_relaxed);
        const bool at_night = night_.load(std::memory_order_relaxed);
        if (b != balance || at_night != night) balance = b, night = at_night, sink_->set_shape(balance, night);
        if (times) {
            // (TOKYOBUS_IOP_TIMES: a block that took 3 ms or more to make, the sound lock's wait included.)
            const auto t0 = Clock::now();
            source_(block.data(), kBlock);
            if (const auto took = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - t0).count(); took >= 3000)
                qilin::rt::log("sound: %.3f s into the mixer's run a block took %.2f ms (host) to make",
                               static_cast<double>(now_ns() - started) / 1e9, static_cast<double>(took) / 1e3);
        } else {
            source_(block.data(), kBlock);
        }
        if (!stereo_.load(std::memory_order_relaxed))
            for (size_t i = 0; i < kBlock; ++i) {
                const auto mono = static_cast<int16_t>((int32_t(block[2 * i]) + block[2 * i + 1]) / 2);
                block[2 * i] = block[2 * i + 1] = mono;
            }
        sink_->put(block.data(), kBlock, prime ? static_cast<size_t>(config.target_frames) : 0);
        ++blocks_;
        std::optional<double> queued;
        if (const auto q = sink_->queued_frames()) queued = static_cast<double>(*q);
        prime = pacer.taken(now_ns(), step.forced, queued);
        // The deadlines kept (stats()): the pacer's and the card's counts since the last block, added up.
        const qilin::host::AudioPacer::Stats ps = pacer.take_stats();
        const AudioSink::Shortfalls sf = sink_->take_shortfalls();
        late_wakes_.fetch_add(ps.late_wakes, std::memory_order_relaxed);
        forced_.fetch_add(ps.forced, std::memory_order_relaxed);
        resyncs_.fetch_add(ps.resyncs, std::memory_order_relaxed);
        if (ps.max_late_ns > latest_ns_.load(std::memory_order_relaxed)) latest_ns_.store(ps.max_late_ns, std::memory_order_relaxed);
        // (TOKYOBUS_IOP_TIMES, a development aid: when, beside the IOP's long calls and the late vertical blanks.)
        if (times && (sf.underruns || ps.max_late_ns >= 5'000'000))
            qilin::rt::log("sound: %.3f s into the mixer's run it woke %.2f ms late; the card ran short %u times (%llu frames)",
                           static_cast<double>(now_ns() - started) / 1e9, static_cast<double>(ps.max_late_ns) / 1e6, sf.underruns,
                           static_cast<unsigned long long>(sf.short_frames));
        card_pulls_.fetch_add(sf.pulls, std::memory_order_relaxed);
        underruns_.fetch_add(sf.underruns, std::memory_order_relaxed);
        short_frames_.fetch_add(sf.short_frames, std::memory_order_relaxed);
        const auto ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count());
        if (sf.underruns) cushion.dry(ms, static_cast<double>(ps.max_late_ns) / 1e6);
        const int more = cushion.ms(ms);
        if (more != cushion_ms) qilin::rt::log("sound: %d ms more kept queued%s", more, more > cushion_ms ? " (the card keeps running dry)" : " (calm again)");
        const size_t now_pull = sink_->pull_frames();
        if (more != cushion_ms || now_pull > pull + 32 || now_pull + 32 < pull) {
            if (more == cushion_ms) pull = now_pull;
            cushion_ms = more;
            config.target_frames = target_for(pull) + static_cast<double>(cushion_ms) * kRate / 1000.0;
            pacer.set_target_frames(config.target_frames);
        }
    }
}

}  // namespace tokyobus::sound
