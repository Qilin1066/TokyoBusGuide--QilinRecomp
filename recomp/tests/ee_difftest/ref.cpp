// The reference interpreter (see ref.hpp). Written from docs/ee-ops.md, not from the helpers.
//
// Floats: a PS2 single decodes to an exact double (24-bit mantissa, exponent 255 included: 2^128 fits a double).
// Every intermediate below is exact in a double, so the only rounding is the explicit truncation in `enc`:
// - add/sub: the smaller operand is cut to the larger's ulp grid (2^k) first; both are then multiples of 2^k below
//   2^(k+25), so their sum is exact;
// - mul: a 24 x 24-bit product (48 bits) is exact;
// - div: q = a/b is rounded to nearest by the host; its truncation t is corrected down one ulp when t*b (exact,
//   48 bits) exceeds a, the one case where rounding moved q onto or past a representable value;
// - sqrt: likewise with t*t against x.
#include "ref.hpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <string>

namespace ee_difftest {

using qilin::rt::ee::Cpu;
using qilin::rt::ee::U128;
using qilin::rt::ee::Vf;

namespace {

// --- Lanes. ---
int64_t lane(const U128& r, int bits, int i, bool sgn) {
    const uint64_t word = r.d[(i * bits) / 64];
    const int off = (i * bits) % 64;
    uint64_t v = bits == 64 ? word : (word >> off) & ((uint64_t{1} << bits) - 1);
    if (sgn && bits < 64 && ((v >> (bits - 1)) & 1)) v |= ~((uint64_t{1} << bits) - 1);
    return static_cast<int64_t>(v);
}
void set_lane(U128& r, int bits, int i, int64_t v) {
    const int off = (i * bits) % 64;
    uint64_t& word = r.d[(i * bits) / 64];
    if (bits == 64) {
        word = static_cast<uint64_t>(v);
        return;
    }
    const uint64_t m = ((uint64_t{1} << bits) - 1) << off;
    word = (word & ~m) | ((static_cast<uint64_t>(v) << off) & m);
}
int64_t clamp(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : (v > hi ? hi : v); }
uint64_t sx(int64_t v32) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(v32)))); }

void wr(Cpu& c, unsigned rd, const U128& v) {
    if (rd != 0) c.gpr[rd] = v;
}

// --- Floats. ---
struct F {
    double v;  // signed value (zeros: 0.0 with neg giving the sign)
    bool neg;
    bool zero;
};
F dec(uint32_t x) {
    const int e = static_cast<int>((x >> 23) & 255);
    const bool n = (x >> 31) != 0;
    if (e == 0) return {0.0, n, true};
    const double m = std::ldexp(static_cast<double>((x & 0x7FFFFF) | 0x800000), e - 150);
    return {n ? -m : m, n, false};
}
struct Out {
    uint32_t bits;
    bool o = false, u = false, d = false, i = false;
};
// Truncate an exact value to PS2 single.
Out enc(double v, bool neg_zero = false) {
    if (v == 0) return {neg_zero ? 0x80000000u : 0u};
    const bool neg = v < 0;
    const double mag = std::fabs(v);
    const uint32_t s = neg ? 0x80000000u : 0u;
    const int e = std::ilogb(mag);
    const int be = e + 127;
    if (be > 255) return {s | 0x7FFFFFFFu, true};
    if (be < 1) {
        Out o{s};
        o.u = true;
        return o;
    }
    const double m = std::trunc(std::ldexp(mag, 23 - e));
    return {s | (static_cast<uint32_t>(be) << 23) | (static_cast<uint32_t>(m) & 0x7FFFFFu)};
}

