// The Graphics Synthesizer: its registers, local memory, transfers, drawing and display (docs/gs.md).
//
// The machine (part I) routes the privileged registers (0x12000000..) here, hands GIF data from PATH1 (XGKICK),
// PATH2 (VIF1 DIRECT) and PATH3 (GIF DMA) to gif_path, calls vsync once a field, and wires on_interrupt to the
// INTC's GS line and on_present to host::Display::present.
//
// Drawing is done into local memory itself (gs_draw.cpp), exactly as the GS does it: render targets, textures,
// CLUTs and transfers all share the one 4 MiB, so render-to-texture, feedback effects and readbacks are exact by
// construction. The picture the display circuits read is composed at vsync and presented through host/ (Vulkan:
// scaling, SMAA/FSR/CRT). That is the reference path; with a GsRenderer (gs_vk.hpp) set, primitives and the
// display go to the GPU instead (docs/gs.md, "Vulkan renderer").
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "gif.hpp"
#include "gs_mem.hpp"

namespace tokyobus {

class GsRenderer;

// Where drawing happens (docs/gs.md, "Vulkan renderer"): on the GPU through a GsRenderer (gs_vk.hpp), or in
// software into local memory (the reference, tests and debugging).
enum class RendererBackend : uint8_t { vulkan, software };

// What the renderer takes from the settings (settings.hpp, part A, maps onto these; see docs/gs.md).
struct RendererOptions {
    // Widescreen: the picture is shown this many times wider than 4:3 (1: 4:3). A game whose 3D projection is
    // widened (a per-game patch of its own camera code, or a VU-side hook) sets this; its 2D is then narrowed by
    // 1/widescreen (placed as `hud` says) so the HUD keeps its shape. 2D: every sprite, and with flat_paths every
    // primitive that comes through PATH2/PATH3 (a game whose 3D all goes through VU1, PATH1); sprite_classifier
    // has the last word.
    float widescreen = 1.0f;
    bool flat_paths = false;
    // (Whether a PATH1 packet is 2D too, a game that draws its HUD with VU1, comes with the packet: gif_path's
    // path1_2d, taken when VU1 kicked it.)
    // Per-game hook: whether a 2D primitive should keep its shape under widescreen (default: all of them).
    // Arguments: the primitive's leftmost and rightmost window X (12.4), and the frame buffer pointer it draws into.
    std::function<bool(int32_t x0, int32_t x1, uint32_t fbp)> sprite_classifier;
    // Where the kept 2D goes on the wider picture (settings.hpp's HUD): 0 the middle 4:3 (as on a 4:3 TV); 1 the
    // edges (a sprite in the left or right third keeps its distance from that edge, one in the middle third stays
    // about the middle); 2 stretched (as the game draws it: nothing narrowed). hud_inset_x/y: the sprites in the
    // left/right thirds and the top/bottom halves moved in by these fractions of the picture's width and height.
    unsigned hud = 0;
    float hud_inset_x = 0.0f, hud_inset_y = 0.0f;
    bool dither = true;           // DTHE honoured (16-bit frame buffers)
    bool bilinear = true;         // MMAG/MMIN linear honoured; false: always nearest
    // The Vulkan path's (gs_vk.hpp). `backend` vulkan draws through Gs::renderer when one is set.
    RendererBackend backend = RendererBackend::vulkan;
    unsigned resolution = 1;      // render targets' scale, 1-4; 0: the window's height over the picture's
    unsigned anisotropy = 1;      // anisotropic filtering of 3D textures: 1 (off), 2, 4, 8, 16
};

// Whether TEX1.MMIN (bits 6-8) filters texels bilinearly within a level: LINEAR (1), LINEAR_MIPMAP_NEAREST (4) and
// LINEAR_MIPMAP_LINEAR (5). NEAREST (0), NEAREST_MIPMAP_NEAREST (2) and NEAREST_MIPMAP_LINEAR (3) take the nearest
// texel; the mipmap half of the name is about blending levels, which the renderers don't do (the base level only).
constexpr bool mmin_linear(uint64_t tex1) {
    const auto mmin = static_cast<uint32_t>((tex1 >> 6) & 7);
    return mmin == 1 || mmin == 4 || mmin == 5;
}

// A 2D primitive's place on a picture widened by o.widescreen (docs/gs.md, "Widescreen"): from its bounding box
// (window coordinates, 12.4) and the scissor's edges (12.4), how each of its vertices moves: x to
// anchor + (x - anchor) / widescreen + shift, y to y + dy. One placement for the whole primitive keeps it in one piece.
struct HudPlace {
    float anchor = 0, scale = 1, shift = 0, dy = 0;
    int32_t x(int32_t v) const { return static_cast<int32_t>(anchor + (float(v) - anchor) * scale + shift); }
    int32_t y(int32_t v) const { return static_cast<int32_t>(float(v) + dy); }
};
inline HudPlace hud_place(const RendererOptions& o, float left, float right, float top, float bottom, int32_t x0, int32_t x1,
                          int32_t y0, int32_t y1) {
    HudPlace p;
    const float ws = o.widescreen, w = right - left, mid = (left + right) * 0.5f;
    const float c = (float(x0) + float(x1)) * 0.5f;
    p.anchor = mid;
    p.scale = 1.0f / ws;
    if (std::abs(c - mid) > w / 6.0f) {  // in the left or right third
        const bool to_left = c < mid;
        if (o.hud == 1) p.anchor = to_left ? left : right;
        // The inset: a fraction of the wide picture's width, which is ws times the GS's.
        p.shift = (to_left ? 1.0f : -1.0f) * o.hud_inset_x * w / ws;
    }
    if (o.hud_inset_y > 0.0f) {
        const float h = bottom - top, cy = (float(y0) + float(y1)) * 0.5f;
        p.dy = (cy < (top + bottom) * 0.5f ? 1.0f : -1.0f) * o.hud_inset_y * h;
    }
    return p;
}

class Gs final : public GifSink {
public:
    Gs();
    ~Gs() override;
    Gs(const Gs&) = delete;
    Gs& operator=(const Gs&) = delete;

