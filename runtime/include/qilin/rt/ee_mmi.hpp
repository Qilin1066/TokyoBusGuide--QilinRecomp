// The R5900's multimedia instructions (MMI) and the SA register (mfsa/mtsa/mtsab/mtsah, qfsrv).
// Each helper is qilin::rt::ee::<mnemonic>(Cpu&, rd, rs, rt) (shifts: (Cpu&, rd, rt, sa)); a write to rd = 0 is
// dropped, hi/lo are still updated. Semantics and sources: docs/ee-ops.md.
#pragma once

#include <bit>
#include <cstdint>
#include <limits>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/ee_muldiv.hpp"

namespace qilin::rt::ee {

namespace mmi {

QILIN_ALWAYS_INLINE void put(Cpu& c, unsigned rd, const U128& v) {
    if (rd) c.gpr[rd] = v;
}
template <typename T, typename W>
QILIN_ALWAYS_INLINE T sat(W v) {
    constexpr W lo = static_cast<W>(std::numeric_limits<T>::min());
    constexpr W hi = static_cast<W>(std::numeric_limits<T>::max());
    return static_cast<T>(v < lo ? lo : (v > hi ? hi : v));
}

// Element-wise binary op over N elements of one view.
#define QILIN_MMI_EW(name, view, n, expr)                                \
    QILIN_ALWAYS_INLINE void name(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { \
        const U128 s = c.gpr[rs], t = c.gpr[rt];                         \
        U128 r;                                                          \
        for (int i = 0; i < n; ++i) {                                    \
            const auto a = s.view[i];                                    \
            const auto b = t.view[i];                                    \
            r.view[i] = expr;                                            \
        }                                                                \
        mmi::put(c, rd, r);                                              \
    }

}  // namespace mmi

using std::int16_t;
using std::int32_t;
using std::int8_t;

// --- Add/subtract, wrapping and saturating. ---
QILIN_MMI_EW(paddw, w, 4, static_cast<uint32_t>(a + b))
QILIN_MMI_EW(psubw, w, 4, static_cast<uint32_t>(a - b))
QILIN_MMI_EW(paddh, h, 8, static_cast<uint16_t>(a + b))
QILIN_MMI_EW(psubh, h, 8, static_cast<uint16_t>(a - b))
QILIN_MMI_EW(paddb, b, 16, static_cast<uint8_t>(a + b))
QILIN_MMI_EW(psubb, b, 16, static_cast<uint8_t>(a - b))
QILIN_MMI_EW(paddsw, sw, 4, (mmi::sat<int32_t, int64_t>(int64_t{a} + b)))
QILIN_MMI_EW(psubsw, sw, 4, (mmi::sat<int32_t, int64_t>(int64_t{a} - b)))
QILIN_MMI_EW(paddsh, sh, 8, (mmi::sat<int16_t, int32_t>(int32_t{a} + b)))
QILIN_MMI_EW(psubsh, sh, 8, (mmi::sat<int16_t, int32_t>(int32_t{a} - b)))
QILIN_MMI_EW(paddsb, sb, 16, (mmi::sat<int8_t, int32_t>(int32_t{a} + b)))
QILIN_MMI_EW(psubsb, sb, 16, (mmi::sat<int8_t, int32_t>(int32_t{a} - b)))
QILIN_MMI_EW(padduw, w, 4, (mmi::sat<uint32_t, int64_t>(int64_t{a} + b)))
QILIN_MMI_EW(psubuw, w, 4, (mmi::sat<uint32_t, int64_t>(int64_t{a} - b)))
QILIN_MMI_EW(padduh, h, 8, (mmi::sat<uint16_t, int32_t>(int32_t{a} + b)))
QILIN_MMI_EW(psubuh, h, 8, (mmi::sat<uint16_t, int32_t>(int32_t{a} - b)))
QILIN_MMI_EW(paddub, b, 16, (mmi::sat<uint8_t, int32_t>(int32_t{a} + b)))
QILIN_MMI_EW(psubub, b, 16, (mmi::sat<uint8_t, int32_t>(int32_t{a} - b)))

// --- Compare, max/min (signed). ---
QILIN_MMI_EW(pcgtw, sw, 4, a > b ? int32_t{-1} : int32_t{0})
QILIN_MMI_EW(pcgth, sh, 8, static_cast<int16_t>(a > b ? -1 : 0))
QILIN_MMI_EW(pcgtb, sb, 16, static_cast<int8_t>(a > b ? -1 : 0))
QILIN_MMI_EW(pceqw, w, 4, a == b ? 0xFFFFFFFFu : 0u)
QILIN_MMI_EW(pceqh, h, 8, static_cast<uint16_t>(a == b ? 0xFFFFu : 0u))
QILIN_MMI_EW(pceqb, b, 16, static_cast<uint8_t>(a == b ? 0xFFu : 0u))
QILIN_MMI_EW(pmaxw, sw, 4, a > b ? a : b)
QILIN_MMI_EW(pminw, sw, 4, a < b ? a : b)
QILIN_MMI_EW(pmaxh, sh, 8, a > b ? a : b)
QILIN_MMI_EW(pminh, sh, 8, a < b ? a : b)

// --- Logic. ---
QILIN_MMI_EW(pand, d, 2, a & b)
QILIN_MMI_EW(por, d, 2, a | b)
QILIN_MMI_EW(pxor, d, 2, a ^ b)
QILIN_MMI_EW(pnor, d, 2, ~(a | b))

#undef QILIN_MMI_EW

// --- Absolute value (saturating: the most negative value gives the most positive), padsbh. ---
QILIN_ALWAYS_INLINE void pabsw(Cpu& c, unsigned rd, unsigned rt) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.sw[i] = t.sw[i] == INT32_MIN ? INT32_MAX : (t.sw[i] < 0 ? -t.sw[i] : t.sw[i]);
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pabsh(Cpu& c, unsigned rd, unsigned rt) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 8; ++i) r.sh[i] = t.sh[i] == INT16_MIN ? int16_t{INT16_MAX} : static_cast<int16_t>(t.sh[i] < 0 ? -t.sh[i] : t.sh[i]);
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void padsbh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[i] = static_cast<uint16_t>(s.h[i] - t.h[i]);
    for (int i = 4; i < 8; ++i) r.h[i] = static_cast<uint16_t>(s.h[i] + t.h[i]);
    mmi::put(c, rd, r);
}