Out f_add(uint32_t a, uint32_t b) {
    const F A = dec(a), B = dec(b);
    if (A.zero && B.zero) return {(A.neg && B.neg) ? 0x80000000u : 0u};
    if (A.zero) return {b};
    if (B.zero) return {a};
    double big = A.v, small = B.v;
    if (std::fabs(small) > std::fabs(big)) std::swap(big, small);
    const int k = std::ilogb(big) - 23;
    small = std::ldexp(std::trunc(std::ldexp(small, -k)), k);
    const double sum = big + small;
    return enc(sum);  // an exact zero is +0
}
Out f_sub(uint32_t a, uint32_t b) { return f_add(a, b ^ 0x80000000u); }
Out f_mul(uint32_t a, uint32_t b) {
    const F A = dec(a), B = dec(b);
    if (A.zero || B.zero) return {(A.neg != B.neg) ? 0x80000000u : 0u};
    const Out o = enc(A.v * B.v);
    return o;
}
// The largest PS2 single magnitude below t (t a positive single value as a double): one ulp down, where a power of
// two steps by the finer ulp of the binade below.
double step_down(double t) {
    const int e = std::ilogb(t);
    const bool pow2 = t == std::ldexp(1.0, e);
    return t - std::ldexp(1.0, e - (pow2 ? 24 : 23));
}
Out f_div(uint32_t a, uint32_t b) {
    const F A = dec(a), B = dec(b);
    const bool neg = A.neg != B.neg;
    if (B.zero) {
        Out o{(neg ? 0x80000000u : 0u) | 0x7FFFFFFFu};
        if (A.zero) o.i = true;
        else o.d = true;
        return o;
    }
    if (A.zero) return {neg ? 0x80000000u : 0u};
    const double x = std::fabs(A.v), y = std::fabs(B.v);
    double q = x / y;
    // truncate q to 24 significant bits
    const int e = std::ilogb(q);
    double t = std::ldexp(std::trunc(std::ldexp(q, 23 - e)), e - 23);
    if (t * y > x) t = step_down(t);
    return enc(neg ? -t : t);
}
Out f_sqrt(uint32_t b) {
    const F B = dec(b);
    if (B.zero) return {0};
    const double x = std::fabs(B.v);
    const double s = std::sqrt(x);
    const int e = std::ilogb(s);
    double t = std::ldexp(std::trunc(std::ldexp(s, 23 - e)), e - 23);
    if (t * t > x) t = step_down(t);
    Out o = enc(t);
    o.i = B.neg;
    return o;
}
Out f_rsqrt(uint32_t a, uint32_t b) {
    const Out r = f_sqrt(b);
    Out q = f_div(a, r.bits);
    q.i = q.i || r.i;
    return q;
}
// The FPU's madd.s/msub.s take O and U from either step; the VU's (vmadd/vmsub, macro mode as micro) the product's
// O only (docs/ee-ops.md, "madd/msub").
Out f_madd(uint32_t acc, uint32_t a, uint32_t b, bool sub, bool product_u = true) {
    const Out p = f_mul(a, b);
    Out r = sub ? f_sub(acc, p.bits) : f_add(acc, p.bits);
    r.o = r.o || p.o;
    r.u = r.u || (product_u && p.u);
    return r;
}
uint32_t f_toint(uint32_t x, int frac) {
    const F X = dec(x);
    if (X.zero) return 0;
    const double v = std::trunc(std::ldexp(X.v, frac));
    const double cl = v > 2147483647.0 ? 2147483647.0 : (v < -2147483648.0 ? -2147483648.0 : v);
    return static_cast<uint32_t>(static_cast<int32_t>(static_cast<int64_t>(cl)));
}
uint32_t f_fromint(uint32_t i, int frac) {
    return enc(std::ldexp(static_cast<double>(static_cast<int32_t>(i)), -frac)).bits;
}
int32_t order_key(uint32_t x) {  // sign-magnitude as a total order
    return static_cast<int32_t>(x ^ ((static_cast<uint32_t>(static_cast<int32_t>(x) >> 31)) & 0x7FFFFFFFu));
}
uint32_t f_max(uint32_t a, uint32_t b) { return order_key(b) > order_key(a) ? b : a; }
uint32_t f_min(uint32_t a, uint32_t b) { return order_key(b) < order_key(a) ? b : a; }

// --- FPU flags. ---
constexpr uint32_t C_BIT = 0x00800000u;
void fpu_ou(Cpu& c, const Out& o) {
    c.fcr31 &= ~0x0000C000u;
    if (o.o) c.fcr31 |= 0x00008000u | 0x10u;
    if (o.u) c.fcr31 |= 0x00004000u | 0x08u;
}
void fpu_all(Cpu& c, const Out& o) {
    c.fcr31 &= ~0x0003C000u;
    fpu_ou(c, o);
    if (o.d) c.fcr31 |= 0x00010000u | 0x20u;
    if (o.i) c.fcr31 |= 0x00020000u | 0x40u;
}

// --- VU. ---
bool field(unsigned dest, int i) { return (dest & (8u >> i)) != 0; }
void vu_flags(Cpu& c, const Out (&r)[4], unsigned dest) {
    uint32_t mac = 0;
    for (int i = 0; i < 4; ++i) {
        if (!field(dest, i)) continue;
        const uint32_t bit = 8u >> i;  // x = bit 3 .. w = bit 0 within each nibble
        if ((r[i].bits & 0x7FFFFFFFu) == 0) mac |= bit;
        if (r[i].bits >> 31) mac |= bit << 4;
        if (r[i].u) mac |= bit << 8;
        if (r[i].o) mac |= bit << 12;
    }
    c.vmac = mac;
    uint32_t st = c.vstatus & ~0xFu;
    for (int k = 0; k < 4; ++k)
        if ((mac >> (4 * k)) & 0xFu) st |= (1u << k) | (1u << (k + 6));
    c.vstatus = st;
}
void vu_div_flags(Cpu& c, const Out& o) {
    c.vstatus &= ~0x30u;
    if (o.i) c.vstatus |= 0x10u | 0x400u;
    if (o.d) c.vstatus |= 0x20u | 0x800u;
}
// One upper arithmetic op: kind 0 add, 1 sub, 2 mul, 3 madd, 4 msub. tsel: -1 = vector ft, 0..3 = bc, 4 = Q, 5 = I.
void vu_arith(Cpu& c, int kind, bool to_acc, unsigned dest, unsigned fd, const Vf& s, const Vf& t) {
    const Vf acc = c.vacc;
    Out r[4] = {};
    for (int i = 0; i < 4; ++i) {
        if (!field(dest, i)) continue;
        switch (kind) {
        case 0: r[i] = f_add(s.u[i], t.u[i]); break;
        case 1: r[i] = f_sub(s.u[i], t.u[i]); break;
        case 2: r[i] = f_mul(s.u[i], t.u[i]); break;
        case 3: r[i] = f_madd(acc.u[i], s.u[i], t.u[i], false, false); break;
        default: r[i] = f_madd(acc.u[i], s.u[i], t.u[i], true, false); break;
        }
    }
    Vf* out = to_acc ? &c.vacc : (fd ? &c.vf[fd] : nullptr);
    if (out)
        for (int i = 0; i < 4; ++i)
            if (field(dest, i)) out->u[i] = r[i].bits;
    vu_flags(c, r, dest);
}
void vwrite(Cpu& c, unsigned dest, unsigned fd, const Vf& v) {
    if (fd == 0) return;
    for (int i = 0; i < 4; ++i)
        if (field(dest, i)) c.vf[fd].u[i] = v.u[i];
}
void vi_set(Cpu& c, unsigned i, int64_t v) {
    if ((i & 15) != 0) c.vi[i & 15] = static_cast<uint16_t>(v & 0xFFFF);
}
uint8_t* vmem(RefEnv& env, uint32_t vi) { return env.vu0 + (vi % 256) * 16; }

