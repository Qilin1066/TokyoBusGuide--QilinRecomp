#include "qilin/host/audio.hpp"
#include "qilin/host/device_names.hpp"
#include "qilin/host/vulkan.hpp"  // die

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <utility>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(__ANDROID__)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "qilin/host/thread_priority.hpp"
#endif

namespace qilin::host {

namespace {
// Through the host's fatal path (vulkan.hpp), so the program's own handler has it too.
// SDL holds this recursive lock while calling feed(). Public methods take
// the lifecycle mutex before this lock; callbacks never take that mutex.
struct StreamLock {
    SDL_AudioStream* stream;
    explicit StreamLock(SDL_AudioStream* s) : stream(SDL_LockAudioStream(s) ? s : nullptr) {}
    ~StreamLock() { if (stream) SDL_UnlockAudioStream(stream); }
    explicit operator bool() const { return stream != nullptr; }
};
// The device `stream` plays on, as it is now. While playing only from its own callback, which has the device
// (playing_device.hpp).
PlayingDevice::Format device_of(SDL_AudioStream* stream) {
    SDL_AudioSpec spec{};
    int frames = 0;
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(stream), &spec, &frames)) return {};
    return {spec.freq, frames, spec.channels};
}
size_t frames_of(double ms, unsigned rate) { return static_cast<size_t>(ms * double(rate) / 1000.0); }
constexpr size_t kMaxNotes = 64;  // kept for take_notes: the oldest go past this
// SDL's subsystems are counted, not guarded: the menu listing the devices on one thread while the
// mixer's opened or closed its own on another could end the one the other had just begun.
std::mutex& audio_subsystem() {
    static std::mutex m;
    return m;
}
}  // namespace

namespace {
// SDL_EVENT_AUDIO_DEVICE_REMOVED for the device a stream plays on. SDL keeps a removed device's
// streams going (a "zombie" that takes the sound and drops it) and says so only with this event,
// which may come on any thread: here it only sets a flag, read by ready() under device_mutex_.
bool SDLCALL removal_watch(void* self, SDL_Event* event) {
    if (event->type == SDL_EVENT_AUDIO_DEVICE_REMOVED && !event->adevice.recording) {
        auto* out = static_cast<AudioOut*>(self);
        out->device_removed(event->adevice.which);
    }
    return true;
}
}  // namespace

void AudioOut::device_removed(uint32_t which) {
    if (which != 0 && which == stream_device_.load(std::memory_order_acquire)) removed_.store(true, std::memory_order_release);
}

AudioOut::AudioOut(std::string device, unsigned initial_rate) : device_(std::move(device)), paced_rate_(initial_rate), requested_rate_(initial_rate), rate_(initial_rate) {
    if (rate_ == 0 || rate_ > 192000) die("invalid initial sample rate %u", rate_);
    (void)SDL_AddEventWatch(removal_watch, this);
    const std::lock_guard lock(device_mutex_);
    (void)try_open();
}

std::vector<std::string> AudioOut::playback_devices() {
    std::vector<std::string> names;
    const std::lock_guard subsystem(audio_subsystem());
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return names;
    int n = 0;
    if (SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n)) {
        for (int i = 0; i < n; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]); name && *name) names.emplace_back(name);
        SDL_free(ids);
    }
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return numbered_names(std::move(names));
}

void AudioOut::note(std::string text) {
    const std::lock_guard lock(notes_mutex_);
    if (notes_.size() >= kMaxNotes) notes_.erase(notes_.begin());
    notes_.push_back(std::move(text));
}

std::vector<std::string> AudioOut::take_notes() {
    const std::lock_guard lock(notes_mutex_);
    return std::exchange(notes_, {});
}

