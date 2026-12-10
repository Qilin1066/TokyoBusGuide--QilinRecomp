// The operations translated VU microcode calls (recomp/src/vu_lift.* writes the calls; docs/vu.md).
//
// Float model (docs/vu.md, "Arithmetic"): part D's vu_float.hpp (`vuf::`), the one core the EE's FPU, COP2 macro
// mode and the VU share: no infinities, NaNs or denormals, results truncated, the smaller addend aligned with its
// shifted-out bits dropped, overflow clamped to +-max with O, underflow to +-0 with U. This file maps its results to
// the VU's MAC/status/clip flags, and computes the EFU's functions (not in vu_float.hpp) in double.
//
// Translated code keeps the VU's registers in locals (docs/vu.md, "Registers in locals"): the ops take registers by
// value (op::V) and return the result, which the caller writes through put<D> (the dest mask).
// Runtime code: no std::format here.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>

#include "qilin/rt/vu.hpp"
#include "qilin/rt/vu_fast.hpp"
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

// A VF register (or ACC) as translated code holds it: in a local of the program's function (docs/vu.md, "Registers
// in locals"), by value. An SSE2 register on x86-64; elsewhere (ARM64 included) the four words, which the compiler
// keeps in registers just the same. Every op below takes and returns values: nothing goes through memory but the
// VU's data memory itself.
using V = vuf::fast::Reg;

// Lanes (x = 1 .. w = 8, a movemask's order) to the MAC's order (x = 8 .. w = 1); the same map backwards.
inline constexpr uint8_t kMacOrder[16] = {0x0, 0x8, 0x4, 0xc, 0x2, 0xa, 0x6, 0xe, 0x1, 0x9, 0x5, 0xd, 0x3, 0xb, 0x7, 0xf};

#if defined(QILIN_VU_FAST_SSE2)

QILIN_ALWAYS_INLINE V load(const Vf& v) { return _mm_load_si128(reinterpret_cast<const __m128i*>(v.u)); }
QILIN_ALWAYS_INLINE void store(Vf& d, V v) { _mm_store_si128(reinterpret_cast<__m128i*>(d.u), v); }
QILIN_ALWAYS_INLINE Vf to_vf(V v) {
    Vf r;
    store(r, v);
    return r;
}
QILIN_ALWAYS_INLINE V splat(uint32_t x) { return _mm_set1_epi32(static_cast<int>(x)); }
// Component C (0 = x .. 3 = w) in every lane.
template <unsigned C>
QILIN_ALWAYS_INLINE V bc(V v) {
    return _mm_shuffle_epi32(v, static_cast<int>((C & 3u) * 0x55u));
}
// Component C's bits.
template <unsigned C>
QILIN_ALWAYS_INLINE uint32_t lane(V v) {
    if constexpr ((C & 3u) == 0) {
        return static_cast<uint32_t>(_mm_cvtsi128_si32(v));
    } else {
        return static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_shuffle_epi32(v, static_cast<int>((C & 3u) * 0x55u))));
    }
}
QILIN_ALWAYS_INLINE V select(__m128i m, V yes, V no) { return _mm_or_si128(_mm_and_si128(m, yes), _mm_andnot_si128(m, no)); }

// The masked write: d with its components in D (x = 8 .. w = 1) from r.
template <unsigned D>
QILIN_ALWAYS_INLINE V put(V d, V r) {
    if constexpr ((D & 0xf) == 0xf) {
        (void)d;
        return r;
    } else if constexpr ((D & 0xf) == 0) {
        (void)r;
        return d;
    } else {
        return select(_mm_set_epi32((D & 1) ? -1 : 0, (D & 2) ? -1 : 0, (D & 4) ? -1 : 0, (D & 8) ? -1 : 0), r, d);
    }
}

// (y, z, w, x), and the two orders opmula/opmsub take their operands in: (y, z, x, -) and (z, x, y, -).
QILIN_ALWAYS_INLINE V mr32(V s) { return _mm_shuffle_epi32(s, _MM_SHUFFLE(0, 3, 2, 1)); }
QILIN_ALWAYS_INLINE V yzx(V s) { return _mm_shuffle_epi32(s, _MM_SHUFFLE(3, 0, 2, 1)); }
QILIN_ALWAYS_INLINE V zxy(V s) { return _mm_shuffle_epi32(s, _MM_SHUFFLE(3, 1, 0, 2)); }

QILIN_ALWAYS_INLINE V abs(V a) { return _mm_and_si128(a, _mm_set1_epi32(0x7fffffff)); }

