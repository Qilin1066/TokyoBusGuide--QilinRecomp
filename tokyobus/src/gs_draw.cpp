// Drawing: primitive assembly, rasterisation and the pixel pipeline, into local memory (docs/gs.md, "Drawing").
#include <algorithm>
#include <cmath>
#include <cstring>

#include "gs.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {

using namespace gs;

namespace {

constexpr uint32_t bits(uint64_t v, unsigned lo, unsigned n) {
    return static_cast<uint32_t>((v >> lo) & ((uint64_t(1) << n) - 1));
}

inline uint32_t rgba(uint32_t r, uint32_t g, uint32_t b, uint32_t a) { return r | g << 8 | b << 16 | a << 24; }

inline uint32_t expand16(uint32_t p, uint32_t ta0, uint32_t ta1, bool aem) {
    uint32_t r = (p & 0x1F) << 3, g = ((p >> 5) & 0x1F) << 3, b = ((p >> 10) & 0x1F) << 3;
    uint32_t a = (p & 0x8000) ? ta1 : ((aem && (p & 0x7FFF) == 0) ? 0 : ta0);
    return rgba(r, g, b, a);
}

inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

// Page geometry of a format: width, height (pixels), and whether its buffer width counts in 128s.
void page_geometry(uint32_t psm, uint32_t& pw, uint32_t& ph, bool& wide) {
    wide = false;
    switch (psm_bits(psm)) {
    case 32: case 24: pw = 64; ph = 32; break;
    case 16: pw = 64; ph = 64; break;
    case 8: pw = 128; ph = 64; wide = psm == PSMT8; if (psm == PSMT8H) { pw = 64; ph = 32; } break;
    default: pw = 128; ph = 128; wide = psm == PSMT4; if (psm != PSMT4) { pw = 64; ph = 32; } break;
    }
}

}  // namespace

struct Gs::Texture {
    uint64_t key = 0, texa = 0, clut_gen = 0, built = 0;
    uint32_t w = 0, h = 0, page_first = 0, page_count = 0;
    std::vector<uint32_t> texels;  // RGBA8 (alpha as the GS's: 0x80 is 1.0)
};

Gs::Gs() : mem_(std::make_unique<LocalMemory>()) {}
Gs::~Gs() = default;

struct Gs::DrawState {
    unsigned type = 0;
    bool iip = false, tme = false, fge = false, abe = false, fst = false;
    uint32_t fbp = 0, fbw = 0, fpsm = 0, fbmsk = 0, zbp = 0, zpsm = 0;
    bool zmsk = false;
    bool ate = false, date = false, datm = false, zte = false;
    uint32_t atst = 0, aref = 0, afail = 0, ztst = 0;
    uint32_t sa = 0, sb = 0, sc = 0, sd = 0, fix = 0;
    int scx0 = 0, scx1 = 0, scy0 = 0, scy1 = 0;
    bool fba = false, colclamp = true, pabe = false, dthe = false;
    int dimx[4][4] = {};
    uint32_t scanmsk = 0, fogcol = 0, zmax = 0;
    // Texture
    const Texture* tex = nullptr;
    uint32_t tfx = 0, wms = 0, wmt = 0, minu = 0, maxu = 0, minv = 0, maxv = 0;
    bool tcc = false, mag_linear = false, min_linear = false, lcm = false;
    int l = 0;
    float k = 0;
};

