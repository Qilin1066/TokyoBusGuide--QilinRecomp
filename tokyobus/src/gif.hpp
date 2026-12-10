// GIF packets: tags and the PACKED, REGLIST and IMAGE modes (docs/gs.md, "GIF").
//
// One GifPath per GIF path (1: VU1 XGKICK, 2: VIF1 DIRECT/DIRECTHL, 3: GIF DMA). A packet can arrive in pieces
// (a DMA chain that ends in the middle of one), so each path keeps its place between calls.
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include "qilin/rt/ee.hpp"

namespace tokyobus {

using U128 = qilin::rt::ee::U128;

struct GifTag {
    uint32_t nloop = 0;
    bool eop = false;
    bool pre = false;
    uint32_t prim = 0;
    uint32_t flg = 0;   // 0 PACKED, 1 REGLIST, 2 IMAGE (3 is IMAGE too)
    uint32_t nreg = 0;  // 1-16
    uint64_t regs = 0;  // 4 bits a descriptor, first in bits 0-3

    static GifTag decode(const U128& q);
    unsigned reg(unsigned i) const { return static_cast<unsigned>((regs >> (i * 4)) & 15); }
};

// Where a path's data goes: the GS's register writes and its HWREG port.
class GifSink {
public:
    virtual ~GifSink() = default;
    virtual void gif_write(uint32_t reg, uint64_t value) = 0;  // a GS general register (0x00-0x63)
    virtual void gif_image(std::span<const U128> qwords) = 0;   // IMAGE data, to HWREG
    // PACKED-only descriptors, handled with the GS's internal Q: RGBAQ's Q comes from the last ST.
    virtual void gif_packed_st(uint64_t st, uint32_t q) = 0;
    virtual void gif_packed_rgba(uint64_t rgba) = 0;            // R, G, B, A in bits 0-31, Q from the last ST
};

class GifPath {
public:
    // Feed qwords. Returns how many were used: all of them, except that a path stops after the end of a packet
    // whose tag had EOP set when `stop_at_eop` (PATH1: XGKICK sends one packet).
    size_t feed(GifSink& sink, std::span<const U128> q, bool stop_at_eop);
    bool in_packet() const { return remaining_ != 0 || reg_ != 0; }
    void reset() { remaining_ = 0; reg_ = 0; }

private:
    void packed(GifSink& sink, unsigned desc, const U128& q);

    GifTag tag_{};
    uint32_t remaining_ = 0;  // loops left (PACKED, REGLIST) or qwords left (IMAGE)
    uint32_t reg_ = 0;        // the next register descriptor within a loop
};

}  // namespace tokyobus
