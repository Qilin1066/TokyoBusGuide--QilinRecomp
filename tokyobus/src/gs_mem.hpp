// The GS's 4 MiB local memory and its swizzled pixel layouts (docs/gs.md, "Local memory").
//
// Memory is 1 Mi 32-bit words. Pages are 8 KiB (2048 words, 32 blocks), blocks 256 bytes (4 columns of 64 bytes).
// Each format's pixel (x, y) in a buffer at block `bp`, width `bw` (units of 64 pixels) has one address, in the
// format's own unit: words (32-bit formats), halfwords (16-bit), bytes (8-bit), nibbles (4-bit). The tables are the
// GS manual's: block order in a page, and pixel order in a column.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>

namespace tokyobus::gs {

enum Psm : uint32_t {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

inline constexpr uint32_t kMemWords = 1u << 20;   // 4 MiB
inline constexpr uint32_t kBlockMask = 0x3FFF;    // 16384 blocks

bool psm_valid(uint32_t psm);
unsigned psm_bits(uint32_t psm);  // bits a pixel takes in a transfer: 32, 24, 16, 8 or 4

namespace detail {
// Block number within a page, [row][column of blocks].
inline constexpr uint8_t kBlock32[4][8] = {
    {0, 1, 4, 5, 16, 17, 20, 21}, {2, 3, 6, 7, 18, 19, 22, 23},
    {8, 9, 12, 13, 24, 25, 28, 29}, {10, 11, 14, 15, 26, 27, 30, 31}};
inline constexpr uint8_t kBlock16[8][4] = {
    {0, 2, 8, 10}, {1, 3, 9, 11}, {4, 6, 12, 14}, {5, 7, 13, 15},
    {16, 18, 24, 26}, {17, 19, 25, 27}, {20, 22, 28, 30}, {21, 23, 29, 31}};
inline constexpr uint8_t kBlock16S[8][4] = {
    {0, 2, 16, 18}, {1, 3, 17, 19}, {8, 10, 24, 26}, {9, 11, 25, 27},
    {4, 6, 20, 22}, {5, 7, 21, 23}, {12, 14, 28, 30}, {13, 15, 29, 31}};
// Word within a 32-bit column (8x2 pixels).
inline constexpr uint8_t kColumn32[2][8] = {{0, 1, 4, 5, 8, 9, 12, 13}, {2, 3, 6, 7, 10, 11, 14, 15}};
// Halfword within a 16-bit column (16x2 pixels).
inline constexpr uint8_t kColumn16[2][16] = {
    {0, 2, 8, 10, 16, 18, 24, 26, 1, 3, 9, 11, 17, 19, 25, 27},
    {4, 6, 12, 14, 20, 22, 28, 30, 5, 7, 13, 15, 21, 23, 29, 31}};
// Z formats use the colour formats' block order with the block number xor 24.
inline constexpr uint32_t kZXor = 24;
}  // namespace detail

// 32-bit formats (CT32/24, Z32/24, and T8H/T4HL/T4HH): the word address.
inline uint32_t addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t zxor = 0) {
    uint32_t page = (y >> 5) * bw + (x >> 6);
    uint32_t block = (bp + page * 32 + (detail::kBlock32[(y >> 3) & 3][(x >> 3) & 7] ^ zxor)) & kBlockMask;
    return block * 64 + ((y >> 1) & 3) * 16 + detail::kColumn32[y & 1][x & 7];
}
// 16-bit formats: the halfword address. `s`: the S (alternative block order) formats.
inline uint32_t addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, bool s, uint32_t zxor = 0) {
    uint32_t page = (y >> 6) * bw + (x >> 6);
    uint32_t b = s ? detail::kBlock16S[(y >> 3) & 7][(x >> 4) & 3] : detail::kBlock16[(y >> 3) & 7][(x >> 4) & 3];
    uint32_t block = (bp + page * 32 + (b ^ zxor)) & kBlockMask;
    return block * 128 + ((y >> 1) & 3) * 32 + detail::kColumn16[y & 1][x & 15];
}
// T8: the byte address. A column is 16x4 pixels; odd columns are the even ones with the half rows exchanged.
inline uint32_t addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    uint32_t pw = bw >> 1 ? bw >> 1 : 1;
    uint32_t page = (y >> 6) * pw + (x >> 7);
    uint32_t block = (bp + page * 32 + detail::kBlock32[(y >> 4) & 3][(x >> 4) & 7]) & kBlockMask;
    uint32_t col = (y >> 2) & 3, r = y & 3;
    uint32_t shift = (col & 1) ? (r < 2) : (r >= 2);
    uint32_t i = ((x & 7) + shift * 4) & 7;
    uint32_t byte = ((x >> 3) & 1) * 2 + (r >> 1);
    return block * 256 + col * 64 + detail::kColumn32[r & 1][i] * 4 + byte;
}
// T4: the nibble address. A column is 32x4 pixels.
inline uint32_t addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    uint32_t pw = bw >> 1 ? bw >> 1 : 1;
    uint32_t page = (y >> 7) * pw + (x >> 7);
    uint32_t block = (bp + page * 32 + detail::kBlock16[(y >> 4) & 7][(x >> 5) & 3]) & kBlockMask;
    uint32_t col = (y >> 2) & 3, r = y & 3;
    uint32_t shift = (col & 1) ? (r < 2) : (r >= 2);
    uint32_t g = (x >> 3) & 3;
    uint32_t i = ((x & 7) + shift * 4) & 7;
    uint32_t h = detail::kColumn16[r & 1][2 * i + (g >> 1)];
    return block * 512 + col * 128 + h * 4 + (g & 1) * 2 + (r >> 1);
}