void AudioOut::close() {
    // The callback never takes device_mutex_, so joining it here cannot
    // invert the public-method lock order (device mutex -> SDL stream).
    callback_stream_.store(nullptr, std::memory_order_release);
    stream_device_.store(0, std::memory_order_release);
    if (stream_) SDL_DestroyAudioStream(stream_);
    stream_ = nullptr;
    using_.clear();
    started_ = false;
    mode_ = QueueMode::idle;
    expecting_.store(false, std::memory_order_relaxed);
    last_pull_.store(0, std::memory_order_relaxed);
    device_frames_ = 0;
    queue_.clear();
    if (audio_initialized_) {
        const std::lock_guard subsystem(audio_subsystem());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    audio_initialized_ = false;
}

void AudioOut::unavailable(const char* reason) {
    if (!warned_)
        note(std::string("sound: ") + reason + " (" + SDL_GetError() +
             "): the game goes on without sound, and it is tried again every second");
    warned_ = true;
    open_failures_.fetch_add(1, std::memory_order_relaxed);
    retry_at_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
}

void AudioOut::mark_failed(const char* reason) {
    // SDL errors are thread-local: report them on the callback/producer that
    // saw the failure, before the next producer schedules reopening.
    if (!failed_.exchange(true, std::memory_order_acq_rel))
        note(std::string("sound: the stream failed: ") + reason + ": " + SDL_GetError());
}

// The stream is no use any more (a call of SDL's failed on it): closed, and
// another opened at once, on the system's default if this one's device was
// chosen by name.
void AudioOut::lost(const char* why, bool with_sdl_error) {
    const std::string detail = with_sdl_error ? std::string(" (") + SDL_GetError() + ")" : std::string();
    note("sound: " + (using_.empty() ? std::string("the output") : "\"" + using_ + "\"") + " " + why + detail +
         ": opening the system's default device");
    fallback_ = !using_.empty();
    close();
    warned_ = true;  // (so that playing again is said too)
    retry_at_ = {};
}

// The device of that name as playback_devices lists it, then any other the system calls the same.
static std::vector<SDL_AudioDeviceID> playback_candidates(const std::string& wanted) {
    std::vector<SDL_AudioDeviceID> candidates, all;
    std::vector<std::string> names;
    int n = 0;
    if (SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n)) {
        for (int i = 0; i < n; ++i)
            if (const char* name = SDL_GetAudioDeviceName(ids[i]); name && *name) all.push_back(ids[i]), names.emplace_back(name);
        SDL_free(ids);
    }
    const std::vector<std::string> listed = numbered_names(names);
    for (size_t i = 0; i < all.size(); ++i)
        if (listed[i] == wanted) candidates.push_back(all[i]);
    for (size_t i = 0; i < all.size(); ++i)
        if (names[i] == wanted && std::ranges::find(candidates, all[i]) == candidates.end()) candidates.push_back(all[i]);
    return candidates;
}

SDL_AudioStream* AudioOut::start_stream(uint32_t output) {
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, static_cast<int>(requested_rate_)};
    const auto callback = [](void* self, SDL_AudioStream* stream, int additional, int total) {
        static_cast<AudioOut*>(self)->feed(stream, additional, total);
    };
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(output, &spec, callback, this);
    if (!stream) return nullptr;
    if (paused_ || SDL_ResumeAudioStreamDevice(stream)) return stream;

    // Destroying the rejected stream can overwrite SDL's opening error.
    const std::string error = SDL_GetError();
    SDL_DestroyAudioStream(stream);
    SDL_SetError("%s", error.c_str());
    return nullptr;
}

void AudioOut::adopt_stream(SDL_AudioStream* replacement) {
    // Keep the old device active until the replacement has started. Its
    // callback must finish before resetting the shared sample queue.
    callback_stream_.store(nullptr, std::memory_order_release);
    if (stream_) SDL_DestroyAudioStream(stream_);
    stream_ = replacement;
    stream_device_.store(SDL_GetAudioStreamDevice(stream_), std::memory_order_release);
    removed_.store(false, std::memory_order_release);
    rate_ = requested_rate_;
    mode_ = QueueMode::idle;
    started_ = false;
    fresh_ = true;
    expecting_.store(false, std::memory_order_relaxed);
    queue_.clear();
    device_period_ms_ = 0;
    device_frames_ = 0;
    device_rate_ = 0;
    const PlayingDevice::Format card = device_of(stream_);  // (just opened)
    card_.set(card);
    if (card.known()) {
        device_period_ms_ = double(card.frames) * 1000.0 / double(card.rate);
        device_rate_ = test_device_rate_ ? test_device_rate_ : static_cast<unsigned>(card.rate);
        // The card's buffer, in this stream's frames: what it takes at a time until it has said (pull_frames).
        device_frames_ = static_cast<size_t>(std::llround(double(card.frames) * double(rate_) / double(card.rate)));
    }
    band_limit_.set(rate_, device_rate_);
    shaper_.set_rate(rate_);
    edges_.set_rate(rate_);
    dry_ = false;
    band_limit_.reset();
    last_pull_.store(0, std::memory_order_relaxed);
    base_target_ms_ = std::max(kTargetMs, 2.0 * device_period_ms_ + 10.0);
    target_ms_ = base_target_ms_ + cushion_shown_.load(std::memory_order_relaxed);
    last_push_ms_ = 0;
    smoothed_ms_ = target_ms_;
    ratio_ = 1;
    ratio_ppm_.store(1000000, std::memory_order_relaxed);
    queue_.set_limits(frames_of(target_ms_, rate_), frames_of(2.0 * target_ms_, rate_));
    failed_.store(false, std::memory_order_release);
    silent_ = 0;
    checked_ns_ = SDL_GetTicksNS();
    preferred_probe_ns_ = checked_ns_ + 1'000'000'000;
    feeds_seen_ = feeds_.load(std::memory_order_relaxed);
    callback_stream_.store(stream_, std::memory_order_release);
}

