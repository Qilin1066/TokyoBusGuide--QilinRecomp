// LIBPCM natively (sound_pcm.hpp).
#include "sound_pcm.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <thread>

#include "qilin/rt/report.hpp"

namespace tokyobus::sound {

namespace {

constexpr uint32_t kSeg = 0x800, kSegs = 4, kRing = kSeg * kSegs;
constexpr uint32_t kTick = 800;        // 60 Hz at 48 kHz (the module's VBlank thread)
constexpr size_t kAhead = 32;          // blocks read ahead
constexpr uint32_t kMagic = 0x204d4350;  // 'PCM '

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }

struct Ramp {
    double value = 1, target = 1;
    int ticks = 0;
    void set(double t, int n) {
        target = t, ticks = std::max(n, 0);
        if (!ticks) value = t;
    }
    bool step() {  // true while moving
        if (ticks <= 0) return false;
        value += (target - value) / ticks--;
        return true;
    }
};

}  // namespace

struct PcmServer::Stream {
    uint32_t handle = 0;
    unsigned slot = 0;
    uint32_t lba = 0, size = 0, offset = 0;
    std::shared_ptr<const std::vector<uint8_t>> mem;
    int state = 1;  // 0 idle, 1 open, 2 preloaded, 3 paused, 4 playing
    bool want_play = false;

    // Read by the worker (guarded by m).
    std::mutex m;
    bool header = false, reading = false, source_done = false, closed = false;
    uint32_t rate = 0, blocks = 0, last_bytes = 0, loop_start = 0, loop_end = 0;
    unsigned channels = 0;
    bool loop = false, paired = false;  // paired: header +0x2c, the channels one stereo picture (tbg2's 773: none)
    uint32_t next_block = 0;
    uint32_t generation = 0;  // rewind()s: a block read across one is dropped
    std::deque<std::vector<uint8_t>> queue;  // whole blocks (channels x 0x800)

    // Playback (lock held).
    bool voices_on = false, data_ended = false;
    unsigned last_seg = 0, end_seg = 0;
    uint32_t played = 0;  // blocks handed to the voices
    unsigned ticks_on = 0;
    bool started = false;  // its voices have played (a stream back at state 1 has ended)
    Ramp volume, pan, left, right, fade;
    bool pause_after_fade = false;
    uint16_t pitch = 0;

    // The module's stream (0x2340): pan 64, channel 0's volume full and channel 1's 0 (fn 0xc0 sets the two).
    Stream() { pan.value = pan.target = 64, right.value = right.target = 0; }
};

PcmServer::~PcmServer() {
    for (auto& s : streams_) {
        std::lock_guard g(s->m);
        s->closed = true;
    }
}

void PcmServer::start() {
    // Under the lock: the module is started by the game while the mixer's thread runs the timers.
    std::lock_guard g(sys_.lock());
    sys_.register_server({kLibPcmRpcId, "LIBPCM", [this](uint32_t fn, std::span<const uint8_t> s, std::span<uint8_t> r) { call(fn, s, r); }});
    sys_.add_timer(kTick, [this] { tick(); });
}

PcmServer::Stream* PcmServer::find(uint32_t handle) {
    for (auto& s : streams_)
        if (s->handle == handle) return s.get();
    return nullptr;
}
const PcmServer::Stream* PcmServer::find(uint32_t handle) const {
    for (const auto& s : streams_)
        if (s->handle == handle) return s.get();
    return nullptr;
}

int PcmServer::state(uint32_t handle) const {
    const Stream* s = find(handle);
    return s ? s->state : -1;
}

