// The VU reference interpreter (ref.hpp). Its arithmetic is written on doubles, its timing dynamically (a cycle
// count per instruction, results with their landing cycles), independently of vu_ops.hpp and vu_lift.cpp. It shares
// the decoder (recomp/src/vu.cpp, tested on its own by vu_test.cpp).
#include "ref.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

#include "vu.hpp"

namespace vuref {

using qilin::rt::vu::Vf;
using qilin::rt::vu::Vu;
using namespace qilin::vu;

namespace {

// ---------------------------------------------------------------- arithmetic on doubles

struct F {
    uint32_t v;
    unsigned f;  // 1 Z, 2 S, 4 U, 8 O
};

bool zeroish(uint32_t x) { return ((x >> 23) & 0xff) == 0; }

double val(uint32_t x) {
    if (zeroish(x)) return (x >> 31) ? -0.0 : 0.0;
    const int e = static_cast<int>((x >> 23) & 0xff);
    double m = 1.0 + static_cast<double>(x & 0x7fffff) / 8388608.0;
    m = std::ldexp(m, e - 127);
    return (x >> 31) ? -m : m;
}

F chop(double d) {
    const uint32_t s = std::signbit(d) ? 0x80000000u : 0;
    const unsigned sf = s ? 2u : 0u;
    if (d == 0) return {s, 1u | sf};
    if (std::isinf(d)) return {s | 0x7fffffffu, 8u | sf};
    const double a = std::fabs(d);
    int e = std::ilogb(a);  // a = 1.m * 2^e
    const int be = e + 127;
    if (be > 255) return {s | 0x7fffffffu, 8u | sf};
    if (be < 1) return {s, 1u | 4u | sf};
    const double m = std::ldexp(a, -e) - 1.0;  // [0, 1)
    const auto mant = static_cast<uint32_t>(std::floor(m * 8388608.0));
    return {s | static_cast<uint32_t>(be) << 23 | mant, sf};
}

// The smaller addend is first cut to the larger one's ulp (its bits below that are dropped), then the exact sum is
// rounded toward zero.
F radd(uint32_t a, uint32_t b) {
    if (zeroish(a) || zeroish(b)) return chop(val(a) + val(b));
    const bool a_big = (a & 0x7fffffffu) >= (b & 0x7fffffffu);
    const uint32_t big = a_big ? a : b, small = a_big ? b : a;
    const int ulp_exp = static_cast<int>((big >> 23) & 0xff) - 150;
    const double cut = std::ldexp(std::trunc(std::ldexp(std::fabs(val(small)), -ulp_exp)), ulp_exp);
    return chop(val(big) + ((small >> 31) ? -cut : cut));  // exact: both are whole multiples of the ulp, < 2^26 of them
}
F rmul(uint32_t a, uint32_t b) { return chop(val(a) * val(b)); }  // exact: 48 bits

uint32_t rmag(uint32_t x) { return zeroish(x) ? 0 : (x & 0x7fffffffu); }

bool greater_eq(uint32_t a, uint32_t b) {
    const bool na = a >> 31, nb = b >> 31;
    if (na != nb) return nb;  // the positive one is greater
    const uint32_t ma = a & 0x7fffffffu, mb = b & 0x7fffffffu;
    return na ? ma <= mb : ma >= mb;
}

int32_t rftoi(uint32_t x, int frac) {
    if (zeroish(x)) return 0;
    const int e = static_cast<int>((x >> 23) & 0xff) - 127 + frac;  // value = 1.m * 2^e
    const uint64_t m = (x & 0x7fffff) | 0x800000;
    int64_t mag;
    if (e >= 31) mag = int64_t(1) << 40;  // saturates
    else if (e >= 23) mag = static_cast<int64_t>(m << (e - 23));
    else if (e >= 0) mag = static_cast<int64_t>(m >> (23 - e));
    else mag = 0;
    if (x >> 31) return mag > 2147483648ll ? INT32_MIN : static_cast<int32_t>(-mag);
    return mag > 2147483647ll ? INT32_MAX : static_cast<int32_t>(mag);
}

struct DivOut {
    uint32_t v, st;
};
DivOut rdiv(uint32_t a, uint32_t b) {
    const uint32_t s = (a ^ b) & 0x80000000u;
    if (zeroish(b)) return {s | 0x7fffffffu, zeroish(a) ? 16u : 32u};
    if (zeroish(a)) return {s, 0};
    return {chop(val(a) / val(b)).v, 0};
}
DivOut rsqrt_(uint32_t b) {
    const uint32_t st = ((b >> 31) && !zeroish(b)) ? 16u : 0u;
    if (zeroish(b)) return {0, st};
    return {chop(std::sqrt(std::fabs(val(b)))).v, st};
}
DivOut rrsqrt(uint32_t a, uint32_t b) {
    uint32_t st = ((b >> 31) && !zeroish(b)) ? 16u : 0u;
    if (zeroish(b)) return {(a & 0x80000000u) | 0x7fffffffu, st | (zeroish(a) ? 16u : 32u)};
    if (zeroish(a)) return {a & 0x80000000u, st};
    const uint32_t root = rsqrt_(b).v;  // two steps, each truncated
    return {chop(val(a) / val(root)).v, st};
}

// ---------------------------------------------------------------- the machine

struct Machine {
    Machine(Vu& v, const uint32_t* w, uint32_t count, uint32_t at) : vu(v), words(w), n(count), load(at) {}
    Vu& vu;
    const uint32_t* words;
    uint32_t n, load;
    std::set<uint32_t> leaders;
    // timing, per block
    uint32_t t = 0;
    bool first = true;
    uint32_t ready[32][4] = {};
    struct Pend {
        bool live = false;
        uint32_t done = 0;
        DivOut q{};
        uint32_t p = 0;
    } q, p;
    uint32_t q_busy = 0, p_busy = 0;
    struct FlagSnap {
        uint32_t cycle;
        bool clip;
        uint32_t mac, status, clipv;  // the registers just before this write
    };
    std::vector<FlagSnap> snaps;
    // the previous instruction's VI write, for the branch rule
    bool old_vi = false;
    bool prev_valid = false;
    uint32_t prev_pc = 0;
    int prev_vi = -1;
    uint16_t prev_old = 0;

