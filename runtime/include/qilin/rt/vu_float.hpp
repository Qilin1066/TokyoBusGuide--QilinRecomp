// The PS2's single-precision float arithmetic, shared by the EE's FPU (ee_fpu.hpp), COP2 macro mode (ee_cop2.hpp)
// and the translated VU microcode (vu*.hpp, part E).
//
// The format is IEEE single's bit layout but not its arithmetic (docs/ee-ops.md, "Float model"):
// - no infinities or NaNs: a biased exponent of 255 is an ordinary exponent (values up to 2^128 * (2 - 2^-23));
// - no denormals: an operand with exponent 0 is a zero of its sign;
// - results are truncated (rounded toward zero); the smaller operand of an add/sub is aligned to the larger one's
//   ulp with the shifted-out bits discarded (no guard/sticky bits);
// - overflow clamps to +-kMax (0x7FFFFFFF) and reports O; underflow gives a zero of the result's sign and reports U;
// - division by zero gives +-kMax and reports D (0/0 reports I instead); sqrt of a negative uses |x| and reports I.
//
// Everything is integer arithmetic: no host float, so no rounding mode, contraction, FTZ or fma can change a bit.
#pragma once

#include <bit>
#include <cmath>
#include <cstdint>

// add_inline/sub_inline/mul_inline (and pack) are forced inline, for the translated VU programs (vu_ops.hpp): each
// is one function of thousands of lines, where MSVC otherwise stops inlining and calls them out of line for every
// component. add/sub/mul are the same operations left to the compiler (the lifted EE code: forcing them into its
// functions made MSVC fail on the EE tests' lifted program).
#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_VUF_INLINE __forceinline constexpr
#else
#define QILIN_VUF_INLINE inline constexpr __attribute__((always_inline))
#endif