void Gs::setup_draw(DrawState& d) const {
    uint64_t attr = prmodecont_ ? prim_ : prmode_;
    d.type = prim_ & 7;
    d.iip = bits(attr, 3, 1);
    d.tme = bits(attr, 4, 1);
    d.fge = bits(attr, 5, 1);
    d.abe = bits(attr, 6, 1);
    d.fst = bits(attr, 8, 1);
    const Context& c = ctx_[bits(attr, 9, 1)];
    d.fbp = bits(c.frame, 0, 9) * 32;
    d.fbw = bits(c.frame, 16, 6);
    d.fpsm = bits(c.frame, 24, 6);
    d.fbmsk = bits(c.frame, 32, 32);
    if (!psm_valid(d.fpsm) || psm_bits(d.fpsm) < 16) qilin::rt::fatal("GS: frame buffer in pixel format 0x%02x", d.fpsm);
    d.zbp = bits(c.zbuf, 0, 9) * 32;
    d.zpsm = bits(c.zbuf, 24, 4) | 0x30;
    d.zmsk = bits(c.zbuf, 32, 1);
    if (!psm_valid(d.zpsm)) qilin::rt::fatal("GS: Z buffer in pixel format 0x%02x", d.zpsm);
    d.zmax = d.zpsm == PSMZ32 ? 0xFFFFFFFFu : d.zpsm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
    d.ate = bits(c.test, 0, 1);
    d.atst = bits(c.test, 1, 3);
    d.aref = bits(c.test, 4, 8);
    d.afail = bits(c.test, 12, 2);
    d.date = bits(c.test, 14, 1);
    d.datm = bits(c.test, 15, 1);
    d.zte = bits(c.test, 16, 1);
    d.ztst = bits(c.test, 17, 2);
    d.sa = bits(c.alpha, 0, 2);
    d.sb = bits(c.alpha, 2, 2);
    d.sc = bits(c.alpha, 4, 2);
    d.sd = bits(c.alpha, 6, 2);
    d.fix = bits(c.alpha, 32, 8);
    const uint64_t scissor = draw_scissor_ ? *draw_scissor_ : c.scissor;  // (widescreen's placed scissor)
    d.scx0 = static_cast<int>(bits(scissor, 0, 11));
    d.scx1 = static_cast<int>(bits(scissor, 16, 11));
    d.scy0 = static_cast<int>(bits(scissor, 32, 11));
    d.scy1 = static_cast<int>(bits(scissor, 48, 11));
    d.fba = c.fba & 1;
    d.colclamp = colclamp_ & 1;
    d.pabe = pabe_ & 1;
    d.dthe = (dthe_ & 1) && options.dither && psm_bits(d.fpsm) == 16;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            int v = static_cast<int>(bits(dimx_, y * 16 + x * 4, 3));
            d.dimx[y][x] = v >= 4 ? v - 8 : v;
        }
    d.scanmsk = static_cast<uint32_t>(scanmsk_);
    d.fogcol = static_cast<uint32_t>(fogcol_ & 0xFFFFFF);
    if (d.tme) {
        d.tfx = bits(c.tex0, 35, 2);
        d.tcc = bits(c.tex0, 34, 1);
        d.wms = bits(c.clamp, 0, 2);
        d.wmt = bits(c.clamp, 2, 2);
        d.minu = bits(c.clamp, 4, 10);
        d.maxu = bits(c.clamp, 14, 10);
        d.minv = bits(c.clamp, 24, 10);
        d.maxv = bits(c.clamp, 34, 10);
        d.lcm = bits(c.tex1, 0, 1);
        d.mag_linear = options.bilinear && bits(c.tex1, 5, 1);
        d.min_linear = options.bilinear && mmin_linear(c.tex1);
        d.l = static_cast<int>(bits(c.tex1, 19, 2));
        int k = static_cast<int>(bits(c.tex1, 32, 12));
        if (k & 0x800) k -= 0x1000;
        d.k = static_cast<float>(k) / 16.0f;
    }
}

// ---- Texture cache --------------------------------------------------------------------------------------------

