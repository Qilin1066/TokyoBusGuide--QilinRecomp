// SSD.IRX natively (sound_ssd.hpp; docs/sound.md, "tbg1: SSD").
#include "sound_ssd.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>

#include "qilin/rt/report.hpp"

namespace tokyobus::sound {

namespace {

constexpr uint32_t kHeapStart = 0x5050, kHeapSize = 0x1bfffe;  // SSD's sound-memory heap (its init)
constexpr uint32_t kTimerPeriod = 200;                         // 4167 us hard timer: 240 Hz at 48 kHz
constexpr uint32_t kHalfBytes = 0x2000;                        // a voice stream's ring half in sound memory
constexpr size_t kBgmQueueFrames = 48000;                      // BGM read ahead (1 s)
// The most read whole into memory: a VAC must fit sound memory (2 MiB) with its headers; a voice stream's VAG is read
// whole (32 MiB is minutes of ADPCM). A size past these, from a damaged disc or a bad request's size, asked for up to
// 4 GiB and ended the program with an out-of-memory error.
constexpr uint32_t kMaxVacBytes = 4u << 20, kMaxVagBytes = 32u << 20;

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }
uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
// The SPU2's pitch for a rate, at most 0x3fff (the register's top: a rate past 192 kHz otherwise wrapped the 16 bits
// to a slow pitch or 0, a voice that never ends).
uint16_t rate_to_pitch(uint32_t rate) { return static_cast<uint16_t>(std::min<uint64_t>((uint64_t(rate) << 12) / 48000, 0x3fff)); }

}  // namespace

// A voice volume fade (command 0x80): linear, one step per 240 Hz tick, the target set at the end.
struct SsdServer::Fade {
    unsigned core = 0, voice = 0;
    int32_t count = 0;
    int32_t l = 0, r = 0, step_l = 0, step_r = 0;
    uint16_t target_l = 0, target_r = 0;
};

// BGM: 16-bit PCM in 512-byte left/right blocks into a core's sound data input.
struct SsdServer::Bstream {
    uint32_t handle = 0, lba = 0, size = 0;
    unsigned core = 0;
    int state = 0;  // 0 stopped, 1 ready, 2 open with autoplay, 3 playing
    bool loop = true;
    uint16_t vol_l = 0x3fff, vol_r = 0x3fff;
    std::mutex m;  // guards the fields below (the worker fills, the mixer drains)
    std::deque<int16_t> pcm;
    uint64_t file_pos = 0;
    bool reading = false, ended = false, closed = false;
};

// A .VAG streamed through a voice: the file is read whole by the worker, then copied a ring half at a time into
// sound memory, the voice looping over the ring (as SSD's vstream does with its own buffers).
struct SsdServer::Vstream {
    uint32_t handle = 0, lba = 0, size = 0;
    unsigned core = 0, voice = 0;
    std::atomic<int> state{0};  // 0 stopped, 1 ready, 2 loading with autoplay, 4 starting, 5 playing, -1 error
    bool loop = true;
    uint16_t vol_l = 0x3fff, vol_r = 0x3fff;
    uint16_t pitch = 0x1000;
    std::vector<uint8_t> data;  // ADPCM blocks (header removed)
    uint32_t ring = 0;
    size_t next_block = 0;      // next data block to copy
    unsigned playing_half = 0, filled_half = 1;
    bool source_done = false;
};

SsdServer::SsdServer(SoundSystem& system) : sys_(system) { spu_heap_.push_back({kHeapStart, kHeapSize, false}); }
SsdServer::~SsdServer() = default;

