// The Vulkan GS renderer against the software one (the reference): the same scenes drawn both ways, local memory
// and the displayed picture compared. At 1x, each colour channel may differ by kTolerance (fixed-function blending
// rounds where the GS truncates) and at most kEdgePixels pixels per scene may differ more (rasterisation edges:
// lines, and triangle edges where float and fixed point disagree). At 2x the result written back to local memory
// (one sample per GS pixel) is held to the same bounds.
//
// Then the display switched off (black, at the picture's size), and texture packs: a texture dumped, and a
// replacement read and drawn in its place. And images refused for want of graphics memory. And the graphics device
// lost: what the game drew once and shows is kept, what it draws while there is no renderer isn't lost either.
//
// Exit 77 (skipped) where there's no Vulkan 1.3 device; QILIN_REQUIRE_GRAPHICS makes that a failure.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "gs.hpp"
#include "gs_vk.hpp"
#include "qilin/host/image.hpp"
#include "texture_packs.hpp"

using namespace tokyobus;
using namespace tokyobus::gs;

namespace {

constexpr int kTolerance = 2;
constexpr int kEdgePixels = 24;
int failures = 0;
#define CHECK(c, ...) do { if (!(c)) { ++failures; std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

bool vulkan_13_device() {
    if (volkInitialize() != VK_SUCCESS || volkGetInstanceVersion() < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    VkInstance inst;
    if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) return false;
    volkLoadInstance(inst);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, nullptr);
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(inst, &n, devs.data());
    bool ok = false;
    for (VkPhysicalDevice d : devs) {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        ok |= p.apiVersion >= VK_API_VERSION_1_3;
    }
    vkDestroyInstance(inst, nullptr);
    return ok;
}

uint64_t xyz(int x, int y, uint32_t z) { return uint64_t(x * 16) | uint64_t(y * 16) << 16 | uint64_t(z) << 32; }
uint64_t rgbaq(uint32_t r, uint32_t g, uint32_t b, uint32_t a, float q = 1.0f) {
    uint32_t qb;
    std::memcpy(&qb, &q, 4);
    return r | g << 8 | b << 16 | uint64_t(a) << 24 | uint64_t(qb) << 32;
}
uint64_t st(float s, float t) {
    uint32_t a, b;
    std::memcpy(&a, &s, 4);
    std::memcpy(&b, &t, 4);
    return a | uint64_t(b) << 32;
}

void frame(Gs& gs, uint32_t fbp, uint32_t psm, uint32_t fbmsk = 0) {
    gs.write_register(0x4C, uint64_t(fbp) | uint64_t(4) << 16 | uint64_t(psm) << 24 | uint64_t(fbmsk) << 32);
}

void setup(Gs& gs) {
    frame(gs, 0, PSMCT32);
    gs.write_register(0x4E, uint64_t(100) | uint64_t(0) << 24);  // ZBUF_1: ZBP 100, Z32
    gs.write_register(0x40, uint64_t(255) << 16 | uint64_t(255) << 48);
    gs.write_register(0x18, 0);
    gs.write_register(0x47, 0);
    gs.write_register(0x1A, 1);
    gs.write_register(0x46, 1);  // COLCLAMP
}

void sprite(Gs& gs, int x0, int y0, int x1, int y1, uint32_t z, uint64_t color, uint64_t prim = 6) {
    gs.write_register(0x00, prim);
    gs.write_register(0x01, color);
    gs.write_register(0x05, xyz(x0, y0, z));
    gs.write_register(0x05, xyz(x1, y1, z));
}

void upload_ct32(Gs& gs, uint32_t tbp, int w, int h, uint32_t seed) {
    gs.write_register(0x50, uint64_t(tbp) << 32 | uint64_t((w + 63) / 64) << 48 | uint64_t(PSMCT32) << 56);
    gs.write_register(0x51, 0);
    gs.write_register(0x52, uint64_t(w) | uint64_t(h) << 32);
    gs.write_register(0x53, 0);
    std::vector<U128> q;
    U128 tag{};
    size_t n = size_t(w) * h / 4;
    tag.d[0] = n | uint64_t(1) << 15 | uint64_t(2) << 58;
    q.push_back(tag);
    for (size_t i = 0; i < n; ++i) {
        U128 d{};
        for (int k = 0; k < 4; ++k) {
            uint32_t p = uint32_t(i * 4 + k) * 2654435761u + seed;
            d.w[k] = (p & 0x00FFFFFF) | ((p >> 24) & 0x7F) << 24;
        }
        q.push_back(d);
    }
    gs.gif_path(3, q);
}

