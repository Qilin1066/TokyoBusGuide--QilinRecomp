// A fast path for the VU's add, sub and mul on four components at once (vu_ops.hpp), bit for bit vu_float.hpp's.
//
// vu_float.hpp's model in integers is exact but slow: a few dozen instructions and branches per component. Here the
// host's floating point computes the same results where that is easy to prove:
// - mul: two 24-bit mantissas multiply exactly in a double (48 bits < 53); clearing the product's low 29 mantissa
//   bits truncates it to 24 bits, as the model does; inside the float range (2^-126 <= |p| < 2^128) or zero, the
//   double then converts to a float exactly.
// - add/sub: the model aligns the operand with the smaller exponent to the other's ulp, dropping the shifted-out
//   bits: that is clearing its low d = |ea - eb| mantissa bits (d >= 24: it becomes zero). Then the two are
//   multiples of the larger one's ulp, less than 2^25 of them, so their sum is exact in a double; truncating it to
//   24 bits and converting it back is the model's result (the carry's dropped bit, the exact cancellation).
// Every double operation here is exact, so neither the rounding mode (round to nearest assumed only for the sign of
// a zero sum: x + -x = +0) nor contraction can change a bit, and no double is ever denormal.
// A lane outside that domain (an operand with exponent 255, which is a number here and an infinity or NaN to the
// host; a result that overflows or underflows) makes the call return false and the caller runs the exact model for
// the whole op. Zeros and denormals (zeros of their sign) are in the domain. In the domain no result overflows or
// underflows, so the U and O flags are clear, and Z and S come from the result's bits.
//
// x86-64: SSE2 (always there). Elsewhere (ARM64 included): the same algorithm one lane at a time in portable C++
// (`scalar`), which the tests also check on x86-64. QILIN_VU_NO_SIMD turns the SSE2 version off; QILIN_VU_EXACT_ONLY
// turns the fast path off altogether (every op takes the exact model: a reference to compare a change with).
//
// Runtime code: no std::format here.
#pragma once

#include <bit>
#include <cstdint>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/vu_float.hpp"

#if !defined(QILIN_VU_NO_SIMD) && (defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64))
#define QILIN_VU_FAST_SSE2 1
#include <emmintrin.h>
#endif

namespace qilin::rt::vuf::fast {

// The lanes an op writes: bit c for component c (x = 0 .. w = 3), from the VU's dest mask (x = 8 .. w = 1).
constexpr unsigned lanes(unsigned dest) {
    return ((dest >> 3) & 1u) | (((dest >> 2) & 1u) << 1) | (((dest >> 1) & 1u) << 2) | ((dest & 1u) << 3);
}

// One lane in portable C++ (the reference for the vector versions, and the fast path where there is none).
namespace scalar {

inline constexpr uint64_t kTrunc = ~((uint64_t{1} << 29) - 1);  // a double's mantissa cut to a float's 24 bits

QILIN_ALWAYS_INLINE double to_double(uint32_t x) {  // exponent 1-254 or zero (the caller checked): exact
    return static_cast<double>(std::bit_cast<float>(vuf::flush(x)));
}

// The truncated result to float bits, if it is zero or in the float range.
QILIN_ALWAYS_INLINE bool finish(double r, uint32_t& out) {
    r = std::bit_cast<double>(std::bit_cast<uint64_t>(r) & kTrunc);
    const double m = r < 0 ? -r : r;
    if (r != 0 && !(m >= 0x1p-126 && m < 0x1p128)) return false;
    out = std::bit_cast<uint32_t>(static_cast<float>(r));
    return true;
}

QILIN_ALWAYS_INLINE bool mul(uint32_t a, uint32_t b, uint32_t& out) {
    if (vuf::expo(a) == 255 || vuf::expo(b) == 255) return false;
    return finish(to_double(a) * to_double(b), out);
}

QILIN_ALWAYS_INLINE bool add(uint32_t a, uint32_t b, uint32_t& out) {
    const int ea = vuf::expo(a), eb = vuf::expo(b);
    if (ea == 255 || eb == 255) return false;
    a = vuf::flush(a);
    b = vuf::flush(b);
    // The operand with the smaller exponent loses its bits below the other's ulp (all of them from 24 on).
    const int d = ea - eb;
    if (d > 0) b = d >= 24 ? 0u : (b & ~((1u << d) - 1u));
    if (d < 0) a = -d >= 24 ? 0u : (a & ~((1u << -d) - 1u));
    return finish(to_double(a) + to_double(b), out);
}

}  // namespace scalar

#if defined(QILIN_VU_FAST_SSE2)

namespace sse2 {

QILIN_ALWAYS_INLINE __m128i load(const uint32_t* p) { return _mm_load_si128(reinterpret_cast<const __m128i*>(p)); }

// Lanes with exponent 255, as a movemask.
QILIN_ALWAYS_INLINE int exp255(__m128i e) {
    return _mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(e, _mm_set1_epi32(0x7f800000))));
}

