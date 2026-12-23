// HD/BD banks (synth_hd.hpp).
#include "synth_hd.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "qilin/rt/report.hpp"

namespace tokyobus::sound {

namespace {

constexpr uint32_t kNone = 0xffffffffu;

struct Reader {
    std::span<const uint8_t> d;
    void need(size_t off, size_t n, const char* what) const {
        if (off > d.size() || n > d.size() - off) qilin::rt::fatal("HD bank: %s at 0x%zx runs past the end (0x%zx bytes)", what, off, d.size());
    }
    uint8_t u8(size_t o) const { need(o, 1, "a field"); return d[o]; }
    int8_t s8(size_t o) const { return static_cast<int8_t>(u8(o)); }
    uint16_t u16(size_t o) const { need(o, 2, "a field"); return static_cast<uint16_t>(d[o] | d[o + 1] << 8); }
    uint32_t u32(size_t o) const { need(o, 4, "a field"); return uint32_t(u16(o)) | uint32_t(u16(o + 2)) << 16; }
};

// The offsets of a table chunk's entries (absolute), kNone for empty ones.
std::vector<uint32_t> table(const Reader& r, uint32_t chunk, const char* type) {
    std::vector<uint32_t> out;
    if (chunk == kNone || chunk == 0) return out;
    if (!scei_chunk_is(r.d, chunk, type)) qilin::rt::fatal("HD bank: no %s chunk at 0x%x", type, chunk);
    const uint32_t max = r.u32(chunk + 12);
    if (max > 0xffff) qilin::rt::fatal("HD bank: %s chunk claims %u entries", type, max + 1);
    for (uint32_t i = 0; i <= max; ++i) {
        const uint32_t o = r.u32(chunk + 16 + 4 * i);
        // In 64 bits: a damaged offset near 4 GiB wrapped to one inside the bank, read as an entry silently.
        const uint64_t at = uint64_t{chunk} + o;
        if (o != kNone && at >= r.d.size()) qilin::rt::fatal("HD bank: %s entry %u at 0x%llx is past the end (0x%zx bytes)", type, i, static_cast<unsigned long long>(at), r.d.size());
        out.push_back(o == kNone ? kNone : static_cast<uint32_t>(at));
    }
    return out;
}

// MODHSYN's v^2/127, at least 1 (0x90dc).
unsigned square_curve(unsigned v) { return std::max(1u, (v & 0xff) * (v & 0xff) / 127); }

}  // namespace

unsigned velocity_curve(unsigned velocity, unsigned curve) {
    const unsigned v = velocity ? std::min(velocity, 0xffu) : 1u;
    switch (curve & 0xf) {
    case 1: case 7: return (0x80 - v) & 0xff;
    case 2: case 8: return square_curve(v) & 0xff;
    case 3: case 9: return (0x80 - square_curve(v)) & 0xff;
    case 4: return (0x80 - square_curve((0x80 - v) & 0xff)) & 0xff;
    case 5: return square_curve((0x80 - v) & 0xff) & 0xff;
    default: return v;
    }
}

PanGains pan_gains(int pan, int channel) {
    const int a2 = pan + std::clamp(channel, -0xbf, 0x3f) - 0x40;
    PanGains g;
    // (63 - a2) x 128 / 63 on the side away from the pan, truncated; 0 from 63 steps.
    if (a2 > 0) g.left = static_cast<uint8_t>(a2 >= 0x3f ? 0 : (0x3f - a2) * 128 / 63);
    else if (a2 < 0) g.right = static_cast<uint8_t>(a2 < -0x3e ? 0 : (a2 + 0x3f) * 128 / 63);
    return g;
}

int bend_fine(int bend, uint16_t low, uint16_t high) {
    return bend * int(bend < 0 ? low : high) / 8192;  // (C++ division truncates toward 0, as the module's biased shift)
}

bool scei_chunk_is(std::span<const uint8_t> d, size_t o, const char type[5]) {
    if (o + 12 > d.size()) return false;
    if (d[o] != 'I' || d[o + 1] != 'E' || d[o + 2] != 'C' || d[o + 3] != 'S') return false;
    for (int i = 0; i < 4; ++i)
        if (d[o + 4 + i] != static_cast<uint8_t>(type[3 - i])) return false;
    return true;
}

uint16_t pitch_for(uint32_t rate, double cents) {
    const double p = double(rate) * 4096.0 / 48000.0 * std::exp2(cents / 1200.0);
    return static_cast<uint16_t>(std::clamp(std::lround(p), 0l, 0x3fffl));
}

HdBank HdBank::parse(std::span<const uint8_t> hd) {
    const Reader r{hd};
    if (!scei_chunk_is(hd, 0, "Vers")) qilin::rt::fatal("HD bank: no SCEI Vers chunk at the start");
    const uint32_t head = r.u32(8);  // the Vers chunk's size: the Head chunk follows it
    if (!scei_chunk_is(hd, head, "Head")) qilin::rt::fatal("HD bank: no SCEI Head chunk at 0x%x", head);
    HdBank b;
    // Head: +0xc the HD's size, +0x10 the BD's, +0x14.. the program, sample set, sample and VAG info chunks.
    const uint32_t hd_size = r.u32(head + 0xc);
    if (hd_size > hd.size()) qilin::rt::fatal("HD bank: the Head chunk says 0x%x bytes, the HD has 0x%zx", hd_size, hd.size());
    b.body_size = r.u32(head + 0x10);
    const uint32_t prog = r.u32(head + 0x14), sset = r.u32(head + 0x18), smpl = r.u32(head + 0x1c), vagi = r.u32(head + 0x20);

    for (uint32_t o : table(r, vagi, "Vagi")) {
        Vag v;
        if (o != kNone) v = {r.u32(o), r.u16(o + 4), (r.u8(o + 6) & 1) != 0};
        b.vags.push_back(v);
    }
    for (uint32_t o : table(r, smpl, "Smpl")) {
        Sample s;
        if (o != kNone) {
            s.vag = r.u16(o);
            s.vel_low = r.u8(o + 2), s.vel_high = r.u8(o + 4);
            s.base_note = r.u8(o + 11), s.detune = r.s8(o + 12), s.pan = r.s8(o + 13);
            s.group = r.u8(o + 14), s.priority = r.u8(o + 15);
            s.volume = r.u8(o + 16);
            s.adsr1 = r.u16(o + 18), s.adsr2 = r.u16(o + 20);
            s.spu_attr = r.u8(o + 41);
        }
        b.samples.push_back(s);
    }
    for (uint32_t o : table(r, sset, "Sset")) {
        SampleSet s;
        if (o != kNone) {
            s.curve = r.u8(o), s.vel_low = r.u8(o + 1), s.vel_high = r.u8(o + 2);
            for (unsigned i = 0, n = r.u8(o + 3); i < n; ++i) s.samples.push_back(r.u16(o + 4 + 2 * i));
        }
        b.sets.push_back(std::move(s));
    }
    for (uint32_t o : table(r, prog, "Prog")) {
        Program p;
        if (o != kNone) {
            p.present = true;
            const uint64_t splits = uint64_t{o} + r.u32(o);  // (64 bits: no wrap back into the bank)
            const unsigned n = r.u8(o + 4), size = r.u8(o + 5);
            if (n && size < 20) qilin::rt::fatal("HD bank: program at 0x%x has %u-byte split blocks", o, size);
            p.volume = r.u8(o + 6), p.pan = r.s8(o + 7), p.transpose = r.s8(o + 8), p.detune = r.s8(o + 9);
            for (unsigned i = 0; i < n; ++i) {
                const size_t s = static_cast<size_t>(std::min<uint64_t>(splits + uint64_t{i} * size, SIZE_MAX));
                Split sp;
                sp.sample_set = r.u16(s), sp.low = r.u8(s + 2), sp.high = r.u8(s + 4);
                sp.bend_low = r.u16(s + 6), sp.bend_high = r.u16(s + 8);
                sp.volume = r.u8(s + 16), sp.pan = r.s8(s + 17), sp.transpose = r.s8(s + 18), sp.detune = r.s8(s + 19);
                p.splits.push_back(sp);
            }
        }
        b.programs.push_back(std::move(p));
    }
    // Every reference must resolve: a bad bank stops here rather than playing garbage.
    for (const Sample& s : b.samples)
        if (s.vag >= b.vags.size()) qilin::rt::fatal("HD bank: a sample names VAG %u of %zu", s.vag, b.vags.size());
    for (const SampleSet& s : b.sets)
        for (uint16_t i : s.samples)
            if (i >= b.samples.size()) qilin::rt::fatal("HD bank: a sample set names sample %u of %zu", i, b.samples.size());
    for (const Program& p : b.programs)
        for (const Split& sp : p.splits)
            if (sp.sample_set >= b.sets.size()) qilin::rt::fatal("HD bank: a split names sample set %u of %zu", sp.sample_set, b.sets.size());
    return b;
}

std::vector<HdBank::Voice> HdBank::note_on(unsigned program, unsigned note, unsigned velocity, int pan, unsigned volume, int cents) const {
    std::vector<Voice> out;
    if (program >= programs.size() || !programs[program].present) return out;
    const Program& p = programs[program];
    for (const Split& sp : p.splits) {
        if (note < sp.low || note > sp.high) continue;
        const SampleSet& set = sets[sp.sample_set];
        // The set's own velocity range, as its samples' (it was read and never looked at: a soft and a hard layer
        // kept in two sets of one split both sounded at every velocity).
        if (velocity < set.vel_low || velocity > set.vel_high) continue;
        // (The curve was velocity squared for every set: tbg2's 641 linear sets played a note of velocity 64 at a
        // quarter of its level rather than half.)
        const unsigned amp = velocity_curve(velocity, set.curve);
        for (uint16_t si : set.samples) {
            const Sample& s = samples[si];
            if (velocity < s.vel_low || velocity > s.vel_high) continue;
            const Vag& v = vags[s.vag];
            const double semis = double(int(note) + p.transpose + sp.transpose - int(s.base_note));
            // Detunes are 1/128 semitones (they were taken as cents).
            const double c = semis * 100.0 + (p.detune + sp.detune + s.detune) * 100.0 / 128.0 + cents;
            const unsigned level = (static_cast<unsigned>(p.volume * sp.volume * s.volume) * amp >> 14) * std::min(volume, 127u) / 127;
            // The three pans about 128, clamped (0x4ba0: the non-wrapping form, every bank's); then the law.
            const int sum = std::clamp(std::abs(int(p.pan)) + std::abs(int(sp.pan)) + std::abs(int(s.pan)) - 0x80, 0, 0x7f);
            const PanGains g = pan_gains(sum, pan - 64);
            Voice out_v;
            out_v.bd_offset = v.offset;
            out_v.pitch = pitch_for(v.rate, c);
            out_v.level = static_cast<uint16_t>(level);
            out_v.pan = static_cast<uint8_t>(sum);
            out_v.vol_l = static_cast<uint16_t>(std::min(level * g.left >> 7, 0x3fffu));
            out_v.vol_r = static_cast<uint16_t>(std::min(level * g.right >> 7, 0x3fffu));
            out_v.adsr1 = s.adsr1, out_v.adsr2 = s.adsr2;
            out_v.note = note;
            out_v.attr = s.spu_attr;
            out_v.group = s.group, out_v.priority = s.priority;
            out_v.bend_low = sp.bend_low, out_v.bend_high = sp.bend_high;
            out_v.volumes = static_cast<uint32_t>(p.volume * sp.volume * s.volume), out_v.curve = set.curve;
            out.push_back(out_v);
        }
    }
    return out;
}

}  // namespace tokyobus::sound
