// LIBSND2 natively (sound_snd2.hpp).
#include "sound_snd2.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>
#include <vector>

#include "qilin/rt/report.hpp"
#include "sound_pcm.hpp"

namespace tokyobus::sound {

namespace {

constexpr uint32_t kTick = 200;  // 4167 us: 240 Hz at 48 kHz
constexpr unsigned kSlots = 48;
constexpr uint32_t kTagSaf = 0x20464153, kTagHd = 0x20204448, kTagBd = 0x20204442, kTagSq = 0x20205153,
                   kTagStrm = 0x4d525453, kTagEnd = 0x20444e45;
constexpr uint32_t kMaxChunk = 16u << 20;

uint32_t le32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
int sext(uint32_t v, unsigned bits) { return static_cast<int>(v << (32 - bits)) >> (32 - bits); }

// An instance's level (0..127) as LIBSND2 hands it on: x 128 / 127, at most 128 (0x3dec, 0x4098, 0x4898).
unsigned se_level(int level) { return std::min(static_cast<unsigned>(std::max(level, 0)) * 128 / 127, 128u); }
// ... and to LIBPCM: level << 16 / 127 (0xa8d8, 0xaa50).
uint32_t pcm_level(int level) { return (static_cast<uint32_t>(std::clamp(level, 0, 127)) << 16) / 127; }

}  // namespace

struct Snd2Server::Bank {
    std::vector<uint8_t> saf, hd_bytes, sq, strm;
    std::optional<HdBank> hd;
    std::vector<SqSequence> sequences;
    std::vector<uint8_t> bd;   // until uploaded
    uint32_t bd_address = 0;   // in sound memory
};

struct Snd2Server::Instance {
    int id = 0;
    uint32_t handle = 0;
    unsigned slot = 0, group = 0, bank = 0, type = 0;
    unsigned port = 0;  // the port it was played on
    // The module's volume (0x9580, 0xa000): its fader is the SAF entry's byte 9 (0x5a14 + 16 x byte 9), not the
    // port's; then the volume (op 8, instance +0x1c) and the fade (op 7, +0x2c: at 0 the sound is stopped), each
    // 127 at the start, and the entry's byte 8. The level is fader x volume x fade x byte 8 / 127^3, each ramp's
    // whole part; it is sent on (instance byte 2) when it changes.
    Fader volume, fade;
    unsigned fader = 0, saf_volume = 127;
    int sent = -1;
    int pan = 64;
    unsigned se_velocity = 0;  // an HD note SE's velocity as MODHSYN has it (0xab34)
    int cents = 0;
    // A sequence.
    std::unique_ptr<SqPlayer> player;
    // chvol is MODMIDI's channel volume field (+0x3c: the song's CC 7, 127 from the reset at the start, 0x1c90);
    // master its context master (+0x32, 0x80 = unity), which LIBSND2's level sets (export 17, 0x2064). What MODHSYN
    // gets as CC 7 is min(field x channel master (0x80) x master >> 14, 127) (0x1218), at every CC 7 and master change.
    std::array<uint8_t, 16> program{}, chvol{}, expr{}, chpan{};
    unsigned master = 128;
    std::array<int, 16> bend{};
    // A PCM stream.
    int32_t pcm = -1;
    bool pcm_started = false;
    bool ending = false;
};

class Snd2Server::SeqSink final : public SqPlayer::Sink {
public:
    SeqSink(Snd2Server& s, Instance& in) : s_(s), in_(in) {}
    void note_on(unsigned ch, unsigned note, unsigned vel) override { s_.start_note(in_, in_.program[ch], note, vel, ch); }
    void note_off(unsigned ch, unsigned note) override { s_.key_off(in_, ch, note); }
    void program(unsigned ch, unsigned p) override { in_.program[ch] = static_cast<uint8_t>(p); }
    void control(unsigned ch, unsigned c, unsigned v) override {
        switch (c) {
        case 7: in_.chvol[ch] = static_cast<uint8_t>(v); break;
        case 10: in_.chpan[ch] = static_cast<uint8_t>(v); break;
        case 11: in_.expr[ch] = static_cast<uint8_t>(v); break;
        case 120:
        case 123: s_.key_off(in_, ch, 0x100); break;
        default: break;  // modulation, sustain, data entry...: not used by the synth here
        }
        s_.apply(in_);
    }
    void bend(unsigned ch, int value) override {
        in_.bend[ch] = value;
        s_.apply(in_);
    }

private:
    Snd2Server& s_;
    Instance& in_;
};

Snd2Server::Snd2Server(SoundSystem& system, PcmServer* pcm) : sys_(system), pcm_(pcm) {
    // TOKYOBUS_SOUND_MUTE=music,se,stream (a development aid, docs/machine.md): those kinds of LIBSND2 sound written
    // at volume 0, everything else as it is (voices, steals and caps unchanged), to measure one part of the mix alone.
    if (const char* m = std::getenv("TOKYOBUS_SOUND_MUTE")) {
        const std::string_view text(m);
        mute_ = (text.find("music") != text.npos ? 1u : 0u) | (text.find("se") != text.npos ? 2u : 0u) |
                (text.find("stream") != text.npos ? 4u : 0u);
    }
}

Snd2Server::~Snd2Server() { wait_idle(); }

// Until the bank loads posted have run. No time limit: a load still running when the server goes would use it freed
// (after the 10 s limit there was, a slow disc's load finished on a destroyed server). A load the worker refused is never
// counted (load_bank), so this can't wait for one that will never run.
void Snd2Server::wait_idle() {
    while (loads_.load() != 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

void Snd2Server::start() {
    // Under the lock: the module is started by the game while the mixer's thread runs the timers.
    std::lock_guard g(sys_.lock());
    sys_.register_server({kLibSnd2RpcId, "LIBSND2", [this](uint32_t fn, std::span<const uint8_t> s, std::span<uint8_t> r) { call(fn, s, r); }});
    sys_.add_timer(kTick, [this] { tick(); });
}

uint32_t Snd2Server::spu_alloc(uint32_t bytes) {
    bytes = (bytes + 63) & ~63u;
    for (size_t i = 0; i < heap_.size(); ++i) {
        Block& b = heap_[i];
        if (b.used || b.size < bytes) continue;
        if (b.size > bytes) heap_.insert(heap_.begin() + static_cast<std::ptrdiff_t>(i) + 1, {b.address + bytes, b.size - bytes, false});
        heap_[i].size = bytes, heap_[i].used = true;
        return heap_[i].address;
    }
    return 0;
}

void Snd2Server::spu_free(uint32_t a) {
    for (size_t i = 0; i < heap_.size(); ++i) {
        if (heap_[i].address != a || !heap_[i].used) continue;
        heap_[i].used = false;
        if (i + 1 < heap_.size() && !heap_[i + 1].used) heap_[i].size += heap_[i + 1].size, heap_.erase(heap_.begin() + static_cast<std::ptrdiff_t>(i) + 1);
        if (i > 0 && !heap_[i - 1].used) heap_[i - 1].size += heap_[i].size, heap_.erase(heap_.begin() + static_cast<std::ptrdiff_t>(i));
        return;
    }
}

void Snd2Server::set_effect(unsigned core, unsigned mode, int16_t dl, int16_t dr, unsigned delay, unsigned feedback) {
    sys_.set_effect(core, mode, dl, dr, delay, feedback);
}

void Snd2Server::Fader::set(int32_t to, int32_t ticks) {
    target = static_cast<int32_t>(static_cast<uint32_t>(to) << 16);
    if (ticks == 0) {
        value = target;
        return;
    }
    const int32_t diff = static_cast<int32_t>(static_cast<uint32_t>(target) - static_cast<uint32_t>(value));
    step = diff / ticks;
    if (step == 0) step = diff;
}

bool Snd2Server::Fader::advance() {
    if (value == target) return false;
    value = static_cast<int32_t>(static_cast<uint32_t>(value) + static_cast<uint32_t>(step));
    if ((step > 0 && value > target) || (step < 0 && value < target) || step == 0) value = target;
    return true;
}

void Snd2Server::effect_command(unsigned core, unsigned mode, unsigned dl, unsigned dr, unsigned delay, unsigned feedback) {
    Effect& e = effect_[core & 1];
    if (static_cast<int>(mode) != e.mode || e.delay.get() != static_cast<int32_t>(delay) || e.feedback.get() != static_cast<int32_t>(feedback)) {
        e.target = static_cast<int>(mode);
        e.master.set(0, 100);
        e.delay.set(static_cast<int32_t>(delay), 0);
        e.feedback.set(static_cast<int32_t>(feedback), 0);
        e.wait = 4;
    }
    e.depth_l.set(static_cast<int32_t>(dl), 10);
    e.depth_r.set(static_cast<int32_t>(dr), 10);
}

void Snd2Server::effect_tick(unsigned core) {
    Effect& e = effect_[core & 1];
    bool moved = e.master.advance(), changed = false;
    if (e.wait > 0) {
        if (e.master.get() == 0) --e.wait;
    } else if (e.target >= 0) {
        e.mode = e.target, e.target = -1, changed = moved = true;
        e.delay.value = e.delay.target, e.feedback.value = e.feedback.target;
        e.depth_l.value = e.depth_l.target, e.depth_r.value = e.depth_r.target;
        e.master.set(0x100, 100);
    } else {
        moved |= e.delay.advance();
        moved |= e.feedback.advance();
        moved |= e.depth_l.advance();
        moved |= e.depth_r.advance();
    }
    if (!moved) return;
    const auto dl = static_cast<int16_t>(e.depth_l.get() * e.master.get() / 256);
    const auto dr = static_cast<int16_t>(e.depth_r.get() * e.master.get() / 256);
    Spu2& spu = sys_.spu();
    if (changed) {
        // MODHSYN's effect call: its mode table is the identity for 0-10 (11-15: off), the work area cleared, the
        // effect enabled for any mode but off, EVOL the depth.
        const unsigned m = e.mode <= 10 ? static_cast<unsigned>(e.mode) : 0u;
        set_effect(core, m | 0x100, dl, dr, static_cast<unsigned>(e.delay.get()), static_cast<unsigned>(e.feedback.get()));
        spu.set_core_attr(static_cast<uint16_t>(Spu2::kEffectEnable << 1 | core), m != 0);
    }
    spu.set_param(static_cast<uint16_t>(Spu2::kEvolL << 8 | 0x80 | core), static_cast<uint16_t>(dl));
    spu.set_param(static_cast<uint16_t>(Spu2::kEvolR << 8 | 0x80 | core), static_cast<uint16_t>(dr));
}

void Snd2Server::call(uint32_t fn, std::span<const uint8_t> send, std::span<uint8_t> receive) {
    if ((fn & 0xfff0) != 0x9010) qilin::rt::fatal("LIBSND2: RPC function 0x%x (\"EzMIDI driver error: unknown command\")", fn);
    std::lock_guard g(sys_.lock());
    if (init_) qilin::rt::fatal("LIBSND2: initialised twice");
    auto arg = [&](size_t off) { return rd32(send, off); };
    Spu2& spu = sys_.spu();
    // sceSdInit, the voice manager over every voice but the two masks' (the voices reserved for others: tbg2's
    // masks are 0 and 0xf, the four voices of core 1 that LIBPCM's streams start at), the effect area, master
    // volumes. Read from the modules: LIBSND2 (0x14d0) counts the masks' bits and gives MODHSYN 48 minus that many
    // voices, then passes the masks to MODHSYN's export 8, which moves those voices from its free list to a
    // reserved one; its allocator (0x6cac) takes only from the free list. VMIXEL/VMIXER = ~mask is LIBSND2's write;
    // MODHSYN then sets its own voices' sends at each key-on from the sample (start_note).
    spu.reset();
    for (unsigned core = 0; core < 2; ++core) {
        const uint32_t mask = arg(4 * core) & 0xffffff;
        spu.set_switch(static_cast<uint16_t>(Spu2::kVmixEL << 8 | core), ~mask & 0xffffff);
        spu.set_switch(static_cast<uint16_t>(Spu2::kVmixER << 8 | core), ~mask & 0xffffff);
        for (unsigned v = 0; v < 24; ++v)
            if (!(mask >> v & 1)) voices_.push_back({core, v});
        // The effect area ends at the init struct's address for the core (the game: 0x1ffff and 0x1fffff), else there.
        uint32_t eea = arg(0x20 + 4 * core);
        if ((eea & 0x1ffff) != 0x1ffff) eea = core ? 0x1fffff : 0x1ffff;
        spu.set_addr(static_cast<uint16_t>(Spu2::kEea << 8 | core), eea);
        set_effect(core, 0x105, 0xfff, 0xfff, 0, 0);  // the module's own start: hall, area cleared
        // Then its effect state: mode 0 (off) is set at the first tick and the depth faded in from 0.
        effect_[core] = Effect{};
        effect_command(core, 0, 0, 0, 0, 0);
        spu.set_param(static_cast<uint16_t>(Spu2::kMvolL << 8 | 0x80 | core), 0x3fff);
        spu.set_param(static_cast<uint16_t>(Spu2::kMvolR << 8 | 0x80 | core), 0x3fff);
    }
    // LIBSND2 (0x37d0) then gives MODHSYN's export 19 its voice count less 8: the SE ports' notes (its HD note sound
    // effects, through MODSEIN) hold at most that many voices (tbg2: 36 of 44), so the music always keeps 8. The export
    // takes 0..48 (a wrapped count is refused, 0 is no cap).
    se_cap_ = voices_.size() >= 8 && voices_.size() - 8 <= 48 ? static_cast<unsigned>(voices_.size() - 8) : 0;
    status_ee_ = arg(8);
    uint32_t base = arg(0x10), size = arg(0x14);
    if (static_cast<int32_t>(arg(0x1c)) > 0) base = arg(0x18), size = arg(0x10) + arg(0x14) - arg(0x18);
    if (!size || uint64_t{base} + size > Spu2::kRamBytes) qilin::rt::fatal("LIBSND2: sound-memory heap 0x%x + 0x%x", base, size);
    heap_ = {{base, size, false}};
    cmd_buf_ = sys_.iop().iop_alloc(0x400);
    if (!cmd_buf_) qilin::rt::fatal("LIBSND2: no IOP memory for the command buffer");
    const std::array<uint8_t, 0x400> zero{};
    sys_.iop().iop_write(cmd_buf_, zero);
    for (unsigned p = 0; p < 16; ++p) fader_[p].set(127, 0), wr16(status_, 0xc0 + 4 * p, 127);
    dirty_ = true;
    init_ = true;
    wr32(receive, 0, cmd_buf_);
}

Snd2Server::Instance* Snd2Server::find(uint32_t handle) {
    for (auto& in : instances_)
        if (in->handle == handle && !in->ending) return in.get();
    return nullptr;
}

Snd2Server::Instance* Snd2Server::find_id(int id) {
    for (auto& in : instances_)
        if (in->id == id) return in.get();
    return nullptr;
}

int Snd2Server::instance_state(uint32_t handle) const {
    for (unsigned i = 0; i < kSlots; ++i)
        if (rd16(status_, 4 * i) == handle && status_[4 * i + 2] == 1) return 1;
    return 0;
}

void Snd2Server::tick() {
    if (!init_) return;
    ++now_;
    SoundIop& iop = sys_.iop();
    // The command buffer: taken when it holds words.
    std::array<uint8_t, 4> count_bytes{};
    iop.iop_read(cmd_buf_ + 0x3ec, count_bytes);
    if (const uint32_t count = le32(count_bytes.data())) {
        std::array<uint8_t, 0x400> buf{};
        iop.iop_read(cmd_buf_, buf);
        const std::array<uint8_t, 4> zero{};
        iop.iop_write(cmd_buf_ + 0x3ec, zero);
        std::array<uint32_t, 0x100> w{};
        std::memcpy(w.data(), buf.data(), buf.size());
        wr32(status_, 0x104, w[0]);
        dirty_ = true;
        if (count > 0xfa) qilin::rt::fatal("LIBSND2: a command buffer of %u words", count);
        const uint32_t* p = &w[1];
        const uint32_t* end = &w[1] + count;
        while (p < end) command(p, end);
    }
    for (unsigned core = 0; core < 2; ++core) effect_tick(core);
    // The faders (0x9e00): the status word follows each one's whole part.
    for (unsigned p = 0; p < 16; ++p) {
        fader_[p].advance();
        const auto value = static_cast<uint16_t>(fader_[p].get());
        if (rd16(status_, 0xc0 + 4 * p) != value) wr16(status_, 0xc0 + 4 * p, value), dirty_ = true;
    }
    // Voices that ended are free again.
    Spu2& spu = sys_.spu();
    for (OwnedVoice& v : voices_)
        if (v.owner >= 0 && !v.pending && v.started != now_ && !spu.voice_on(v.core, v.voice)) free_voice(v);  // (key-on is taken at the next sample)
    // Voices waiting for the one they took to be quiet.
    for (OwnedVoice& v : voices_) {
        if (!v.pending || spu.envelope(v.core, v.voice) >= 1000) continue;
        key_on(v);
        if (Instance* owner = find_id(v.owner)) apply(*owner);
    }
    // Instances: volume fades, sequences, ends.
    for (auto& inp : instances_) {
        Instance& in = *inp;
        // The volume and the fade step, then the level (0x9fb4..0xa0b4); a fade at 0 stops the sound (0xa304,
        // 0xa634, 0xaa0c), a new level is sent on (0x4898, 0x4098, libpcm 10).
        in.volume.advance(), in.fade.advance();
        if (!in.ending && in.fade.get() == 0) {
            stop_instance(in);
            continue;
        }
        if (const int level = instance_level(in); level != in.sent && !in.ending) {
            in.sent = level;
            send_level(in);
        }
        if (in.player && !in.ending) {
            SeqSink sink(*this, in);
            if (!in.player->advance(1.0 / 240, sink)) in.player.reset();
        }
        const int pcm_state = in.pcm >= 0 && pcm_ ? pcm_->state(static_cast<uint32_t>(in.pcm)) : -1;
        if (pcm_state == 4) in.pcm_started = true;
        if (in.pcm >= 0 && pcm_ && (pcm_state < 0 || (in.pcm_started && pcm_state <= 1))) {
            pcm_->close(static_cast<uint32_t>(in.pcm));
            in.pcm = -1;
            in.ending = true;
        }
        const bool sounding = std::ranges::any_of(voices_, [&](const OwnedVoice& v) { return v.owner == in.id; });
        if (!sounding && !in.player && in.pcm < 0) in.ending = true;
    }
    for (auto it = instances_.begin(); it != instances_.end();) {
        if (!(*it)->ending) {
            ++it;
            continue;
        }
        const unsigned slot = (*it)->slot;
        if (rd16(status_, 4 * slot) == (*it)->handle) status_[4 * slot + 2] = 0, dirty_ = true;
        it = instances_.erase(it);
    }
    if (dirty_ && status_ee_) {
        iop.ee_write(status_ee_, status_);
        dirty_ = false;
    }
}

void Snd2Server::command(const uint32_t*& p, const uint32_t* end) {
    const uint32_t w = *p++;
    if (sys_.spu().tracing()) sys_.spu().trace("snd2 op %u 0x%08x%s", w >> 28, w, p < end ? "" : " (last word)");
    auto next = [&] {
        if (p >= end) qilin::rt::fatal("LIBSND2: command 0x%08x runs past the buffer's words", w);
        return *p++;
    };
    switch (w >> 28) {
    case 0: return;
    case 2: {
        const uint32_t temp = next();
        next();
        (void)temp;  // the IOP buffer the module reads through: not needed natively
        return load_bank((w >> 23) & 31, (w >> 22) & 1, w & 0x3fffff);
    }
    case 4: return unload((w >> 23) & 31);
    case 5: {
        Port& port = ports_[(w >> 24) & 15];
        if ((w >> 10) & 1) port.bank = -1;
        else port.bank = static_cast<int>((w >> 19) & 31), port.group_base = (w >> 11) & 0xff;
        return;
    }
    case 6: {
        const uint32_t w1 = next();
        return play_se((w >> 24) & 15, (w >> 15) & 0x1ff, (w >> 8) & 0x7f, w & 0xff, (w1 >> 21) & 0x3ff);
    }
    case 7: {
        // A fade-out (0x8fa8): the instance's fade to 0, the sound stopped when it gets there; at once with no time.
        // (It shared one volume with op 8, so a volume command during a fade-out cancelled the stop: the sound
        // played on.)
        Instance* in = find((w >> 14) & 0x3ff);
        if (!in) return;
        const int ticks = static_cast<int>(w & 0x1ff) * 4;
        if (!ticks) return stop_instance(*in);
        in->fade.set(0, ticks);
        return;
    }
    case 8: {
        // The volume (0x9384), its own ramp: it multiplies the fade, and 0 does not stop the sound.
        Instance* in = find((w >> 16) & 0x3ff);
        if (!in) return;
        in->volume.set(static_cast<int32_t>(w & 0x7f), static_cast<int32_t>((w >> 7) & 0x1ff) * 4);
        return;
    }
    case 9: {
        Instance* in = find((w >> 18) & 0x3ff);
        if (!in) return;
        in->pan = static_cast<int>(w & 0xff);  // the fade (bits 16-8) is not run: the game never sends this command
        return apply(*in);
    }
    case 10: {
        Instance* in = find((w >> 14) & 0x3ff);
        if (!in) return;
        const int v = sext(w & 0x3fff, 14);
        // Bit 27: cents (the EE computes them from a ratio); otherwise a raw offset, taken as 1/4096ths of the
        // pitch (unverified: the game sends 0 and 0x400).
        in->cents = (w >> 27) & 1 ? v : static_cast<int>(std::lround(1200.0 * std::log2(std::max(1.0 + v / 4096.0, 1.0 / 64))));
        return apply(*in);
    }
    case 13: {
        // Module 0x8d4: libsd's own mode (tbg2 sends 5, hall), core, delay, feedback; depths from the next word.
        // The mode was taken as 1-based, so the game's hall was studio C, and its mode 0 kept the effect running.
        const uint32_t w1 = next();
        if (sys_.spu().tracing()) sys_.spu().trace("snd2 effect c%u mode %u depth 0x%04x/0x%04x delay %u feedback %u", (w >> 9) & 1, (w >> 24) & 15, w1 >> 16, w1 & 0xffff, (w >> 17) & 0x3f, (w >> 10) & 0x3f);
        effect_command((w >> 9) & 1, (w >> 24) & 15, w1 >> 16, w1 & 0xffff, (w >> 17) & 0x3f, (w >> 10) & 0x3f);
        return;
    }
    case 15: {
        switch ((w >> 23) & 31) {
        case 0: {
            const unsigned group = w & 0xff;
            for (auto& in : instances_)
                if (group == 0xff || in->group == group) stop_instance(*in);
            return;
        }
        case 1: {
            // Fader n (0x9320): the faders are the SAF entries' byte 9, not the ports (tbg2's effects are fader 1,
            // its music 2; the effects on port 0 followed fader 0, which nothing moves).
            fader_[(w >> 16) & 15].set(static_cast<int32_t>(w & 0x7f), static_cast<int32_t>((w >> 7) & 0x1ff) * 4);
            return;
        }
        case 2: mono_ = (w & 15) == 1; for (auto& in : instances_) apply(*in); return;  // 0 stereo, 1 mono (unverified)
        default: break;
        }
        break;
    }
    default: break;
    }
    qilin::rt::fatal("LIBSND2: command word 0x%08x (opcode %u) is not implemented (docs/sound.md)", w, w >> 28);
}

// ---- Banks ----

void Snd2Server::load_bank(unsigned slot, bool toggle, uint32_t lsn) {
    wr32(status_, 0x100, (toggle ? 2u : 0u) | 1u);
    dirty_ = true;
    ++loads_;
    const bool posted = sys_.post([this, slot, toggle, lsn] {
        auto bank = std::make_unique<Bank>();
        int32_t result = 0;
        uint64_t off = 0;
        SoundDisc& disc = sys_.disc();
        for (;;) {
            std::array<uint8_t, 16> h{};
            if (!disc.read(lsn, off, h)) { result = -0x1e9; break; }
            const uint32_t tag = le32(h.data()), size = le32(&h[4]);
            off += 16;
            if (tag == kTagEnd) break;
            if (size > kMaxChunk) { result = -0x1ea; break; }
            std::vector<uint8_t> data(size);
            if (size && !disc.read(lsn, off, data)) { result = -0x1e9; break; }
            off += size;
            switch (tag) {
            case kTagSaf: bank->saf = std::move(data); break;
            case kTagHd: bank->hd_bytes = std::move(data); break;
            case kTagBd: bank->bd = std::move(data); break;
            case kTagSq: bank->sq = std::move(data); break;
            case kTagStrm: bank->strm = std::move(data); break;
            default: qilin::rt::fatal("LIBSND2: bank at LSN %u has a chunk tagged 0x%08x", lsn, tag);
            }
        }
        if (!result && !bank->hd_bytes.empty()) {
            bank->hd = HdBank::parse(bank->hd_bytes);
            if (bank->hd->body_size != bank->bd.size())
                qilin::rt::fatal("LIBSND2: bank at LSN %u: its HD says 0x%x bytes of BD, the BD chunk has 0x%zx", lsn, bank->hd->body_size, bank->bd.size());
        }
        if (!result && !bank->sq.empty()) bank->sequences = parse_sq(bank->sq);
        {
            std::lock_guard g(sys_.lock());
            finish_load(slot, toggle, result ? nullptr : std::move(bank), result);
        }
        --loads_;
    });
    if (!posted) --loads_;  // the worker has stopped (the program is ending): the load never runs
}

void Snd2Server::finish_load(unsigned slot, bool toggle, std::unique_ptr<Bank> bank, int32_t result) {
    if (bank && !bank->bd.empty()) {
        bank->bd_address = spu_alloc(static_cast<uint32_t>(bank->bd.size()));
        if (!bank->bd_address) result = -0x1ea, bank.reset();
        else sys_.spu().write_ram(bank->bd_address, bank->bd), bank->bd.clear(), bank->bd.shrink_to_fit();
    }
    if (bank) {
        unload(slot);
        banks_[slot] = std::move(bank);
    }
    wr32(status_, 0x100, toggle ? 2u : 0u);
    wr32(status_, 0x108, static_cast<uint32_t>(result));
    dirty_ = true;
}

void Snd2Server::unload(unsigned slot) {
    if (!banks_[slot]) return;
    for (auto& in : instances_)
        if (in->bank == slot) stop_instance(*in);
    if (banks_[slot]->bd_address) spu_free(banks_[slot]->bd_address);
    banks_[slot].reset();
}

// ---- Playing ----

void Snd2Server::play_se(unsigned port_no, unsigned se, unsigned volume, unsigned pan, uint32_t handle) {
    const Port& port = ports_[port_no];
    if (port.bank < 0 || !banks_[static_cast<size_t>(port.bank)]) return;  // no bank on the port: nothing plays
    const Bank& bank = *banks_[static_cast<size_t>(port.bank)];
    const size_t e = 0x10 + size_t(se) * 12;
    if (e + 12 > bank.saf.size()) qilin::rt::fatal("LIBSND2: SE %u is past the bank's SAF table (%zu bytes)", se, bank.saf.size());
    const uint8_t* entry = &bank.saf[e];
    unsigned slot = 0;
    while (slot < kSlots && status_[4 * slot + 2] == 1) ++slot;
    if (slot == kSlots) return;  // every slot busy: the module drops it too
    auto in = std::make_unique<Instance>();
    in->id = next_instance_++;
    in->handle = handle, in->slot = slot, in->bank = static_cast<unsigned>(port.bank), in->type = entry[0];
    in->port = port_no;
    in->group = (entry[5] + port.group_base) & 0xff;
    in->pan = static_cast<int>(pan);
    // The level from the start (0x96f0): volume and fade at 127, the entry's fader and byte 8. The entry's byte 4
    // and the command's volume are only an HD note's velocity (0xa454): they scaled sequences and streams too, and
    // tbg2's 27 music sequences have byte 4 at 0, so its sequenced music was silent.
    in->fader = entry[9] & 15u, in->saf_volume = entry[8];
    in->volume.set(127, 0), in->fade.set(127, 0);
    in->sent = instance_level(*in);
    in->chvol.fill(127), in->expr.fill(127), in->chpan.fill(64);
    wr16(status_, 4 * slot, static_cast<uint16_t>(handle));
    status_[4 * slot + 2] = 1;
    dirty_ = true;
    Instance& r = *in;
    instances_.push_back(std::move(in));
    switch (r.type) {
    case 4:  // an HD program's note
        if (!bank.hd) qilin::rt::fatal("LIBSND2: SE %u is an HD note and the bank has no HD", se);
    {
        // The note-on's velocity is the entry's byte 4 x the command's volume / 127 (0xa454; MODHSYN takes 0 as a
        // key-off, 0x2ac0: no note), then at once the level as a new velocity: that x min(level x 128 / 127, 128)
        // / 127 (0x3dec).
        const unsigned velocity = entry[4] * volume / 127;
        if (!velocity) return;
        r.se_velocity = velocity * se_level(r.sent) / 127;
        start_note(r, entry[1], entry[2], velocity, 0);
        return;
    }
    case 0: {  // an SQ sequence
        if (entry[1] >= bank.sequences.size() || !bank.sequences[entry[1]].start)
            qilin::rt::fatal("LIBSND2: SE %u names sequence %u of %zu", se, entry[1], bank.sequences.size());
        r.player = std::make_unique<SqPlayer>(bank.sq, bank.sequences[entry[1]]);
        send_level(r);  // its volume before it starts (0x4958)
        return;
    }
    case 5: {  // a PCM stream (unverified: the STRM entry's word 0 is where its 'PCM ' image starts in the chunk)
        if (!pcm_ || !pcm_->initialised()) qilin::rt::fatal("LIBSND2: SE %u is a PCM stream and LIBPCM is not initialised", se);
        const size_t s = 0x10 + size_t(entry[1]) * 64;
        if (bank.strm.size() < 8 || entry[1] >= le32(&bank.strm[4]) || s + 64 > bank.strm.size())
            qilin::rt::fatal("LIBSND2: SE %u names stream %u past the bank's STRM chunk", se, entry[1]);
        const uint32_t start = le32(&bank.strm[s]);
        // The next entry's word 0 ends this one; the last entry (or one whose successor's record is cut off) runs to
        // the chunk's end.
        const bool next = entry[1] + 1u < le32(&bank.strm[4]) && s + 64 + 4 <= bank.strm.size();
        const uint32_t end = next ? le32(&bank.strm[s + 64]) : static_cast<uint32_t>(bank.strm.size());
        if (start >= end || end > bank.strm.size()) qilin::rt::fatal("LIBSND2: stream %u's extent 0x%x..0x%x", entry[1], start, end);
        auto image = std::make_shared<std::vector<uint8_t>>(bank.strm.begin() + start, bank.strm.begin() + end);
        r.pcm = pcm_->open_memory(image, pcm_level(r.sent), pan);
        if (r.pcm < 0) r.ending = true;
        else apply(r);  // the port's fader from the start
        return;
    }
    default: qilin::rt::fatal("LIBSND2: SE %u has entry type %u (known: 0 sequence, 4 HD note, 5 PCM)", se, r.type);
    }
}

void Snd2Server::free_voice(OwnedVoice& v) {
    v.owner = -1, v.pending = false, v.released = false;
    v.freed = ++order_;
}

void Snd2Server::key_on(OwnedVoice& v) {
    Spu2& spu = sys_.spu();
    v.pending = false;
    v.started = now_, v.on_order = ++order_;
    const auto id = static_cast<uint16_t>(v.core | v.voice << 1);
    spu.set_param(static_cast<uint16_t>(Spu2::kAdsr1 << 8 | id), v.adsr1);
    spu.set_param(static_cast<uint16_t>(Spu2::kAdsr2 << 8 | id), v.adsr2);
    spu.set_addr(static_cast<uint16_t>(Spu2::kSsa << 8 | id), v.ssa);
    // MODHSYN's key-on (0x4268): the voice's dry and effect sends from the sample's attribute (bits 0-3: dry
    // left, dry right, effect left, effect right). They were all the init's VMIXEL/VMIXER: every note of the
    // module's went to the reverb, the samples the game made dry too (tbg2's banks: 253 dry, 362 both, 19 wet).
    const uint32_t bit = 1u << v.voice;
    auto send = [&](Spu2::Switch sw, unsigned on) {
        const auto reg = static_cast<uint16_t>(sw << 8 | v.core);
        spu.set_switch(reg, on ? spu.get_switch(reg) | bit : spu.get_switch(reg) & ~bit);
    };
    send(Spu2::kVmixL, v.attr & 1u), send(Spu2::kVmixR, v.attr & 2u);
    send(Spu2::kVmixEL, v.attr & 4u), send(Spu2::kVmixER, v.attr & 8u);
    if (spu.tracing()) {
        unsigned busy = 0, se = 0;
        for (const OwnedVoice& o : voices_) busy += o.owner >= 0 ? 1u : 0u, se += o.owner >= 0 && o.se ? 1u : 0u;
        spu.trace("snd2 note c%u v%u note %u attr 0x%02x busy %u se %u", v.core, v.voice, v.note, v.attr, busy, se);
    }
    spu.set_switch(static_cast<uint16_t>(Spu2::kKon << 8 | v.core), bit);
}

void Snd2Server::start_note(Instance& in, unsigned program, unsigned note, unsigned velocity, unsigned ch) {
    const Bank* bank = banks_[in.bank].get();
    if (!bank || !bank->hd) return;
    // The channel's pan is added per voice when the volumes are written (apply), as the module does (0x4c84).
    const auto voices = bank->hd->note_on(program, note, velocity, 64, 127, 0);
    const bool se = in.type == 4;  // an HD note SE (SAF type 4); type 0, a sequence, plays on the MIDI ports
    Spu2& spu = sys_.spu();
    const uint16_t kKoffGroup = 0xc021;  // MODHSYN's ADSR2 for a cut: sustain and release at once (0x70b4, 0x6568)
    for (const HdBank::Voice& hv : voices) {
        if (spu.tracing()) spu.trace("snd2 note bank %u program %u note %u attr 0x%02x group %u", in.bank, program, note, hv.attr, hv.group);
        // The sample's group (0x70b4): the channel's voices of the same group are cut (a fast release) and freed.
        // (Groups were ignored: tbg2's 62 grouped samples rang on over one another.)
        if (hv.group)
            for (OwnedVoice& o : voices_) {
                if (o.owner != in.id || o.channel != ch || o.group != hv.group) continue;
                if (!o.pending) {
                    const auto id = static_cast<uint16_t>(o.core | o.voice << 1);
                    spu.set_param(static_cast<uint16_t>(Spu2::kAdsr2 << 8 | id), kKoffGroup);
                    if (!o.released) spu.set_switch(static_cast<uint16_t>(Spu2::kKoff << 8 | o.core), 1u << o.voice);
                }
                free_voice(o);
            }
        // MODHSYN's allocator (0x6cac): the sample's core (attribute bit 4 core 0, bit 5 core 1), else the core with
        // more free voices (core 0 on a tie); there, the voice freed longest ago.
        const unsigned asked = hv.attr & 0x30u;
        const bool one = asked == 0x10u || asked == 0x20u;
        unsigned cores = asked;
        if (!one) {
            std::array<unsigned, 2> idle{};
            for (const OwnedVoice& o : voices_) idle[o.core & 1] += o.owner < 0 ? 1u : 0u;
            cores = idle[0] < idle[1] ? 0x20u : 0x10u;
        }
        const unsigned allowed = one ? asked : 0x30u;  // (the steals look on both cores for either)
        auto on = [](const OwnedVoice& o, unsigned mask) { return (mask >> (4 + (o.core & 1)) & 1) != 0; };
        // An HD note sound effect plays on MODHSYN's SE ports (LIBSND2 sends it through MODSEIN), a sequence's note on
        // its MIDI ports; the voice remembers which (+0x57). With the SE ports holding their cap (export 19), the SE
        // note-on (0x7a74) takes one of their own playing voices even with others free (0x8618), else drops the note.
        unsigned se_busy = 0;
        for (const OwnedVoice& o : voices_) se_busy += o.owner >= 0 && o.se ? 1u : 0u;
        const bool capped = se && se_cap_ && se_busy >= se_cap_;
        OwnedVoice* v = nullptr;
        if (!capped)
            for (OwnedVoice& o : voices_)
                if (o.owner < 0 && on(o, cores) && (!v || o.freed < v->freed)) v = &o;
        // No free voice: the module's steals, core 1's voices first, each core's oldest first.
        auto by_order = [&](bool pending) {
            std::vector<OwnedVoice*> list;
            for (unsigned core : {1u, 0u})
                for (OwnedVoice& o : voices_)
                    if (o.owner >= 0 && o.pending == pending && (o.core & 1) == core && on(o, allowed)) list.push_back(&o);
            std::stable_sort(list.begin(), list.end(), [](const OwnedVoice* x, const OwnedVoice* y) {
                return (x->core & 1) != (y->core & 1) ? (x->core & 1) > (y->core & 1) : x->on_order < y->on_order;
            });
            return list;
        };
        // Which playing voices a steal may take: a sequence's note only the MIDI ports' (0x6d50 and 0x6f54 skip a sound
        // effect's voice: a music note took them too); a sound effect at the cap only the SE ports' (0x8618), under it
        // the MIDI ports' (0x8840), or any with no cap.
        const int kind = !se ? 0 : capped ? 1 : se_cap_ ? 0 : -1;
        if (!v) {
            // 0x6d50 / 0x8618, over the playing voices: the lowest state (released before held), then the lowest
            // priority not above the new note's, then the lowest envelope; it is keyed off, the new note keyed on once it
            // is quiet. (The oldest voice was taken, a held note before a released one.)
            unsigned best_state = 3, best_priority = hv.priority;
            int32_t best_env = 0xffff;
            for (OwnedVoice* o : by_order(false)) {
                if (kind >= 0 && o->se != (kind == 1)) continue;
                const unsigned state = o->released ? 0u : 2u;
                const int32_t env = spu.envelope(o->core, o->voice);
                if (state < best_state) {
                    if (o->priority > hv.priority) continue;
                } else if (state != best_state || o->priority > best_priority || (o->priority == best_priority && env >= best_env)) {
                    continue;
                }
                v = o, best_state = state, best_priority = o->priority, best_env = env;
            }
            if (v) {
                spu.set_switch(static_cast<uint16_t>(Spu2::kKoff << 8 | v->core), 1u << v->voice);
                if (spu.tracing())
                    spu.trace("snd2 steal c%u v%u %s for %s envelope 0x%04x %s", v->core, v->voice, v->se ? "se" : "music", se ? "se" : "music",
                              static_cast<unsigned>(spu.envelope(v->core, v->voice)), v->released ? "released" : "held");
            }
        }
        if (!v && !capped) {
            // 0x6f54 / 0x889c: a voice still waiting for its key-on, the lowest priority not above the new note's (a
            // sequence's note: only a waiting music note).
            unsigned best_priority = hv.priority + 1u;
            for (OwnedVoice* o : by_order(true))
                if ((se || !o->se) && o->priority < best_priority) v = o, best_priority = o->priority;
        }
        if (!v) {  // every voice is a more important note's: the module drops this one
            if (spu.tracing()) spu.trace("snd2 drop %s bank %u program %u note %u%s", se ? "se" : "music", in.bank, program, note, capped ? " (SE cap)" : "");
            continue;
        }
        v->owner = in.id, v->channel = ch, v->note = note, v->released = false, v->se = se;
        v->pitch = hv.pitch, v->level = hv.level, v->pan = hv.pan, v->group = hv.group, v->priority = hv.priority;
        v->volumes = hv.volumes, v->curve = hv.curve;
        v->bend_low = hv.bend_low, v->bend_high = hv.bend_high;
        v->ssa = bank->bd_address + hv.bd_offset, v->adsr1 = hv.adsr1, v->adsr2 = hv.adsr2, v->attr = hv.attr;
        v->on_order = ++order_;
        // The tick keys a voice on only once its envelope is under 1000 (0x393c): a stolen voice first releases.
        if (spu.envelope(v->core, v->voice) < 1000) key_on(*v);
        else v->pending = true;
    }
    apply(in);
}

void Snd2Server::key_off(Instance& in, unsigned ch, unsigned note) {
    for (OwnedVoice& v : voices_) {
        if (v.owner != in.id || v.channel != ch || (note <= 0x7f && v.note != note) || v.released) continue;
        if (v.pending) {
            free_voice(v);  // (0x5de4: one not keyed on yet is freed)
            continue;
        }
        sys_.spu().set_switch(static_cast<uint16_t>(Spu2::kKoff << 8 | v.core), 1u << v.voice);
        v.released = true;
    }
}

void Snd2Server::stop_instance(Instance& in) {
    for (OwnedVoice& v : voices_)
        if (v.owner == in.id) {
            if (!v.pending) sys_.spu().set_switch(static_cast<uint16_t>(Spu2::kKoff << 8 | v.core), 1u << v.voice);
            free_voice(v);
        }
    if (in.pcm >= 0 && pcm_) pcm_->close(static_cast<uint32_t>(in.pcm));
    in.pcm = -1;
    in.player.reset();
    in.ending = true;
}

// The volume LIBSND2 gives each of MODHSYN's eight ports (sceHSyn's export 10 at 0x2878, after the init). Its loop before
// that one (0x2824, 0x100) passes MODMIDI's context to the same export, so it writes into MODMIDI's port data, not a
// synth port's volume.
constexpr uint32_t kPortVolume = 0x148;

int Snd2Server::instance_level(const Instance& in) const {
    const int64_t f = fader_[in.fader & 15].get(), v = in.volume.get(), d = in.fade.get();
    return static_cast<int>(f * v * d * in.saf_volume / (127 * 127 * 127));
}

void Snd2Server::send_level(Instance& in) {
    switch (in.type) {
    case 4:
        // 0x4098: the level alone, x 128 / 127 at most 128; it replaces the note-on's velocity, so the entry's byte
        // 4 and op 6's volume drop out at the first change (op 6 and op 8 multiply only until then).
        in.se_velocity = se_level(in.sent);
        break;
    case 0:
        // 0x4898 -> MODMIDI export 17 (0x2064, channel 0xff): the context master at the level x 128 / 127 (at most
        // 128, unity), every channel's CC 7 sent again scaled by it (0x1fec). It was taken as export 18 (0x2154),
        // the channels' CC 7 field itself: the level replaced the song's volumes until its next CC 7, after which
        // the channel played at the song's volume with the fader ignored (tbg2's music fader of 41 lost on 206 of
        // its 233 sequence channels, which set CC 7 before their first note).
        in.master = se_level(in.sent);
        break;
    default: break;
    }
    apply(in);
}

void Snd2Server::apply(Instance& in) {
    // The port's fader is the one the instance was played on (it was the first port showing the instance's bank, so
    // a sound on a second port sharing that bank followed the other port's fader), and it scales PCM streams too
    // (a port fade-out left a streamed sound at full volume).
    if (in.pcm >= 0 && pcm_) {
        pcm_->set_volume(static_cast<uint32_t>(in.pcm), mute_ & 4u ? 0u : pcm_level(in.sent), 0);
        return;
    }
    Spu2& spu = sys_.spu();
    // An HD note SE's volume is a velocity (LIBSND2 0x3dec/0x4098 send it through MODSEIN's export 11, MODHSYN's
    // 0xab34 takes it) through the sample set's curve, the level recomputed before the port volume and the 0x3fff
    // limit. Velocity 0 is 1, as the curve takes it (0x91a4): a sound at volume 0 still plays, at velocity 1. A
    // sequence's volume is its channels' (send_level): neither is a factor after the limit.
    const unsigned se_velocity = in.se_velocity;
    // The module's channel volume and expression are 0..128 (v x 128 / 127; a fresh channel is at 128, the full
    // level: it was 100 here, and 27 of tbg2's sequences start a channel without setting it).
    auto cc = [](unsigned v) { return std::min(v, 127u) * 128 / 127; };
    const bool muted = (mute_ >> (in.type == 0 ? 0 : in.type == 4 ? 1 : 2) & 1) != 0;
    for (OwnedVoice& v : voices_) {
        if (v.owner != in.id || v.pending) continue;
        // MODMIDI's CC 7 as it sends it (0x1218): the song's field x the channel master (0x80) x the context master.
        const unsigned chvol = std::min(in.chvol[v.channel] * 128u * in.master >> 14, 127u);
        // Then x the port's volume >> 8 (0x47f0): LIBSND2 sets every MODHSYN port to 0x148 (0x2878; MODHSYN's own
        // default is 0x100), so its notes are 1.28 x the level they had here, still held to 0x3fff after the pan.
        const uint32_t note_level = in.type == 4 ? v.volumes * velocity_curve(se_velocity, v.curve) >> 14 : v.level;
        const uint32_t level = muted ? 0u : (cc(chvol) * cc(in.expr[v.channel]) * note_level >> 14) * kPortVolume >> 8;  // (0x49ac)
        // The pan with the channel's as it is now (0x4c84; a pan change moved only notes started after it).
        const int chpan = std::max(int(in.chpan[v.channel]) - 64, -63) + in.pan - 64;
        const PanGains g = pan_gains(v.pan, chpan);
        double l = std::min(level * g.left >> 7, 0x3fffu), r = std::min(level * g.right >> 7, 0x3fffu);
        if (mono_) l = r = (l + r) / 2;
        const auto id = static_cast<uint16_t>(v.core | v.voice << 1);
        spu.set_param(static_cast<uint16_t>(Spu2::kVolL << 8 | id), static_cast<uint16_t>(std::lround(std::min(l, 16383.0))));
        spu.set_param(static_cast<uint16_t>(Spu2::kVolR << 8 | id), static_cast<uint16_t>(std::lround(std::min(r, 16383.0))));
        // The bend through the split's ranges (it was 2 semitones each way for every split; tbg2 has 12 that bend
        // only up, by 24).
        const double cents = in.cents + bend_fine(in.bend[v.channel], v.bend_low, v.bend_high) * 100.0 / 128;
        spu.set_param(static_cast<uint16_t>(Spu2::kPitch << 8 | id),
                      static_cast<uint16_t>(std::clamp(std::lround(v.pitch * std::exp2(cents / 1200)), 0l, 0x3fffl)));
    }
}

}  // namespace tokyobus::sound