    bool in(uint32_t a) const { return a >= load && a < load + n; }
    Insn at(uint32_t a) const { return decode(words[2 * (a - load)], words[2 * (a - load) + 1]); }

    void land_q() {
        if (!q.live) return;
        vu.q = q.q.v;
        vu.status = (vu.status & ~0x30u) | q.q.st | (q.q.st << 6);
        q.live = false;
    }
    void land_p() {
        if (!p.live) return;
        vu.p = p.p;
        p.live = false;
    }
    // The pipeline empties between blocks (docs/vu.md).
    void drain() {
        land_q(), land_p();
        if (!first) vu.cycles += t + 1;
        first = true, t = 0;
        std::memset(ready, 0, sizeof ready);
        q_busy = p_busy = 0;
        snaps.clear();
        prev_valid = false;
    }

    static uint8_t fb(unsigned f) { return static_cast<uint8_t>(8u >> f); }
    void need(unsigned r, uint8_t fields, uint32_t& tt) const {
        if (r == 0) return;
        for (unsigned f = 0; f < 4; ++f)
            if (fields & fb(f)) tt = std::max(tt, ready[r][f]);
    }

    uint8_t* mem(uint32_t qa) { return vu.mem + ((qa & (vu.mem_qwords - 1)) * 16); }

    void flags_from(const F (&r)[4], unsigned dest) {
        uint32_t mac = 0;
        for (unsigned c = 0; c < 4; ++c) {
            if (!(dest & fb(c))) continue;
            const unsigned bit = 8u >> c;
            if (r[c].f & 1) mac |= bit;
            if (r[c].f & 2) mac |= bit << 4;
            if (r[c].f & 4) mac |= bit << 8;
            if (r[c].f & 8) mac |= bit << 12;
        }
        unsigned s = 0;
        for (unsigned k = 0; k < 4; ++k)
            if (mac & (0xfu << (4 * k))) s |= 1u << k;
        vu.mac = mac;
        vu.status = (vu.status & ~0xfu) | s | (s << 6);
    }