// The scenes: gs_draw_test's, then the paths the GPU renderer splits on (fixed and shader blending, 16-bit
// targets, FBMSK, DATE, fog, bilinear, perspective STQ, render to texture, a local->host readback of drawn pixels).
void scenes(Gs& gs, std::vector<uint8_t>& readback) {
    setup(gs);
    sprite(gs, 10, 10, 20, 15, 0, rgbaq(255, 0, 0, 0x80));
    gs.write_register(0x47, uint64_t(1) << 16 | uint64_t(2) << 17);  // ZTE, GEQUAL
    sprite(gs, 30, 30, 40, 40, 1000, rgbaq(0, 255, 0, 0x80));
    sprite(gs, 30, 30, 40, 40, 500, rgbaq(0, 0, 255, 0x80));
    gs.write_register(0x47, 0);
    // Blending, C = As: the shader path.
    gs.write_register(0x42, uint64_t(0) | 1 << 2 | 0 << 4 | 1 << 6);
    sprite(gs, 10, 10, 12, 12, 0, rgbaq(0, 0, 255, 0x40), 6 | 1 << 6);
    // Overlapping blended sprites in one batch.
    for (int i = 0; i < 4; ++i) sprite(gs, 60 + i * 3, 150, 80 + i * 3, 170, 0, rgbaq(200, 40 * i, 90, 0x30), 6 | 1 << 6);
    // C = FIX: fixed-function blending (Cs-Cd)*FIX+Cd, and additive Cs*FIX+Cd, and Cd-Cs (reverse subtract).
    gs.write_register(0x42, uint64_t(0) | 1 << 2 | 2 << 4 | 1 << 6 | uint64_t(0x40) << 32);
    sprite(gs, 30, 30, 36, 36, 0, rgbaq(200, 100, 50, 0x80), 6 | 1 << 6);
    gs.write_register(0x42, uint64_t(0) | 2 << 2 | 2 << 4 | 1 << 6 | uint64_t(0x80) << 32);
    sprite(gs, 34, 34, 39, 39, 0, rgbaq(30, 30, 30, 0x80), 6 | 1 << 6);
    gs.write_register(0x42, uint64_t(1) | 0 << 2 | 2 << 4 | 2 << 6 | uint64_t(0x80) << 32);
    sprite(gs, 12, 10, 18, 14, 0, rgbaq(40, 0, 0, 0x80), 6 | 1 << 6);
    // A glow: Cs * As + Cd with As 0xFF (twice the colour), untextured: a fixed-point blend factor stops at 1, so the
    // GPU must take the shader path to match.
    gs.write_register(0x42, uint64_t(0) | 2 << 2 | 0 << 4 | 1 << 6);
    sprite(gs, 100, 30, 110, 40, 0, rgbaq(60, 30, 10, 0xFF), 6 | 1 << 6);
    // Alpha test: KEEP, FB_ONLY, ZB_ONLY (with Z), RGB_ONLY.
    gs.write_register(0x47, 1 | 6 << 1 | 0x50 << 4 | 0 << 12);
    sprite(gs, 50, 50, 52, 52, 0, rgbaq(9, 9, 9, 0x20));
    gs.write_register(0x47, 1 | 6 << 1 | 0x50 << 4 | 1 << 12);
    sprite(gs, 50, 50, 52, 52, 0, rgbaq(9, 9, 9, 0x20));
    gs.write_register(0x47, 1 | 6 << 1 | 0x50 << 4 | 2 << 12 | 1 << 16 | 1 << 17);
    sprite(gs, 54, 50, 58, 54, 777, rgbaq(9, 9, 9, 0x20));
    gs.write_register(0x47, 1 | 5 << 1 | 0x50 << 4 | 3 << 12);
    sprite(gs, 60, 50, 64, 54, 0, rgbaq(19, 29, 39, 0x20));
    gs.write_register(0x47, 0);
    // Triangles: flat, Gouraud.
    gs.write_register(0x00, 3);
    gs.write_register(0x01, rgbaq(1, 2, 3, 4));
    gs.write_register(0x05, xyz(100, 100, 0));
    gs.write_register(0x05, xyz(140, 100, 0));
    gs.write_register(0x05, xyz(100, 140, 0));
    gs.write_register(0x00, 3 | 1 << 3);
    gs.write_register(0x01, rgbaq(0, 0, 0, 0));
    gs.write_register(0x05, xyz(150, 150, 0));
    gs.write_register(0x01, rgbaq(200, 0, 0, 0));
    gs.write_register(0x05, xyz(250, 150, 0));
    gs.write_register(0x01, rgbaq(0, 0, 100, 0));
    gs.write_register(0x05, xyz(150, 250, 0));
    // A textured sprite (CT32 through IMAGE, decal), and the cache seeing an upload over it.
    upload_ct32(gs, 0x2000, 4, 4, 0);
    gs.write_register(0x06, uint64_t(0x2000) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(2) << 26 |
                                uint64_t(2) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
    gs.write_register(0x14, 0);
    gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
    gs.write_register(0x03, 0);
    gs.write_register(0x05, xyz(60, 60, 0));
    gs.write_register(0x03, 64 | uint64_t(64) << 16);
    gs.write_register(0x05, xyz(64, 64, 0));
    upload_ct32(gs, 0x2000, 4, 4, 77);
    gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
    gs.write_register(0x03, 0);
    gs.write_register(0x05, xyz(66, 60, 0));
    gs.write_register(0x03, 64 | uint64_t(64) << 16);
    gs.write_register(0x05, xyz(70, 64, 0));
    // T8 with a CSM1 CT32 CLUT.
    {
        LocalMemory& m = gs.local_memory();
        ++m.stamp;
        m.write(PSMCT32, 0x2100, 1, 1, 1, 0x80112233);
        m.write(PSMT8, 0x2200, 2, 0, 0, 9);
        gs.write_register(0x06, uint64_t(0x2200) | uint64_t(2) << 14 | uint64_t(PSMT8) << 20 | uint64_t(1) << 34 |
                                    uint64_t(1) << 35 | uint64_t(0x2100) << 37 | uint64_t(PSMCT32) << 51 |
                                    uint64_t(1) << 61);
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(70, 70, 0));
        gs.write_register(0x03, 16 | uint64_t(16) << 16);
        gs.write_register(0x05, xyz(71, 71, 0));
    }
    // A 64x64 texture, modulated, bilinear, on a perspective triangle (STQ), with fog.
    upload_ct32(gs, 0x2400, 64, 64, 5);
    gs.write_register(0x06, uint64_t(0x2400) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(6) << 26 |
                                uint64_t(6) << 30 | uint64_t(1) << 34 | uint64_t(0) << 35);
    gs.write_register(0x14, uint64_t(1) << 5 | uint64_t(1) << 6);  // MMAG, MMIN linear
    gs.write_register(0x08, 0);                                      // CLAMP: repeat
    gs.write_register(0x3D, 0x204060);                               // FOGCOL
    gs.write_register(0x00, 3 | 1 << 3 | 1 << 4 | 1 << 5);
    gs.write_register(0x02, st(0.0f, 0.0f));
    gs.write_register(0x01, rgbaq(128, 128, 128, 0x80, 1.0f));
    gs.write_register(0x04, xyz(160, 10, 0) | uint64_t(255) << 56);
    gs.write_register(0x02, st(1.0f, 0.0f));
    gs.write_register(0x01, rgbaq(128, 128, 128, 0x80, 0.5f));
    gs.write_register(0x04, xyz(250, 10, 0) | uint64_t(100) << 56);
    gs.write_register(0x02, st(0.0f, 0.5f));
    gs.write_register(0x01, rgbaq(128, 128, 128, 0x80, 0.5f));
    gs.write_register(0x04, xyz(160, 100, 0) | uint64_t(10) << 56);
    // FBMSK partial: low nibbles kept.
    frame(gs, 0, PSMCT32, 0x0F0F0F0F);
    sprite(gs, 80, 10, 90, 20, 0, rgbaq(0xFF, 0xFF, 0xFF, 0xFF));
    frame(gs, 0, PSMCT32, 0xFF000000);  // alpha kept: a write mask
    sprite(gs, 90, 10, 95, 20, 0, rgbaq(0x11, 0x22, 0x33, 0x44));
    frame(gs, 0, PSMCT32);
    // DATE: only where the destination alpha's top bit is set (the red sprite at 10-19 has 0x80).
    gs.write_register(0x47, uint64_t(1) << 14 | uint64_t(1) << 15);
    sprite(gs, 8, 8, 24, 18, 0, rgbaq(7, 77, 177, 0x10));
    gs.write_register(0x47, 0);
    // A 16-bit frame (FBP 0x40), with blending and dither, and a Z16 buffer.
    {
        frame(gs, 0x40, PSMCT16);
        gs.write_register(0x4E, uint64_t(0x60) | uint64_t(2) << 24);
        gs.write_register(0x45, 1);
        gs.write_register(0x44, 0x0123456701234567ull & 0x7777777777777777ull);
        sprite(gs, 0, 0, 64, 64, 0, rgbaq(100, 150, 200, 0x80));
        gs.write_register(0x42, uint64_t(0) | 1 << 2 | 0 << 4 | 1 << 6);
        sprite(gs, 10, 10, 40, 40, 0, rgbaq(250, 20, 20, 0x60), 6 | 1 << 6);
        gs.write_register(0x45, 0);
        frame(gs, 0, PSMCT32);
        gs.write_register(0x4E, uint64_t(100) | uint64_t(0) << 24);
    }
    // Render to texture: a picture drawn into FBP 0x50, then sampled (CT32, nearest) into the frame.
    {
        frame(gs, 0x50, PSMCT32);
        gs.write_register(0x42, uint64_t(0) | 1 << 2 | 0 << 4 | 1 << 6);
        sprite(gs, 0, 0, 32, 32, 0, rgbaq(10, 200, 30, 0x80));
        sprite(gs, 8, 8, 24, 24, 0, rgbaq(250, 250, 0, 0x80));
        frame(gs, 0, PSMCT32);
        gs.write_register(0x06, uint64_t(0x50 * 32) | uint64_t(4) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(5) << 26 |
                                    uint64_t(5) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        gs.write_register(0x14, 0);
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(200, 200, 0));
        gs.write_register(0x03, 32 * 16 | uint64_t(32 * 16) << 16);
        gs.write_register(0x05, xyz(232, 232, 0));
    }
    // Lines and points.
    gs.write_register(0x00, 1);
    gs.write_register(0x01, rgbaq(255, 255, 0, 0x80));
    gs.write_register(0x05, xyz(100, 200, 0));
    gs.write_register(0x05, xyz(140, 220, 0));
    gs.write_register(0x00, 0);
    gs.write_register(0x05, xyz(5, 250, 0));
    // An alpha test's FB_ONLY in one batch: the first sprite fails (its colour written), the second, over it, passes;
    // the second's colour must be what is left where they overlap (the failing pass drawn after the passing one put
    // the first's back on top).
    gs.write_register(0x47, 1 | 6 << 1 | 0x40 << 4 | 1 << 12);
    sprite(gs, 120, 60, 136, 76, 0, rgbaq(200, 10, 10, 0x20));
    sprite(gs, 128, 60, 144, 76, 0, rgbaq(10, 200, 10, 0x60));
    gs.write_register(0x47, 0);
    // A glow texture: decal with the texture's alpha (TCC), alpha 0xFF, blended Cs * As + Cd: twice the colour. A
    // fixed-point blend factor (dual-source) stops at 1, so the GPU must see the texture's alpha and use the shader.
    {
        LocalMemory& m = gs.local_memory();
        ++m.stamp;
        for (uint32_t y = 0; y < 4; ++y)
            for (uint32_t x = 0; x < 4; ++x) m.write(PSMCT32, 0x2600, 1, x, y, 0xFF0A1428u);
        gs.write_register(0x06, uint64_t(0x2600) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(2) << 26 |
                                    uint64_t(2) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        gs.write_register(0x14, 0);
        gs.write_register(0x42, uint64_t(0) | 2 << 2 | 0 << 4 | 1 << 6);
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 6 | 1 << 8);
        gs.write_register(0x01, rgbaq(128, 128, 128, 0x80));
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(100, 44, 0));
        gs.write_register(0x03, 64 | uint64_t(64) << 16);
        gs.write_register(0x05, xyz(110, 54, 0));
    }
    // Local->host of drawn pixels: written back from the GPU first.
    gs.write_register(0x50, uint64_t(0) | uint64_t(4) << 16 | uint64_t(PSMCT32) << 24);
    gs.write_register(0x51, uint64_t(8) | uint64_t(8) << 16);
    gs.write_register(0x52, 16 | uint64_t(8) << 32);
    gs.write_register(0x53, 1);
    std::vector<U128> rb(gs.readback_pending());
    gs.read_transfer(rb);
    readback.assign(reinterpret_cast<uint8_t*>(rb.data()), reinterpret_cast<uint8_t*>(rb.data()) + rb.size() * 16);
}