void SsdServer::start() {
    // The module's start: sceSdInit, every voice at full volume with pitch 0x1000 on a silent looping block at 0x5010,
    // all keyed off, effect off on both cores, MVOL 0x3fff, core 1 MMIX 0xfffc (core 0's output not
    // sent to core 1's effect).
    std::lock_guard g(sys_.lock());
    Spu2& spu = sys_.spu();
    spu.reset();
    const uint8_t silent[16] = {0, 7};
    spu.write_ram(0x5010, silent);
    for (unsigned c = 0; c < 2; ++c) {
        spu.set_param(static_cast<uint16_t>(0x0980 | c), 0x3fff);
        spu.set_param(static_cast<uint16_t>(0x0a80 | c), 0x3fff);
        for (unsigned v = 0; v < 24; ++v) {
            const uint16_t id = static_cast<uint16_t>(c | v << 1);
            spu.set_param(id, 0x3fff);
            spu.set_param(id | 0x100, 0x3fff);
            spu.set_param(id | 0x200, 0x1000);
            spu.set_addr(id | 0x2040, 0x5010);
        }
        spu.set_switch(static_cast<uint16_t>(0x1600 | c), 0xffffff);
        spu.set_switch(static_cast<uint16_t>(0x1300 | c), 0);
        spu.set_core_attr(static_cast<uint16_t>(2 | c), 0);
        spu.set_effect_attr(c, 0, 0, 0, 0, 0);
    }
    spu.set_param(0x0801, 0xfffc);
    sys_.add_timer(kTimerPeriod, [this] { timer_tick(); });
    sys_.add_feeder([this](size_t frames) { feed(frames); });
    sys_.register_server({kSsdRpcId, "SSD", [this](uint32_t fn, std::span<const uint8_t> s, std::span<uint8_t> r) { call(fn, s, r); }});
}

// ---- Sound memory heap (first fit, as SSD's) ----
uint32_t SsdServer::spu_alloc(uint32_t bytes) {
    if (const uint32_t a = spu_try_alloc(bytes)) return a;
    qilin::rt::fatal("SSD: sound memory full (0x%x bytes wanted)", (bytes + 15) & ~15u);
}

uint32_t SsdServer::spu_try_alloc(uint32_t bytes) {
    bytes = (bytes + 15) & ~15u;
    for (size_t i = 0; i < spu_heap_.size(); ++i) {
        Block& b = spu_heap_[i];
        if (b.used || b.size < bytes) continue;
        const uint32_t a = b.address;
        if (b.size > bytes) spu_heap_.insert(spu_heap_.begin() + static_cast<long>(i) + 1, {a + bytes, b.size - bytes, false});
        spu_heap_[i] = {a, bytes, true};
        return a;
    }
    return 0;
}

void SsdServer::spu_free(uint32_t address) {
    for (size_t i = 0; i < spu_heap_.size(); ++i) {
        if (spu_heap_[i].address != address || !spu_heap_[i].used) continue;
        spu_heap_[i].used = false;
        if (i + 1 < spu_heap_.size() && !spu_heap_[i + 1].used) {
            spu_heap_[i].size += spu_heap_[i + 1].size;
            spu_heap_.erase(spu_heap_.begin() + static_cast<long>(i) + 1);
        }
        if (i > 0 && !spu_heap_[i - 1].used) {
            spu_heap_[i - 1].size += spu_heap_[i].size;
            spu_heap_.erase(spu_heap_.begin() + static_cast<long>(i));
        }
        return;
    }
}

// SSD's voice volume setter: in mono mode both sides get the louder one.
void SsdServer::set_voice_volume(unsigned core, unsigned voice, uint16_t l, uint16_t r) {
    if (!stereo_) l = r = std::max(l, r);
    const uint16_t id = static_cast<uint16_t>(core | voice << 1);
    sys_.spu().set_param(id, l);
    sys_.spu().set_param(id | 0x100, r);
}

bool SsdServer::open_file(const std::string& name, uint32_t lba_in, uint32_t size_in, uint32_t& lba, uint32_t& size) {
    if (lba_in != 0xffffffffu) {
        lba = lba_in, size = size_in;
        return true;
    }
    return sys_.disc().find(disc_path(name), lba, size);
}