    static void mput(Vf& d, const Vf& r, unsigned dest) {
        for (unsigned c = 0; c < 4; ++c)
            if (dest & fb(c)) d.u[c] = r.u[c];
    }

    // Upper: computes into `out` (a copy of the destination), sets flags. Returns the register written (-1: none).
    int upper(const Upper& u, Vf& out) {
        const Vf s = vu.vf[u.fs], tv = vu.vf[u.ft];
        Vf b = tv;
        if (u.form == UForm::Bc) b = Vf{{tv.u[u.bc], tv.u[u.bc], tv.u[u.bc], tv.u[u.bc]}};
        if (u.form == UForm::I) b = Vf{{vu.i, vu.i, vu.i, vu.i}};
        if (u.form == UForm::Q) b = Vf{{vu.q, vu.q, vu.q, vu.q}};
        F r[4];
        Vf res{};
        int target = u.writes_acc() ? 32 : u.fd;
        switch (u.op) {
        case UOp::Nop: return -1;
        case UOp::Add: case UOp::Adda: for (unsigned c = 0; c < 4; ++c) r[c] = radd(s.u[c], b.u[c]); break;
        case UOp::Sub: case UOp::Suba: for (unsigned c = 0; c < 4; ++c) r[c] = radd(s.u[c], b.u[c] ^ 0x80000000u); break;
        case UOp::Mul: case UOp::Mula: for (unsigned c = 0; c < 4; ++c) r[c] = rmul(s.u[c], b.u[c]); break;
        case UOp::Madd: case UOp::Madda: case UOp::Msub: case UOp::Msuba:
            for (unsigned c = 0; c < 4; ++c) {
                const F pr = rmul(s.u[c], b.u[c]);
                const bool neg = u.op == UOp::Msub || u.op == UOp::Msuba;
                r[c] = radd(vu.acc.u[c], neg ? pr.v ^ 0x80000000u : pr.v);
                r[c].f |= pr.f & 8u;
            }
            break;
        case UOp::Opmula: {
            const F x = rmul(s.u[1], tv.u[2]), y = rmul(s.u[2], tv.u[0]), z = rmul(s.u[0], tv.u[1]);
            const F rr[4] = {x, y, z, {0, 0}};
            flags_from(rr, 0xe);
            out = vu.acc;
            mput(out, Vf{{x.v, y.v, z.v, 0}}, 0xe);
            return 32;
        }
        case UOp::Opmsub: {
            const uint32_t ps[3] = {rmul(s.u[1], tv.u[2]).v, rmul(s.u[2], tv.u[0]).v, rmul(s.u[0], tv.u[1]).v};
            const unsigned po[3] = {rmul(s.u[1], tv.u[2]).f, rmul(s.u[2], tv.u[0]).f, rmul(s.u[0], tv.u[1]).f};
            F rr[4] = {{0, 0}, {0, 0}, {0, 0}, {0, 0}};
            for (unsigned c = 0; c < 3; ++c) rr[c] = radd(vu.acc.u[c], ps[c] ^ 0x80000000u), rr[c].f |= po[c] & 8u;
            rr[3] = radd(vu.acc.u[3], 0x80000000u);  // (not in dest: no effect)
            flags_from(rr, 0xe);
            mput(out, Vf{{rr[0].v, rr[1].v, rr[2].v, 0}}, 0xe);
            return u.fd;
        }
        case UOp::Max: case UOp::Mini:
            for (unsigned c = 0; c < 4; ++c) {
                const bool ge = greater_eq(s.u[c], b.u[c]), le = greater_eq(b.u[c], s.u[c]);
                res.u[c] = u.op == UOp::Max ? (ge ? s.u[c] : b.u[c]) : (le ? s.u[c] : b.u[c]);
            }
            mput(out, res, u.dest);
            return u.fd;
        case UOp::Abs:
            for (unsigned c = 0; c < 4; ++c) res.u[c] = s.u[c] & 0x7fffffffu;
            mput(out, res, u.dest);
            return u.ft;
        case UOp::Clip: {
            const uint32_t w = rmag(tv.u[3]);
            uint32_t bits = 0;
            for (unsigned c = 0; c < 3; ++c)
                if (rmag(s.u[c]) > w) bits |= ((s.u[c] >> 31) ? 2u : 1u) << (2 * c);
            vu.clip = ((vu.clip << 6) | bits) & 0xffffffu;
            return -1;
        }
        case UOp::Itof0: case UOp::Itof4: case UOp::Itof12: case UOp::Itof15: {
            static constexpr int kN[4] = {0, 4, 12, 15};
            const int fr = kN[static_cast<int>(u.op) - static_cast<int>(UOp::Itof0)];
            for (unsigned c = 0; c < 4; ++c) res.u[c] = chop(static_cast<double>(static_cast<int32_t>(s.u[c])) / std::ldexp(1.0, fr)).v;
            mput(out, res, u.dest);
            return u.ft;
        }
        case UOp::Ftoi0: case UOp::Ftoi4: case UOp::Ftoi12: case UOp::Ftoi15: {
            static constexpr int kN[4] = {0, 4, 12, 15};
            const int fr = kN[static_cast<int>(u.op) - static_cast<int>(UOp::Ftoi0)];
            for (unsigned c = 0; c < 4; ++c) res.u[c] = static_cast<uint32_t>(rftoi(s.u[c], fr));
            mput(out, res, u.dest);
            return u.ft;
        }
        case UOp::Invalid: return -1;
        }
        flags_from(r, u.dest);
        for (unsigned c = 0; c < 4; ++c) res.u[c] = r[c].v;
        mput(out, res, u.dest);
        return target;
    }

