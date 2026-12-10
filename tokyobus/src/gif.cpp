#include "gif.hpp"

#include <algorithm>

namespace tokyobus {

GifTag GifTag::decode(const U128& q) {
    GifTag t;
    uint64_t lo = q.d[0];
    t.nloop = static_cast<uint32_t>(lo & 0x7FFF);
    t.eop = (lo >> 15) & 1;
    t.pre = (lo >> 46) & 1;
    t.prim = static_cast<uint32_t>((lo >> 47) & 0x7FF);
    t.flg = static_cast<uint32_t>((lo >> 58) & 3);
    t.nreg = static_cast<uint32_t>(lo >> 60);
    if (t.nreg == 0) t.nreg = 16;
    t.regs = q.d[1];
    return t;
}

namespace {
constexpr uint32_t kPrim = 0x00, kUv = 0x03, kXyzf2 = 0x04, kXyz2 = 0x05,
                   kFog = 0x0A, kXyzf3 = 0x0C, kXyz3 = 0x0D;
}

void GifPath::packed(GifSink& sink, unsigned desc, const U128& q) {
    const uint32_t* w = q.w;
    switch (desc) {
    case 0x0: sink.gif_write(kPrim, w[0] & 0x7FF); break;
    case 0x1:
        sink.gif_packed_rgba((w[0] & 0xFF) | (w[1] & 0xFF) << 8 | (w[2] & 0xFF) << 16 | (w[3] & 0xFF) << 24);
        break;
    case 0x2: sink.gif_packed_st(q.d[0], w[2]); break;
    case 0x3: sink.gif_write(kUv, (w[0] & 0x3FFF) | (w[1] & 0x3FFF) << 16); break;
    case 0x4: case 0xC: {
        uint64_t v = (w[0] & 0xFFFF) | (w[1] & 0xFFFF) << 16 | uint64_t((w[2] >> 4) & 0xFFFFFF) << 32 |
                     uint64_t((w[3] >> 4) & 0xFF) << 56;
        sink.gif_write(desc == 0xC || (w[3] >> 15) & 1 ? kXyzf3 : kXyzf2, v);
        break;
    }
    case 0x5: case 0xD: {
        uint64_t v = (w[0] & 0xFFFF) | (w[1] & 0xFFFF) << 16 | uint64_t(w[2]) << 32;
        sink.gif_write(desc == 0xD || (w[3] >> 15) & 1 ? kXyz3 : kXyz2, v);
        break;
    }
    case 0x6: case 0x7: case 0x8: case 0x9: sink.gif_write(desc, q.d[0]); break;
    case 0xA: sink.gif_write(kFog, uint64_t((w[3] >> 4) & 0xFF) << 56); break;
    case 0xB: break;  // reserved: no output (the manual lists it as not to be used)
    case 0xE: sink.gif_write(static_cast<uint32_t>(q.d[1] & 0xFF), q.d[0]); break;  // A+D
    case 0xF: break;  // NOP
    }
}

size_t GifPath::feed(GifSink& sink, std::span<const U128> q, bool stop_at_eop) {
    size_t i = 0;
    while (i < q.size()) {
        if (remaining_ == 0) {
            tag_ = GifTag::decode(q[i++]);
            reg_ = 0;
            if (tag_.pre && tag_.flg == 0) sink.gif_write(kPrim, tag_.prim);
            if (tag_.flg == 0) remaining_ = tag_.nloop;
            else if (tag_.flg == 1) remaining_ = tag_.nloop * tag_.nreg;
            else remaining_ = tag_.nloop;
            if (remaining_ == 0 && tag_.eop && stop_at_eop) return i;
            continue;
        }
        if (tag_.flg == 0) {
            packed(sink, tag_.reg(reg_), q[i++]);
            if (++reg_ == tag_.nreg) { reg_ = 0; --remaining_; }
        } else if (tag_.flg == 1) {
            const U128& d = q[i++];
            for (int h = 0; h < 2 && remaining_; ++h) {
                unsigned r = tag_.reg(reg_);
                if (r < 0xE) sink.gif_write(r, d.d[h]);  // A+D and NOP write nothing in REGLIST
                if (++reg_ == tag_.nreg) reg_ = 0;
                --remaining_;
            }
            if (remaining_ == 0) reg_ = 0;
        } else {
            size_t n = std::min<size_t>(remaining_, q.size() - i);
            sink.gif_image(q.subspan(i, n));
            i += n;
            remaining_ -= static_cast<uint32_t>(n);
        }
        if (remaining_ == 0 && tag_.eop && stop_at_eop) return i;
    }
    return i;
}

}  // namespace tokyobus