void SsdServer::load_vac(const std::string& name, uint32_t lba_in, uint32_t size_in, std::span<uint8_t> receive) {
    uint32_t lba = 0, size = 0;
    if (!open_file(name, lba_in, size_in, lba, size)) {
        qilin::rt::log("SSD: can't load file %s", name.c_str());
        return wr32(receive, 0, 0);
    }
    if (size > kMaxVacBytes) qilin::rt::fatal("SSD: %s is 0x%x bytes, more than a VAC bank can be", name.c_str(), size);
    // The handle is taken now, in the order of the calls (handles are shared with the streams opened meanwhile). The
    // bank is read and put in sound memory on part G's host thread (it held the guest's thread 41 ms on a cold disc,
    // four vertical blanks late meanwhile): the EE learns the handle with the answer, once the bank is in.
    uint32_t handle = 0;
    {
        std::lock_guard g(sys_.lock());
        handle = next_handle_ += 0x100;
    }
    auto failure = std::make_shared<std::string>();
    auto work = [this, name, lba, size, handle, failure] {
        const auto fail = [&failure](std::string why) {
            *failure = std::move(why);
            return false;
        };
        std::vector<uint8_t> file(size);
        if (!sys_.disc().read(lba, 0, file)) return fail("SSD: read error on " + name);
        // 'VACp' u32 header bytes after the first 16, u32 data bytes, u32 count; count x 0x50: a VAGp header (BE size
        // at +0x0c, BE rate at +0x10, name at +0x20) and the data offset at +0x40. Data starts after the headers.
        if (size < 16 || std::memcmp(file.data(), "VACp", 4) != 0) return fail("SSD: " + name + " is not a VAC bank");
        const uint32_t head = le32(&file[4]), bytes = le32(&file[8]), count = le32(&file[12]);
        if (16ull + head + bytes > size || 16ull + count * 0x50ull > size) return fail("SSD: " + name + ": bad VAC header");
        std::lock_guard g(sys_.lock());
        Vac vac;
        vac.base = spu_try_alloc(bytes);
        if (!vac.base) {
            char say[96];
            std::snprintf(say, sizeof say, "SSD: sound memory full (0x%x bytes wanted)", (bytes + 15) & ~15u);
            return fail(say);
        }
        sys_.spu().write_ram(vac.base, std::span(file).subspan(16 + head, bytes));
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t* e = &file[16 + i * 0x50];
            vac.entries.push_back({be32(e + 0x0c), rate_to_pitch(be32(e + 0x10)), vac.base + le32(e + 0x40)});
        }
        vacs_[handle] = std::move(vac);
        return true;
    };
    auto after = [handle, failure](std::span<uint8_t> answer, bool ok) {
        if (!ok) qilin::rt::fatal("%s", failure->empty() ? "SSD: a sound bank's load failed (an exception in it, logged above)" : failure->c_str());
        wr32(answer, 0, handle);
    };
    if (sys_.has_iop()) sys_.iop().host_then(receive, std::move(work), std::move(after));
    else after(receive, work());
}

const SsdServer::Vac* SsdServer::vac(uint32_t handle) const {
    const auto it = vacs_.find(handle);
    return it == vacs_.end() ? nullptr : &it->second;
}