bool starts(std::string_view s, std::string_view p) { return s.substr(0, p.size()) == p; }

// --- Integer helpers. ---
void mul32(Cpu& c, unsigned p, unsigned rd, uint32_t a, uint32_t b, bool sgn, bool acc) {
    int64_t prod;
    if (sgn) prod = static_cast<int64_t>(static_cast<int32_t>(a)) * static_cast<int32_t>(b);
    else prod = static_cast<int64_t>(static_cast<uint64_t>(a) * b);
    if (acc) prod = static_cast<int64_t>(static_cast<uint64_t>(prod) + ((c.hi.d[p] << 32) | (c.lo.d[p] & 0xFFFFFFFFu)));
    c.lo.d[p] = sx(prod);
    c.hi.d[p] = sx(prod >> 32);
    if (rd) c.gpr[rd].d[0] = c.lo.d[p];
}
void sdiv(int32_t a, int32_t b, uint32_t& q, uint32_t& r) {
    if (b == 0) {
        q = a >= 0 ? 0xFFFFFFFFu : 1u;
        r = static_cast<uint32_t>(a);
        return;
    }
    const int64_t qq = static_cast<int64_t>(a) / b;  // in 64 bits: INT_MIN / -1 = 2^31 wraps to INT_MIN below
    q = static_cast<uint32_t>(qq);
    r = static_cast<uint32_t>(static_cast<int64_t>(a) - qq * b);
}

}  // namespace