// Exponent 0 to a zero of its sign (e: the exponent field in place).
QILIN_ALWAYS_INLINE __m128i flush(__m128i x, __m128i e) {
    const __m128i z = _mm_cmpeq_epi32(e, _mm_setzero_si128());
    return _mm_andnot_si128(_mm_and_si128(z, _mm_set1_epi32(0x7fffffff)), x);
}

// Truncates two exact results to 24 bits; the lanes (as movemask bits) that are zero or in the float range.
QILIN_ALWAYS_INLINE int finish(__m128d& r) {
    r = _mm_and_pd(r, _mm_castsi128_pd(_mm_set1_epi64x(static_cast<long long>(scalar::kTrunc))));
    const __m128d m = _mm_andnot_pd(_mm_set1_pd(-0.0), r);
    const __m128d ok = _mm_or_pd(_mm_cmpeq_pd(r, _mm_setzero_pd()),
                                 _mm_and_pd(_mm_cmpge_pd(m, _mm_set1_pd(0x1p-126)), _mm_cmplt_pd(m, _mm_set1_pd(0x1p128))));
    return _mm_movemask_pd(ok);
}

// Two pairs of exact double results to float bits; false unless every lane in L is in range.
template <unsigned L>
QILIN_ALWAYS_INLINE bool pack(__m128d lo, __m128d hi, __m128i& r) {
    const int ok = finish(lo) | (finish(hi) << 2);
    if ((~ok & static_cast<int>(L)) != 0) return false;
    r = _mm_castps_si128(_mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi)));
    return true;
}

// The operations on values in registers (madd keeps its product there); r is set only when they return true.
template <unsigned L>
QILIN_ALWAYS_INLINE bool mul_r(__m128i a, __m128i b, __m128i& r) {
    const __m128i expo = _mm_set1_epi32(0x7f800000);
    const __m128i ea = _mm_and_si128(a, expo), eb = _mm_and_si128(b, expo);
    if (((exp255(ea) | exp255(eb)) & static_cast<int>(L)) != 0) return false;
    a = flush(a, ea);
    b = flush(b, eb);
    const __m128 fa = _mm_castsi128_ps(a), fb = _mm_castsi128_ps(b);
    const __m128d lo = _mm_mul_pd(_mm_cvtps_pd(fa), _mm_cvtps_pd(fb));
    const __m128d hi = _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(fa, fa)), _mm_cvtps_pd(_mm_movehl_ps(fb, fb)));
    return pack<L>(lo, hi, r);
}

// x with its low k mantissa bits cleared (k in 0..23), or zero where k >= 24 (k: a lane's shift, any value >= 0).
QILIN_ALWAYS_INLINE __m128i cut(__m128i x, __m128i k) {
    // 1 << k as the integer value of the float 2^k (exact for k <= 23; larger lanes are zeroed below).
    const __m128i pow = _mm_cvttps_epi32(_mm_castsi128_ps(_mm_slli_epi32(_mm_add_epi32(k, _mm_set1_epi32(127)), 23)));
    x = _mm_andnot_si128(_mm_sub_epi32(pow, _mm_set1_epi32(1)), x);
    return _mm_andnot_si128(_mm_cmpgt_epi32(k, _mm_set1_epi32(23)), x);
}

// a + b, or a - b (N).
template <unsigned L, bool N>
QILIN_ALWAYS_INLINE bool add_r(__m128i a, __m128i b, __m128i& r) {
    const __m128i expo = _mm_set1_epi32(0x7f800000);
    if constexpr (N) b = _mm_xor_si128(b, _mm_set1_epi32(static_cast<int>(0x80000000u)));
    const __m128i ea = _mm_and_si128(a, expo), eb = _mm_and_si128(b, expo);
    if (((exp255(ea) | exp255(eb)) & static_cast<int>(L)) != 0) return false;
    a = flush(a, ea);
    b = flush(b, eb);
    const __m128i d = _mm_srai_epi32(_mm_sub_epi32(ea, eb), 23);  // ea - eb (both fields < 2^31: no overflow)
    const __m128i nd = _mm_sub_epi32(_mm_setzero_si128(), d);
    b = cut(b, _mm_andnot_si128(_mm_srai_epi32(d, 31), d));     // max(d, 0)
    a = cut(a, _mm_andnot_si128(_mm_srai_epi32(nd, 31), nd));  // max(-d, 0)
    const __m128 fa = _mm_castsi128_ps(a), fb = _mm_castsi128_ps(b);
    const __m128d lo = _mm_add_pd(_mm_cvtps_pd(fa), _mm_cvtps_pd(fb));
    const __m128d hi = _mm_add_pd(_mm_cvtps_pd(_mm_movehl_ps(fa, fa)), _mm_cvtps_pd(_mm_movehl_ps(fb, fb)));
    return pack<L>(lo, hi, r);
}

QILIN_ALWAYS_INLINE void store(uint32_t* out, __m128i r) { _mm_store_si128(reinterpret_cast<__m128i*>(out), r); }

template <unsigned L>
QILIN_ALWAYS_INLINE bool mul(const uint32_t* a, const uint32_t* b, uint32_t* out) {
    __m128i r;
    if (!mul_r<L>(load(a), load(b), r)) return false;
    store(out, r);
    return true;
}