// A format's pixel addresses within one block (in the format's unit, from the block's first), by the pixel's row and
// column in the block: addr32/16/8/4 are the block's address plus these.
struct InnerTable {
    uint32_t w = 0, h = 0, page_shift = 0;  // the block's size in pixels; units to pages: >> page_shift
    uint16_t at[16][32] = {};
};
// The table of PSMCT32, PSMCT16, PSMCT16S, PSMT8 or PSMT4 (any other format: PSMT4's).
const InnerTable& inner_table(uint32_t psm);

// The memory, with pixel access by format. Pixels are returned as stored (no expansion): 32/24-bit as the word
// (24: bits 0-23), 16-bit as the halfword, T8/T8H as the index byte, T4/T4HL/T4HH as the nibble.
class LocalMemory {
public:
    LocalMemory();
    uint32_t* words() { return mem_; }
    const uint32_t* words() const { return mem_; }

    uint32_t read(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) const;
    // `mask`: the bits of the pixel to change (FBMSK's complement), in the pixel's own width.
    void write(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t value, uint32_t mask = ~0u);

    uint32_t w32(uint32_t a) const { return mem_[a & (kMemWords - 1)]; }
    uint16_t h16(uint32_t a) const {
        a &= kMemWords * 2 - 1;
        return static_cast<uint16_t>(mem_[a >> 1] >> ((a & 1) * 16));
    }
    uint8_t b8(uint32_t a) const {
        a &= kMemWords * 4 - 1;
        return static_cast<uint8_t>(mem_[a >> 2] >> ((a & 3) * 8));
    }
    uint8_t n4(uint32_t a) const {
        a &= kMemWords * 8 - 1;
        return static_cast<uint8_t>((mem_[a >> 3] >> ((a & 7) * 4)) & 15);
    }

    // Write stamps, for the texture cache: every write marks its 8 KiB page with `stamp` (the GS bumps it).
    uint64_t stamp = 1;
    uint64_t page_stamp[512] = {};
    void mark_all() { for (auto& p : page_stamp) p = stamp; }

private:
    uint32_t mem_[kMemWords];
};

}  // namespace tokyobus::gs
