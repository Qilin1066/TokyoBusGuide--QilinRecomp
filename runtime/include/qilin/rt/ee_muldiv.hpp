// The R5900's integer multiply/divide unit: mult/multu/div/divu/madd/maddu and their pipeline-1 forms
// (mult1, ..., which use hi1/lo1 = hi.d[1]/lo.d[1]). docs/ee-ops.md lists the semantics and sources.
//
// - Results are 32-bit and sign-extended into lo/hi (also for the unsigned forms).
// - mult/multu/madd/maddu (and the 1 forms) also write lo to rd (rd = 0: no write); only the low 64 bits of rd.
// - Division by zero: lo = (rs < 0 ? 1 : -1) for div, lo = -1 for divu; hi = rs. INT_MIN / -1: lo = INT_MIN, hi = 0.
// - The R5900 has no dmult/dmultu/ddiv/ddivu (reserved instructions): nothing here for them.
#pragma once

#include <cstdint>

#include "qilin/rt/ee.hpp"

namespace qilin::rt::ee {

QILIN_ALWAYS_INLINE uint64_t sext32(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

namespace detail {

QILIN_ALWAYS_INLINE void set_hilo(Cpu& c, unsigned p, uint64_t v) {
    c.lo.d[p] = sext32(static_cast<uint32_t>(v));
    c.hi.d[p] = sext32(static_cast<uint32_t>(v >> 32));
}

QILIN_ALWAYS_INLINE void mult(Cpu& c, unsigned p, unsigned rd, unsigned rs, unsigned rt, bool is_signed, bool acc) {
    const uint32_t a = c.gpr[rs].w[0];
    const uint32_t b = c.gpr[rt].w[0];
    uint64_t v = is_signed ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(a)) * static_cast<int32_t>(b))
                           : static_cast<uint64_t>(a) * b;
    if (acc) v += (static_cast<uint64_t>(c.hi.w[2 * p]) << 32) | c.lo.w[2 * p];
    set_hilo(c, p, v);
    if (rd) c.gpr[rd].d[0] = c.lo.d[p];
}

QILIN_ALWAYS_INLINE void div(Cpu& c, unsigned p, unsigned rs, unsigned rt) {
    const int32_t a = c.gpr[rs].sw[0];
    const int32_t b = c.gpr[rt].sw[0];
    uint32_t q, r;
    if (b == 0) {
        q = a < 0 ? 1u : 0xFFFFFFFFu;
        r = static_cast<uint32_t>(a);
    } else if (a == INT32_MIN && b == -1) {
        q = 0x80000000u;
        r = 0;
    } else {
        q = static_cast<uint32_t>(a / b);
        r = static_cast<uint32_t>(a % b);
    }
    c.lo.d[p] = sext32(q);
    c.hi.d[p] = sext32(r);
}

QILIN_ALWAYS_INLINE void divu(Cpu& c, unsigned p, unsigned rs, unsigned rt) {
    const uint32_t a = c.gpr[rs].w[0];
    const uint32_t b = c.gpr[rt].w[0];
    c.lo.d[p] = sext32(b ? a / b : 0xFFFFFFFFu);
    c.hi.d[p] = sext32(b ? a % b : a);
}

}  // namespace detail

QILIN_ALWAYS_INLINE void mult(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 0, rd, rs, rt, true, false); }
QILIN_ALWAYS_INLINE void multu(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 0, rd, rs, rt, false, false); }
QILIN_ALWAYS_INLINE void madd(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 0, rd, rs, rt, true, true); }
QILIN_ALWAYS_INLINE void maddu(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 0, rd, rs, rt, false, true); }
QILIN_ALWAYS_INLINE void mult1(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 1, rd, rs, rt, true, false); }
QILIN_ALWAYS_INLINE void multu1(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 1, rd, rs, rt, false, false); }
QILIN_ALWAYS_INLINE void madd1(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 1, rd, rs, rt, true, true); }
QILIN_ALWAYS_INLINE void maddu1(Cpu& c, unsigned rd, unsigned rs, unsigned rt) { detail::mult(c, 1, rd, rs, rt, false, true); }
QILIN_ALWAYS_INLINE void div(Cpu& c, unsigned rs, unsigned rt) { detail::div(c, 0, rs, rt); }
QILIN_ALWAYS_INLINE void divu(Cpu& c, unsigned rs, unsigned rt) { detail::divu(c, 0, rs, rt); }
QILIN_ALWAYS_INLINE void div1(Cpu& c, unsigned rs, unsigned rt) { detail::div(c, 1, rs, rt); }
QILIN_ALWAYS_INLINE void divu1(Cpu& c, unsigned rs, unsigned rt) { detail::divu(c, 1, rs, rt); }

// hi/lo moves (64-bit, low doubleword of the GPR).
QILIN_ALWAYS_INLINE void mfhi(Cpu& c, unsigned rd) { if (rd) c.gpr[rd].d[0] = c.hi.d[0]; }
QILIN_ALWAYS_INLINE void mflo(Cpu& c, unsigned rd) { if (rd) c.gpr[rd].d[0] = c.lo.d[0]; }
QILIN_ALWAYS_INLINE void mthi(Cpu& c, unsigned rs) { c.hi.d[0] = c.gpr[rs].d[0]; }
QILIN_ALWAYS_INLINE void mtlo(Cpu& c, unsigned rs) { c.lo.d[0] = c.gpr[rs].d[0]; }
QILIN_ALWAYS_INLINE void mfhi1(Cpu& c, unsigned rd) { if (rd) c.gpr[rd].d[0] = c.hi.d[1]; }
QILIN_ALWAYS_INLINE void mflo1(Cpu& c, unsigned rd) { if (rd) c.gpr[rd].d[0] = c.lo.d[1]; }
QILIN_ALWAYS_INLINE void mthi1(Cpu& c, unsigned rs) { c.hi.d[1] = c.gpr[rs].d[0]; }
QILIN_ALWAYS_INLINE void mtlo1(Cpu& c, unsigned rs) { c.lo.d[1] = c.gpr[rs].d[0]; }

}  // namespace qilin::rt::ee