// --- Leading sign bits: per low word of rs, the count of bits after bit 31 equal to it. ---
QILIN_ALWAYS_INLINE void plzcw(Cpu& c, unsigned rd, unsigned rs) {
    if (!rd) return;
    const U128 s = c.gpr[rs];
    for (int i = 0; i < 2; ++i) {
        const uint32_t v = s.w[i];
        c.gpr[rd].w[i] = static_cast<uint32_t>(std::countl_zero((v >> 31) ? ~v : v) - 1);
    }
}

// --- Extend (interleave), pack. ---
QILIN_ALWAYS_INLINE void pextlw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    r.w[0] = t.w[0], r.w[1] = s.w[0], r.w[2] = t.w[1], r.w[3] = s.w[1];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pextuw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    r.w[0] = t.w[2], r.w[1] = s.w[2], r.w[2] = t.w[3], r.w[3] = s.w[3];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pextlh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[2 * i] = t.h[i], r.h[2 * i + 1] = s.h[i];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pextuh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[2 * i] = t.h[i + 4], r.h[2 * i + 1] = s.h[i + 4];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pextlb(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 8; ++i) r.b[2 * i] = t.b[i], r.b[2 * i + 1] = s.b[i];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pextub(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 8; ++i) r.b[2 * i] = t.b[i + 8], r.b[2 * i + 1] = s.b[i + 8];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void ppacw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    r.w[0] = t.w[0], r.w[1] = t.w[2], r.w[2] = s.w[0], r.w[3] = s.w[2];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void ppach(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[i] = t.h[2 * i], r.h[i + 4] = s.h[2 * i];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void ppacb(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 8; ++i) r.b[i] = t.b[2 * i], r.b[i + 8] = s.b[2 * i];
    mmi::put(c, rd, r);
}
// 1-5-5-5 colour <-> 8-8-8-8 (low 3 bits of each colour byte zero, alpha in bit 31).
QILIN_ALWAYS_INLINE void pext5(Cpu& c, unsigned rd, unsigned rt) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) {
        const uint32_t v = t.w[i];
        r.w[i] = ((v & 0x1Fu) << 3) | (((v >> 5) & 0x1Fu) << 11) | (((v >> 10) & 0x1Fu) << 19) | (((v >> 15) & 1u) << 31);
    }
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void ppac5(Cpu& c, unsigned rd, unsigned rt) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) {
        const uint32_t v = t.w[i];
        r.w[i] = ((v >> 3) & 0x1Fu) | (((v >> 11) & 0x1Fu) << 5) | (((v >> 19) & 0x1Fu) << 10) | ((v >> 31) << 15);
    }
    mmi::put(c, rd, r);
}