void AudioOut::try_preferred_device() {
    if (device_.empty() || !using_.empty() || paused_) return;
    const uint64_t now = SDL_GetTicksNS();
    if (now < preferred_probe_ns_) return;
    // One that is there and won't start (another program holds it for itself) is asked again after 1,
    // 2, 4 ... 30 s: each try can hold the sound up for a moment. One that isn't there, every second.
    const auto candidates = playback_candidates(device_);
    if (candidates.empty()) preferred_backoff_ = std::chrono::seconds(1);
    preferred_probe_ns_ = now + static_cast<uint64_t>(preferred_backoff_.count());
    if (!candidates.empty()) preferred_backoff_ = std::min<std::chrono::nanoseconds>(preferred_backoff_ * 2, std::chrono::seconds(30));
    for (const auto id : candidates) {
        if (SDL_AudioStream* replacement = start_stream(id)) {
            adopt_stream(replacement);
            preferred_backoff_ = std::chrono::seconds(1);
            using_ = device_;
            device_missing_ = false;
            note("sound: returned to the preferred output " + using_);
            return;
        }
    }
}

void AudioOut::choose_device(const std::string& name) {
    const std::lock_guard lock(device_mutex_);
    if (name == device_) return;
    device_ = name;
    device_missing_ = fallback_ = false;
    preferred_backoff_ = std::chrono::seconds(1);
    preferred_probe_ns_ = 0;
    retry_at_ = {};
    if (!stream_ || paused_) {
        // (Nothing plays: ready() opens what is asked for now; one opened before the pause is let go.)
        if (stream_) close();
        return;
    }
    if (name.empty()) {
        if (using_.empty()) return;
        SDL_AudioStream* const replacement = start_stream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
        if (!replacement) {
            note(std::string("sound: the system's default device can't be started (") + SDL_GetError() + "): \"" + using_ + "\" plays on");
            return;
        }
        adopt_stream(replacement);
        using_.clear();
        note("sound: on the system's default device");
        return;
    }
    using_.clear();  // (what plays now isn't the one asked for: try_preferred_device)
    try_preferred_device();
    if (using_.empty()) note("sound: the playback device \"" + name + "\" can't be played on now: it is taken as soon as it can");
}

bool AudioOut::try_open() {
    if (std::chrono::steady_clock::now() < retry_at_) return false;
#ifdef QILIN_APP_TITLE
    SDL_SetHint(SDL_HINT_APP_NAME, QILIN_APP_TITLE);  // the stream's name in the system's volume mixer
#endif
    {
        const std::lock_guard subsystem(audio_subsystem());
        audio_initialized_ = SDL_InitSubSystem(SDL_INIT_AUDIO);
    }
    if (!audio_initialized_) { unavailable("SDL's sound can't start"); return false; }
    // SDL follows the system's default playback device when no named device is in use.
    using_.clear();
    // Prefer the default after a named device failed, but try the named
    // device again if the system still has no usable default.
    SDL_AudioStream* stream = fallback_ ? start_stream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) : nullptr;
    if (!stream && !device_.empty()) {
        const auto choices = playback_candidates(device_);
        for (const auto id : choices) {
            if ((stream = start_stream(id))) {
                using_ = device_;
                device_missing_ = false;
                break;
            }
        }
        if (!stream && !fallback_) {
            if (!choices.empty())
                note("sound: can't start the requested output: " + device_ + ": " + SDL_GetError() + " (trying the default)");
            else if (!device_missing_) {
                note("sound: the playback device \"" + device_ + "\" isn't there: the system's default instead");
                device_missing_ = true;
            }
        }
    }
    if (!stream && !fallback_) stream = start_stream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
    if (!stream) {
        unavailable("there is no usable sound output device");
        close();
        return false;
    }
    // Keep a fallback pending until a replacement actually starts.
    fallback_ = false;
    adopt_stream(stream);
    if (warned_) {
        note("sound: playing again, on " + (using_.empty() ? std::string("the system's default device") : "\"" + using_ + "\""));
        recoveries_.fetch_add(1, std::memory_order_relaxed);
        warned_ = false;
    }
    return true;
}

AudioOut::~AudioOut() {
    SDL_RemoveEventWatch(removal_watch, this);
    const std::lock_guard lock(device_mutex_);
    close();
}