namespace qilin::rt::vuf {

inline constexpr uint32_t kSign = 0x80000000u;
inline constexpr uint32_t kMag = 0x7FFFFFFFu;
inline constexpr uint32_t kMax = 0x7FFFFFFFu;  // the clamp on overflow and division by zero (with the sign)

// Result flags (the units map them to their own registers).
inline constexpr unsigned kO = 1;  // overflow (result clamped)
inline constexpr unsigned kU = 2;  // underflow (result flushed to zero)
inline constexpr unsigned kD = 4;  // division by zero
inline constexpr unsigned kI = 8;  // invalid (0/0, sqrt or rsqrt of a negative)

struct Res {
    uint32_t v;
    unsigned flags;
};

inline constexpr bool is_zero(uint32_t x) { return (x & 0x7F800000u) == 0; }  // zeros and (flushed) denormals
inline constexpr uint32_t flush(uint32_t x) { return is_zero(x) ? (x & kSign) : x; }
inline constexpr int expo(uint32_t x) { return static_cast<int>((x >> 23) & 255u); }
inline constexpr uint32_t mant(uint32_t x) { return (x & 0x7FFFFFu) | 0x800000u; }

// A sign, a biased exponent and a 24-bit mantissa (hidden bit set) to bits, clamping out-of-range exponents.
QILIN_VUF_INLINE Res pack(uint32_t s, int e, uint32_t m) {
    if (e > 255) return {s | kMax, kO};
    if (e < 1) return {s, kU};
    return {s | (static_cast<uint32_t>(e) << 23) | (m & 0x7FFFFFu), 0};
}

QILIN_VUF_INLINE Res add_inline(uint32_t a, uint32_t b) {
    a = flush(a);
    b = flush(b);
    if (is_zero(a)) return {is_zero(b) ? (a & b) : b, 0};  // +0 unless both are -0
    if (is_zero(b)) return {a, 0};
    if ((b & kMag) > (a & kMag)) {
        const uint32_t t = a;
        a = b;
        b = t;
    }
    int e = expo(a);
    const int d = e - expo(b);
    const uint32_t ma = mant(a);
    const uint32_t mb = d >= 24 ? 0u : (mant(b) >> d);
    const uint32_t s = a & kSign;
    if (((a ^ b) & kSign) == 0) {
        uint32_t m = ma + mb;
        if (m & 0x1000000u) {
            m >>= 1;
            ++e;
        }
        return pack(s, e, m);
    }
    uint32_t m = ma - mb;
    if (m == 0) return {0, 0};
    const int shift = std::countl_zero(m) - 8;
    return pack(s, e - shift, m << shift);
}

QILIN_VUF_INLINE Res sub_inline(uint32_t a, uint32_t b) { return add_inline(a, b ^ kSign); }
inline constexpr Res add(uint32_t a, uint32_t b) { return add_inline(a, b); }
inline constexpr Res sub(uint32_t a, uint32_t b) { return add_inline(a, b ^ kSign); }

QILIN_VUF_INLINE Res mul_inline(uint32_t a, uint32_t b) {
    a = flush(a);
    b = flush(b);
    const uint32_t s = (a ^ b) & kSign;
    if (is_zero(a) || is_zero(b)) return {s, 0};
    int e = expo(a) + expo(b) - 127;
    uint64_t m = static_cast<uint64_t>(mant(a)) * mant(b);
    if (m >> 47) {
        m >>= 24;
        ++e;
    } else {
        m >>= 23;
    }
    return pack(s, e, static_cast<uint32_t>(m));
}

inline constexpr Res mul(uint32_t a, uint32_t b) { return mul_inline(a, b); }

inline constexpr Res div(uint32_t a, uint32_t b) {
    a = flush(a);
    b = flush(b);
    const uint32_t s = (a ^ b) & kSign;
    if (is_zero(b)) return {s | kMax, is_zero(a) ? kI : kD};
    if (is_zero(a)) return {s, 0};
    int e = expo(a) - expo(b) + 127;
    const uint32_t ma = mant(a);
    const uint32_t mb = mant(b);
    uint64_t n = static_cast<uint64_t>(ma) << 23;
    if (ma < mb) {
        n <<= 1;
        --e;
    }
    return pack(s, e, static_cast<uint32_t>(n / mb));
}

// floor(sqrt(n)) for n < 2^50, exactly (the double's correctly rounded sqrt, then corrected in integers).
inline uint64_t isqrt(uint64_t n) {
    uint64_t r = static_cast<uint64_t>(std::sqrt(static_cast<double>(n)));
    while (r * r > n) --r;
    while ((r + 1) * (r + 1) <= n) ++r;
    return r;
}

// sqrt(|b|): I when b is negative and not zero. The root of a zero is +0.
inline Res sqrt(uint32_t b) {
    b = flush(b);
    if (is_zero(b)) return {0, 0};
    const unsigned f = (b & kSign) ? kI : 0;
    // |b| = M * 2^t, M the 24-bit mantissa; make the remaining power even and the root 24 bits.
    const int t = expo(b) - 150;
    const int sh = (t & 1) ? 23 : 24;  // t - sh even
    const uint64_t r = isqrt(static_cast<uint64_t>(mant(b)) << sh);
    const int e = (t - sh) / 2 + 23 + 127;  // exact division: t - sh is even
    Res res = pack(0, e, static_cast<uint32_t>(r));
    res.flags |= f;
    return res;
}

// a / sqrt(|b|), each step truncated: I for a negative b, D when b is zero (I when a is zero too).
inline Res rsqrt(uint32_t a, uint32_t b) {
    const Res r = sqrt(b);
    Res q = div(a, r.v);
    q.flags |= r.flags;
    return q;
}

// Float to a 32-bit integer with `frac` fraction bits (cvt.w.s: 0; vftoi4/12/15), truncated and saturated.
inline constexpr uint32_t to_int(uint32_t x, int frac) {
    x = flush(x);
    if (is_zero(x)) return 0;
    const int e = expo(x) + frac;  // value = M * 2^(e - 150)
    const bool neg = (x & kSign) != 0;
    if (e >= 158) return neg ? 0x80000000u : 0x7FFFFFFFu;
    if (e < 127) return 0;
    const uint32_t m = mant(x);
    const uint32_t v = e >= 150 ? (m << (e - 150)) : (m >> (150 - e));
    return neg ? (0u - v) : v;
}

// A 32-bit integer with `frac` fraction bits to float (cvt.s.w: 0; vitof4/12/15), truncated.
inline constexpr uint32_t from_int(uint32_t i, int frac) {
    if (i == 0) return 0;
    const uint32_t s = i & kSign;
    const uint32_t mag = s ? (0u - i) : i;
    const int lz = std::countl_zero(mag);
    const uint32_t m = lz <= 8 ? (mag >> (8 - lz)) : (mag << (lz - 8));
    return pack(s, 127 + 31 - lz - frac, m).v;  // never out of range
}

// Numeric order for compares (c.eq/lt/le, vclip): denormals are zero and +0 == -0.
inline constexpr int64_t num_key(uint32_t x) {
    x = flush(x);
    const int64_t m = x & kMag;
    return (x & kSign) ? -m : m;
}

// The order max/min use: the raw bits as sign-magnitude integers (-0 < +0, denormals kept).
inline constexpr int64_t bit_key(uint32_t x) {
    const int64_t m = x & kMag;
    return (x & kSign) ? -m - 1 : m;
}
inline constexpr uint32_t max(uint32_t a, uint32_t b) { return bit_key(a) >= bit_key(b) ? a : b; }
inline constexpr uint32_t min(uint32_t a, uint32_t b) { return bit_key(a) <= bit_key(b) ? a : b; }

}  // namespace qilin::rt::vuf