void display(Gs& gs) {
    gs.write_privileged(0x12000000, 1 | 1 << 5 | 0xFF << 8);
    gs.write_privileged(0x12000070, uint64_t(4) << 9);
    gs.write_privileged(0x12000080, uint64_t(255) << 32 | uint64_t(255) << 44);
}

// Pixels of a region differing (more than the tolerance on any channel). `bits16`: 5-bit channels.
int differing(const LocalMemory& a, const LocalMemory& b, uint32_t psm, uint32_t bp, uint32_t w, uint32_t h,
              const char* what) {
    int bad = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t p = a.read(psm, bp, 4, x, y), q = b.read(psm, bp, 4, x, y);
            bool off = false;
            if (psm == PSMCT16) {
                for (int s = 0; s < 15; s += 5) off |= std::abs(int((p >> s) & 31) - int((q >> s) & 31)) > 1;
                off |= (p >> 15) != (q >> 15);
            } else if (psm == PSMZ32 || psm == PSMZ16) {
                off = p != q;
            } else {
                for (int s = 0; s < 32; s += 8) off |= std::abs(int((p >> s) & 255) - int((q >> s) & 255)) > kTolerance;
            }
            if (off && ++bad <= 4) std::printf("  %s (%u,%u): software %08x, Vulkan %08x\n", what, x, y, p, q);
        }
    return bad;
}

