// Widescreen per game (docs/gs.md, "Widescreen"): the game's own 3D projection widened, so a wider picture shows
// more of the streets instead of stretching them; the GS keeps the 2D (HUD, menus, sprites) in shape
// (RendererOptions::widescreen and sprite_classifier).
//
// tbg1: the VU1 program's entry at 0x0720 (MSCAL 0xE4) loads the local-to-clip matrix (data memory quadwords 6-9)
// into vf1-vf4; every 3D vertex goes through it, then CLIPW against w, the divide, and the viewport (quadwords 18-19,
// vf11/vf12). The matrix's x row (vf1.x-vf4.x) scaled by 1/widescreen after that entry narrows clip space's x, so the
// clipping, the divide and the viewport all see a wider view, unstretched once the picture is shown widescreen.
// The HUD and menus go through the same program with a parallel (screen-space) matrix: left alone, and their
// primitives placed by the GS as 2D (vu1_flat, given with each XGKICK's packet: Gs::gif_path's path1_2d).
// tbg2: not supported, widescreen stays 4:3 (docs/gs.md, "tbg2"): its main view could be widened (entry 0 of its
// five VU1 programs builds the screen matrix vf1-vf4 and the clip matrix vf13-vf16; both x rows narrowed about the
// viewport's centre worked), but its panels (the mirror, the boarding view's three) did not stay in their 2D frames.
//
// Runtime code: no std::format.
#pragma once

#include <atomic>
#include <cstdint>

#include "qilin/rt/vu.hpp"

namespace tokyobus {

class Widescreen {
public:
    // `game`: "tbg1" or "tbg2" (kTokyobusGameKey).
    explicit Widescreen(const char* game);
    // Whether this game has a widened projection (else the picture stays 4:3 whatever the setting).
    bool supported() const { return supported_; }
    // The picture's width over 4:3's (1: 4:3), set from the settings (any thread).
    void set_factor(float f) { factor_.store(supported_ ? f : 1.0f, std::memory_order_relaxed); }
    void set_draw_distance(unsigned multiplier) { draw_distance_.store(multiplier, std::memory_order_relaxed); }
    float factor() const { return factor_.load(std::memory_order_relaxed); }
    // After a VU program ran on `unit` from instruction `pc` (MSCAL/MSCALF; the guest's thread).
    void after_vu_run(qilin::rt::vu::Vu& vu, unsigned unit, uint32_t pc);
    // Whether what VU1 draws now is 2D (the matrix its last 0x0720 entry loaded is a parallel projection: the HUD
    // and menus, which the GS then places as 2D) rather than 3D (widened). Read at each XGKICK, on the thread that
    // runs VU1 as this is set: the packet carries it to the GS's thread.
    bool vu1_flat() const { return vu1_flat_.load(std::memory_order_relaxed); }
    // Whether a 2D primitive (its leftmost and rightmost window X, 12.4; the frame it draws into) keeps its shape: not
    // one that spans the whole 640-wide screen (backgrounds, fades, full-screen copies, the HUD's dark strip), which
    // is widened with the picture.
    bool sprite_keeps_shape(int32_t x0, int32_t x1, uint32_t fbp) const;

private:
    bool supported_ = false;
    bool sequel_ = false;
    bool distance_logged_ = false;
    std::atomic<unsigned> draw_distance_{1};
    std::atomic<float> factor_{1.0f};
    std::atomic<bool> vu1_flat_{false};
};

}  // namespace tokyobus