    // Privileged registers: `addr` the EE physical address (0x12000000-0x12001FFF) or its offset.
    void write_privileged(uint32_t addr, uint64_t value);
    uint64_t read_privileged(uint32_t addr);

    // GIF data on path 1, 2 or 3. Returns the qwords used: all, except PATH1, which stops after its EOP packet.
    // `path1_2d` (PATH1, with options.flat_paths): the packet is the game's 2D, as the VU program that kicked it
    // knew at the XGKICK (widescreen.hpp's vu1_flat). It was asked when the GS drew the packet, on the GS's thread,
    // by which time VU1 (on its own thread) could have loaded the next matrix: the HUD widened or the street narrowed.
    size_t gif_path(int path, std::span<const U128> qwords, bool path1_2d = false);
    // A general register write (0x00-0x63), as A+D would.
    void write_register(uint32_t reg, uint64_t value);

    // Once a field: compose the display circuits' picture, hand it to on_present, set CSR.VSINT (interrupt).
    void vsync();
    // vsync in its two parts, for a caller that draws on a thread of its own (main.cpp's GS thread): the blank as the
    // guest sees it (the field turns, CSR.VSINT and its interrupt), at once and from any thread, without the GS's
    // lock; then, in order with the packets, the picture composed and presented (under the lock).
    void vblank_signal();
    void vblank_picture();
    // CSR as read_privileged gives it, from any thread without the GS's lock: the GS's state as it is now.
    uint64_t csr() const {
        return (csr_.load(std::memory_order_acquire) & 0x1F) | (field_.load(std::memory_order_acquire) ? (1u << 13) : 0) | (1u << 14) |
               (uint64_t(0x551B) << 16);  // FIFO empty (bits 14-15 = 01), FIELD (13), revision 0x1B and id 0x55 (16-31)
    }
    void hsync();  // sets CSR.HSINT (interrupt unless masked)

    gs::LocalMemory& local_memory() { return *mem_; }
    const gs::LocalMemory& local_memory() const { return *mem_; }

    // Local->host transfer (TRXDIR 1): the data waiting for the EE to read through the GIF FIFO (BUSDIR 1).
    size_t readback_pending() const { return readback_.size() - readback_pos_; }
    size_t read_transfer(std::span<U128> out);

