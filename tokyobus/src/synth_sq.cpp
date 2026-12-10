// SQ sequences (synth_sq.hpp).
#include "synth_sq.hpp"

#include "qilin/rt/report.hpp"
#include "synth_hd.hpp"

namespace tokyobus::sound {

std::vector<SqSequence> parse_sq(std::span<const uint8_t> d) {
    auto u32 = [&](size_t o) {
        if (o + 4 > d.size()) qilin::rt::fatal("SQ: a field at 0x%zx runs past the end (0x%zx bytes)", o, d.size());
        return uint32_t(d[o]) | uint32_t(d[o + 1]) << 8 | uint32_t(d[o + 2]) << 16 | uint32_t(d[o + 3]) << 24;
    };
    if (!scei_chunk_is(d, 0, "Vers")) qilin::rt::fatal("SQ: no SCEI Vers chunk at the start");
    // Walk the chunks by their sizes to the Midi chunk.
    size_t o = 0;
    while (!scei_chunk_is(d, o, "Midi")) {
        if (o + 12 > d.size() || d[o] != 'I') qilin::rt::fatal("SQ: no Midi chunk (stopped at 0x%zx)", o);
        const uint32_t size = u32(o + 8);
        if (size < 12) qilin::rt::fatal("SQ: a chunk at 0x%zx claims %u bytes", o, size);
        o += size;
    }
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
        ticks_to_next_ = number();
        if (++events > 100000) qilin::rt::fatal("SQ: more than 100000 events without time passing (a loop of no length?)");
    }
    return false;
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
    case 0x8: { const uint8_t n = byte(); byte(); sink.note_off(ch, n); return; }
    case 0x9: {
        const uint8_t n = byte(), v = byte();
        if (v) sink.note_on(ch, n, v);
        else sink.note_off(ch, n);
        return;
    }
    case 0xa: byte(), byte(); return;  // polyphonic pressure: not used by the synth
    case 0xb: {
        const uint8_t c = byte(), v = byte();
        if (c == 99) {
            nrpn_ = v;
            if (v == 20) loop_pos_ = pos_, have_loop_ = true;  // loop start: after this event
            else if (v == 30 && have_loop_) pos_ = loop_pos_;   // loop end: back to the start
            return;
        }
        sink.control(ch, c, v);
        return;
    }
    case 0xc: sink.program(ch, byte()); return;
    case 0xd: byte(); return;  // channel pressure
    case 0xe: { const uint8_t lo = byte(), hi = byte(); sink.bend(ch, int(lo | hi << 7) - 8192); return; }
    default: break;
    }
    if (st == 0xff) {
        const uint8_t type = byte();
        const uint32_t len = number();
        if (type == 0x2f) {
            ended_ = true;
            return;
        }
        if (type == 0x51 && len == 3) {
            const uint32_t t = uint32_t(byte()) << 16 | uint32_t(byte()) << 8 | byte();
            if (t) us_per_quarter_ = t;
            return;
        }
        pos_ += len;
        return;
    }
    if (st == 0xf0 || st == 0xf7) {
        pos_ += number();
        return;
    }
    qilin::rt::fatal("SQ: status 0x%02x at 0x%zx is not a MIDI event", st, pos_ - 1);
}

}  // namespace tokyobus::sound