// A device that was unplugged or lost (a Bluetooth headset gone, a USB card
// pulled, the driver restarted): SDL moves a stream on the default device by
// itself, but one on a device chosen by name stays on the lost device, which
// SDL keeps taking sound (and dropping it) and reports only with an event
// (removal_watch); a device whose callback has stopped for a second is lost
// too. Here it moves to the system's default (Mario Kart: Double Dash's), and
// back to the chosen one when it returns; nothing stops the game.
void AudioOut::check_alive() {
    if (removed_.exchange(false, std::memory_order_acq_rel)) {
        lost("was disconnected", false);
        if (!try_open()) note("sound: no replacement could be opened; silent until one can be");
        return;
    }
    const uint64_t now = SDL_GetTicksNS();
    if (now - checked_ns_ < 500'000'000) return;
    const uint64_t since = now - checked_ns_;
    checked_ns_ = now;
    const uint64_t feeds = feeds_.load(std::memory_order_relaxed);
    const bool moved = feeds != feeds_seen_;
    feeds_seen_ = feeds;
    // A long time since the last look: this thread didn't run either (the game paused, the PC
    // asleep): not the device's fault. No stream: one is opened again each second. Paused
    // (set_paused, an iPad app in the background): it isn't asked to play.
    if (moved || since > 2'000'000'000 || !stream_ || paused_) {
        silent_ = 0;
        if (moved && stream_ && !paused_) follow_device_period();
        return;
    }
    if (++silent_ < (using_.empty() ? kSilentLooksOnDefault : kSilentLooks)) return;
    lost("stopped taking sound (unplugged?)", false);
    if (!try_open()) note("sound: no replacement could be opened; silent until one can be");
}

// SDL can migrate the default stream without an outage. The new device
// may take bigger pieces of sound, so update its queue limits in place.
void AudioOut::follow_device_period() {
    const PlayingDevice::Format card = card_.get();
    if (!card.known()) return;
    const double period = double(card.frames) * 1000.0 / double(card.rate);
    const size_t frames = static_cast<size_t>(std::llround(double(card.frames) * double(rate_) / double(card.rate)));
    // (The rate too: a Bluetooth headset whose microphone comes into use changes it, its pieces as long as before.)
    const unsigned device_rate = test_device_rate_ ? test_device_rate_ : static_cast<unsigned>(card.rate);
    if (frames == device_frames_ && period == device_period_ms_ && device_rate == device_rate_) return;
    const StreamLock lock(stream_);
    if (!lock) {
        mark_failed("cannot lock the audio stream");
        return;
    }
    device_rate_ = device_rate;
    band_limit_.set(rate_, device_rate_);
    shaper_.set_rate(rate_);
    if (frames == device_frames_ && period == device_period_ms_) return;
    const size_t queued = queue_.size();
    device_period_ms_ = period;
    device_frames_ = frames;
    base_target_ms_ = std::max(kTargetMs, 2.0 * period + 10.0);
    target_ms_ = base_target_ms_ + cushion_shown_.load(std::memory_order_relaxed);
    queue_.set_limits(frames_of(target_ms_, rate_), frames_of(2.0 * target_ms_, rate_));
    if (const size_t dropped = queued - queue_.size()) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        dropped_us_.fetch_add(static_cast<uint64_t>(double(dropped) * 1e6 / double(rate_)), std::memory_order_relaxed);
    }
    // Retune toward the new queue size using fresh measurements.
    smoothed_ms_ = target_ms_;
}

bool AudioOut::ready() {
    if (failed_.exchange(false, std::memory_order_acq_rel) && stream_) lost("failed", false);
    if (stream_) check_alive();
    if (stream_ && failed_.exchange(false, std::memory_order_acq_rel)) lost("failed", false);
    if (!stream_) (void)try_open();
    if (stream_) try_preferred_device();
    return stream_ != nullptr;
}


// What the cushion adds now, taken up by the queue: longer by its steering or at the dry moment.
void AudioOut::set_target(uint64_t now_ms) {
    const int cushion = cushion_.ms(now_ms);
    if (cushion == cushion_shown_.load(std::memory_order_relaxed)) return;
    cushion_shown_.store(cushion, std::memory_order_relaxed);
    target_ms_ = base_target_ms_ + cushion;
    queue_.set_limits(frames_of(target_ms_, rate_), frames_of(2.0 * target_ms_, rate_));
}

std::string AudioOut::keep_playing() {
    {
        const std::lock_guard lock(device_mutex_);
        (void)ready();
    }
    std::string text;
    for (const std::string& n : take_notes()) text += (text.empty() ? "" : "\n") + n;
    return text;
}

void AudioOut::stop_device_for_test() {
    const std::lock_guard lock(device_mutex_);
    if (stream_) SDL_PauseAudioStreamDevice(stream_);
}