// A picture of a texture that holds several (tbg1's menus are made of such tiles, triangle strips a little wider than
// their 32 texels): every pixel is that picture's, its first column and row too. A hair of the interpolation put the
// neighbour's there, a black and a blue line over the title.
void tiles(qilin::host::Gpu& gpu) {
    for (const unsigned resolution : {0u, 1u, 2u}) {  // (0: the software renderer)
        auto gs = std::make_unique<Gs>();
        std::unique_ptr<GsVk> vk;
        if (resolution) {
            gs->options.resolution = resolution;
            vk = std::make_unique<GsVk>(gpu, gs->local_memory(), std::filesystem::path{});
            gs->renderer = vk.get();
        } else {
            gs->options.backend = RendererBackend::software;
        }
        setup(*gs);
        // 512 x 512 texels, 16 x 16 pictures of 32: each of one colour, 0x40 + its number.
        // (Past the depth, which ends at page 228.)
        gs->write_register(0x4C, uint64_t(0x100) | uint64_t(8) << 16 | uint64_t(PSMCT32) << 24);
        gs->write_register(0x40, uint64_t(511) << 16 | uint64_t(511) << 48);
        for (int i = 0; i < 256; ++i)
            sprite(*gs, i % 16 * 32, i / 16 * 32, i % 16 * 32 + 32, i / 16 * 32 + 32, 0, rgbaq(uint32_t(i), uint32_t(255 - i), i & 1 ? 255 : 0, 0x80));
        setup(*gs);
        gs->write_register(0x06, uint64_t(0x100 * 32) | uint64_t(8) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(9) << 26 | uint64_t(9) << 30 |
                                     uint64_t(1) << 34 | uint64_t(1) << 35);
        gs->write_register(0x14, 0);
        struct Tile {
            int x, y, w, h, picture;
        };
        std::vector<Tile> drawn;
        for (int y = 0, n = 0; y < 220; y += 36)
            for (int x = 0; x < 220; x += 36, ++n) {
                const Tile t{x, y, 20 + n % 13, 20 + n % 11, 17 + n * 37 % 222};
                const float s0 = float(t.picture % 16) / 16.0f, t0 = float(t.picture / 16) / 16.0f;
                gs->write_register(0x00, 4 | 1 << 4);
                for (int c = 0; c < 4; ++c) {
                    const int vx = t.x * 16 + (c & 1 ? t.w * 16 + 1 : 0), vy = t.y * 16 + (c & 2 ? t.h * 16 + 1 : 0);
                    gs->write_register(0x01, rgbaq(128, 128, 128, 0x80));
                    gs->write_register(0x02, st(s0 + (c & 1 ? 1.0f / 16 : 0.0f), t0 + (c & 2 ? 1.0f / 16 : 0.0f)));
                    gs->write_register(0x05, uint64_t(vx) | uint64_t(vy) << 16);
                }
                drawn.push_back(t);
            }
        if (vk) vk->write_back_all();
        int wrong = 0;
        for (const Tile& t : drawn)
            for (int y = t.y; y < t.y + t.h; ++y)
                for (int x = t.x; x < t.x + t.w; ++x) {
                    const uint32_t p = gs->local_memory().read(PSMCT32, 0, 4, uint32_t(x), uint32_t(y));
                    wrong += (p & 0xFF) != uint32_t(t.picture);
                }
        CHECK(wrong == 0, "tiles at %ux: %d pixels show a neighbour's picture", resolution, wrong);
        gs->renderer = nullptr;
    }
}

