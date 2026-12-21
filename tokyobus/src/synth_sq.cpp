// SQ sequences (synth_sq.hpp).
#include "synth_sq.hpp"

#include "qilin/rt/report.hpp"
#include "synth_hd.hpp"

namespace tokyobus::sound {

std::vector<SqSequence> parse_sq(std::span<const uint8_t> d) {
    auto u32 = [&](size_t o) {
        if (o > d.size() || d.size() - o < 4) qilin::rt::fatal("SQ: a field at 0x%zx runs past the end (0x%zx bytes)", o, d.size());
        return uint32_t(d[o]) | uint32_t(d[o + 1]) << 8 | uint32_t(d[o + 2]) << 16 | uint32_t(d[o + 3]) << 24;
    };
    if (!scei_chunk_is(d, 0, "Vers")) qilin::rt::fatal("SQ: no SCEI Vers chunk at the start");
    const size_t sequ = u32(8);  // the Vers chunk's size: the Sequ chunk follows it
    if (!scei_chunk_is(d, sequ, "Sequ")) qilin::rt::fatal("SQ: no Sequ chunk at 0x%zx", sequ);
    const size_t o = u32(sequ + 0x14);
    if (!scei_chunk_is(d, o, "Midi")) qilin::rt::fatal("SQ: the Sequ chunk names a Midi chunk at 0x%zx and there is none", o);
    const uint32_t max = u32(o + 12);
    if (max > 0xffff) qilin::rt::fatal("SQ: the Midi chunk claims %u sequences", max + 1);
    std::vector<SqSequence> out(max + 1);
    for (uint32_t i = 0; i <= max; ++i) {
        const uint32_t rel = u32(o + 16 + 4 * i);
        if (rel == 0xffffffffu) continue;
        const size_t block = o + rel;
        out[i].start = block + u32(block);
        out[i].division = static_cast<unsigned>(u32(block + 4) & 0xffff);
        if (!out[i].division || out[i].start >= d.size()) qilin::rt::fatal("SQ: sequence %u is malformed", i);
    }
    return out;
}

SqPlayer::SqPlayer(std::span<const uint8_t> data, const SqSequence& s) : d_(data), pos_(s.start), division_(s.division) {
    if (!division_) division_ = 480;
    ticks_to_next_ = number();
}

uint8_t SqPlayer::byte() {
    if (pos_ >= d_.size()) {
        ended_ = true;
        return 0;
    }
    return d_[pos_++];
}

uint8_t SqPlayer::data_byte() {
    const uint8_t b = byte();
    no_delta_ = (b & 0x80) != 0;
    return b & 0x7f;
}

uint32_t SqPlayer::number() {
    uint32_t v = 0;
    for (int i = 0; i < 4 && !ended_; ++i) {
        const uint8_t b = byte();
        v = v << 7 | (b & 0x7f);
        if (!(b & 0x80)) break;
    }
    return v;
}

bool SqPlayer::advance(double seconds, Sink& sink) {
    unsigned events = 0;
    while (!ended_) {
        const double tick_s = us_per_quarter_ / 1e6 / division_;
        const double wait = ticks_to_next_ * tick_s;
        if (wait > seconds) {
            ticks_to_next_ -= seconds / tick_s;
            return true;
        }
        seconds -= wait;
        event(sink);
        if (ended_) break;
        ticks_to_next_ = no_delta_ ? 0 : number();
        if (++events > 100000) qilin::rt::fatal("SQ: more than 100000 events without time passing (a loop of no length?)");
    }
    return false;
}

// MODMIDI's NRPN handler (0x7c4): controllers 99/98 set the parameter number (and forget the data entry), 6/38 the
// data entry; then the parameter is acted on once it has what it needs, and everything is forgotten.
void SqPlayer::nrpn(unsigned c, unsigned v) {
    const auto b = static_cast<uint8_t>(v);
    if (c == 99) nrpn_msb_ = b, entry_msb_ = entry_lsb_ = 0xff;
    else if (c == 98) nrpn_lsb_ = b, entry_msb_ = entry_lsb_ = 0xff;
    else if (c == 6) entry_msb_ = b;
    else entry_lsb_ = b;
    bool done = false;
    switch (nrpn_msb_) {
    case 0:  // loop start, id = the data entry
        if (entry_msb_ == 0xff) return;
        {
            Loop* l = nullptr;
            for (Loop& x : loops_)
                if (x.id == entry_msb_) l = &x;
            if (!l)
                for (Loop& x : loops_)
                    if (!l && x.id == 0xff) l = &x;
            if (!l) qilin::rt::fatal("SQ: more than %zu loops (MODMIDI: \"loop table overflow\")", loops_.size());
            *l = {entry_msb_, 0xff, pos_, status_, no_delta_};
        }
        done = true;
        break;
    case 1:  // loop end, id = the data entry, count = its LSB
        if (entry_msb_ == 0xff || entry_lsb_ == 0xff) return;
        {
            Loop* l = nullptr;
            for (Loop& x : loops_)
                if (x.id == entry_msb_) l = &x;
            if (!l) qilin::rt::fatal("SQ: a loop end with no start for loop %u (MODMIDI: \"not found loop start\")", entry_msb_);
            if (l->count == 0xff) l->count = entry_lsb_;
            if (entry_lsb_ != 0 && l->count == 0) {
                l->count = 0xff;  // looped enough: go on past the end
            } else {
                pos_ = l->pos, status_ = l->status, no_delta_ = l->no_delta;
                if (entry_lsb_ != 0) --l->count;
            }
        }
        done = true;
        break;
    case 0x7f:
        done = nrpn_lsb_ == 0x7f;
        break;
    case 0x10:
    case 0x11:
    case 0x12:
        // Markers the module hands to a callback; none of the game's sequences has one.
        if (entry_msb_ != 0xff) qilin::rt::fatal("SQ: NRPN marker 0x%x (a callback; not in the game's data)", nrpn_msb_);
        return;
    default: return;
    }
    if (done) nrpn_msb_ = nrpn_lsb_ = entry_msb_ = entry_lsb_ = 0xff;
}

void SqPlayer::event(Sink& sink) {
    uint8_t st = byte();
    if (ended_) return;
    if (st < 0x80) {  // running status: this byte is the first data byte
        if (!status_) qilin::rt::fatal("SQ: a data byte with no status at 0x%zx", pos_ - 1);
        --pos_;
        st = status_;
    } else if (st < 0xf0) {
        status_ = st;
    }
    const unsigned ch = st & 15;
    switch (st >> 4) {
    case 0x8: sink.note_off(ch, data_byte()); return;  // one data byte
    case 0x9: {
        const uint8_t n = data_byte(), v = data_byte();
        if (v) sink.note_on(ch, n, v);
        else sink.note_off(ch, n);
        return;
    }
    case 0xa: data_byte(), data_byte(); return;  // polyphonic pressure: not used by the synth
    case 0xb: {
        const uint8_t c = data_byte(), v = data_byte();
        if (c == 99 || c == 98 || c == 6 || c == 38) return nrpn(c, v);
        sink.control(ch, c, v);
        return;
    }
    case 0xc: sink.program(ch, data_byte()); return;
    case 0xd: data_byte(); return;  // channel pressure
    case 0xe: { const uint8_t lo = data_byte(), hi = data_byte(); sink.bend(ch, int(lo | hi << 7) - 8192); return; }
    default: break;
    }
    if (st == 0xff) {
        const uint8_t type = byte();
        const uint32_t len = number();
        no_delta_ = false;
        if (type == 0x2f) {
            ended_ = true;
            return;
        }
        if (type == 0x51) {
            if (len != 3) qilin::rt::fatal("SQ: a tempo event of %u bytes at 0x%zx", len, pos_);
            // Three bytes, most significant first: read one statement each (the operands of | are unsequenced, so
            // byte() calls in one expression could be made in any order).
            uint32_t t = byte();
            t = t << 8 | byte();
            t = t << 8 | byte();
            if (t) us_per_quarter_ = t;
            return;
        }
        pos_ += len;
        return;
    }
    qilin::rt::fatal("SQ: status 0x%02x at 0x%zx (SysEx and the rest are not in the game's data)", st, pos_ - 1);
}

}  // namespace tokyobus::sound