void AudioOut::take_device_rate_for_test(unsigned rate) {
    const std::lock_guard lock(device_mutex_);
    test_device_rate_ = rate;
    if (stream_) follow_device_period();
}

bool AudioOut::playing() const {
    const std::lock_guard lock(device_mutex_);
    return stream_ != nullptr;
}

std::string AudioOut::device() const {
    const std::lock_guard lock(device_mutex_);
    return using_;
}

bool AudioOut::give(SDL_AudioStream* stream, const int16_t* lr, size_t frames) {
    if (!band_limit_.idle()) {
        limited_.resize(std::max(limited_.size(), frames * 2));
        band_limit_.process(lr, limited_.data(), frames);
        lr = limited_.data();
    }
    if (const unsigned shape = shape_.load(std::memory_order_relaxed), volume = volume_.load(std::memory_order_relaxed);
        shape != applied_shape_ || volume != applied_volume_) {
        applied_shape_ = shape, applied_volume_ = volume;
        shaper_.set({.mono = (shape & 256u) != 0, .night = (shape & 512u) != 0, .balance = int(shape & 255u) - 100, .volume = float(volume) / 100.0f});
    }
    if (!shaper_.idle()) {
        if (lr != limited_.data()) {
            limited_.resize(std::max(limited_.size(), frames * 2));
            std::copy_n(lr, frames * 2, limited_.data());
        }
        shaper_.process(limited_.data(), frames);
        lr = limited_.data();
    }
    return SDL_PutAudioStreamData(stream, lr, static_cast<int>(frames * 4));
}

// The device's thread, with the stream locked: SDL takes `total` bytes of
// the stream's own format, `additional` more than it has queued.
void AudioOut::feed(SDL_AudioStream* stream, int additional, int total) {
    if (callback_stream_.load(std::memory_order_acquire) != stream) return;
    feeds_.fetch_add(1, std::memory_order_relaxed);  // (alive: check_alive)
    card_.set(device_of(stream));
    // put()'s side: the card's request, and whether the queue was short of it by more than the resampler's
    // margin (a few frames, when the card's rate differs) while sound was being put.
    constexpr int kFrameBytes = 4, kMarginFrames = 32;
    pulls_.fetch_add(1, std::memory_order_relaxed);
    if (total > 0) last_pull_.store(static_cast<uint32_t>(total / kFrameBytes), std::memory_order_relaxed);
    if (expecting_.load(std::memory_order_relaxed)) {
        const int queued = SDL_GetAudioStreamQueued(stream);
        if (queued >= 0 && total - queued > kMarginFrames * kFrameBytes) {
            underruns_.fetch_add(1, std::memory_order_relaxed);
            short_frames_.fetch_add(static_cast<uint64_t>((total - queued) / kFrameBytes), std::memory_order_relaxed);
        }
    }
    // push()'s: what SDL needs more, from the queue.
    if (additional <= 0) return;
    const size_t frames = std::min((static_cast<size_t>(additional) + 3) / 4,
                                   static_cast<size_t>(std::numeric_limits<int>::max()) / 4);
    callbacks_.fetch_add(1, std::memory_order_relaxed);
    if (mode_ == QueueMode::paced) return;  // The paced producer owns this stream's queue.
    bool ran_dry, submitted = true;
    queue_.drain(frames, ran_dry, [&](const int16_t* samples, size_t count) {
        edged_.assign(samples, samples + count * 2);
        edges_.play(edged_.data(), count);
        if (submitted) submitted = give(stream, edged_.data(), count);
    });
    if (ran_dry) {
        if (edges_.fall(edged_) && submitted) submitted = give(stream, edged_.data(), edged_.size() / 2);
        dry_ = true;  // (why, the next push knows: it has the stream's lock too)
    }
    if (!submitted) mark_failed("cannot queue samples");
}

bool AudioOut::switch_mode(QueueMode mode) {
    if (mode == mode_) return true;
    if (mode_ != QueueMode::idle) {
        if (!SDL_ClearAudioStream(stream_)) { mark_failed("cannot discard the previous queue"); return false; }
        if (!SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f)) { mark_failed("cannot reset rate correction"); return false; }
        queue_.clear();
        band_limit_.reset();
        edges_.reset();
        dry_ = false;
        smoothed_ms_ = target_ms_;
        ratio_ = 1.0;
        ratio_ppm_.store(1000000, std::memory_order_relaxed);
        expecting_.store(false, std::memory_order_relaxed);
        started_ = false;
        fresh_ = true;
    }
    mode_ = mode;
    return true;
}

