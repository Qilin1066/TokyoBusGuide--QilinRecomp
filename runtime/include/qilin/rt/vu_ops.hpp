// The operations translated VU microcode calls (recomp/src/vu_lift.* writes the calls; docs/vu.md).
//
// Float model (docs/vu.md, "Arithmetic"): part D's vu_float.hpp (`vuf::`), the one core the EE's FPU, COP2 macro
// mode and the VU share: no infinities, NaNs or denormals, results truncated, the smaller addend aligned with its
// shifted-out bits dropped, overflow clamped to +-max with O, underflow to +-0 with U. This file maps its results to
// the VU's MAC/status/clip flags, and computes the EFU's functions (not in vu_float.hpp) in double.
//
// The upper ops take the destination by reference and read every operand before writing it, so it may alias them.
// Runtime code: no std::format here.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#include "qilin/rt/vu.hpp"
#include "qilin/rt/vu_float.hpp"

namespace qilin::rt::vu {

namespace fp {

// The arithmetic is part D's (vu_float.hpp, shared with the EE's FPU and COP2 macro mode); this adds what the VU's
// flags need from each result: bit 0 Z, 1 S, 2 U, 3 O (the MAC nibble order, for one component).
struct R {
    uint32_t v;
    uint32_t f;
};

QILIN_ALWAYS_INLINE bool is_zero(uint32_t a) { return vuf::is_zero(a); }

QILIN_ALWAYS_INLINE R flags(vuf::Res r) {
    return {r.v, (vuf::is_zero(r.v) ? 1u : 0u) | ((r.v >> 31) ? 2u : 0u) | ((r.flags & vuf::kU) ? 4u : 0u) |
                     ((r.flags & vuf::kO) ? 8u : 0u)};
}

QILIN_ALWAYS_INLINE R add(uint32_t a, uint32_t b) { return flags(vuf::add_inline(a, b)); }
QILIN_ALWAYS_INLINE R sub(uint32_t a, uint32_t b) { return flags(vuf::sub_inline(a, b)); }
QILIN_ALWAYS_INLINE R mul(uint32_t a, uint32_t b) { return flags(vuf::mul_inline(a, b)); }

// The value as a double (exact: exponent 255 included). For the EFU only.
QILIN_ALWAYS_INLINE double to_double(uint32_t a) {
    if (is_zero(a)) return (a >> 31) ? -0.0 : 0.0;
    const double m = std::ldexp(double((a & 0x7fffffu) | 0x800000u), static_cast<int>((a >> 23) & 0xff) - 150);
    return (a >> 31) ? -m : m;
}

// A double to the VU's format, rounded toward zero, clamped. For the EFU only.
inline R from_double(double x) {
    const uint32_t s = std::signbit(x) ? 0x80000000u : 0u;
    if (x == 0 || std::isnan(x)) return flags({s, 0});
    if (std::isinf(x)) return flags({s | vuf::kMax, vuf::kO});
    int e2;
    const double fr = std::frexp(std::fabs(x), &e2);           // [0.5, 1)
    const auto m = static_cast<uint32_t>(std::ldexp(fr, 24));  // truncates
    return flags(vuf::pack(s, e2 + 126, m));
}

// The divider: q = a / b, sqrt(|b|), a / sqrt(|b|), with its status I and D bits.
struct DivR {
    uint32_t v;
    uint32_t status;  // kStatusI / kStatusD
};
QILIN_ALWAYS_INLINE DivR divider(vuf::Res r) {
    return {r.v, ((r.flags & vuf::kI) ? kStatusI : 0u) | ((r.flags & vuf::kD) ? kStatusD : 0u)};
}
QILIN_ALWAYS_INLINE DivR div(uint32_t a, uint32_t b) { return divider(vuf::div(a, b)); }
QILIN_ALWAYS_INLINE DivR sqrt(uint32_t b) { return divider(vuf::sqrt(b)); }
QILIN_ALWAYS_INLINE DivR rsqrt(uint32_t a, uint32_t b) { return divider(vuf::rsqrt(a, b)); }

// Ordering for MAX/MINI: as signed magnitudes (-0 below +0; denormals keep their bits).
QILIN_ALWAYS_INLINE int64_t key(uint32_t a) { return vuf::bit_key(a); }

}  // namespace fp

namespace op {

QILIN_ALWAYS_INLINE Vf splat(uint32_t v) { return Vf{{v, v, v, v}}; }
QILIN_ALWAYS_INLINE Vf bc(const Vf& v, unsigned c) { return splat(v.u[c]); }

// The masked write of `r` into `d` (dest bits: x = 8 .. w = 1).
template <unsigned D>
QILIN_ALWAYS_INLINE void put(Vf& d, const Vf& r) {
    if constexpr ((D & 8) != 0) d.u[0] = r.u[0];
    if constexpr ((D & 4) != 0) d.u[1] = r.u[1];
    if constexpr ((D & 2) != 0) d.u[2] = r.u[2];
    if constexpr ((D & 1) != 0) d.u[3] = r.u[3];
}

// MAC and status from four component results (only those in D count).
template <unsigned D>
QILIN_ALWAYS_INLINE void set_flags(Vu& vu, const fp::R (&r)[4]) {
    uint32_t mac = 0;
    for (unsigned c = 0; c < 4; ++c) {
        if (((D >> (3 - c)) & 1) == 0) continue;
        const uint32_t f = r[c].f, bit = 1u << (3 - c);
        if (f & 1) mac |= bit;
        if (f & 2) mac |= bit << 4;
        if (f & 4) mac |= bit << 8;
        if (f & 8) mac |= bit << 12;
    }
    uint32_t st = 0;
    if (mac & 0x000f) st |= kStatusZ;
    if (mac & 0x00f0) st |= kStatusS;
    if (mac & 0x0f00) st |= kStatusU;
    if (mac & 0xf000) st |= kStatusO;
    vu.mac = mac;
    vu.status = (vu.status & ~0xfu) | st | (st << 6);
}

#define QILIN_VU_BINARY(name, expr)                                                   \
    template <unsigned D>                                                             \
    QILIN_ALWAYS_INLINE void name(Vu& vu, Vf& d, const Vf& a, const Vf& b) {          \
        fp::R r[4] = {};                                                              \
        for (unsigned c = 0; c < 4; ++c) {                                            \
            if (((D >> (3 - c)) & 1) == 0) continue; /* a component D leaves alone */ \
            const uint32_t x = a.u[c], y = b.u[c];                                    \
            r[c] = (expr);                                                            \
        }                                                                             \
        set_flags<D>(vu, r);                                                          \
        put<D>(d, Vf{{r[0].v, r[1].v, r[2].v, r[3].v}});                              \
    }
QILIN_VU_BINARY(add, fp::add(x, y))
QILIN_VU_BINARY(sub, fp::sub(x, y))
QILIN_VU_BINARY(mul, fp::mul(x, y))
#undef QILIN_VU_BINARY

// madd: d = acc + a*b; msub: d = acc - a*b (the product rounded first).
template <unsigned D>
QILIN_ALWAYS_INLINE void madd(Vu& vu, Vf& d, const Vf& acc, const Vf& a, const Vf& b) {
    fp::R r[4] = {};
    for (unsigned c = 0; c < 4; ++c) {
        if (((D >> (3 - c)) & 1) == 0) continue;  // a component D leaves alone: neither written nor flagged
        const fp::R p = fp::mul(a.u[c], b.u[c]);
        r[c] = fp::add(acc.u[c], p.v);
        r[c].f |= p.f & 8u;  // an overflowing product overflows the sum
    }
    set_flags<D>(vu, r);
    put<D>(d, Vf{{r[0].v, r[1].v, r[2].v, r[3].v}});
}
template <unsigned D>
QILIN_ALWAYS_INLINE void msub(Vu& vu, Vf& d, const Vf& acc, const Vf& a, const Vf& b) {
    fp::R r[4] = {};
    for (unsigned c = 0; c < 4; ++c) {
        if (((D >> (3 - c)) & 1) == 0) continue;  // a component D leaves alone: neither written nor flagged
        const fp::R p = fp::mul(a.u[c], b.u[c]);
        r[c] = fp::sub(acc.u[c], p.v);
        r[c].f |= p.f & 8u;
    }
    set_flags<D>(vu, r);
    put<D>(d, Vf{{r[0].v, r[1].v, r[2].v, r[3].v}});
}

// opmula.xyz acc, a, b: acc = (a.y*b.z, a.z*b.x, a.x*b.y); opmsub.xyz d, a, b: d = acc - that.
inline void opmula(Vu& vu, const Vf& a, const Vf& b) {
    const fp::R r[4] = {fp::mul(a.u[1], b.u[2]), fp::mul(a.u[2], b.u[0]), fp::mul(a.u[0], b.u[1]), {0, 0}};
    set_flags<0xe>(vu, r);
    put<0xe>(vu.acc, Vf{{r[0].v, r[1].v, r[2].v, 0}});
}
inline void opmsub(Vu& vu, Vf& d, const Vf& a, const Vf& b) {
    const Vf p{{a.u[1], a.u[2], a.u[0], 0}}, q{{b.u[2], b.u[0], b.u[1], 0}};
    msub<0xe>(vu, d, vu.acc, p, q);
}

template <unsigned D>
QILIN_ALWAYS_INLINE void max(Vf& d, const Vf& a, const Vf& b) {
    Vf r;
    for (unsigned c = 0; c < 4; ++c) r.u[c] = fp::key(a.u[c]) >= fp::key(b.u[c]) ? a.u[c] : b.u[c];
    put<D>(d, r);
}
template <unsigned D>
QILIN_ALWAYS_INLINE void mini(Vf& d, const Vf& a, const Vf& b) {
    Vf r;
    for (unsigned c = 0; c < 4; ++c) r.u[c] = fp::key(a.u[c]) <= fp::key(b.u[c]) ? a.u[c] : b.u[c];
    put<D>(d, r);
}
template <unsigned D>
QILIN_ALWAYS_INLINE void abs(Vf& d, const Vf& a) {
    put<D>(d, Vf{{a.u[0] & 0x7fffffffu, a.u[1] & 0x7fffffffu, a.u[2] & 0x7fffffffu, a.u[3] & 0x7fffffffu}});
}

// ftoiN: to fixed point with N fraction bits, toward zero, saturating. itofN: from it, toward zero.
template <unsigned D, int N>
QILIN_ALWAYS_INLINE void ftoi(Vf& d, const Vf& a) {
    put<D>(d, Vf{{vuf::to_int(a.u[0], N), vuf::to_int(a.u[1], N), vuf::to_int(a.u[2], N), vuf::to_int(a.u[3], N)}});
}
template <unsigned D, int N>
QILIN_ALWAYS_INLINE void itof(Vf& d, const Vf& a) {
    put<D>(d, Vf{{vuf::from_int(a.u[0], N), vuf::from_int(a.u[1], N), vuf::from_int(a.u[2], N), vuf::from_int(a.u[3], N)}});
}

// clipw.xyz a, b.w: six judgement bits (+x -x +y -y +z -z) shifted into the 24-bit clip flag.
inline void clip(Vu& vu, const Vf& a, uint32_t w) {
    const uint32_t wm = fp::is_zero(w) ? 0 : (w & 0x7fffffffu);
    uint32_t bits = 0;
    for (unsigned c = 0; c < 3; ++c) {
        const uint32_t x = a.u[c], xm = fp::is_zero(x) ? 0 : (x & 0x7fffffffu);
        if (xm > wm) bits |= (x >> 31) ? (2u << (2 * c)) : (1u << (2 * c));
    }
    vu.clip = ((vu.clip << 6) | bits) & 0xffffffu;
}

// --- Lower ops -------------------------------------------------------------------------------------------------

QILIN_ALWAYS_INLINE uint8_t* qw(Vu& vu, uint32_t qword) { return vu.mem + ((qword & (vu.mem_qwords - 1)) << 4); }

template <unsigned D>
QILIN_ALWAYS_INLINE void lq(Vu& vu, Vf& d, uint32_t qword) {
    Vf r;
    std::memcpy(&r, qw(vu, qword), 16);
    put<D>(d, r);
}
template <unsigned D>
QILIN_ALWAYS_INLINE void sq(Vu& vu, const Vf& s, uint32_t qword) {
    uint8_t* p = qw(vu, qword);
    Vf m;
    std::memcpy(&m, p, 16);
    put<D>(m, s);
    std::memcpy(p, &m, 16);
}
// ilw.dest: the low 16 bits of the first component in dest.
template <unsigned D>
QILIN_ALWAYS_INLINE uint16_t ilw(Vu& vu, uint32_t qword) {
    constexpr unsigned c = (D & 8) ? 0 : (D & 4) ? 1 : (D & 2) ? 2 : 3;
    uint16_t v;
    std::memcpy(&v, qw(vu, qword) + 4 * c, 2);
    return v;
}
// isw.dest: the VI zero-extended into each component in dest.
template <unsigned D>
QILIN_ALWAYS_INLINE void isw(Vu& vu, uint32_t qword, uint16_t v) {
    sq<D>(vu, splat(v), qword);
}

template <unsigned D>
QILIN_ALWAYS_INLINE void mr32(Vf& d, const Vf& s) {
    put<D>(d, Vf{{s.u[1], s.u[2], s.u[3], s.u[0]}});
}

// The divider's results reach Q (and the status I/D bits) when the translation commits them (docs/vu.md).
QILIN_ALWAYS_INLINE void commit_q(Vu& vu, fp::DivR r) {
    vu.q = r.v;
    vu.status = (vu.status & ~(kStatusI | kStatusD)) | r.status | (r.status << 6);
}

// The random number generator: R's 23-bit mantissa is a shift register (docs/vu.md: a stated reading).
QILIN_ALWAYS_INLINE void rnext(Vu& vu) {
    uint32_t x = vu.r & 0x7fffffu;
    const uint32_t bit = ((x >> 4) ^ (x >> 22)) & 1u;
    x = ((x << 1) | bit) & 0x7fffffu;
    vu.r = 0x3f800000u | x;
}

// The EFU (P). Computed in double and rounded toward zero (docs/vu.md: the hardware's own approximations are not
// reproduced bit for bit).
namespace efu {
inline uint32_t esadd(const Vf& s) {
    const double x = fp::to_double(s.u[0]), y = fp::to_double(s.u[1]), z = fp::to_double(s.u[2]);
    return fp::from_double(x * x + y * y + z * z).v;
}
inline uint32_t ersadd(const Vf& s) { return fp::from_double(1.0 / fp::to_double(esadd(s))).v; }
inline uint32_t eleng(const Vf& s) { return fp::from_double(std::sqrt(fp::to_double(esadd(s)))).v; }
inline uint32_t erleng(const Vf& s) { return fp::from_double(1.0 / std::sqrt(fp::to_double(esadd(s)))).v; }
inline uint32_t eatanxy(const Vf& s) {
    return fp::from_double(std::atan2(fp::to_double(s.u[1]), fp::to_double(s.u[0]))).v;
}
inline uint32_t eatanxz(const Vf& s) {
    return fp::from_double(std::atan2(fp::to_double(s.u[2]), fp::to_double(s.u[0]))).v;
}
inline uint32_t esum(const Vf& s) {
    return fp::from_double(fp::to_double(s.u[0]) + fp::to_double(s.u[1]) + fp::to_double(s.u[2]) +
                           fp::to_double(s.u[3]))
        .v;
}
inline uint32_t esqrt(uint32_t a) { return fp::from_double(std::sqrt(std::fabs(fp::to_double(a)))).v; }
inline uint32_t ersqrt(uint32_t a) { return fp::from_double(1.0 / std::sqrt(std::fabs(fp::to_double(a)))).v; }
inline uint32_t ercpr(uint32_t a) { return fp::from_double(1.0 / fp::to_double(a)).v; }
inline uint32_t esin(uint32_t a) { return fp::from_double(std::sin(fp::to_double(a))).v; }
inline uint32_t eatan(uint32_t a) { return fp::from_double(std::atan(fp::to_double(a))).v; }
inline uint32_t eexp(uint32_t a) { return fp::from_double(std::exp(-fp::to_double(a))).v; }
}  // namespace efu

}  // namespace op

}  // namespace qilin::rt::vu