// ---- RPC ----
void SsdServer::call(uint32_t fn, std::span<const uint8_t> s, std::span<uint8_t> r) {
    auto result = [&](uint32_t v) { wr32(r, 0, v); };
    // Commands that read the disc first run without the lock.
    switch (fn) {
    case 0x300: return load_vac(rd_string(s, 8), rd32(s, 0), rd32(s, 4), r);
    case 0x2000: {
        return result(bstream_open(rd32(s, 0) & 1, rd32(s, 4) != 0, rd_string(s, 0x10), rd32(s, 8), rd32(s, 0xc)));
    }
    case 0x20000:
        return result(vstream_open(rd16(s, 0) & 1, rd16(s, 2) % 24, rd16(s, 4) != 0, rd_string(s, 0x10), rd32(s, 8), rd32(s, 0xc)));
    default: break;
    }
    std::lock_guard g(sys_.lock());
    Spu2& spu = sys_.spu();
    switch (fn) {
    case 0x1: stereo_ = rd16(s, 0); return;
    case 0x10: spu.set_switch(static_cast<uint16_t>(0x1500 | (rd32(s, 0) & 1)), rd32(s, 0) >> 1); return;
    case 0x20: spu.set_switch(static_cast<uint16_t>(0x1600 | (rd32(s, 0) & 1)), rd32(s, 0) >> 1); return;
    case 0x30: spu.set_param(static_cast<uint16_t>(rd16(s, 0) | 0x200), rd16(s, 4)); return;
    case 0x60: set_voice_volume(rd16(s, 0) & 1, rd16(s, 2) % 24, rd16(s, 4), rd16(s, 6)); return;
    case 0x70: {
        const uint32_t endx = spu.get_switch(static_cast<uint16_t>(0x1700 | (rd16(s, 0) & 1)));
        const unsigned voice = rd16(s, 2);
        return result(voice < 24 ? (endx >> voice) & 1 : 0);  // (a shift by 32 or more is undefined)
    }
    case 0x80: {
        const uint32_t id = rd32(s, 0), target = rd32(s, 8);
        const int32_t ticks = static_cast<int32_t>(rd32(s, 4));
        // A new fade of a voice replaces the one it has: both stepped the volume every tick, each its own way (a
        // fade-out given while a fade-in ran went up and down by turns and ended at whichever finished last).
        const unsigned core = id & 1, voice = ((id >> 1) & 31) % 24;
        std::erase_if(fades_, [&](const std::unique_ptr<Fade>& o) { return o->core == core && o->voice == voice; });
        if (fades_.size() >= 0x30) {
            qilin::rt::log("SSD: fade count is over");
            return;
        }
        auto f = std::make_unique<Fade>();
        f->core = core, f->voice = voice;
        const uint16_t vid = static_cast<uint16_t>(f->core | f->voice << 1);
        // VOLX is the level now, in 15 bits (a fixed volume v reads as v * 2): back to the register's 14-bit units.
        // (Masking it with 0x3fff started a fade of a voice at 0x2000 from silence.)
        auto level = [&](uint16_t param) { return std::clamp(static_cast<int16_t>(spu.get_param(param)) / 2, 0, 0x3fff); };
        f->l = level(vid | 0x600);
        f->r = level(vid | 0x700);
        f->target_l = static_cast<uint16_t>(target), f->target_r = static_cast<uint16_t>(target >> 16);
        if (ticks > 0) {
            f->count = ticks;
            f->step_l = (f->target_l - f->l) / ticks;
            f->step_r = (f->target_r - f->r) / ticks;
        } else {
            f->count = 0, f->step_l = -f->l, f->step_r = -f->r;
        }
        fades_.push_back(std::move(f));
        return;
    }
    case 0x700: {
        const uint32_t w0 = rd32(s, 0);
        const unsigned core = (w0 >> 16) & 1, voice = ((w0 & 0xffff) >> 1) % 24;
        const Vac* v = vac(rd32(s, 4));
        const uint32_t index = rd32(s, 8);
        if (!v || index >= v->entries.size()) qilin::rt::fatal("SSD: play of entry %u of an unknown bank 0x%x", index, rd32(s, 4));
        const VacEntry& e = v->entries[index];
        const uint16_t id = static_cast<uint16_t>(core | voice << 1);
        spu.set_param(id | 0x200, static_cast<uint16_t>(e.pitch));
        spu.set_addr(id | 0x2040, e.address);
        spu.set_switch(static_cast<uint16_t>(0x1500 | core), 1u << voice);
        return;
    }
    case 0x1000: return;   // block stream system init
    case 0x10000: return;  // voice stream system init
    default: break;
    }
    if (fn >= 0x3000 && fn <= 0x9000 && (fn & 0xfff) == 0) {
        const auto it = bstreams_.find(rd32(s, 0));
        if (it == bstreams_.end()) qilin::rt::fatal("SSD: block stream command 0x%x on unknown handle 0x%x", fn, rd32(s, 0));
        Bstream& b = *it->second;
        switch (fn) {
        case 0x3000: return bstream_play(b);
        case 0x4000: {
            bstream_stop(b);
            {
                std::lock_guard bg(b.m);
                b.closed = true;
            }
            bstreams_.erase(it);
            return;
        }
        case 0x5000: return bstream_stop(b);
        case 0x7000: b.loop = rd32(s, 4) != 0; return;
        case 0x8000:
            b.vol_l = static_cast<uint16_t>(rd32(s, 4)), b.vol_r = static_cast<uint16_t>(rd32(s, 8));
            if (b.state == 3) {
                spu.set_param(static_cast<uint16_t>(0x0f80 | b.core), b.vol_l);
                spu.set_param(static_cast<uint16_t>(0x1080 | b.core), b.vol_r);
            }
            return;
        case 0x9000: return result(static_cast<uint32_t>(b.state));
        default: break;
        }
    }
    if (fn >= 0x30000 && fn <= 0x90000 && (fn & 0xffff) == 0) {
        const auto it = vstreams_.find(rd32(s, 0));
        if (it == vstreams_.end() && fn == 0x90000 && rd32(s, 0) == 0) {
            // Status of handle 0, the game's "no stream" (tbg1 0x12dc20 asks it when no voice stream is open and only
            // checks for 2 and 5). SSD's handle is a pointer and its status is the word at handle + 4, unchecked
            // (SSD.IRX 0x45e0): here IOP kernel memory. Answered 0, stopped (logged once).
            static bool said = false;
            if (!said) qilin::rt::log("SSD: voice stream status of handle 0 (no stream): answered 0, stopped");
            said = true;
            return result(0);
        }
        if (it == vstreams_.end()) qilin::rt::fatal("SSD: voice stream command 0x%x on unknown handle 0x%x", fn, rd32(s, 0));
        Vstream& v = *it->second;
        switch (fn) {
        case 0x30000: return vstream_play(v);
        case 0x40000:
            vstream_stop(v);
            if (v.ring) spu_free(v.ring);
            vstreams_.erase(it);
            return;
        case 0x50000: return vstream_stop(v);
        case 0x70000: v.loop = rd32(s, 4) != 0; return;
        case 0x80000:
            v.vol_l = static_cast<uint16_t>(rd32(s, 4)), v.vol_r = static_cast<uint16_t>(rd32(s, 8));
            if (v.state == 5) set_voice_volume(v.core, v.voice, v.vol_l, v.vol_r);
            return;
        case 0x90000: return result(static_cast<uint32_t>(v.state.load()));
        default: break;
        }
    }
    qilin::rt::fatal("SSD: RPC command 0x%x is not implemented (the game was not seen to use it; docs/sound.md)", fn);
}