// --- Copy, interleave, exchange, rotate. ---
QILIN_ALWAYS_INLINE void pcpyld(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    U128 r;
    r.d[0] = c.gpr[rt].d[0], r.d[1] = c.gpr[rs].d[0];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pcpyud(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    U128 r;
    r.d[0] = c.gpr[rs].d[1], r.d[1] = c.gpr[rt].d[1];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pcpyh(Cpu& c, unsigned rd, unsigned rt) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[i] = t.h[0], r.h[i + 4] = t.h[4];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pinth(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[2 * i] = t.h[i], r.h[2 * i + 1] = s.h[i + 4];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pinteh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[2 * i] = t.h[2 * i], r.h[2 * i + 1] = s.h[2 * i];
    mmi::put(c, rd, r);
}
namespace mmi {
QILIN_ALWAYS_INLINE void perm_h(Cpu& c, unsigned rd, unsigned rt, const int (&p)[4]) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.h[i] = t.h[p[i]], r.h[i + 4] = t.h[p[i] + 4];
    put(c, rd, r);
}
QILIN_ALWAYS_INLINE void perm_w(Cpu& c, unsigned rd, unsigned rt, const int (&p)[4]) {
    const U128 t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 4; ++i) r.w[i] = t.w[p[i]];
    put(c, rd, r);
}
}  // namespace mmi
QILIN_ALWAYS_INLINE void pexeh(Cpu& c, unsigned rd, unsigned rt) { mmi::perm_h(c, rd, rt, {2, 1, 0, 3}); }
QILIN_ALWAYS_INLINE void pexch(Cpu& c, unsigned rd, unsigned rt) { mmi::perm_h(c, rd, rt, {0, 2, 1, 3}); }
QILIN_ALWAYS_INLINE void prevh(Cpu& c, unsigned rd, unsigned rt) { mmi::perm_h(c, rd, rt, {3, 2, 1, 0}); }
QILIN_ALWAYS_INLINE void pexew(Cpu& c, unsigned rd, unsigned rt) { mmi::perm_w(c, rd, rt, {2, 1, 0, 3}); }
QILIN_ALWAYS_INLINE void pexcw(Cpu& c, unsigned rd, unsigned rt) { mmi::perm_w(c, rd, rt, {0, 2, 1, 3}); }
QILIN_ALWAYS_INLINE void prot3w(Cpu& c, unsigned rd, unsigned rt) { mmi::perm_w(c, rd, rt, {1, 2, 0, 3}); }

