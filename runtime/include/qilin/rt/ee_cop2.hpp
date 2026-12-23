// COP2 in macro mode: VU0's instructions as the EE issues them, on Cpu::vf/vi/vacc/vq/vi_reg/vr/vstatus/vmac/vclip.
// Float arithmetic is vu_float.hpp's; docs/ee-ops.md has the semantics, flag rules and every helper's signature.
//
// `dest` is the instruction's 4-bit field mask in encoding order: x = 8, y = 4, z = 2, w = 1. Field selectors
// (bc, fsf, ftf) are 0 = x .. 3 = w. Writes to vf0 and vi0 are dropped.
#pragma once

#include <cstdint>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/vu_float.hpp"

namespace qilin::rt::ee {

namespace cop2 {

// Status flag bits (the sticky copies are 6 bits higher).
inline constexpr uint32_t kZ = 1, kS = 2, kU = 4, kO = 8, kI = 16, kD = 32;
inline constexpr uint32_t kVu0Data = 0x11004000u;  // VU0 data memory as the EE sees it (4 KiB, wraps)
inline uint32_t g_cmsar0 = 0;                     // CMSAR0 (ctc2 $27), the start for vcallmsr

QILIN_ALWAYS_INLINE constexpr bool has(unsigned dest, int i) { return (dest >> (3 - i)) & 1u; }

// A field's MAC bits from its result.
QILIN_ALWAYS_INLINE uint32_t mac_bits(int i, vuf::Res r) {
    uint32_t m = 0;
    if ((r.v & vuf::kMag) == 0) m |= 1u << (3 - i);
    if (r.v & vuf::kSign) m |= 1u << (7 - i);
    if (r.flags & vuf::kU) m |= 1u << (11 - i);
    if (r.flags & vuf::kO) m |= 1u << (15 - i);
    return m;
}
QILIN_ALWAYS_INLINE void set_mac(Cpu& c, uint32_t mac) {
    c.vmac = mac;
    uint32_t st = 0;
    if (mac & 0x000Fu) st |= kZ;
    if (mac & 0x00F0u) st |= kS;
    if (mac & 0x0F00u) st |= kU;
    if (mac & 0xF000u) st |= kO;
    c.vstatus = (c.vstatus & ~0xFu) | st | (st << 6);
}
QILIN_ALWAYS_INLINE void set_div(Cpu& c, unsigned f) {
    uint32_t st = 0;
    if (f & vuf::kI) st |= kI;
    if (f & vuf::kD) st |= kD;
    c.vstatus = (c.vstatus & ~(kI | kD)) | st | (st << 6);
}

QILIN_ALWAYS_INLINE Vf splat(uint32_t v) { return Vf{{v, v, v, v}}; }

// The arithmetic kinds of the upper instructions.
enum class K { add, sub, mul, madd, msub };
template <K k>
QILIN_ALWAYS_INLINE vuf::Res arith(uint32_t acc, uint32_t a, uint32_t b) {
    if constexpr (k == K::add) return vuf::add(a, b);
    if constexpr (k == K::sub) return vuf::sub(a, b);
    if constexpr (k == K::mul) return vuf::mul(a, b);
    if constexpr (k == K::madd || k == K::msub) {
        const vuf::Res p = vuf::mul(a, b);
        vuf::Res r = k == K::madd ? vuf::add(acc, p.v) : vuf::sub(acc, p.v);
        // An overflowing product (clamped to +-max) overflows the sum; an underflowing one is a zero added, the sum
        // is the accumulator, which didn't underflow: U is the sum's own. The micro-mode translation's rule
        // (vu_ops.hpp, the VU difftest's reference): the same madd/msub in macro mode set U where micro mode didn't.
        r.flags |= p.flags & vuf::kO;
        return r;
    }
}

// out: the destination (nullptr: vf0, results dropped but flags kept). s, t: the operands per field.
template <K k>
QILIN_ALWAYS_INLINE void upper(Cpu& c, unsigned dest, Vf* out, const Vf s, const Vf t) {
    const Vf acc = c.vacc;
    Vf r = out ? *out : Vf{};
    uint32_t mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!has(dest, i)) continue;
        const vuf::Res x = arith<k>(acc.u[i], s.u[i], t.u[i]);
        r.u[i] = x.v;
        mac |= mac_bits(i, x);
    }
    if (out) *out = r;
    set_mac(c, mac);
}
QILIN_ALWAYS_INLINE Vf* fd_ptr(Cpu& c, unsigned fd) { return fd ? &c.vf[fd] : nullptr; }

}  // namespace cop2