const Gs::Texture& Gs::texture(const DrawState& d) {
    unsigned ci = bits(prmodecont_ ? prim_ : prmode_, 9, 1);
    uint64_t tex0 = ctx_[ci].tex0;
    uint32_t tbp = bits(tex0, 0, 14), tbw = bits(tex0, 14, 6), psm = bits(tex0, 20, 6);
    uint32_t tw = bits(tex0, 26, 4), th = bits(tex0, 30, 4);
    uint32_t cpsm = bits(tex0, 51, 4), csa = bits(tex0, 56, 5);
    (void)d;
    if (!psm_valid(psm)) qilin::rt::fatal("GS: texture in pixel format 0x%02x", psm);
    if (tw > 10 || th > 10) qilin::rt::fatal("GS: texture size 2^%u x 2^%u", tw, th);
    bool indexed = psm_bits(psm) <= 8;
    uint64_t key = tex0 & ((uint64_t(1) << 34) - 1);
    if (indexed) key |= (tex0 & (uint64_t(0x3FF) << 51));
    uint64_t texa = (psm_bits(psm) <= 24 && psm_bits(psm) != 8 && psm_bits(psm) != 4) || (indexed && cpsm != PSMCT32)
                        ? (texa_ & 0xFF000080FFull) : 0;
    uint64_t cg = indexed ? clut_gen_ : 0;

    for (auto& t : textures_) {
        if (t->key != key || t->texa != texa || t->clut_gen != cg) continue;
        bool valid = true;
        for (uint32_t p = 0; p < t->page_count && valid; ++p)
            valid = mem_->page_stamp[(t->page_first + p) & 511] <= t->built;
        if (valid) return *t;
        t->key = ~uint64_t(0);  // stale: rebuilt below
    }

    ++stats.tex_decodes;
    std::unique_ptr<Texture>* slot = nullptr;
    for (auto& t : textures_)
        if (t->key == ~uint64_t(0)) { slot = &t; break; }
    if (!slot) {
        if (textures_.size() >= 256) textures_.erase(textures_.begin());
        textures_.push_back(std::make_unique<Texture>());
        slot = &textures_.back();
    }
    Texture& t = **slot;
    t.key = key;
    t.texa = texa;
    t.clut_gen = cg;
    t.w = 1u << tw;
    t.h = 1u << th;
    t.built = mem_->stamp;
    ++mem_->stamp;
    uint32_t pw, ph;
    bool wide;
    page_geometry(psm, pw, ph, wide);
    uint32_t ppr = wide ? std::max<uint32_t>(1, tbw >> 1) : std::max<uint32_t>(1, tbw);
    uint32_t rows = (t.h + ph - 1) / ph, cols = (t.w + pw - 1) / pw;
    t.page_first = tbp / 32;
    t.page_count = std::min<uint32_t>(512, (rows - 1) * ppr + std::max(cols, ppr) + 1);
    t.texels.resize(size_t(t.w) * t.h);

    uint32_t ta0 = bits(texa_, 0, 8), ta1 = bits(texa_, 32, 8);
    bool aem = bits(texa_, 15, 1);
    auto clut = [&](uint32_t i) -> uint32_t {
        if (cpsm == PSMCT32) {
            uint32_t idx = psm_bits(psm) == 4 ? (csa * 16 + i) & 255 : i;
            return clut_[idx] | uint32_t(clut_[256 + idx]) << 16;
        }
        return expand16(clut_[(csa * 16 + i) & 511], ta0, ta1, aem);
    };
    for (uint32_t y = 0; y < t.h; ++y)
        for (uint32_t x = 0; x < t.w; ++x) {
            uint32_t p = mem_->read(psm, tbp, tbw, x & 2047, y & 2047), c;
            switch (psm) {
            case PSMCT32: case PSMZ32: c = p; break;
            case PSMCT24: case PSMZ24: c = p | ((aem && p == 0) ? 0 : ta0) << 24; break;
            case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: c = expand16(p, ta0, ta1, aem); break;
            default: c = clut(p); break;
            }
            t.texels[size_t(y) * t.w + x] = c;
        }
    return t;
}

// ---- Primitives -----------------------------------------------------------------------------------------------

void Gs::draw_queued(const Vertex* v) {
    DrawState d;
    setup_draw(d);
    if (d.tme) d.tex = &texture(d);
    ++mem_->stamp;
    ++stats.prims;
    switch (d.type) {
    case 0: draw_point(d, v[0]); break;
    case 1: case 2: draw_line(d, v[0], v[1]); break;
    case 3: case 4: case 5: draw_triangle(d, v[0], v[1], v[2]); break;
    case 6: draw_sprite(d, v[0], v[1]); break;
    default: break;
    }
}

