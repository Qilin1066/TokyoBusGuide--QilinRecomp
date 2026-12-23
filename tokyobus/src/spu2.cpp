// The SPU2 (spu2.hpp; docs/sound.md for the hardware behaviour followed and what is approximate).
#include "spu2.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <numbers>

#include "qilin/rt/report.hpp"

namespace tokyobus::sound {

namespace {

// The voice of a libsd voice id (bits 5-1). The SPU2 has 24 voices a core: 24-31 name none (taking them modulo 24
// made voice 25 change voice 1's registers), so they are refused as an unknown id is.
unsigned voice_of(uint16_t id, const char* call) {
    const unsigned v = (id >> 1) & 31;
    if (v >= Spu2::kVoices) qilin::rt::fatal("SPU2: %s with voice %u in id 0x%04x (a core has 24)", call, v, id);
    return v;
}

constexpr int32_t kFilters[5][2] = {{0, 0}, {60, 0}, {115, -52}, {98, -55}, {122, -60}};

int32_t clamp16(int32_t v) { return std::clamp(v, -0x8000, 0x7fff); }

// The reverb's resampling filter: 39 taps, a half-band low-pass (cut-off at a quarter of 48 kHz), computed here (a
// windowed sinc, Blackman window) rather than copied, in 1/32768ths summing to 32768. Every other tap but the centre
// is 0, so the zero-stuffed output's two phases each sum to half: doubled, a steady level passes unchanged.
constexpr int kReverbTaps = 39;
const std::array<int32_t, kReverbTaps>& reverb_fir() {
    static const std::array<int32_t, kReverbTaps> table = [] {
        std::array<double, kReverbTaps> h{};
        double sum = 0;
        for (int k = 0; k < kReverbTaps; ++k) {
            const int n = k - kReverbTaps / 2;
            const double ideal = n == 0 ? 0.5 : (n % 2 ? std::sin(std::numbers::pi * n / 2) / (std::numbers::pi * n) : 0.0);
            const double t = 2 * std::numbers::pi * k / (kReverbTaps - 1);
            h[k] = ideal * (0.42 - 0.5 * std::cos(t) + 0.08 * std::cos(2 * t));
            sum += h[k];
        }
        std::array<int32_t, kReverbTaps> q{};
        int32_t total = 0;
        for (int k = 0; k < kReverbTaps; ++k) total += q[k] = static_cast<int32_t>(std::lround(h[k] / sum * 32768.0));
        q[kReverbTaps / 2] += 32768 - total;  // the rounding to the centre tap
        return q;
    }();
    return table;
}

// One output of the filter over the 64-entry ring ending at `n`.
int32_t reverb_filter(const std::array<int32_t, 64>& ring, uint32_t n) {
    const auto& h = reverb_fir();
    int64_t acc = 0;
    for (int k = 0; k < kReverbTaps; ++k) acc += int64_t{h[k]} * ring[(n - static_cast<uint32_t>(k)) & 63];
    return static_cast<int32_t>(acc >> 15);
}

}  // namespace

void decode_adpcm_block(const uint8_t* block, int16_t* out28, int32_t history[2]) {
    unsigned shift = block[0] & 0x0f;
    if (shift > 12) shift = 9;  // the hardware treats 13-15 as 9
    const unsigned filter = std::min<unsigned>((block[0] >> 4) & 7, 4);  // 5-7 are not valid filters: as 4
    const int32_t f0 = kFilters[filter][0], f1 = kFilters[filter][1];
    for (size_t i = 0; i < kAdpcmBlockSamples; ++i) {
        const uint8_t byte = block[2 + i / 2];
        const int32_t nibble = (i & 1) ? (byte >> 4) : (byte & 0x0f);
        // Sign-extend the nibble into the top of 16 bits, then shift down.
        const int32_t raw = static_cast<int16_t>(static_cast<uint16_t>(nibble << 12)) >> shift;
        const int32_t s = clamp16(raw + ((history[0] * f0 + history[1] * f1 + 32) >> 6));
        history[1] = history[0];
        history[0] = s;
        out28[i] = static_cast<int16_t>(s);
    }
}

const std::array<int16_t, 512>& gauss_table() {
    // A Gaussian kernel, sampled where the hardware's table puts its taps (g[j] weighs a sample at distance
    // (511.5 - j) / 256 from the point read), and scaled so that each phase's four weights add up to 0x7fff.
    static const std::array<int16_t, 512> table = [] {
        std::array<double, 512> k{};
        constexpr double sigma = 0.5;
        for (int j = 0; j < 512; ++j) {
            const double x = (511.5 - j) / 256.0;
            k[j] = std::exp(-x * x / (2 * sigma * sigma));
        }
        std::array<int16_t, 512> g{};
        for (int p = 0; p < 256; ++p) {
            const int idx[4] = {255 - p, 511 - p, 256 + p, p};
            double sum = 0;
            for (int i : idx) sum += k[i];
            int total = 0;
            for (int i : idx) {
                g[i] = static_cast<int16_t>(std::lround(k[i] / sum * 32767.0));
                total += g[i];
            }
            g[511 - p] = static_cast<int16_t>(g[511 - p] + (32767 - total));  // the rounding to the nearest tap
        }
        return g;
    }();
    return table;
}

EnvelopeStep envelope_step(unsigned rate, bool decreasing, bool exponential, int32_t level) {
    const int shift = static_cast<int>(rate >> 2);
    const int s = static_cast<int>(rate & 3);
    int32_t step = decreasing ? (-8 + s) : (7 - s);
    uint32_t cycles = 1;
    if (shift < 11)
        step *= 1 << (11 - shift);
    else
        cycles = 1u << (shift - 11);
    if (exponential && !decreasing && level > 0x6000) cycles *= 4;
    if (exponential && decreasing) step = (step * level) >> 15;
    return {step, cycles};
}

namespace {

// One step of an envelope counter; true when the level moved.
bool envelope_advance(uint32_t& counter, int32_t& level, unsigned rate, bool decreasing, bool exponential) {
    if (rate >= 0x7f) return false;  // the slowest rate never moves
    const EnvelopeStep e = envelope_step(rate, decreasing, exponential, level);
    if (++counter < e.cycles) return false;
    counter = 0;
    level = std::clamp(level + e.step, 0, 0x7fff);
    return true;
}

}  // namespace

void Adsr::tick(uint16_t adsr1, uint16_t adsr2) {
    switch (phase_) {
    case Phase::off:
        return;
    case Phase::attack: {
        const bool exp = adsr1 & 0x8000;
        const unsigned rate = (adsr1 >> 8) & 0x7f;
        if (rate == 0x7f) return;
        const EnvelopeStep e = envelope_step(rate, false, exp, level_);
        if (++counter_ >= e.cycles) {
            counter_ = 0;
            level_ += e.step;
            if (level_ >= 0x7fff) level_ = 0x7fff, phase_ = Phase::decay;
        }
        return;
    }
    case Phase::decay: {
        const unsigned rate = ((adsr1 >> 4) & 0x0f) << 2;
        const int32_t target = ((adsr1 & 0x0f) + 1) << 11;
        if (level_ <= target) {
            phase_ = Phase::sustain, counter_ = 0;
            return;
        }
        envelope_advance(counter_, level_, rate, true, true);
        if (level_ <= target) phase_ = Phase::sustain, counter_ = 0;
        return;
    }
    case Phase::sustain: {
        const bool exp = adsr2 & 0x8000, dec = adsr2 & 0x4000;
        const unsigned rate = (adsr2 >> 6) & 0x7f;
        envelope_advance(counter_, level_, rate, dec, exp);
        return;
    }
    case Phase::release: {
        const bool exp = adsr2 & 0x20;
        const unsigned rate = (adsr2 & 0x1f) << 2;
        envelope_advance(counter_, level_, rate, true, exp);
        if (level_ == 0) phase_ = Phase::off;
        return;
    }
    }
}

void Volume::set(uint16_t value) {
    reg_ = value;
    counter_ = 0;
    if (!(value & 0x8000)) level_ = static_cast<int16_t>(static_cast<uint16_t>(value << 1));
}

void Volume::tick() {
    if (!(reg_ & 0x8000)) return;
    const bool exp = reg_ & 0x4000, dec = reg_ & 0x2000, negative = reg_ & 0x1000;
    int32_t magnitude = negative ? -level_ : level_;
    magnitude = std::clamp(magnitude, 0, 0x7fff);
    envelope_advance(counter_, magnitude, reg_ & 0x7f, dec, exp);
    level_ = negative ? -magnitude : magnitude;
}

Spu2::Spu2() : ram_(kRamBytes) { reset(); }

void Spu2::reset() {
    std::fill(ram_.begin(), ram_.end(), uint8_t{0});
    for (Core& c : cores_) {
        c = Core{};
        c.eea = kRamBytes - 1;
        c.input.assign(2 * 4096, 0);
        // The state left by sceSdInit as the games rely on it (libsd 3.3's init, read from tbg2's LIBSD.IRX at
        // 0x1694..0x1870; docs/sound.md): every voice sent dry and to the effect on both sides; MMIX 0xff0 on core 0
        // and 0xffc on core 1 (core 0's output reaches core 1 dry, not through core 1's reverb: it was MMIX 0x0fff,
        // with core 0's mix fed into core 1's reverb again); AVOL 0x7fff on core 1 only; MVOL, EVOL and BVOL 0; an
        // envelope that holds at full level.
        c.vmixl = c.vmixr = c.vmixel = c.vmixer = 0xffffff;
        for (Voice& v : c.voices) v.adsr1 = 0x000f, v.adsr2 = 0x1fc0;
    }
    cores_[0].mmix = 0x0ff0, cores_[1].mmix = 0x0ffc;
    cores_[1].avol_l = cores_[1].avol_r = 0x7fff;
}

void Spu2::trace(const char* format, ...) const {
    if (!trace_) return;
    std::fprintf(trace_, "%llu ", static_cast<unsigned long long>(frames_));
    va_list args;
    va_start(args, format);
    std::vfprintf(trace_, format, args);
    va_end(args);
    std::fputc('\n', trace_);
}

void Spu2::set_param(uint16_t id, uint16_t value) {
    const unsigned param = id >> 8, core = id & 1;
    Core& c = cores_[core];
    if (param <= kVolxR && !(id & 0x80)) {
        Voice& v = c.voices[voice_of(id, "sceSdSetParam")];
        if (trace_ && value == 0 && param <= kPitch && v.adsr.phase() != Adsr::Phase::off) {
            const uint16_t old = param == kVolL ? v.vol_l.reg() : param == kVolR ? v.vol_r.reg() : v.pitch;
            if (old != 0)
                trace("%s0 c%u v%u (was 0x%04x, envelope 0x%04x)", param == kPitch ? "pitch" : param == kVolL ? "voll" : "volr",
                      core, (id >> 1) & 31u, old, static_cast<unsigned>(v.adsr.level()));
        }
        switch (param) {
        case kVolL: v.vol_l.set(value); break;
        case kVolR: v.vol_r.set(value); break;
        case kPitch: v.pitch = value; break;
        case kAdsr1: v.adsr1 = value; break;
        case kAdsr2: v.adsr2 = value; break;
        case kEnvx: v.adsr.set_level(value & 0x7fff); break;
        default: break;  // VOLXL/VOLXR are read-only
        }
        return;
    }
    switch (param) {
    case kMmix: c.mmix = value; return;
    case kMvolL: c.mvol_l.set(value); return;
    case kMvolR: c.mvol_r.set(value); return;
    case kEvolL: c.evol_l = static_cast<int16_t>(value); return;
    case kEvolR: c.evol_r = static_cast<int16_t>(value); return;
    case kAvolL: c.avol_l = static_cast<int16_t>(value); return;
    case kAvolR: c.avol_r = static_cast<int16_t>(value); return;
    case kBvolL:
    case kBvolR: {
        int16_t& bvol = param == kBvolL ? c.bvol_l : c.bvol_r;
        if (trace_ && static_cast<int16_t>(value) != bvol)
            trace("bvol%c c%u 0x%04x (queued %zu)", param == kBvolL ? 'l' : 'r', core, value, c.input_count);
        bvol = static_cast<int16_t>(value);
        return;
    }
    default: qilin::rt::fatal("SPU2: sceSdSetParam with an unknown parameter id 0x%04x", id);
    }
}

uint16_t Spu2::get_param(uint16_t id) const {
    const unsigned param = id >> 8, core = id & 1;
    const Core& c = cores_[core];
    if (param <= kVolxR && !(id & 0x80)) {
        const Voice& v = c.voices[voice_of(id, "sceSdGetParam")];
        switch (param) {
        case kVolL: return v.vol_l.reg();
        case kVolR: return v.vol_r.reg();
        case kPitch: return v.pitch;
        case kAdsr1: return v.adsr1;
        case kAdsr2: return v.adsr2;
        case kEnvx: return static_cast<uint16_t>(v.adsr.level());
        case kVolxL: return static_cast<uint16_t>(v.vol_l.current());
        case kVolxR: return static_cast<uint16_t>(v.vol_r.current());
        default: break;
        }
    }
    switch (param) {
    case kMmix: return c.mmix;
    case kMvolL: return c.mvol_l.reg();
    case kMvolR: return c.mvol_r.reg();
    case kEvolL: return static_cast<uint16_t>(c.evol_l);
    case kEvolR: return static_cast<uint16_t>(c.evol_r);
    case kAvolL: return static_cast<uint16_t>(c.avol_l);
    case kAvolR: return static_cast<uint16_t>(c.avol_r);
    case kBvolL: return static_cast<uint16_t>(c.bvol_l);
    case kBvolR: return static_cast<uint16_t>(c.bvol_r);
    case kMvolxL: return static_cast<uint16_t>(c.mvol_l.current());
    case kMvolxR: return static_cast<uint16_t>(c.mvol_r.current());
    default: qilin::rt::fatal("SPU2: sceSdGetParam with an unknown parameter id 0x%04x", id);
    }
}

void Spu2::set_switch(uint16_t id, uint32_t value) {
    Core& c = cores_[id & 1];
    value &= 0xffffff;
    switch (id >> 8) {
    case kPmon: c.pmon = value & ~1u; return;  // voice 0 has no previous voice
    case kNon: c.non = value; return;
    // Both latch until the next sample. A key on after a key off of the same voice is a restart (the key off is
    // dropped); a key off after a key on still releases it once it has started (a short blip, not a held note).
    case kKon: c.kon_pending |= value; c.koff_pending &= ~value; return;
    case kKoff: c.koff_pending |= value; return;
    case kEndx: c.endx = value; return;  // (a write clears it on the hardware; libsd doesn't write it)
    case kVmixL: c.vmixl = value; return;
    case kVmixEL: c.vmixel = value; return;
    case kVmixR: c.vmixr = value; return;
    case kVmixER: c.vmixer = value; return;
    default: qilin::rt::fatal("SPU2: sceSdSetSwitch with an unknown switch id 0x%04x", id);
    }
}

uint32_t Spu2::get_switch(uint16_t id) const {
    const Core& c = cores_[id & 1];
    switch (id >> 8) {
    case kPmon: return c.pmon;
    case kNon: return c.non;
    case kKon: return c.kon_pending;
    case kKoff: return c.koff_pending;
    case kEndx: return c.endx;
    case kVmixL: return c.vmixl;
    case kVmixEL: return c.vmixel;
    case kVmixR: return c.vmixr;
    case kVmixER: return c.vmixer;
    default: qilin::rt::fatal("SPU2: sceSdGetSwitch with an unknown switch id 0x%04x", id);
    }
}

void Spu2::set_addr(uint16_t id, uint32_t a) {
    Core& c = cores_[id & 1];
    a &= kRamBytes - 1;
    const unsigned which = id >> 8;
    if (which >= kSsa) {
        Voice& v = c.voices[voice_of(id, "sceSdSetAddr")];
        switch (which) {
        case kSsa: v.ssa = a & ~15u; return;
        case kLsax: v.lsa = a & ~15u, v.lsa_written = true; return;
        case kNax: v.nax = a & ~15u; return;
        default: break;
        }
    }
    switch (which) {
    case kEsa: c.esa = a & ~1u; c.reverb_pos = 0; return;  // (past EEA: no work area, reverb_words)
    case kEea: c.eea = a | 0x1ffff; return;  // the end is a 128 KiB boundary's last byte
    case kTsa: c.tsa = a; return;
    case kIrqa: c.irqa = a; return;
    default: qilin::rt::fatal("SPU2: sceSdSetAddr with an unknown address id 0x%04x", id);
    }
}

uint32_t Spu2::get_addr(uint16_t id) const {
    const Core& c = cores_[id & 1];
    const unsigned which = id >> 8;
    if (which >= kSsa) {
        const Voice& v = c.voices[voice_of(id, "sceSdGetAddr")];
        switch (which) {
        case kSsa: return v.ssa;
        case kLsax: return v.lsa;
        case kNax: return v.nax;
        default: break;
        }
    }
    switch (which) {
    case kEsa: return c.esa;
    case kEea: return c.eea;
    case kTsa: return c.tsa;
    case kIrqa: return c.irqa;
    default: qilin::rt::fatal("SPU2: sceSdGetAddr with an unknown address id 0x%04x", id);
    }
}

void Spu2::set_core_attr(uint16_t id, uint16_t value) {
    const unsigned attr = id >> 1;
    if (attr == 0 || attr > kSpdifMode) qilin::rt::fatal("SPU2: sceSdSetCoreAttr with an unknown attribute 0x%04x", id);
    Core& c = cores_[id & 1];
    c.attr[attr] = value;
    if (attr == kEffectEnable) {
        // Switched on: the resampling filters start from silence, not from what they held when it went off.
        if (value != 0 && !c.effect_on) reverb_clear_state(c);
        c.effect_on = value != 0;
    }
}

uint16_t Spu2::get_core_attr(uint16_t id) const {
    const unsigned attr = id >> 1;
    if (attr == 0 || attr > kSpdifMode) qilin::rt::fatal("SPU2: sceSdGetCoreAttr with an unknown attribute 0x%04x", id);
    return cores_[id & 1].attr[attr];
}

void Spu2::write_ram(uint32_t a, std::span<const uint8_t> bytes) {
    for (size_t i = 0; i < bytes.size(); ++i) ram_[(a + i) & (kRamBytes - 1)] = bytes[i];
}

void Spu2::read_ram(uint32_t a, std::span<uint8_t> bytes) const {
    for (size_t i = 0; i < bytes.size(); ++i) bytes[i] = ram_[(a + i) & (kRamBytes - 1)];
}

void Spu2::set_effect_attr(unsigned core, unsigned mode, int16_t depth_l, int16_t depth_r, unsigned delay, unsigned feedback) {
    Core& c = cores_[core & 1];
    const unsigned m = mode & 0xff;
    if (m > 9) qilin::rt::fatal("SPU2: sceSdSetEffectAttr mode 0x%x on core %u: no such preset", mode, core & 1);
    c.evol_l = depth_l;
    c.evol_r = depth_r;
    if (!have_presets_) {
        if (m != 0)
            qilin::rt::fatal("SPU2: sceSdSetEffectAttr mode %u on core %u: libsd's presets were not loaded (the disc's "
                             "LIBSD.IRX, docs/sound.md)", m, core & 1);
        c.reverb = Reverb{};
        return;
    }
    const EffectPreset& p = presets_[m];
    std::array<uint16_t, 32> r = p.regs;
    enum { dAPF1, dAPF2, vIIR, vC1, vC2, vC3, vC4, vWALL, vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2,
           mRCOMB2, dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4, dLDIFF, dRDIFF, mLAPF1, mRAPF1,
           mLAPF2, mRAPF2, vLIN, vRIN };
    if (m == 7 || m == 8) {
        // libsd's echo/delay: the delay (0-127) moves the same-side reflection and its partners; the feedback (0-127)
        // is the wall volume (x 258, so 127 is 0x7ffe).
        const uint32_t d = (std::min(delay, 127u) + 1);
        const uint32_t d32 = d << 5;
        r[mLSAME] = static_cast<uint16_t>((d << 6) - r[dAPF1]);
        r[mRSAME] = static_cast<uint16_t>(d32 - r[dAPF2]);
        r[dLSAME] = static_cast<uint16_t>(r[dRSAME] + d32);
        r[mLCOMB1] = static_cast<uint16_t>(r[mRCOMB1] + d32);
        r[mLAPF1] = static_cast<uint16_t>(r[mLAPF2] + d32);
        r[mRAPF1] = static_cast<uint16_t>(r[mRAPF2] + d32);
        r[vWALL] = static_cast<uint16_t>(std::min(feedback, 127u) * 258);
    }
    // Offsets: libsd's 8-byte units are four 16-bit words of the work area.
    auto off = [&](int i) { return uint32_t(r[i]) * 4; };
    auto vol = [&](int i) { return static_cast<int16_t>(r[i]); };
    Reverb& v = c.reverb;
    v.dAPF1 = off(dAPF1), v.dAPF2 = off(dAPF2);
    v.vIIR = vol(vIIR), v.vCOMB1 = vol(vC1), v.vCOMB2 = vol(vC2), v.vCOMB3 = vol(vC3), v.vCOMB4 = vol(vC4);
    v.vWALL = vol(vWALL), v.vAPF1 = vol(vAPF1), v.vAPF2 = vol(vAPF2);
    v.mLSAME = off(mLSAME), v.mRSAME = off(mRSAME), v.mLCOMB1 = off(mLCOMB1), v.mRCOMB1 = off(mRCOMB1);
    v.mLCOMB2 = off(mLCOMB2), v.mRCOMB2 = off(mRCOMB2), v.dLSAME = off(dLSAME), v.dRSAME = off(dRSAME);
    v.mLDIFF = off(mLDIFF), v.mRDIFF = off(mRDIFF), v.mLCOMB3 = off(mLCOMB3), v.mRCOMB3 = off(mRCOMB3);
    v.mLCOMB4 = off(mLCOMB4), v.mRCOMB4 = off(mRCOMB4), v.dLDIFF = off(dLDIFF), v.dRDIFF = off(dRDIFF);
    v.mLAPF1 = off(mLAPF1), v.mRAPF1 = off(mRAPF1), v.mLAPF2 = off(mLAPF2), v.mRAPF2 = off(mRAPF2);
    v.vLIN = vol(vLIN), v.vRIN = vol(vRIN);
    // The work area ends at EEA and is the preset's size long.
    const uint32_t bytes = std::max<uint32_t>(p.size * 8, 16);
    c.esa = (c.eea + 1 - std::min(bytes, c.eea + 1)) & ~1u;
    c.reverb_pos = 0;
    reverb_clear_state(c);
    if (mode & 0x100)
        for (uint32_t a = c.esa; a <= c.eea; ++a) ram_[a & (kRamBytes - 1)] = 0;
}

bool find_effect_presets(std::span<const uint8_t> img, Spu2::EffectPresets& out) {
    auto h = [&](size_t o) { return uint16_t(img[o] | img[o + 1] << 8); };
    auto w = [&](size_t o) { return uint32_t(h(o)) | uint32_t(h(o + 2)) << 16; };
    constexpr size_t kRec = 0x44, kSizes = 40;
    for (size_t t = kSizes; t + 10 * kRec <= img.size(); t += 4) {
        bool ok = true;
        for (size_t m = 1; m < 10 && ok; ++m) ok = h(t + m * kRec + 0x40) == 0x8000 && h(t + m * kRec + 0x42) == 0x8000;
        if (!ok) continue;
        for (size_t m = 0; m < 10 && ok; ++m) {
            const uint32_t size = w(t - kSizes + 4 * m);
            ok = size != 0 && uint64_t{size} * 8 <= Spu2::kRamBytes;  // (in 64 bits: 0x20000000 x 8 wraps to 0)
            // Every offset of the preset lies inside its work area.
            for (size_t i = 0; i < 32 && ok && m; ++i)
                if (i != 2 && !(i >= 3 && i <= 9) && i < 30) ok = h(t + m * kRec + 4 + 2 * i) < size;
        }
        if (!ok) continue;
        for (size_t m = 0; m < 10; ++m) {
            out[m].size = w(t - kSizes + 4 * m);
            for (size_t i = 0; i < 32; ++i) out[m].regs[i] = h(t + m * kRec + 4 + 2 * i);
        }
        return true;
    }
    return false;
}

// ---- Sound data input ----
size_t Spu2::input_space(unsigned core) const {
    const Core& c = cores_[core & 1];
    return c.input.size() / 2 - c.input_count;
}
size_t Spu2::input_queued(unsigned core) const { return cores_[core & 1].input_count; }
size_t Spu2::input_push(unsigned core, const int16_t* lr, size_t frames) {
    Core& c = cores_[core & 1];
    const size_t cap = c.input.size() / 2;
    frames = std::min(frames, cap - c.input_count);
    for (size_t i = 0; i < frames; ++i) {
        const size_t w = (c.input_read + c.input_count + i) % cap;
        c.input[2 * w] = lr[2 * i];
        c.input[2 * w + 1] = lr[2 * i + 1];
    }
    c.input_count += frames;
    return frames;
}
void Spu2::input_clear(unsigned core) {
    if (trace_ && cores_[core & 1].input_count) trace("input clear c%u (%zu queued dropped)", core & 1, cores_[core & 1].input_count);
    Core& c = cores_[core & 1];
    c.input_read = c.input_count = 0;
}

// ---- Voices ----
void Spu2::Voice::fetch_block(Spu2& spu, unsigned core) {
    Core& c = spu.cores_[core];
    const uint8_t* block = &spu.ram_[nax & (kRamBytes - 1)];
    flags = block[1];
    if ((flags & kLoopStart) && !lsa_written) lsa = nax;
    if ((c.attr[kIrqEnable] != 0) && (c.irqa & ~15u) == nax && spu.on_irq) spu.on_irq(core);
    decode_adpcm_block(block, decoded.data(), history);
    index = 0;
}

int32_t Spu2::noise_tick(Core& c) {
    // The noise generator (public PS1/PS2 description): an LFSR clocked once a sample by the noise clock in its core's
    // attributes. Each core is a PS1 SPU of its own, with its own generator and clock (sceSdSetCoreAttr per core).
    const unsigned clock = c.attr[kNoiseClock] & 0x3f;
    const int32_t step = static_cast<int32_t>(clock & 3) + 4, shift = static_cast<int32_t>(clock >> 2);
    c.noise_timer -= step;
    const int32_t parity = ((c.noise_level >> 15) ^ (c.noise_level >> 12) ^ (c.noise_level >> 11) ^ (c.noise_level >> 10) ^ 1) & 1;
    if (c.noise_timer < 0) c.noise_level = ((c.noise_level << 1) | parity) & 0xffff;
    if (c.noise_timer < 0) c.noise_timer += 0x20000 >> shift;
    if (c.noise_timer < 0) c.noise_timer += 0x20000 >> shift;
    return static_cast<int16_t>(static_cast<uint16_t>(c.noise_level));
}

void Spu2::core_tick(unsigned index, int32_t ext_l, int32_t ext_r, int32_t& out_l, int32_t& out_r) {
    Core& c = cores_[index];
    const auto& g = gauss_table();
    const int32_t noise = noise_tick(c);

    // Key on/off are latched and take effect at the next sample.
    if (c.kon_pending | c.koff_pending) {
        for (unsigned i = 0; i < kVoices; ++i) {
            Voice& v = c.voices[i];
            if (c.kon_pending & (1u << i)) {
                if (trace_)
                    trace("kon c%u v%u ssa 0x%05x pitch 0x%04x adsr 0x%04x 0x%04x vol 0x%04x 0x%04x (envelope was 0x%04x)", index, i,
                          v.ssa, v.pitch, v.adsr1, v.adsr2, v.vol_l.reg(), v.vol_r.reg(), static_cast<unsigned>(v.adsr.level()));
                v.nax = v.ssa;
                v.lsa_written = false;
                v.counter = 0;
                v.taps = {};
                v.history[0] = v.history[1] = 0;
                v.adsr.key_on();
                c.endx &= ~(1u << i);
                v.fetch_block(*this, index);
            }
            if (c.koff_pending & (1u << i)) {
                if (trace_ && v.adsr.phase() != Adsr::Phase::off)
                    trace("koff c%u v%u envelope 0x%04x adsr2 0x%04x", index, i, static_cast<unsigned>(v.adsr.level()), v.adsr2);
                v.adsr.key_off();
            }
        }
        c.kon_pending = c.koff_pending = 0;
    }

    int32_t dry_l = 0, dry_r = 0, wet_l = 0, wet_r = 0;
    int32_t prev_out = 0;
    for (unsigned i = 0; i < kVoices; ++i) {
        Voice& v = c.voices[i];
        v.vol_l.tick();
        v.vol_r.tick();
        if (v.adsr.phase() == Adsr::Phase::off) {
            v.out = 0;
            prev_out = 0;
            continue;
        }
        const unsigned p = (v.counter >> 4) & 0xff;
        int32_t sample = (g[255 - p] * v.taps[0] + g[511 - p] * v.taps[1] + g[256 + p] * v.taps[2] + g[p] * v.taps[3]) >> 15;
        if (c.non & (1u << i)) sample = noise;
        sample = (sample * v.adsr.level()) >> 15;
        v.out = sample;

        // The step: PITCH, scaled by the previous voice's output under PMON (kept to 16 bits), then capped at
        // 0x4000 (four times: two octaves up). It was capped at 0x3fff, a hair flat at the top, and PMON's wrap lost.
        uint32_t step = v.pitch;
        if ((c.pmon >> i) & 1) step = static_cast<uint32_t>((static_cast<int64_t>(step) * (prev_out + 0x8000)) >> 15) & 0xffff;
        if (step > 0x3fff) step = 0x4000;
        v.counter += step;
        while (v.counter >= 0x1000) {
            v.counter -= 0x1000;
            // The next sample enters the taps; at a block's end the loop flags decide where to go.
            v.taps = {v.taps[1], v.taps[2], v.taps[3], v.decoded[v.index]};
            if (++v.index == kAdpcmBlockSamples) {
                if (v.flags & kLoopEnd) {
                    c.endx |= 1u << i;
                    if (v.flags & kLoopRepeat) {
                        v.nax = v.lsa;
                    } else {
                        if (trace_) trace("end c%u v%u at 0x%05x envelope 0x%04x", index, i, v.nax, static_cast<unsigned>(v.adsr.level()));
                        v.adsr.stop();
                        v.nax = (v.nax + kAdpcmBlockBytes) & (kRamBytes - 1);
                        break;
                    }
                } else {
                    v.nax = (v.nax + kAdpcmBlockBytes) & (kRamBytes - 1);
                }
                v.fetch_block(*this, index);
            }
        }
        v.adsr.tick(v.adsr1, v.adsr2);
        prev_out = sample;

        const int32_t l = (sample * v.vol_l.current()) >> 15, r = (sample * v.vol_r.current()) >> 15;
        if (c.vmixl & (1u << i)) dry_l += l;
        if (c.vmixr & (1u << i)) dry_r += r;
        if (c.vmixel & (1u << i)) wet_l += l;
        if (c.vmixer & (1u << i)) wet_r += r;
    }
    // The core's voice mix is 16 bits (the hardware keeps it so, and writes it to sound memory's output area): the
    // dry and effect sums saturate here, before the inputs are added. They were carried at full width into the
    // core's mix, so loud voices could be cancelled back into range by the other inputs instead of clipping.
    dry_l = clamp16(dry_l), dry_r = clamp16(dry_r), wet_l = clamp16(wet_l), wet_r = clamp16(wet_r);

    // Sound data input (AutoDMA): one frame per sample, silence when the ring has run dry.
    int32_t sin_l = 0, sin_r = 0;
    if (c.input_count) {
        const size_t cap = c.input.size() / 2;
        sin_l = (c.input[2 * c.input_read] * c.bvol_l) >> 15;
        sin_r = (c.input[2 * c.input_read + 1] * c.bvol_r) >> 15;
        c.input_read = (c.input_read + 1) % cap;
        --c.input_count;
    }
    const int32_t xin_l = (ext_l * c.avol_l) >> 15, xin_r = (ext_r * c.avol_r) >> 15;

    // MMIX (bit set: the path is on), in nibbles: 11-8 the voices, 7-4 the data input, 3-0 the external input (core
    // 0 has none: its low nibble is ignored); in each, dry left, dry right, effect left, effect right from the top.
    // (The voices and the external input were the other way round: a write of 0xfffc, "no external input to the
    // effect", took the voices off the effect instead.)
    const uint16_t m = index == 0 ? c.mmix & 0x0ff0 : c.mmix;
    int32_t mix_l = ((m >> 11) & 1 ? dry_l : 0) + ((m >> 3) & 1 ? xin_l : 0) + ((m >> 7) & 1 ? sin_l : 0);
    int32_t mix_r = ((m >> 10) & 1 ? dry_r : 0) + ((m >> 2) & 1 ? xin_r : 0) + ((m >> 6) & 1 ? sin_r : 0);
    const int32_t rin_l = ((m >> 9) & 1 ? wet_l : 0) + ((m >> 1) & 1 ? xin_l : 0) + ((m >> 5) & 1 ? sin_l : 0);
    const int32_t rin_r = ((m >> 8) & 1 ? wet_r : 0) + ((m >> 0) & 1 ? xin_r : 0) + ((m >> 4) & 1 ? sin_r : 0);

    if (c.effect_on) {
        reverb_tick(c, clamp16(rin_l), clamp16(rin_r));
        mix_l += (c.reverb_out_l * c.evol_l) >> 15;
        mix_r += (c.reverb_out_r * c.evol_r) >> 15;
    }

    c.mvol_l.tick();
    c.mvol_r.tick();
    out_l = (clamp16(mix_l) * c.mvol_l.current()) >> 15;
    out_r = (clamp16(mix_r) * c.mvol_r.current()) >> 15;
    if (c.attr[kMuteEnable]) out_l = out_r = 0;
}

// ---- Reverb: the PS1/PS2 algorithm (public description), run at half the rate (24 kHz) ----
// The work area's size in 16-bit words: 0 when ESA is past EEA (EEA + 1 - ESA wrapped to almost 4 Gi, and the reverb
// wrote all over sound memory, the voices' samples with it).
uint32_t Spu2::reverb_words(const Core& c) { return c.esa > c.eea ? 0 : (c.eea + 1 - c.esa) / 2; }

int16_t Spu2::reverb_read(const Core& c, uint32_t off) const {
    const uint32_t size = reverb_words(c);
    if (!size) return 0;
    const uint32_t a = c.esa + 2 * ((c.reverb_pos + off) % size);
    return static_cast<int16_t>(ram_[a & (kRamBytes - 1)] | (ram_[(a + 1) & (kRamBytes - 1)] << 8));
}

void Spu2::reverb_write(Core& c, uint32_t off, int32_t value) {
    const uint32_t size = reverb_words(c);
    if (!size) return;
    const uint32_t a = c.esa + 2 * ((c.reverb_pos + off) % size);
    const uint16_t v = static_cast<uint16_t>(clamp16(value));
    ram_[a & (kRamBytes - 1)] = static_cast<uint8_t>(v);
    ram_[(a + 1) & (kRamBytes - 1)] = static_cast<uint8_t>(v >> 8);
}

void Spu2::reverb_clear_state(Core& c) {
    c.reverb_hist_l.fill(0), c.reverb_hist_r.fill(0), c.reverb_up_l.fill(0), c.reverb_up_r.fill(0);
    c.reverb_n = 0;
    c.reverb_out_l = c.reverb_out_r = 0;
    c.reverb_phase = false;
}

void Spu2::reverb_tick(Core& c, int32_t in_l, int32_t in_r) {
    // The input goes through the low-pass and every other sample is worked on; the outputs, zero-stuffed back to
    // 48 kHz, go through it again (it was a two-sample average in and the mean of the last two out: the input's
    // upper half folded back into the reverb as noise, and the tail had steps between its samples).
    const uint32_t n = c.reverb_n++ & 63;
    c.reverb_hist_l[n] = in_l;
    c.reverb_hist_r[n] = in_r;
    c.reverb_phase = !c.reverb_phase;
    int32_t y_l = 0, y_r = 0;
    const uint32_t size = reverb_words(c);
    if (!c.reverb_phase && size) {
        const Reverb& r = c.reverb;
        auto mul = [](int32_t a, int32_t b) { return (a * b) >> 15; };
        const int32_t lin = mul(clamp16(reverb_filter(c.reverb_hist_l, n)), r.vLIN);
        const int32_t rin = mul(clamp16(reverb_filter(c.reverb_hist_r, n)), r.vRIN);
        auto prev = [size](uint32_t a) { return (a + size - 1) % size; };

        const int32_t lsame = reverb_read(c, prev(r.mLSAME)), rsame = reverb_read(c, prev(r.mRSAME));
        const int32_t ldiff = reverb_read(c, prev(r.mLDIFF)), rdiff = reverb_read(c, prev(r.mRDIFF));
        reverb_write(c, r.mLSAME, mul(lin + mul(reverb_read(c, r.dLSAME), r.vWALL) - lsame, r.vIIR) + lsame);
        reverb_write(c, r.mRSAME, mul(rin + mul(reverb_read(c, r.dRSAME), r.vWALL) - rsame, r.vIIR) + rsame);
        reverb_write(c, r.mLDIFF, mul(lin + mul(reverb_read(c, r.dRDIFF), r.vWALL) - ldiff, r.vIIR) + ldiff);
        reverb_write(c, r.mRDIFF, mul(rin + mul(reverb_read(c, r.dLDIFF), r.vWALL) - rdiff, r.vIIR) + rdiff);

        int32_t lout = mul(r.vCOMB1, reverb_read(c, r.mLCOMB1)) + mul(r.vCOMB2, reverb_read(c, r.mLCOMB2)) +
                       mul(r.vCOMB3, reverb_read(c, r.mLCOMB3)) + mul(r.vCOMB4, reverb_read(c, r.mLCOMB4));
        int32_t rout = mul(r.vCOMB1, reverb_read(c, r.mRCOMB1)) + mul(r.vCOMB2, reverb_read(c, r.mRCOMB2)) +
                       mul(r.vCOMB3, reverb_read(c, r.mRCOMB3)) + mul(r.vCOMB4, reverb_read(c, r.mRCOMB4));
        auto apf = [&](int32_t x, uint32_t m, uint32_t d, int16_t v) {
            const int32_t delayed = reverb_read(c, (m + size - d % size) % size);
            x = clamp16(x - mul(v, delayed));
            reverb_write(c, m, x);
            return clamp16(mul(x, v) + delayed);
        };
        lout = apf(clamp16(lout), r.mLAPF1, r.dAPF1, r.vAPF1);
        rout = apf(clamp16(rout), r.mRAPF1, r.dAPF1, r.vAPF1);
        y_l = apf(lout, r.mLAPF2, r.dAPF2, r.vAPF2);
        y_r = apf(rout, r.mRAPF2, r.dAPF2, r.vAPF2);
        c.reverb_pos = (c.reverb_pos + 1) % size;
    }
    c.reverb_up_l[n] = y_l;
    c.reverb_up_r[n] = y_r;
    c.reverb_out_l = clamp16(2 * reverb_filter(c.reverb_up_l, n));
    c.reverb_out_r = clamp16(2 * reverb_filter(c.reverb_up_r, n));
}

void Spu2::tick(int32_t& left, int32_t& right) {
    ++frames_;
    int32_t l0 = 0, r0 = 0;
    core_tick(0, 0, 0, l0, r0);
    core_tick(1, l0, r0, left, right);  // core 0's output is core 1's external input
}

void Spu2::render(int16_t* lr, size_t frames) {
    for (size_t i = 0; i < frames; ++i) {
        int32_t l = 0, r = 0;
        tick(l, r);
        lr[2 * i] = static_cast<int16_t>(clamp16(l));
        lr[2 * i + 1] = static_cast<int16_t>(clamp16(r));
    }
}

}  // namespace tokyobus::sound