// ---- 240 Hz timer: fades and voice streams ----
void SsdServer::timer_tick() {
    for (size_t i = 0; i < fades_.size();) {
        Fade& f = *fades_[i];
        f.l += f.step_l, f.r += f.step_r;
        set_voice_volume(f.core, f.voice, static_cast<uint16_t>(std::clamp(f.l, 0, 0x3fff)), static_cast<uint16_t>(std::clamp(f.r, 0, 0x3fff)));
        if (f.count == 0) {
            set_voice_volume(f.core, f.voice, f.target_l, f.target_r);
            fades_.erase(fades_.begin() + static_cast<long>(i));
            continue;
        }
        --f.count;
        ++i;
    }
    for (auto& [h, v] : vstreams_) vstream_tick(*v);
}

// ---- Block stream (BGM) ----
uint32_t SsdServer::bstream_open(unsigned core, bool autoplay, const std::string& name, uint32_t lba_in, uint32_t size_in) {
    auto b = std::make_shared<Bstream>();
    if (!open_file(name, lba_in, size_in, b->lba, b->size)) {
        qilin::rt::log("SSD: can't open stream file \"%s\"", name.c_str());
        return 0;
    }
    b->core = core;
    std::lock_guard g(sys_.lock());
    b->handle = next_handle_ += 0x100;
    bstreams_[b->handle] = b;
    b->state = 1;
    sys_.spu().input_clear(core);
    if (autoplay) bstream_play(*b);
    bstream_fill(b);
    return b->handle;
}

void SsdServer::bstream_play(Bstream& b) {
    {
        // A stream that played to its end (not looping) starts again from the top: it kept "ended" with an empty
        // queue, so a later play stopped at once and the BGM could never be heard again.
        std::lock_guard bg(b.m);
        if (b.ended && b.pcm.empty() && !b.reading) b.ended = false, b.file_pos = 0;
    }
    b.state = 3;
    sys_.spu().set_param(static_cast<uint16_t>(0x0f80 | b.core), b.vol_l);
    sys_.spu().set_param(static_cast<uint16_t>(0x1080 | b.core), b.vol_r);
}

void SsdServer::bstream_stop(Bstream& b) {
    if (b.state != 3) return;
    sys_.spu().set_param(static_cast<uint16_t>(0x0f80 | b.core), 0);
    sys_.spu().set_param(static_cast<uint16_t>(0x1080 | b.core), 0);
    sys_.spu().input_clear(b.core);
    b.state = 0;
}

