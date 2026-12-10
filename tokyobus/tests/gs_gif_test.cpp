// GIF packet parsing: PACKED (every descriptor), REGLIST, IMAGE, EOP, packets split across calls.
#include <cstdio>
#include <cstring>
#include <vector>

#include "gif.hpp"

using namespace tokyobus;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Rec : GifSink {
    struct W { uint32_t reg; uint64_t v; };
    std::vector<W> writes;
    size_t image_qwords = 0;
    uint64_t st = 0, rgba = 0;
    uint32_t q = 0;
    void gif_write(uint32_t reg, uint64_t v) override { writes.push_back({reg, v}); }
    void gif_image(std::span<const U128> qw) override { image_qwords += qw.size(); }
    void gif_packed_st(uint64_t s, uint32_t qq) override { st = s; q = qq; }
    void gif_packed_rgba(uint64_t c) override { rgba = c; }
};

static U128 tag(uint32_t nloop, bool eop, uint32_t flg, uint32_t nreg, uint64_t regs, bool pre = false, uint32_t prim = 0) {
    U128 t{};
    t.d[0] = nloop | uint64_t(eop) << 15 | uint64_t(pre) << 46 | uint64_t(prim) << 47 | uint64_t(flg) << 58 |
             uint64_t(nreg & 15) << 60;
    t.d[1] = regs;
    return t;
}
static U128 q4(uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    U128 q{};
    q.w[0] = a; q.w[1] = b; q.w[2] = c; q.w[3] = d;
    return q;
}

int main() {
    {  // PACKED with PRE, all descriptor kinds
        Rec r;
        GifPath p;
        // regs: PRIM(0) RGBAQ(1) ST(2) UV(3) XYZF2(4) XYZ2(5) TEX0_1(6) FOG(A) A+D(E) NOP(F) XYZ2 with ADC
        uint64_t regs = 0x0 | 0x1ull << 4 | 0x2ull << 8 | 0x3ull << 12 | 0x4ull << 16 | 0x5ull << 20 | 0x6ull << 24 |
                        0xAull << 28 | 0xEull << 32 | 0xFull << 36 | 0x5ull << 40;
        std::vector<U128> pk = {tag(1, true, 0, 11, regs, true, 0x5B)};
        pk.push_back(q4(0x123, 0, 0, 0));
        pk.push_back(q4(0x10, 0x20, 0x30, 0x40));
        pk.push_back(q4(0x3F800000, 0x40000000, 0x40400000, 0));
        pk.push_back(q4(0x1234, 0x2345, 0, 0));
        pk.push_back(q4(0x8000, 0x9000, 0xABCDEF0, 0x0000AB0));
        pk.push_back(q4(0x7000, 0x7100, 0xDEADBEEF, 0));
        U128 t0{}; t0.d[0] = 0x1122334455667788ull; pk.push_back(t0);
        pk.push_back(q4(0, 0, 0, 0x770));
        U128 ad{}; ad.d[0] = 0xCAFE; ad.d[1] = 0x4C; pk.push_back(ad);
        pk.push_back(q4(1, 2, 3, 4));
        pk.push_back(q4(0x10, 0x20, 0x30, 0x8000));
        size_t used = p.feed(r, pk, true);
        CHECK(used == pk.size(), "PACKED used %zu", used);
        CHECK(r.writes.size() == 9, "PACKED writes %zu", r.writes.size());
        if (r.writes.size() == 9) {
            CHECK(r.writes[0].reg == 0 && r.writes[0].v == 0x5B, "PRE");
            CHECK(r.writes[1].reg == 0 && r.writes[1].v == 0x123, "PRIM");
            CHECK(r.rgba == 0x40302010, "RGBA %llx", (unsigned long long)r.rgba);
            CHECK(r.st == 0x400000003F800000ull && r.q == 0x40400000, "ST/Q");
            CHECK(r.writes[2].reg == 3 && r.writes[2].v == (0x1234 | 0x2345u << 16), "UV");
            CHECK(r.writes[3].reg == 4 && r.writes[3].v == (0x8000 | 0x9000ull << 16 | 0xABCDEFull << 32 | 0xABull << 56), "XYZF2 %llx", (unsigned long long)r.writes[3].v);
            CHECK(r.writes[4].reg == 5 && r.writes[4].v == (0x7000 | 0x7100ull << 16 | 0xDEADBEEFull << 32), "XYZ2");
            CHECK(r.writes[5].reg == 6 && r.writes[5].v == 0x1122334455667788ull, "TEX0");
            CHECK(r.writes[6].reg == 0xA && r.writes[6].v == 0x77ull << 56, "FOG");
            CHECK(r.writes[7].reg == 0x4C && r.writes[7].v == 0xCAFE, "A+D");
            CHECK(r.writes[8].reg == 0xD, "XYZ2 with ADC goes to XYZ3");
        }
    }
    {  // REGLIST, odd register count (padding), split in the middle
        Rec r;
        GifPath p;
        std::vector<U128> pk = {tag(3, false, 1, 1, 0x1)};
        U128 a{}; a.d[0] = 11; a.d[1] = 22; pk.push_back(a);
        U128 b{}; b.d[0] = 33; b.d[1] = 0xFFFF; pk.push_back(b);
        pk.push_back(tag(0, true, 2, 1, 0));  // EOP, empty
        size_t u1 = p.feed(r, std::span(pk).subspan(0, 2), true);
        CHECK(u1 == 2 && p.in_packet(), "REGLIST split");
        size_t u2 = p.feed(r, std::span(pk).subspan(2), true);
        CHECK(u2 == 2, "REGLIST rest %zu", u2);
        CHECK(r.writes.size() == 3 && r.writes[2].v == 33 && r.writes[0].reg == 1, "REGLIST writes");
    }
    {  // IMAGE, EOP stops PATH1 before the next packet
        Rec r;
        GifPath p;
        std::vector<U128> pk = {tag(4, true, 2, 1, 0), {}, {}, {}, {}, tag(1, true, 0, 1, 0xF), {}};
        size_t used = p.feed(r, pk, true);
        CHECK(used == 5 && r.image_qwords == 4, "IMAGE used %zu qw %zu", used, r.image_qwords);
        used = p.feed(r, pk, false);
        CHECK(used == pk.size(), "PATH3 takes everything");
    }
    if (failures) { std::printf("gs_gif_test: %d failures\n", failures); return 1; }
    std::printf("gs_gif_test: ok\n");
    return 0;
}