// --- Upper arithmetic: v<op>, v<op>bc, v<op>q, v<op>i and the accumulator forms v<op>a, v<op>abc, v<op>aq, v<op>ai. ---
#define QILIN_COP2_FAMILY(op, k)                                                                                      \
    QILIN_ALWAYS_INLINE void v##op(Cpu& c, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {                     \
        cop2::upper<k>(c, dest, cop2::fd_ptr(c, fd), c.vf[fs], c.vf[ft]);                                              \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##bc(Cpu& c, unsigned dest, unsigned fd, unsigned fs, unsigned ft, unsigned bc) {    \
        cop2::upper<k>(c, dest, cop2::fd_ptr(c, fd), c.vf[fs], cop2::splat(c.vf[ft].u[bc & 3])); \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##q(Cpu& c, unsigned dest, unsigned fd, unsigned fs) {                               \
        cop2::upper<k>(c, dest, cop2::fd_ptr(c, fd), c.vf[fs], cop2::splat(c.vq));                                     \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##i(Cpu& c, unsigned dest, unsigned fd, unsigned fs) {                               \
        cop2::upper<k>(c, dest, cop2::fd_ptr(c, fd), c.vf[fs], cop2::splat(c.vi_reg));                                 \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##a(Cpu& c, unsigned dest, unsigned fs, unsigned ft) {                               \
        cop2::upper<k>(c, dest, &c.vacc, c.vf[fs], c.vf[ft]);                                                          \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##abc(Cpu& c, unsigned dest, unsigned fs, unsigned ft, unsigned bc) {                \
        cop2::upper<k>(c, dest, &c.vacc, c.vf[fs], cop2::splat(c.vf[ft].u[bc & 3]));                                   \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##aq(Cpu& c, unsigned dest, unsigned fs) {                                           \
        cop2::upper<k>(c, dest, &c.vacc, c.vf[fs], cop2::splat(c.vq));                                                 \
    }                                                                                                                  \
    QILIN_ALWAYS_INLINE void v##op##ai(Cpu& c, unsigned dest, unsigned fs) {                                           \
        cop2::upper<k>(c, dest, &c.vacc, c.vf[fs], cop2::splat(c.vi_reg));                                             \
    }

QILIN_COP2_FAMILY(add, cop2::K::add)
QILIN_COP2_FAMILY(sub, cop2::K::sub)
QILIN_COP2_FAMILY(mul, cop2::K::mul)
QILIN_COP2_FAMILY(madd, cop2::K::madd)
QILIN_COP2_FAMILY(msub, cop2::K::msub)
#undef QILIN_COP2_FAMILY

// Outer product: acc.xyz = fs.yzx * ft.zxy; fd.xyz = acc.xyz - fs.yzx * ft.zxy. (w untouched, MAC over xyz.)
QILIN_ALWAYS_INLINE void vopmula(Cpu& c, unsigned fs, unsigned ft) {
    const Vf s = c.vf[fs], t = c.vf[ft];
    cop2::upper<cop2::K::mul>(c, 0xE, &c.vacc, Vf{{s.u[1], s.u[2], s.u[0], 0}}, Vf{{t.u[2], t.u[0], t.u[1], 0}});
}
QILIN_ALWAYS_INLINE void vopmsub(Cpu& c, unsigned fd, unsigned fs, unsigned ft) {
    const Vf s = c.vf[fs], t = c.vf[ft];
    cop2::upper<cop2::K::msub>(c, 0xE, cop2::fd_ptr(c, fd), Vf{{s.u[1], s.u[2], s.u[0], 0}}, Vf{{t.u[2], t.u[0], t.u[1], 0}});
}