void PcmServer::wait_idle() {
    for (int i = 0; i < 5000; ++i) {
        bool busy = false;
        {
            std::lock_guard g(sys_.lock());
            for (auto& s : streams_) {
                std::lock_guard g2(s->m);
                busy |= s->reading;
            }
        }
        if (!busy) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

int32_t PcmServer::open(std::string name, uint32_t lba, uint32_t size, uint32_t offset, bool paused,
                        std::shared_ptr<const std::vector<uint8_t>> mem) {
    if (!init_) qilin::rt::fatal("LIBPCM: a stream opened before init (fn 0x10)");
    if (!name.empty() && !sys_.disc().find(disc_path(name), lba, size)) return -0x1f0;
    unsigned slot = 0;
    while (slot < max_streams_ && std::ranges::any_of(streams_, [&](auto& s) { return s->slot == slot; })) ++slot;
    if (slot >= max_streams_) return -0x1ee;
    auto s = std::make_shared<Stream>();
    s->slot = slot;
    s->handle = (sequence_ << 4) | slot;
    sequence_ = sequence_ == 0xffffff ? 1 : sequence_ + 1;
    s->lba = lba, s->size = size, s->offset = offset, s->mem = std::move(mem);
    s->want_play = !paused;
    streams_.push_back(s);
    request(s);
    return static_cast<int32_t>(s->handle);
}

int32_t PcmServer::open_memory(std::shared_ptr<const std::vector<uint8_t>> image, uint32_t volume, uint32_t pan) {
    const int32_t h = open({}, 0, static_cast<uint32_t>(image->size()), 0, false, image);
    if (h >= 0) {
        Stream* s = find(static_cast<uint32_t>(h));
        s->volume.set(volume / 65536.0, 0);
        s->pan.set(pan, 0);
    }
    return h;
}

void PcmServer::request(std::shared_ptr<Stream> s) {
    {
        std::lock_guard g(s->m);
        if (s->reading || s->closed || s->source_done || s->queue.size() >= kAhead / 2) return;
        s->reading = true;
    }
    // The job holds the disc and the stream, not the server (which may be gone by the time it runs).
    sys_.post([&disc = sys_.disc(), s] { read_ahead(disc, s); });
}

// The worker: the header, then blocks up to kAhead queued (looping at the loop end if the stream loops).
void PcmServer::read_ahead(SoundDisc& disc, std::shared_ptr<Stream> s) {
    auto get = [&](uint64_t off, std::span<uint8_t> out) {
        if (s->mem) {
            if (off > s->mem->size() || out.size() > s->mem->size() - off) return false;
            std::memcpy(out.data(), s->mem->data() + off, out.size());
            return true;
        }
        return disc.read(s->lba, s->offset + off, out);
    };
    std::unique_lock g(s->m);
    if (s->closed) {  // closed before the worker got to it: nothing to read (and no header to check)
        s->reading = false;
        return;
    }
    if (!s->header) {
        g.unlock();
        std::vector<uint8_t> h(0x800);
        const bool ok = get(0, h);
        g.lock();
        if (!ok || le32(h.data()) != kMagic)
            qilin::rt::fatal("LIBPCM: stream at LBA %u (+%u) has no 'PCM ' header", s->lba, s->offset);
        s->rate = le32(&h[0x0c]), s->channels = le32(&h[0x10]), s->loop = le32(&h[0x14]) != 0;
        s->blocks = le32(&h[0x18]), s->last_bytes = le32(&h[0x1c]);
        s->loop_start = le32(&h[0x20]), s->loop_end = le32(&h[0x28]);
        s->paired = le32(&h[0x2c]) != 0;
        if (s->channels < 1 || s->channels > 2) qilin::rt::fatal("LIBPCM: a stream of %u channels", s->channels);
        // At 0 Hz its voices would never move, and the stream would never end (the game waiting on it for good).
        if (s->rate == 0) qilin::rt::fatal("LIBPCM: the stream at LBA %u (+%u) says it plays at 0 Hz", s->lba, s->offset);
        if (!s->loop_end || s->loop_end > s->blocks) s->loop_end = s->blocks;
        s->header = true;
    }
    while (!s->closed && !s->source_done && s->queue.size() < kAhead) {
        if (s->next_block >= (s->loop ? s->loop_end : s->blocks)) {
            if (s->loop && s->loop_start < s->loop_end) s->next_block = s->loop_start;
            else {
                s->source_done = true;
                break;
            }
        }
        const uint32_t b = s->next_block++, generation = s->generation;
        const uint32_t bytes = s->channels * kSeg;
        std::vector<uint8_t> block(bytes);
        g.unlock();
        const bool ok = get(0x800 + uint64_t(b) * bytes, block);
        g.lock();
        if (!ok) qilin::rt::fatal("LIBPCM: reading block %u of the stream at LBA %u failed", b, s->lba);
        if (s->generation != generation) continue;  // rewound meanwhile: this block is from before
        if (b + 1 == s->blocks && s->last_bytes && s->last_bytes < kSeg)  // the last block's tail is not data
            for (unsigned c = 0; c < s->channels; ++c) std::fill(block.begin() + c * kSeg + s->last_bytes, block.begin() + (c + 1) * kSeg, uint8_t{0});
        s->queue.push_back(std::move(block));
    }
    s->reading = false;
}

// Every channel's part `seg` of its ring from one queued block, taken under one hold of the stream's lock: per
// channel, the worker could queue a block between the channels, and a stereo stream's sides would drift a block
// apart for good after an underrun.
void PcmServer::refill(Stream& s, unsigned seg) {
    Spu2& spu = sys_.spu();
    std::array<std::array<uint8_t, kSeg>, 2> data{};
    bool have = false;
    {
        std::lock_guard g(s.m);
        if (!s.queue.empty()) {
            for (unsigned ch = 0; ch < s.channels; ++ch) std::memcpy(data[ch].data(), s.queue.front().data() + ch * kSeg, kSeg);
            have = true;
            s.queue.pop_front();
            ++s.played;
        } else if (s.source_done && !s.data_ended) {
            s.data_ended = true;
            s.end_seg = seg;
        }
    }
    for (unsigned ch = 0; ch < s.channels; ++ch) {
        std::array<uint8_t, kSeg>& d = data[ch];
        // Loop flags: the ring's first line starts the loop, its last ends it and repeats; the end of the data stops.
        for (uint32_t i = 0; i < kSeg; i += 16) d[i + 1] = 0;
        if (!have && s.data_ended) d[1] = kLoopEnd;  // the voice stops here (the block is silence)
        if (seg == 0) d[1] |= kLoopStart;
        if (seg == kSegs - 1 && !(d[1] & kLoopEnd)) d[kSeg - 16 + 1] = kLoopEnd | kLoopRepeat;
        spu.write_ram(spu_base_ + (s.slot * 2 + ch) * kRing + seg * kSeg, d);
    }
}

void PcmServer::start_voices(Stream& s) {
    Spu2& spu = sys_.spu();
    s.pitch = static_cast<uint16_t>(std::min<uint64_t>((uint64_t(s.rate) << 12) / 48000, 0x3fff));
    for (unsigned seg = 0; seg < kSegs; ++seg) refill(s, seg);
    uint32_t kon = 0;
    for (unsigned c = 0; c < s.channels; ++c) {
        const unsigned v = first_voice_ + s.slot * 2 + c;
        const auto id = static_cast<uint16_t>(core_ | v << 1);
        spu.set_param(static_cast<uint16_t>(Spu2::kPitch << 8 | id), s.pitch);
        spu.set_param(static_cast<uint16_t>(Spu2::kAdsr1 << 8 | id), 0x170f);
        spu.set_param(static_cast<uint16_t>(Spu2::kAdsr2 << 8 | id), 0x1fc6);
        spu.set_addr(static_cast<uint16_t>(Spu2::kSsa << 8 | id), spu_base_ + (s.slot * 2 + c) * kRing);
        kon |= 1u << v;
    }
    s.last_seg = 0;
    s.ticks_on = 0;
    s.started = true;
    s.voices_on = true;
    apply_volume(s);
    spu.set_switch(static_cast<uint16_t>(Spu2::kKon << 8 | core_), kon);
}

// The module's pan gain (0x48cc): 0x3fff on the near side and at the centre, linear to 0 over 63 steps on the far
// side (left: (127 - p) x 0x3fff / 63 above 64; right: p x 0x3fff / 64 below it), the sign of the pan kept: a pan
// below 0 gives a negative gain, written as the voice's inverted phase.
int32_t PcmServer::pan_gain(int32_t pan, bool right) {
    const int32_t sign = pan < 0 ? -1 : 1, p = pan < 0 ? -pan : pan;
    int32_t g;
    if (right) g = p < 0x40 ? (p * 0x3fff) >> 6 : 0x3fff;
    else g = p <= 0x40 ? 0x3fff : (0x7f - p) * 0x3fff / 63;
    return g * sign;
}

void PcmServer::apply_volume(Stream& s) {
    if (!s.voices_on) return;
    Spu2& spu = sys_.spu();
    // LIBPCM's volume step (0x4e40..0x56f0), in its 16.16 units: the level is the stream's volume x its fade.
    auto q16 = [](double v) { return static_cast<int64_t>(std::lround(std::clamp(v, -32767.0, 32767.0) * 65536)); };
    auto mul = [](int64_t a, int64_t b) { return a * b / 65536; };  // (the module's >> 16 rounds toward 0)
    const int64_t level = q16(s.volume.value * s.fade.value), vol0 = q16(s.left.value), vol1 = q16(s.right.value);
    for (unsigned c = 0; c < s.channels; ++c) {
        int64_t l, r;
        if (s.paired) {
            // A stereo picture: in stereo the odd channel on the left alone and the even on the right, at the centre's
            // gain; in mono each on both sides at half. Channels 0-1 take channel 0's volume.
            if (stereo_) l = c & 1 ? mul(pan_gain(64, false), level) : 0, r = c & 1 ? 0 : mul(pan_gain(64, true), level);
            else l = pan_gain(64, false) * level / 131072, r = pan_gain(64, true) * level / 131072;
            l = mul(l, c & 2 ? vol1 : vol0), r = mul(r, c & 2 ? vol1 : vol0);
        } else {
            // Separate channels (every one of tbg2's streams): the stream's pan (the centre in mono), and the level
            // applied twice, so a stream at half volume is at a quarter; channel 0 takes the first volume of fn 0xc0
            // on both sides, channel 1 the second. (The port's level was linear, its pan clamped to 0..127 and the
            // two volumes a left and a right.)
            const int32_t pan = stereo_ ? std::max(static_cast<int32_t>(std::trunc(s.pan.value)), -0x7f) : 64;
            const int64_t v = c & 1 ? vol1 : vol0;
            l = mul(mul(mul(pan_gain(pan, false), level), level), v);
            r = mul(mul(mul(pan_gain(pan, true), level), level), v);
        }
        const auto id = static_cast<uint16_t>(core_ | (first_voice_ + s.slot * 2 + c) << 1);
        spu.set_param(static_cast<uint16_t>(Spu2::kVolL << 8 | id), static_cast<uint16_t>(l & 0x7fff));
        spu.set_param(static_cast<uint16_t>(Spu2::kVolR << 8 | id), static_cast<uint16_t>(r & 0x7fff));
    }
}

void PcmServer::write_status(Stream& s) {
    if (!status_ee_) return;
    std::array<uint8_t, 0x40> st{};
    std::span<uint8_t> b(st);
    bool header;
    uint32_t blocks, rate;
    {
        std::lock_guard g(s.m);
        header = s.header, blocks = s.blocks, rate = s.rate;
    }
    wr32(b, 0x10, s.handle);
    wr16(b, 0x14, static_cast<uint16_t>(s.state));
    wr16(b, 0x16, static_cast<uint16_t>(rate));
    wr32(b, 0x18, s.played << 11);
    wr32(b, 0x1c, header ? blocks << 11 : static_cast<uint32_t>(-0x1ee));
    sys_.iop().ee_write(status_ee_ + s.slot * 0x40, st);
}

void PcmServer::tick() {
    Spu2& spu = sys_.spu();
    for (size_t i = 0; i < streams_.size(); ++i) {
        Stream& s = *streams_[i];
        bool header, queued;
        {
            std::lock_guard g(s.m);
            // Enough to fill the whole ring (or all there is): started on the worker's first block, the ring's other
            // parts were silence while the rest was still being read, a gap at the start of the stream.
            header = s.header, queued = s.queue.size() >= kSegs || s.source_done;
        }
        if (header && s.state == 1 && !s.started) s.state = 2;
        if (s.want_play && header && !queued && !s.voices_on) request(streams_[i]);  // (read-ahead runs while playing only)
        if (s.want_play && header && queued && !s.voices_on && s.state != 0) {
            start_voices(s);
            s.want_play = false;
            s.state = 4;
        }
        if (s.voices_on) {
            // Refill the ring's parts the voices have left (channel 0's position stands for both).
            const unsigned v0 = first_voice_ + s.slot * 2;
            const uint32_t nax = spu.get_addr(static_cast<uint16_t>(Spu2::kNax << 8 | core_ | v0 << 1));
            const unsigned seg = ((nax - (spu_base_ + s.slot * 2 * kRing)) / kSeg) % kSegs;
            while (s.last_seg != seg && !s.data_ended) {
                refill(s, s.last_seg);
                s.last_seg = (s.last_seg + 1) % kSegs;
            }
            bool moved = s.volume.step();
            moved |= s.pan.step();
            moved |= s.left.step();
            moved |= s.right.step();
            const bool fading = s.fade.step();
            if (moved || fading) apply_volume(s);
            if (!fading && s.pause_after_fade) {
                s.pause_after_fade = false;
                // Silent while held (a pause with no fade never stepped the fade, so its volume was never applied):
                // a voice at pitch 0 holds its last sample, a constant level with a click at each end.
                apply_volume(s);
                for (unsigned c = 0; c < s.channels; ++c)
                    spu.set_param(static_cast<uint16_t>(Spu2::kPitch << 8 | core_ | (v0 + c) << 1), 0);
                s.state = 3;
            }
            if (s.data_ended && s.ticks_on++ > 0 && !spu.voice_on(core_, v0)) {  // (key-on is taken at the next sample)
                s.voices_on = false;
                s.state = 1;
            }
            request(streams_[i]);
        }
        write_status(s);
    }
}

// Back to the stream's first block: what was read ahead dropped, the end of the data forgotten.
void PcmServer::rewind(Stream& s) {
    std::lock_guard g(s.m);
    s.queue.clear();
    s.next_block = 0;
    s.source_done = false;
    ++s.generation;
    s.data_ended = false;
    s.end_seg = 0;
    s.played = 0;
}

int32_t PcmServer::play(uint32_t handle, uint32_t fade) {
    Stream* s = find(handle);
    if (!s) return -0x1f2;
    // A stream that has played and is back at state 1 (it ended, or was stopped) plays again from its start. It
    // started its voices on an empty ring instead (the end of the data already passed, nothing left queued): a
    // stream played again on the same handle was silence, its status at once back to 1 (ended).
    if (s->started && s->state == 1 && !s->voices_on) rewind(*s);
    s->fade.value = s->state == 4 ? s->fade.value : 0;
    s->fade.set(1.0, static_cast<int>(fade));
    s->pause_after_fade = false;
    if (s->state == 3 && s->voices_on) {  // resume: the voices were held at pitch 0
        for (unsigned c = 0; c < s->channels; ++c)
            sys_.spu().set_param(static_cast<uint16_t>(Spu2::kPitch << 8 | core_ | (first_voice_ + s->slot * 2 + c) << 1), s->pitch);
        s->state = 4;
        apply_volume(*s);
    } else if (!s->voices_on) {
        s->want_play = true;
    }
    return 0;
}

int32_t PcmServer::stop(uint32_t handle) {
    Stream* s = find(handle);
    if (!s) return -0x1f2;
    if (s->voices_on) {
        uint32_t koff = 0;
        for (unsigned c = 0; c < s->channels; ++c) koff |= 1u << (first_voice_ + s->slot * 2 + c);
        sys_.spu().set_switch(static_cast<uint16_t>(Spu2::kKoff << 8 | core_), koff);
        s->voices_on = false;
    }
    s->want_play = false;
    s->state = 1;
    return 0;
}

int32_t PcmServer::close(uint32_t handle) {
    Stream* s = find(handle);
    if (!s) return -0x1f2;
    stop(handle);
    s->state = 0;
    write_status(*s);
    {
        std::lock_guard g(s->m);
        s->closed = true;
    }
    std::erase_if(streams_, [&](auto& x) { return x->handle == handle; });
    return 0;
}

int32_t PcmServer::set_volume(uint32_t handle, uint32_t volume, uint32_t ticks) {
    Stream* s = find(handle);
    if (!s) return -0x1f2;
    s->volume.set(volume / 65536.0, static_cast<int>(ticks));
    apply_volume(*s);
    return 0;
}

void PcmServer::call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive) {
    auto arg = [&](size_t i) { return rd32(send, 4 * i); };
    auto ret = [&](int32_t v) { wr32(receive, 0, static_cast<uint32_t>(v)); };
    std::lock_guard g(sys_.lock());
    switch (fn & ~0xfu) {
    case 0x10: {
        if (init_) return ret(-1);
        status_ee_ = arg(0);
        core_ = rd16(send, 4) & 1, first_voice_ = rd16(send, 6), spu_base_ = arg(2);
        voices_ = rd16(send, 0xc), max_streams_ = rd16(send, 0xe);
        if (!max_streams_ || max_streams_ > 16 || first_voice_ + 2 * max_streams_ > 24)
            qilin::rt::fatal("LIBPCM: init for %u streams from voice %u", max_streams_, first_voice_);
        table_ = sys_.iop().iop_alloc(16 * max_streams_);
        init_ = true;
        return ret(static_cast<int32_t>(table_));
    }
    case 0x20: return ret(open(rd_string(send, 0xc), 0, 0, arg(1), arg(2) != 0, nullptr));
    case 0x30: return ret(open({}, arg(1), arg(2), arg(3), arg(4) != 0, nullptr));
    case 0x50: return ret(play(arg(0), arg(1)));
    case 0x60: {
        Stream* s = find(arg(0));
        if (!s) return ret(-0x1f2);
        s->fade.set(0.0, static_cast<int>(arg(1)));
        s->pause_after_fade = true;
        if (!s->voices_on) s->want_play = false, s->state = s->state >= 2 ? 3 : s->state;
        return ret(0);
    }
    case 0x70: return ret(stop(arg(0)));
    case 0x90: return ret(close(arg(0)));
    case 0xa0: return ret(set_volume(arg(0), arg(1), arg(2)));
    case 0xb0: {
        Stream* s = find(arg(0));
        if (!s) return ret(-0x1f2);
        s->pan.set(static_cast<int32_t>(arg(1)), static_cast<int>(arg(2)));  // signed: below 0 inverts the phase
        apply_volume(*s);
        return ret(0);
    }
    case 0xc0: {
        Stream* s = find(arg(0));
        if (!s) return ret(-0x1f2);
        s->left.set(arg(1) / 65536.0, static_cast<int>(arg(3)));
        s->right.set(arg(2) / 65536.0, static_cast<int>(arg(3)));
        apply_volume(*s);
        return ret(0);
    }
    // The output mode (0x6a54): 1 stereo (the module's start), 0 mono (it was read the other way round); it flags
    // every stream's volume to be written again (0x7750).
    case 0xd0:
        stereo_ = arg(0) != 0;
        for (auto& st : streams_) apply_volume(*st);
        return ret(0);
    default: qilin::rt::fatal("LIBPCM: RPC function 0x%x is not implemented (docs/sound.md)", fn);
    }
}

}  // namespace tokyobus::sound