namespace {

struct Attr {
    double z;
    float r, g, b, a, f, s, t, q, u, v;
};

Attr attr_of(const Gs::Vertex& v) {
    return {double(v.z), float(v.r), float(v.g), float(v.b), float(v.a), float(v.f),
            v.s, v.t, v.q, float(v.u) / 16.0f, float(v.v) / 16.0f};
}

Attr lerp3(const Attr& a, const Attr& b, const Attr& c, double l0, double l1, double l2) {
    auto m = [&](float x, float y, float z) { return float(x * l0 + y * l1 + z * l2); };
    return {a.z * l0 + b.z * l1 + c.z * l2, m(a.r, b.r, c.r), m(a.g, b.g, c.g), m(a.b, b.b, c.b), m(a.a, b.a, c.a),
            m(a.f, b.f, c.f), m(a.s, b.s, c.s), m(a.t, b.t, c.t), m(a.q, b.q, c.q), m(a.u, b.u, c.u),
            m(a.v, b.v, c.v)};
}

}  // namespace

// Texture coordinates of an interpolated vertex, in texels.
static inline void texcoord(const Gs::Texture* t, bool fst, const Attr& at, float& u, float& v) {
    if (!t) { u = v = 0; return; }
    if (fst) {
        u = at.u;
        v = at.v;
    } else {
        float q = at.q != 0 ? at.q : 1e-20f;
        u = at.s / q * float(t->w);
        v = at.t / q * float(t->h);
    }
}

void Gs::draw_point(const DrawState& d, const Vertex& v) {
    int x = (v.x + 8) >> 4, y = (v.y + 8) >> 4;
    if (x < d.scx0 || x > d.scx1 || y < d.scy0 || y > d.scy1) return;
    Attr a = attr_of(v);
    float u, tv;
    texcoord(d.tex, d.fst, a, u, tv);
    fragment(d, x, y, v.z, v.r, v.g, v.b, v.a, u, tv, v.f, d.fst ? 1.0f : v.q);
}

void Gs::draw_line(const DrawState& d, const Vertex& p0, const Vertex& p1) {
    int x0 = (p0.x + 8) >> 4, y0 = (p0.y + 8) >> 4, x1 = (p1.x + 8) >> 4, y1 = (p1.y + 8) >> 4;
    int dx = x1 - x0, dy = y1 - y0;
    int n = std::max(std::abs(dx), std::abs(dy));
    Attr a0 = attr_of(p0), a1 = attr_of(p1);
    for (int i = 0; i < n; ++i) {  // the last pixel isn't drawn (strips would draw it twice)
        double t = n ? double(i) / n : 0.0;
        int x = x0 + static_cast<int>(std::lround(double(dx) * t));
        int y = y0 + static_cast<int>(std::lround(double(dy) * t));
        if (x < d.scx0 || x > d.scx1 || y < d.scy0 || y > d.scy1) continue;
        Attr a = lerp3(a0, a1, a1, 1 - t, t, 0);
        if (!d.iip) { a.r = a1.r; a.g = a1.g; a.b = a1.b; a.a = a1.a; }
        float u, v;
        texcoord(d.tex, d.fst, a, u, v);
        uint32_t z = static_cast<uint32_t>(std::min<double>(a.z, 4294967295.0));
        fragment(d, x, y, z, int(a.r), int(a.g), int(a.b), int(a.a), u, v, int(a.f), d.fst ? 1.0f : a.q);
    }
}

