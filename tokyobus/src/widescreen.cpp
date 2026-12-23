// Widescreen per game: widescreen.hpp.
#include "widescreen.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <cstring>

namespace tokyobus {

namespace {
constexpr uint32_t kTbg1ClipMatrixEntry = 0x0720 / 8;  // the VU1 program's MSCAL that loads vf1-vf4
constexpr uint32_t kTbg1ViewportEntry = 0x0788 / 8;    // ... and the one that loads the viewport (vf11, vf12)
constexpr float kTbg1ScreenCentre = 2048.0f;           // the full-screen view's viewport centre x (vf12.x)
using qilin::rt::vu::Vf;

struct DepthRow {
    double slope;      // clip z = slope * w + intercept
    double intercept;  // constant term after subtracting the w contribution
};

std::optional<DepthRow> depth_row(const Vf* matrix, const Vf* clip, int pivot) {
    const double slope = double(matrix[pivot].f[2]) / clip[pivot].f[3];
    for (int i = 0; i < 3; ++i) {
        const double expected = slope * clip[i].f[3];
        if (!(std::abs(matrix[i].f[2] - expected) <= 1e-5 * std::max(1.0, std::abs(expected)))) return {};
    }
    const double intercept = matrix[3].f[2] - slope * clip[3].f[3];
    if (!std::isfinite(intercept)) return {};
    return DepthRow{slope, intercept};
}

// CLIPW accepts -w <= z <= w. Rescale z about the near plane so that
// coordinates at the selected far distance land on the same far clip plane.
bool extend_depth(Vf* clip, Vf* screen, unsigned multiplier, bool& logged) {
    int pivot = 0;
    for (int i = 1; i < 3; ++i)
        if (std::abs(clip[i].f[3]) > std::abs(clip[pivot].f[3])) pivot = i;
    if (!(std::abs(clip[pivot].f[3]) > 1e-6f)) return false;  // parallel projection

    const auto depth = depth_row(clip, clip, pivot);
    if (!depth || !(std::abs(depth->slope) > 1.0) || !(depth->slope * depth->intercept < 0.0)) return false;
    const double far_z = std::copysign(1.0, depth->slope);
    const double near_w = -depth->intercept / (depth->slope + far_z);
    const double far_w = -depth->intercept / (depth->slope - far_z);
    const double extended_far = far_w * multiplier;
    if (!(near_w > 0 && far_w > near_w && std::isfinite(extended_far))) return false;
    const double stretch = (far_w - near_w) / (far_w - near_w / multiplier);

    double screen_near = 0;
    if (screen) {
        // TBG2 also combines the viewport into a separate screen matrix.
        // Its depth row must stay in sync with the clip matrix.
        for (int i = 0; i < 4; ++i)
            if (screen[i].u[3] != clip[i].u[3]) return false;
        const auto mapped = depth_row(screen, clip, pivot);
        if (!mapped) return false;
        const double scale = mapped->intercept / depth->intercept;
        if (!(std::isfinite(scale) && scale != 0)) return false;
        screen_near = mapped->slope - scale * (depth->slope + far_z);
    }
    for (int i = 0; i < 4; ++i) {
        const double near_clip = -far_z * clip[i].f[3];
        clip[i].f[2] = static_cast<float>(near_clip + stretch * (clip[i].f[2] - near_clip));
        if (screen) {
            const double near_screen = screen_near * screen[i].f[3];
            screen[i].f[2] = static_cast<float>(near_screen + stretch * (screen[i].f[2] - near_screen));
        }
    }
    if (!logged && std::getenv("TOKYOBUS_TRACE_DRAW_DISTANCE")) {
        std::fprintf(stderr, "tokyobus: draw distance %ux: clip eye depth %.6g to %.6g (near %.6g)\n",
                     multiplier, far_w, extended_far, near_w);
        logged = true;
    }
    return true;
}

// tbg2's entry 0: the screen matrix (vf1-vf4, the viewport applied: screen x = sx * clip x + cx * w) and the clip
// matrix CLIPW tests (vf13-vf16) share their w row. sx and cx come from the two x rows (least squares over the four
// columns); the full-screen view (320, 2048) is narrowed about its centre by k, a view centred elsewhere (`panel`:
// the mirror (74, 1840), the boarding view's panels (199, 2129)) is left alone. Returns whether it changed them.
bool widen_sequel(Vf* screen, Vf* clip, float k, bool& panel) {
    panel = false;
    double a11 = 0, a12 = 0, a22 = 0, b1 = 0, b2 = 0;
    for (int i = 0; i < 4; ++i) {
        const double c = clip[i].f[0], w = clip[i].f[3], s = screen[i].f[0];
        a11 += c * c, a12 += c * w, a22 += w * w, b1 += c * s, b2 += w * s;
    }
    const double det = a11 * a22 - a12 * a12;
    if (!(std::abs(det) > 1e-12)) return false;
    const double sx = (b1 * a22 - b2 * a12) / det, cx = (a11 * b2 - a12 * b1) / det;
    if (!(sx > 0)) return false;
    panel = !(std::abs(cx - 2048.0) <= 0.5);
    if (panel) return false;
    for (int i = 0; i < 4; ++i) {
        clip[i].f[0] *= k;
        screen[i].f[0] = static_cast<float>(k * screen[i].f[0] + (1.0 - k) * cx * clip[i].f[3]);
    }
    return true;
}
}

Widescreen::Widescreen(const char* game)
    : supported_(std::strcmp(game, "tbg1") == 0 || std::strcmp(game, "tbg2") == 0), sequel_(std::strcmp(game, "tbg2") == 0) {}

void Widescreen::after_vu_run(qilin::rt::vu::Vu& vu, unsigned unit, uint32_t pc) {
    if (unit != 1) return;
    const unsigned distance = draw_distance_.load(std::memory_order_relaxed);
    if (sequel_) {
        const float f = factor();
        if (pc != 0 || (distance == 1 && f == 1.0f)) return;
        // Entry zero saves the main screen matrix in data qwords 0-3 for
        // later passes that restore it. Only update a matching saved copy.
        const bool cached = vu.mem && vu.mem_qwords >= 4 && std::memcmp(vu.mem, vu.vf + 1, 4 * sizeof(Vf)) == 0;
        bool changed = distance != 1 && extend_depth(vu.vf + 13, vu.vf + 1, distance, distance_logged_);
        bool panel = false;
        if (f != 1.0f) changed = widen_sequel(vu.vf + 1, vu.vf + 13, 1.0f / f, panel) || changed;
        // (a panel's view is drawn as at 4:3 and placed as 2D, with its scissor, in its 2D frame)
        vu1_flat_.store(panel, std::memory_order_relaxed);
        if (changed && cached) std::memcpy(vu.mem, vu.vf + 1, 4 * sizeof(Vf));
        return;
    }
    if (!supported_ || (pc != kTbg1ClipMatrixEntry && pc != kTbg1ViewportEntry)) return;
    if (pc == kTbg1ClipMatrixEntry) {
        // A new matrix, as the game made it. clip w = vf1.w x + vf2.w y + vf3.w z + vf4.w: none of x, y, z in it is a
        // parallel (2D) projection, the game's screen-space matrix (x row 1/320, -1: pixels to clip space) for its
        // HUD and menus.
        matrix_flat_ = vu.vf[1].f[3] == 0.0f && vu.vf[2].f[3] == 0.0f && vu.vf[3].f[3] == 0.0f;
        widened_ = false;
        if (distance != 1 && !matrix_flat_) extend_depth(vu.vf + 1, nullptr, distance, distance_logged_);
    } else {
        viewport_x_ = vu.vf[12].f[0];
    }
    // A view whose centre is off the screen's (the boarding view's panels: the full-screen scale with the centre at
    // x 1840 for the left panel, mirrored, and 2128 for the inside view; the GS scissor cuts each to its frame) is
    // drawn as at 4:3 and placed as 2D with its scissor, so it stays in its 2D frame. The game sets the viewport
    // and loads the matrix in either order, so both entries decide.
    const bool panel = !matrix_flat_ && std::abs(viewport_x_ - kTbg1ScreenCentre) > 0.5f;
    vu1_flat_.store(matrix_flat_ || panel, std::memory_order_relaxed);
    const float f = factor();
    const bool widen = !matrix_flat_ && !panel && f != 1.0f;
    if (widen && !widened_) {
        const float k = 1.0f / f;
        for (int r = 0; r < 4; ++r) {
            unwidened_[r] = vu.vf[r + 1].f[0];
            vu.vf[r + 1].f[0] *= k;
            widened_x_[r] = vu.vf[r + 1].f[0];
        }
        widened_ = true;
    } else if (!widen && widened_) {
        // (back as the game made it, if nothing has changed the row since)
        bool same = true;
        for (int r = 0; r < 4; ++r) same = same && vu.vf[r + 1].f[0] == widened_x_[r];
        if (same)
            for (int r = 0; r < 4; ++r) vu.vf[r + 1].f[0] = unwidened_[r];
        widened_ = false;
    }
}

bool Widescreen::sprite_keeps_shape(int32_t x0, int32_t x1, uint32_t /*fbp*/) const {
    // Window X in 12.4 after XYOFFSET: the screen is [0, 640). A sprite over all of it is a background or a fade.
    // tbg1 gives the last pixel's position as the right edge (639, not 640: its frame's first sprite, which clears Z
    // and draws the backdrop), so within a pixel of either edge counts as the edge.
    const int32_t lo = std::min(x0, x1), hi = std::max(x0, x1);
    return !(lo <= 16 && hi >= 639 * 16);
}

}  // namespace tokyobus