// `pipelines`: the pipeline cache's file (empty: none); `loaded`: the bytes it gave back.
// `refuse_after`: that many images made, then the next two asked for refused (one again after the spares went), as a card
// without memory for them does: a target's makes the renderer go down to `left` times the resolution.
int run(qilin::host::Gpu& gpu, unsigned resolution, const std::filesystem::path& pipelines = {}, size_t* loaded = nullptr,
        int refuse_after = -1, unsigned left = 0) {
    auto soft = std::make_unique<Gs>();
    auto hard = std::make_unique<Gs>();
    soft->options.backend = RendererBackend::software;
    hard->options.resolution = resolution;
    GsVk vk(gpu, hard->local_memory(), pipelines);
    if (loaded) *loaded = vk.pipelines_loaded();
    hard->renderer = &vk;
    std::vector<uint8_t> rb_soft, rb_hard;
    scenes(*soft, rb_soft);
    if (refuse_after >= 0) qilin::host::Image::refuse_for_test(refuse_after, 2);
    scenes(*hard, rb_hard);
    if (refuse_after >= 0) {
        qilin::host::Image::refuse_for_test(-1, 0);
        CHECK(vk.scale() == left && vk.take_lowered() == (left == resolution ? 0 : left), "short of memory: drawn at %ux, not %ux", vk.scale(), left);
        resolution = left;
    }
    CHECK(rb_soft.size() == rb_hard.size() && !rb_soft.empty(), "readback sizes %zu / %zu", rb_soft.size(), rb_hard.size());
    int rb_bad = 0;
    for (size_t i = 0; i < std::min(rb_soft.size(), rb_hard.size()); ++i)
        rb_bad += std::abs(int(rb_soft[i]) - int(rb_hard[i])) > kTolerance;
    CHECK(rb_bad == 0, "%ux: local->host readback differs in %d bytes", resolution, rb_bad);

    // The display: software composition against the GPU's.
    std::vector<uint8_t> pic_soft;
    soft->on_present = [&](const Gs::Frame& f) { pic_soft.assign(f.rgba, f.rgba + size_t(f.width) * f.height * 4); };
    int presented = 0;
    vk.on_present = [&](const GsVk::Picture&) { ++presented; };
    display(*soft);
    display(*hard);
    soft->vsync();
    hard->vsync();
    uint32_t pw = 0, ph = 0;
    std::vector<uint8_t> pic = vk.read_picture(pw, ph);
    CHECK(presented == 1 && pw == 256 * resolution && ph == 256 * resolution, "%ux: picture %ux%u", resolution, pw, ph);
    if (pw == 256 * resolution && pic_soft.size() == 256 * 256 * 4) {
        int bad = 0;
        for (uint32_t y = 0; y < 256; ++y)
            for (uint32_t x = 0; x < 256; ++x) {
                const uint8_t* a = &pic_soft[(y * 256 + x) * 4];
                const uint8_t* b = &pic[(size_t(y) * resolution * pw + x * resolution) * 4];
                bool off = false;
                for (int c = 0; c < 3; ++c) off |= std::abs(int(a[c]) - int(b[c])) > kTolerance;
                bad += off;
            }
        CHECK(bad <= kEdgePixels, "%ux: the displayed picture differs in %d pixels", resolution, bad);
    }

    // Both circuits switched off: black at the picture's size, from either renderer (the last picture was left).
    {
        int soft_shown = 0;
        soft->on_present = [&](const Gs::Frame& f) {
            ++soft_shown;
            pic_soft.assign(f.rgba, f.rgba + size_t(f.width) * f.height * 4);
        };
        soft->write_privileged(0x12000000, 0);
        hard->write_privileged(0x12000000, 0);
        soft->vsync();
        hard->vsync();
        uint32_t bw = 0, bh = 0;
        const std::vector<uint8_t> black = vk.read_picture(bw, bh);
        bool dark = soft_shown == 1 && pic_soft.size() == 256 * 256 * 4 && !black.empty();
        for (size_t i = 0; dark && i < pic_soft.size(); i += 4) dark = !pic_soft[i] && !pic_soft[i + 1] && !pic_soft[i + 2];
        for (size_t i = 0; dark && i < black.size(); i += 4) dark = !black[i] && !black[i + 1] && !black[i + 2];
        CHECK(presented == 2 && bw == 256 * resolution && bh == 256 * resolution && dark,
              "%ux: display off: presented %d, %ux%u, software %d, black %d", resolution, presented, bw, bh, soft_shown,
              int(dark));
    }

    vk.write_back_all();
    const LocalMemory &a = soft->local_memory(), &b = hard->local_memory();
    struct Region { uint32_t psm, bp, w, h; const char* what; } regions[] = {
        {PSMCT32, 0, 256, 256, "frame CT32"},
        {PSMZ32, 100 * 32, 64, 64, "Z32"},
        {PSMCT16, 0x40 * 32, 64, 64, "frame CT16"},
        {PSMCT32, 0x50 * 32, 32, 32, "render target"},
    };
    for (const Region& r : regions) {
        int bad = differing(a, b, r.psm, r.bp, r.w, r.h, r.what);
        int drawn = 0;  // so that a comparison of two empty regions can't pass
        for (uint32_t y = 0; y < r.h; ++y)
            for (uint32_t x = 0; x < r.w; ++x) drawn += a.read(r.psm, r.bp, 4, x, y) != 0;
        std::printf("  %ux %s: %d pixels drawn, %d differ\n", resolution, r.what, drawn, bad);
        CHECK(bad <= kEdgePixels && drawn > 0, "%ux: %s differs in %d pixels", resolution, r.what, bad);
    }
    std::printf("gs_vk_test %ux: batches %llu, draws %llu (shader blending %llu), copies %llu, target uploads %llu, "
                "write-backs %llu (%llu us), textures %llu, pipelines %llu (%llu us)\n", resolution,
                (unsigned long long)vk.stats.batches, (unsigned long long)vk.stats.draws,
                (unsigned long long)vk.stats.accurate_draws, (unsigned long long)vk.stats.copies,
                (unsigned long long)vk.stats.target_uploads, (unsigned long long)vk.stats.writebacks,
                (unsigned long long)vk.stats.writeback_us, (unsigned long long)vk.stats.tex_uploads,
                (unsigned long long)vk.stats.pipelines, (unsigned long long)vk.stats.pipeline_us);
    hard->renderer = nullptr;
    return 0;
}