void Gs::draw_triangle(const DrawState& d, const Vertex& v0, const Vertex& v1, const Vertex& v2) {
    auto edge = [](const Vertex& a, const Vertex& b, int64_t px, int64_t py) {
        return int64_t(b.x - a.x) * (py - a.y) - int64_t(b.y - a.y) * (px - a.x);
    };
    const Vertex* p[3] = {&v0, &v1, &v2};
    int64_t area = edge(v0, v1, v2.x, v2.y);
    if (area == 0) return;
    if (area < 0) { std::swap(p[1], p[2]); area = -area; }
    const Vertex &a = *p[0], &b = *p[1], &c = *p[2];
    int minx = std::max(d.scx0, (std::min({a.x, b.x, c.x}) + 15) >> 4);
    int maxx = std::min(d.scx1, std::max({a.x, b.x, c.x}) >> 4);
    int miny = std::max(d.scy0, (std::min({a.y, b.y, c.y}) + 15) >> 4);
    int maxy = std::min(d.scy1, std::max({a.y, b.y, c.y}) >> 4);
    if (minx > maxx || miny > maxy) return;
    // Top-left rule: a pixel exactly on an edge belongs to it only when the edge is a top or left one.
    auto tl = [](const Vertex& s, const Vertex& e) { int dy = e.y - s.y; return dy < 0 || (dy == 0 && e.x > s.x); };
    int64_t bias0 = tl(b, c) ? 0 : -1, bias1 = tl(c, a) ? 0 : -1, bias2 = tl(a, b) ? 0 : -1;
    Attr A = attr_of(a), B = attr_of(b), C = attr_of(c);
    if (!d.iip) {  // flat: the last vertex's colour
        Attr last = attr_of(v2);
        for (Attr* t : {&A, &B, &C}) { t->r = last.r; t->g = last.g; t->b = last.b; t->a = last.a; }
    }
    double inv = 1.0 / double(area);
    for (int y = miny; y <= maxy; ++y) {
        int64_t py = int64_t(y) << 4;
        for (int x = minx; x <= maxx; ++x) {
            int64_t px = int64_t(x) << 4;
            int64_t w0 = edge(b, c, px, py), w1 = edge(c, a, px, py), w2 = edge(a, b, px, py);
            if (w0 + bias0 < 0 || w1 + bias1 < 0 || w2 + bias2 < 0) continue;
            Attr at = lerp3(A, B, C, double(w0) * inv, double(w1) * inv, double(w2) * inv);
            float u, v;
            texcoord(d.tex, d.fst, at, u, v);
            uint32_t z = static_cast<uint32_t>(std::clamp(at.z, 0.0, 4294967295.0));
            fragment(d, x, y, z, int(at.r + 0.5f), int(at.g + 0.5f), int(at.b + 0.5f), int(at.a + 0.5f), u, v,
                     int(at.f + 0.5f), d.fst ? 1.0f : at.q);
        }
    }
}

void Gs::draw_sprite(const DrawState& d, const Vertex& v0, const Vertex& v1) {
    const int32_t x0 = v0.x, x1 = v1.x;
    Attr a0 = attr_of(v0), a1 = attr_of(v1);
    int lx = std::min(x0, x1), hx = std::max(x0, x1), ly = std::min(v0.y, v1.y), hy = std::max(v0.y, v1.y);
    int minx = std::max(d.scx0, (lx + 15) >> 4), maxx = std::min(d.scx1, ((hx + 15) >> 4) - 1);
    int miny = std::max(d.scy0, (ly + 15) >> 4), maxy = std::min(d.scy1, ((hy + 15) >> 4) - 1);
    float dxs = float(x1 - x0), dys = float(v1.y - v0.y);
    for (int y = miny; y <= maxy; ++y) {
        float ty = dys != 0 ? (float(y * 16) - float(v0.y)) / dys : 0;
        for (int x = minx; x <= maxx; ++x) {
            float tx = dxs != 0 ? (float(x * 16) - float(x0)) / dxs : 0;
            Attr at = a1;
            at.u = a0.u + (a1.u - a0.u) * tx;
            at.s = a0.s + (a1.s - a0.s) * tx;
            at.v = a0.v + (a1.v - a0.v) * ty;
            at.t = a0.t + (a1.t - a0.t) * ty;
            float u, v;
            texcoord(d.tex, d.fst, at, u, v);
            fragment(d, x, y, v1.z, v1.r, v1.g, v1.b, v1.a, u, v, v1.f, d.fst ? 1.0f : at.q);
        }
    }
}

// ---- The pixel pipeline ---------------------------------------------------------------------------------------

namespace {

int wrap(int i, uint32_t mode, uint32_t size, uint32_t mn, uint32_t mx) {
    switch (mode) {
    case 0: i &= int(size) - 1; break;
    case 1: i = std::clamp(i, 0, int(size) - 1); break;
    case 2: i = std::clamp(i, int(mn), int(mx)); break;
    default: i = (i & int(mn)) | int(mx); break;
    }
    return std::clamp(i, 0, int(size) - 1);
}

// A texel coordinate floored to an int. Q 0 (or nearly) puts S/Q out of int's range, and converting such a float (or
// a NaN) is undefined behaviour: held to +-2^24, far outside any texture, which the wrap modes then bring in.
int texel_floor(float f) {
    constexpr float kLimit = 16777216.0f;
    if (!(f >= -kLimit)) return std::isnan(f) ? 0 : -16777216;
    if (f > kLimit) return 16777216;
    return static_cast<int>(std::floor(f));
}

}  // namespace