    // The composed picture, RGBA8, and how to show it (aspect: width over height on screen; lines: the console
    // picture's height). Valid during on_present.
    struct Frame {
        uint32_t width = 0, height = 0;
        const uint8_t* rgba = nullptr;
        float aspect = 4.0f / 3.0f;
        uint32_t lines = 0;
    };
    std::function<void(const Frame&)> on_present;
    std::function<void()> on_interrupt;  // CSR SIGNAL/FINISH/HSINT/VSINT/EDWINT raised and not masked by IMR
    // What raised the GS interrupt, counted for the end of a run (main.cpp): each flag's 0-to-1 change with its mask
    // clear (SIGNAL, FINISH, HSINT, VSINT, EDWINT), and IMR writes that unmasked a flag already set; flags that went
    // to 1 while masked (no interrupt); IMR writes, and those that unmasked something.
    struct IrqCounts {
        uint64_t raised[5] = {}, by_imr = 0, masked_sets = 0, imr_writes = 0, imr_unmasks = 0;
    };
    IrqCounts irq_counts() const;
    RendererOptions options;

    // Statistics since the last vsync (for the F1 overlay and tests).
    struct Stats {
        uint64_t prims = 0, pixels = 0, transfers = 0, tex_decodes = 0;
    } stats;

    // A vertex as kicked (window coordinates, 12.4, after XYOFFSET).
    struct Vertex {
        int32_t x = 0, y = 0;
        uint32_t z = 0;
        uint8_t r = 0, g = 0, b = 0, a = 0, f = 0;
        float s = 0, t = 0, q = 1;
        uint32_t u = 0, v = 0;  // 10.4
    };

    // A primitive as the GPU renderer receives it: the registers in effect and its vertices (gs_vk.cpp decodes).
    struct DrawCall {
        uint64_t prim = 0, attr = 0;  // PRIM, and the attributes in effect (PRIM or PRMODE)
        uint64_t scissor = 0, tex0 = 0, tex1 = 0, clamp = 0, alpha = 0, test = 0, fba = 0, frame = 0, zbuf = 0;
        uint64_t texa = 0, fogcol = 0, dimx = 0, dthe = 0, colclamp = 0, pabe = 0, scanmsk = 0;
        const uint16_t* clut = nullptr;  // the CLUT buffer (512 halfwords), and its generation
        uint64_t clut_gen = 0;
        Vertex v[3];
        unsigned count = 0;
    };
    // The display circuits' registers at vsync.
    struct DisplayRegs {
        uint64_t pmode = 0, smode2 = 0, dispfb[2] = {}, display[2] = {}, bgcolor = 0;
        float aspect = 4.0f / 3.0f;
    };
    // The GPU renderer (gs_vk.hpp) drawing instead of the software path when options.backend is vulkan.
    GsRenderer* renderer = nullptr;

    // Internal to gs_draw.cpp.
    struct DrawState;
    struct Texture;

private:
    // GifSink
    void gif_write(uint32_t reg, uint64_t value) override { write_register(reg, value); }
    void gif_image(std::span<const U128> qwords) override;
    void gif_packed_st(uint64_t st, uint32_t q) override;
    void gif_packed_rgba(uint64_t rgba) override;

    struct Context {
        uint64_t xyoffset = 0, scissor = 0, tex0 = 0, tex1 = 0, clamp = 0, miptbp1 = 0, miptbp2 = 0;
        uint64_t alpha = 0, test = 0, fba = 0, frame = 0, zbuf = 0;
    };
    void vertex_kick(uint64_t xyz, bool has_fog, bool draw);
    void draw_queued(const Vertex* v);
    // widescreen: a 2D primitive's vertices placed for the wider picture (hud_place), in place.
    // A strip's or fan's later triangles are placed as its first was (one piece, whatever thirds they reach into).
    // Under a scissor narrower than the frame, everything drawn in it is placed as one piece the size of the
    // scissor's box, on the frame's width: a panel stays in its frame. The scissor is placed with the primitive
    // (place_scissor_), so 2D the game draws off the screen or the panel stays out of view.
    void place_2d(Vertex* v, unsigned n, const Context& c, bool continues);
    // Where 2D with these vertices goes (place_, place_keep_, place_scissor_), and what it says about the frame.
    void decide_place(const Vertex* v, size_t n, const Context& c);
    // A 2D strip or fan under widescreen is held (pending_, pending_need_ vertices a primitive) until anything but its
    // vertices' data is written, then placed by all of its vertices and drawn (flush_pending).
    void flush_pending();
    void draw_now(const Vertex* v, unsigned need, bool placed_scissor);
    void raise(uint32_t csr_bit);
    void write_imr(uint64_t imr);
    void load_clut(uint64_t tex0);
    void host_to_local(const uint8_t* data, size_t bytes);
    void local_to_local();
    void local_to_host();
    void start_transfer();