// --- Upper ops without flags: max/min (bit order, as the FPU's), abs, conversions. ---
namespace cop2 {
template <typename F>
QILIN_ALWAYS_INLINE void map(Cpu& c, unsigned dest, unsigned fd, F f) {
    if (!fd) return;
    for (int i = 0; i < 4; ++i)
        if (has(dest, i)) c.vf[fd].u[i] = f(i);
}
}  // namespace cop2
QILIN_ALWAYS_INLINE void vmax(Cpu& c, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    const Vf s = c.vf[fs], t = c.vf[ft];
    cop2::map(c, dest, fd, [&](int i) { return vuf::max(s.u[i], t.u[i]); });
}
QILIN_ALWAYS_INLINE void vmaxbc(Cpu& c, unsigned dest, unsigned fd, unsigned fs, unsigned ft, unsigned bc) {
    const Vf s = c.vf[fs];
    const uint32_t t = c.vf[ft].u[bc & 3];
    cop2::map(c, dest, fd, [&](int i) { return vuf::max(s.u[i], t); });
}
QILIN_ALWAYS_INLINE void vmaxi(Cpu& c, unsigned dest, unsigned fd, unsigned fs) {
    const Vf s = c.vf[fs];
    const uint32_t t = c.vi_reg;
    cop2::map(c, dest, fd, [&](int i) { return vuf::max(s.u[i], t); });
}
QILIN_ALWAYS_INLINE void vmini(Cpu& c, unsigned dest, unsigned fd, unsigned fs, unsigned ft) {
    const Vf s = c.vf[fs], t = c.vf[ft];
    cop2::map(c, dest, fd, [&](int i) { return vuf::min(s.u[i], t.u[i]); });
}
QILIN_ALWAYS_INLINE void vminibc(Cpu& c, unsigned dest, unsigned fd, unsigned fs, unsigned ft, unsigned bc) {
    const Vf s = c.vf[fs];
    const uint32_t t = c.vf[ft].u[bc & 3];
    cop2::map(c, dest, fd, [&](int i) { return vuf::min(s.u[i], t); });
}
QILIN_ALWAYS_INLINE void vminii(Cpu& c, unsigned dest, unsigned fd, unsigned fs) {
    const Vf s = c.vf[fs];
    const uint32_t t = c.vi_reg;
    cop2::map(c, dest, fd, [&](int i) { return vuf::min(s.u[i], t); });
}
QILIN_ALWAYS_INLINE void vabs(Cpu& c, unsigned dest, unsigned ft, unsigned fs) {
    const Vf s = c.vf[fs];
    cop2::map(c, dest, ft, [&](int i) { return s.u[i] & vuf::kMag; });
}
#define QILIN_COP2_CONV(n)                                                                   \
    QILIN_ALWAYS_INLINE void vftoi##n(Cpu& c, unsigned dest, unsigned ft, unsigned fs) {     \
        const Vf s = c.vf[fs];                                                               \
        cop2::map(c, dest, ft, [&](int i) { return vuf::to_int(s.u[i], n); });               \
    }                                                                                        \
    QILIN_ALWAYS_INLINE void vitof##n(Cpu& c, unsigned dest, unsigned ft, unsigned fs) {     \
        const Vf s = c.vf[fs];                                                               \
        cop2::map(c, dest, ft, [&](int i) { return vuf::from_int(s.u[i], n); });             \
    }
QILIN_COP2_CONV(0)
QILIN_COP2_CONV(4)
QILIN_COP2_CONV(12)
QILIN_COP2_CONV(15)
#undef QILIN_COP2_CONV

// Clip: fs.x/y/z against +-|ft.w| (numeric order), 6 new bits (+x -x +y -y +z -z) shifted into the 24-bit flag.
QILIN_ALWAYS_INLINE void vclip(Cpu& c, unsigned fs, unsigned ft) {
    const int64_t w = vuf::num_key(c.vf[ft].u[3] & vuf::kMag);
    uint32_t bits = 0;
    for (int i = 0; i < 3; ++i) {
        const int64_t v = vuf::num_key(c.vf[fs].u[i]);
        if (v > w) bits |= 1u << (2 * i);
        if (v < -w) bits |= 2u << (2 * i);
    }
    c.vclip = ((c.vclip << 6) | bits) & 0xFFFFFFu;
}
QILIN_ALWAYS_INLINE void vnop(Cpu&) {}

// --- Lower ops: Q unit. ---
QILIN_ALWAYS_INLINE void vdiv(Cpu& c, unsigned fs, unsigned fsf, unsigned ft, unsigned ftf) {
    const vuf::Res r = vuf::div(c.vf[fs].u[fsf & 3], c.vf[ft].u[ftf & 3]);
    c.vq = r.v;
    cop2::set_div(c, r.flags);
}
QILIN_ALWAYS_INLINE void vsqrt(Cpu& c, unsigned ft, unsigned ftf) {
    const vuf::Res r = vuf::sqrt(c.vf[ft].u[ftf & 3]);
    c.vq = r.v;
    cop2::set_div(c, r.flags);
}
QILIN_ALWAYS_INLINE void vrsqrt(Cpu& c, unsigned fs, unsigned fsf, unsigned ft, unsigned ftf) {
    const vuf::Res r = vuf::rsqrt(c.vf[fs].u[fsf & 3], c.vf[ft].u[ftf & 3]);
    c.vq = r.v;
    cop2::set_div(c, r.flags);
}
QILIN_ALWAYS_INLINE void vwaitq(Cpu&) {}  // Q is ready at once here