// --- Shifts: immediate (sa field) and variable (by the low 5 bits of rs's words 0 and 2). ---
QILIN_ALWAYS_INLINE void psllh(Cpu& c, unsigned rd, unsigned rt, unsigned sa) {
    U128 r = c.gpr[rt];
    for (auto& v : r.h) v = static_cast<uint16_t>(v << (sa & 15));
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psrlh(Cpu& c, unsigned rd, unsigned rt, unsigned sa) {
    U128 r = c.gpr[rt];
    for (auto& v : r.h) v = static_cast<uint16_t>(v >> (sa & 15));
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psrah(Cpu& c, unsigned rd, unsigned rt, unsigned sa) {
    U128 r = c.gpr[rt];
    for (auto& v : r.sh) v = static_cast<int16_t>(v >> (sa & 15));
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psllw(Cpu& c, unsigned rd, unsigned rt, unsigned sa) {
    U128 r = c.gpr[rt];
    for (auto& v : r.w) v <<= (sa & 31);
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psrlw(Cpu& c, unsigned rd, unsigned rt, unsigned sa) {
    U128 r = c.gpr[rt];
    for (auto& v : r.w) v >>= (sa & 31);
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psraw(Cpu& c, unsigned rd, unsigned rt, unsigned sa) {
    U128 r = c.gpr[rt];
    for (auto& v : r.sw) v >>= (sa & 31);
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psllvw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 2; ++i) r.d[i] = sext32(t.w[2 * i] << (s.w[2 * i] & 31));
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psrlvw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 2; ++i) r.d[i] = sext32(t.w[2 * i] >> (s.w[2 * i] & 31));
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void psravw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (int i = 0; i < 2; ++i) r.d[i] = sext32(static_cast<uint32_t>(t.sw[2 * i] >> (s.w[2 * i] & 31)));
    mmi::put(c, rd, r);
}

// --- hi/lo as 128-bit registers. ---
QILIN_ALWAYS_INLINE void pmfhi(Cpu& c, unsigned rd) { mmi::put(c, rd, c.hi); }
QILIN_ALWAYS_INLINE void pmflo(Cpu& c, unsigned rd) { mmi::put(c, rd, c.lo); }
QILIN_ALWAYS_INLINE void pmthi(Cpu& c, unsigned rs) { c.hi = c.gpr[rs]; }
QILIN_ALWAYS_INLINE void pmtlo(Cpu& c, unsigned rs) { c.lo = c.gpr[rs]; }
QILIN_ALWAYS_INLINE void pmfhl_lw(Cpu& c, unsigned rd) {
    U128 r;
    r.w[0] = c.lo.w[0], r.w[1] = c.hi.w[0], r.w[2] = c.lo.w[2], r.w[3] = c.hi.w[2];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pmfhl_uw(Cpu& c, unsigned rd) {
    U128 r;
    r.w[0] = c.lo.w[1], r.w[1] = c.hi.w[1], r.w[2] = c.lo.w[3], r.w[3] = c.hi.w[3];
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pmfhl_slw(Cpu& c, unsigned rd) {
    U128 r;
    for (int i = 0; i < 2; ++i) {
        const int64_t v = static_cast<int64_t>((static_cast<uint64_t>(c.hi.w[2 * i]) << 32) | c.lo.w[2 * i]);
        r.sd[i] = mmi::sat<int32_t, int64_t>(v);
    }
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pmfhl_lh(Cpu& c, unsigned rd) {
    U128 r;
    for (int i = 0; i < 2; ++i) {
        r.h[4 * i + 0] = c.lo.h[4 * i + 0];
        r.h[4 * i + 1] = c.lo.h[4 * i + 2];
        r.h[4 * i + 2] = c.hi.h[4 * i + 0];
        r.h[4 * i + 3] = c.hi.h[4 * i + 2];
    }
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pmfhl_sh(Cpu& c, unsigned rd) {
    U128 r;
    for (int i = 0; i < 2; ++i) {
        r.sh[4 * i + 0] = mmi::sat<int16_t, int32_t>(c.lo.sw[2 * i]);
        r.sh[4 * i + 1] = mmi::sat<int16_t, int32_t>(c.lo.sw[2 * i + 1]);
        r.sh[4 * i + 2] = mmi::sat<int16_t, int32_t>(c.hi.sw[2 * i]);
        r.sh[4 * i + 3] = mmi::sat<int16_t, int32_t>(c.hi.sw[2 * i + 1]);
    }
    mmi::put(c, rd, r);
}
QILIN_ALWAYS_INLINE void pmthl_lw(Cpu& c, unsigned rs) {
    const U128 s = c.gpr[rs];
    c.lo.w[0] = s.w[0], c.hi.w[0] = s.w[1], c.lo.w[2] = s.w[2], c.hi.w[2] = s.w[3];
}

// --- Word multiplies: words 0 and 2, 64-bit results to rd and split into lo/hi (each half sign-extended). ---
namespace mmi {
QILIN_ALWAYS_INLINE void mul_w(Cpu& c, unsigned rd, unsigned rs, unsigned rt, bool is_signed, int acc) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    U128 r;
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t a = s.w[2 * i], b = t.w[2 * i];
        uint64_t p = is_signed ? static_cast<uint64_t>(int64_t{static_cast<int32_t>(a)} * static_cast<int32_t>(b))
                               : uint64_t{a} * b;
        const uint64_t old = (uint64_t{c.hi.w[2 * i]} << 32) | c.lo.w[2 * i];
        if (acc > 0) p = old + p;
        if (acc < 0) p = old - p;
        r.d[i] = p;
        c.lo.d[i] = sext32(static_cast<uint32_t>(p));
        c.hi.d[i] = sext32(static_cast<uint32_t>(p >> 32));
    }
    put(c, rd, r);
}
}  // namespace mmi
QILIN_ALWAYS_INLINE void pmultw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_w(c, rd, rs, rt, true, 0); }
QILIN_ALWAYS_INLINE void pmaddw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_w(c, rd, rs, rt, true, 1); }
QILIN_ALWAYS_INLINE void pmsubw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_w(c, rd, rs, rt, true, -1); }
QILIN_ALWAYS_INLINE void pmultuw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_w(c, rd, rs, rt, false, 0); }
QILIN_ALWAYS_INLINE void pmadduw(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_w(c, rd, rs, rt, false, 1); }

// --- Word divides: words 0 and 2 (quotient to lo, remainder to hi), same special cases as div/divu. ---
QILIN_ALWAYS_INLINE void pdivw(Cpu& c, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    for (unsigned i = 0; i < 2; ++i) {
        const int32_t a = s.sw[2 * i], b = t.sw[2 * i];
        uint32_t q, m;
        if (b == 0) q = a < 0 ? 1u : 0xFFFFFFFFu, m = static_cast<uint32_t>(a);
        else if (a == INT32_MIN && b == -1) q = 0x80000000u, m = 0;
        else q = static_cast<uint32_t>(a / b), m = static_cast<uint32_t>(a % b);
        c.lo.d[i] = sext32(q);
        c.hi.d[i] = sext32(m);
    }
}
QILIN_ALWAYS_INLINE void pdivuw(Cpu& c, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    for (unsigned i = 0; i < 2; ++i) {
        const uint32_t a = s.w[2 * i], b = t.w[2 * i];
        c.lo.d[i] = sext32(b ? a / b : 0xFFFFFFFFu);
        c.hi.d[i] = sext32(b ? a % b : a);
    }
}
// Four words of rs by the halfword rt.h[0]: quotients to lo.w[i], remainders to hi.w[i].
QILIN_ALWAYS_INLINE void pdivbw(Cpu& c, unsigned rs, unsigned rt) {
    const U128 s = c.gpr[rs];
    const int32_t b = c.gpr[rt].sh[0];
    for (unsigned i = 0; i < 4; ++i) {
        const int32_t a = s.sw[i];
        uint32_t q, m;
        if (b == 0) q = a < 0 ? 1u : 0xFFFFFFFFu, m = static_cast<uint32_t>(a);
        else if (a == INT32_MIN && b == -1) q = 0x80000000u, m = 0;
        else q = static_cast<uint32_t>(a / b), m = static_cast<uint32_t>(a % b);
        c.lo.w[i] = q;
        c.hi.w[i] = m;
    }
}

// --- Halfword multiplies (32-bit products in lo/hi words; see docs/ee-ops.md for the layout). ---
namespace mmi {
// acc: 0 = multiply, 1 = add to, -1 = subtract from. Products i (0..7) go to lo.w0 lo.w1 hi.w0 hi.w1 lo.w2 lo.w3 hi.w2 hi.w3.
QILIN_ALWAYS_INLINE void mul_h(Cpu& c, unsigned rd, unsigned rs, unsigned rt, int acc) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    for (int i = 0; i < 8; ++i) {
        uint32_t& dst = ((i >> 1) & 1) ? c.hi.w[(i & 1) + ((i >> 2) << 1)] : c.lo.w[(i & 1) + ((i >> 2) << 1)];
        const uint32_t p = static_cast<uint32_t>(int32_t{s.sh[i]} * t.sh[i]);
        dst = acc > 0 ? dst + p : (acc < 0 ? dst - p : p);
    }
    U128 r;
    r.w[0] = c.lo.w[0], r.w[1] = c.hi.w[0], r.w[2] = c.lo.w[2], r.w[3] = c.hi.w[2];
    put(c, rd, r);
}
// Pairs (2k, 2k+1) summed (sub: odd minus even) to lo.w0, hi.w0, lo.w2, hi.w2; the odd words are left unchanged.
QILIN_ALWAYS_INLINE void hmul_h(Cpu& c, unsigned rd, unsigned rs, unsigned rt, bool sub) {
    const U128 s = c.gpr[rs], t = c.gpr[rt];
    uint32_t v[4];
    for (int k = 0; k < 4; ++k) {
        const uint32_t p0 = static_cast<uint32_t>(int32_t{s.sh[2 * k]} * t.sh[2 * k]);
        const uint32_t p1 = static_cast<uint32_t>(int32_t{s.sh[2 * k + 1]} * t.sh[2 * k + 1]);
        v[k] = sub ? p1 - p0 : p1 + p0;
    }
    c.lo.w[0] = v[0], c.hi.w[0] = v[1], c.lo.w[2] = v[2], c.hi.w[2] = v[3];
    U128 r;
    r.w[0] = v[0], r.w[1] = v[1], r.w[2] = v[2], r.w[3] = v[3];
    put(c, rd, r);
}
}  // namespace mmi
QILIN_ALWAYS_INLINE void pmulth(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_h(c, rd, rs, rt, 0); }
QILIN_ALWAYS_INLINE void pmaddh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_h(c, rd, rs, rt, 1); }
QILIN_ALWAYS_INLINE void pmsubh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::mul_h(c, rd, rs, rt, -1); }
QILIN_ALWAYS_INLINE void phmadh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::hmul_h(c, rd, rs, rt, false); }
QILIN_ALWAYS_INLINE void phmsbh(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { mmi::hmul_h(c, rd, rs, rt, true); }

// --- The SA register (kept as a bit count, 0..127) and the funnel shift. ---
QILIN_ALWAYS_INLINE void mfsa(Cpu& c, unsigned rd) { if (rd) c.gpr[rd].d[0] = c.sa; }
QILIN_ALWAYS_INLINE void mtsa(Cpu& c, unsigned rs) { c.sa = c.gpr[rs].w[0] & 127u; }
QILIN_ALWAYS_INLINE void mtsab(Cpu& c, unsigned rs, uint32_t imm) { c.sa = ((c.gpr[rs].w[0] ^ imm) & 15u) * 8u; }
QILIN_ALWAYS_INLINE void mtsah(Cpu& c, unsigned rs, uint32_t imm) { c.sa = ((c.gpr[rs].w[0] ^ imm) & 7u) * 16u; }
// rd = the low 128 bits of (rs:rt) >> SA (rt the low half).
QILIN_ALWAYS_INLINE void qfsrv(Cpu& c, unsigned rd, unsigned rs, unsigned rt) {
    const unsigned n = c.sa & 127u;
    uint64_t q[4] = {c.gpr[rt].d[0], c.gpr[rt].d[1], c.gpr[rs].d[0], c.gpr[rs].d[1]};
    const unsigned wq = n >> 6, bits = n & 63u;
    U128 r;
    for (unsigned i = 0; i < 2; ++i) {
        const uint64_t lo = q[i + wq];
        const uint64_t hi = (i + wq + 1 < 4) ? q[i + wq + 1] : 0;
        r.d[i] = bits ? ((lo >> bits) | (hi << (64 - bits))) : lo;
    }
    mmi::put(c, rd, r);
}

}  // namespace qilin::rt::ee
