// The EE helpers' differential test: every helper of ee_muldiv/ee_mmi/ee_fpu/ee_cop2.hpp against the separately
// written reference (ref.cpp), on random states biased toward the edge cases (float specials: zeros, denormals,
// exponent-255 values, the maximum, values near each other for cancellation; integer extremes; aliased registers).
//
// Usage: qilin_ee_difftest [cases per op] [seed]. Exit code 0 when every case agrees, 1 otherwise.
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/ee_cop2.hpp"
#include "qilin/rt/ee_fpu.hpp"
#include "qilin/rt/ee_mmi.hpp"
#include "qilin/rt/ee_muldiv.hpp"
#include "ref.hpp"

using namespace qilin::rt::ee;
using ee_difftest::Args;

namespace {

// --- Random numbers (splitmix64). ---
uint64_t g_state = 0x243F6A8885A308D3ull;
uint64_t rnd() {
    uint64_t z = (g_state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
uint32_t rn(uint32_t n) { return static_cast<uint32_t>(rnd() % n); }

uint32_t rand_float() {
    static const uint32_t specials[] = {
        0x00000000, 0x80000000, 0x7FFFFFFF, 0xFFFFFFFF, 0x7F800000, 0xFF800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x00000001,
        0x807FFFFF, 0x00400000, 0x00800000, 0x80800000, 0x00800001, 0x3F800000, 0xBF800000, 0x3F7FFFFF, 0x3FFFFFFF,
        0x40000000, 0x4B000000, 0x4AFFFFFF, 0x4F000000, 0xCF000000, 0x4EFFFFFF, 0x7FC00000, 0x7FFFFFFE, 0x01000000,
        0x00FFFFFF, 0x20000000, 0x5F800000, 0x1F800000, 0x3F000000,
    };
    const uint32_t s = static_cast<uint32_t>(rnd() & 0x80000000u);
    const uint32_t m = static_cast<uint32_t>(rnd()) & 0x7FFFFFu;
    switch (rn(8)) {
    case 0: case 1: return specials[rn(sizeof(specials) / sizeof(specials[0]))];
    case 2: return static_cast<uint32_t>(rnd());
    case 3: return s | ((100 + rn(56)) << 23) | m;           // ordinary magnitudes
    case 4: return s | ((200 + rn(56)) << 23) | m;           // toward overflow (exponent 255 included)
    case 5: return s | (rn(40) << 23) | m;                   // toward underflow (exponent 0 included)
    case 6: return s | ((120 + rn(16)) << 23) | (rn(4) ? m : (rn(2) ? 0x7FFFFFu : 0u));
    default: return s | (127u << 23) | m;
    }
}
uint32_t rand_word() {
    static const uint32_t specials[] = {0, 1, 0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu, 0x8000, 0x7FFF, 0xFFFF8000u, 0xFFFF,
                                        0x80, 0x7F, 0xFF, 0xFFFFFF80u, 0x00010000u, 2, 0xFFFFFFFEu, 0x80008000u, 0x7FFF7FFFu};
    switch (rn(4)) {
    case 0: return specials[rn(sizeof(specials) / sizeof(specials[0]))];
    case 1: return rn(64) - 32;
    default: return static_cast<uint32_t>(rnd());
    }
}
// A value close to x (same exponent region, maybe the opposite sign): the cancellation and rounding cases.
uint32_t near(uint32_t x) {
    switch (rn(5)) {
    case 0: return x ^ 0x80000000u;
    case 1: return x + rn(3) - 1;
    case 2: return (x ^ 0x80000000u) + rn(5) - 2;
    case 3: return x + ((rn(50) - 25u) << 23);
    default: return (x & 0xFF800000u) | (static_cast<uint32_t>(rnd()) & 0x7FFFFFu);
    }
}

void rand_state(Cpu& c) {
    for (auto& r : c.gpr)
        for (auto& w : r.w) w = rand_word();
    c.gpr[0] = U128{};
    for (auto& w : c.hi.w) w = rand_word();
    for (auto& w : c.lo.w) w = rand_word();
    c.sa = rn(128);
    for (auto& f : c.fpr) f = rand_float();
    c.fcr31 = static_cast<uint32_t>(rnd()) & 0x0083C078u;
    c.facc = rand_float();
    for (auto& v : c.vf)
        for (auto& u : v.u) u = rand_float();
    c.vf[0] = Vf{{0, 0, 0, 0x3F800000u}};
    for (auto& v : c.vi) v = static_cast<uint16_t>(rn(4) ? rnd() : rn(8));
    c.vi[0] = 0;
    for (auto& u : c.vacc.u) u = rand_float();
    c.vq = rand_float();
    c.vp = rand_float();
    c.vi_reg = rand_float();
    c.vr = 0x3F800000u | (static_cast<uint32_t>(rnd()) & 0x7FFFFFu);
    c.vstatus = static_cast<uint32_t>(rnd()) & 0xFFFu;
    c.vmac = static_cast<uint32_t>(rnd()) & 0xFFFFu;
    c.vclip = static_cast<uint32_t>(rnd()) & 0xFFFFFFu;
}

// --- VU0 memory behind the bus. ---
uint8_t g_mem_helper[4096], g_mem_ref[4096];
uint8_t* g_mem = g_mem_helper;
void bus_read(Cpu&, uint32_t address, void* data, unsigned size) {
    if (address < cop2::kVu0Data || address + size > cop2::kVu0Data + 4096) {
        std::fprintf(stderr, "difftest: unexpected bus read at 0x%08x\n", address);
        std::exit(2);
    }
    std::memcpy(data, g_mem + (address - cop2::kVu0Data), size);
}
void bus_write(Cpu&, uint32_t address, const void* data, unsigned size) {
    if (address < cop2::kVu0Data || address + size > cop2::kVu0Data + 4096) {
        std::fprintf(stderr, "difftest: unexpected bus write at 0x%08x\n", address);
        std::exit(2);
    }
    std::memcpy(g_mem + (address - cop2::kVu0Data), data, size);
}

// --- The ops. ---
using Fn = void (*)(Cpu&, const Args&);
enum Gen { kInt, kFloat, kVu, kVuLower, kCtrl, kCtrlW };
struct Op {
    const char* name;
    Fn fn;
    Gen gen;
};

#define D3(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d, a.s, a.t); }, kInt}
#define S2(n) {#n, [](Cpu& c, const Args& a) { n(c, a.s, a.t); }, kInt}
#define DT(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d, a.t); }, kInt}
#define DS(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d, a.s); }, kInt}
#define D1(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d); }, kInt}
#define S1(n) {#n, [](Cpu& c, const Args& a) { n(c, a.s); }, kInt}
#define SH(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d, a.t, a.sa); }, kInt}
#define F3(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d, a.s, a.t); }, kFloat}
#define F2(n) {#n, [](Cpu& c, const Args& a) { n(c, a.s, a.t); }, kFloat}
#define FD(n) {#n, [](Cpu& c, const Args& a) { n(c, a.d, a.s); }, kFloat}
#define VFAM(n)                                                                                     \
    {"v" #n, [](Cpu& c, const Args& a) { v##n(c, a.dest, a.d, a.s, a.t); }, kVu},                   \
    {"v" #n "bc", [](Cpu& c, const Args& a) { v##n##bc(c, a.dest, a.d, a.s, a.t, a.bc); }, kVu},   \
    {"v" #n "q", [](Cpu& c, const Args& a) { v##n##q(c, a.dest, a.d, a.s); }, kVu},                 \
    {"v" #n "i", [](Cpu& c, const Args& a) { v##n##i(c, a.dest, a.d, a.s); }, kVu},                 \
    {"v" #n "a", [](Cpu& c, const Args& a) { v##n##a(c, a.dest, a.s, a.t); }, kVu},                 \
    {"v" #n "abc", [](Cpu& c, const Args& a) { v##n##abc(c, a.dest, a.s, a.t, a.bc); }, kVu},       \
    {"v" #n "aq", [](Cpu& c, const Args& a) { v##n##aq(c, a.dest, a.s); }, kVu},                    \
    {"v" #n "ai", [](Cpu& c, const Args& a) { v##n##ai(c, a.dest, a.s); }, kVu}
#define VDS(n) {#n, [](Cpu& c, const Args& a) { n(c, a.dest, a.d, a.s); }, kVu}

const Op kOps[] = {
    // ee_muldiv.hpp
    D3(mult), D3(multu), D3(madd), D3(maddu), D3(mult1), D3(multu1), D3(madd1), D3(maddu1),
    S2(div), S2(divu), S2(div1), S2(divu1),
    D1(mfhi), D1(mflo), D1(mfhi1), D1(mflo1), S1(mthi), S1(mtlo), S1(mthi1), S1(mtlo1),
    // ee_mmi.hpp
    D3(paddw), D3(psubw), D3(paddh), D3(psubh), D3(paddb), D3(psubb), D3(paddsw), D3(psubsw), D3(paddsh),
    D3(psubsh), D3(paddsb), D3(psubsb), D3(padduw), D3(psubuw), D3(padduh), D3(psubuh), D3(paddub), D3(psubub),
    D3(pcgtw), D3(pcgth), D3(pcgtb), D3(pceqw), D3(pceqh), D3(pceqb), D3(pmaxw), D3(pminw), D3(pmaxh), D3(pminh),
    D3(pand), D3(por), D3(pxor), D3(pnor), D3(padsbh), DT(pabsw), DT(pabsh), DS(plzcw),
    D3(pextlw), D3(pextuw), D3(pextlh), D3(pextuh), D3(pextlb), D3(pextub), D3(ppacw), D3(ppach), D3(ppacb),
    DT(pext5), DT(ppac5), D3(pcpyld), D3(pcpyud), DT(pcpyh), D3(pinth), D3(pinteh),
    DT(pexeh), DT(pexch), DT(prevh), DT(pexew), DT(pexcw), DT(prot3w),
    SH(psllh), SH(psrlh), SH(psrah), SH(psllw), SH(psrlw), SH(psraw), D3(psllvw), D3(psrlvw), D3(psravw),
    D1(pmfhi), D1(pmflo), S1(pmthi), S1(pmtlo), D1(pmfhl_lw), D1(pmfhl_uw), D1(pmfhl_slw), D1(pmfhl_lh), D1(pmfhl_sh),
    S1(pmthl_lw), D3(pmultw), D3(pmaddw), D3(pmsubw), D3(pmultuw), D3(pmadduw), S2(pdivw), S2(pdivuw), S2(pdivbw),
    D3(pmulth), D3(pmaddh), D3(pmsubh), D3(phmadh), D3(phmsbh),
    D1(mfsa), S1(mtsa),
    {"mtsab", [](Cpu& c, const Args& a) { mtsab(c, a.s, static_cast<uint32_t>(a.imm)); }, kInt},
    {"mtsah", [](Cpu& c, const Args& a) { mtsah(c, a.s, static_cast<uint32_t>(a.imm)); }, kInt},
    D3(qfsrv),
    // ee_fpu.hpp
    F3(add_s), F3(sub_s), F3(mul_s), F3(div_s), F3(madd_s), F3(msub_s), F3(max_s), F3(min_s), F3(rsqrt_s),
    F2(adda_s), F2(suba_s), F2(mula_s), F2(madda_s), F2(msuba_s), F2(c_eq_s), F2(c_lt_s), F2(c_le_s),
    {"sqrt_s", [](Cpu& c, const Args& a) { sqrt_s(c, a.d, a.t); }, kFloat},
    {"c_f_s", [](Cpu& c, const Args&) { c_f_s(c); }, kFloat},
    FD(abs_s), FD(neg_s), FD(mov_s), FD(cvt_s_w), FD(cvt_w_s),
    // ee_cop2.hpp: upper
    VFAM(add), VFAM(sub), VFAM(mul), VFAM(madd), VFAM(msub),
    {"vopmula", [](Cpu& c, const Args& a) { vopmula(c, a.s, a.t); }, kVu},
    {"vopmsub", [](Cpu& c, const Args& a) { vopmsub(c, a.d, a.s, a.t); }, kVu},
    {"vmax", [](Cpu& c, const Args& a) { vmax(c, a.dest, a.d, a.s, a.t); }, kVu},
    {"vmaxbc", [](Cpu& c, const Args& a) { vmaxbc(c, a.dest, a.d, a.s, a.t, a.bc); }, kVu},
    VDS(vmaxi),
    {"vmini", [](Cpu& c, const Args& a) { vmini(c, a.dest, a.d, a.s, a.t); }, kVu},
    {"vminibc", [](Cpu& c, const Args& a) { vminibc(c, a.dest, a.d, a.s, a.t, a.bc); }, kVu},
    VDS(vminii), VDS(vabs),
    VDS(vftoi0), VDS(vftoi4), VDS(vftoi12), VDS(vftoi15), VDS(vitof0), VDS(vitof4), VDS(vitof12), VDS(vitof15),
    {"vclip", [](Cpu& c, const Args& a) { vclip(c, a.s, a.t); }, kVu},
    {"vnop", [](Cpu& c, const Args&) { vnop(c); }, kVu},
    // ee_cop2.hpp: lower
    {"vdiv", [](Cpu& c, const Args& a) { vdiv(c, a.s, a.fsf, a.t, a.ftf); }, kVu},
    {"vsqrt", [](Cpu& c, const Args& a) { vsqrt(c, a.t, a.ftf); }, kVu},
    {"vrsqrt", [](Cpu& c, const Args& a) { vrsqrt(c, a.s, a.fsf, a.t, a.ftf); }, kVu},
    {"vwaitq", [](Cpu& c, const Args&) { vwaitq(c); }, kVu},
    {"viadd", [](Cpu& c, const Args& a) { viadd(c, a.d & 15, a.s & 15, a.t & 15); }, kVuLower},
    {"visub", [](Cpu& c, const Args& a) { visub(c, a.d & 15, a.s & 15, a.t & 15); }, kVuLower},
    {"viand", [](Cpu& c, const Args& a) { viand(c, a.d & 15, a.s & 15, a.t & 15); }, kVuLower},
    {"vior", [](Cpu& c, const Args& a) { vior(c, a.d & 15, a.s & 15, a.t & 15); }, kVuLower},
    {"viaddi", [](Cpu& c, const Args& a) { viaddi(c, a.d & 15, a.s & 15, a.imm); }, kVuLower},
    VDS(vmove), VDS(vmr32),
    {"vmfir", [](Cpu& c, const Args& a) { vmfir(c, a.dest, a.d, a.s & 15); }, kVuLower},
    {"vmtir", [](Cpu& c, const Args& a) { vmtir(c, a.d & 15, a.s, a.fsf); }, kVuLower},
    {"vlqi", [](Cpu& c, const Args& a) { vlqi(c, a.dest, a.d, a.s & 15); }, kVuLower},
    {"vlqd", [](Cpu& c, const Args& a) { vlqd(c, a.dest, a.d, a.s & 15); }, kVuLower},
    {"vsqi", [](Cpu& c, const Args& a) { vsqi(c, a.dest, a.s, a.t & 15); }, kVuLower},
    {"vsqd", [](Cpu& c, const Args& a) { vsqd(c, a.dest, a.s, a.t & 15); }, kVuLower},
    {"vilwr", [](Cpu& c, const Args& a) { vilwr(c, a.dest, a.d & 15, a.s & 15); }, kVuLower},
    {"viswr", [](Cpu& c, const Args& a) { viswr(c, a.dest, a.t & 15, a.s & 15); }, kVuLower},
    {"vrinit", [](Cpu& c, const Args& a) { vrinit(c, a.s, a.fsf); }, kVuLower},
    {"vrxor", [](Cpu& c, const Args& a) { vrxor(c, a.s, a.fsf); }, kVuLower},
    {"vrget", [](Cpu& c, const Args& a) { vrget(c, a.dest, a.d); }, kVuLower},
    {"vrnext", [](Cpu& c, const Args& a) { vrnext(c, a.dest, a.d); }, kVuLower},
    {"qmfc2", [](Cpu& c, const Args& a) { qmfc2(c, a.d, a.s); }, kVuLower},
    {"qmtc2", [](Cpu& c, const Args& a) { qmtc2(c, a.s, a.d); }, kVuLower},
    {"cfc2", [](Cpu& c, const Args& a) { if (a.d) c.gpr[a.d].d[0] = sext32(cfc2(c, a.s)); }, kCtrl},
    {"ctc2", [](Cpu& c, const Args& a) { ctc2(c, a.s, c.gpr[a.t].w[0]); }, kCtrlW},
};

unsigned pick_reg() {
    switch (rn(4)) {
    case 0: return rn(4);  // 0..3: zero register and aliasing
    default: return rn(32);
    }
}

Args rand_args(Gen g) {
    Args a{};
    a.d = pick_reg(), a.s = pick_reg(), a.t = pick_reg();
    a.dest = rn(16);
    a.bc = rn(4), a.fsf = rn(4), a.ftf = rn(4);
    a.sa = rn(32);
    a.imm = rn(2) ? static_cast<int32_t>(rn(32)) - 16 : static_cast<int32_t>(rnd() & 0xFFFF);
    if (g == kVuLower && rn(2)) a.imm = static_cast<int32_t>(rn(32)) - 16;
    if (g == kCtrl || g == kCtrlW) {
        static const unsigned regs[] = {0, 1, 5, 15, 16, 17, 18, 20, 21, 22, 27, 28, 29};
        do a.s = regs[rn(sizeof(regs) / sizeof(regs[0]))];
        while (g == kCtrlW && a.s == 29);
    }
    return a;
}

// Relate the sources so edge cases (equal magnitudes, cancellation) come up often.
void relate(Cpu& c, Gen g, const Args& a) {
    if (rn(3) != 0) return;
    if (g == kFloat) c.fpr[a.t] = near(c.fpr[a.s]);
    if (g == kVu && a.t != 0) {
        for (int i = 0; i < 4; ++i) c.vf[a.t].u[i] = near(c.vf[a.s].u[i]);
        if (rn(2))
            for (auto& u : c.vacc.u) u = near(u ^ 0x80000000u);
    }
    if (g == kInt && a.t != 0) {
        for (int i = 0; i < 4; ++i) c.gpr[a.t].w[i] = rn(2) ? c.gpr[a.s].w[i] : c.gpr[a.s].w[i] + rn(3) - 1;
    }
}


bool same(const Cpu& x, const Cpu& y, std::string& what) {
#define CMP(f)                                       \
    if (std::memcmp(&x.f, &y.f, sizeof(x.f)) != 0) { \
        what = #f;                                   \
        return false;                                \
    }
    CMP(gpr) CMP(hi) CMP(lo) CMP(sa) CMP(fpr) CMP(fcr31) CMP(facc) CMP(vf) CMP(vi) CMP(vacc) CMP(vq) CMP(vp) CMP(vi_reg)
    CMP(vr) CMP(vstatus) CMP(vmac) CMP(vclip)
#undef CMP
    return true;
}

void dump_diff(const Cpu& h, const Cpu& r) {
    for (unsigned i = 0; i < 32; ++i) {
        if (std::memcmp(&h.gpr[i], &r.gpr[i], 16)) std::fprintf(stderr, "  gpr%u helper %016" PRIx64 "%016" PRIx64 " ref %016" PRIx64 "%016" PRIx64 "\n", i, h.gpr[i].d[1], h.gpr[i].d[0], r.gpr[i].d[1], r.gpr[i].d[0]);
        if (h.fpr[i] != r.fpr[i]) std::fprintf(stderr, "  fpr%u helper %08x ref %08x\n", i, h.fpr[i], r.fpr[i]);
        for (int k = 0; k < 4; ++k)
            if (h.vf[i].u[k] != r.vf[i].u[k]) std::fprintf(stderr, "  vf%u[%d] helper %08x ref %08x\n", i, k, h.vf[i].u[k], r.vf[i].u[k]);
    }
    for (int k = 0; k < 4; ++k) {
        if (h.hi.w[k] != r.hi.w[k]) std::fprintf(stderr, "  hi.w%d helper %08x ref %08x\n", k, h.hi.w[k], r.hi.w[k]);
        if (h.lo.w[k] != r.lo.w[k]) std::fprintf(stderr, "  lo.w%d helper %08x ref %08x\n", k, h.lo.w[k], r.lo.w[k]);
        if (h.vacc.u[k] != r.vacc.u[k]) std::fprintf(stderr, "  acc[%d] helper %08x ref %08x\n", k, h.vacc.u[k], r.vacc.u[k]);
    }
    std::fprintf(stderr, "  fcr31 %08x/%08x facc %08x/%08x q %08x/%08x status %03x/%03x mac %04x/%04x clip %06x/%06x sa %u/%u r %08x/%08x\n",
                 h.fcr31, r.fcr31, h.facc, r.facc, h.vq, r.vq, h.vstatus, r.vstatus, h.vmac, r.vmac, h.vclip, r.vclip, h.sa,
                 r.sa, h.vr, r.vr);
}

}  // namespace

int main(int argc, char** argv) {
    const long per_op = argc > 1 ? std::strtol(argv[1], nullptr, 10) : 2000;
    if (argc > 2) g_state = std::strtoull(argv[2], nullptr, 0);
    std::printf("ee_difftest: seed 0x%016" PRIx64 ", %ld cases per op\n", g_state, per_op);

    Bus bus{};
    bus.read = bus_read;
    bus.write = bus_write;
    static Cpu helper, ref;
    uint64_t runs = 0, failures = 0;
    unsigned ops = 0;
    for (const Op& op : kOps) {
        ++ops;
        unsigned op_failures = 0;
        for (long n = 0; n < per_op; ++n) {
            rand_state(helper);
            helper.bus = &bus;
            const Args a = rand_args(op.gen);
            relate(helper, op.gen, a);
            ref = helper;
            for (auto& b : g_mem_helper) b = static_cast<uint8_t>(rnd());
            std::memcpy(g_mem_ref, g_mem_helper, sizeof g_mem_ref);
            const uint32_t cms = rn(0x10000);
            cop2::g_cmsar0 = cms;
            ee_difftest::RefEnv env{g_mem_ref, cms};

            g_mem = g_mem_helper;
            op.fn(helper, a);
            if (!ee_difftest::ref_exec(op.name, ref, a, env)) {
                std::fprintf(stderr, "ee_difftest: the reference has no %s\n", op.name);
                return 1;
            }
            ++runs;
            std::string what;
            bool ok = same(helper, ref, what);
            if (ok && std::memcmp(g_mem_helper, g_mem_ref, sizeof g_mem_ref) != 0) ok = false, what = "mem";
            if (ok && cop2::g_cmsar0 != env.cmsar0) ok = false, what = "cmsar0";
            if (!ok) {
                ++failures;
                if (++op_failures <= 3) {
                    std::fprintf(stderr, "MISMATCH %s (%s) d=%u s=%u t=%u dest=%x bc=%u fsf=%u ftf=%u sa=%u imm=%d\n", op.name,
                                 what.c_str(), a.d, a.s, a.t, a.dest, a.bc, a.fsf, a.ftf, a.sa, a.imm);
                    dump_diff(helper, ref);
                }
            }
        }
        if (op_failures) std::fprintf(stderr, "%s: %u of %ld cases differ\n", op.name, op_failures, per_op);
    }
    std::printf("ee_difftest: %u ops, %" PRIu64 " cases, %" PRIu64 " mismatches\n", ops, runs, failures);
    return failures ? 1 : 0;
}