bool AudioOut::set_stream_rate(unsigned rate) {
    if (rate == rate_) return true;
    if (!SDL_ClearAudioStream(stream_)) { mark_failed("cannot clear old samples"); return false; }
    smoothed_ms_ = target_ms_;
    const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, static_cast<int>(rate)};
    if (!SDL_SetAudioStreamFormat(stream_, &spec, nullptr)) { mark_failed("cannot change format"); return false; }
    if (!SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f)) { mark_failed("cannot reset rate correction"); return false; }
    ratio_ = 1.0;
    ratio_ppm_.store(1000000, std::memory_order_relaxed);
    rate_ = rate;
    band_limit_.set(rate_, device_rate_);
    shaper_.set_rate(rate_);
    edges_.set_rate(rate_);
    device_frames_ = static_cast<size_t>(std::llround(device_period_ms_ * double(rate) / 1000.0));
    last_pull_.store(0, std::memory_order_relaxed);
    queue_.clear();
    queue_.set_limits(frames_of(target_ms_, rate_), frames_of(2.0 * target_ms_, rate_));
    return true;
}

void AudioOut::push(const int16_t* lr, size_t frames, unsigned rate) {
    if (!frames) return;
    // (The caller's mistake, not SDL's: SDL's last error would be another's.)
    if (!lr || rate == 0 || rate > 192000 || frames > size_t(std::numeric_limits<int>::max()) / 4)
        die("sound: an invalid buffer to play (%s, %zu frames at %u Hz)", lr ? "samples" : "no samples", frames, rate);
    const std::lock_guard device_lock(device_mutex_);
    requested_rate_ = rate;
    if (paused_) return;
    if (!ready()) {
        outage_us_.fetch_add(static_cast<uint64_t>(double(frames) * 1e6 / double(rate)), std::memory_order_relaxed);
        return;
    }
    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        mark_failed("cannot lock the audio stream");
        return;
    }
    if (!switch_mode(QueueMode::pushing)) return;
    fresh_ = false;
    const uint64_t now_ms = SDL_GetTicks();
    const bool rested = resting_.exchange(false, std::memory_order_relaxed);
    if (std::exchange(dry_, false) && !rested && last_push_ms_) {
        const double waited = double(now_ms - last_push_ms_);
        if (waited > AudioCushion::kStallMs) {
            stalls_.fetch_add(1, std::memory_order_relaxed);
            uint32_t most = stall_most_ms_.load(std::memory_order_relaxed);
            while (waited > most && !stall_most_ms_.compare_exchange_weak(most, static_cast<uint32_t>(waited), std::memory_order_relaxed)) {}
        } else {
            empty_.fetch_add(1, std::memory_order_relaxed);
            (waited > target_ms_ / 2 ? late_ : card_short_).fetch_add(1, std::memory_order_relaxed);
            (void)cushion_.dry(now_ms, waited);
        }
    }
    last_push_ms_ = now_ms;
    set_target(last_push_ms_);
    size_t before, dropped;
    {
        if (!set_stream_rate(rate)) return;
        before = queue_.size();
        dropped = queue_.push(lr, frames);
    }
    if (dropped) {
        dropped_.fetch_add(1, std::memory_order_relaxed);
        dropped_us_.fetch_add(static_cast<uint64_t>(double(dropped) * 1e6 / double(rate)), std::memory_order_relaxed);
        smoothed_ms_ = target_ms_;
    }
    const double ms = double(before) * 1000.0 / double(rate);
    // Smoothed over about 50 pushes (a quarter second at 5 ms each): the drift is slow.
    smoothed_ms_ += ((dropped ? target_ms_ : ms) - smoothed_ms_) * 0.02;
    const double ratio = audio_rate_ratio(smoothed_ms_, target_ms_);
    if (std::fabs(ratio - ratio_) >= 0.0001) {  // SDL rebuilds its resampler: not for every push
        if (!SDL_SetAudioStreamFrequencyRatio(stream_, static_cast<float>(ratio))) { mark_failed("cannot change rate correction"); return; }
        ratio_ = ratio;
        ratio_ppm_.store(static_cast<uint32_t>(std::lround(ratio * 1e6)), std::memory_order_relaxed);
    }
    const auto us = static_cast<uint32_t>(ms * 1000.0);
    sum_us_.fetch_add(us, std::memory_order_relaxed);
    pushes_.fetch_add(1, std::memory_order_relaxed);
    uint32_t m = max_us_.load(std::memory_order_relaxed);
    while (us > m && !max_us_.compare_exchange_weak(m, us, std::memory_order_relaxed)) {}
}

void AudioOut::set_shape(const AudioShape& s) {
    shape_.store(unsigned(std::clamp(s.balance, -100, 100) + 100) | (s.mono ? 256u : 0u) | (s.night ? 512u : 0u), std::memory_order_relaxed);
}

