// qilin_vu_fast_test: the VU's fast float path (runtime/include/qilin/rt/vu_fast.hpp) against the exact model
// (vu_float.hpp) bit for bit: wherever the fast path answers, its result must be the model's, for one lane in
// portable C++ (`scalar`, what ARM64 runs) and four lanes in the build's own version (SSE2 on x86-64), with every
// dest mask; and the VU ops (vu_ops.hpp, on registers by value) with flags must give the exact path's values, MAC and
// status either way, and the other register ops (max, mini, abs, ftoi, itof, clip) the model's scalar results.
//
// Operands: every pair of a set of edge values (zeros, denormals, the smallest and largest exponents, exponent 255,
// ones and their neighbours, carries and cancellations), then random pairs (default 8 million; the first argument
// sets it) drawn to hit close exponents, exponent differences around 23-24, products and sums near the float
// range's ends, and arbitrary bits. The path must also cover the common case: the test fails if fewer than 90% of
// the ordinary pairs (exponents 64-190) take it.
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "qilin/rt/ee_cop2.hpp"
#include "qilin/rt/vu_ops.hpp"

using namespace qilin::rt;

namespace {

int failures = 0;
uint64_t fast_ordinary = 0, ordinary = 0;

void fail(const char* what, uint32_t a, uint32_t b, uint32_t got, uint32_t want) {
    if (++failures <= 20) std::printf("FAIL %s %08x %08x: %08x, the model %08x\n", what, a, b, got, want);
}

// One pair through the scalar path (and its sub and madd-like uses).
void check_scalar(uint32_t a, uint32_t b) {
    uint32_t r = 0;
    if (vuf::fast::scalar::mul(a, b, r) && r != vuf::mul(a, b).v) fail("scalar mul", a, b, r, vuf::mul(a, b).v);
    if (vuf::fast::scalar::add(a, b, r) && r != vuf::add(a, b).v) fail("scalar add", a, b, r, vuf::add(a, b).v);
    if (vuf::fast::scalar::add(a, b ^ vuf::kSign, r) && r != vuf::sub(a, b).v) fail("scalar sub", a, b, r, vuf::sub(a, b).v);
}

template <unsigned L>
void check4_lanes(const vu::Vf& a, const vu::Vf& b) {
    vu::Vf r;
    if (vuf::fast::mul<L>(a.u, b.u, r.u))
        for (unsigned c = 0; c < 4; ++c)
            if ((L >> c) & 1u && r.u[c] != vuf::mul(a.u[c], b.u[c]).v) fail("mul4", a.u[c], b.u[c], r.u[c], vuf::mul(a.u[c], b.u[c]).v);
    if (vuf::fast::add<L>(a.u, b.u, r.u))
        for (unsigned c = 0; c < 4; ++c)
            if ((L >> c) & 1u && r.u[c] != vuf::add(a.u[c], b.u[c]).v) fail("add4", a.u[c], b.u[c], r.u[c], vuf::add(a.u[c], b.u[c]).v);
    if (vuf::fast::add<L, true>(a.u, b.u, r.u))
        for (unsigned c = 0; c < 4; ++c)
            if ((L >> c) & 1u && r.u[c] != vuf::sub(a.u[c], b.u[c]).v) fail("sub4", a.u[c], b.u[c], r.u[c], vuf::sub(a.u[c], b.u[c]).v);
}

// The ops with flags (dest D) against the exact model's results and flags, component by component; without flags
// (F false) the same results and MAC/status untouched.
template <unsigned D>
void check_ops(const vu::Vf& acc, const vu::Vf& a, const vu::Vf& b) {
    namespace op = vu::op;
    const auto want = [&](int kind, uint32_t& mac, uint32_t& st, vu::Vf& d) {
        vu::fp::R r[4] = {};
        for (unsigned c = 0; c < 4; ++c) {
            if (((D >> (3 - c)) & 1) == 0) continue;
            const uint32_t x = a.u[c], y = b.u[c];
            switch (kind) {
            case 0: r[c] = vu::fp::add(x, y); break;
            case 1: r[c] = vu::fp::sub(x, y); break;
            case 2: r[c] = vu::fp::mul(x, y); break;
            default: {
                const vu::fp::R p = vu::fp::mul(x, y);
                r[c] = kind == 3 ? vu::fp::add(acc.u[c], p.v) : vu::fp::sub(acc.u[c], p.v);
                r[c].f |= p.f & 8u;
                // COP2 macro mode (ee_cop2.hpp) the same value and the same O and U (it took the product's U too).
                namespace c2 = ee::cop2;
                const vuf::Res m = kind == 3 ? c2::arith<c2::K::madd>(acc.u[c], x, y) : c2::arith<c2::K::msub>(acc.u[c], x, y);
                const uint32_t mf = ((m.flags & vuf::kU) ? 4u : 0u) | ((m.flags & vuf::kO) ? 8u : 0u);
                if (m.v != r[c].v || mf != (r[c].f & 12u))
                    fail(kind == 3 ? "macro madd" : "macro msub", x, y, m.v ^ mf, r[c].v ^ (r[c].f & 12u));
            }
            }
        }
        op::set_flags<D>(mac, st, r);
        d = op::to_vf(op::put<D>(op::load(d), op::load(vu::Vf{{r[0].v, r[1].v, r[2].v, r[3].v}})));
    };
    const op::V va = op::load(acc), x = op::load(a), y = op::load(b);
    for (int kind = 0; kind < 5; ++kind) {
        uint32_t gmac = 0, gst = 0x3c0, nmac = 0, nst = 0x3c0, rmac = 0, rst = 0x3c0;  // sticky bits kept
        op::V g = va, n = va;
        switch (kind) {
        case 0: g = op::add<D>(gmac, gst, x, y), n = op::add<D, false>(nmac, nst, x, y); break;
        case 1: g = op::sub<D>(gmac, gst, x, y), n = op::sub<D, false>(nmac, nst, x, y); break;
        case 2: g = op::mul<D>(gmac, gst, x, y), n = op::mul<D, false>(nmac, nst, x, y); break;
        case 3: g = op::madd<D>(gmac, gst, va, x, y), n = op::madd<D, false>(nmac, nst, va, x, y); break;
        default: g = op::msub<D>(gmac, gst, va, x, y), n = op::msub<D, false>(nmac, nst, va, x, y); break;
        }
        const vu::Vf dg = op::to_vf(op::put<D>(va, g)), dn = op::to_vf(op::put<D>(va, n));
        vu::Vf dr = acc;
        want(kind, rmac, rst, dr);
        static const char* const kNames[] = {"op add", "op sub", "op mul", "op madd", "op msub"};
        for (unsigned c = 0; c < 4; ++c) {
            if (dg.u[c] != dr.u[c]) fail(kNames[kind], a.u[c], b.u[c], dg.u[c], dr.u[c]);
            if (dn.u[c] != dr.u[c]) fail(kNames[kind], a.u[c], b.u[c], dn.u[c], dr.u[c]);
        }
        if (gmac != rmac) fail(kNames[kind], a.u[0], b.u[0], gmac, rmac);
        if (gst != rst) fail(kNames[kind], a.u[0], b.u[0], gst, rst);
        if (nmac != 0 || nst != 0x3c0) fail(kNames[kind], a.u[0], b.u[0], nmac, 0);
    }
}

// The other ops on whole registers (SSE2 versions on x86-64) against the model's scalar functions.
void check_misc(const vu::Vf& a, const vu::Vf& b) {
    namespace op = vu::op;
    const op::V x = op::load(a), y = op::load(b);
    const vu::Vf mx = op::to_vf(op::max(x, y)), mn = op::to_vf(op::mini(x, y)), ab = op::to_vf(op::abs(x));
    const vu::Vf f0 = op::to_vf(op::ftoi<0>(x)), f4 = op::to_vf(op::ftoi<4>(x)), f12 = op::to_vf(op::ftoi<12>(x)),
                 f15 = op::to_vf(op::ftoi<15>(x));
    const vu::Vf i0 = op::to_vf(op::itof<0>(x)), i4 = op::to_vf(op::itof<4>(x)), i15 = op::to_vf(op::itof<15>(x));
    for (unsigned c = 0; c < 4; ++c) {
        const uint32_t p = a.u[c], q = b.u[c];
        if (mx.u[c] != vuf::max(p, q)) fail("max", p, q, mx.u[c], vuf::max(p, q));
        if (mn.u[c] != vuf::min(p, q)) fail("mini", p, q, mn.u[c], vuf::min(p, q));
        if (ab.u[c] != (p & 0x7fffffffu)) fail("abs", p, 0, ab.u[c], p & 0x7fffffffu);
        if (f0.u[c] != vuf::to_int(p, 0)) fail("ftoi0", p, 0, f0.u[c], vuf::to_int(p, 0));
        if (f4.u[c] != vuf::to_int(p, 4)) fail("ftoi4", p, 0, f4.u[c], vuf::to_int(p, 4));
        if (f12.u[c] != vuf::to_int(p, 12)) fail("ftoi12", p, 0, f12.u[c], vuf::to_int(p, 12));
        if (f15.u[c] != vuf::to_int(p, 15)) fail("ftoi15", p, 0, f15.u[c], vuf::to_int(p, 15));
        if (i0.u[c] != vuf::from_int(p, 0)) fail("itof0", p, 0, i0.u[c], vuf::from_int(p, 0));
        if (i4.u[c] != vuf::from_int(p, 4)) fail("itof4", p, 0, i4.u[c], vuf::from_int(p, 4));
        if (i15.u[c] != vuf::from_int(p, 15)) fail("itof15", p, 0, i15.u[c], vuf::from_int(p, 15));
    }
    // clip against each lane of b as w
    for (unsigned k = 0; k < 4; ++k) {
        const uint32_t w = b.u[k], wm = vuf::is_zero(w) ? 0 : (w & 0x7fffffffu);
        uint32_t bits = 0;
        for (unsigned c = 0; c < 3; ++c) {
            const uint32_t v = a.u[c], vm = vuf::is_zero(v) ? 0 : (v & 0x7fffffffu);
            if (vm > wm) bits |= (v >> 31) ? (2u << (2 * c)) : (1u << (2 * c));
        }
        const uint32_t want = ((0x123456u << 6) | bits) & 0xffffffu, got = op::clip(0x123456u, x, w);
        if (got != want) fail("clip", a.u[0], w, got, want);
    }
    // integers, as itof sees them most (small, then large ones the fast path leaves to the model)
    const vu::Vf ints{{a.u[0] & 0xffffu, 0u - (a.u[1] & 0x7fffffu), a.u[2] >> 6, 0u - (b.u[3] >> 6)}};
    const vu::Vf j0 = op::to_vf(op::itof<0>(op::load(ints))), j12 = op::to_vf(op::itof<12>(op::load(ints)));
    for (unsigned c = 0; c < 4; ++c) {
        if (j0.u[c] != vuf::from_int(ints.u[c], 0)) fail("itof0", ints.u[c], 0, j0.u[c], vuf::from_int(ints.u[c], 0));
        if (j12.u[c] != vuf::from_int(ints.u[c], 12)) fail("itof12", ints.u[c], 0, j12.u[c], vuf::from_int(ints.u[c], 12));
    }
}

void check4(const vu::Vf& acc, const vu::Vf& a, const vu::Vf& b, bool ops) {
    for (unsigned c = 0; c < 4; ++c) check_scalar(a.u[c], b.u[c]);
    check_misc(a, b);
    check4_lanes<0xf>(a, b);
    check4_lanes<0x1>(a, b);
    check4_lanes<0x8>(a, b);
    check4_lanes<0x7>(a, b);
    check4_lanes<0x5>(a, b);
    if (!ops) return;
    check_ops<0xf>(acc, a, b);
    check_ops<0xe>(acc, a, b);
    check_ops<0x8>(acc, a, b);
    check_ops<0x1>(acc, a, b);
    check_ops<0x5>(acc, a, b);
}

std::mt19937_64 rng(20261210);
uint32_t rnd(uint32_t n) { return static_cast<uint32_t>(rng() % n); }
uint32_t make(uint32_t s, uint32_t e, uint32_t m) { return s << 31 | (e & 255u) << 23 | (m & 0x7fffffu); }

// A random operand near `e` (or anywhere), with mantissas that carry, cancel and cut.
uint32_t near(uint32_t e) {
    const uint32_t s = rnd(2);
    switch (rnd(8)) {
    case 0: return make(s, e, 0x7fffffu - rnd(4));      // just under a power of two
    case 1: return make(s, e, rnd(4));                    // just over one
    case 2: return make(s, e, 0x400000u + rnd(4) - 2);   // halves
    default: return make(s, e, static_cast<uint32_t>(rng()));
    }
}

uint32_t random_operand(uint32_t& e) {
    switch (rnd(10)) {
    case 0: e = rnd(256); return static_cast<uint32_t>(rng());           // anything
    case 1: e = 1 + rnd(8); return near(e);                               // tiny
    case 2: e = 247 + rnd(9); return near(e);                             // huge, exponent 255 included
    case 3: e = 0; return rnd(2) << 31 | (rnd(2) ? rnd(0x800000u) : 0);   // zero or denormal
    default: e = 64 + rnd(127); return near(e);                          // ordinary
    }
}

uint32_t partner(uint32_t a, uint32_t ea) {
    uint32_t e;
    switch (rnd(8)) {
    case 0: return random_operand(e);
    case 1: return near((ea + 254 - rnd(260)) & 255u);                     // far apart
    case 2: return near(ea - 22 + rnd(4) > 255 ? ea : ea - 22 + rnd(4));   // differences 21-25
    case 3: return (a ^ vuf::kSign) ^ rnd(4);                              // cancellation
    case 4: return near(ea >= 126 ? 381 - ea - rnd(3) : 127 - ea + rnd(3));  // products near 2^128 / 2^-126
    default: return near((ea + rnd(9) - 4) & 255u);                        // close exponents
    }
}

}  // namespace