void Gs::fragment(const DrawState& d, int x, int y, uint32_t z, int r, int g, int b, int a, float u, float v,
                  int fog, float q) {
    if ((d.scanmsk == 2 && (y & 1)) || (d.scanmsk == 3 && !(y & 1))) return;
    ++stats.pixels;

    // Texture.
    if (d.tex) {
        const Texture& t = *d.tex;
        bool linear = d.mag_linear;
        if (d.mag_linear != d.min_linear) {
            float lod = d.k;
            if (!d.lcm) {
                lod = std::log2(1.0f / std::max(std::fabs(q), 1e-20f)) * float(1 << d.l) + d.k;
            }
            linear = lod <= 0 ? d.mag_linear : d.min_linear;
        }
        uint32_t c;
        auto at = [&](int ix, int iy) {
            return t.texels[size_t(wrap(iy, d.wmt, t.h, d.minv, d.maxv)) * t.w + wrap(ix, d.wms, t.w, d.minu, d.maxu)];
        };
        if (!linear) {
            // (A hair on: interpolated, a texel's first pixel can come out just before it, prim.frag.)
            c = at(texel_floor(u + 1.0f / 512), texel_floor(v + 1.0f / 512));
        } else {
            float fu = u - 0.5f, fv = v - 0.5f;
            int iu = texel_floor(fu), iv = texel_floor(fv);
            float au = fu - float(iu), av = fv - float(iv);
            if (!(au >= 0.0f && au <= 1.0f)) au = 0.0f;  // (held or NaN coordinates: no weights out of range)
            if (!(av >= 0.0f && av <= 1.0f)) av = 0.0f;
            uint32_t c00 = at(iu, iv), c10 = at(iu + 1, iv), c01 = at(iu, iv + 1), c11 = at(iu + 1, iv + 1);
            c = 0;
            for (int s = 0; s < 32; s += 8) {
                float top = float((c00 >> s) & 255) * (1 - au) + float((c10 >> s) & 255) * au;
                float bot = float((c01 >> s) & 255) * (1 - au) + float((c11 >> s) & 255) * au;
                c |= uint32_t(top * (1 - av) + bot * av + 0.5f) << s;
            }
        }
        int tr = c & 255, tg = (c >> 8) & 255, tb = (c >> 16) & 255, ta = c >> 24;
        switch (d.tfx) {
        case 0:
            r = clamp255((r * tr) >> 7); g = clamp255((g * tg) >> 7); b = clamp255((b * tb) >> 7);
            if (d.tcc) a = clamp255((a * ta) >> 7);
            break;
        case 1:
            r = tr; g = tg; b = tb;
            if (d.tcc) a = ta;
            break;
        case 2:
            r = clamp255(((r * tr) >> 7) + a); g = clamp255(((g * tg) >> 7) + a); b = clamp255(((b * tb) >> 7) + a);
            if (d.tcc) a = clamp255(ta + a);
            break;
        default:
            r = clamp255(((r * tr) >> 7) + a); g = clamp255(((g * tg) >> 7) + a); b = clamp255(((b * tb) >> 7) + a);
            if (d.tcc) a = ta;
            break;
        }
    }

    // Fog.
    if (d.fge) {
        int f = std::clamp(fog, 0, 255);
        r = (f * r + (255 - f) * int(d.fogcol & 255)) >> 8;
        g = (f * g + (255 - f) * int((d.fogcol >> 8) & 255)) >> 8;
        b = (f * b + (255 - f) * int((d.fogcol >> 16) & 255)) >> 8;
    }

    // Alpha test.
    bool write_fb = true, write_z = !d.zmsk, write_alpha = true;
    if (d.ate) {
        bool pass;
        uint32_t ua = static_cast<uint32_t>(a);
        switch (d.atst) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = ua < d.aref; break;
        case 3: pass = ua <= d.aref; break;
        case 4: pass = ua == d.aref; break;
        case 5: pass = ua >= d.aref; break;
        case 6: pass = ua > d.aref; break;
        default: pass = ua != d.aref; break;
        }
        if (!pass) {
            switch (d.afail) {
            case 0: return;
            case 1: write_z = false; break;
            case 2: write_fb = false; break;
            default: write_z = false; write_alpha = false; break;
            }
        }
    }

    uint32_t ux = static_cast<uint32_t>(x) & 2047, uy = static_cast<uint32_t>(y) & 2047;
    unsigned fbits = psm_bits(d.fpsm);
    uint32_t dst = mem_->read(d.fpsm, d.fbp, d.fbw, ux, uy);

    // Destination alpha test.
    if (d.date && fbits != 24) {
        bool bit = fbits == 16 ? (dst & 0x8000) != 0 : (dst >> 31) != 0;
        if (bit != d.datm) return;
    }

    // Depth test.
    if (d.zte) {
        uint32_t zc = std::min(z, d.zmax);
        uint32_t zd = mem_->read(d.zpsm, d.zbp, d.fbw, ux, uy);
        bool pass;
        switch (d.ztst) {
        case 0: pass = false; break;
        case 1: pass = true; break;
        case 2: pass = zc >= zd; break;
        default: pass = zc > zd; break;
        }
        if (!pass) return;
        if (write_z) mem_->write(d.zpsm, d.zbp, d.fbw, ux, uy, zc);
    } else if (write_z) {
        mem_->write(d.zpsm, d.zbp, d.fbw, ux, uy, std::min(z, d.zmax));
    }
    if (!write_fb) return;

    // The destination's colour.
    int dr, dg, db, da;
    if (fbits == 16) {
        dr = int((dst & 0x1F) << 3); dg = int(((dst >> 5) & 0x1F) << 3); db = int(((dst >> 10) & 0x1F) << 3);
        da = (dst & 0x8000) ? 0x80 : 0;
    } else {
        dr = int(dst & 255); dg = int((dst >> 8) & 255); db = int((dst >> 16) & 255);
        da = fbits == 24 ? 0x80 : int(dst >> 24);
    }

    // Blending: ((A - B) * C >> 7) + D.
    if (d.abe && !(d.pabe && a < 0x80)) {
        int cs[3] = {r, g, b}, cd[3] = {dr, dg, db}, out[3];
        int cc = d.sc == 0 ? a : d.sc == 1 ? da : int(d.fix);
        for (int i = 0; i < 3; ++i) {
            int va = d.sa == 0 ? cs[i] : d.sa == 1 ? cd[i] : 0;
            int vb = d.sb == 0 ? cs[i] : d.sb == 1 ? cd[i] : 0;
            int vd = d.sd == 0 ? cs[i] : d.sd == 1 ? cd[i] : 0;
            out[i] = (((va - vb) * cc) >> 7) + vd;
        }
        r = out[0]; g = out[1]; b = out[2];
    }
    if (d.dthe) {
        int dm = d.dimx[y & 3][x & 3];
        r += dm; g += dm; b += dm;
    }
    if (d.colclamp) { r = clamp255(r); g = clamp255(g); b = clamp255(b); }
    else { r &= 255; g &= 255; b &= 255; }
    int oa = a & 255;
    if (d.fba) oa |= 0x80;

    uint32_t mask = ~d.fbmsk;
    if (fbits == 16) {
        uint32_t px = uint32_t(r >> 3) | uint32_t(g >> 3) << 5 | uint32_t(b >> 3) << 10 | uint32_t(oa >> 7) << 15;
        uint32_t m = ((mask >> 3) & 0x1F) | ((mask >> 11) & 0x1F) << 5 | ((mask >> 19) & 0x1F) << 10 |
                     ((mask >> 31) & 1) << 15;
        if (!write_alpha) m &= 0x7FFF;
        mem_->write(d.fpsm, d.fbp, d.fbw, ux, uy, px, m);
    } else {
        uint32_t px = rgba(uint32_t(r), uint32_t(g), uint32_t(b), uint32_t(oa));
        if (!write_alpha || fbits == 24) mask &= 0xFFFFFF;
        mem_->write(d.fpsm, d.fbp, d.fbw, ux, uy, px, mask);
    }
}

}  // namespace tokyobus