// --- Lower ops: integer registers (16 bits). imm is the sign-extended 5-bit immediate. ---
QILIN_ALWAYS_INLINE void set_vi(Cpu& c, unsigned i, uint32_t v) {
    if (i & 15u) c.vi[i & 15u] = static_cast<uint16_t>(v);
}
QILIN_ALWAYS_INLINE void viadd(Cpu& c, unsigned id, unsigned is, unsigned it) { set_vi(c, id, uint32_t{c.vi[is]} + c.vi[it]); }
QILIN_ALWAYS_INLINE void visub(Cpu& c, unsigned id, unsigned is, unsigned it) { set_vi(c, id, uint32_t{c.vi[is]} - c.vi[it]); }
QILIN_ALWAYS_INLINE void viand(Cpu& c, unsigned id, unsigned is, unsigned it) { set_vi(c, id, uint32_t{c.vi[is]} & c.vi[it]); }
QILIN_ALWAYS_INLINE void vior(Cpu& c, unsigned id, unsigned is, unsigned it) { set_vi(c, id, uint32_t{c.vi[is]} | c.vi[it]); }
QILIN_ALWAYS_INLINE void viaddi(Cpu& c, unsigned it, unsigned is, int32_t imm) { set_vi(c, it, c.vi[is] + static_cast<uint32_t>(imm)); }

// --- Lower ops: moves. ---
QILIN_ALWAYS_INLINE void vmove(Cpu& c, unsigned dest, unsigned ft, unsigned fs) {
    const Vf s = c.vf[fs];
    cop2::map(c, dest, ft, [&](int i) { return s.u[i]; });
}
QILIN_ALWAYS_INLINE void vmr32(Cpu& c, unsigned dest, unsigned ft, unsigned fs) {
    const Vf s = c.vf[fs];
    cop2::map(c, dest, ft, [&](int i) { return s.u[(i + 1) & 3]; });
}
QILIN_ALWAYS_INLINE void vmfir(Cpu& c, unsigned dest, unsigned ft, unsigned is) {
    const uint32_t v = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(c.vi[is])));
    cop2::map(c, dest, ft, [&](int) { return v; });
}
QILIN_ALWAYS_INLINE void vmtir(Cpu& c, unsigned it, unsigned fs, unsigned fsf) { set_vi(c, it, c.vf[fs].u[fsf & 3]); }

// --- Lower ops: VU0 data memory (address = vi * 16, wrapping at 4 KiB), through the machine's bus. ---
namespace cop2 {
QILIN_ALWAYS_INLINE uint32_t addr(uint32_t vi) { return kVu0Data + ((vi & 0xFFu) << 4); }
QILIN_ALWAYS_INLINE void lq(Cpu& c, unsigned dest, unsigned ft, uint32_t vi) {
    const U128 q = load<U128>(c, addr(vi));
    map(c, dest, ft, [&](int i) { return q.w[i]; });
}
QILIN_ALWAYS_INLINE void sq(Cpu& c, unsigned dest, unsigned fs, uint32_t vi) {
    U128 q = load<U128>(c, addr(vi));
    for (int i = 0; i < 4; ++i)
        if (has(dest, i)) q.w[i] = c.vf[fs].u[i];
    store<U128>(c, addr(vi), q);
}
}  // namespace cop2
QILIN_ALWAYS_INLINE void vlqi(Cpu& c, unsigned dest, unsigned ft, unsigned is) {
    cop2::lq(c, dest, ft, c.vi[is]);
    set_vi(c, is, c.vi[is] + 1u);
}
QILIN_ALWAYS_INLINE void vsqi(Cpu& c, unsigned dest, unsigned fs, unsigned it) {
    cop2::sq(c, dest, fs, c.vi[it]);
    set_vi(c, it, c.vi[it] + 1u);
}
QILIN_ALWAYS_INLINE void vlqd(Cpu& c, unsigned dest, unsigned ft, unsigned is) {
    set_vi(c, is, c.vi[is] - 1u);
    cop2::lq(c, dest, ft, is ? c.vi[is] : 0xFFFFu);
}
QILIN_ALWAYS_INLINE void vsqd(Cpu& c, unsigned dest, unsigned fs, unsigned it) {
    set_vi(c, it, c.vi[it] - 1u);
    cop2::sq(c, dest, fs, it ? c.vi[it] : 0xFFFFu);
}
// vilwr: it = the low 16 bits of the word of the first field in dest; viswr: each field in dest = it (zero-extended).
QILIN_ALWAYS_INLINE void vilwr(Cpu& c, unsigned dest, unsigned it, unsigned is) {
    const U128 q = load<U128>(c, cop2::addr(c.vi[is]));
    for (int i = 0; i < 4; ++i)
        if (cop2::has(dest, i)) {
            set_vi(c, it, q.w[i]);
            return;
        }
}
QILIN_ALWAYS_INLINE void viswr(Cpu& c, unsigned dest, unsigned it, unsigned is) {
    const uint32_t a = cop2::addr(c.vi[is]);
    U128 q = load<U128>(c, a);
    for (int i = 0; i < 4; ++i)
        if (cop2::has(dest, i)) q.w[i] = c.vi[it];
    store<U128>(c, a, q);
}