int main(int argc, char** argv) {
    const long long count = argc > 1 ? std::atoll(argv[1]) : 8000000;
    // Edge values, every pair (four lanes of different pairs, the ops on a part of them).
    std::vector<uint32_t> edge;
    for (uint32_t s = 0; s < 2; ++s)
        for (uint32_t e : {0u, 1u, 2u, 23u, 24u, 25u, 63u, 64u, 103u, 104u, 126u, 127u, 128u, 150u, 151u, 152u, 190u,
                           191u, 229u, 230u, 253u, 254u, 255u})
            for (uint32_t m : {0u, 1u, 2u, 0x3fffffu, 0x400000u, 0x400001u, 0x7ffffeu, 0x7fffffu}) edge.push_back(make(s, e, m));
    size_t pairs = 0;
    for (size_t i = 0; i < edge.size(); ++i)
        for (size_t j = 0; j < edge.size(); j += 4) {
            vu::Vf a, b, acc;
            for (unsigned c = 0; c < 4; ++c) {
                a.u[c] = edge[i];
                b.u[c] = edge[(j + c) % edge.size()];
                acc.u[c] = edge[(i * 7 + j + c) % edge.size()];
            }
            check4(acc, a, b, (i + j) % 3 == 0);
            pairs += 4;
        }
    // Random pairs.
    for (long long n = 0; n < count; n += 4) {
        vu::Vf a, b, acc;
        bool ord = true;
        for (unsigned c = 0; c < 4; ++c) {
            uint32_t ea;
            a.u[c] = random_operand(ea);
            b.u[c] = partner(a.u[c], ea);
            uint32_t eacc;
            acc.u[c] = random_operand(eacc);
            const uint32_t eb = (b.u[c] >> 23) & 255u;
            ord = ord && ea >= 64 && ea <= 190 && eb >= 64 && eb <= 190;
        }
        check4(acc, a, b, n % 64 == 0);
        if (ord) {
            ++ordinary;
            vu::Vf r;
            if (vuf::fast::mul<0xf>(a.u, b.u, r.u) && vuf::fast::add<0xf>(a.u, b.u, r.u)) ++fast_ordinary;
        }
        pairs += 4;
    }
    const double cover = ordinary ? 100.0 * static_cast<double>(fast_ordinary) / static_cast<double>(ordinary) : 0;
    std::printf("vu_fast_test: %zu pairs (%s), ordinary operands on the fast path: %.2f%% of %llu quads\n", pairs,
#if defined(QILIN_VU_FAST_SSE2)
                "SSE2 and scalar",
#else
                "scalar",
#endif
                cover, static_cast<unsigned long long>(ordinary));
    if (cover < 90) {
        std::printf("FAIL: the fast path covers too little\n");
        ++failures;
    }
    if (failures) {
        std::printf("vu_fast_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("vu_fast_test: all passed\n");
    return 0;
}
