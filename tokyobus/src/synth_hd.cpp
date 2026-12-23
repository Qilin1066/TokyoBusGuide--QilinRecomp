// HD/BD banks (synth_hd.hpp).
#include "synth_hd.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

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

int8_t centred(uint8_t pan) { return static_cast<int8_t>(std::clamp(int(pan) - 64, -64, 63)); }

}  // namespace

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
            s.base_note = r.u8(o + 11), s.detune = r.s8(o + 12), s.pan = centred(r.u8(o + 13));
            s.volume = r.u8(o + 16);
            s.adsr1 = r.u16(o + 18), s.adsr2 = r.u16(o + 20);
            s.spu_attr = r.u8(o + 41);
        }
        b.samples.push_back(s);
    }
    for (uint32_t o : table(r, sset, "Sset")) {
        SampleSet s;
        if (o != kNone) {
            s.vel_low = r.u8(o + 1), s.vel_high = r.u8(o + 2);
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
            p.volume = r.u8(o + 6), p.pan = centred(r.u8(o + 7)), p.transpose = r.s8(o + 8), p.detune = r.s8(o + 9);
            for (unsigned i = 0; i < n; ++i) {
                const size_t s = static_cast<size_t>(std::min<uint64_t>(splits + uint64_t{i} * size, SIZE_MAX));
                Split sp;
                sp.sample_set = r.u16(s), sp.low = r.u8(s + 2), sp.high = r.u8(s + 4);
                sp.bend_low = r.u16(s + 6), sp.bend_high = r.u16(s + 8);
                sp.volume = r.u8(s + 16), sp.pan = centred(r.u8(s + 17)), sp.transpose = r.s8(s + 18), sp.detune = r.s8(s + 19);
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
    const double vel = std::min(velocity, 127u) / 127.0;
    for (const Split& sp : p.splits) {
        if (note < sp.low || note > sp.high) continue;
        const SampleSet& set = sets[sp.sample_set];
        // The set's own velocity range, as its samples' (it was read and never looked at: a soft and a hard layer
        // kept in two sets of one split both sounded at every velocity).
        if (velocity < set.vel_low || velocity > set.vel_high) continue;
        for (uint16_t si : set.samples) {
            const Sample& s = samples[si];
            if (velocity < s.vel_low || velocity > s.vel_high) continue;
            const Vag& v = vags[s.vag];
            const double semis = double(int(note) + p.transpose + sp.transpose - int(s.base_note));
            const double c = semis * 100.0 + p.detune + sp.detune + s.detune + cents;
            const double level = p.volume / 127.0 * sp.volume / 127.0 * s.volume / 127.0 * std::min(volume, 127u) / 127.0 * vel * vel;
            const int pp = std::clamp(pan - 64 + p.pan + sp.pan + s.pan, -64, 63);  // -64 left .. 63 right
            const double l = std::min(1.0, (63 - pp) / 63.0), rr = std::min(1.0, (pp + 64) / 64.0);
            Voice out_v;
            out_v.bd_offset = v.offset;
            out_v.pitch = pitch_for(v.rate, c);
            out_v.vol_l = static_cast<uint16_t>(std::lround(0x3fff * level * l));
            out_v.vol_r = static_cast<uint16_t>(std::lround(0x3fff * level * rr));
            out_v.adsr1 = s.adsr1, out_v.adsr2 = s.adsr2;
            out_v.note = note;
            out_v.attr = s.spu_attr;
            out.push_back(out_v);
        }
    }
    return out;
}

}  // namespace tokyobus::sound