    // gs_draw.cpp
    void setup_draw(DrawState& d) const;
    void draw_point(const DrawState& d, const Vertex& v);
    void draw_line(const DrawState& d, const Vertex& a, const Vertex& b);
    void draw_triangle(const DrawState& d, const Vertex& a, const Vertex& b, const Vertex& c);
    void draw_sprite(const DrawState& d, const Vertex& a, const Vertex& b);
    void fragment(const DrawState& d, int x, int y, uint32_t z, int r, int g, int b, int a, float u, float v,
                  int fog, float q);
    const Texture& texture(const DrawState& d);
    void compose(std::vector<uint8_t>& out, uint32_t& w, uint32_t& h, uint32_t& lines);

    std::unique_ptr<gs::LocalMemory> mem_;
    GifPath paths_[3];
    int path_ = 3;
    bool path1_2d_ = false;  // gif_path's, for the PATH1 packet being fed
    bool place_set_ = false, place_keep_ = false;  // place_2d's for the strip/fan being drawn
    std::vector<Vertex> pending_;
    unsigned pending_need_ = 3;
    HudPlace place_;  // the GIF path being fed (widescreen's flat_paths)
    bool on_gpu() const;  // drawn by `renderer`
    // place_2d's scissor, placed with the primitive; the drawing uses it (draw_scissor_ while the software renderer
    // draws one).
    uint64_t place_scissor_ = 0;
    const uint64_t* draw_scissor_ = nullptr;
    float screen_top_ = 0, screen_bottom_ = 0;  // the last full-width scissor's (12.4; equal: none seen yet)
    // `hud` edges applies to the driving HUD, not to menus: 2D counts as HUD once widened 3D (drawn through PATH1,
    // not 2D) has reached across nine tenths of the screen's width since the last 2D covering the whole screen (a
    // frame's backdrop or clear, a pause's dimming): a street, not a menu's small 3D (tbg1's title sign, its card
    // and globe, its instructor). Title screens and menus, and a pause menu over a dimmed street, stay in the middle
    // (docs/gs.md, "Widescreen"). The 3D's x extent so far (12.4), empty while x0 > x1.
    // A menu with a 3D floor or model in front of its own 2D backdrop (tbg2's bus select: a wall in two sprites, then a
    // street-wide checkered floor and the bus) is still a menu: 2D kept in shape and drawn before any 3D that together
    // covers the screen (backdrop_*, 12.4, empty while x0 > x1) makes the scene a menu's until the next full-screen 2D.
    bool hud_frame_ = false;
    bool menu_scene_ = false;
    int32_t backdrop_x0_ = 1, backdrop_x1_ = 0, backdrop_y0_ = 1, backdrop_y1_ = 0;
    int32_t world_x0_ = 1, world_x1_ = 0;
    // A line of text placed as one piece: a textured glyph-sized 2D primitive starting where the last one on its line
    // ended, from the same texture, takes that one's placement. Placed glyph by glyph, tbg2's NEXT readout at 21:9 with
    // the HUD at the edges was torn in two: "183.1" at the left edge, "5m" left by the speedometer in the middle. The
    // run's last glyph (12.4, unplaced) and texture; run_valid_ false: none.
    bool run_valid_ = false;
    uint32_t run_tbp_ = 0;
    int32_t run_x1_ = 0, run_y0_ = 0, run_y1_ = 0;

