#include "gs.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>
#include <vector>

#include "qilin/rt/report.hpp"

namespace tokyobus {

using namespace gs;

namespace {

constexpr uint32_t bits(uint64_t v, unsigned lo, unsigned n) {
    return static_cast<uint32_t>((v >> lo) & ((uint64_t(1) << n) - 1));
}

// CSR flag bits (also the IMR mask bits, 8 higher).
// The 8 KiB pages a buffer's rows [0, rows) touch, from its first page (conservative: whole page rows, plus one
// for a base pointer that isn't page aligned).
uint32_t page_count(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t rows) {
    uint32_t ph = 32, ppr = bw ? bw : 1;
    switch (psm_bits(psm)) {
    case 16: ph = 64; break;
    case 8: if (psm == PSMT8) { ph = 64; ppr = std::max<uint32_t>(1, bw >> 1); } break;
    case 4: if (psm == PSMT4) { ph = 128; ppr = std::max<uint32_t>(1, bw >> 1); } break;
    default: break;
    }
    return std::min<uint32_t>(512, ((rows + ph - 1) / ph) * ppr + ((bp & 31) ? 1 : 0) + 1);
}

constexpr uint32_t kSignal = 1u << 0, kFinish = 1u << 1, kHsint = 1u << 2, kVsint = 1u << 3;

}  // namespace

// The constructor and destructor are in gs_draw.cpp, where Texture is complete.

void Gs::raise(uint32_t bit) {
    const uint64_t old = csr_.fetch_or(bit, std::memory_order_acq_rel);
    const bool was = (old & bit) != 0;
    const bool masked = ((old >> (kImrShift + 8)) & bit) != 0;
    if (was) return;
    if (masked) {
        irq_masked_sets_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    irq_raised_[std::countr_zero(bit) % 5].fetch_add(1, std::memory_order_relaxed);
    if (on_interrupt) on_interrupt();
}

// IMR: the GS's interrupt line is CSR's flags not masked, so unmasking a flag that is already set raises the interrupt
// then, as the console's GS does (a game that masks FINISH or VSINT across a section and unmasks it after gets the
// interrupt it held back; it was lost).
void Gs::write_imr(uint64_t v) {
    const uint64_t mask = (v & 0x7F00) << kImrShift;
    uint64_t old = csr_.load(std::memory_order_relaxed);
    while (!csr_.compare_exchange_weak(old, (old & ((uint64_t{1} << kImrShift) - 1)) | mask, std::memory_order_acq_rel,
                                       std::memory_order_relaxed)) {
    }
    const uint64_t was_masked = old >> (kImrShift + 8), now_masked = v >> 8;
    imr_writes_.fetch_add(1, std::memory_order_relaxed);
    if (was_masked & ~now_masked & 0x1F) imr_unmasks_.fetch_add(1, std::memory_order_relaxed);
    if (old & was_masked & ~now_masked & 0x1F) {
        irq_by_imr_.fetch_add(1, std::memory_order_relaxed);
        if (on_interrupt) on_interrupt();
    }
}

Gs::IrqCounts Gs::irq_counts() const {
    IrqCounts c;
    for (unsigned i = 0; i < 5; ++i) c.raised[i] = irq_raised_[i].load(std::memory_order_relaxed);
    c.by_imr = irq_by_imr_.load(std::memory_order_relaxed);
    c.masked_sets = irq_masked_sets_.load(std::memory_order_relaxed);
    c.imr_writes = imr_writes_.load(std::memory_order_relaxed);
    c.imr_unmasks = imr_unmasks_.load(std::memory_order_relaxed);
    return c;
}

// ---- Privileged registers -------------------------------------------------------------------------------------

void Gs::write_privileged(uint32_t addr, uint64_t v) {
    flush_pending();
    uint32_t off = addr & 0x1FF0;
    switch (off) {
    case 0x0000: pmode_ = v; return;
    case 0x0010: smode1_ = v; return;
    case 0x0020: smode2_ = v; return;
    case 0x0030: srfsh_ = v; return;
    case 0x0040: synch1_ = v; return;
    case 0x0050: synch2_ = v; return;
    case 0x0060: syncv_ = v; return;
    case 0x0070: dispfb_[0] = v; return;
    case 0x0080: display_[0] = v; return;
    case 0x0090: dispfb_[1] = v; return;
    case 0x00A0: display_[1] = v; return;
    case 0x00B0: extbuf_ = v; return;
    case 0x00C0: extdata_ = v; return;
    case 0x00D0: extwrite_ = v; return;
    case 0x00E0: bgcolor_ = v; return;
    case 0x1000:
        csr_.fetch_and(~(v & 0x1F), std::memory_order_acq_rel);  // writing 1 clears SIGNAL/FINISH/HSINT/VSINT/EDWINT
        if (v & (1u << 9)) {  // RESET
            for (auto& p : paths_) p.reset();
            queued_ = 0;
            xfer_active_ = xfer_started_ = false;
        }
        return;
    case 0x1010: write_imr(v); return;
    case 0x1040: busdir_ = v & 1; return;
    case 0x1080: siglblid_ = v; return;
    default:
        if (!std::exchange(unassigned_said_, true))
            qilin::rt::log("GS: a write of 0x%016llx to 0x%08x, where the GS has no register: ignored", static_cast<unsigned long long>(v), addr);
    }
}

uint64_t Gs::read_privileged(uint32_t addr) {
    uint32_t off = addr & 0x1FF0;
    switch (off) {
    case 0x1000: return csr();
    case 0x1010: return csr_.load(std::memory_order_relaxed) >> kImrShift;
    case 0x1040: return busdir_;
    case 0x1080: return siglblid_;
    // The rest are write-only on the hardware; reading them gives back the last value written, which no correct
    // program relies on but costs nothing.
    case 0x0000: return pmode_;
    case 0x0010: return smode1_;
    case 0x0020: return smode2_;
    case 0x0070: return dispfb_[0];
    case 0x0080: return display_[0];
    case 0x0090: return dispfb_[1];
    case 0x00A0: return display_[1];
    case 0x00E0: return bgcolor_;
    default:
        if (!std::exchange(unassigned_said_, true)) qilin::rt::log("GS: a read of 0x%08x, where the GS has no register: 0", addr);
        return 0;
    }
}

// ---- GIF ------------------------------------------------------------------------------------------------------

size_t Gs::gif_path(int path, std::span<const U128> q, bool path1_2d) {
    if (path < 1 || path > 3) qilin::rt::fatal("GS: GIF path %d", path);
    if (path != path_ || (path == 1 && path1_2d) != path1_2d_) flush_pending();
    path_ = path;
    path1_2d_ = path == 1 && path1_2d;
    return paths_[path - 1].feed(*this, q, path == 1);
}

void Gs::gif_image(std::span<const U128> q) {
    flush_pending();
    if (!xfer_active_) {
        // More data than TRXREG's area, in a later IMAGE tag (or call): ignored, as the excess within one is. It
        // stopped the game with "no transfer started", which wasn't so.
        if (!xfer_started_) qilin::rt::fatal("GS: IMAGE data with no host->local transfer started (TRXDIR)");
        if (!xfer_excess_said_) qilin::rt::log("GS: IMAGE data past the end of a transfer's area (TRXREG): ignored");
        xfer_excess_said_ = true;
        return;
    }
    host_to_local(reinterpret_cast<const uint8_t*>(q.data()), q.size() * 16);
}

// PACKED ST's Q is the next vertices' Q at once, whether or not an RGBA follows it (and RGBA keeps it): a packet
// may give RGBA first, then ST and XYZ per vertex (tbg2's attract captions: RGBA, ST, XYZ2, ST, XYZ2, Q 1.0 in each
// ST), or ST and XYZ alone after one RGBA (a textured strip of one colour). Holding Q back until the next RGBA left
// such vertices with the previous packet's Q (a 3D model's 1/w), the caption's texels sampled hundreds apart: noise.
void Gs::gif_packed_st(uint64_t st, uint32_t q) {
    st_ = st;
    packed_q_ = q;
    rgbaq_ = (rgbaq_ & 0xFFFFFFFFu) | uint64_t(q) << 32;
}

void Gs::gif_packed_rgba(uint64_t rgba) { rgbaq_ = (rgba & 0xFFFFFFFFu) | uint64_t(packed_q_) << 32; }

// ---- General registers ----------------------------------------------------------------------------------------

void Gs::write_register(uint32_t reg, uint64_t v) {
    // A held strip or fan is drawn before anything but its vertices' data changes.
    if (!pending_.empty() && reg != 0x01 && reg != 0x02 && reg != 0x03 && reg != 0x04 && reg != 0x05 && reg != 0x0A &&
        reg != 0x0C && reg != 0x0D)
        flush_pending();
    switch (reg) {
    case 0x00: prim_ = v & 0x7FF; queued_ = 0; fan_first_ = false; place_set_ = false; return;
    case 0x01: rgbaq_ = v; return;
    case 0x02: st_ = v; return;
    case 0x03: uv_ = v; return;
    case 0x04: vertex_kick(v, true, true); return;
    case 0x05: vertex_kick(v, false, true); return;
    case 0x06: case 0x07: {
        Context& c = ctx_[reg - 6];
        c.tex0 = v;
        // (The GS has no texture larger than 1024 a side: a size written above that is taken as that. It stopped the game.)
        for (const unsigned at : {26u, 30u})
            if (const uint64_t size = bits(v, at, 4); size > 10) {
                if (!std::exchange(tex_size_said_, true)) qilin::rt::log("GS: a texture of 2^%u texels a side: taken as 2^10", static_cast<unsigned>(size));
                c.tex0 = (c.tex0 & ~(uint64_t{15} << at)) | uint64_t{10} << at;
            }
        load_clut(v);
        return;
    }
    case 0x08: case 0x09: ctx_[reg - 8].clamp = v; return;
    case 0x0A: fog_ = v; return;
    case 0x0C: vertex_kick(v, true, false); return;
    case 0x0D: vertex_kick(v, false, false); return;
    case 0x14: case 0x15: ctx_[reg - 0x14].tex1 = v; return;
    case 0x16: case 0x17: {
        // TEX2: TEX0's PSM and CLUT fields only.
        Context& c = ctx_[reg - 0x16];
        constexpr uint64_t mask = (uint64_t(0x3F) << 20) | (~uint64_t(0) << 37);
        c.tex0 = (c.tex0 & ~mask) | (v & mask);
        tex2_[reg - 0x16] = v;
        load_clut(c.tex0);
        return;
    }
    case 0x18: case 0x19: ctx_[reg - 0x18].xyoffset = v; return;
    case 0x1A: prmodecont_ = v & 1; return;
    case 0x1B: prmode_ = v & 0x7F8; return;
    case 0x1C: texclut_ = v; return;
    case 0x22: scanmsk_ = v & 3; return;
    case 0x34: case 0x35: ctx_[reg - 0x34].miptbp1 = v; return;
    case 0x36: case 0x37: ctx_[reg - 0x36].miptbp2 = v; return;
    case 0x3B: texa_ = v; return;
    case 0x3D: fogcol_ = v; return;
    case 0x3F: return;  // TEXFLUSH: drawing is synchronous here
    case 0x40: case 0x41: ctx_[reg - 0x40].scissor = v; return;
    case 0x42: case 0x43: ctx_[reg - 0x42].alpha = v; return;
    case 0x44: dimx_ = v; return;
    case 0x45: dthe_ = v & 1; return;
    case 0x46: colclamp_ = v & 1; return;
    case 0x47: case 0x48: ctx_[reg - 0x47].test = v; return;
    case 0x49: pabe_ = v & 1; return;
    case 0x4A: case 0x4B: ctx_[reg - 0x4A].fba = v & 1; return;
    case 0x4C: case 0x4D: ctx_[reg - 0x4C].frame = v; return;
    case 0x4E: case 0x4F: ctx_[reg - 0x4E].zbuf = v; return;
    case 0x50: bitbltbuf_ = v; return;
    case 0x51: trxpos_ = v; return;
    case 0x52: trxreg_ = v; return;
    case 0x53: trxdir_ = v & 3; start_transfer(); return;
    case 0x54: {
        if (!xfer_active_ && !xfer_started_) qilin::rt::fatal("GS: HWREG write with no host->local transfer started");
        if (!xfer_active_) return;  // past the area's end: ignored, as IMAGE data is
        uint8_t b[8];
        std::memcpy(b, &v, 8);
        host_to_local(b, 8);
        return;
    }
    case 0x60: {  // SIGNAL: SIGLBLID.SIGID = (SIGID & ~mask) | (id & mask)
        uint32_t id = bits(v, 0, 32), mask = bits(v, 32, 32);
        uint32_t sig = static_cast<uint32_t>(siglblid_);
        siglblid_ = (siglblid_ & ~uint64_t(0xFFFFFFFF)) | ((sig & ~mask) | (id & mask));
        raise(kSignal);
        return;
    }
    case 0x61: raise(kFinish); return;  // FINISH: everything before it is already drawn
    case 0x62: {
        uint32_t id = bits(v, 0, 32), mask = bits(v, 32, 32);
        uint32_t lbl = static_cast<uint32_t>(siglblid_ >> 32);
        siglblid_ = (siglblid_ & 0xFFFFFFFFu) | uint64_t((lbl & ~mask) | (id & mask)) << 32;
        return;
    }
    // A+D padding in tbg2's packets, always with 0: 0x7F (libgraph's SCE_GS_NOP) and 0x0F (the GIF's NOP descriptor
    // number used as an address). No GS register is at either and the GS ignores such writes, as it does any other
    // value there and any other address without a register: said once (they stopped the game).
    case 0x0F:
    case 0x7F:
        if (v == 0) return;
        [[fallthrough]];
    default:
        if (!std::exchange(unassigned_said_, true))
            qilin::rt::log("GS: a write of 0x%016llx to 0x%02x, where the GS has no register: ignored, as it does", static_cast<unsigned long long>(v), reg);
    }
}

// ---- Vertices -------------------------------------------------------------------------------------------------

void Gs::place_2d(Vertex* v, unsigned n, const Context& c, bool continues) {
    if (!continues || !place_set_) {
        place_set_ = true;
        decide_place(v, n, c);
    }
    if (!place_keep_) return;
    for (unsigned i = 0; i < n; ++i) {
        v[i].x = place_.x(v[i].x);
        v[i].y = place_.y(v[i].y);
    }
}

void Gs::decide_place(const Vertex* v, size_t n, const Context& c) {
    {
        int32_t x0 = v[0].x, x1 = v[0].x, y0 = v[0].y, y1 = v[0].y;
        for (size_t i = 1; i < n; ++i) {
            x0 = std::min(x0, v[i].x), x1 = std::max(x1, v[i].x);
            y0 = std::min(y0, v[i].y), y1 = std::max(y1, v[i].y);
        }
        const uint32_t fbp = bits(c.frame, 0, 9);
        const float left = float(bits(c.scissor, 0, 11) * 16), right = float((bits(c.scissor, 16, 11) + 1) * 16);
        const float top = float(bits(c.scissor, 32, 11) * 16), bottom = float((bits(c.scissor, 48, 11) + 1) * 16);
        const float frame_w = float(bits(c.frame, 16, 6) * 64 * 16);
        const bool panel = frame_w > 0.0f && (left > 0.0f || right < frame_w);
        const int32_t bx0 = static_cast<int32_t>(left), bx1 = static_cast<int32_t>(right);
        const int32_t by0 = static_cast<int32_t>(top), by1 = static_cast<int32_t>(bottom);
        // 2D over the whole screen ends the HUD's part of a frame: what follows is a new frame's 2D or a menu over the
        // picture, until widened 3D is drawn again. The whole screen: nine tenths of its height, and within a pixel of
        // each side, or from one side across nineteen twentieths of the width (tbg1's pause dims the street with two
        // fans, the upper left half to x 619 and the lower right from x 21, each placed as a whole: as kept-in-shape
        // 2D they were narrowed into the middle, the sides left bright).
        const bool touches = x0 <= static_cast<int32_t>(left) + 16 || x1 >= static_cast<int32_t>(right) - 32;
        const bool full_screen = !panel && touches && float(x1 - x0) >= 0.95f * (right - left) &&
                                 float(y1 - y0) >= 0.9f * (bottom - top);
        if (full_screen) {
            hud_frame_ = menu_scene_ = false, world_x0_ = backdrop_x0_ = backdrop_y0_ = 1, world_x1_ = backdrop_x1_ = backdrop_y1_ = 0;
        } else if (!panel && !hud_frame_ && world_x0_ > world_x1_ &&
                   (!options.sprite_classifier || options.sprite_classifier(x0, x1, fbp))) {
            // 2D before any 3D, kept in shape: a backdrop in pieces once together they cover the screen.
            if (backdrop_x0_ > backdrop_x1_) backdrop_x0_ = x0, backdrop_x1_ = x1, backdrop_y0_ = y0, backdrop_y1_ = y1;
            backdrop_x0_ = std::min(backdrop_x0_, x0), backdrop_x1_ = std::max(backdrop_x1_, x1);
            backdrop_y0_ = std::min(backdrop_y0_, y0), backdrop_y1_ = std::max(backdrop_y1_, y1);
            menu_scene_ = backdrop_x0_ <= static_cast<int32_t>(left) + 16 && backdrop_x1_ >= static_cast<int32_t>(right) - 32 &&
                          float(backdrop_y1_ - backdrop_y0_) >= 0.9f * (bottom - top);
        }
        // Menus stay in the middle (no edges, no insets): only the driving HUD moves.
        RendererOptions menu;
        const bool as_menu = !hud_frame_ && (options.hud == 1 || options.hud_inset_x > 0.0f || options.hud_inset_y > 0.0f);
        if (as_menu) menu.widescreen = options.widescreen;
        const RendererOptions& o = as_menu ? menu : options;
        // A glyph: textured, at most an eighth of the screen's height, at most twice as wide as high. The next glyph of
        // the same texture on the same line (overlapping half the lower one's height), starting within one height of
        // the last one's end, is the same text: placed as the line's first glyph was, whichever third it reaches into.
        const uint64_t prim_bits = prmodecont_ ? prim_ : prmode_;
        const uint32_t tbp = static_cast<uint32_t>(bits(c.tex0, 0, 14));
        const int32_t gh = y1 - y0;
        const bool glyph = !panel && !full_screen && bits(prim_bits, 4, 1) && gh > 0 && float(gh) <= (bottom - top) / 8.0f &&
                           x1 - x0 <= 2 * gh;
        const int32_t rh = run_y1_ - run_y0_, line = std::max(gh, rh);
        const bool same_text = glyph && run_valid_ && run_tbp_ == tbp &&
                               std::min(y1, run_y1_) - std::max(y0, run_y0_) >= std::min(gh, rh) / 2 &&
                               x0 >= run_x1_ - line / 4 && x0 - run_x1_ <= line;
        run_valid_ = glyph;
        if (glyph) run_tbp_ = tbp, run_x1_ = x1, run_y0_ = y0, run_y1_ = y1;
        if (same_text) {
            // place_ and place_keep_ as the line's earlier glyphs had them.
        } else if (!panel) {
            screen_top_ = top, screen_bottom_ = bottom;
            place_keep_ = !full_screen && (!options.sprite_classifier || options.sprite_classifier(x0, x1, fbp));
            place_ = hud_place(o, left, right, top, bottom, x0, x1, y0, y1);
        } else {
            // A panel: placed as a primitive its scissor's size would be on the whole frame.
            const bool known = screen_bottom_ > screen_top_;
            place_keep_ = !options.sprite_classifier || options.sprite_classifier(bx0, bx1, fbp);
            place_ = hud_place(o, 0.0f, frame_w, known ? screen_top_ : top, known ? screen_bottom_ : bottom, bx0, bx1,
                               by0, by1);
        }
        // The scissor placed with it: what the game draws outside the screen (or the panel) stays outside it, rather
        // than being brought into view by the narrowing.
        const auto pixel = [](int32_t v12_4, bool up) {
            const int32_t p = up ? (v12_4 + 15) / 16 : v12_4 / 16;
            return static_cast<uint64_t>(std::clamp(p, 0, 2047));
        };
        const uint64_t sx0 = pixel(place_.x(bx0), false), sx1 = pixel(place_.x(bx1), true);
        const uint64_t sy0 = pixel(place_.y(by0), false), sy1 = pixel(place_.y(by1), true);
        place_scissor_ = sx0 | (std::max(sx1, sx0 + 1) - 1) << 16 | sy0 << 32 | (std::max(sy1, sy0 + 1) - 1) << 48;
    }
}

// A 2D strip or fan, held until its last vertex (the next write that isn't a vertex's), so that it is placed by all of
// it: tbg1's pause dims the screen with fans whose first triangle is a sliver at the left edge, and placing the whole
// fan as that sliver narrowed it against the left edge (a dark wedge, the rest of the street undimmed, a darker band
// where the second fan was narrowed against the right). Drawing state can't change while it is held: every register
// write but a vertex's data draws it first.
void Gs::flush_pending() {
    if (pending_.empty()) return;
    const Context& c = ctx_[prmodecont_ ? bits(prim_, 9, 1) : bits(prmode_, 9, 1)];
    if (!place_set_) {
        place_set_ = true;
        decide_place(pending_.data(), pending_.size(), c);
    }
    const unsigned need = pending_need_;
    for (size_t at = 0; at + need <= pending_.size(); at += need) {
        Vertex v[3];
        for (unsigned i = 0; i < need; ++i) {
            v[i] = pending_[at + i];
            if (place_keep_) v[i].x = place_.x(v[i].x), v[i].y = place_.y(v[i].y);
        }
        draw_now(v, need, place_keep_);
    }
    pending_.clear();
}

bool Gs::on_gpu() const { return renderer && options.backend == RendererBackend::vulkan && !renderer->lost(); }

void Gs::draw_now(const Vertex* v, unsigned need, bool placed_scissor) {
    if (on_gpu()) {
        DrawCall dc;
        dc.prim = prim_;
        dc.attr = prmodecont_ ? prim_ : prmode_;
        const Context& k = ctx_[bits(dc.attr, 9, 1)];
        dc.scissor = placed_scissor ? place_scissor_ : k.scissor; dc.tex0 = k.tex0; dc.tex1 = k.tex1; dc.clamp = k.clamp; dc.alpha = k.alpha;
        dc.test = k.test; dc.fba = k.fba; dc.frame = k.frame; dc.zbuf = k.zbuf;
        dc.texa = texa_; dc.fogcol = fogcol_; dc.dimx = dimx_; dc.dthe = dthe_; dc.colclamp = colclamp_;
        dc.pabe = pabe_; dc.scanmsk = scanmsk_;
        dc.clut = clut_;
        dc.clut_gen = clut_gen_;
        dc.count = need;
        for (unsigned i = 0; i < need; ++i) dc.v[i] = v[i];
        ++stats.prims;
        renderer->draw(dc, options);
        if (!renderer->lost()) return;
        --stats.prims;  // (lost in this one: drawn below instead)
    }
    draw_scissor_ = placed_scissor ? &place_scissor_ : nullptr;
    draw_queued(v);
    draw_scissor_ = nullptr;
}

void Gs::vertex_kick(uint64_t xyz, bool has_fog, bool draw) {
    uint32_t prim_type = prim_ & 7;
    unsigned ctxt = prmodecont_ ? bits(prim_, 9, 1) : bits(prmode_, 9, 1);
    const Context& c = ctx_[ctxt];
    Vertex vx;
    vx.x = static_cast<int32_t>(bits(xyz, 0, 16)) - static_cast<int32_t>(bits(c.xyoffset, 0, 16));
    vx.y = static_cast<int32_t>(bits(xyz, 16, 16)) - static_cast<int32_t>(bits(c.xyoffset, 32, 16));
    if (has_fog) {
        vx.z = bits(xyz, 32, 24);
        vx.f = static_cast<uint8_t>(bits(xyz, 56, 8));
    } else {
        vx.z = bits(xyz, 32, 32);
        vx.f = static_cast<uint8_t>(bits(fog_, 56, 8));
    }
    vx.r = static_cast<uint8_t>(bits(rgbaq_, 0, 8));
    vx.g = static_cast<uint8_t>(bits(rgbaq_, 8, 8));
    vx.b = static_cast<uint8_t>(bits(rgbaq_, 16, 8));
    vx.a = static_cast<uint8_t>(bits(rgbaq_, 24, 8));
    uint32_t qb = bits(rgbaq_, 32, 32), sb = bits(st_, 0, 32), tb = bits(st_, 32, 32);
    std::memcpy(&vx.q, &qb, 4);
    std::memcpy(&vx.s, &sb, 4);
    std::memcpy(&vx.t, &tb, 4);
    vx.u = bits(uv_, 0, 14);
    vx.v = bits(uv_, 16, 14);

    static constexpr unsigned kNeed[8] = {1, 2, 2, 3, 3, 3, 2, 1};
    unsigned need = kNeed[prim_type];
    queue_[queued_++] = vx;
    if (queued_ < need) return;
    if (draw && prim_type == 7) {  // (no such primitive: nothing to draw)
        if (!std::exchange(prim7_said_, true)) qilin::rt::log("GS: a vertex with PRIM type 7, which draws nothing");
    } else if (draw) {
        Vertex v[3];
        for (unsigned i = 0; i < need; ++i) v[i] = queue_[i];
        // Widescreen: 2D (sprites; with flat_paths, PATH2/3 and PATH1 while the game draws 2D there) placed for it.
        const auto flat = [&] {
            return prim_type == 6 || (options.flat_paths && (path_ != 1 || path1_2d_));
        };
        bool placed_scissor = false;
        const bool strip = prim_type == 2 || prim_type == 4 || prim_type == 5;
        const bool hold = options.widescreen != 1.0f && options.hud != 2 && flat() && strip;
        if (!hold) flush_pending();
        if (hold) {
            // (Placed and drawn by flush_pending, as one piece.)
            pending_need_ = need;
            pending_.insert(pending_.end(), v, v + need);
        } else if (options.widescreen != 1.0f && options.hud != 2 && flat()) {
            place_2d(v, need, ctx_[prmodecont_ ? bits(prim_, 9, 1) : bits(prmode_, 9, 1)], strip);
            placed_scissor = place_keep_;
        } else if (options.widescreen != 1.0f && options.flat_paths && !flat() && !hud_frame_ && !menu_scene_) {
            // Widened 3D: once it reaches across the screen (a street), the 2D after it is the driving HUD.
            const Context& k = ctx_[prmodecont_ ? bits(prim_, 9, 1) : bits(prmode_, 9, 1)];
            const int32_t left = static_cast<int32_t>(bits(k.scissor, 0, 11) * 16), right = static_cast<int32_t>((bits(k.scissor, 16, 11) + 1) * 16);
            for (unsigned i = 0; i < need; ++i) {
                const int32_t x = std::clamp(v[i].x, left, right);
                if (world_x0_ > world_x1_) world_x0_ = world_x1_ = x;
                world_x0_ = std::min(world_x0_, x), world_x1_ = std::max(world_x1_, x);
            }
            hud_frame_ = world_x1_ > world_x0_ && float(world_x1_ - world_x0_) >= 0.9f * float(right - left);
        }
        if (!hold) draw_now(v, need, placed_scissor);
    }
    switch (prim_type) {
    case 2: queue_[0] = queue_[1]; queued_ = 1; break;                           // line strip
    case 4: queue_[0] = queue_[1]; queue_[1] = queue_[2]; queued_ = 2; break;    // triangle strip
    case 5: queue_[1] = queue_[2]; queued_ = 2; break;                           // fan: keep the first
    default: queued_ = 0; break;
    }
}

// ---- CLUT -----------------------------------------------------------------------------------------------------

void Gs::load_clut(uint64_t tex0) {
    uint32_t psm = bits(tex0, 20, 6);
    uint32_t cbp = bits(tex0, 37, 14), cpsm = bits(tex0, 51, 4), csm = bits(tex0, 55, 1), csa = bits(tex0, 56, 5);
    uint32_t cld = bits(tex0, 61, 3);
    bool t8 = psm == PSMT8 || psm == PSMT8H;
    bool t4 = psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH;
    if (!t8 && !t4) return;
    switch (cld) {
    case 0: return;
    case 1: break;
    case 2: cbp0_ = cbp; break;
    case 3: cbp1_ = cbp; break;
    case 4: if (cbp == cbp0_) return; cbp0_ = cbp; break;
    case 5: if (cbp == cbp1_) return; cbp1_ = cbp; break;
    default: qilin::rt::fatal("GS: TEX0.CLD %u (reserved)", cld);
    }
    if (cpsm != PSMCT32 && cpsm != PSMCT16 && cpsm != PSMCT16S)
        qilin::rt::fatal("GS: CLUT in pixel format 0x%02x", cpsm);
    unsigned n = t8 ? 256 : 16;
    if (on_gpu()) {
        uint32_t cbw = csm ? bits(texclut_, 0, 6) : 1, rows = csm ? bits(texclut_, 12, 10) + 1 : 16;
        renderer->sync_local(cbp / 32, page_count(cpsm, cbp, cbw, rows));
    }
    bool ct32 = cpsm == PSMCT32;
    for (unsigned i = 0; i < n; ++i) {
        uint32_t c;
        if (csm == 0) {
            uint32_t x, y;
            if (t8) {
                uint32_t p = (i & ~0x18u) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
                x = p & 15;
                y = p >> 4;
            } else {
                x = i & 7;
                y = i >> 3;
            }
            c = mem_->read(cpsm, cbp, 1, x, y);
        } else {
            if (cpsm != PSMCT16) qilin::rt::fatal("GS: CSM2 CLUT in pixel format 0x%02x (only CT16)", cpsm);
            uint32_t cbw = bits(texclut_, 0, 6), cou = bits(texclut_, 6, 6), cov = bits(texclut_, 12, 10);
            c = mem_->read(cpsm, cbp, cbw, cou * 16 + i, cov);
        }
        if (ct32) {
            uint32_t idx = t4 ? (csa * 16 + i) & 255 : i;
            clut_[idx] = static_cast<uint16_t>(c);
            clut_[256 + idx] = static_cast<uint16_t>(c >> 16);
        } else {
            clut_[(csa * 16 + i) & 511] = static_cast<uint16_t>(c);
        }
    }
    ++clut_gen_;
}

// ---- Transfers ------------------------------------------------------------------------------------------------

void Gs::start_transfer() {
    ++mem_->stamp;
    ++stats.transfers;
    xfer_active_ = false;
    xfer_started_ = trxdir_ == 0;
    xfer_carry_.clear();
    xfer_x_ = 0;
    xfer_y_ = 0;
    if (on_gpu() && trxdir_ != 3) {
        // What the transfer reads, and what it writes (a partly overwritten target must be whole in memory first).
        uint32_t rows = bits(trxreg_, 32, 12);
        if (trxdir_ != 0)
            renderer->sync_local(bits(bitbltbuf_, 0, 14) / 32,
                                 page_count(bits(bitbltbuf_, 24, 6), bits(bitbltbuf_, 0, 14), bits(bitbltbuf_, 16, 6),
                                            bits(trxpos_, 16, 11) + rows));
        if (trxdir_ != 1)
            renderer->sync_local(bits(bitbltbuf_, 32, 14) / 32,
                                 page_count(bits(bitbltbuf_, 56, 6), bits(bitbltbuf_, 32, 14), bits(bitbltbuf_, 48, 6),
                                            bits(trxpos_, 48, 11) + rows));
    }
    switch (trxdir_) {
    case 0: {
        uint32_t psm = bits(bitbltbuf_, 56, 6);
        if (!psm_valid(psm)) qilin::rt::fatal("GS: host->local transfer in pixel format 0x%02x", psm);
        xfer_active_ = bits(trxreg_, 0, 12) && bits(trxreg_, 32, 12);
        return;
    }
    case 1: local_to_host(); return;
    case 2: local_to_local(); return;
    default: return;  // 3: deactivated
    }
}

namespace {

// For T8 and T4, each unit of a block (its bytes, its nibbles) in memory order: the pixel's row (high byte) and
// column (low byte) in the block. A block is 64 words either way (16x16 bytes, 32x16 nibbles).
struct BlockGather {
    uint16_t rc[512] = {};
};

BlockGather make_gather(uint32_t psm) {
    const gs::InnerTable& t = gs::inner_table(psm);
    BlockGather g;
    std::vector<bool> seen(size_t(t.w) * t.h);
    for (uint32_t r = 0; r < t.h; ++r)
        for (uint32_t c = 0; c < t.w; ++c) {
            const uint32_t u = t.at[r][c] - t.at[0][0];
            if (u >= t.w * t.h || seen[u]) qilin::rt::fatal("GS: block layout of format 0x%02x isn't a permutation", psm);
            seen[u] = true;
            g.rc[u] = static_cast<uint16_t>(r << 8 | c);
        }
    return g;
}

const BlockGather& block_gather(uint32_t psm) {
    static const BlockGather t8 = make_gather(gs::PSMT8), t4 = make_gather(gs::PSMT4);
    return psm == gs::PSMT8 ? t8 : t4;
}

}  // namespace

void Gs::host_to_local(const uint8_t* data, size_t bytes) {
    ++mem_->stamp;
    uint32_t dbp = bits(bitbltbuf_, 32, 14), dbw = bits(bitbltbuf_, 48, 6), dpsm = bits(bitbltbuf_, 56, 6);
    uint32_t dsax = bits(trxpos_, 32, 11), dsay = bits(trxpos_, 48, 11);
    uint32_t rrw = bits(trxreg_, 0, 12), rrh = bits(trxreg_, 32, 12);
    unsigned bpp = psm_bits(dpsm);
    auto put = [&](uint32_t value) {
        if (!xfer_active_) return;  // data past the end of the area: ignored
        mem_->write(dpsm, dbp, dbw, (dsax + xfer_x_) & 2047, (dsay + xfer_y_) & 2047, value);
        if (++xfer_x_ == rrw) {
            xfer_x_ = 0;
            if (++xfer_y_ == rrh) xfer_active_ = false;
        }
    };
    // Whole runs of a row at once in the commonest formats (textures uploaded every frame): the same writes as put()'s,
    // without its per-pixel dispatch. Partial pixels (a carry, CT24) and the rest go through put().
    uint32_t* const mw = mem_->words();
    uint64_t* const ps = mem_->page_stamp;
    const uint64_t st = mem_->stamp;
    size_t i = 0;
    const bool fast = xfer_carry_.empty() && (dpsm == PSMCT32 || dpsm == PSMCT16 || dpsm == PSMCT16S || dpsm == PSMT8 || dpsm == PSMT4);
    while (fast && xfer_active_) {
        const size_t left = bytes - i;
        // Whole rows of blocks at once (T8, T4: most of the textures games stream): each word of a block gathered
        // from the rows' pixels and written once, instead of each pixel read, modified and written in place. Only
        // where the rows start a block row and cover whole blocks; the words written are the same.
        if ((bpp == 8 || bpp == 4) && xfer_x_ == 0) {
            const InnerTable& t = inner_table(dpsm);
            const uint32_t y0 = dsay + xfer_y_;
            const size_t row_bytes = size_t(rrw) * bpp / 8;
            if (((dsax | rrw) & (t.w - 1)) == 0 && (y0 & (t.h - 1)) == 0 && xfer_y_ + t.h <= rrh && y0 + t.h <= 2048 &&
                dsax + rrw <= 2048 && left >= row_bytes * t.h) {
                const BlockGather& g = block_gather(dpsm);
                const uint8_t* d = data + i;
                for (uint32_t bx = 0; bx < rrw; bx += t.w) {
                    const uint32_t x = dsax + bx;
                    const uint32_t base = (bpp == 8 ? addr8(dbp, dbw, x, y0) : addr4(dbp, dbw, x, y0)) - t.at[0][0];
                    ps[(base >> t.page_shift) & 511] = st;
                    uint32_t* out = &mw[base >> (bpp == 8 ? 2 : 3)];
                    if (bpp == 8) {
                        const uint8_t* src = d + bx;
                        for (uint32_t w = 0; w < 64; ++w) {
                            const uint16_t* rc = &g.rc[w * 4];
                            uint32_t v = 0;
                            for (uint32_t j = 0; j < 4; ++j) v |= uint32_t(src[(rc[j] >> 8) * row_bytes + (rc[j] & 255)]) << (j * 8);
                            out[w] = v;
                        }
                    } else {
                        const uint8_t* src = d + bx / 2;
                        for (uint32_t w = 0; w < 64; ++w) {
                            const uint16_t* rc = &g.rc[w * 8];
                            uint32_t v = 0;
                            for (uint32_t j = 0; j < 8; ++j) {
                                const uint32_t c = rc[j] & 255;
                                v |= ((uint32_t(src[(rc[j] >> 8) * row_bytes + c / 2]) >> ((c & 1) * 4)) & 15u) << (j * 4);
                            }
                            out[w] = v;
                        }
                    }
                }
                i += row_bytes * t.h;
                xfer_y_ += t.h;
                if (xfer_y_ == rrh) xfer_active_ = false;
                continue;
            }
        }
        const uint32_t room = rrw - xfer_x_;
        uint32_t n = static_cast<uint32_t>(std::min<size_t>(room, bpp == 4 ? left * 2 : left / (bpp / 8)));
        if (bpp == 4) n &= ~1u;  // whole bytes only
        if (n == 0) break;
        const uint32_t y = (dsay + xfer_y_) & 2047, x0 = dsax + xfer_x_;
        const uint8_t* d = data + i;
        // Pixels go a block's width at a time: the block's address once, then each pixel's place in it from a table.
        auto run = [&](const InnerTable& t, auto&& address, auto&& store) {
            const uint32_t row = y & (t.h - 1);
            for (uint32_t k = 0; k < n;) {
                const uint32_t x = (x0 + k) & 2047, in = x & (t.w - 1), span = std::min(n - k, t.w - in);
                const uint32_t base = address(x) - t.at[row][in];
                ps[(base >> t.page_shift) & 511] = st;
                for (uint32_t j = 0; j < span; ++j) store(base + t.at[row][in + j], k + j);
                k += span;
            }
        };
        switch (dpsm) {
        case PSMCT32:
            run(inner_table(PSMCT32), [&](uint32_t x) { return addr32(dbp, dbw, x, y); },
                [&](uint32_t a, uint32_t k) { std::memcpy(&mw[a], d + k * 4, 4); });
            break;
        case PSMCT16: case PSMCT16S: {
            const bool sw = dpsm == PSMCT16S;
            run(inner_table(dpsm), [&](uint32_t x) { return addr16(dbp, dbw, x, y, sw); }, [&](uint32_t a, uint32_t k) {
                const uint32_t sh = (a & 1) * 16;
                uint16_t v;
                std::memcpy(&v, d + k * 2, 2);
                mw[a >> 1] = (mw[a >> 1] & ~(0xFFFFu << sh)) | uint32_t(v) << sh;
            });
            break;
        }
        case PSMT8:
            run(inner_table(PSMT8), [&](uint32_t x) { return addr8(dbp, dbw, x, y); }, [&](uint32_t a, uint32_t k) {
                const uint32_t sh = (a & 3) * 8;
                mw[a >> 2] = (mw[a >> 2] & ~(0xFFu << sh)) | uint32_t(d[k]) << sh;
            });
            break;
        default:  // PSMT4: the low nibble first
            run(inner_table(PSMT4), [&](uint32_t x) { return addr4(dbp, dbw, x, y); }, [&](uint32_t a, uint32_t k) {
                const uint32_t sh = (a & 7) * 4, v = (d[k >> 1] >> ((k & 1) * 4)) & 15;
                mw[a >> 3] = (mw[a >> 3] & ~(0xFu << sh)) | v << sh;
            });
            break;
        }
        i += bpp == 4 ? n / 2 : size_t(n) * (bpp / 8);
        xfer_x_ += n;
        if (xfer_x_ == rrw) {
            xfer_x_ = 0;
            if (++xfer_y_ == rrh) xfer_active_ = false;
        }
        if (bpp == 4 && n < 2 && i < bytes) break;  // a row with one nibble left: put() takes it
    }
    if (i >= bytes) return;
    data += i;
    bytes -= i;
    i = 0;
    if (bpp == 4) {
        for (; i < bytes; ++i) {
            put(data[i] & 15);
            put(data[i] >> 4);
        }
        return;
    }
    unsigned step = bpp / 8;
    if (!xfer_carry_.empty()) {
        while (xfer_carry_.size() < step && i < bytes) xfer_carry_.push_back(data[i++]);
        if (xfer_carry_.size() < step) return;
        uint32_t v = 0;
        std::memcpy(&v, xfer_carry_.data(), step);
        put(v);
        xfer_carry_.clear();
    }
    for (; i + step <= bytes; i += step) {
        uint32_t v = 0;
        std::memcpy(&v, data + i, step);
        put(v);
    }
    for (; i < bytes; ++i) xfer_carry_.push_back(data[i]);
}

void Gs::local_to_local() {
    uint32_t sbp = bits(bitbltbuf_, 0, 14), sbw = bits(bitbltbuf_, 16, 6), spsm = bits(bitbltbuf_, 24, 6);
    uint32_t dbp = bits(bitbltbuf_, 32, 14), dbw = bits(bitbltbuf_, 48, 6), dpsm = bits(bitbltbuf_, 56, 6);
    uint32_t ssax = bits(trxpos_, 0, 11), ssay = bits(trxpos_, 16, 11);
    uint32_t dsax = bits(trxpos_, 32, 11), dsay = bits(trxpos_, 48, 11), dir = bits(trxpos_, 59, 2);
    uint32_t rrw = bits(trxreg_, 0, 12), rrh = bits(trxreg_, 32, 12);
    if (psm_bits(spsm) != psm_bits(dpsm))
        qilin::rt::fatal("GS: local->local transfer between pixel formats 0x%02x and 0x%02x", spsm, dpsm);
    // DIR (for overlapping areas), as the GS manual's TRXPOS lists it: 00 upper left to lower right, 01 lower left to
    // upper right, 10 upper right to lower left, 11 lower right to upper left. Bit 0 is bottom to top, bit 1 right to
    // left.
    for (uint32_t j = 0; j < rrh; ++j) {
        uint32_t y = (dir & 1) ? rrh - 1 - j : j;
        for (uint32_t k = 0; k < rrw; ++k) {
            uint32_t x = (dir & 2) ? rrw - 1 - k : k;
            uint32_t v = mem_->read(spsm, sbp, sbw, (ssax + x) & 2047, (ssay + y) & 2047);
            mem_->write(dpsm, dbp, dbw, (dsax + x) & 2047, (dsay + y) & 2047, v);
        }
    }
}

void Gs::local_to_host() {
    uint32_t sbp = bits(bitbltbuf_, 0, 14), sbw = bits(bitbltbuf_, 16, 6), spsm = bits(bitbltbuf_, 24, 6);
    uint32_t ssax = bits(trxpos_, 0, 11), ssay = bits(trxpos_, 16, 11);
    uint32_t rrw = bits(trxreg_, 0, 12), rrh = bits(trxreg_, 32, 12);
    unsigned bpp = psm_bits(spsm);
    std::vector<uint8_t> out;
    out.reserve(size_t(rrw) * rrh * 4);
    uint8_t nib = 0;
    bool half = false;
    for (uint32_t y = 0; y < rrh; ++y)
        for (uint32_t x = 0; x < rrw; ++x) {
            uint32_t v = mem_->read(spsm, sbp, sbw, (ssax + x) & 2047, (ssay + y) & 2047);
            if (bpp == 4) {
                if (!half) nib = static_cast<uint8_t>(v & 15);
                else out.push_back(static_cast<uint8_t>(nib | (v & 15) << 4));
                half = !half;
            } else {
                for (unsigned b = 0; b < bpp / 8; ++b) out.push_back(static_cast<uint8_t>(v >> (b * 8)));
            }
        }
    if (half) out.push_back(nib);
    // What isn't read yet is dropped by a new transfer (the hardware's FIFO would hold it).
    readback_.assign((out.size() + 15) / 16, U128{});
    if (!out.empty()) std::memcpy(readback_.data(), out.data(), out.size());
    readback_pos_ = 0;
}

size_t Gs::read_transfer(std::span<U128> out) {
    size_t n = std::min(out.size(), readback_pending());
    std::copy_n(readback_.begin() + static_cast<std::ptrdiff_t>(readback_pos_), n, out.begin());
    readback_pos_ += n;
    return n;
}

// ---- Display --------------------------------------------------------------------------------------------------

void Gs::hsync() { raise(kHsint); }

void Gs::vsync() {
    vblank_signal();
    vblank_picture();
}

void Gs::vblank_signal() {
    field_.store(!field_.load(std::memory_order_relaxed), std::memory_order_release);  // (only the blank turns it)
    raise(kVsint);
}

void Gs::vblank_picture() {
    flush_pending();
    run_valid_ = false;  // (a line of text doesn't go on into the next frame)
    bool presented = false;
    if (on_gpu()) {
        DisplayRegs r;
        r.pmode = pmode_;
        r.smode2 = smode2_;
        r.dispfb[0] = dispfb_[0]; r.dispfb[1] = dispfb_[1];
        r.display[0] = display_[0]; r.display[1] = display_[1];
        r.bgcolor = bgcolor_;
        r.aspect = 4.0f / 3.0f * options.widescreen;
        presented = renderer->vsync(r, options);
    }
    if (on_present && !presented) {
        uint32_t w = 0, h = 0, lines = 0;
        compose(frame_rgba_, w, h, lines);
        Frame f;
        f.width = w;
        f.height = h;
        f.rgba = frame_rgba_.data();
        f.aspect = 4.0f / 3.0f * options.widescreen;
        f.lines = lines;
        if (w && h) on_present(f);
    }
    stats = {};
}

void Gs::compose(std::vector<uint8_t>& out, uint32_t& w, uint32_t& h, uint32_t& lines) {
    bool en[2] = {bits(pmode_, 0, 1) != 0, bits(pmode_, 1, 1) != 0};
    bool field_mode = bits(smode2_, 0, 1) && bits(smode2_, 1, 1);
    struct Circ {
        uint32_t fbp, fbw, psm, dbx, dby, w, h, magh, magv, dh;
    } c[2];
    w = h = 0;
    for (int i = 0; i < 2; ++i) {
        uint64_t fb = dispfb_[i], d = display_[i];
        c[i] = {bits(fb, 0, 9) * 32, bits(fb, 9, 6), bits(fb, 15, 5), bits(fb, 32, 11), bits(fb, 43, 11),
                0, 0, bits(d, 23, 4) + 1, bits(d, 27, 2) + 1, bits(d, 44, 11) + 1};
        c[i].w = (bits(d, 32, 12) + 1) / c[i].magh;
        c[i].h = c[i].dh / c[i].magv;
        if (field_mode) c[i].h /= 2;
        if (en[i]) {
            w = std::max(w, c[i].w);
            h = std::max(h, c[i].h);
        }
    }
    // Both circuits off (a game blanking the screen while it loads): black at the last picture's size, not the
    // last picture held on screen. Nothing yet shown: nothing to show.
    if (!en[0] && !en[1]) w = shown_w_, h = shown_h_;
    lines = h;
    if (!w || !h) return;
    shown_w_ = w, shown_h_ = h;
    out.assign(size_t(w) * h * 4, 0);
    bool mmod = bits(pmode_, 5, 1), slbg = bits(pmode_, 7, 1);
    uint32_t alp = bits(pmode_, 8, 8);
    uint32_t bg = static_cast<uint32_t>(bgcolor_ & 0xFFFFFF);
    auto fetch = [&](const Circ& k, uint32_t x, uint32_t y, uint32_t& rgb, uint32_t& a) {
        if (x >= k.w || y >= k.h) { rgb = 0; a = 0; return; }
        uint32_t px = mem_->read(k.psm, k.fbp, k.fbw, (k.dbx + x) & 2047, (k.dby + y) & 2047);
        switch (k.psm) {
        case PSMCT32: rgb = px & 0xFFFFFF; a = px >> 24; break;
        case PSMCT24: rgb = px; a = 0x80; break;
        case PSMCT16: case PSMCT16S:
            rgb = (px & 0x1F) << 3 | ((px >> 5) & 0x1F) << 11 | ((px >> 10) & 0x1F) << 19;
            a = (px & 0x8000) ? 0x80 : 0;
            break;
        default: qilin::rt::fatal("GS: display circuit reads pixel format 0x%02x", k.psm);
        }
    };
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t lower = bg, la = 0, upper = 0, ua = 0;
            if (en[1] && !slbg) fetch(c[1], x, y, lower, la);
            uint32_t res = lower;
            if (en[0]) {
                fetch(c[0], x, y, upper, ua);
                uint32_t k = mmod ? alp : std::min<uint32_t>(255, ua * 2);
                res = 0;
                for (int s = 0; s < 24; s += 8) {
                    uint32_t u = (upper >> s) & 255, l = (lower >> s) & 255;
                    res |= ((u * k + l * (255 - k)) / 255) << s;
                }
            } else if (!en[1]) {
                res = 0;
            }
            uint8_t* o = &out[(size_t(y) * w + x) * 4];
            o[0] = static_cast<uint8_t>(res);
            o[1] = static_cast<uint8_t>(res >> 8);
            o[2] = static_cast<uint8_t>(res >> 16);
            o[3] = 255;
        }
}

}  // namespace tokyobus
