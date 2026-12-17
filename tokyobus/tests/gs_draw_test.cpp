// Drawing known primitives into local memory and checking pixels: sprites, triangles (flat and Gouraud), Z test,
// alpha blending, alpha test, textures uploaded through IMAGE (CT32, T8 with a CLUT), local->host readback,
// SIGNAL/FINISH interrupts, the display composition handed to on_present, and a packed ST's Q (tbg2's caption).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "gs.hpp"

using namespace tokyobus;
using namespace tokyobus::gs;

static int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static uint64_t xyz(int x, int y, uint32_t z) { return uint64_t(x * 16) | uint64_t(y * 16) << 16 | uint64_t(z) << 32; }
static uint64_t rgbaq(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    return r | g << 8 | b << 16 | uint64_t(a) << 24 | uint64_t(0x3F800000) << 32;
}

static void setup(Gs& gs) {
    gs.write_register(0x4C, uint64_t(0) | uint64_t(4) << 16 | uint64_t(PSMCT32) << 24);  // FRAME_1: FBP 0, FBW 4
    gs.write_register(0x4E, uint64_t(100) | uint64_t(0) << 24);                         // ZBUF_1: ZBP 100, Z32
    gs.write_register(0x40, uint64_t(255) << 16 | uint64_t(255) << 48);                 // SCISSOR 0-255
    gs.write_register(0x18, 0);                                                         // XYOFFSET
    gs.write_register(0x47, 0);                                                         // TEST: nothing
    gs.write_register(0x1A, 1);                                                         // PRMODECONT
}
static uint32_t px(Gs& gs, int x, int y) { return gs.local_memory().read(PSMCT32, 0, 4, uint32_t(x), uint32_t(y)); }

static void sprite(Gs& gs, int x0, int y0, int x1, int y1, uint32_t z, uint64_t color, uint64_t prim = 6) {
    gs.write_register(0x00, prim);
    gs.write_register(0x01, color);
    gs.write_register(0x05, xyz(x0, y0, z));
    gs.write_register(0x05, xyz(x1, y1, z));
}

