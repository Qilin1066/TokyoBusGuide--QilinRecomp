// The host's sound card as the mixer's AudioSink (sound_output.hpp): host/'s AudioOut, paced by the producer.
#include <string>

#include "qilin/host/audio.hpp"
#include "qilin/rt/report.hpp"
#include "sound_output.hpp"

namespace tokyobus::sound {

namespace {

class HostSink final : public AudioSink {
public:
    explicit HostSink(const std::string& device) : out_(SoundOutput::kRate, device) { notes(); }
    void put(const int16_t* lr, size_t frames, size_t prime) override {
        out_.put(lr, frames, prime);
        if (++puts_ % 256 == 0) notes();
    }
    std::optional<size_t> queued_frames() override {
        if (!out_.playing()) return std::nullopt;
        return out_.queued_frames();
    }
    size_t pull_frames() const override { return out_.pull_frames(); }
    void fade_out() override { out_.fade_out(); }
    void choose_device(const std::string& name) override { out_.choose_device(name), notes(); }
    Shortfalls take_shortfalls() override {
        const qilin::host::AudioOut::PacedStats p = out_.take_paced_stats();
        return {p.pulls, p.underruns, p.short_frames};
    }
    void set_volume(unsigned percent, bool muted) override { out_.set_volume(percent, muted); }
    void set_shape(int balance, bool night) override { out_.set_shape({false, night, balance}); }  // (mono: the mixer's own)
    void on_mixer_thread() override {
        if (!qilin::host::set_audio_thread_priority(qilin::host::AudioThread::mixer))
            qilin::rt::log("sound: the system refused the mixer's thread a higher priority; it runs at the usual one");
    }
    void sleep_until(std::chrono::steady_clock::time_point when) override { qilin::host::sleep_precisely_until(when); }

private:
    void notes() {
        for (const std::string& n : out_.take_notes()) qilin::rt::log("%s", n.c_str());
    }
    qilin::host::AudioOut out_;
    uint32_t puts_ = 0;
};

}  // namespace

std::unique_ptr<AudioSink> make_host_sink(const std::string& device) { return std::make_unique<HostSink>(device); }

}  // namespace tokyobus::sound