// Reads the next 128 KiB (as SSD reads its halves) on the worker, if the queue wants it.
void SsdServer::bstream_fill(std::shared_ptr<Bstream> b) {
    {
        std::lock_guard bg(b->m);
        if (b->reading || b->ended || b->closed || b->pcm.size() / 2 >= kBgmQueueFrames) return;
        b->reading = true;
    }
    const bool loop = b->loop, mono = !stereo_;
    sys_.post([&disc = sys_.disc(), b, loop, mono] {
        std::vector<uint8_t> chunk;
        uint64_t pos;
        {
            std::lock_guard bg(b->m);
            pos = b->file_pos;
        }
        const uint64_t want = std::min<uint64_t>(0x20000, b->size - pos);
        chunk.resize(static_cast<size_t>(want) & ~size_t{1023});
        if (!chunk.empty() && !disc.read(b->lba, pos, chunk)) qilin::rt::fatal("SSD: BGM read error");
        std::lock_guard bg(b->m);
        for (size_t blk = 0; blk + 1024 <= chunk.size(); blk += 1024)
            for (size_t i = 0; i < 256; ++i) {
                int16_t l = static_cast<int16_t>(chunk[blk + 2 * i] | chunk[blk + 2 * i + 1] << 8);
                int16_t r = static_cast<int16_t>(chunk[blk + 512 + 2 * i] | chunk[blk + 513 + 2 * i] << 8);
                if (mono) l = r = static_cast<int16_t>((l + r) / 2);
                b->pcm.push_back(l);
                b->pcm.push_back(r);
            }
        b->file_pos = pos + chunk.size();
        if (b->file_pos + 1024 > b->size) {
            if (loop) b->file_pos = 0;
            else b->ended = true;
        }
        b->reading = false;
    });
}

void SsdServer::feed(size_t frames) {
    for (auto& [h, b] : bstreams_) {
        if (b->state != 3) continue;
        Spu2& spu = sys_.spu();
        bool drained = false;
        {
            std::lock_guard bg(b->m);
            std::vector<int16_t> tmp;
            const size_t n = std::min({b->pcm.size() / 2, spu.input_space(b->core), frames * 2});
            tmp.assign(b->pcm.begin(), b->pcm.begin() + static_cast<long>(2 * n));
            b->pcm.erase(b->pcm.begin(), b->pcm.begin() + static_cast<long>(2 * n));
            spu.input_push(b->core, tmp.data(), n);
            drained = b->ended && b->pcm.empty();
        }
        if (drained && spu.input_queued(b->core) == 0) bstream_stop(*b);
        else bstream_fill(b);
    }
}

int SsdServer::bstream_state(uint32_t handle) const {
    const auto it = bstreams_.find(handle);
    return it == bstreams_.end() ? -1 : it->second->state;
}

// ---- Voice stream ----
uint32_t SsdServer::vstream_open(unsigned core, unsigned voice, bool autoplay, const std::string& name, uint32_t lba_in, uint32_t size_in) {
    auto v = std::make_shared<Vstream>();
    if (!open_file(name, lba_in, size_in, v->lba, v->size)) {
        qilin::rt::log("SSD: vstrm: can't read file %s", name.c_str());
        return 0;
    }
    v->core = core, v->voice = voice;
    v->state = autoplay ? 2 : 1;
    {
        std::lock_guard g(sys_.lock());
        v->handle = next_handle_ += 0x100;
        v->ring = spu_alloc(2 * kHalfBytes);
        vstreams_[v->handle] = v;
    }
    sys_.post([this, v] {
        if (v->size > kMaxVagBytes) {
            qilin::rt::log("SSD: vstrm: the VAG at LBA %u is 0x%x bytes, more than a voice stream reads", v->lba, v->size);
            v->state = -1;
            return;
        }
        std::vector<uint8_t> file(v->size);
        if (!sys_.disc().read(v->lba, 0, file) || file.size() < 0x30 || std::memcmp(file.data(), "VAGp", 4) != 0) {
            v->state = -1;
            return;
        }
        std::lock_guard g(sys_.lock());
        v->pitch = rate_to_pitch(be32(&file[0x10]));
        const uint32_t bytes = std::min<uint32_t>(be32(&file[0x0c]), static_cast<uint32_t>(file.size() - 0x30));
        if (bytes < kAdpcmBlockBytes) {
            // No whole ADPCM block: an error (an empty stream would read as "still loading" for ever).
            qilin::rt::log("SSD: vstrm: the VAG at LBA %u has no sound data", v->lba);
            v->state = -1;
            return;
        }
        v->data.assign(file.begin() + 0x30, file.begin() + 0x30 + (bytes & ~15u));
        // The sound ends at its first block with the end flag: a voice never plays past it (it jumps back or
        // stops there). What follows is the VAG's padding, `00 07 77 77 ...`, which decodes to a constant 0x7000:
        // copied into the ring with the flags rewritten it was played, a 0.6 ms pulse at the end of tbg1's guide
        // voices and jingles (just before a load).
        for (size_t blk = 0; blk + kAdpcmBlockBytes <= v->data.size(); blk += kAdpcmBlockBytes)
            if (v->data[blk + 1] & kLoopEnd) {
                v->data.resize(blk + kAdpcmBlockBytes);
                break;
            }
        if (v->state == 2) {
            v->state = 4;
            vstream_play(*v);
        }
    });
    return v->handle;
}