// MAX/MINI's order: the bits as sign-magnitude integers (vuf::bit_key: -0 below +0), as a signed 32-bit order.
QILIN_ALWAYS_INLINE __m128i order_key(V x) {
    return _mm_xor_si128(x, _mm_and_si128(_mm_srai_epi32(x, 31), _mm_set1_epi32(0x7fffffff)));
}
QILIN_ALWAYS_INLINE V max(V a, V b) { return select(_mm_cmpgt_epi32(order_key(b), order_key(a)), b, a); }
QILIN_ALWAYS_INLINE V mini(V a, V b) { return select(_mm_cmpgt_epi32(order_key(a), order_key(b)), b, a); }

// ftoiN (vuf::to_int): zeros and denormals give 0; |value| >= 2^31 (exponent + N >= 158, exponent 255 included)
// saturates by the sign; the rest is a float in the host's range whose scaling by 2^N is exact and whose conversion
// truncates toward zero, as the model does.
template <int N>
QILIN_ALWAYS_INLINE V ftoi(V a) {
    const __m128i expo = _mm_and_si128(a, _mm_set1_epi32(0x7f800000));
    const __m128i zero = _mm_cmpeq_epi32(expo, _mm_setzero_si128());
    __m128 f = _mm_castsi128_ps(_mm_andnot_si128(zero, a));
    if constexpr (N != 0) f = _mm_mul_ps(f, _mm_set1_ps(static_cast<float>(1u << N)));
    const __m128i sat = _mm_cmpgt_epi32(expo, _mm_set1_epi32((157 - N) << 23));
    return select(sat, _mm_xor_si128(_mm_set1_epi32(0x7fffffff), _mm_srai_epi32(a, 31)), _mm_cvttps_epi32(f));
}
// itofN (vuf::from_int, truncated): integers below 2^24 in magnitude convert exactly, and scaling by 2^-N is exact
// too; anything bigger takes the model.
template <int N>
QILIN_ALWAYS_INLINE V itof(V a) {
    const __m128i small = _mm_and_si128(_mm_cmpgt_epi32(_mm_set1_epi32(1 << 24), a), _mm_cmpgt_epi32(a, _mm_set1_epi32(-(1 << 24))));
    if (_mm_movemask_ps(_mm_castsi128_ps(small)) == 0xf) {
        __m128 f = _mm_cvtepi32_ps(a);
        if constexpr (N != 0) f = _mm_mul_ps(f, _mm_set1_ps(1.0f / static_cast<float>(1u << N)));
        return _mm_castps_si128(f);
    }
    const Vf x = to_vf(a);
    return load(Vf{{vuf::from_int(x.u[0], N), vuf::from_int(x.u[1], N), vuf::from_int(x.u[2], N), vuf::from_int(x.u[3], N)}});
}

// clipw.xyz a, w: six judgement bits (+x -x +y -y +z -z against |w|) shifted into the 24-bit clip flag.
QILIN_ALWAYS_INLINE uint32_t clip(uint32_t flag, V a, uint32_t w) {
    const uint32_t wm = fp::is_zero(w) ? 0 : (w & 0x7fffffffu);
    const __m128i zero = _mm_cmpeq_epi32(_mm_and_si128(a, _mm_set1_epi32(0x7f800000)), _mm_setzero_si128());
    const __m128i mag = _mm_andnot_si128(zero, _mm_and_si128(a, _mm_set1_epi32(0x7fffffff)));
    const unsigned gt = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpgt_epi32(mag, _mm_set1_epi32(static_cast<int>(wm)))))) & 7u;
    const unsigned neg = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(a))) & 7u;
    const auto spread = [](unsigned m) { return (m & 1u) | ((m & 2u) << 1) | ((m & 4u) << 2); };
    const uint32_t bits = spread(gt & ~neg) | (spread(gt & neg) << 1);
    return ((flag << 6) | bits) & 0xffffffu;
}