void AudioOut::set_volume(unsigned percent, bool muted) {
    // (Called with every picture, on its thread: nothing is waited for. give() goes there over 10 ms: set on
    // the stream at once, as it was, the volume and the mute clicked.)
    volume_.store(muted ? 0u : std::min(percent, 100u), std::memory_order_relaxed);
}

void AudioOut::set_paused(bool paused) {
    const std::lock_guard device_lock(device_mutex_);
    if (paused == paused_) return;
    paused_ = paused;  // a replacement opens in the same state
    silent_ = 0;
    checked_ns_ = SDL_GetTicksNS();
    feeds_seen_ = feeds_.load(std::memory_order_relaxed);
    if (!stream_ || (!paused && failed_.load(std::memory_order_acquire))) return;
    if (!paused) {
        follow_device_period();
        if (failed_.load(std::memory_order_acquire)) return;
    }
    if (!(paused ? SDL_PauseAudioStreamDevice(stream_) : SDL_ResumeAudioStreamDevice(stream_))) {
        if (paused) mark_failed("cannot pause the device");
        else mark_failed("cannot resume the device");
    }
    if (!paused) return;

    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        mark_failed("cannot lock the audio stream");
        return;
    }
    // A resumed game starts with fresh samples, including the SDL buffer.
    queue_.clear();
    band_limit_.reset();
    edges_.reset();
    dry_ = false;
    last_push_ms_ = 0;
    smoothed_ms_ = target_ms_;
    ratio_ = 1.0;
    ratio_ppm_.store(1000000, std::memory_order_relaxed);
    expecting_.store(false, std::memory_order_relaxed);
    last_pull_.store(0, std::memory_order_relaxed);
    started_ = false;
    fresh_ = true;
    if (!SDL_ClearAudioStream(stream_)) mark_failed("cannot clear audio on pause");
    if (!SDL_SetAudioStreamFrequencyRatio(stream_, 1.0f)) mark_failed("cannot reset playback speed on pause");
}

AudioOut::Stats AudioOut::take_stats() {
    const std::lock_guard device_lock(device_mutex_);
    Stats s;
    s.open_failures = open_failures_.exchange(0, std::memory_order_relaxed);
    s.recoveries = recoveries_.exchange(0, std::memory_order_relaxed);
    s.outage_ms = double(outage_us_.exchange(0, std::memory_order_relaxed)) / 1000.0;
    s.pushes = pushes_.exchange(0, std::memory_order_relaxed);
    const uint64_t sum = sum_us_.exchange(0, std::memory_order_relaxed);
    s.average_ms = s.pushes ? double(sum) / double(s.pushes) / 1000.0 : 0;
    s.max_ms = max_us_.exchange(0, std::memory_order_relaxed) / 1000.0;
    s.empty = empty_.exchange(0, std::memory_order_relaxed);
    s.late = late_.exchange(0, std::memory_order_relaxed);
    s.card = card_short_.exchange(0, std::memory_order_relaxed);
    s.stalls = stalls_.exchange(0, std::memory_order_relaxed);
    s.stall_ms = stall_most_ms_.exchange(0, std::memory_order_relaxed);
    s.dropped = dropped_.exchange(0, std::memory_order_relaxed);
    s.callbacks = callbacks_.exchange(0, std::memory_order_relaxed);
    s.dropped_ms = double(dropped_us_.exchange(0, std::memory_order_relaxed)) / 1000.0;
    s.ratio = ratio_ppm_.load(std::memory_order_relaxed) / 1e6;
    return s;
}

// ---- Paced by the producer ----

void AudioOut::put(const int16_t* lr, size_t frames, size_t prime_frames) {
    if (frames && !lr) die("sound: no samples to put (%zu frames)", frames);
    constexpr size_t max_frames = static_cast<size_t>(std::numeric_limits<int>::max()) / 4;
    if (frames > max_frames || prime_frames > max_frames)
        die("sound: too many frames to put at once (%zu samples, %zu priming frames)", frames, prime_frames);
    const std::lock_guard device_lock(device_mutex_);
    if (prime_frames) primed_ = prime_frames;
    if (frames || prime_frames) requested_rate_ = paced_rate_;
    if (paused_) { (void)ready(); return; }
    if (!ready()) {
        outage_us_.fetch_add(static_cast<uint64_t>(double(frames) * 1e6 / double(paced_rate_)), std::memory_order_relaxed);
        return;
    }
    if (!frames && !prime_frames) return;
    const StreamLock stream_lock(stream_);
    if (!stream_lock) {
        mark_failed("cannot lock the audio stream");
        return;
    }
    if (!switch_mode(QueueMode::paced) || !set_stream_rate(paced_rate_)) return;
    // The callback must not pull from the stream between sizing the prime and submitting the block.
    if (std::exchange(fresh_, false)) prime_frames = std::max(prime_frames, primed_);
    size_t queued = 0;
    if (prime_frames) {
        const int bytes = SDL_GetAudioStreamQueued(stream_);
        if (bytes < 0) { mark_failed("cannot read the queue length"); return; }
        queued = static_cast<size_t>(bytes) / 4;
    }
    if (queued + frames < prime_frames) {
        silence_.assign((prime_frames - queued - frames) * 2, 0);
        if (!give(stream_, silence_.data(), silence_.size() / 2)) {
            mark_failed("cannot queue priming silence");
            return;
        }
    }
    if (!frames) return;
    if (!give(stream_, lr, frames)) {
        mark_failed("cannot queue paced audio");
        return;
    }
    expecting_.store(true, std::memory_order_relaxed);
    last_ = {lr[2 * (frames - 1)], lr[2 * (frames - 1) + 1]};
    started_ = true;
}