template <unsigned L, bool N>
QILIN_ALWAYS_INLINE bool add(const uint32_t* a, const uint32_t* b, uint32_t* out) {
    __m128i r;
    if (!add_r<L, N>(load(a), load(b), r)) return false;
    store(out, r);
    return true;
}

// acc + a*b (N: acc - a*b), each step as mul's and add's: the product never leaves its register.
template <unsigned L, bool N>
QILIN_ALWAYS_INLINE bool madd(const uint32_t* acc, const uint32_t* a, const uint32_t* b, uint32_t* out) {
    __m128i p, r;
    if (!mul_r<L>(load(a), load(b), p) || !add_r<L, N>(load(acc), p, r)) return false;
    store(out, r);
    return true;
}

}  // namespace sse2

#endif

// The ops for the lanes in L (lanes()): out (16-byte aligned, like a, b) gets every lane's result, false if a lane
// in L is outside the fast domain (out is then untouched). Lanes outside L are not checked: their values are junk.
template <unsigned L>
QILIN_ALWAYS_INLINE bool mul(const uint32_t* a, const uint32_t* b, uint32_t* out) {
#if defined(QILIN_VU_EXACT_ONLY)
    (void)a, (void)b, (void)out;
    return false;
#elif defined(QILIN_VU_FAST_SSE2)
    return sse2::mul<L>(a, b, out);
#else
    uint32_t r[4] = {};
    for (unsigned c = 0; c < 4; ++c)
        if (((L >> c) & 1u) && !scalar::mul(a[c], b[c], r[c])) return false;
    for (unsigned c = 0; c < 4; ++c) out[c] = r[c];
    return true;
#endif
}

// a + b, or a - b (N).
template <unsigned L, bool N = false>
QILIN_ALWAYS_INLINE bool add(const uint32_t* a, const uint32_t* b, uint32_t* out) {
#if defined(QILIN_VU_EXACT_ONLY)
    (void)a, (void)b, (void)out;
    return false;
#elif defined(QILIN_VU_FAST_SSE2)
    return sse2::add<L, N>(a, b, out);
#else
    uint32_t r[4] = {};
    for (unsigned c = 0; c < 4; ++c)
        if (((L >> c) & 1u) && !scalar::add(a[c], N ? b[c] ^ vuf::kSign : b[c], r[c])) return false;
    for (unsigned c = 0; c < 4; ++c) out[c] = r[c];
    return true;
#endif
}

// acc + a*b (N: acc - a*b) as mul then add: false if either step is outside the fast path's domain.
template <unsigned L, bool N = false>
QILIN_ALWAYS_INLINE bool madd(const uint32_t* acc, const uint32_t* a, const uint32_t* b, uint32_t* out) {
#if defined(QILIN_VU_EXACT_ONLY)
    (void)acc, (void)a, (void)b, (void)out;
    return false;
#elif defined(QILIN_VU_FAST_SSE2)
    return sse2::madd<L, N>(acc, a, b, out);
#else
    alignas(16) uint32_t p[4] = {};
    return mul<L>(a, b, p) && add<L, N>(acc, p, out);
#endif
}

// The same ops on registers held by value (what translated code keeps in its locals: vu_ops.hpp's op::V), an SSE2
// register on x86-64, else the four words. r is set only when they return true.
#if defined(QILIN_VU_FAST_SSE2)
using Reg = __m128i;
#else
using Reg = ee::Vf;
#endif

template <unsigned L>
QILIN_ALWAYS_INLINE bool mul_reg(Reg a, Reg b, Reg& r) {
#if defined(QILIN_VU_EXACT_ONLY)
    (void)a, (void)b, (void)r;
    return false;
#elif defined(QILIN_VU_FAST_SSE2)
    return sse2::mul_r<L>(a, b, r);
#else
    return mul<L>(a.u, b.u, r.u);
#endif
}

// a + b, or a - b (N).
template <unsigned L, bool N = false>
QILIN_ALWAYS_INLINE bool add_reg(Reg a, Reg b, Reg& r) {
#if defined(QILIN_VU_EXACT_ONLY)
    (void)a, (void)b, (void)r;
    return false;
#elif defined(QILIN_VU_FAST_SSE2)
    return sse2::add_r<L, N>(a, b, r);
#else
    return add<L, N>(a.u, b.u, r.u);
#endif
}

// acc + a*b (N: acc - a*b), the product kept in a register.
template <unsigned L, bool N = false>
QILIN_ALWAYS_INLINE bool madd_reg(Reg acc, Reg a, Reg b, Reg& r) {
#if defined(QILIN_VU_EXACT_ONLY)
    (void)acc, (void)a, (void)b, (void)r;
    return false;
#elif defined(QILIN_VU_FAST_SSE2)
    Reg p;
    return sse2::mul_r<L>(a, b, p) && sse2::add_r<L, N>(acc, p, r);
#else
    return madd<L, N>(acc.u, a.u, b.u, r.u);
#endif
}

}  // namespace qilin::rt::vuf::fast