QILIN_ALWAYS_INLINE V load_qword(const uint8_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
QILIN_ALWAYS_INLINE void store_qword(uint8_t* p, V v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }

#else  // the portable versions: the same results one component at a time

QILIN_ALWAYS_INLINE V load(const Vf& v) { return v; }
QILIN_ALWAYS_INLINE void store(Vf& d, V v) { d = v; }
QILIN_ALWAYS_INLINE Vf to_vf(V v) { return v; }
QILIN_ALWAYS_INLINE V splat(uint32_t x) { return Vf{{x, x, x, x}}; }
template <unsigned C>
QILIN_ALWAYS_INLINE V bc(V v) {
    return splat(v.u[C & 3u]);
}
template <unsigned C>
QILIN_ALWAYS_INLINE uint32_t lane(V v) {
    return v.u[C & 3u];
}

template <unsigned D>
QILIN_ALWAYS_INLINE V put(V d, V r) {
    if constexpr ((D & 8) != 0) d.u[0] = r.u[0];
    if constexpr ((D & 4) != 0) d.u[1] = r.u[1];
    if constexpr ((D & 2) != 0) d.u[2] = r.u[2];
    if constexpr ((D & 1) != 0) d.u[3] = r.u[3];
    return d;
}

QILIN_ALWAYS_INLINE V mr32(V s) { return Vf{{s.u[1], s.u[2], s.u[3], s.u[0]}}; }
QILIN_ALWAYS_INLINE V yzx(V s) { return Vf{{s.u[1], s.u[2], s.u[0], s.u[3]}}; }
QILIN_ALWAYS_INLINE V zxy(V s) { return Vf{{s.u[2], s.u[0], s.u[1], s.u[3]}}; }

QILIN_ALWAYS_INLINE V abs(V a) {
    return Vf{{a.u[0] & 0x7fffffffu, a.u[1] & 0x7fffffffu, a.u[2] & 0x7fffffffu, a.u[3] & 0x7fffffffu}};
}
QILIN_ALWAYS_INLINE V max(V a, V b) {
    return Vf{{vuf::max(a.u[0], b.u[0]), vuf::max(a.u[1], b.u[1]), vuf::max(a.u[2], b.u[2]), vuf::max(a.u[3], b.u[3])}};
}
QILIN_ALWAYS_INLINE V mini(V a, V b) {
    return Vf{{vuf::min(a.u[0], b.u[0]), vuf::min(a.u[1], b.u[1]), vuf::min(a.u[2], b.u[2]), vuf::min(a.u[3], b.u[3])}};
}
template <int N>
QILIN_ALWAYS_INLINE V ftoi(V a) {
    return Vf{{vuf::to_int(a.u[0], N), vuf::to_int(a.u[1], N), vuf::to_int(a.u[2], N), vuf::to_int(a.u[3], N)}};
}
template <int N>
QILIN_ALWAYS_INLINE V itof(V a) {
    return Vf{{vuf::from_int(a.u[0], N), vuf::from_int(a.u[1], N), vuf::from_int(a.u[2], N), vuf::from_int(a.u[3], N)}};
}

QILIN_ALWAYS_INLINE uint32_t clip(uint32_t flag, V a, uint32_t w) {
    const uint32_t wm = fp::is_zero(w) ? 0 : (w & 0x7fffffffu);
    uint32_t bits = 0;
    for (unsigned c = 0; c < 3; ++c) {
        const uint32_t x = a.u[c], xm = fp::is_zero(x) ? 0 : (x & 0x7fffffffu);
        if (xm > wm) bits |= (x >> 31) ? (2u << (2 * c)) : (1u << (2 * c));
    }
    return ((flag << 6) | bits) & 0xffffffu;
}

QILIN_ALWAYS_INLINE V load_qword(const uint8_t* p) {
    Vf r;
    std::memcpy(&r, p, 16);
    return r;
}
QILIN_ALWAYS_INLINE void store_qword(uint8_t* p, V v) { std::memcpy(p, &v, 16); }

#endif

// MAC and the status's Z/S/U/O (and their sticky copies) from a MAC value.
QILIN_ALWAYS_INLINE void set_mac(uint32_t& mac, uint32_t& status, uint32_t m) {
    uint32_t st = 0;
    if (m & 0x000f) st |= kStatusZ;
    if (m & 0x00f0) st |= kStatusS;
    if (m & 0x0f00) st |= kStatusU;
    if (m & 0xf000) st |= kStatusO;
    mac = m;
    status = (status & ~0xfu) | st | (st << 6);
}

// The MAC value of four component results (only those in D count).
template <unsigned D>
QILIN_ALWAYS_INLINE uint32_t mac_of(const fp::R (&r)[4]) {
    uint32_t mac = 0;
    for (unsigned c = 0; c < 4; ++c) {
        if (((D >> (3 - c)) & 1) == 0) continue;
        const uint32_t f = r[c].f, bit = 1u << (3 - c);
        if (f & 1) mac |= bit;
        if (f & 2) mac |= bit << 4;
        if (f & 4) mac |= bit << 8;
        if (f & 8) mac |= bit << 12;
    }
    return mac;
}
template <unsigned D>
QILIN_ALWAYS_INLINE void set_flags(uint32_t& mac, uint32_t& status, const fp::R (&r)[4]) {
    set_mac(mac, status, mac_of<D>(r));
}

// MAC and status from four results of the fast path (vu_fast.hpp): no U or O there, Z and S from the bits.
template <unsigned D>
QILIN_ALWAYS_INLINE void set_flags_zs(uint32_t& mac, uint32_t& status, V v) {
    constexpr unsigned L = vuf::fast::lanes(D);
#if defined(QILIN_VU_FAST_SSE2)
    const unsigned s = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(v))) & L;
    const __m128i zero = _mm_cmpeq_epi32(_mm_and_si128(v, _mm_set1_epi32(0x7f800000)), _mm_setzero_si128());
    const unsigned z = static_cast<unsigned>(_mm_movemask_ps(_mm_castsi128_ps(zero))) & L;
