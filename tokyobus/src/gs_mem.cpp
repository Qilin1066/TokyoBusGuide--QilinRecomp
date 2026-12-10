#include "gs_mem.hpp"

#include <cstring>

#include "qilin/rt/report.hpp"

namespace tokyobus::gs {

bool psm_valid(uint32_t psm) {
    switch (psm) {
    case PSMCT32: case PSMCT24: case PSMCT16: case PSMCT16S: case PSMT8: case PSMT4: case PSMT8H:
    case PSMT4HL: case PSMT4HH: case PSMZ32: case PSMZ24: case PSMZ16: case PSMZ16S:
        return true;
    default:
        return false;
    }
}

unsigned psm_bits(uint32_t psm) {
    switch (psm) {
    case PSMCT32: case PSMZ32: return 32;
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    case PSMT8: case PSMT8H: return 8;
    case PSMT4: case PSMT4HL: case PSMT4HH: return 4;
    default: qilin::rt::fatal("GS: unknown pixel storage format 0x%02x", psm);
    }
}

LocalMemory::LocalMemory() { std::memset(mem_, 0, sizeof mem_); }

uint32_t LocalMemory::read(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const {
    switch (psm) {
    case PSMCT32: return mem_[addr32(bp, bw, x, y)];
    case PSMCT24: return mem_[addr32(bp, bw, x, y)] & 0xFFFFFF;
    case PSMZ32: return mem_[addr32(bp, bw, x, y, detail::kZXor)];
    case PSMZ24: return mem_[addr32(bp, bw, x, y, detail::kZXor)] & 0xFFFFFF;
    case PSMCT16: return h16(addr16(bp, bw, x, y, false));
    case PSMCT16S: return h16(addr16(bp, bw, x, y, true));
    case PSMZ16: return h16(addr16(bp, bw, x, y, false, detail::kZXor));
    case PSMZ16S: return h16(addr16(bp, bw, x, y, true, detail::kZXor));
    case PSMT8: return b8(addr8(bp, bw, x, y));
    case PSMT4: return n4(addr4(bp, bw, x, y));
    case PSMT8H: return mem_[addr32(bp, bw, x, y)] >> 24;
    case PSMT4HL: return (mem_[addr32(bp, bw, x, y)] >> 24) & 15;
    case PSMT4HH: return mem_[addr32(bp, bw, x, y)] >> 28;
    default: qilin::rt::fatal("GS: read in unknown pixel storage format 0x%02x", psm);
    }
}

void LocalMemory::write(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v, uint32_t mask) {
    auto put32 = [&](uint32_t a, uint32_t m) {
        uint32_t& w = mem_[a & (kMemWords - 1)];
        page_stamp[(a >> 11) & 511] = stamp;
        w = (w & ~m) | (v & m);
    };
    auto put16 = [&](uint32_t a) {
        a &= kMemWords * 2 - 1;
        uint32_t sh = (a & 1) * 16, m = (mask & 0xFFFF) << sh;
        uint32_t& w = mem_[a >> 1];
        page_stamp[(a >> 12) & 511] = stamp;
        w = (w & ~m) | ((v << sh) & m);
    };
    switch (psm) {
    case PSMCT32: put32(addr32(bp, bw, x, y), mask); return;
    case PSMCT24: put32(addr32(bp, bw, x, y), mask & 0xFFFFFF); return;
    case PSMZ32: put32(addr32(bp, bw, x, y, detail::kZXor), mask); return;
    case PSMZ24: put32(addr32(bp, bw, x, y, detail::kZXor), mask & 0xFFFFFF); return;
    case PSMCT16: put16(addr16(bp, bw, x, y, false)); return;
    case PSMCT16S: put16(addr16(bp, bw, x, y, true)); return;
    case PSMZ16: put16(addr16(bp, bw, x, y, false, detail::kZXor)); return;
    case PSMZ16S: put16(addr16(bp, bw, x, y, true, detail::kZXor)); return;
    case PSMT8: {
        uint32_t a = addr8(bp, bw, x, y) & (kMemWords * 4 - 1);
        uint32_t sh = (a & 3) * 8, m = (mask & 0xFF) << sh;
        page_stamp[(a >> 13) & 511] = stamp;
        mem_[a >> 2] = (mem_[a >> 2] & ~m) | ((v << sh) & m);
        return;
    }
    case PSMT4: {
        uint32_t a = addr4(bp, bw, x, y) & (kMemWords * 8 - 1);
        uint32_t sh = (a & 7) * 4, m = (mask & 0xF) << sh;
        page_stamp[(a >> 14) & 511] = stamp;
        mem_[a >> 3] = (mem_[a >> 3] & ~m) | ((v << sh) & m);
        return;
    }
    case PSMT8H: v <<= 24; put32(addr32(bp, bw, x, y), (mask << 24) & 0xFF000000u); return;
    case PSMT4HL: v <<= 24; put32(addr32(bp, bw, x, y), (mask << 24) & 0x0F000000u); return;
    case PSMT4HH: v <<= 28; put32(addr32(bp, bw, x, y), (mask << 28) & 0xF0000000u); return;
    default: qilin::rt::fatal("GS: write in unknown pixel storage format 0x%02x", psm);
    }
}

namespace {
InnerTable make_inner(uint32_t psm) {
    InnerTable t;
    switch (psm) {
    case PSMCT32: t.w = 8; t.h = 8; t.page_shift = 11; break;
    case PSMCT16: case PSMCT16S: t.w = 16; t.h = 8; t.page_shift = 12; break;
    case PSMT8: t.w = 16; t.h = 16; t.page_shift = 13; break;
    default: t.w = 32; t.h = 16; t.page_shift = 14; break;
    }
    for (uint32_t y = 0; y < t.h; ++y)
        for (uint32_t x = 0; x < t.w; ++x) {
            uint32_t a = 0;
            switch (psm) {
            case PSMCT32: a = addr32(0, 1, x, y); break;
            case PSMCT16: a = addr16(0, 1, x, y, false); break;
            case PSMCT16S: a = addr16(0, 1, x, y, true); break;
            case PSMT8: a = addr8(0, 2, x, y); break;
            default: a = addr4(0, 2, x, y); break;
            }
            t.at[y][x] = static_cast<uint16_t>(a);
        }
    return t;
}
}  // namespace

const InnerTable& inner_table(uint32_t psm) {
    static const InnerTable ct32 = make_inner(PSMCT32), ct16 = make_inner(PSMCT16), ct16s = make_inner(PSMCT16S),
                            t8 = make_inner(PSMT8), t4 = make_inner(PSMT4);
    switch (psm) {
    case PSMCT32: return ct32;
    case PSMCT16: return ct16;
    case PSMCT16S: return ct16s;
    case PSMT8: return t8;
    default: return t4;
    }
}

}  // namespace tokyobus::gs