int main() {
    auto gsp = std::make_unique<Gs>();
    Gs& gs = *gsp;
    setup(gs);

    // A sprite covers [x0, x1) x [y0, y1).
    sprite(gs, 10, 10, 20, 15, 0, rgbaq(255, 0, 0, 0x80));
    CHECK(px(gs, 10, 10) == 0x800000FF, "sprite corner %08x", px(gs, 10, 10));
    CHECK(px(gs, 19, 14) == 0x800000FF, "sprite far corner");
    CHECK(px(gs, 20, 14) == 0 && px(gs, 19, 15) == 0, "sprite exclusive edges");

    // Z test: GEQUAL with a nearer then a farther sprite.
    gs.write_register(0x47, uint64_t(1) << 16 | uint64_t(2) << 17);  // ZTE, ZTST GEQUAL
    sprite(gs, 30, 30, 40, 40, 1000, rgbaq(0, 255, 0, 0x80));
    sprite(gs, 30, 30, 40, 40, 500, rgbaq(0, 0, 255, 0x80));
    CHECK(px(gs, 35, 35) == 0x8000FF00, "Z test kept the nearer %08x", px(gs, 35, 35));
    CHECK(gs.local_memory().read(PSMZ32, 100 * 32, 4, 35, 35) == 1000, "Z written");
    gs.write_register(0x47, 0);

    // Blending: (Cs - Cd) * As >> 7 + Cd with As 0x40: half way.
    gs.write_register(0x42, uint64_t(0) | 1 << 2 | 0 << 4 | 1 << 6);  // A=Cs B=Cd C=As D=Cd
    sprite(gs, 10, 10, 12, 12, 0, rgbaq(0, 0, 255, 0x40), 6 | 1 << 6);
    CHECK(px(gs, 10, 10) == 0x407F007Fu, "blend %08x", px(gs, 10, 10));

    // Alpha test: GREATER than 0x50 with FB_ONLY failing (pixel written anyway), KEEP failing (not written).
    gs.write_register(0x47, 1 | 6 << 1 | 0x50 << 4 | 0 << 12);
    sprite(gs, 50, 50, 52, 52, 0, rgbaq(9, 9, 9, 0x20));
    CHECK(px(gs, 50, 50) == 0, "alpha test KEEP");
    gs.write_register(0x47, 1 | 6 << 1 | 0x50 << 4 | 1 << 12);
    sprite(gs, 50, 50, 52, 52, 0, rgbaq(9, 9, 9, 0x20));
    CHECK(px(gs, 50, 50) == 0x20090909, "alpha test FB_ONLY %08x", px(gs, 50, 50));
    gs.write_register(0x47, 0);

    // A flat triangle: (100,100) (140,100) (100,140): inside at (105,105), outside at (139,139), top-left rule:
    // the top edge's pixels are in, the diagonal's exact points aren't double drawn.
    gs.write_register(0x00, 3);
    gs.write_register(0x01, rgbaq(1, 2, 3, 4));
    gs.write_register(0x05, xyz(100, 100, 0));
    gs.write_register(0x05, xyz(140, 100, 0));
    gs.write_register(0x05, xyz(100, 140, 0));
    CHECK(px(gs, 105, 105) == 0x04030201, "triangle inside");
    CHECK(px(gs, 100, 100) == 0x04030201, "triangle top-left vertex");
    CHECK(px(gs, 139, 139) == 0, "triangle outside");
    CHECK(px(gs, 140, 100) == 0, "triangle right vertex excluded");

    // Gouraud: colours interpolated; the middle of an edge is the average.
    gs.write_register(0x00, 3 | 1 << 3);
    gs.write_register(0x01, rgbaq(0, 0, 0, 0));
    gs.write_register(0x05, xyz(150, 150, 0));
    gs.write_register(0x01, rgbaq(200, 0, 0, 0));
    gs.write_register(0x05, xyz(250, 150, 0));
    gs.write_register(0x01, rgbaq(0, 0, 0, 0));
    gs.write_register(0x05, xyz(150, 250, 0));
    CHECK((px(gs, 200, 150) & 255) == 100, "gouraud %08x", px(gs, 200, 150));

    // A texture uploaded through IMAGE (CT32, 4x4 at TBP 0x2000), drawn with UV, decal.
    {
        gs.write_register(0x50, uint64_t(0x2000) << 32 | uint64_t(1) << 48 | uint64_t(PSMCT32) << 56);  // BITBLTBUF
        gs.write_register(0x51, 0);
        gs.write_register(0x52, 4 | uint64_t(4) << 32);
        gs.write_register(0x53, 0);
        std::vector<U128> q;
        U128 tag{};
        tag.d[0] = 4 | uint64_t(1) << 15 | uint64_t(2) << 58;
        q.push_back(tag);
        for (int i = 0; i < 4; ++i) {
            U128 d{};
            for (int k = 0; k < 4; ++k) d.w[k] = 0x80000000u | uint32_t(i * 4 + k);
            q.push_back(d);
        }
        gs.gif_path(3, q);
        CHECK(gs.local_memory().read(PSMCT32, 0x2000, 1, 3, 2) == 0x8000000Bu, "upload");
        // TEX0_1: TBP 0x2000, TBW 1, CT32, TW=TH=2 (4x4), TCC, decal.
        gs.write_register(0x06, uint64_t(0x2000) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(2) << 26 |
                                    uint64_t(2) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        gs.write_register(0x14, 0);  // nearest
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);  // sprite, TME, FST
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(60, 60, 0));
        gs.write_register(0x03, 64 | uint64_t(64) << 16);
        gs.write_register(0x05, xyz(64, 64, 0));
        CHECK(px(gs, 62, 61) == 0x80000006u, "textured sprite %08x", px(gs, 62, 61));
        // The texture cache sees a later upload over the same memory.
        gs.write_register(0x53, 0);
        gs.gif_path(3, q);  // same data: still valid
        gs.local_memory().stamp++;
        gs.local_memory().write(PSMCT32, 0x2000, 1, 2, 1, 0x80ABCDEF);
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(60, 60, 0));
        gs.write_register(0x03, 64 | uint64_t(64) << 16);
        gs.write_register(0x05, xyz(64, 64, 0));
        CHECK(px(gs, 62, 61) == 0x80ABCDEFu, "texture cache invalidated %08x", px(gs, 62, 61));
    }

    // T8 with a CSM1 CT32 CLUT: index 9 is stored at CLUT image position 17 (entries 8-15 and 16-23 swapped).
    {
        LocalMemory& m = gs.local_memory();
        m.write(PSMCT32, 0x2100, 1, 1, 1, 0x80112233);  // position 17 = (1, 1)
        m.write(PSMT8, 0x2200, 2, 0, 0, 9);
        gs.write_register(0x06, uint64_t(0x2200) | uint64_t(2) << 14 | uint64_t(PSMT8) << 20 | uint64_t(1) << 34 |
                                    uint64_t(1) << 35 | uint64_t(0x2100) << 37 | uint64_t(PSMCT32) << 51 |
                                    uint64_t(1) << 61);
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(70, 70, 0));
        gs.write_register(0x03, 16 | uint64_t(16) << 16);
        gs.write_register(0x05, xyz(71, 71, 0));
        CHECK(px(gs, 70, 70) == 0x80112233u, "T8 CLUT %08x", px(gs, 70, 70));
    }

    // Local->host: read back the 4x4 texture.
    {
        gs.write_register(0x50, uint64_t(0x2000) | uint64_t(1) << 16 | uint64_t(PSMCT32) << 24);
        gs.write_register(0x51, 0);
        gs.write_register(0x52, 4 | uint64_t(4) << 32);
        gs.write_register(0x53, 1);
        CHECK(gs.readback_pending() == 4, "readback size %zu", gs.readback_pending());
        U128 out[4];
        gs.read_transfer(out);
        CHECK(out[3].w[3] == 0x8000000Fu, "readback data %08x", out[3].w[3]);
    }

    // SIGNAL and FINISH raise interrupts unless masked; CSR clears by writing 1.
    {
        int irq = 0;
        gs.on_interrupt = [&] { ++irq; };
        gs.write_privileged(0x12001010, 0);  // IMR: nothing masked
        gs.write_register(0x61, 0);
        CHECK(irq == 1 && (gs.read_privileged(0x12001000) & 2), "FINISH");
        gs.write_privileged(0x12001000, 2);
        CHECK(!(gs.read_privileged(0x12001000) & 2), "CSR clear");
        gs.write_register(0x60, 0x1234 | uint64_t(0xFFFF) << 32);
        CHECK(irq == 2 && (gs.read_privileged(0x12001080) & 0xFFFFFFFF) == 0x1234, "SIGNAL");
        gs.write_privileged(0x12001010, 0x0800);  // VSMSK
        gs.vsync();
        CHECK(irq == 2 && (gs.read_privileged(0x12001000) & 8), "VSINT masked");
    }

    // Display: circuit 1 shows the frame buffer.
    {
        Gs::Frame got;
        std::vector<uint8_t> copy;
        gs.on_present = [&](const Gs::Frame& f) {
            got = f;
            copy.assign(f.rgba, f.rgba + size_t(f.width) * f.height * 4);
        };
        gs.write_privileged(0x12000000, 1 | 1 << 5 | 0xFF << 8);                  // PMODE: EN1, ALP 255
        gs.write_privileged(0x12000070, uint64_t(4) << 9);                         // DISPFB1: FBW 4, CT32
        gs.write_privileged(0x12000080, uint64_t(255) << 32 | uint64_t(223) << 44);  // DISPLAY1: 256x224
        gs.vsync();
        CHECK(got.width == 256 && got.height == 224, "display size %ux%u", got.width, got.height);
        if (!copy.empty()) CHECK(copy[(10 * 256 + 15) * 4 + 0] == 255, "display pixel (the red sprite)");
    }

    // Widescreen 4/3 (docs/gs.md, "Widescreen"): 2D narrowed by 3/4 about the scissor's middle (0-256: 128), or with
    // the HUD at the edges, a primitive in the left third about the left edge; with flat_paths a PATH2/3 triangle
    // too, a PATH1 one (3D) not.
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        g->options.widescreen = 4.0f / 3.0f;
        sprite(*g, 168, 100, 208, 104, 0, rgbaq(255, 0, 0, 0x80));  // -> 158..188
        CHECK(px(*g, 160, 101) == 0x800000FF && px(*g, 187, 101) == 0x800000FF, "widescreen: sprite narrowed");
        CHECK(px(*g, 190, 101) == 0 && px(*g, 157, 101) == 0, "widescreen: nothing outside the narrowed sprite");
        g->options.hud = 1;
        sprite(*g, 8, 110, 48, 114, 0, rgbaq(0, 255, 0, 0x80));  // left third: about x 0 -> 6..36
        CHECK(px(*g, 7, 111) == 0x8000FF00 && px(*g, 35, 111) == 0x8000FF00 && px(*g, 37, 111) == 0, "widescreen: edges");
        g->options.hud = 0;
        g->options.flat_paths = true;
        // A flat triangle through PATH3 (A+D: PRIM, RGBAQ, XYZ2 x3) and the same through PATH1.
        auto tri = [&](int path, int y) {
            std::vector<U128> q;
            U128 tag{};
            tag.d[0] = 5 | uint64_t(1) << 15 | uint64_t(0) << 58 | uint64_t(1) << 60;
            tag.d[1] = 0xE;
            q.push_back(tag);
            auto ad = [&](uint32_t reg, uint64_t v) { U128 x{}; x.d[0] = v; x.d[1] = reg; q.push_back(x); };
            ad(0x00, 3);
            ad(0x01, rgbaq(0, 0, 255, 0x80));
            ad(0x05, xyz(168, y, 0));
            ad(0x05, xyz(208, y, 0));
            ad(0x05, xyz(168, y + 8, 0));
            g->gif_path(path, q);
        };
        tri(3, 120);
        CHECK(px(*g, 160, 121) == 0x80FF0000 && px(*g, 190, 121) == 0, "widescreen: a PATH3 triangle narrowed");
        tri(1, 140);
        CHECK(px(*g, 170, 141) == 0x80FF0000 && px(*g, 160, 141) == 0, "widescreen: a PATH1 triangle (3D) left alone");
    }

    // Host->local transfers (the row fast path in Gs::host_to_local) against pixel-by-pixel writes: every uploaded
    // format, odd sizes and offsets, the data split into packets at random byte counts.
    {
        uint32_t rng = 12345;
        auto next = [&rng] { rng = rng * 1664525u + 1013904223u; return rng >> 8; };
        const uint32_t formats[] = {PSMCT32, PSMCT24, PSMCT16, PSMCT16S, PSMT8, PSMT4, PSMT8H, PSMT4HL, PSMZ32};
        for (int round = 0; round < 120; ++round) {
            Gs g;
            gs::LocalMemory& ref = *new gs::LocalMemory(g.local_memory());
            const uint32_t psm = formats[round % 9], bpp = gs::psm_bits(psm);
            const uint32_t bp = (next() % 64) * 32, bw = 2 + next() % 4 * 2;
            uint32_t w = 1 + next() % 90, h = 1 + next() % 20, dx = next() % 40, dy = next() % 40;
            if (round >= 60) {  // whole blocks (the block-row path), sometimes starting a row of blocks late
                w = 32 * (1 + next() % 4);
                h = 16 * (1 + next() % 3) + (round % 3 == 0 ? next() % 16 : 0);
                dx = 32 * (next() % 3);
                dy = 16 * (next() % 3) + (round % 4 == 0 ? next() % 16 : 0);
            }
            const size_t pixels = size_t(w) * h, bytes = (pixels * bpp + 7) / 8, qwords = (bytes + 15) / 16;
            std::vector<uint8_t> data(qwords * 16);
            for (auto& b8 : data) b8 = static_cast<uint8_t>(next());
            // The reference: each pixel as the transfer orders them.
            for (size_t i = 0; i < pixels; ++i) {
                uint32_t v = 0;
                if (bpp == 4) v = (data[i / 2] >> ((i & 1) * 4)) & 15;
                else std::memcpy(&v, &data[i * (bpp / 8)], bpp / 8);
                ref.write(psm, bp, bw, (dx + uint32_t(i % w)) & 2047, (dy + uint32_t(i / w)) & 2047, v);
            }
            g.write_register(0x50, uint64_t(bp) << 32 | uint64_t(bw) << 48 | uint64_t(psm) << 56);
            g.write_register(0x51, uint64_t(dx) << 32 | uint64_t(dy) << 48);
            g.write_register(0x52, w | uint64_t(h) << 32);
            g.write_register(0x53, 0);
            // IMAGE packets of random lengths (whole qwords: the GIF's unit), so rows and pixels split across them.
            size_t at = 0;
            while (at < qwords) {
                const size_t n = std::min<size_t>(qwords - at, round >= 60 && round % 2 ? 1 + next() % 300 : 1 + next() % 7);
                std::vector<U128> q;
                U128 tag{};
                tag.d[0] = n | uint64_t(1) << 15 | uint64_t(2) << 58;
                q.push_back(tag);
                for (size_t k = 0; k < n; ++k) {
                    U128 d{};
                    std::memcpy(&d, &data[(at + k) * 16], 16);
                    q.push_back(d);
                }
                g.gif_path(3, q);
                at += n;
            }
            const bool same = std::memcmp(ref.words(), g.local_memory().words(), sizeof(uint32_t) * gs::kMemWords) == 0;
            CHECK(same, "host->local transfer: psm %02x %ux%u at (%u,%u) bp %u bw %u differs from pixel writes", psm, w, h, dx, dy, bp, bw);
            delete &ref;
        }
    }

    // Packed ST's Q: tbg2's attract caption. Its text is a 512x32 CT32 texture at TBP 0x3985 (TBW 8) drawn as one STQ
    // sprite from a PACKED packet that gives RGBA first, then ST (Q 1.0) and XYZ2 for each corner, right after 3D
    // packets whose last ST carried a 1/w of about 0.0044. The sprite must sample its texels 1:1 (each pixel the texel
    // at its offset from the corner, as the GS memory rules place them), not with the 3D packet's Q (noise).
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        const uint32_t tbp = 0x3985, tw = 512, th = 32;
        auto texel = [](uint32_t u, uint32_t v) {  // a pattern where any texel out of place shows
            return 0x80000000u | (((u * 2654435761u) ^ (v * 40503u) ^ (u << 9 | v)) & 0xFFFFFFu);
        };
        // The upload, as the game sends it: BITBLTBUF/TRXPOS/TRXREG/TRXDIR, then IMAGE through PATH3.
        g->write_register(0x50, uint64_t(tbp) << 32 | uint64_t(tw / 64) << 48 | uint64_t(PSMCT32) << 56);
        g->write_register(0x51, 0);
        g->write_register(0x52, tw | uint64_t(th) << 32);
        g->write_register(0x53, 0);
        std::vector<U128> img;
        U128 itag{};
        itag.d[0] = (tw * th / 4) | uint64_t(1) << 15 | uint64_t(2) << 58;
        img.push_back(itag);
        for (uint32_t i = 0; i < tw * th; i += 4) {
            U128 d{};
            for (uint32_t k = 0; k < 4; ++k) d.w[k] = texel((i + k) % tw, (i + k) / tw);
            img.push_back(d);
        }
        g->gif_path(3, img);
        bool uploaded = true;
        for (uint32_t v = 0; v < th && uploaded; ++v)
            for (uint32_t u = 0; u < tw && uploaded; ++u)
                uploaded = g->local_memory().read(PSMCT32, tbp, tw / 64, u, v) == texel(u, v);
        CHECK(uploaded, "caption: the texture's upload");
        // TEX0_1: TBP 0x3985, TBW 8, CT32, 2^9 x 2^5, TCC, decal (the texel as it is); nearest.
        g->write_register(0x06, uint64_t(tbp) | uint64_t(tw / 64) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(9) << 26 |
                                    uint64_t(5) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        g->write_register(0x14, 0);
        auto f32 = [](float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; };
        auto q4 = [](uint32_t a, uint32_t b, uint32_t c, uint32_t d) { U128 x{}; x.w[0] = a; x.w[1] = b; x.w[2] = c; x.w[3] = d; return x; };
        // A 3D packet's vertex first (ST with Q ~ 1/w, RGBA, XYZF2 of a point outside the scissor): Q left at 0.0044.
        {
            std::vector<U128> q;
            U128 tag{};
            tag.d[0] = 1 | uint64_t(1) << 15 | uint64_t(1) << 46 | uint64_t(0) << 47 | uint64_t(0) << 58 | uint64_t(3) << 60;
            tag.d[1] = 0x2 | 0x1 << 4 | 0x4 << 8;  // ST, RGBA, XYZF2
            q.push_back(tag);
            q.push_back(q4(f32(0.0123f), f32(0.0045f), f32(0.0044f), 0));
            q.push_back(q4(0x70, 0x70, 0x70, 0x80));
            q.push_back(q4(4000 * 16, 4000 * 16, 0, 0));
            g->gif_path(1, q);
        }
        // The caption's packet: PRIM (sprite, TME), RGBA, then ST (Q 1.0) and XYZ2 for each corner. The sprite covers
        // (40,40)-(104,56); S, T cover texels 0-64 and 0-16.
        {
            std::vector<U128> q;
            U128 tag{};
            tag.d[0] = 1 | uint64_t(1) << 15 | uint64_t(0) << 58 | uint64_t(6) << 60;
            tag.d[1] = 0x0 | 0x1 << 4 | 0x2 << 8 | 0x5 << 12 | 0x2 << 16 | 0x5 << 20;  // PRIM RGBA ST XYZ2 ST XYZ2
            q.push_back(tag);
            q.push_back(q4(6 | 1 << 4, 0, 0, 0));
            q.push_back(q4(0x80, 0x80, 0x80, 0x80));
            q.push_back(q4(f32(0.0f), f32(0.0f), f32(1.0f), 0));
            q.push_back(q4(40 * 16, 40 * 16, 0, 0));
            q.push_back(q4(f32(64.0f / tw), f32(16.0f / th), f32(1.0f), 0));
            q.push_back(q4(104 * 16, 56 * 16, 0, 0));
            g->gif_path(3, q);
        }
        int wrong = 0, first_x = -1, first_y = -1;
        for (int y = 40; y < 56; ++y)
            for (int x = 40; x < 104; ++x)
                if (px(*g, x, y) != texel(uint32_t(x - 40), uint32_t(y - 40)) && wrong++ == 0) first_x = x, first_y = y;
        CHECK(wrong == 0, "caption: %d of 1024 pixels aren't their texel (first at %d,%d: %08x, texel %08x)", wrong,
              first_x, first_y, wrong ? px(*g, first_x, first_y) : 0u,
              wrong ? texel(uint32_t(first_x - 40), uint32_t(first_y - 40)) : 0u);
    }

    if (failures) { std::printf("gs_draw_test: %d failures\n", failures); return 1; }
    std::printf("gs_draw_test: ok\n");
    return 0;
}