    uint32_t fl(Vf& v, unsigned f) { return v.u[f]; }

    void setvi(unsigned r, uint32_t v) {
        if (r) vu.vi[r] = static_cast<uint16_t>(v);
    }

    // Which VI the lower op writes (for the branch rule).
    static int vi_written(const Lower& l) {
        unsigned r;
        return l.writes_vi(&r) ? static_cast<int>(r) : -1;
    }

    bool step(uint32_t& pc, bool& in_slot, bool& stop, uint32_t& next_after_slot, bool& have_jump, const char** why) {
        if (!in(pc)) {
            *why = "off the program";
            return false;
        }
        if (!in_slot && !first && leaders.count(pc)) drain();
        const Insn in = at(pc);
        if (in.upper.op == UOp::Invalid || in.lower.op == LOp::Invalid) {
            *why = "undefined instruction";
            return false;
        }
        // Issue cycle.
        uint32_t tt = first ? 0 : t + 1;
        const Upper& u = in.upper;
        const Lower& l = in.lower;
        // (the same source rules as the translation's scheduler, written out again)
        switch (u.op) {
        case UOp::Nop: case UOp::Invalid: break;
        case UOp::Opmula: case UOp::Opmsub: need(u.fs, 0xe, tt), need(u.ft, 0xe, tt); break;
        case UOp::Clip: need(u.fs, 0xe, tt), need(u.ft, 1, tt); break;
        default:
            need(u.fs, u.dest, tt);
            if (u.form == UForm::Vec && u.op != UOp::Abs && !(u.op >= UOp::Itof0)) need(u.ft, u.dest, tt);
            if (u.form == UForm::Bc) need(u.ft, fb(u.bc), tt);
            break;
        }
        switch (l.op) {
        case LOp::Sq: case LOp::Sqi: case LOp::Sqd: case LOp::Move: need(l.fs, l.dest, tt); break;
        case LOp::Mr32: case LOp::Esum: need(l.fs, 0xf, tt); break;
        case LOp::Mtir: case LOp::Rinit: case LOp::Rxor: case LOp::Esqrt: case LOp::Ersqrt: case LOp::Ercpr:
        case LOp::Esin: case LOp::Eatan: case LOp::Eexp:
            need(l.fs, fb(l.fsf), tt);
            break;
        case LOp::Div: case LOp::Rsqrt: need(l.fs, fb(l.fsf), tt), need(l.ft, fb(l.ftf), tt); break;
        case LOp::Sqrt: need(l.ft, fb(l.ftf), tt); break;
        case LOp::Esadd: case LOp::Ersadd: case LOp::Eleng: case LOp::Erleng: need(l.fs, 0xe, tt); break;
        case LOp::Eatanxy: need(l.fs, 0xc, tt); break;
        case LOp::Eatanxz: need(l.fs, 0xa, tt); break;
        default: break;
        }
        const bool divop = l.op == LOp::Div || l.op == LOp::Sqrt || l.op == LOp::Rsqrt;
        const bool efu = l.op >= LOp::Esadd && l.op <= LOp::Eexp;
        if (divop || l.op == LOp::Waitq) tt = std::max(tt, q_busy);
        if (efu || l.op == LOp::Waitp) tt = std::max(tt, p_busy);
        t = tt, first = false;
        if (q.live && t >= q.done) land_q();
        if (p.live && t >= p.done) land_p();
        // Flag snapshots (before this instruction's write).
        if (u.sets_mac()) snaps.push_back({t, false, vu.mac, vu.status, vu.clip});
        if (u.sets_clip()) snaps.push_back({t, true, vu.mac, vu.status, vu.clip});
        const auto flag_view = [&](int kind) {  // 0 mac, 1 status, 2 clip
            for (const FlagSnap& s : snaps) {
                if (s.clip != (kind == 2) || s.cycle + 4 <= t) continue;
                return kind == 0 ? s.mac : kind == 1 ? s.status : s.clipv;
            }
            return kind == 0 ? vu.mac : kind == 1 ? vu.status : vu.clip;
        };
        // The branch rule: a VI written by the instruction just before (in this block) reads as before it.
        const auto bvi = [&](unsigned r) -> uint16_t {
            if (r == 0) return 0;
            if (old_vi && prev_valid && prev_pc + 1 == pc && prev_vi == static_cast<int>(r)) return prev_old;
            return vu.vi[r];
        };
        // Upper into a temporary.
        Vf ut{};
        int udst = -1;
        {
            int dreg = u.writes_acc() ? 32 : (u.op == UOp::Abs || u.op >= UOp::Itof0) ? u.ft : u.fd;
            ut = dreg == 32 ? vu.acc : vu.vf[dreg];
            if (u.op == UOp::Opmsub) ut = vu.vf[u.fd];
            udst = upper(u, ut);
        }
        // Flag reads happen after the upper's own write is recorded (it is in flight: never visible).
        const uint32_t macv = flag_view(0), statv = flag_view(1), clipv = flag_view(2);
        const int wvi = vi_written(l);
        const uint16_t old_w = wvi > 0 ? vu.vi[wvi] : 0;
        const auto put = [&](unsigned r, const Vf& v) {
            if (r) mput(vu.vf[r], v, l.dest);
        };
        const auto spl = [](uint32_t x) { return Vf{{x, x, x, x}}; };
        const uint32_t mq = vu.mem_qwords - 1;
        bool branch = false, take = false;
        uint32_t target = 0;
        switch (l.op) {
        case LOp::Invalid: case LOp::Nop: case LOp::Waitq: case LOp::Waitp: break;
        case LOp::Loi: break;
        case LOp::Move: put(l.ft, vu.vf[l.fs]); break;
        case LOp::Mr32: { const Vf s = vu.vf[l.fs]; put(l.ft, Vf{{s.u[1], s.u[2], s.u[3], s.u[0]}}); break; }
        case LOp::Lq: { Vf v; std::memcpy(&v, mem(static_cast<uint32_t>(vu.vi[l.fs] + l.imm) & mq), 16); put(l.ft, v); break; }
        case LOp::Sq: { Vf m; uint8_t* p8 = mem(static_cast<uint32_t>(vu.vi[l.ft] + l.imm)); std::memcpy(&m, p8, 16); mput(m, vu.vf[l.fs], l.dest); std::memcpy(p8, &m, 16); break; }
        case LOp::Lqi: { Vf v; std::memcpy(&v, mem(vu.vi[l.fs]), 16); put(l.ft, v); setvi(l.fs, vu.vi[l.fs] + 1u); break; }
        case LOp::Sqi: { Vf m; uint8_t* p8 = mem(vu.vi[l.ft]); std::memcpy(&m, p8, 16); mput(m, vu.vf[l.fs], l.dest); std::memcpy(p8, &m, 16); setvi(l.ft, vu.vi[l.ft] + 1u); break; }
        case LOp::Lqd: { const uint32_t a = vu.vi[l.fs] - 1u; setvi(l.fs, a); Vf v; std::memcpy(&v, mem(a), 16); put(l.ft, v); break; }
        case LOp::Sqd: { const uint32_t a = vu.vi[l.ft] - 1u; setvi(l.ft, a); Vf m; uint8_t* p8 = mem(a); std::memcpy(&m, p8, 16); mput(m, vu.vf[l.fs], l.dest); std::memcpy(p8, &m, 16); break; }
        case LOp::Mfir: put(l.ft, spl(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(vu.vi[l.fs]))))); break;
        case LOp::Mtir: setvi(l.ft, vu.vf[l.fs].u[l.fsf] & 0xffff); break;
        case LOp::Mfp: put(l.ft, spl(vu.p)); break;
        case LOp::Rnext: {
            uint32_t x = vu.r & 0x7fffff;
            x = ((x << 1) | (((x >> 4) ^ (x >> 22)) & 1)) & 0x7fffff;
            vu.r = 0x3f800000 | x;
            put(l.ft, spl(vu.r));
            break;
        }
        case LOp::Rget: put(l.ft, spl(vu.r)); break;
        case LOp::Rinit: vu.r = 0x3f800000 | (vu.vf[l.fs].u[l.fsf] & 0x7fffff); break;
        case LOp::Rxor: vu.r = 0x3f800000 | ((vu.r ^ vu.vf[l.fs].u[l.fsf]) & 0x7fffff); break;
        case LOp::Ilw: case LOp::Ilwr: {
            const unsigned c = (l.dest & 8) ? 0 : (l.dest & 4) ? 1 : (l.dest & 2) ? 2 : 3;
            uint32_t w;
            std::memcpy(&w, mem(static_cast<uint32_t>(vu.vi[l.fs] + (l.op == LOp::Ilw ? l.imm : 0))) + 4 * c, 4);
            setvi(l.ft, w & 0xffff);
            break;
        }
        case LOp::Isw: case LOp::Iswr: {
            uint8_t* p8 = mem(static_cast<uint32_t>(vu.vi[l.fs] + (l.op == LOp::Isw ? l.imm : 0)));
            for (unsigned c = 0; c < 4; ++c)
                if (l.dest & fb(c)) { const uint32_t w = vu.vi[l.ft]; std::memcpy(p8 + 4 * c, &w, 4); }
            break;
        }
        case LOp::Iadd: setvi(l.fd, vu.vi[l.fs] + vu.vi[l.ft]); break;
        case LOp::Isub: setvi(l.fd, static_cast<uint32_t>(vu.vi[l.fs] - vu.vi[l.ft])); break;
        case LOp::Iand: setvi(l.fd, vu.vi[l.fs] & vu.vi[l.ft]); break;
        case LOp::Ior: setvi(l.fd, vu.vi[l.fs] | vu.vi[l.ft]); break;
        case LOp::Iaddi: setvi(l.ft, static_cast<uint32_t>(vu.vi[l.fs] + l.imm)); break;
        case LOp::Iaddiu: setvi(l.ft, static_cast<uint32_t>(vu.vi[l.fs] + l.imm)); break;
        case LOp::Isubiu: setvi(l.ft, static_cast<uint32_t>(vu.vi[l.fs] - l.imm)); break;
        case LOp::Div: case LOp::Sqrt: case LOp::Rsqrt:
            q.q = l.op == LOp::Div ? rdiv(vu.vf[l.fs].u[l.fsf], vu.vf[l.ft].u[l.ftf])
                  : l.op == LOp::Sqrt ? rsqrt_(vu.vf[l.ft].u[l.ftf])
                                      : rrsqrt(vu.vf[l.fs].u[l.fsf], vu.vf[l.ft].u[l.ftf]);
            q.live = true, q.done = t + l.latency(), q_busy = q.done;
            break;
        case LOp::Esadd: case LOp::Ersadd: case LOp::Eleng: case LOp::Erleng: case LOp::Eatanxy: case LOp::Eatanxz:
        case LOp::Esum: case LOp::Esqrt: case LOp::Ersqrt: case LOp::Ercpr: case LOp::Esin: case LOp::Eatan:
        case LOp::Eexp: {
            const Vf s = vu.vf[l.fs];
            const double x = val(s.u[0]), y = val(s.u[1]), z = val(s.u[2]), w = val(s.u[3]), f = val(s.u[l.fsf]);
            const double sq = val(chop(x * x + y * y + z * z).v);
            double r = 0;
            switch (l.op) {
            case LOp::Esadd: r = x * x + y * y + z * z; break;
            case LOp::Ersadd: r = 1.0 / sq; break;
            case LOp::Eleng: r = std::sqrt(sq); break;
            case LOp::Erleng: r = 1.0 / std::sqrt(sq); break;
            case LOp::Eatanxy: r = std::atan2(y, x); break;
            case LOp::Eatanxz: r = std::atan2(z, x); break;
            case LOp::Esum: r = x + y + z + w; break;
            case LOp::Esqrt: r = std::sqrt(std::fabs(f)); break;
            case LOp::Ersqrt: r = 1.0 / std::sqrt(std::fabs(f)); break;
            case LOp::Ercpr: r = 1.0 / f; break;
            case LOp::Esin: r = std::sin(f); break;
            case LOp::Eatan: r = std::atan(f); break;
            default: r = std::exp(-f); break;
            }
            p.p = chop(r).v;
            p.live = true, p.done = t + l.latency(), p_busy = p.done;
            break;
        }
        case LOp::Fceq: setvi(1, (clipv & 0xffffff) == static_cast<uint32_t>(l.imm)); break;
        case LOp::Fcset: {
            // CLIP judgements still in flight (this instruction's own included) land after the set, each shifting
            // it up by six bits: their low bits stay, the set value goes above them.
            unsigned bits = 0;
            for (const FlagSnap& s : snaps)
                if (s.clip && s.cycle + 4 > t) bits += 6;
            if (bits >= 24) vu.clip &= 0xffffffu;
            else vu.clip = ((static_cast<uint32_t>(l.imm) << bits) | (vu.clip & ((1u << bits) - 1u))) & 0xffffffu;
            break;
        }
        case LOp::Fcand: setvi(1, (clipv & static_cast<uint32_t>(l.imm)) != 0); break;
        case LOp::Fcor: setvi(1, ((clipv | static_cast<uint32_t>(l.imm)) & 0xffffff) == 0xffffff); break;
        case LOp::Fcget: setvi(l.ft, clipv & 0xfff); break;
        case LOp::Fseq: setvi(l.ft, (statv & 0xfff) == static_cast<uint32_t>(l.imm)); break;
        case LOp::Fsset: vu.status = (vu.status & 0x3f) | (static_cast<uint32_t>(l.imm) & 0xfc0); break;
        case LOp::Fsand: setvi(l.ft, statv & static_cast<uint32_t>(l.imm)); break;
        case LOp::Fsor: setvi(l.ft, (statv | static_cast<uint32_t>(l.imm)) & 0xfff); break;
        case LOp::Fmeq: setvi(l.ft, (macv & 0xffff) == vu.vi[l.fs]); break;
        case LOp::Fmand: setvi(l.ft, macv & vu.vi[l.fs]); break;
        case LOp::Fmor: setvi(l.ft, macv | vu.vi[l.fs]); break;
        case LOp::Xtop: setvi(l.ft, vu.top & 0x3ff); break;
        case LOp::Xitop: setvi(l.ft, vu.itop & 0x3ff); break;
        case LOp::Xgkick: vu.xgkick(vu, vu.vi[l.fs] & mq); break;
        case LOp::B: branch = take = true, target = branch_target(l, pc) & 0x7ff; break;
        case LOp::Bal: branch = take = true, target = branch_target(l, pc) & 0x7ff, setvi(l.ft, pc + 2); break;
        case LOp::Jr: branch = take = true, target = bvi(l.fs); break;
        case LOp::Jalr: branch = take = true, target = bvi(l.fs), setvi(l.ft, pc + 2); break;
        case LOp::Ibeq: branch = true, take = bvi(l.ft) == bvi(l.fs), target = branch_target(l, pc) & 0x7ff; break;
        case LOp::Ibne: branch = true, take = bvi(l.ft) != bvi(l.fs), target = branch_target(l, pc) & 0x7ff; break;
        case LOp::Ibltz: branch = true, take = static_cast<int16_t>(bvi(l.fs)) < 0, target = branch_target(l, pc) & 0x7ff; break;
        case LOp::Ibgtz: branch = true, take = static_cast<int16_t>(bvi(l.fs)) > 0, target = branch_target(l, pc) & 0x7ff; break;
        case LOp::Iblez: branch = true, take = static_cast<int16_t>(bvi(l.fs)) <= 0, target = branch_target(l, pc) & 0x7ff; break;
        case LOp::Ibgez: branch = true, take = static_cast<int16_t>(bvi(l.fs)) >= 0, target = branch_target(l, pc) & 0x7ff; break;
        }
        // The upper's result lands (it wins over the lower's write to the same register).
        if (udst == 32) {
            vu.acc = ut;
        } else if (udst > 0) {
            mput(vu.vf[udst], ut, u.op == UOp::Opmsub ? 0xe : u.dest);
        }
        if (l.op == LOp::Loi) vu.i = static_cast<uint32_t>(l.imm);
        if (l.op == LOp::Waitq) land_q();
        if (l.op == LOp::Waitp) land_p();
        // Readiness of what this instruction writes.
        const auto mark = [&](int r, uint8_t fields) {
            if (r <= 0 || r >= 32) return;
            for (unsigned f = 0; f < 4; ++f)
                if (fields & fb(f)) ready[r][f] = t + 4;
        };
        mark(u.vf_dest(), u.dest);
        mark(l.vf_dest(), l.dest);
        prev_valid = true, prev_pc = pc, prev_vi = wvi, prev_old = old_w;
        // Control.
        if (in_slot) {
            in_slot = false;
            if (have_jump) {
                pc = next_after_slot;
                have_jump = false;
            } else {
                ++pc;
            }
            return true;
        }
        if (u.e) {
            stop = true;
            in_slot = true;
            ++pc;
            return true;
        }
        if (branch) {
            in_slot = true;
            have_jump = take;
            next_after_slot = target;
            ++pc;
            return true;
        }
        ++pc;
        return true;
    }
};

}  // namespace