#else
    unsigned s = 0, z = 0;
    for (unsigned c = 0; c < 4; ++c) {
        if (((L >> c) & 1u) == 0) continue;
        if (v.u[c] >> 31) s |= 1u << c;
        if (fp::is_zero(v.u[c])) z |= 1u << c;
    }
#endif
    set_mac(mac, status, kMacOrder[z] | (static_cast<uint32_t>(kMacOrder[s]) << 4));
}

// The exact model (vu_float.hpp) for one op, component by component: where the fast path can't answer (about 3% of
// tbg2's ops). Out of line: the translated function stays small, and its registers stay in registers.
enum Kind { kAdd, kSub, kMul, kMadd, kMsub };
struct Exact {
    Vf v;
    uint32_t mac;
};
template <unsigned D, int K>
QILIN_NOINLINE Exact exact(Vf acc, Vf a, Vf b) {
    fp::R r[4] = {};
    for (unsigned c = 0; c < 4; ++c) {
        if (((D >> (3 - c)) & 1) == 0) continue;  // a component D leaves alone: neither written nor flagged
        const uint32_t x = a.u[c], y = b.u[c];
        if constexpr (K == kAdd) {
            r[c] = fp::add(x, y);
        } else if constexpr (K == kSub) {
            r[c] = fp::sub(x, y);
        } else if constexpr (K == kMul) {
            r[c] = fp::mul(x, y);
        } else {
            const fp::R q = fp::mul(x, y);
            r[c] = K == kMadd ? fp::add(acc.u[c], q.v) : fp::sub(acc.u[c], q.v);
            r[c].f |= q.f & 8u;  // an overflowing product overflows the sum
        }
    }
    if constexpr (K != kMadd && K != kMsub) (void)acc;
    return {Vf{{r[0].v, r[1].v, r[2].v, r[3].v}}, mac_of<D>(r)};
}
template <unsigned D, int K, bool F>
QILIN_ALWAYS_INLINE V exact_op(uint32_t& mac, uint32_t& status, V acc, V a, V b) {
    const Exact e = exact<D, K>(to_vf(acc), to_vf(a), to_vf(b));
    if constexpr (F) {
        set_mac(mac, status, e.mac);
    } else {
        (void)mac, (void)status;
    }
    return load(e.v);
}

// The arithmetic: the fast path (vu_fast.hpp) when every component in D is in its domain, else the exact model.
// Both give the same bits. The result's components outside D are undefined: the caller writes it through put<D>.
// F: MAC and status are set; the translator passes false where nothing can read them before they are overwritten
// (docs/vu.md, "Flags only where read").
template <unsigned D, bool F = true>
QILIN_ALWAYS_INLINE V add(uint32_t& mac, uint32_t& status, V a, V b) {
    V v = a;
    if (vuf::fast::add_reg<vuf::fast::lanes(D)>(a, b, v)) {
        if constexpr (F) set_flags_zs<D>(mac, status, v);
        return v;
    }
    return exact_op<D, kAdd, F>(mac, status, a, a, b);
}
template <unsigned D, bool F = true>
QILIN_ALWAYS_INLINE V sub(uint32_t& mac, uint32_t& status, V a, V b) {
    V v = a;
    if (vuf::fast::add_reg<vuf::fast::lanes(D), true>(a, b, v)) {
        if constexpr (F) set_flags_zs<D>(mac, status, v);
        return v;
    }
    return exact_op<D, kSub, F>(mac, status, a, a, b);
}
template <unsigned D, bool F = true>
QILIN_ALWAYS_INLINE V mul(uint32_t& mac, uint32_t& status, V a, V b) {
    V v = a;
    if (vuf::fast::mul_reg<vuf::fast::lanes(D)>(a, b, v)) {
        if constexpr (F) set_flags_zs<D>(mac, status, v);
        return v;
    }
    return exact_op<D, kMul, F>(mac, status, a, a, b);
}
// madd: acc + a*b; msub: acc - a*b (the product rounded first).
template <unsigned D, bool F = true>
QILIN_ALWAYS_INLINE V madd(uint32_t& mac, uint32_t& status, V acc, V a, V b) {
    V v = a;
    if (vuf::fast::madd_reg<vuf::fast::lanes(D)>(acc, a, b, v)) {
        if constexpr (F) set_flags_zs<D>(mac, status, v);  // (the product did not overflow)
        return v;
    }
    return exact_op<D, kMadd, F>(mac, status, acc, a, b);
}
template <unsigned D, bool F = true>
QILIN_ALWAYS_INLINE V msub(uint32_t& mac, uint32_t& status, V acc, V a, V b) {
    V v = a;
    if (vuf::fast::madd_reg<vuf::fast::lanes(D), true>(acc, a, b, v)) {
        if constexpr (F) set_flags_zs<D>(mac, status, v);
        return v;
    }
    return exact_op<D, kMsub, F>(mac, status, acc, a, b);
}