size_t AudioOut::queued_frames() {
    const std::lock_guard device_lock(device_mutex_);
    if (!stream_) return 0;
    int bytes;
    size_t pushed;
    {
        const StreamLock stream_lock(stream_);
        if (!stream_lock) {
            mark_failed("cannot lock the audio stream");
            return 0;
        }
        bytes = SDL_GetAudioStreamQueued(stream_);
        pushed = queue_.size();
    }
    if (bytes < 0) {
        lost("can't say what it has queued");  // (not under the stream's lock: lost() destroys it)
        return 0;
    }
    return static_cast<size_t>(bytes) / 4 + pushed;
}

size_t AudioOut::pull_frames() const {
    const std::lock_guard device_lock(device_mutex_);
    const uint32_t last = last_pull_.load(std::memory_order_relaxed);
    return last ? last : device_frames_;
}

void AudioOut::fade_out() {
    const std::lock_guard device_lock(device_mutex_);
    expecting_.store(false, std::memory_order_relaxed);
    if (!std::exchange(started_, false)) return;
    const size_t frames = std::max(size_t{1}, (size_t(rate_) * 256 + 24000) / 48000);  // 5.3 ms
    silence_.resize(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const double k = 1.0 - double(i + 1) / double(frames);
        silence_[2 * i] = static_cast<int16_t>(std::lround(last_[0] * k));
        silence_[2 * i + 1] = static_cast<int16_t>(std::lround(last_[1] * k));
    }
    last_ = {};
    if (stream_ && !give(stream_, silence_.data(), frames)) lost("can't be given sound");
}

AudioOut::PacedStats AudioOut::take_paced_stats() {
    PacedStats s;
    s.pulls = pulls_.exchange(0, std::memory_order_relaxed);
    s.underruns = underruns_.exchange(0, std::memory_order_relaxed);
    s.short_frames = short_frames_.exchange(0, std::memory_order_relaxed);
    return s;
}

// ---- The threads that make sound ----

bool set_audio_thread_priority(AudioThread role) {
    const bool mixer = role == AudioThread::mixer;
#if defined(__ANDROID__)
    // (SDL's call changes nothing there. An app's own thread may; the levels are the system's for sound and for what is
    // drawn at once.)
    if (!priorities_raised()) return false;
    return setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), mixer ? -16 : -8) == 0;
#else
    bool ok = SDL_SetCurrentThreadPriority(mixer ? SDL_THREAD_PRIORITY_TIME_CRITICAL : SDL_THREAD_PRIORITY_HIGH);
#ifdef _WIN32
    // The multimedia class scheduler: a "Pro Audio" thread isn't starved by the system's busy threads. (Loaded as
    // SDL's own sound thread loads it, avrt.dll not being linked; from the system's folder only: one
    // beside the program would have been taken first.)
    if (mixer) {
        using SetCharacteristics = HANDLE(WINAPI*)(LPCWSTR, LPDWORD);
        static const SetCharacteristics set_characteristics = [] {
            const HMODULE avrt = LoadLibraryExW(L"avrt.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            return avrt ? reinterpret_cast<SetCharacteristics>(reinterpret_cast<void*>(GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW"))) : nullptr;
        }();
        DWORD task = 0;
        ok = set_characteristics && set_characteristics(L"Pro Audio", &task) && ok;
    }
#endif
    return ok;
#endif
}

void sleep_precisely_until(std::chrono::steady_clock::time_point when) {
    const auto left = when - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero()) return;
    // SDL_DelayNS is a high-resolution waitable timer on Windows, nanosleep elsewhere.
    SDL_DelayNS(static_cast<Uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(left).count()));
}

}  // namespace qilin::host