bool run(Vu& vu, const uint32_t* words, uint32_t n, uint32_t load, uint32_t start, const char** why, bool old_vi) {
    Machine m(vu, words, n, load);
    m.old_vi = old_vi;
    // The entries, as docs/vu.md defines them.
    m.leaders.insert(load);
    for (uint32_t k = 0; k < n; ++k) {
        const Insn in = decode(words[2 * k], words[2 * k + 1]);
        const uint32_t a = load + k;
        if (in.upper.e && m.in(a + 2)) m.leaders.insert(a + 2);
        if (in.lower.is_branch()) {
            if (m.in(a + 2)) m.leaders.insert(a + 2);
            if (in.lower.op != LOp::Jr && in.lower.op != LOp::Jalr) {
                const uint32_t tg = branch_target(in.lower, a) & 0x7ff;
                if (m.in(tg)) m.leaders.insert(tg);
            }
        }
    }
    if (!m.leaders.count(start)) {
        *why = "not an entry";
        return false;
    }
    uint32_t pc = start, next = 0;
    bool slot = false, stop = false, jump = false;
    for (int guard = 0; guard < 1000000; ++guard) {
        const bool was_slot = slot;
        if (!m.step(pc, slot, stop, next, jump, why)) return false;
        if (was_slot && stop) {
            m.drain();
            vu.tpc = pc;
            return true;
        }
        if (was_slot && !m.in(pc)) {
            *why = "jump out of the program";
            return false;
        }
        if (was_slot && !m.leaders.count(pc)) {
            *why = "jump to a non-entry";
            return false;
        }
    }
    *why = "runaway";
    return false;
}

}  // namespace vuref
