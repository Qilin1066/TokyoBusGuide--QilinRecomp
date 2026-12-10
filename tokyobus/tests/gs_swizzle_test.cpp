// The GS local memory layouts against a reference written separately: block and column orders as bit
// interleavings (not the tables gs_mem.hpp uses), T8 through the "T8 is CT32 with bytes spread over 4 rows"
// relation, T4 through the column's nibble numbering. Plus round trips and that every page is a permutation.
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <random>
#include <vector>

#include "gs_mem.hpp"

using namespace tokyobus::gs;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; if (failures < 20) { std::printf(__VA_ARGS__); std::printf("\n"); } } } while (0)

static uint32_t bit(uint32_t v, unsigned n) { return (v >> n) & 1; }

// Block number within a page.
static uint32_t ref_block32(uint32_t bx, uint32_t by) {
    return bit(bx, 0) | bit(by, 0) << 1 | bit(bx, 1) << 2 | bit(by, 1) << 3 | bit(bx, 2) << 4;
}
static uint32_t ref_block16(uint32_t bx, uint32_t by) {
    return bit(by, 0) | bit(bx, 0) << 1 | bit(by, 1) << 2 | bit(bx, 1) << 3 | bit(by, 2) << 4;
}
static uint32_t ref_block16s(uint32_t bx, uint32_t by) {
    return bit(by, 0) | bit(bx, 0) << 1 | bit(by, 2) << 2 | bit(by, 1) << 3 | bit(bx, 1) << 4;
}
static uint32_t ref_word32(uint32_t x, uint32_t r) { return bit(x, 0) | r << 1 | bit(x, 1) << 2 | bit(x, 2) << 3; }
static uint32_t ref_half16(uint32_t x, uint32_t r) {
    return bit(x, 3) | bit(x, 0) << 1 | r << 2 | bit(x, 1) << 3 | bit(x, 2) << 4;
}

static uint32_t ref32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, bool z) {
    uint32_t page = (y / 32) * bw + x / 64;
    uint32_t b = ref_block32((x % 64) / 8, (y % 32) / 8);
    if (z) b ^= 24;
    uint32_t block = (bp + page * 32 + b) % 16384;
    return block * 64 + ((y % 8) / 2) * 16 + ref_word32(x % 8, y % 2);
}
static uint32_t ref16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, bool s, bool z) {
    uint32_t page = (y / 64) * bw + x / 64;
    uint32_t b = s ? ref_block16s((x % 64) / 16, (y % 64) / 8) : ref_block16((x % 64) / 16, (y % 64) / 8);
    if (z) b ^= 24;
    uint32_t block = (bp + page * 32 + b) % 16384;
    return block * 128 + ((y % 8) / 2) * 32 + ref_half16(x % 16, y % 2);
}
// T8: a 16x16 block is an 8x8 CT32 block; T8 row y of a 4-row column takes bytes (y/2) and (y/2)+2 of the CT32
// words of row (y&1), the rows 2-3 of even columns (0-1 of odd ones) rotated by 4 words.
static uint32_t ref8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    uint32_t pw = bw / 2 ? bw / 2 : 1;
    uint32_t page = (y / 64) * pw + x / 128;
    uint32_t block = (bp + page * 32 + ref_block32((x % 128) / 16, (y % 64) / 16)) % 16384;
    uint32_t ly = y % 16, lx = x % 16;
    uint32_t swap = ((ly + 2) / 4) % 2;
    uint32_t cy = ((ly / 4) * 2 + (ly % 2)) % 8;  // the CT32 row within the block
    uint32_t cx = (lx + swap * 4) % 8;
    uint32_t byte = (ly / 2) % 2 + (lx / 8) * 2;
    uint32_t word = (cy / 2) * 16 + ref_word32(cx, cy % 2);
    return block * 256 + word * 4 + byte;
}
// T4: the column's nibbles numbered as the manual draws them: row 0 is 0, 8, ..., 56, 2, 10, ... (four groups of
// eight), row 1 the same + 64, rows 2 and 3 rotated by four and + 1 (+ 65); odd columns rotate rows 0-1 instead.
// Nibble n sits at halfword n/4 of the CT16 column *in raster order* (row 0 then row 1, 16 each), nibble n%4.
static uint32_t ref4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    uint32_t pw = bw / 2 ? bw / 2 : 1;
    uint32_t page = (y / 128) * pw + x / 128;
    uint32_t block = (bp + page * 32 + ref_block16((x % 128) / 32, (y % 128) / 16)) % 16384;
    uint32_t col = (y % 16) / 4, r = y % 4, lx = x % 32;
    bool rotated = (col % 2) ? r < 2 : r >= 2;
    uint32_t g = lx / 8, i = lx % 8;
    if (rotated) i = (i + 4) % 8;
    uint32_t n = i * 8 + g * 2 + (r % 2) * 64 + (r / 2);
    uint32_t raster = n / 4;  // CT16 raster pixel in the column: row raster/16, x raster%16
    uint32_t half = ref_half16(raster % 16, raster / 16);
    return block * 512 + col * 128 + half * 4 + n % 4;
}