// Copies the next half's worth of blocks into ring half `half`, the loop flags rewritten: the ring's last block
// jumps back to its start; the data's last block ends the voice unless the stream loops.
void SsdServer::vstream_refill(Vstream& v, unsigned half) {
    const size_t per_half = kHalfBytes / kAdpcmBlockBytes, blocks = v.data.size() / kAdpcmBlockBytes;
    std::vector<uint8_t> out(kHalfBytes, 0);
    for (size_t i = 0; i < per_half; ++i) {
        uint8_t* blk = &out[i * kAdpcmBlockBytes];
        if (v.source_done) {
            blk[1] = kLoopEnd;  // silence that ends the voice
            continue;
        }
        std::memcpy(blk, &v.data[v.next_block * kAdpcmBlockBytes], kAdpcmBlockBytes);
        blk[1] = 0;
        if (++v.next_block >= blocks) {
            if (v.loop) v.next_block = 0;
            else blk[1] = kLoopEnd, v.source_done = true;
        }
        if (half == 1 && i + 1 == per_half && !(blk[1] & kLoopEnd)) blk[1] = kLoopEnd | kLoopRepeat;
    }
    sys_.spu().write_ram(v.ring + half * kHalfBytes, out);
}

void SsdServer::vstream_play(Vstream& v) {
    if (v.data.empty()) {
        v.state = 2;  // still loading: play when loaded
        return;
    }
    Spu2& spu = sys_.spu();
    v.next_block = 0, v.source_done = false;
    vstream_refill(v, 0);
    vstream_refill(v, 1);
    v.playing_half = 0, v.filled_half = 1;
    const uint16_t id = static_cast<uint16_t>(v.core | v.voice << 1);
    set_voice_volume(v.core, v.voice, v.vol_l, v.vol_r);
    spu.set_param(id | 0x200, v.pitch);
    spu.set_addr(id | 0x2040, v.ring);
    spu.set_switch(static_cast<uint16_t>(0x1500 | v.core), 1u << v.voice);
    spu.set_addr(id | 0x2140, v.ring);  // (after the key on: the stream's loop point is the ring's start)
    v.state = 5;
}

void SsdServer::vstream_stop(Vstream& v) {
    if (v.state == 5) sys_.spu().set_switch(static_cast<uint16_t>(0x1600 | v.core), 1u << v.voice);
    v.state = 0;
}

void SsdServer::vstream_tick(Vstream& v) {
    if (v.state != 5) return;
    Spu2& spu = sys_.spu();
    const uint16_t id = static_cast<uint16_t>(v.core | v.voice << 1);
    // The LSAX write after key on is honoured only once the voice has fetched its first block: write it again.
    spu.set_addr(id | 0x2140, v.ring);
    if (!spu.voice_on(v.core, v.voice)) {
        v.state = 0;
        return;
    }
    const unsigned half = ((spu.get_addr(id | 0x2240) - v.ring) / kHalfBytes) & 1;
    if (half != v.playing_half) {
        // The voice moved into `half`: the other one is free for what comes after it.
        v.playing_half = half;
        vstream_refill(v, half ^ 1);
    }
}

int SsdServer::vstream_state(uint32_t handle) const {
    const auto it = vstreams_.find(handle);
    return it == vstreams_.end() ? -9 : it->second->state.load();
}

void SsdServer::wait_idle() {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    const bool posted = sys_.post([&] {
        std::lock_guard g(m);
        done = true;
        cv.notify_one();
    });
    if (!posted) return;  // the worker has stopped: nothing is left to run (waiting would never end)
    std::unique_lock g(m);
    cv.wait(g, [&] { return done; });
}

}  // namespace tokyobus::sound
