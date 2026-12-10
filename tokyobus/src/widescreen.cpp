// Widescreen per game: widescreen.hpp.
#include "widescreen.hpp"

#include <algorithm>
#include <cstring>

namespace tokyobus {

namespace {
constexpr uint32_t kTbg1ClipMatrixEntry = 0x0720 / 8;  // the VU1 program's MSCAL that loads vf1-vf4
}

Widescreen::Widescreen(const char* game) : supported_(std::strcmp(game, "tbg1") == 0) {}

void Widescreen::after_vu_run(qilin::rt::vu::Vu& vu, unsigned unit, uint32_t pc) {
    if (unit != 1 || pc != kTbg1ClipMatrixEntry || !supported_) return;
    // clip w = vf1.w x + vf2.w y + vf3.w z + vf4.w: none of x, y, z in it is a parallel (2D) projection, the game's
    // screen-space matrix (x row 1/320, -1: pixels to clip space) for its HUD and menus.
    vu1_flat_ = vu.vf[1].f[3] == 0.0f && vu.vf[2].f[3] == 0.0f && vu.vf[3].f[3] == 0.0f;
    const float f = factor();
    if (f == 1.0f || vu1_flat_) return;
    const float k = 1.0f / f;
    for (int r = 1; r <= 4; ++r) vu.vf[r].f[0] *= k;
}

bool Widescreen::sprite_keeps_shape(int32_t x0, int32_t x1, uint32_t /*fbp*/) const {
    // Window X in 12.4 after XYOFFSET: the screen is [0, 640). A sprite over all of it is a background or a fade.
    const int32_t lo = std::min(x0, x1), hi = std::max(x0, x1);
    return !(lo <= 0 && hi >= 640 * 16);
}

}  // namespace tokyobus