// --- Lower ops: the random number register R (23-bit LFSR under exponent 0x7F). ---
QILIN_ALWAYS_INLINE void vrinit(Cpu& c, unsigned fs, unsigned fsf) { c.vr = 0x3F800000u | (c.vf[fs].u[fsf & 3] & 0x7FFFFFu); }
QILIN_ALWAYS_INLINE void vrxor(Cpu& c, unsigned fs, unsigned fsf) { c.vr = 0x3F800000u | ((c.vr ^ c.vf[fs].u[fsf & 3]) & 0x7FFFFFu); }
QILIN_ALWAYS_INLINE void vrget(Cpu& c, unsigned dest, unsigned ft) {
    const uint32_t r = c.vr;
    cop2::map(c, dest, ft, [&](int) { return r; });
}
QILIN_ALWAYS_INLINE void vrnext(Cpu& c, unsigned dest, unsigned ft) {
    const uint32_t x = c.vr & 0x7FFFFFu;
    const uint32_t bit = ((x >> 4) ^ (x >> 22)) & 1u;
    c.vr = 0x3F800000u | (((x << 1) | bit) & 0x7FFFFFu);
    vrget(c, dest, ft);
}

// --- COP2 moves: qmfc2/qmtc2 (128 bits), cfc2/ctc2 (control registers; cfc2's value is sign-extended by the caller). ---
QILIN_ALWAYS_INLINE void qmfc2(Cpu& c, unsigned rt, unsigned fd) {
    if (rt) std::memcpy(&c.gpr[rt], &c.vf[fd], 16);
}
QILIN_ALWAYS_INLINE void qmtc2(Cpu& c, unsigned rt, unsigned fd) {
    if (fd) std::memcpy(&c.vf[fd], &c.gpr[rt], 16);
}
inline uint32_t cfc2(Cpu& c, unsigned rd) {
    if (rd < 16) return c.vi[rd];
    switch (rd) {
    case 16: return c.vstatus;
    case 17: return c.vmac;
    case 18: return c.vclip;
    case 20: return c.vr;
    case 21: return c.vi_reg;
    case 22: return c.vq;
    case 27: return cop2::g_cmsar0;
    case 28: return 0;  // FBRST
    case 29: return 0;  // VPU-STAT: VU0 is never busy (vcallms runs to its end), VU1 is the machine's
    default: break;
    }
    rt::fatal("ee: cfc2 from COP2 control register %u at 0x%08x", rd, c.pc);
}
inline void ctc2(Cpu& c, unsigned rd, uint32_t v) {
    if (rd < 16) {
        set_vi(c, rd, v);
        return;
    }
    switch (rd) {
    case 16: c.vstatus = (c.vstatus & 0x3Fu) | (v & 0xFC0u); return;  // only the sticky bits are writable
    case 17: return;                                                    // MAC: read only
    case 18: c.vclip = v & 0xFFFFFFu; return;
    case 20: c.vr = 0x3F800000u | (v & 0x7FFFFFu); return;
    case 21: c.vi_reg = v; return;
    case 22: c.vq = v; return;
    case 27: cop2::g_cmsar0 = v & 0xFFFFu; return;
    case 28: return;  // FBRST: resets/breaks of an idle VU0 change nothing here
    default: break;
    }
    rt::fatal("ee: ctc2 0x%08x to COP2 control register %u at 0x%08x", v, rd, c.pc);
}
QILIN_ALWAYS_INLINE void vcallms(Cpu& c, uint32_t start) { c.bus->vu0_callms(c, start); }
QILIN_ALWAYS_INLINE void vcallmsr(Cpu& c) { c.bus->vu0_callms(c, cop2::g_cmsar0); }

}  // namespace qilin::rt::ee
