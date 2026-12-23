// qilin_vu_difftest_gen: random VU programs, translated by the lifter, written to one C++ file for
// qilin_vu_difftest to run against the reference interpreter (ref.cpp).
//
// Each program is 40-64 instructions: random upper ops of every kind (bc, i, q, acc forms, dest masks, the I bit)
// over vf0-vf8 (so results feed each other and the scheduler stalls), random lower ops of every non-branch kind
// (memory, integer, the divider and the EFU with waits, flag reads soon after flag writes, the random unit, xtop,
// xgkick), forward branches of each kind with random delay slots, a counted loop closed by an ibne right after the
// iaddi that steps its counter (the branch rule), a jr to an entry, and an end (E bit) with its delay slot.
// After them, hand-written programs for the flag timing hazards and results carried across a block boundary
// (docs/vu.md), each with the vi1 it must leave.
#include <cstdio>
#include <format>
#include <fstream>
#include <print>
#include <random>
#include <string>
#include <vector>

#include "vu.hpp"
#include "vu_lift.hpp"

using namespace qilin;

namespace {

std::mt19937 rng(20261209);
uint32_t rnd(uint32_t n) { return std::uniform_int_distribution<uint32_t>(0, n - 1)(rng); }

uint32_t random_upper() {
    if (rnd(4) == 0) return 0x2ff;  // nop
    const uint32_t dest = 1 + rnd(15), ft = rnd(9), fs = rnd(9), fd = rnd(9);
    if (rnd(2) == 0) {
        const uint32_t op6 = rnd(0x30);
        const uint32_t d = op6 == 0x2e ? 0xe : dest;
        return d << 21 | ft << 16 | fs << 11 | fd << 6 | op6;
    }
    static const uint32_t k11[] = {0x03c, 0x03d, 0x03e, 0x03f, 0x07c, 0x07d, 0x07e, 0x07f, 0x0bc, 0x0bd, 0x0be, 0x0bf,
                                   0x0fc, 0x0fd, 0x0fe, 0x0ff, 0x13c, 0x13d, 0x13e, 0x13f, 0x17c, 0x17d, 0x17e, 0x17f,
                                   0x1bc, 0x1bd, 0x1be, 0x1bf, 0x1fc, 0x1fd, 0x1fe, 0x1ff, 0x23c, 0x23d, 0x23e, 0x23f,
                                   0x27c, 0x27d, 0x27e, 0x27f, 0x2bc, 0x2bd, 0x2be, 0x2fc, 0x2fd, 0x2fe};
    const uint32_t op11 = k11[rnd(sizeof k11 / sizeof k11[0])];
    const uint32_t d = (op11 == 0x2fe || op11 == 0x1ff) ? 0xe : dest;
    return d << 21 | ft << 16 | fs << 11 | op11;
}

// A random lower op that is not a branch and writes no VI above vi8.
uint32_t random_lower() {
    for (;;) {
        const uint32_t dest = rnd(16), ft = rnd(9), fs = rnd(9), fd = rnd(9);
        uint32_t w = 0;
        const uint32_t kind = rnd(10);
        if (kind < 2) {
            static const uint32_t k6[] = {0x30, 0x31, 0x32, 0x34, 0x35};
            w = 0x40u << 25 | dest << 21 | ft << 16 | fs << 11 | fd << 6 | k6[rnd(5)];
        } else if (kind < 6) {
            static const uint32_t k11[] = {0x33c, 0x33d, 0x37c, 0x37d, 0x37e, 0x37f, 0x3bc, 0x3bd, 0x3be, 0x3bf, 0x3fc,
                                           0x3fd, 0x3fe, 0x3ff, 0x43c, 0x43d, 0x43e, 0x43f, 0x67c, 0x6bc, 0x6bd, 0x6fc,
                                           0x73c, 0x73d, 0x73e, 0x73f, 0x77c, 0x77d, 0x77e, 0x7bc, 0x7bd, 0x7be, 0x7bf,
                                           0x7fc, 0x7fd, 0x7fe, 0x3bc, 0x3bf, 0x3bc, 0x3bf};
            w = 0x40u << 25 | dest << 21 | ft << 16 | fs << 11 | k11[rnd(sizeof k11 / sizeof k11[0])];
        } else {
            static const uint32_t k7[] = {0x00, 0x01, 0x04, 0x05, 0x08, 0x09, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                                          0x18, 0x1a, 0x1b, 0x1c, 0x16, 0x1a, 0x12};
            const uint32_t op7 = k7[rnd(sizeof k7 / sizeof k7[0])];
            w = op7 << 25 | dest << 21 | ft << 16 | fs << 11 | rnd(0x800);
            if (op7 >= 0x10 && op7 <= 0x13) w = op7 << 25 | rnd(1u << 24);
        }
        const vu::Lower l = vu::decode_lower(w);
        if (l.op == vu::LOp::Invalid || l.is_branch()) continue;
        unsigned r = 0;
        if (l.writes_vi(&r) && r > 8) continue;
        return w;
    }
}

uint32_t branch_word(vu::LOp op, uint32_t pc, uint32_t target, uint32_t a, uint32_t b) {
    const uint32_t imm = (target - pc - 1) & 0x7ff;
    switch (op) {
    case vu::LOp::B: return 0x20u << 25 | imm;
    case vu::LOp::Bal: return 0x21u << 25 | a << 16 | imm;
    case vu::LOp::Ibeq: return 0x28u << 25 | a << 16 | b << 11 | imm;
    case vu::LOp::Ibne: return 0x29u << 25 | a << 16 | b << 11 | imm;
    case vu::LOp::Ibltz: return 0x2cu << 25 | b << 11 | imm;
    case vu::LOp::Ibgtz: return 0x2du << 25 | b << 11 | imm;
    case vu::LOp::Iblez: return 0x2eu << 25 | b << 11 | imm;
    case vu::LOp::Ibgez: return 0x2fu << 25 | b << 11 | imm;
    default: return 0;
    }
}

uint32_t random_float() {
    switch (rnd(5)) {
    case 0: return 0;
    case 1: return rnd(2) << 31 | (120 + rnd(16)) << 23 | rnd(1u << 23);
    case 2: return rnd(2) << 31 | (rnd(2) ? 254 + rnd(2) : 1 + rnd(3)) << 23 | rnd(1u << 23);
    default: return rnd(2) << 31 | (100 + rnd(56)) << 23 | rnd(1u << 23);
    }
}

std::vector<uint32_t> program(uint32_t n, uint32_t load) {
    std::vector<uint32_t> lo(n), up(n);
    std::vector<bool> fixed(n, false);
    for (uint32_t k = 0; k < n; ++k) up[k] = random_upper(), lo[k] = random_lower();
    const uint32_t J = n - 4;  // an entry (the target of the b at n-6): jr goes there
    const uint32_t L = 8 + rnd(n / 2 - 8);
    const auto fix = [&](uint32_t k, uint32_t w) { lo[k] = w, fixed[k] = true; };
    fix(0, 0x08u << 25 | 15u << 16 | 2);                      // iaddiu vi15, vi0, 2
    fix(1, 0x08u << 25 | 14u << 16 | ((load + J) & 0x7ff));  // iaddiu vi14, vi0, J
    fix(L - 1, 0x40u << 25 | 15u << 16 | 15u << 11 | (0x1fu << 6) | 0x32);  // iaddi vi15, vi15, -1
    fix(L, branch_word(vu::LOp::Ibne, load + L, load + 2 + rnd(L - 3), 15, 0));
    fixed[L + 1] = true;
    fix(n - 6, branch_word(vu::LOp::B, load + n - 6, load + n - 4, 0, 0));
    fixed[n - 5] = true;
    up[n - 2] |= 1u << 30;  // E
    fixed[n - 2] = fixed[n - 1] = true;
    // Forward branches.
    for (uint32_t k = 2; k + 8 < n; ++k) {
        if (fixed[k] || fixed[k + 1] || rnd(8)) continue;
        if (k + 1 == L - 1 || k == L - 1) continue;
        static const vu::LOp kOps[] = {vu::LOp::B, vu::LOp::Bal, vu::LOp::Ibeq, vu::LOp::Ibne, vu::LOp::Ibltz,
                                       vu::LOp::Ibgtz, vu::LOp::Iblez, vu::LOp::Ibgez, vu::LOp::Jr, vu::LOp::Ibne};
        const vu::LOp op = kOps[rnd(10)];
        if (op == vu::LOp::Jr) {
            if (k >= J) continue;
            fix(k, 0x24u << 25 | 14u << 11);
        } else {
            uint32_t t = k + 2 + rnd(n - 3 - (k + 2));
            if (t == L) t = L - 1;  // (into the loop's ibne past its counter step would never end)
            fix(k, branch_word(op, load + k, load + t, 1 + rnd(8), rnd(9)));
        }
        fixed[k + 1] = true;
    }
    // The I bit now and then (not on fixed lower words).
    for (uint32_t k = 2; k < n; ++k)
        if (!fixed[k] && rnd(16) == 0) up[k] |= 1u << 31, lo[k] = random_float();
    std::vector<uint32_t> w(2 * n);
    for (uint32_t k = 0; k < n; ++k) w[2 * k] = lo[k], w[2 * k + 1] = up[k];
    return w;
}

// The flag timing hazards: an upper op's flags land 4 cycles after its issue, FSSET/FCSET and the divider's I/D bits
// when they happen. Each program ends with vi1 as the hardware's model leaves it (and, in program order, would not).
struct Directed {
    const char* what;
    std::vector<uint32_t> words;  // lower, upper pairs; the end (E bit) is added
    uint16_t vi1;
};

std::vector<Directed> directed() {
    constexpr uint32_t kNopL = 0x8000033cu, kNopU = 0x2ffu;
    constexpr uint32_t kSubZero = 0xf << 21 | 1u << 6 | 0x2c;       // sub.xyzw vf1, vf0, vf0: Z in every field
    constexpr uint32_t kAddZero = 0xf << 21 | 1u << 6 | 0x28;       // add.xyzw vf1, vf0, vf0: Z in x, y, z
    constexpr uint32_t kClipw = 0xe << 21 | 2u << 16 | 1u << 11 | 0x1ff;  // clipw.xyz vf1, vf2w
    constexpr uint32_t kFsset0 = 0x2a000000u, kFssetAll = 0x2a2007c0u;     // fsset 0, fsset 0xfc0
    const auto fsand1 = [](uint32_t imm) { return 0x2c010000u | ((imm & 0x800) << 10) | (imm & 0x7ff); };
    const auto nops = [&](std::vector<uint32_t>& w, int n) {
        for (int k = 0; k < n; ++k) w.insert(w.end(), {kNopL, kNopU});
    };
    std::vector<Directed> d;
    {   // FSSET under an FMAC in flight: the FMAC's sticky Z lands after the clear.
        Directed x{"fsset under an FMAC op in flight", {kFsset0, kNopU, kNopL, kSubZero, kFsset0, kNopU}, 0x40};
        nops(x.words, 4);
        x.words.insert(x.words.end(), {fsand1(0x40), kNopU});
        d.push_back(x);
    }
    {   // A status read after FSSET, under an older FMAC op still in flight: it sees the set.
        Directed x{"status read after fsset, an FMAC op in flight", {kFsset0, kNopU, kNopL, kSubZero}, 0xfc0};
        nops(x.words, 4);
        x.words.insert(x.words.end(), {kNopL, kAddZero, kFssetAll, kNopU, fsand1(0xfc0), kNopU});
        d.push_back(x);
    }
    {   // A clip read after FCSET, under a CLIPW still in flight: it sees the set value.
        Directed x{"clip read after fcset, a clipw in flight", {kNopL, kClipw, 0x22123456u, kNopU, 0x38010000u, kNopU}, 0x456};
        d.push_back(x);
    }
    {   // The divider's I bit (0/0) lands at its cycle 7, while an FMAC op issued just before is in flight.
        Directed x{"status read of the divider's I/D under an FMAC op in flight", {kFsset0, kNopU, 0x800003bcu, kNopU}, 0x10};
        nops(x.words, 5);
        x.words.insert(x.words.end(), {kNopL, kAddZero, fsand1(0x30), kNopU});
        d.push_back(x);
    }
    // Across a block boundary (docs/vu.md, "Block boundaries"): ibne vi0, vi0 ends the block one instruction after
    // the result's issue, so it is still in flight there; the next block (an entry) reads it once it has landed.
    constexpr uint32_t kIbneNext = 0x52000001u, kWaitq = 0x800003bfu;
    {   // The divider's I bit (0/0), its Q still on its way at the boundary: waitq, then the status read.
        Directed x{"the divider's I/D across a block boundary, read after waitq", {kFsset0, kNopU, 0x800003bcu, kNopU, kIbneNext, kNopU, kNopL, kNopU, kWaitq, kNopU, fsand1(0x30), kNopU}, 0x10};
        d.push_back(x);
    }
    {   // An FMAC op's Z and sticky Z on their way at the boundary, read 4 instructions into the next block.
        Directed x{"an FMAC op's status across a block boundary", {kFsset0, kNopU, kNopL, kSubZero, kIbneNext, kNopU, kNopL, kNopU}, 0x41};
        nops(x.words, 4);
        x.words.insert(x.words.end(), {fsand1(0x41), kNopU});
        d.push_back(x);
    }
    for (Directed& x : d) x.words.insert(x.words.end(), {kNopL, 0x400002ffu, kNopL, kNopU});
    return d;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::println(stderr, "usage: qilin_vu_difftest_gen <out.cpp> [count]");
        return 2;
    }
    const int count = argc > 2 ? std::atoi(argv[2]) : 200;
    std::string code = "// Written by qilin_vu_difftest_gen.\n#include \"qilin/rt/vu_ops.hpp\"\n#include \"cases.hpp\"\n\n"
                       "#if defined(__GNUC__)\n#pragma GCC diagnostic ignored \"-Wunused-label\"\n#endif\n\n";
    std::string table;
    for (int c = 0; c < count; ++c) {
        VuProgram p;
        p.unit = 1;
        p.load = rnd(4) == 0 ? 0x100 + rnd(0x100) : 0;
        p.words = program(40 + rnd(25), p.load);
        // Every other program as `qilin vu` translates a game none of whose programs reads MAC or status: those are
        // then dead at the end (and not compared), so the translation drops every flag no instruction can read.
        VuLiftOptions o;
        o.mac_live_at_exit = o.status_live_at_exit = c % 2 == 0;
        const VuLifted l = vu_lift(p, o);
        code += std::format("static const uint32_t kW{}[] = {{", c);
        for (size_t k = 0; k < p.words.size(); ++k) code += std::format("{}0x{:08x}u,", k % 8 ? "" : "\n    ", p.words[k]);
        code += "\n};\n" + l.code + "\n";
        table += std::format("    {{kW{}, {}, 0x{:x}, {}, {}, -1}},\n", c, p.size(), p.load, l.name, c % 2 == 0);
    }
    int c = count;
    for (const Directed& x : directed()) {
        VuProgram p;
        p.unit = 1;
        p.load = 0;
        p.words = x.words;
        const VuLifted l = vu_lift(p, VuLiftOptions{});
        code += std::format("// {}\nstatic const uint32_t kW{}[] = {{", x.what, c);
        for (size_t k = 0; k < p.words.size(); ++k) code += std::format("{}0x{:08x}u,", k % 8 ? "" : "\n    ", p.words[k]);
        code += "\n};\n" + l.code + "\n";
        table += std::format("    {{kW{}, {}, 0x{:x}, {}, true, 0x{:x}}},\n", c, p.size(), p.load, l.name, x.vi1);
        ++c;
    }
    code += "const VuCase kVuCases[] = {\n" + table + "};\n";
    code += std::format("const std::size_t kVuCaseCount = {};\n", c);
    std::ofstream f(argv[1], std::ios::binary);
    f << code;
    return f ? 0 : 1;
}