// opmula.xyz acc, a, b: (a.y*b.z, a.z*b.x, a.x*b.y); opmsub.xyz d, a, b: acc - that. Written through put<0xe>.
template <bool F = true>
inline V opmula(uint32_t& mac, uint32_t& status, V a, V b) {
    const Vf x = to_vf(a), y = to_vf(b);
    const fp::R r[4] = {fp::mul(x.u[1], y.u[2]), fp::mul(x.u[2], y.u[0]), fp::mul(x.u[0], y.u[1]), {0, 0}};
    if constexpr (F) {
        set_flags<0xe>(mac, status, r);
    } else {
        (void)mac, (void)status;
    }
    return load(Vf{{r[0].v, r[1].v, r[2].v, 0}});
}
template <bool F = true>
QILIN_ALWAYS_INLINE V opmsub(uint32_t& mac, uint32_t& status, V acc, V a, V b) {
    return msub<0xe, F>(mac, status, acc, yzx(a), zxy(b));
}

// --- Lower ops -------------------------------------------------------------------------------------------------
// Data memory: its base and its size in quadwords less one (a power of two: addresses wrap), which translated code
// keeps in locals too.

QILIN_ALWAYS_INLINE uint8_t* qw(uint8_t* mem, uint32_t mask, uint32_t qword) { return mem + (size_t(qword & mask) << 4); }

QILIN_ALWAYS_INLINE V lq(uint8_t* mem, uint32_t mask, uint32_t qword) { return load_qword(qw(mem, mask, qword)); }
template <unsigned D>
QILIN_ALWAYS_INLINE void sq(uint8_t* mem, uint32_t mask, V s, uint32_t qword) {
    uint8_t* p = qw(mem, mask, qword);
    if constexpr ((D & 0xf) == 0xf) {
        store_qword(p, s);
    } else if constexpr ((D & 0xf) != 0) {
        store_qword(p, put<D>(load_qword(p), s));
    } else {
        (void)p, (void)s;
    }
}
// ilw.dest: the low 16 bits of the first component in dest.
template <unsigned D>
QILIN_ALWAYS_INLINE uint16_t ilw(uint8_t* mem, uint32_t mask, uint32_t qword) {
    constexpr unsigned c = (D & 8) ? 0 : (D & 4) ? 1 : (D & 2) ? 2 : 3;
    uint16_t v;
    std::memcpy(&v, qw(mem, mask, qword) + 4 * c, 2);
    return v;
}
// isw.dest: the VI zero-extended into each component in dest.
template <unsigned D>
QILIN_ALWAYS_INLINE void isw(uint8_t* mem, uint32_t mask, uint32_t qword, uint16_t v) {
    sq<D>(mem, mask, splat(v), qword);
}

// The divider's results reach Q (and the status I/D bits) when the translation commits them (docs/vu.md).
QILIN_ALWAYS_INLINE void commit_q(uint32_t& q, uint32_t& status, fp::DivR r) {
    q = r.v;
    status = (status & ~(kStatusI | kStatusD)) | r.status | (r.status << 6);
}

// The random number generator: R's 23-bit mantissa is a shift register (docs/vu.md: a stated reading).
QILIN_ALWAYS_INLINE uint32_t rnext(uint32_t r) {
    uint32_t x = r & 0x7fffffu;
    const uint32_t bit = ((x >> 4) ^ (x >> 22)) & 1u;
    x = ((x << 1) | bit) & 0x7fffffu;
    return 0x3f800000u | x;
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