// Texture packs: a texture drawn is saved to the dump folder under its name; a PNG put under that name in the load
// folder is drawn instead of it once read.
void packs(qilin::host::Gpu& gpu) {
    namespace fs = std::filesystem;
    const fs::path dir = (fs::temp_directory_path() / "tokyobus_gs_vk_test_packs").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "load", ec);
    auto draw = [](Gs& gs) {
        gs.write_register(0x06, uint64_t(0x2000) | uint64_t(1) << 14 | uint64_t(PSMCT32) << 20 | uint64_t(2) << 26 |
                                    uint64_t(2) << 30 | uint64_t(1) << 34 | uint64_t(1) << 35);
        gs.write_register(0x14, 0);
        gs.write_register(0x00, 6 | 1 << 4 | 1 << 8);
        gs.write_register(0x03, 0);
        gs.write_register(0x05, xyz(0, 0, 0));
        gs.write_register(0x03, 64 | uint64_t(64) << 16);
        gs.write_register(0x05, xyz(16, 16, 0));
    };
    std::string name;
    {
        TexturePacks tp;
        tp.configure({}, dir / "dump");
        auto g = std::make_unique<Gs>();
        GsVk vk(gpu, g->local_memory(), fs::path{});
        vk.set_texture_packs(&tp);
        g->renderer = &vk;
        setup(*g);
        display(*g);
        g->vsync();  // (the folders taken up)
        upload_ct32(*g, 0x2000, 4, 4, 3);
        draw(*g);
        g->vsync();
        g->renderer = nullptr;
    }  // (the dumps written before the packs go)
    for (const auto& e : fs::directory_iterator(dir / "dump", ec)) name = e.path().filename().string();
    CHECK(name.size() > 4 && name.starts_with("4x4_"), "texture packs: dumped \"%s\"", name.c_str());
    if (name.empty()) return;
    std::vector<uint32_t> green(16 * 16, 0xFF00FF00u);
    std::string error;
    CHECK(qilin::host::save_png(dir / "load" / name, 16, 16, green.data(), error), "texture packs: %s", error.c_str());
    {
        TexturePacks tp;
        tp.configure(dir / "load", {});
        auto g = std::make_unique<Gs>();
        GsVk vk(gpu, g->local_memory(), fs::path{});
        vk.set_texture_packs(&tp);
        g->renderer = &vk;
        setup(*g);
        display(*g);
        g->vsync();
        upload_ct32(*g, 0x2000, 4, 4, 3);
        for (int i = 0; i < 6000 && tp.replaced() == 0; ++i) {  // (read on the packs' own thread, of the lowest priority: a busy machine may take long)
            draw(*g);
            g->vsync();
            if (tp.replaced() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        draw(*g);
        g->vsync();
        uint32_t w = 0, h = 0;
        const std::vector<uint8_t> pic = vk.read_picture(w, h);
        const size_t at = (size_t(8 * vk.scale()) * w + 8 * vk.scale()) * 4;
        CHECK(tp.replaced() > 0 && pic.size() > at + 3 && pic[at] < 8 && pic[at + 1] > 247 && pic[at + 2] < 8,
              "texture packs: the replacement drawn (%u, pixel %d %d %d)", tp.replaced(),
              pic.size() > at + 3 ? pic[at] : -1, pic.size() > at + 3 ? pic[at + 1] : -1, pic.size() > at + 3 ? pic[at + 2] : -1);
        // The system short of memory: everything that can be made again given back, in the middle of a picture too, and the
        // same picture comes of it once the replacement has been read again.
        draw(*g);
        vk.release_unused();
        CHECK(tp.cached_bytes() == 0, "memory given back: %zu bytes of replacements kept", tp.cached_bytes());
        const uint64_t uploads = vk.stats.tex_uploads;
        const uint32_t before = tp.replaced();
        for (int i = 0; i < 6000 && tp.replaced() == before; ++i) {
            draw(*g);
            g->vsync();
            if (tp.replaced() == before) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        draw(*g);
        g->vsync();
        CHECK(vk.stats.tex_uploads > uploads, "memory given back: the texture made again");
        CHECK(vk.read_picture(w, h) == pic, "memory given back: the same picture");
        g->renderer = nullptr;
    }
    fs::remove_all(dir, ec);
}

}  // namespace

// The graphics device lost (qilin::host::lose_device_for_test stands in for the driver): a picture drawn once and shown
// for a second is in local memory, what is drawn after the loss is drawn in software, and the next renderer shows both.
void lost_device(qilin::host::Gpu& gpu) {
    auto soft = std::make_unique<Gs>();
    auto hard = std::make_unique<Gs>();
    soft->options.backend = RendererBackend::software;
    std::vector<uint8_t> shown;
    soft->on_present = [&](const Gs::Frame& f) { shown.assign(f.rgba, f.rgba + size_t(f.width) * f.height * 4); };
    auto vk = std::make_unique<GsVk>(gpu, hard->local_memory(), std::filesystem::path{});
    hard->renderer = vk.get();
    for (Gs* gs : {soft.get(), hard.get()}) {
        setup(*gs);
        for (int i = 0; i < 6; ++i) sprite(*gs, i * 40, 20, i * 40 + 30, 200, 0, rgbaq(40 * i, 200 - 30 * i, 90, 0x80));
        display(*gs);
        for (int k = 0; k < 70; ++k) gs->vsync();
    }
    CHECK(vk->stats.stills == 1, "a still picture is written to local memory once, not %llu times", (unsigned long long)vk->stats.stills);
    CHECK(vk->only_on_card().starts_with("depth") && vk->only_on_card().find("picture") == std::string::npos,
          "and only depth is on the card alone: %s", vk->only_on_card().c_str());
    qilin::host::lose_device_for_test(0);
    for (Gs* gs : {soft.get(), hard.get()}) {
        sprite(*gs, 100, 210, 180, 240, 0, rgbaq(250, 10, 200, 0x80));
        if (gs == hard.get()) vk->finish();
        CHECK(gs == soft.get() || vk->lost(), "the lost device is noted");
        sprite(*gs, 10, 210, 90, 240, 0, rgbaq(20, 250, 200, 0x80));
        gs->vsync();
    }
    qilin::host::lose_device_for_test(-1);
    CHECK(!vk->lost() || std::strlen(vk->lost_call()), "with the call that said so");
    hard->renderer = nullptr;
    vk = std::make_unique<GsVk>(gpu, hard->local_memory(), std::filesystem::path{});
    hard->renderer = vk.get();
    hard->vsync();
    uint32_t w = 0, h = 0;
    const std::vector<uint8_t> now = vk->read_picture(w, h);
    int bad = 0, second = 0;
    for (size_t i = 0; i < shown.size() && shown.size() == now.size(); i += 4) {
        bool off = false;
        for (int c = 0; c < 3; ++c) off |= std::abs(int(shown[i + c]) - int(now[i + c])) > kTolerance;
        const size_t x = i / 4 % 256, y = i / 4 / 256;
        if (y >= 210 && y < 240 && x >= 100 && x < 180) second += off;  // (the one on its way to the card, lost with it)
        else bad += off;
    }
    CHECK(shown.size() == now.size() && !now.empty() && bad == 0, "the next renderer shows the still picture and what was drawn meanwhile: %d pixels differ", bad);
    std::printf("gs_vk_test: after a lost device %d pixels differ, %d of the draw it was lost in\n", bad, second);
    hard->renderer = nullptr;
}

int main() {
    if (!vulkan_13_device()) {
        std::puts("gs_vk_test: no Vulkan 1.3 device here: skipped");
        return std::getenv("QILIN_REQUIRE_GRAPHICS") ? 1 : 77;
    }
    qilin::host::Gpu gpu = qilin::host::Gpu::create({}, false);
    std::printf("gs_vk_test: %s\n", gpu.name.c_str());
    run(gpu, 1);
    run(gpu, 2);
    // Graphics memory short: the first target's image refused (2x goes down to 1x, and the same pictures come of it), and
    // the second image's, the stage its colours are widened from (done without: the resolution stays).
    run(gpu, 2, {}, nullptr, 0, 1);
    run(gpu, 2, {}, nullptr, 1, 2);
    // The pipeline cache kept in a file: written when the renderer goes, given back to the next on the same device,
    // and the same pictures drawn from it.
    namespace fs = std::filesystem;
    const fs::path dir = (fs::temp_directory_path() / "tokyobus_gs_vk_test_pipelines").concat("-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    size_t first = 1, second = 0;
    run(gpu, 1, dir / "pipelines.bin", &first);
    CHECK(first == 0, "pipelines: %zu bytes given back on the first run", first);
    CHECK(fs::is_regular_file(dir / "pipelines.bin"), "pipelines: the file written when the renderer went");
    run(gpu, 1, dir / "pipelines.bin", &second);
    CHECK(second > 0, "pipelines: nothing given back from the file on the second run");
    std::printf("gs_vk_test: pipeline cache: %zu bytes given back\n", second);
    fs::remove_all(dir, ec);
    tiles(gpu);
    packs(gpu);
    lost_device(gpu);
    gpu.destroy();
    if (failures) { std::printf("gs_vk_test: %d failures\n", failures); return 1; }
    std::printf("gs_vk_test: ok\n");
    return 0;
}