int main() {
    const uint32_t bps[] = {0, 32, 5, 0x3FE0};
    const uint32_t bws[] = {1, 2, 4, 10};
    for (uint32_t bp : bps)
        for (uint32_t bw : bws)
            for (uint32_t y = 0; y < 256; ++y)
                for (uint32_t x = 0; x < bw * 64; ++x) {
                    CHECK(addr32(bp, bw, x, y) == ref32(bp, bw, x, y, false), "CT32 %u,%u bp %u bw %u", x, y, bp, bw);
                    CHECK(addr32(bp, bw, x, y, 24) == ref32(bp, bw, x, y, true), "Z32 %u,%u", x, y);
                    CHECK(addr16(bp, bw, x, y, false) == ref16(bp, bw, x, y, false, false), "CT16 %u,%u", x, y);
                    CHECK(addr16(bp, bw, x, y, true) == ref16(bp, bw, x, y, true, false), "CT16S %u,%u", x, y);
                    CHECK(addr16(bp, bw, x, y, false, 24) == ref16(bp, bw, x, y, false, true), "Z16 %u,%u", x, y);
                    CHECK(addr16(bp, bw, x, y, true, 24) == ref16(bp, bw, x, y, true, true), "Z16S %u,%u", x, y);
                    if (bw % 2 == 0 || bw == 1) {
                        CHECK(addr8(bp, bw, x, y) == ref8(bp, bw, x, y), "T8 %u,%u bw %u: %u vs %u", x, y, bw,
                              addr8(bp, bw, x, y), ref8(bp, bw, x, y));
                        CHECK(addr4(bp, bw, x, y) == ref4(bp, bw, x, y), "T4 %u,%u bw %u: %u vs %u", x, y, bw,
                              addr4(bp, bw, x, y), ref4(bp, bw, x, y));
                    }
                }

    // Each page is a permutation of its units, for every format.
    struct P { const char* name; uint32_t w, h, units; uint32_t (*f)(uint32_t, uint32_t); };
    const P pages[] = {
        {"CT32", 64, 32, 2048, [](uint32_t x, uint32_t y) { return addr32(0, 1, x, y); }},
        {"Z32", 64, 32, 2048, [](uint32_t x, uint32_t y) { return addr32(0, 1, x, y, 24); }},
        {"CT16", 64, 64, 4096, [](uint32_t x, uint32_t y) { return addr16(0, 1, x, y, false); }},
        {"CT16S", 64, 64, 4096, [](uint32_t x, uint32_t y) { return addr16(0, 1, x, y, true); }},
        {"T8", 128, 64, 8192, [](uint32_t x, uint32_t y) { return addr8(0, 2, x, y); }},
        {"T4", 128, 128, 16384, [](uint32_t x, uint32_t y) { return addr4(0, 2, x, y); }},
    };
    for (const P& p : pages) {
        std::vector<int> seen(p.units, 0);
        for (uint32_t y = 0; y < p.h; ++y)
            for (uint32_t x = 0; x < p.w; ++x) {
                uint32_t a = p.f(x, y);
                CHECK(a < p.units && !seen[a]++, "%s page not a permutation at %u,%u", p.name, x, y);
            }
    }

    // Round trips through LocalMemory for every format, and that formats sharing words don't disturb each other.
    auto mem = std::make_unique<LocalMemory>();
    std::mt19937 rng(1);
    const uint32_t formats[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMT4HH,
                                PSMZ32, PSMZ24, PSMZ16, PSMZ16S};
    for (uint32_t psm : formats) {
        unsigned b = psm_bits(psm);
        uint32_t vmask = b == 32 ? ~0u : (1u << (psm == PSMT8H ? 8 : psm == PSMT4HL || psm == PSMT4HH ? 4 : b)) - 1;
        const uint32_t bw = 4, w = 256, h = 128, bp = 64;
        std::vector<uint32_t> want(w * h);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                want[y * w + x] = rng() & vmask;
                mem->write(psm, bp, bw, x, y, want[y * w + x]);
            }
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                CHECK(mem->read(psm, bp, bw, x, y) == want[y * w + x], "round trip psm 0x%02x at %u,%u", psm, x, y);
    }
    // T8H/T4HL/T4HH live in a CT24 buffer's top byte: writing CT24 leaves them alone and back.
    mem->write(PSMCT32, 0, 1, 3, 3, 0x11223344);
    mem->write(PSMT4HH, 0, 1, 3, 3, 0xA);
    mem->write(PSMCT24, 0, 1, 3, 3, 0x00ABCDEF);
    CHECK(mem->read(PSMCT32, 0, 1, 3, 3) == 0xA1ABCDEF, "CT24/T4HH sharing: %08x", mem->read(PSMCT32, 0, 1, 3, 3));

    if (failures) {
        std::printf("gs_swizzle_test: %d failures\n", failures);
        return 1;
    }
    std::printf("gs_swizzle_test: ok\n");
    return 0;
}
