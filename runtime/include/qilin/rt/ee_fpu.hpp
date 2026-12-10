// The EE's FPU (COP1): single precision on the PS2 float model of vu_float.hpp, with FCR31's flags.
// Helpers are qilin::rt::ee::<mnemonic with '.' as '_'>(Cpu&, fd, fs, ft) on register indices; docs/ee-ops.md.
//
// FCR31: C (bit 23) by the compares; I 17, D 16, O 15, U 14 describe the last operation that can set them and are
// cleared by it; SI 6, SD 5, SO 4, SU 3 are sticky.
#pragma once

#include <cstdint>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/vu_float.hpp"

namespace qilin::rt::ee {

namespace fpu {
inline constexpr uint32_t kC = 1u << 23;
inline constexpr uint32_t kI = 1u << 17, kD = 1u << 16, kO = 1u << 15, kU = 1u << 14;
inline constexpr uint32_t kSI = 1u << 6, kSD = 1u << 5, kSO = 1u << 4, kSU = 1u << 3;
inline constexpr uint32_t kFcr0 = 0x00002E00u;  // implementation 0x2E, revision 0 (docs/ee-ops.md: unverified)

QILIN_ALWAYS_INLINE void set_ou(Cpu& c, unsigned f) {
    uint32_t x = c.fcr31 & ~(kO | kU);
    if (f & vuf::kO) x |= kO | kSO;
    if (f & vuf::kU) x |= kU | kSU;
    c.fcr31 = x;
}
QILIN_ALWAYS_INLINE void set_diou(Cpu& c, unsigned f) {
    uint32_t x = c.fcr31 & ~(kD | kI | kO | kU);
    if (f & vuf::kO) x |= kO | kSO;
    if (f & vuf::kU) x |= kU | kSU;
    if (f & vuf::kD) x |= kD | kSD;
    if (f & vuf::kI) x |= kI | kSI;
    c.fcr31 = x;
}
QILIN_ALWAYS_INLINE uint32_t ou(Cpu& c, vuf::Res r) {
    set_ou(c, r.flags);
    return r.v;
}
// acc +- fs*ft: the product truncated and clamped first, then the sum; O/U from either step.
QILIN_ALWAYS_INLINE uint32_t muladd(Cpu& c, uint32_t acc, uint32_t a, uint32_t b, bool sub) {
    const vuf::Res p = vuf::mul(a, b);
    vuf::Res r = sub ? vuf::sub(acc, p.v) : vuf::add(acc, p.v);
    r.flags |= p.flags;
    return ou(c, r);
}
}  // namespace fpu

QILIN_ALWAYS_INLINE void add_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) { c.fpr[fd] = fpu::ou(c, vuf::add(c.fpr[fs], c.fpr[ft])); }
QILIN_ALWAYS_INLINE void sub_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) { c.fpr[fd] = fpu::ou(c, vuf::sub(c.fpr[fs], c.fpr[ft])); }
QILIN_ALWAYS_INLINE void mul_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) { c.fpr[fd] = fpu::ou(c, vuf::mul(c.fpr[fs], c.fpr[ft])); }
QILIN_ALWAYS_INLINE void adda_s(Cpu& c, unsigned fs, unsigned ft) { c.facc = fpu::ou(c, vuf::add(c.fpr[fs], c.fpr[ft])); }
QILIN_ALWAYS_INLINE void suba_s(Cpu& c, unsigned fs, unsigned ft) { c.facc = fpu::ou(c, vuf::sub(c.fpr[fs], c.fpr[ft])); }
QILIN_ALWAYS_INLINE void mula_s(Cpu& c, unsigned fs, unsigned ft) { c.facc = fpu::ou(c, vuf::mul(c.fpr[fs], c.fpr[ft])); }
QILIN_ALWAYS_INLINE void madd_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) { c.fpr[fd] = fpu::muladd(c, c.facc, c.fpr[fs], c.fpr[ft], false); }
QILIN_ALWAYS_INLINE void msub_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) { c.fpr[fd] = fpu::muladd(c, c.facc, c.fpr[fs], c.fpr[ft], true); }
QILIN_ALWAYS_INLINE void madda_s(Cpu& c, unsigned fs, unsigned ft) { c.facc = fpu::muladd(c, c.facc, c.fpr[fs], c.fpr[ft], false); }
QILIN_ALWAYS_INLINE void msuba_s(Cpu& c, unsigned fs, unsigned ft) { c.facc = fpu::muladd(c, c.facc, c.fpr[fs], c.fpr[ft], true); }