    // General registers.
    Context ctx_[2];
    uint64_t prim_ = 0, prmode_ = 0, prmodecont_ = 1, rgbaq_ = 0x3F80000000000000ull, st_ = 0, uv_ = 0, fog_ = 0;
    uint64_t tex2_[2] = {};
    uint64_t texa_ = 0, texclut_ = 0, fogcol_ = 0, dimx_ = 0, dthe_ = 0, colclamp_ = 1, pabe_ = 0, scanmsk_ = 0;
    uint64_t bitbltbuf_ = 0, trxpos_ = 0, trxreg_ = 0, trxdir_ = 3;
    uint32_t packed_q_ = 0x3F800000;

    // The vertex queue.
    Vertex queue_[3];
    unsigned queued_ = 0;
    bool fan_first_ = false;

    // CLUT buffer: 512 halfwords (CT32 entries: low halves 0-255, high halves 256-511).
    uint16_t clut_[512] = {};
    uint32_t cbp0_ = 0, cbp1_ = 0;
    uint64_t clut_gen_ = 1;

    // Host->local transfer in progress.
    bool xfer_active_ = false;
    bool xfer_started_ = false;  // a host->local transfer was started (TRXDIR 0) since the last other or RESET
    bool xfer_excess_said_ = false;
    bool unassigned_said_ = false, prim7_said_ = false, tex_size_said_ = false;  // (logged once each)
    uint32_t xfer_x_ = 0, xfer_y_ = 0;
    std::vector<uint8_t> xfer_carry_;
    std::vector<U128> readback_;
    size_t readback_pos_ = 0;

    // Privileged registers.
    uint64_t pmode_ = 0, smode1_ = 0, smode2_ = 0, srfsh_ = 0, synch1_ = 0, synch2_ = 0, syncv_ = 0;
    uint64_t dispfb_[2] = {}, display_[2] = {}, extbuf_ = 0, extdata_ = 0, extwrite_ = 0, bgcolor_ = 0;
    uint64_t busdir_ = 0, siglblid_ = 0;
    // (Atomic: the vertical blank sets VSINT and turns the field from the clock thread, without the GS's lock.) CSR's
    // flags in bits 0-4, IMR above them (from kImrShift): one word, so a bit set and an IMR change have one order and
    // the interrupt that unmasking a set bit owes is raised exactly once, by raise or by the IMR write.
    static constexpr unsigned kImrShift = 32;
    std::atomic<uint64_t> csr_{uint64_t{0xFF00} << kImrShift};
    std::atomic<bool> field_{false};
    std::atomic<uint64_t> irq_raised_[5]{}, irq_by_imr_{0}, irq_masked_sets_{0}, imr_writes_{0}, imr_unmasks_{0};  // irq_counts
    // The last picture's size: with both circuits switched off (PMODE EN1 = EN2 = 0) the display shows black at it.
    uint32_t shown_w_ = 0, shown_h_ = 0;

    // Texture cache (gs_draw.cpp).
    std::vector<std::unique_ptr<Texture>> textures_;
    std::vector<uint8_t> frame_rgba_;
};

// A GPU renderer (gs_vk.hpp). The GS keeps local memory for transfers and CLUTs; the renderer keeps what it drew
// and writes it back only when the GS is about to read or partly overwrite those pages.
class GsRenderer {
public:
    virtual ~GsRenderer() = default;
    virtual void draw(const Gs::DrawCall& call, const RendererOptions& options) = 0;
    // Local memory pages [first, first + count) (8 KiB, wrapping at 512) are about to be read or written by the
    // GS itself: anything newer on the GPU must be in local memory first.
    virtual void sync_local(uint32_t first_page, uint32_t count) = 0;
    // Compose the display circuits and present. False: the GS composes in software (on_present).
    virtual bool vsync(const Gs::DisplayRegs& regs, const RendererOptions& options) = 0;
    // The graphics device is lost: nothing is drawn with this renderer any more, and the GS goes on in software
    // until it is given another one (what it draws meanwhile is in local memory, where that one finds it).
    virtual bool lost() const { return false; }
};

}  // namespace tokyobus
