#include "sound_system.hpp"

#include <algorithm>

#include "qilin/rt/report.hpp"

namespace tokyobus::sound {

void SoundIop::ee_write_read(uint32_t ee_address, uint32_t size, std::function<bool(std::span<uint8_t>)> read,
                             const std::string& failure) {
    std::vector<uint8_t> bytes(size);
    if (!read(bytes)) qilin::rt::fatal("%s", failure.c_str());
    ee_write(ee_address, bytes);
}

void SoundIop::host_then(std::span<uint8_t> receive, std::function<bool()> work,
                         std::function<void(std::span<uint8_t> answer, bool ok)> after) {
    const bool done = work();
    after(receive, done);
}

std::string rd_string(std::span<const uint8_t> b, size_t off) {
    std::string s;
    for (size_t i = off; i < b.size() && b[i]; ++i) s.push_back(static_cast<char>(b[i]));
    return s;
}

std::string disc_path(const std::string& guest) {
    std::string p = guest;
    if (const size_t colon = p.find(':'); colon != std::string::npos) p = p.substr(colon + 1);
    if (const size_t semi = p.rfind(';'); semi != std::string::npos) p.resize(semi);
    std::replace(p.begin(), p.end(), '/', '\\');
    if (p.empty() || p[0] != '\\') p.insert(p.begin(), '\\');
    return p;
}

SoundSystem::SoundSystem(SoundDisc& disc) : disc_(disc), worker_([this] { worker_main(); }) {}

SoundSystem::~SoundSystem() { end_worker(false); }

void SoundSystem::stop_worker() { end_worker(true); }

void SoundSystem::end_worker(bool drain) {
    {
        std::lock_guard g(jobs_mutex_);
        if (!stopping_) drain_ = drain;
        stopping_ = true;
    }
    jobs_cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void SoundSystem::worker_main() {
    for (;;) {
        std::function<void()> job;
        {
            std::unique_lock g(jobs_mutex_);
            jobs_cv_.wait(g, [this] { return stopping_ || !jobs_.empty(); });
            // Stopping: what was posted still runs if stop_worker asked (its modules are still there), then the
            // worker ends. From the destructor alone the modules may be gone already: their jobs are dropped.
            if (stopping_ && (!drain_ || jobs_.empty())) return;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        job();
    }
}

bool SoundSystem::post(std::function<void()> job) {
    {
        std::lock_guard g(jobs_mutex_);
        if (stopping_) return false;  // the worker is gone (or going): nothing would run it
        jobs_.push_back(std::move(job));
    }
    jobs_cv_.notify_one();
    return true;
}

void SoundSystem::add_timer(uint32_t period, std::function<void()> fn) {
    // A period of 0 would never let render's clock move (an endless loop on the mixer's thread).
    if (period == 0) qilin::rt::fatal("sound: a module timer with a period of 0 samples");
    timers_.push_back({period, period, std::move(fn)});
}

void SoundSystem::add_feeder(std::function<void(size_t)> fn) { feeders_.push_back(std::move(fn)); }

void SoundSystem::render(int16_t* lr, size_t frames) {
    std::lock_guard g(mutex_);
    for (auto& f : feeders_) f(frames);
    size_t done = 0;
    while (done < frames) {
        // Up to the next timer's time, then the timers that are due.
        size_t chunk = frames - done;
        for (const Timer& t : timers_) chunk = std::min<size_t>(chunk, t.left);
        if (chunk) {
            spu_.render(lr + 2 * done, chunk);
            done += chunk;
        }
        for (Timer& t : timers_) {
            t.left -= static_cast<uint32_t>(chunk);
            if (t.left == 0) {
                t.left = t.period;
                t.fn();
            }
        }
    }
}

SoundIop& SoundSystem::iop() {
    if (!iop_) qilin::rt::fatal("sound: a module needs the IOP side (SoundIop), and none was given");
    return *iop_;
}

void SoundSystem::set_effect(unsigned core, unsigned mode, int16_t depth_l, int16_t depth_r, unsigned delay, unsigned feedback) {
    if ((mode & 0xff) != 0 && !spu_.has_effect_presets()) {
        uint32_t lba = 0, size = 0;
        if (!disc_.find("\\MODULES\\LIBSD.IRX", lba, size) || size == 0 || size > (1u << 20))
            qilin::rt::fatal("sound: reverb mode %u needs libsd's presets, and the disc has no \\MODULES\\LIBSD.IRX", mode & 0xff);
        std::vector<uint8_t> image(size);
        if (!disc_.read(lba, 0, image)) qilin::rt::fatal("sound: reading \\MODULES\\LIBSD.IRX failed");
        Spu2::EffectPresets presets;
        if (!find_effect_presets(image, presets))
            qilin::rt::fatal("sound: the disc's LIBSD.IRX has no effect preset table laid out as libsd 2.x's (docs/sound.md)");
        spu_.set_effect_presets(presets);
    }
    spu_.set_effect_attr(core, mode, depth_l, depth_r, delay, feedback);
}

void SoundSystem::call(uint32_t id, uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive) {
    if (spu_.tracing()) {
        uint32_t w[4] = {};
        for (size_t i = 0; i < 4 && 4 * i + 4 <= send.size(); ++i)
            w[i] = uint32_t(send[4 * i]) | uint32_t(send[4 * i + 1]) << 8 | uint32_t(send[4 * i + 2]) << 16 | uint32_t(send[4 * i + 3]) << 24;
        spu_.trace("rpc 0x%05x fn 0x%x %08x %08x %08x %08x", id, fn, w[0], w[1], w[2], w[3]);
    }
    for (const SoundRpcServer& s : servers_)
        if (s.id == id) return s.call(fn, send, receive);
    qilin::rt::fatal("sound: no RPC server 0x%08x", id);
}

}  // namespace tokyobus::sound