QILIN_ALWAYS_INLINE void div_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) {
    const vuf::Res r = vuf::div(c.fpr[fs], c.fpr[ft]);
    fpu::set_diou(c, r.flags);
    c.fpr[fd] = r.v;
}
QILIN_ALWAYS_INLINE void sqrt_s(Cpu& c, unsigned fd, unsigned ft) {
    const vuf::Res r = vuf::sqrt(c.fpr[ft]);
    fpu::set_diou(c, r.flags);
    c.fpr[fd] = r.v;
}
QILIN_ALWAYS_INLINE void rsqrt_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) {
    const vuf::Res r = vuf::rsqrt(c.fpr[fs], c.fpr[ft]);
    fpu::set_diou(c, r.flags);
    c.fpr[fd] = r.v;
}

// abs/neg/max/min work on the bits (no flushing) and clear O and U; mov changes no flag.
QILIN_ALWAYS_INLINE void abs_s(Cpu& c, unsigned fd, unsigned fs) {
    fpu::set_ou(c, 0);
    c.fpr[fd] = c.fpr[fs] & vuf::kMag;
}
QILIN_ALWAYS_INLINE void neg_s(Cpu& c, unsigned fd, unsigned fs) {
    fpu::set_ou(c, 0);
    c.fpr[fd] = c.fpr[fs] ^ vuf::kSign;
}
QILIN_ALWAYS_INLINE void mov_s(Cpu& c, unsigned fd, unsigned fs) { c.fpr[fd] = c.fpr[fs]; }
QILIN_ALWAYS_INLINE void max_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) {
    fpu::set_ou(c, 0);
    c.fpr[fd] = vuf::max(c.fpr[fs], c.fpr[ft]);
}
QILIN_ALWAYS_INLINE void min_s(Cpu& c, unsigned fd, unsigned fs, unsigned ft) {
    fpu::set_ou(c, 0);
    c.fpr[fd] = vuf::min(c.fpr[fs], c.fpr[ft]);
}

// Compares set or clear C (numeric order: denormals are zero, +0 == -0).
QILIN_ALWAYS_INLINE void set_c(Cpu& c, bool v) { c.fcr31 = v ? (c.fcr31 | fpu::kC) : (c.fcr31 & ~fpu::kC); }
QILIN_ALWAYS_INLINE void c_f_s(Cpu& c) { set_c(c, false); }
QILIN_ALWAYS_INLINE void c_eq_s(Cpu& c, unsigned fs, unsigned ft) { set_c(c, vuf::num_key(c.fpr[fs]) == vuf::num_key(c.fpr[ft])); }
QILIN_ALWAYS_INLINE void c_lt_s(Cpu& c, unsigned fs, unsigned ft) { set_c(c, vuf::num_key(c.fpr[fs]) < vuf::num_key(c.fpr[ft])); }
QILIN_ALWAYS_INLINE void c_le_s(Cpu& c, unsigned fs, unsigned ft) { set_c(c, vuf::num_key(c.fpr[fs]) <= vuf::num_key(c.fpr[ft])); }
QILIN_ALWAYS_INLINE bool fpu_cond(const Cpu& c) { return (c.fcr31 & fpu::kC) != 0; }  // bc1t / bc1f

// Conversions, both truncating; cvt.w.s saturates to 0x7FFFFFFF / 0x80000000.
QILIN_ALWAYS_INLINE void cvt_s_w(Cpu& c, unsigned fd, unsigned fs) { c.fpr[fd] = vuf::from_int(c.fpr[fs], 0); }
QILIN_ALWAYS_INLINE void cvt_w_s(Cpu& c, unsigned fd, unsigned fs) { c.fpr[fd] = vuf::to_int(c.fpr[fs], 0); }

// Moves to and from the control registers: FCR0 (read only) and FCR31. Anything else is fatal.
inline uint32_t cfc1(Cpu& c, unsigned fs) {
    if (fs == 31) return c.fcr31;
    if (fs == 0) return fpu::kFcr0;
    rt::fatal("ee: cfc1 from FPU control register %u at 0x%08x", fs, c.pc);
}
inline void ctc1(Cpu& c, unsigned fs, uint32_t v) {
    if (fs == 31) {
        c.fcr31 = v;
        return;
    }
    if (fs == 0) return;  // read only
    rt::fatal("ee: ctc1 to FPU control register %u at 0x%08x", fs, c.pc);
}
// mfc1/mtc1: rt = sign-extended fpr bits / fpr = rt's low word (plain code in the lifter is fine too).
QILIN_ALWAYS_INLINE void mfc1(Cpu& c, unsigned rt, unsigned fs) {
    if (rt) c.gpr[rt].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(c.fpr[fs])));
}
QILIN_ALWAYS_INLINE void mtc1(Cpu& c, unsigned rt, unsigned fs) { c.fpr[fs] = c.gpr[rt].w[0]; }

}  // namespace qilin::rt::ee