bool ref_exec(std::string_view op, Cpu& c, const Args& a, RefEnv& env) {
    const std::string o(op);
    const U128 S = c.gpr[a.s], T = c.gpr[a.t];

    // ---------------- multiply/divide ----------------
    {
        const bool one = o.size() > 1 && o.back() == '1' && (starts(o, "mult") || starts(o, "madd") || starts(o, "div") || starts(o, "mf") || starts(o, "mt"));
        const std::string base = one ? o.substr(0, o.size() - 1) : o;
        const unsigned p = one ? 1 : 0;
        if (base == "mult" || base == "multu" || base == "madd" || base == "maddu") {
            mul32(c, p, a.d, S.w[0], T.w[0], base.back() != 'u', starts(base, "madd"));
            return true;
        }
        if (base == "div") {
            uint32_t q, r;
            sdiv(S.sw[0], T.sw[0], q, r);
            c.lo.d[p] = sx(q), c.hi.d[p] = sx(r);
            return true;
        }
        if (base == "divu") {
            const uint32_t x = S.w[0], y = T.w[0];
            c.lo.d[p] = sx(y == 0 ? 0xFFFFFFFFu : x / y);
            c.hi.d[p] = sx(y == 0 ? x : x % y);
            return true;
        }
        if (base == "mfhi" || base == "mflo") {
            if (a.d) c.gpr[a.d].d[0] = (base == "mfhi" ? c.hi : c.lo).d[p];
            return true;
        }
        if (base == "mthi" || base == "mtlo") {
            (base == "mthi" ? c.hi : c.lo).d[p] = S.d[0];
            return true;
        }
    }

    // ---------------- MMI: lane arithmetic ----------------
    struct LaneOp {
        const char* name;
        int bits;
        int kind;  // 0 wrap add, 1 wrap sub, 2 sat add signed, 3 sat sub signed, 4 sat add unsigned, 5 sat sub unsigned,
                   // 6 cgt, 7 ceq, 8 max, 9 min
    };
    static const LaneOp lane_ops[] = {
        {"paddw", 32, 0}, {"psubw", 32, 1}, {"paddh", 16, 0}, {"psubh", 16, 1}, {"paddb", 8, 0}, {"psubb", 8, 1},
        {"paddsw", 32, 2}, {"psubsw", 32, 3}, {"paddsh", 16, 2}, {"psubsh", 16, 3}, {"paddsb", 8, 2}, {"psubsb", 8, 3},
        {"padduw", 32, 4}, {"psubuw", 32, 5}, {"padduh", 16, 4}, {"psubuh", 16, 5}, {"paddub", 8, 4}, {"psubub", 8, 5},
        {"pcgtw", 32, 6}, {"pcgth", 16, 6}, {"pcgtb", 8, 6}, {"pceqw", 32, 7}, {"pceqh", 16, 7}, {"pceqb", 8, 7},
        {"pmaxw", 32, 8}, {"pmaxh", 16, 8}, {"pminw", 32, 9}, {"pminh", 16, 9},
    };
    for (const LaneOp& lo : lane_ops) {
        if (o != lo.name) continue;
        const int n = 128 / lo.bits;
        const int64_t smax = (int64_t{1} << (lo.bits - 1)) - 1, smin = -smax - 1, umax = (int64_t{1} << lo.bits) - 1;
        U128 r{};
        for (int i = 0; i < n; ++i) {
            const bool uns = lo.kind == 4 || lo.kind == 5;
            const int64_t x = lane(S, lo.bits, i, !uns), y = lane(T, lo.bits, i, !uns);
            int64_t v = 0;
            switch (lo.kind) {
            case 0: v = x + y; break;
            case 1: v = x - y; break;
            case 2: v = clamp(x + y, smin, smax); break;
            case 3: v = clamp(x - y, smin, smax); break;
            case 4: v = clamp(x + y, 0, umax); break;
            case 5: v = clamp(x - y, 0, umax); break;
            case 6: v = x > y ? -1 : 0; break;
            case 7: v = x == y ? -1 : 0; break;
            case 8: v = x > y ? x : y; break;
            default: v = x < y ? x : y; break;
            }
            set_lane(r, lo.bits, i, v);
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "pand" || o == "por" || o == "pxor" || o == "pnor") {
        U128 r;
        for (int i = 0; i < 2; ++i) {
            const uint64_t x = S.d[i], y = T.d[i];
            r.d[i] = o == "pand" ? (x & y) : o == "por" ? (x | y) : o == "pxor" ? (x ^ y) : ~(x | y);
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "pabsw" || o == "pabsh") {
        const int bits = o == "pabsw" ? 32 : 16;
        const int64_t smax = (int64_t{1} << (bits - 1)) - 1;
        U128 r{};
        for (int i = 0; i < 128 / bits; ++i) set_lane(r, bits, i, clamp(std::llabs(lane(T, bits, i, true)), 0, smax));
        wr(c, a.d, r);
        return true;
    }
    if (o == "padsbh") {
        U128 r{};
        for (int i = 0; i < 8; ++i) set_lane(r, 16, i, i < 4 ? lane(S, 16, i, false) - lane(T, 16, i, false) : lane(S, 16, i, false) + lane(T, 16, i, false));
        wr(c, a.d, r);
        return true;
    }
    if (o == "plzcw") {
        if (a.d) {
            for (int i = 0; i < 2; ++i) {
                const int32_t v = S.sw[i];
                int n = 0;
                for (int b = 30; b >= 0 && (((v >> b) & 1) == ((v >> 31) & 1)); --b) ++n;
                c.gpr[a.d].w[i] = static_cast<uint32_t>(n);
            }
        }
        return true;
    }
    // Interleaves: element 2i from rt, 2i+1 from rs, of the lower (l) or upper (u) half's elements.
    if (o == "pextlw" || o == "pextuw" || o == "pextlh" || o == "pextuh" || o == "pextlb" || o == "pextub") {
        const int bits = o[5] == 'w' ? 32 : o[5] == 'h' ? 16 : 8;
        const int half = 64 / bits, base = o[4] == 'u' ? half : 0;
        U128 r{};
        for (int i = 0; i < half; ++i) {
            set_lane(r, bits, 2 * i, lane(T, bits, base + i, false));
            set_lane(r, bits, 2 * i + 1, lane(S, bits, base + i, false));
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "ppacw" || o == "ppach" || o == "ppacb") {
        const int bits = o[4] == 'w' ? 32 : o[4] == 'h' ? 16 : 8;
        const int half = 64 / bits;
        U128 r{};
        for (int i = 0; i < half; ++i) {
            set_lane(r, bits, i, lane(T, bits, 2 * i, false));
            set_lane(r, bits, half + i, lane(S, bits, 2 * i, false));
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "pext5" || o == "ppac5") {
        U128 r{};
        for (int i = 0; i < 4; ++i) {
            const uint32_t v = T.w[i];
            uint32_t x = 0;
            for (int k = 0; k < 3; ++k) {
                if (o == "pext5") x |= ((v >> (5 * k)) & 31u) << (8 * k + 3);
                else x |= ((v >> (8 * k + 3)) & 31u) << (5 * k);
            }
            if (o == "pext5") x |= ((v >> 15) & 1u) << 31;
            else x |= (v >> 31) << 15;
            r.w[i] = x;
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "pcpyld" || o == "pcpyud" || o == "pcpyh") {
        U128 r{};
        if (o == "pcpyld") r.d[0] = T.d[0], r.d[1] = S.d[0];
        else if (o == "pcpyud") r.d[0] = S.d[1], r.d[1] = T.d[1];
        else
            for (int i = 0; i < 8; ++i) set_lane(r, 16, i, lane(T, 16, i < 4 ? 0 : 4, false));
        wr(c, a.d, r);
        return true;
    }
    if (o == "pinth" || o == "pinteh") {
        U128 r{};
        for (int i = 0; i < 4; ++i) {
            set_lane(r, 16, 2 * i, lane(T, 16, o == "pinth" ? i : 2 * i, false));
            set_lane(r, 16, 2 * i + 1, lane(S, 16, o == "pinth" ? i + 4 : 2 * i, false));
        }
        wr(c, a.d, r);
        return true;
    }
    {
        // Permutations within each doubleword (halfwords) or the quadword (words): result element i = source[p[i]].
        struct Perm {
            const char* name;
            int bits;
            int p[4];
        };
        static const Perm perms[] = {{"pexeh", 16, {2, 1, 0, 3}}, {"pexch", 16, {0, 2, 1, 3}}, {"prevh", 16, {3, 2, 1, 0}},
                                     {"pexew", 32, {2, 1, 0, 3}}, {"pexcw", 32, {0, 2, 1, 3}}, {"prot3w", 32, {1, 2, 0, 3}}};
        for (const Perm& pm : perms) {
            if (o != pm.name) continue;
            U128 r{};
            const int groups = pm.bits == 16 ? 2 : 1;
            for (int g = 0; g < groups; ++g)
                for (int i = 0; i < 4; ++i) set_lane(r, pm.bits, 4 * g + i, lane(T, pm.bits, 4 * g + pm.p[i], false));
            wr(c, a.d, r);
            return true;
        }
    }
    if (o == "psllh" || o == "psrlh" || o == "psrah" || o == "psllw" || o == "psrlw" || o == "psraw") {
        const int bits = o[4] == 'h' ? 16 : 32;
        const unsigned sh = a.sa % static_cast<unsigned>(bits);
        U128 r{};
        for (int i = 0; i < 128 / bits; ++i) {
            const int64_t v = lane(T, bits, i, o[2] == 'r' && o[3] == 'a');
            set_lane(r, bits, i, o[2] == 'l' ? (v << sh) : (v >> sh));
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "psllvw" || o == "psrlvw" || o == "psravw") {
        U128 r{};
        for (int i = 0; i < 2; ++i) {
            const unsigned sh = S.w[2 * i] % 32;
            const int64_t v = lane(T, 32, 2 * i, o == "psravw");
            r.d[i] = sx(o == "psllvw" ? (v << sh) : (v >> sh));
        }
        wr(c, a.d, r);
        return true;
    }
    // hi/lo.
    if (o == "pmfhi") return wr(c, a.d, c.hi), true;
    if (o == "pmflo") return wr(c, a.d, c.lo), true;
    if (o == "pmthi") return c.hi = S, true;
    if (o == "pmtlo") return c.lo = S, true;
    if (starts(o, "pmfhl_")) {
        const std::string f = o.substr(6);
        U128 r{};
        for (int g = 0; g < 2; ++g) {  // per doubleword: LO and HI words 2g, 2g+1
            const int64_t l0 = lane(c.lo, 32, 2 * g, true), l1 = lane(c.lo, 32, 2 * g + 1, true);
            const int64_t h0 = lane(c.hi, 32, 2 * g, true), h1 = lane(c.hi, 32, 2 * g + 1, true);
            if (f == "lw") set_lane(r, 32, 2 * g, l0), set_lane(r, 32, 2 * g + 1, h0);
            else if (f == "uw") set_lane(r, 32, 2 * g, l1), set_lane(r, 32, 2 * g + 1, h1);
            else if (f == "slw") {
                const int64_t v = static_cast<int64_t>((static_cast<uint64_t>(h0) << 32) | (static_cast<uint64_t>(l0) & 0xFFFFFFFFu));
                set_lane(r, 64, g, clamp(v, INT32_MIN, INT32_MAX));
            } else if (f == "lh") {
                set_lane(r, 16, 4 * g, lane(c.lo, 16, 4 * g, false));
                set_lane(r, 16, 4 * g + 1, lane(c.lo, 16, 4 * g + 2, false));
                set_lane(r, 16, 4 * g + 2, lane(c.hi, 16, 4 * g, false));
                set_lane(r, 16, 4 * g + 3, lane(c.hi, 16, 4 * g + 2, false));
            } else if (f == "sh") {
                set_lane(r, 16, 4 * g, clamp(l0, -32768, 32767));
                set_lane(r, 16, 4 * g + 1, clamp(l1, -32768, 32767));
                set_lane(r, 16, 4 * g + 2, clamp(h0, -32768, 32767));
                set_lane(r, 16, 4 * g + 3, clamp(h1, -32768, 32767));
            } else return false;
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "pmthl_lw") {
        set_lane(c.lo, 32, 0, S.w[0]), set_lane(c.hi, 32, 0, S.w[1]);
        set_lane(c.lo, 32, 2, S.w[2]), set_lane(c.hi, 32, 2, S.w[3]);
        return true;
    }
    if (o == "pmultw" || o == "pmaddw" || o == "pmsubw" || o == "pmultuw" || o == "pmadduw") {
        const bool uns = o.back() == 'w' && o[o.size() - 2] == 'u';
        U128 r{};
        for (int g = 0; g < 2; ++g) {
            const int64_t x = lane(S, 32, 2 * g, !uns), y = lane(T, 32, 2 * g, !uns);
            uint64_t v = static_cast<uint64_t>(x) * static_cast<uint64_t>(y);
            const uint64_t old = (static_cast<uint64_t>(c.hi.w[2 * g]) << 32) | c.lo.w[2 * g];
            if (starts(o, "pmadd")) v = old + v;
            if (starts(o, "pmsub")) v = old - v;
            r.d[g] = v;
            c.lo.d[g] = sx(static_cast<int64_t>(v));
            c.hi.d[g] = sx(static_cast<int64_t>(v >> 32));
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "pdivw" || o == "pdivuw") {
        for (int g = 0; g < 2; ++g) {
            uint32_t q, m;
            if (o == "pdivw") sdiv(S.sw[2 * g], T.sw[2 * g], q, m);
            else {
                const uint32_t x = S.w[2 * g], y = T.w[2 * g];
                q = y ? x / y : 0xFFFFFFFFu;
                m = y ? x % y : x;
            }
            c.lo.d[g] = sx(q), c.hi.d[g] = sx(m);
        }
        return true;
    }
    if (o == "pdivbw") {
        for (int i = 0; i < 4; ++i) {
            uint32_t q, m;
            sdiv(S.sw[i], T.sh[0], q, m);
            set_lane(c.lo, 32, i, q), set_lane(c.hi, 32, i, m);
        }
        return true;
    }
    if (o == "pmulth" || o == "pmaddh" || o == "pmsubh") {
        // product k -> (LO or HI) word: 0 lo0, 1 lo1, 2 hi0, 3 hi1, 4 lo2, 5 lo3, 6 hi2, 7 hi3
        static const int which[8] = {0, 0, 1, 1, 0, 0, 1, 1};
        static const int word[8] = {0, 1, 0, 1, 2, 3, 2, 3};
        for (int k = 0; k < 8; ++k) {
            U128& reg = which[k] ? c.hi : c.lo;
            const int64_t p = lane(S, 16, k, true) * lane(T, 16, k, true);
            const int64_t old = lane(reg, 32, word[k], false);
            set_lane(reg, 32, word[k], o == "pmulth" ? p : (o == "pmaddh" ? old + p : old - p));
        }
        U128 r;
        r.w[0] = c.lo.w[0], r.w[1] = c.hi.w[0], r.w[2] = c.lo.w[2], r.w[3] = c.hi.w[2];
        wr(c, a.d, r);
        return true;
    }
    if (o == "phmadh" || o == "phmsbh") {
        U128 r{};
        for (int k = 0; k < 4; ++k) {
            const int64_t p0 = lane(S, 16, 2 * k, true) * lane(T, 16, 2 * k, true);
            const int64_t p1 = lane(S, 16, 2 * k + 1, true) * lane(T, 16, 2 * k + 1, true);
            const int64_t v = o == "phmadh" ? p1 + p0 : p1 - p0;
            set_lane(r, 32, k, v);
            set_lane((k & 1) ? c.hi : c.lo, 32, (k >> 1) * 2, v);
        }
        wr(c, a.d, r);
        return true;
    }
    if (o == "mfsa") return (a.d ? (c.gpr[a.d].d[0] = c.sa, 0) : 0), true;
    if (o == "mtsa") return c.sa = S.w[0] % 128, true;
    if (o == "mtsab") return c.sa = ((S.w[0] ^ static_cast<uint32_t>(a.imm)) % 16) * 8, true;
    if (o == "mtsah") return c.sa = ((S.w[0] ^ static_cast<uint32_t>(a.imm)) % 8) * 16, true;
    if (o == "qfsrv") {
        uint8_t bytes[32];
        std::memcpy(bytes, &T, 16);
        std::memcpy(bytes + 16, &S, 16);
        const unsigned n = c.sa % 128;
        U128 r{};
        for (unsigned bit = 0; bit < 128; ++bit) {
            const unsigned src = bit + n;
            const unsigned v = src < 256 ? (bytes[src / 8] >> (src % 8)) & 1u : 0u;
            r.b[bit / 8] = static_cast<uint8_t>(r.b[bit / 8] | (v << (bit % 8)));
        }
        wr(c, a.d, r);
        return true;
    }

    // ---------------- FPU ----------------
    if (o == "cvt_s_w") return c.fpr[a.d] = f_fromint(c.fpr[a.s], 0), true;
    if (o == "cvt_w_s") return c.fpr[a.d] = f_toint(c.fpr[a.s], 0), true;
    if (o.size() > 2 && o.substr(o.size() - 2) == "_s" && !starts(o, "v")) {
        const std::string f = o.substr(0, o.size() - 2);
        const uint32_t fs = c.fpr[a.s], ft = c.fpr[a.t];
        if (f == "add" || f == "sub" || f == "mul") {
            const Out r = f == "add" ? f_add(fs, ft) : f == "sub" ? f_sub(fs, ft) : f_mul(fs, ft);
            fpu_ou(c, r);
            c.fpr[a.d] = r.bits;
            return true;
        }
        if (f == "adda" || f == "suba" || f == "mula") {
            const Out r = f == "adda" ? f_add(fs, ft) : f == "suba" ? f_sub(fs, ft) : f_mul(fs, ft);
            fpu_ou(c, r);
            c.facc = r.bits;
            return true;
        }
        if (f == "madd" || f == "msub" || f == "madda" || f == "msuba") {
            const Out r = f_madd(c.facc, fs, ft, f[1] == 's');
            fpu_ou(c, r);
            (f.size() == 5 ? c.facc : c.fpr[a.d]) = r.bits;
            return true;
        }
        if (f == "div" || f == "sqrt" || f == "rsqrt") {
            const Out r = f == "div" ? f_div(fs, ft) : f == "sqrt" ? f_sqrt(ft) : f_rsqrt(fs, ft);
            fpu_all(c, r);
            c.fpr[a.d] = r.bits;
            return true;
        }
        if (f == "abs" || f == "neg" || f == "max" || f == "min") {
            c.fcr31 &= ~0xC000u;
            c.fpr[a.d] = f == "abs" ? (fs & 0x7FFFFFFFu) : f == "neg" ? (fs ^ 0x80000000u) : f == "max" ? f_max(fs, ft) : f_min(fs, ft);
            return true;
        }
        if (f == "mov") return c.fpr[a.d] = fs, true;
        if (f == "c_f" || f == "c_eq" || f == "c_lt" || f == "c_le") {
            const double x = dec(fs).v, y = dec(ft).v;
            const bool r = f == "c_eq" ? x == y : f == "c_lt" ? x < y : f == "c_le" ? x <= y : false;
            c.fcr31 = r ? (c.fcr31 | C_BIT) : (c.fcr31 & ~C_BIT);
            return true;
        }
        return false;
    }

    // ---------------- COP2 ----------------
    if (starts(o, "v")) {
        const Vf s = c.vf[a.s], t = c.vf[a.t];
        // Upper arithmetic families.
        static const char* const kinds[] = {"add", "sub", "mul", "madd", "msub"};
        for (int k = 4; k >= 0; --k) {  // longest names first (madd before add)
            const std::string kn = kinds[k];
            if (o.compare(1, kn.size(), kn) != 0) continue;
            const std::string suf = o.substr(1 + kn.size());
            const bool acc = !suf.empty() && suf[0] == 'a';
            const std::string sel = acc ? suf.substr(1) : suf;
            Vf tt;
            if (sel.empty()) tt = t;
            else if (sel == "bc") tt = Vf{{t.u[a.bc], t.u[a.bc], t.u[a.bc], t.u[a.bc]}};
            else if (sel == "q") tt = Vf{{c.vq, c.vq, c.vq, c.vq}};
            else if (sel == "i") tt = Vf{{c.vi_reg, c.vi_reg, c.vi_reg, c.vi_reg}};
            else continue;
            vu_arith(c, k, acc, a.dest, a.d, s, tt);
            return true;
        }
        if (o == "vopmula" || o == "vopmsub") {
            const Vf ss{{s.u[1], s.u[2], s.u[0], 0}}, ts{{t.u[2], t.u[0], t.u[1], 0}};
            vu_arith(c, o == "vopmula" ? 2 : 4, o == "vopmula", 0xE, a.d, ss, ts);
            return true;
        }
        if (o == "vmax" || o == "vmaxbc" || o == "vmaxi" || o == "vmini" || o == "vminibc" || o == "vminii") {
            const bool mx = o[2] == 'a';
            const std::string sel = o.substr(mx ? 4 : 5);
            Vf r;
            for (int i = 0; i < 4; ++i) {
                const uint32_t y = sel.empty() ? t.u[i] : sel == "bc" ? t.u[a.bc] : c.vi_reg;
                r.u[i] = mx ? f_max(s.u[i], y) : f_min(s.u[i], y);
            }
            vwrite(c, a.dest, a.d, r);
            return true;
        }
        if (o == "vabs") {
            Vf r;
            for (int i = 0; i < 4; ++i) r.u[i] = s.u[i] & 0x7FFFFFFFu;
            vwrite(c, a.dest, a.d, r);
            return true;
        }
        if (starts(o, "vftoi") || starts(o, "vitof")) {
            const int n = std::stoi(o.substr(5));
            Vf r;
            for (int i = 0; i < 4; ++i) r.u[i] = o[1] == 'f' ? f_toint(s.u[i], n) : f_fromint(s.u[i], n);
            vwrite(c, a.dest, a.d, r);
            return true;
        }
        if (o == "vclip") {
            const double w = std::fabs(dec(t.u[3]).v);
            uint32_t bits = 0;
            for (int i = 0; i < 3; ++i) {
                const double v = dec(s.u[i]).v;
                if (v > w) bits |= 1u << (2 * i);
                if (v < -w) bits |= 2u << (2 * i);
            }
            c.vclip = ((c.vclip << 6) | bits) % (1u << 24);
            return true;
        }
        if (o == "vnop" || o == "vwaitq") return true;
        if (o == "vdiv" || o == "vsqrt" || o == "vrsqrt") {
            const uint32_t x = s.u[a.fsf], y = t.u[a.ftf];
            const Out r = o == "vdiv" ? f_div(x, y) : o == "vsqrt" ? f_sqrt(y) : f_rsqrt(x, y);
            c.vq = r.bits;
            vu_div_flags(c, r);
            return true;
        }
        const unsigned id = a.d & 15, is = a.s & 15, it = a.t & 15;
        if (o == "viadd") return vi_set(c, id, int64_t{c.vi[is]} + c.vi[it]), true;
        if (o == "visub") return vi_set(c, id, int64_t{c.vi[is]} - c.vi[it]), true;
        if (o == "viand") return vi_set(c, id, c.vi[is] & c.vi[it]), true;
        if (o == "vior") return vi_set(c, id, c.vi[is] | c.vi[it]), true;
        if (o == "viaddi") return vi_set(c, id, int64_t{c.vi[is]} + a.imm), true;
        if (o == "vmove" || o == "vmr32") {
            Vf r;
            for (int i = 0; i < 4; ++i) r.u[i] = o == "vmove" ? s.u[i] : s.u[(i + 1) % 4];
            vwrite(c, a.dest, a.d, r);
            return true;
        }
        if (o == "vmfir") {
            const uint32_t v = static_cast<uint32_t>(lane(U128{{c.vi[is], 0}}, 16, 0, true));
            vwrite(c, a.dest, a.d, Vf{{v, v, v, v}});
            return true;
        }
        if (o == "vmtir") return vi_set(c, id, s.u[a.fsf]), true;
        if (o == "vlqi" || o == "vlqd") {
            int64_t addr = c.vi[is];
            if (o == "vlqd") addr = (addr - 1) & 0xFFFF;
            Vf r;
            std::memcpy(&r, vmem(env, static_cast<uint32_t>(addr)), 16);
            vwrite(c, a.dest, a.d, r);
            vi_set(c, is, o == "vlqi" ? addr + 1 : addr);
            return true;
        }
        if (o == "vsqi" || o == "vsqd") {
            int64_t addr = c.vi[it];
            if (o == "vsqd") addr = (addr - 1) & 0xFFFF;
            uint8_t* m = vmem(env, static_cast<uint32_t>(addr));
            for (int i = 0; i < 4; ++i)
                if (field(a.dest, i)) std::memcpy(m + 4 * i, &s.u[i], 4);
            vi_set(c, it, o == "vsqi" ? addr + 1 : addr);
            return true;
        }
        if (o == "vilwr") {
            const uint8_t* m = vmem(env, c.vi[is]);
            for (int i = 0; i < 4; ++i)
                if (field(a.dest, i)) {
                    uint32_t w;
                    std::memcpy(&w, m + 4 * i, 4);
                    vi_set(c, id, w);
                    break;
                }
            return true;
        }
        if (o == "viswr") {
            uint8_t* m = vmem(env, c.vi[is]);
            const uint32_t w = c.vi[it];
            for (int i = 0; i < 4; ++i)
                if (field(a.dest, i)) std::memcpy(m + 4 * i, &w, 4);
            return true;
        }
        if (o == "vrinit") return c.vr = 0x3F800000u | (s.u[a.fsf] % (1u << 23)), true;
        if (o == "vrxor") return c.vr = 0x3F800000u | ((c.vr ^ s.u[a.fsf]) % (1u << 23)), true;
        if (o == "vrget" || o == "vrnext") {
            if (o == "vrnext") {
                const uint32_t x = c.vr % (1u << 23);
                const uint32_t fb = ((x >> 22) & 1u) ^ ((x >> 4) & 1u);
                c.vr = 0x3F800000u | ((x * 2 + fb) % (1u << 23));
            }
            vwrite(c, a.dest, a.d, Vf{{c.vr, c.vr, c.vr, c.vr}});
            return true;
        }
        return false;
    }
    if (o == "qmfc2") return (a.d ? (std::memcpy(&c.gpr[a.d], &c.vf[a.s], 16), 0) : 0), true;
    if (o == "qmtc2") return (a.d ? (std::memcpy(&c.vf[a.d], &c.gpr[a.s], 16), 0) : 0), true;
    if (o == "cfc2") {
        uint32_t v = 0;
        const unsigned r = a.s;
        if (r < 16) v = c.vi[r];
        else if (r == 16) v = c.vstatus;
        else if (r == 17) v = c.vmac;
        else if (r == 18) v = c.vclip;
        else if (r == 20) v = c.vr;
        else if (r == 21) v = c.vi_reg;
        else if (r == 22) v = c.vq;
        else if (r == 27) v = env.cmsar0;
        else if (r == 28 || r == 29) v = 0;
        else return false;
        if (a.d) c.gpr[a.d].d[0] = sx(v);
        return true;
    }
    if (o == "ctc2") {
        const uint32_t v = T.w[0];
        const unsigned r = a.s;
        if (r < 16) vi_set(c, r, v);
        else if (r == 16) c.vstatus = (c.vstatus & 0x3Fu) | (v & 0xFC0u);
        else if (r == 18) c.vclip = v & 0xFFFFFFu;
        else if (r == 20) c.vr = 0x3F800000u | (v & 0x7FFFFFu);
        else if (r == 21) c.vi_reg = v;
        else if (r == 22) c.vq = v;
        else if (r == 27) env.cmsar0 = v & 0xFFFFu;
        else if (r != 17 && r != 28) return false;
        return true;
    }
    return false;
}

}  // namespace ee_difftest
