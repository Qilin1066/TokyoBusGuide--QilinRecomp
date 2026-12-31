// Drawing known primitives into local memory and checking pixels: sprites, triangles (flat and Gouraud), Z test,
// alpha blending, alpha test, textures uploaded through IMAGE (CT32, T8 with a CLUT), local->host readback,
// SIGNAL/FINISH interrupts, the display composition handed to on_present (black at its size once both circuits are
// switched off), a packed ST's Q (tbg2's caption), and the widescreen placement of 2D (strips and fans as one piece, a
// dimming in fans, a menu's backdrop in pieces under its 3D floor).
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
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
        // A further IMAGE tag past the area's end (the transfer done): ignored, as the excess within one tag is (it
        // stopped the program with "no host->local transfer started").
        {
            std::vector<U128> more(2);
            more[0].d[0] = 1 | uint64_t(1) << 15 | uint64_t(2) << 58;
            more[1].w[0] = more[1].w[1] = more[1].w[2] = more[1].w[3] = 0x12345678u;
            gs.gif_path(3, more);
            CHECK(gs.local_memory().read(PSMCT32, 0x2000, 1, 0, 0) == 0x80000000u, "IMAGE past a transfer's end ignored");
        }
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
        const Gs::IrqCounts n0 = gs.irq_counts();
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
        // Unmasking a flag that is set raises the interrupt it held back (the line is CSR & ~IMR); masking it again
        // and unmasking raises again; unmasking a flag that isn't set, or masking, raises nothing.
        gs.write_privileged(0x12001010, 0x0100);  // SIGMSK only: VSINT unmasked while set
        CHECK(irq == 3 && gs.read_privileged(0x12001010) == 0x0100, "VSINT unmasked while set: %d", irq);
        gs.write_privileged(0x12001010, 0x0100);  // (no change)
        CHECK(irq == 3, "an IMR write that unmasks nothing new: %d", irq);
        gs.write_privileged(0x12001010, 0x0900);
        gs.write_privileged(0x12001010, 0x0100);
        CHECK(irq == 4, "masked and unmasked again: %d", irq);
        gs.write_privileged(0x12001000, 8);
        gs.write_privileged(0x12001010, 0x0900);
        gs.write_privileged(0x12001010, 0x0000);  // SIGNAL (set by the write of 0x60 above, never cleared) unmasked
        CHECK(irq == 5, "SIGNAL, still set from before, unmasked: %d", irq);
        gs.write_privileged(0x12001000, 1);
        gs.write_privileged(0x12001010, 0x7F00);
        gs.write_privileged(0x12001010, 0x0000);
        CHECK(irq == 5 && (gs.read_privileged(0x12001000) & 0x1F) == 0, "nothing set: unmasking raises nothing: %d", irq);
        // The counts by source (the end of a run's "gs interrupts" line) add up to the interrupts raised.
        Gs::IrqCounts n = gs.irq_counts();
        for (unsigned i = 0; i < 5; ++i) n.raised[i] -= n0.raised[i];
        n.by_imr -= n0.by_imr, n.masked_sets -= n0.masked_sets;
        CHECK(n.raised[0] == 1 && n.raised[1] == 1 && n.raised[3] == 0 && n.by_imr == 3 && n.masked_sets == 1 &&
                  n.raised[0] + n.raised[1] + n.raised[2] + n.raised[3] + n.raised[4] + n.by_imr == static_cast<uint64_t>(irq),
              "irq counts: SIGNAL %llu FINISH %llu VSINT %llu IMR %llu masked %llu", static_cast<unsigned long long>(n.raised[0]),
              static_cast<unsigned long long>(n.raised[1]), static_cast<unsigned long long>(n.raised[3]),
              static_cast<unsigned long long>(n.by_imr), static_cast<unsigned long long>(n.masked_sets));
        gs.write_privileged(0x12001010, 0x0800);  // (as before: VSMSK)
    }

    // The vertical blank in its two parts (main.cpp's GS thread): vblank_signal turns the field and raises VSINT at
    // once, read without the lock (csr(), the same as read_privileged's CSR); vblank_picture presents and changes no
    // CSR bit.
    {
        auto g = std::make_unique<Gs>();
        int irq = 0, pictures = 0;
        g->on_interrupt = [&] { ++irq; };
        g->on_present = [&](const Gs::Frame&) { ++pictures; };
        g->write_privileged(0x12001010, 0);  // IMR: nothing masked
        const uint64_t before = g->csr();
        CHECK(before == g->read_privileged(0x12001000) && (before >> 16) == 0x551B && (before & 0xC000) == 0x4000, "csr() %llx",
              static_cast<unsigned long long>(before));
        g->vblank_signal();
        const uint64_t after = g->csr();
        CHECK(irq == 1 && (after & 8) && ((after ^ before) & (1u << 13)) && pictures == 0, "vblank_signal: VSINT, FIELD %llx",
              static_cast<unsigned long long>(after));
        g->write_privileged(0x12000000, 1);  // PMODE: EN1
        g->write_privileged(0x12000080, uint64_t(63) << 32 | uint64_t(31) << 44);  // DISPLAY1: 64x32
        g->vblank_picture();
        CHECK(pictures == 1 && g->csr() == after && irq == 1, "vblank_picture: a picture, CSR unchanged");
        g->write_privileged(0x12001000, 8);
        CHECK(!(g->csr() & 8) && g->csr() == g->read_privileged(0x12001000), "VSINT cleared, seen by csr()");
        g->vsync();
        CHECK(irq == 2 && (g->csr() & 8) && ((g->csr() ^ after) & (1u << 13)) && pictures == 2, "vsync: both parts");
    }

    // The blank's VSINT from the clock thread (no lock) against FINISH from the GS's thread and a handler's
    // acknowledgements (write 1 to clear, both under the GS's lock as main.cpp has them): no bit lost, no interrupt lost
    // or doubled. Every interrupt is one bit going from 0 to 1; only the acknowledging thread clears, and only a bit it
    // saw set, so the interrupts are its clears plus the bits left set. The field turns once a blank. The three start
    // together, and the two writers go on (blanks in pairs, so the count stays odd) until the acknowledging thread has
    // cleared kMinClears bits, so a slow runner that schedules it late still races them (at most 20 s).
    {
        auto g = std::make_unique<Gs>();
        std::atomic<uint64_t> irq{0};
        g->on_interrupt = [&] { irq.fetch_add(1, std::memory_order_relaxed); };
        g->write_privileged(0x12001010, 0);  // IMR: nothing masked
        std::mutex gs_lock;  // (g_gs_mutex)
        constexpr int kBlanks = 20001, kFinishes = 20000;
        constexpr uint64_t kMinClears = 200;
        std::atomic<int> running{2};
        std::atomic<bool> go{false};
        std::atomic<uint64_t> cleared{0};  // (clears, for the writers)
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        const auto more = [&] { return cleared.load() < kMinClears && std::chrono::steady_clock::now() < deadline; };
        uint64_t clears = 0;
        const U128 finish[2] = {[] {
                                    U128 t{};
                                    t.d[0] = 1 | uint64_t(1) << 15 | uint64_t(1) << 60;  // NLOOP 1, EOP, PACKED, 1 register
                                    t.d[1] = 0xE;                                        // A+D
                                    return t;
                                }(),
                                [] {
                                    U128 a{};
                                    a.d[1] = 0x61;  // FINISH
                                    return a;
                                }()};
        std::thread blanks([&] {
            while (!go.load()) std::this_thread::yield();
            for (int i = 0; i < kBlanks; ++i) g->vblank_signal();
            while (more()) {
                g->vblank_signal();
                g->vblank_signal();
            }
            running.fetch_sub(1);
        });
        std::thread drawer([&] {
            while (!go.load()) std::this_thread::yield();
            for (int i = 0; i < kFinishes || more(); ++i) {
                const std::lock_guard lk(gs_lock);
                g->gif_path(3, finish);
            }
            running.fetch_sub(1);
        });
        go.store(true);
        while (running.load() > 0) {
            const uint64_t c = g->csr() & 0xA;
            if (!c) continue;
            const std::lock_guard lk(gs_lock);
            g->write_privileged(0x12001000, c);  // the bits seen set, cleared
            clears += static_cast<uint64_t>(std::popcount(c));
            cleared.store(clears);
        }
        blanks.join();
        drawer.join();
        const uint64_t left = static_cast<uint64_t>(std::popcount(g->csr() & 0xA));
        CHECK(irq.load() == clears + left && clears >= kMinClears, "VSINT/FINISH against acknowledgements: %llu interrupts, %llu cleared, %llu left",
              static_cast<unsigned long long>(irq.load()), static_cast<unsigned long long>(clears), static_cast<unsigned long long>(left));
        CHECK((g->csr() & (1u << 13)) != 0, "the field turned once a blank (odd count: set)");
        // A bit acknowledged while still set raises nothing; the next one to come raises one interrupt.
        g->write_privileged(0x12001000, 0xA);
        const uint64_t before = irq.load();
        g->vblank_signal();
        g->vblank_signal();  // (VSINT still set: no second interrupt)
        CHECK(irq.load() == before + 1 && (g->csr() & 8), "a set VSINT raises no second interrupt");
        g->write_privileged(0x12001000, 8);
        g->vblank_signal();
        CHECK(irq.load() == before + 2, "acknowledged, the next blank raises again");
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
        g->options.flat_paths = true;
        // A flat triangle through PATH3 (A+D: PRIM, RGBAQ, XYZ2 x3) and the same through PATH1.
        auto tri = [&](int path, int y, int xa = 168, int xb = 208) {
            std::vector<U128> q;
            U128 tag{};
            tag.d[0] = 5 | uint64_t(1) << 15 | uint64_t(0) << 58 | uint64_t(1) << 60;
            tag.d[1] = 0xE;
            q.push_back(tag);
            auto ad = [&](uint32_t reg, uint64_t v) { U128 x{}; x.d[0] = v; x.d[1] = reg; q.push_back(x); };
            ad(0x00, 3);
            ad(0x01, rgbaq(0, 0, 255, 0x80));
            ad(0x05, xyz(xa, y, 0));
            ad(0x05, xyz(xb, y, 0));
            ad(0x05, xyz(xa, y + 8, 0));
            g->gif_path(path, q);
        };
        tri(3, 120);
        CHECK(px(*g, 160, 121) == 0x80FF0000 && px(*g, 190, 121) == 0, "widescreen: a PATH3 triangle narrowed");
        tri(1, 140);
        CHECK(px(*g, 170, 141) == 0x80FF0000 && px(*g, 160, 141) == 0, "widescreen: a PATH1 triangle (3D) left alone");
        // The HUD at the edges: after widened 3D reaching across the screen (a street: a PATH1 triangle 0..256) a
        // primitive in the left third goes about the left edge. After 2D over the whole screen (a pause's dimming, a
        // new frame's backdrop) with no 3D since, or only a menu's small 3D (the triangle at 168..208), it is a menu's
        // and stays about the middle.
        g->options.hud = 1;
        sprite(*g, 8, 104, 48, 108, 0, rgbaq(0, 255, 0, 0x80));  // no 3D yet: about 128 -> 38..68
        CHECK(px(*g, 39, 105) == 0x8000FF00 && px(*g, 20, 105) != 0x8000FF00, "widescreen: edges leaves a menu in the middle");
        tri(1, 230, 0, 256);
        sprite(*g, 8, 110, 48, 114, 0, rgbaq(0, 255, 0, 0x80));  // left third: about x 0 -> 6..36
        CHECK(px(*g, 7, 111) == 0x8000FF00 && px(*g, 35, 111) == 0x8000FF00 && px(*g, 37, 111) == 0, "widescreen: edges");
        sprite(*g, 0, 0, 256, 256, 0, rgbaq(0, 0, 0, 0));  // the whole screen (0: the later checks of empty pixels hold)
        tri(1, 240);                                        // a menu's small 3D
        sprite(*g, 8, 200, 48, 204, 0, rgbaq(0, 255, 0, 0x80));  // left third, a menu's: about 128 -> 38..68
        CHECK(px(*g, 39, 201) == 0x8000FF00 && px(*g, 67, 201) == 0x8000FF00 && px(*g, 20, 201) != 0x8000FF00,
              "widescreen: edges leaves a menu (a full-screen 2D, then only small 3D) in the middle");
        tri(1, 230, 0, 256);
        sprite(*g, 8, 206, 48, 210, 0, rgbaq(0, 255, 0, 0x80));  // a street again: the edge
        CHECK(px(*g, 7, 207) == 0x8000FF00 && px(*g, 37, 207) == 0, "widescreen: edges again after a street");
        // A strip or fan through PATH3 (A+D: PRIM, RGBAQ, then its vertices), then TEXFLUSH (what draws a held one).
        auto strip = [&](uint64_t prim, std::initializer_list<std::pair<int, int>> vs, uint64_t color) {
            std::vector<U128> q;
            U128 tag{};
            tag.d[0] = (2 + vs.size()) | uint64_t(1) << 15 | uint64_t(0) << 58 | uint64_t(1) << 60;
            tag.d[1] = 0xE;
            q.push_back(tag);
            auto ad = [&](uint32_t reg, uint64_t v) { U128 x{}; x.d[0] = v; x.d[1] = reg; q.push_back(x); };
            ad(0x00, prim);
            ad(0x01, color);
            for (const auto& [vx, vy] : vs) ad(0x05, xyz(vx, vy, 0));
            g->gif_path(3, q);
            g->write_register(0x3F, 0);
        };
        // A strip is placed by all of it, not by its first triangle: 8..200 is about the middle (8 -> 38), though its
        // first triangle (8..40) is in the left third (about the left edge it would start at 6).
        strip(4, {{8, 20}, {8, 28}, {40, 20}, {40, 28}, {200, 20}, {200, 28}}, rgbaq(255, 0, 0, 0x80));
        CHECK(px(*g, 7, 24) == 0 && px(*g, 40, 24) == 0x800000FF && px(*g, 170, 24) == 0x800000FF,
              "widescreen: a strip placed as one piece by all its vertices");
        // A pause's dimming in two fans (tbg1's): the upper left half to x 246, then the lower right from x 10. Each
        // touches a side and covers the screen's height and nineteen twentieths of its width: the whole screen, drawn
        // as the game draws it (not narrowed, so the sides are dimmed too), and the HUD's part of the frame ends.
        strip(5, {{0, 0}, {0, 255}, {12, 255}, {246, 0}}, rgbaq(0, 0, 255, 0x80));
        strip(5, {{10, 255}, {246, 0}, {255, 0}, {255, 255}}, rgbaq(0, 0, 255, 0x80));
        CHECK(px(*g, 200, 4) == 0x80FF0000 && px(*g, 2, 120) == 0x80FF0000 && px(*g, 253, 250) == 0x80FF0000,
              "widescreen: a dimming drawn in fans covers the whole screen");
        sprite(*g, 8, 60, 48, 64, 0, rgbaq(0, 255, 0, 0x80));  // after the dimming: a menu's, about 128 -> 38..68
        CHECK(px(*g, 39, 61) == 0x8000FF00 && px(*g, 7, 61) != 0x8000FF00, "widescreen: a dimming in fans ends the HUD's frame");
        sprite(*g, 0, 0, 256, 256, 0, rgbaq(0, 0, 0, 0));
        // A menu's backdrop in two pieces (tbg2's bus select: its wall) before street-wide 3D (its floor): still a
        // menu, its 2D about the middle. The next frame's full-screen 2D, a street and the HUD: the edge again.
        sprite(*g, 0, 0, 160, 256, 0, rgbaq(0, 0, 0, 0));
        sprite(*g, 160, 0, 256, 256, 0, rgbaq(0, 0, 0, 0));
        tri(1, 230, 0, 256);
        sprite(*g, 8, 216, 48, 220, 0, rgbaq(0, 255, 0, 0x80));
        CHECK(px(*g, 39, 217) == 0x8000FF00 && px(*g, 7, 217) != 0x8000FF00,
              "widescreen: a menu with a backdrop in pieces and a 3D floor keeps its 2D in the middle");
        sprite(*g, 0, 0, 256, 256, 0, rgbaq(0, 0, 0, 0));
        tri(1, 230, 0, 256);
        sprite(*g, 8, 216, 48, 220, 0, rgbaq(0, 255, 0, 0x80));
        CHECK(px(*g, 7, 217) == 0x8000FF00 && px(*g, 37, 217) == 0, "widescreen: edges again after the menu's frame");
        sprite(*g, 0, 0, 256, 256, 0, rgbaq(0, 0, 0, 0));
        g->options.hud = 0;
        // Under a scissor narrower than the frame (a panel, x 64-127), 2D is placed as one piece the scissor's size
        // on the whole frame (about 128: 64..128 -> 80..128) and the scissor with it, so what it draws stays inside
        // the placed panel: a sprite 40..150 -> 37..145, cut to 80..127. (Narrowed about the scissor's own middle, 96,
        // it would cover 64..127.)
        g->write_register(0x40, uint64_t(64) | uint64_t(127) << 16 | uint64_t(160) << 32 | uint64_t(170) << 48);
        sprite(*g, 40, 162, 150, 166, 0, rgbaq(255, 255, 0, 0x80));
        CHECK(px(*g, 81, 163) == 0x8000FFFF && px(*g, 126, 163) == 0x8000FFFF, "widescreen: a panel's sprite placed");
        CHECK(px(*g, 70, 163) == 0 && px(*g, 79, 163) == 0 && px(*g, 128, 163) == 0, "widescreen: a panel's scissor placed");
        g->write_register(0x40, uint64_t(255) << 16 | uint64_t(255) << 48);
        // 2D the game draws off the screen (x 260..300, past 256) stays off it: narrowed it would reach 227..257, but
        // the screen's scissor is placed too (0..256 -> 32..224).
        sprite(*g, 260, 180, 300, 184, 0, rgbaq(255, 0, 255, 0x80));
        CHECK(px(*g, 230, 181) == 0 && px(*g, 250, 181) == 0, "widescreen: 2D off the screen stays off it");
    }

    // A line of text with the HUD at the edges (tbg2's NEXT readout, torn in two at 21:9: "183.1" at the left edge,
    // "5m" by the speedometer): glyphs (textured, 4 wide, 6 high) side by side from x 72 to 92, the first in the left
    // third, the last in the middle third, are placed as one piece about the left edge as the first glyph is (72..92 ->
    // 54..69; the last alone would go about the middle, 98..101). A glyph far from the line's end is placed by itself.
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        g->options.widescreen = 4.0f / 3.0f;
        g->options.flat_paths = true;
        g->options.hud = 1;
        g->write_register(0x50, uint64_t(0x2000) << 32 | uint64_t(1) << 48 | uint64_t(PSMCT32) << 56);
        g->write_register(0x51, 0);
        g->write_register(0x52, 4 | uint64_t(4) << 32);
        g->write_register(0x53, 0);
        std::vector<U128> img;
        U128 itag{};
        itag.d[0] = 4 | uint64_t(1) << 15 | uint64_t(2) << 58;
        img.push_back(itag);
        for (int i = 0; i < 4; ++i) {
            U128 d{};
            for (int k = 0; k < 4; ++k) d.w[k] = 0x80FFFFFFu;
            img.push_back(d);
        }
        g->gif_path(3, img);
        g->write_register(0x06, uint64_t(0x2000) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(2) << 26 |
                                    uint64_t(2) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        // A street first (widened 3D across the screen through PATH1): what follows is the driving HUD.
        std::vector<U128> q;
        U128 tag{};
        tag.d[0] = 5 | uint64_t(1) << 15 | uint64_t(0) << 58 | uint64_t(1) << 60;
        tag.d[1] = 0xE;
        q.push_back(tag);
        auto ad = [&](uint32_t reg, uint64_t v) { U128 x{}; x.d[0] = v; x.d[1] = reg; q.push_back(x); };
        ad(0x00, 3);
        ad(0x01, rgbaq(0, 0, 255, 0x80));
        ad(0x05, xyz(0, 230, 0));
        ad(0x05, xyz(256, 230, 0));
        ad(0x05, xyz(0, 238, 0));
        g->gif_path(1, q);
        for (int x = 72; x < 92; x += 4) sprite(*g, x, 100, x + 4, 106, 0, rgbaq(0, 0, 0, 0x80), 6 | 1 << 4 | 1 << 8);
        CHECK(px(*g, 55, 103) == 0x80FFFFFF && px(*g, 68, 103) == 0x80FFFFFF, "widescreen: a line of text placed as one piece");
        CHECK(px(*g, 99, 103) == 0 && px(*g, 71, 103) == 0, "widescreen: no glyph of the line left about the middle");
        sprite(*g, 200, 100, 204, 106, 0, rgbaq(0, 0, 0, 0x80), 6 | 1 << 4 | 1 << 8);  // far on: about the right edge
        CHECK(px(*g, 215, 103) == 0x80FFFFFF && px(*g, 203, 103) == 0, "widescreen: a glyph away from the line placed by itself");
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

    // Local->local with TRXPOS.DIR, as the GS manual lists it: 01 lower left to upper right (rows bottom to top), 10
    // upper right to lower left (columns right to left). Moving an area down (or right) by one within itself only
    // comes out whole in that order; the other order smears its first row (column) over the rest.
    {
        auto g = std::make_unique<Gs>();
        LocalMemory& m = g->local_memory();
        const uint32_t bp = 0x1000;
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 4; ++x) m.write(PSMCT32, bp, 1, x, y, 0x10u * y + x);
        auto move = [&](uint32_t sx, uint32_t sy, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h, uint32_t dir) {
            g->write_register(0x50, uint64_t(bp) | uint64_t(1) << 16 | uint64_t(PSMCT32) << 24 | uint64_t(bp) << 32 |
                                        uint64_t(1) << 48 | uint64_t(PSMCT32) << 56);
            g->write_register(0x51, uint64_t(sx) | uint64_t(sy) << 16 | uint64_t(dx) << 32 | uint64_t(dy) << 48 |
                                        uint64_t(dir) << 59);
            g->write_register(0x52, w | uint64_t(h) << 32);
            g->write_register(0x53, 2);
        };
        move(0, 0, 0, 1, 4, 3, 1);  // rows 0-2 down to 1-3, bottom row first
        bool down = true;
        for (uint32_t y = 1; y < 4; ++y)
            for (uint32_t x = 0; x < 4; ++x) down = down && m.read(PSMCT32, bp, 1, x, y) == 0x10u * (y - 1) + x;
        CHECK(down, "local->local DIR 01 (bottom to top): row 3 %08x, want %08x", m.read(PSMCT32, bp, 1, 0, 3), 0x20u);
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 4; ++x) m.write(PSMCT32, bp, 1, x, y, 0x10u * y + x);
        move(0, 0, 1, 0, 3, 4, 2);  // columns 0-2 right to 1-3, rightmost column first
        bool right = true;
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 1; x < 4; ++x) right = right && m.read(PSMCT32, bp, 1, x, y) == 0x10u * y + x - 1;
        CHECK(right, "local->local DIR 10 (right to left): column 3 %08x, want %08x", m.read(PSMCT32, bp, 1, 3, 0), 2u);
    }

    // TEX1.MMIN: LINEAR_MIPMAP_NEAREST (4) filters texels bilinearly, NEAREST_MIPMAP_LINEAR (3) takes the nearest
    // (the mipmap half of the name is about levels). LCM 1, K +1: minification, so MMIN decides. A 2x2 texture whose
    // left texels are 0 and right ones R 254, sampled on the boundary between them (U 1.0).
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        LocalMemory& m = g->local_memory();
        for (uint32_t y = 0; y < 2; ++y) {
            m.write(PSMCT32, 0x2400, 1, 0, y, 0x80000000u);
            m.write(PSMCT32, 0x2400, 1, 1, y, 0x800000FEu);
        }
        // TEX0_1: TBP 0x2400, TBW 1, CT32, 2x2, TCC, decal. CLAMP_1: CLAMP both ways.
        g->write_register(0x06, uint64_t(0x2400) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(1) << 26 |
                                    uint64_t(1) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        g->write_register(0x08, 1 | 1 << 2);
        auto draw = [&](uint32_t mmin, int x) {
            g->write_register(0x14, 1 | uint64_t(mmin) << 6 | uint64_t(16) << 32);  // LCM, MMAG nearest, MMIN, K 1.0
            g->write_register(0x00, 6 | 1 << 4 | 1 << 8);                          // sprite, TME, FST
            g->write_register(0x03, 16 | uint64_t(8) << 16);                       // U 1.0, V 0.5
            g->write_register(0x05, xyz(x, 80, 0));
            g->write_register(0x05, xyz(x + 1, 81, 0));
        };
        draw(4, 80);
        draw(3, 82);
        draw(1, 84);
        CHECK(px(*g, 80, 80) == 0x8000007Fu, "MMIN 4 (LINEAR_MIPMAP_NEAREST) is bilinear: %08x", px(*g, 80, 80));
        CHECK(px(*g, 82, 80) == 0x800000FEu, "MMIN 3 (NEAREST_MIPMAP_LINEAR) is nearest: %08x", px(*g, 82, 80));
        CHECK(px(*g, 84, 80) == 0x8000007Fu, "MMIN 1 (LINEAR) is bilinear: %08x", px(*g, 84, 80));
        CHECK(mmin_linear(5ull << 6) && !mmin_linear(2ull << 6) && !mmin_linear(0), "mmin_linear: 5 linear, 2 and 0 not");
    }

    // A texture coordinate out of int's range (STQ with Q 0: S/Q is huge) is held, not converted with undefined
    // behaviour: the pixel is drawn from a clamped texel.
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        LocalMemory& m = g->local_memory();
        m.write(PSMCT32, 0x2400, 1, 0, 0, 0x80010203u);
        m.write(PSMCT32, 0x2400, 1, 1, 0, 0x80010203u);
        g->write_register(0x06, uint64_t(0x2400) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(1) << 34 |
                                    uint64_t(1) << 35);  // 1x1, TCC, decal
        g->write_register(0x08, 1 | 1 << 2);  // CLAMP
        g->write_register(0x14, 0);
        g->write_register(0x00, 6 | 1 << 4);  // sprite, TME, STQ
        g->write_register(0x02, uint64_t(0x7F000000));  // S 1.7e38, T 0
        g->write_register(0x01, uint64_t(0x80) << 24);  // RGBA, Q 0
        g->write_register(0x05, xyz(90, 90, 0));
        g->write_register(0x05, xyz(91, 91, 0));
        CHECK(px(*g, 90, 90) == 0x80010203u, "Q 0: the texel clamped %08x", px(*g, 90, 90));
    }

    // CLD 4: the CLUT is loaded only when CBP differs from CBP0 (and CBP0 set); CLD 0 never loads.
    {
        auto g = std::make_unique<Gs>();
        LocalMemory& m = g->local_memory();
        // T4 CLUTs (CT32, CSM1 8x2) at blocks 0x2100 and 0x2140: entry 0 is 0x80000011 and 0x80000022.
        m.write(PSMCT32, 0x2100, 1, 0, 0, 0x80000011u);
        m.write(PSMCT32, 0x2140, 1, 0, 0, 0x80000022u);
        m.write(PSMT4, 0x2200, 2, 0, 0, 0);
        auto tex0 = [](uint32_t cbp, uint32_t cld) {
            return uint64_t(0x2200) | uint64_t(2) << 14 | uint64_t(PSMT4) << 20 | uint64_t(1) << 34 | uint64_t(1) << 35 |
                   uint64_t(cbp) << 37 | uint64_t(PSMCT32) << 51 | uint64_t(cld) << 61;
        };
        setup(*g);
        auto draw = [&](int x) {
            g->write_register(0x00, 6 | 1 << 4 | 1 << 8);
            g->write_register(0x03, 0);
            g->write_register(0x05, xyz(x, 100, 0));
            g->write_register(0x03, 16 | uint64_t(16) << 16);
            g->write_register(0x05, xyz(x + 1, 101, 0));
        };
        g->write_register(0x06, tex0(0x2100, 4));  // CBP0 0 -> 0x2100: loaded
        draw(100);
        m.write(PSMCT32, 0x2100, 1, 0, 0, 0x80000033u);
        g->write_register(0x06, tex0(0x2100, 4));  // the same CBP: not loaded again
        draw(102);
        g->write_register(0x06, tex0(0x2140, 0));  // CLD 0: not loaded
        draw(104);
        g->write_register(0x06, tex0(0x2140, 4));  // a new CBP: loaded
        draw(106);
        CHECK(px(*g, 100, 100) == 0x80000011u, "CLD 4 loads a new CBP: %08x", px(*g, 100, 100));
        CHECK(px(*g, 102, 100) == 0x80000011u, "CLD 4 keeps the CLUT for the same CBP: %08x", px(*g, 102, 100));
        CHECK(px(*g, 104, 100) == 0x80000011u, "CLD 0 keeps the CLUT: %08x", px(*g, 104, 100));
        CHECK(px(*g, 106, 100) == 0x80000022u, "CLD 4 loads another CBP: %08x", px(*g, 106, 100));
    }

    // Fog: (F * C + (255 - F) * FOGCOL) >> 8, F from XYZF2.
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        g->write_register(0x3D, 200);                     // FOGCOL: R 200
        g->write_register(0x00, 6 | 1 << 5);               // sprite, FGE
        g->write_register(0x01, rgbaq(100, 0, 0, 0x80));
        g->write_register(0x04, xyz(110, 110, 0) | uint64_t(0x40) << 56);
        g->write_register(0x04, xyz(111, 111, 0) | uint64_t(0x40) << 56);
        const uint32_t want = (0x40 * 100 + (255 - 0x40) * 200) >> 8;
        CHECK(px(*g, 110, 110) == (0x80000000u | want), "fog %08x, want R %u", px(*g, 110, 110), want);
    }

    // The display switched off (PMODE EN1 = EN2 = 0): nothing before anything was shown; afterwards black at the last
    // picture's size, not the last picture held.
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        sprite(*g, 0, 0, 8, 8, 0, rgbaq(200, 100, 50, 0x80));
        int shown = 0;
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> pic;
        g->on_present = [&](const Gs::Frame& f) {
            ++shown;
            w = f.width, h = f.height;
            pic.assign(f.rgba, f.rgba + size_t(f.width) * f.height * 4);
        };
        g->vsync();
        CHECK(shown == 0, "display off from the start: %d pictures", shown);
        g->write_privileged(0x12000000, 1 | 1 << 5 | 0xFF << 8);             // PMODE: circuit 1, ALP 0xFF
        g->write_privileged(0x12000070, uint64_t(4) << 9);                   // DISPFB1: FBW 4
        g->write_privileged(0x12000080, uint64_t(63) << 32 | uint64_t(31) << 44);  // DISPLAY1: 64x32
        g->vsync();
        CHECK(shown == 1 && w == 64 && h == 32 && pic.size() >= 4 && pic[0] == 200 && pic[1] == 100 && pic[2] == 50,
              "display on: %d pictures, %ux%u", shown, w, h);
        g->write_privileged(0x12000000, 0);
        g->vsync();
        bool black = pic.size() == 64 * 32 * 4;
        for (size_t i = 0; black && i < pic.size(); i += 4) black = !pic[i] && !pic[i + 1] && !pic[i + 2] && pic[i + 3] == 255;
        CHECK(shown == 2 && w == 64 && h == 32 && black, "display off: %d pictures, %ux%u, black %d", shown, w, h, int(black));
    }

    // What a game shouldn't write goes by, as on the console (each stopped the game): a register that isn't there, a PRIM
    // type that isn't, a texture larger than there is.
    {
        auto g = std::make_unique<Gs>();
        setup(*g);
        g->write_register(0x7F, 5);
        g->write_register(0x0F, 5);
        g->write_register(0x30, 5);
        g->write_privileged(0x120000F0, 5);
        CHECK(g->read_privileged(0x120000F0) == 0, "a privileged address without a register reads as 0");
        sprite(*g, 10, 10, 20, 20, 0, rgbaq(255, 0, 0, 0x80), 7);
        CHECK(px(*g, 12, 12) == 0, "PRIM type 7 draws nothing");
        g->local_memory().write(PSMCT32, 0x2000, 16, 3, 2, 0x80112233u);
        g->write_register(0x06, uint64_t(0x2000) | uint64_t(16) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(15) << 26 | uint64_t(12) << 30 |
                                    uint64_t(1) << 34 | uint64_t(1) << 35);
        g->write_register(0x14, 0);
        g->write_register(0x00, 6 | 1 << 4 | 1 << 8);
        g->write_register(0x03, 0);
        g->write_register(0x05, xyz(0, 0, 0));
        g->write_register(0x03, uint64_t(8 * 16) | uint64_t(8 * 16) << 16);
        g->write_register(0x05, xyz(8, 8, 0));
        CHECK(px(*g, 3, 2) == 0x80112233u, "a texture of 2^15 x 2^12: %08x", px(*g, 3, 2));
    }

    if (failures) { std::printf("gs_draw_test: %d failures\n", failures); return 1; }
    std::printf("gs_draw_test: ok\n");
    return 0;
}
