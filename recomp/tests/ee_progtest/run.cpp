// The executed differential test of lifted code, part 2: the runner (docs/ee-lift.md, "Verification").
//
// Runs every program gen.cpp made, from many random states, twice: as lifted code (compiled into this executable
// at build time) and by a reference interpreter written here, which steps through the program's words one at a time:
// branches with their delay slots (taken or not, likely or not), calls as jumps that write ra, returns as jumps to
// ra, memory byte by byte where the access is unaligned. It shares nothing with the lifter but the decoder (verified
// on its own) and, for the MMI/FPU/COP2/multiply-divide helpers, part D's reference (ee_difftest/ref.cpp), which is
// itself written apart from the helpers. Everything is compared after each run: the 128-bit GPRs, hi/lo, SA, the FPU
// and COP2 state, COP0, the data area, the stack and VU0's memory.
//
// Usage: qilin_ee_progtest <progtest_image.bin> [states per program] [seed]
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ee.hpp"
#include "lifted/ee_lifted.hpp"
#include "ref.hpp"

using qilin::rt::ee::Bus;
using qilin::rt::ee::GuestFn;
using qilin::rt::ee::U128;
using qilin::rt::ee::Vf;
namespace dec = qilin::ee;

namespace {

uint64_t g_rng = 0x2545F4914F6CDD1Dull;
uint64_t rnd() {
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
uint32_t rn(uint32_t n) { return static_cast<uint32_t>(rnd() % n); }

constexpr uint32_t kData = 0x01000000, kDataSize = 0x1000;  // s7 = kData + 0x800
constexpr uint32_t kStackTop = 0x01100000, kStackSize = 0x4000;
constexpr uint32_t kMagicRa = 0x00ABCDE0;  // the caller main returns to (no code there)
constexpr uint32_t kRamBytes = qilin::rt::ee::kRamSize + 65536;
constexpr uint32_t kOverflow = 0x00100000u;  // the lifter's code for an overflow trap (eelift::kOverflowCode)

// Stop at a trap (break, a trap instruction that fires, an add that overflows): where and which.
struct Stop {
    uint32_t pc, code;
};

// ---- the machine both sides see --------------------------------------------------------------------------------
// The syscall and COP0 effects read and write registers, so the lifted code must have written its locals back
// before and must read them again after.
void syscall_effect(Cpu& c) {
    c.gpr[2].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>((c.gpr[4].w[0] * 3u + c.gpr[5].w[0]) ^ c.gpr[3].w[0])));
    c.gpr[7].d[0] = ~c.gpr[7].d[0];
    c.gpr[4].d[1] ^= 0x123456789ull;
    c.gpr[16].d[0] += c.gpr[8].d[0];
}
uint32_t mfc0_value(Cpu& c, unsigned reg) {
    if (reg == 32) return c.gpr[2].w[0] & 1u;  // CPCOND0 for bc0t/bc0f
    return c.cop0[reg] + c.gpr[4].w[0];
}
void mtc0_effect(Cpu& c, unsigned reg, uint32_t v) {
    c.cop0[reg] = v ^ c.gpr[5].w[0];
    c.gpr[9].d[0] ^= v;
}

uint8_t g_vu0_lifted[4096], g_vu0_ref[4096];
uint8_t* g_vu0 = g_vu0_lifted;
uint32_t g_prog = 0;  // the main running
[[noreturn]] void die(const char* what, uint32_t a) {
    std::fprintf(stderr, "progtest: %s 0x%08x (program with main 0x%08x)\n", what, a, g_prog);
    std::exit(2);
}
// An access the program can't make (outside the data area, the stack and VU0's memory): the lifted program went wrong.
struct BadAccess {
    uint32_t address;
};
void bus_read(Cpu&, uint32_t a, void* data, unsigned size) {
    if (a < qilin::rt::ee::cop2::kVu0Data || a + size > qilin::rt::ee::cop2::kVu0Data + 4096) throw BadAccess{a};
    std::memcpy(data, g_vu0 + (a - qilin::rt::ee::cop2::kVu0Data), size);
}
void bus_write(Cpu&, uint32_t a, const void* data, unsigned size) {
    if (a < qilin::rt::ee::cop2::kVu0Data || a + size > qilin::rt::ee::cop2::kVu0Data + 4096) throw BadAccess{a};
    std::memcpy(g_vu0 + (a - qilin::rt::ee::cop2::kVu0Data), data, size);
}
void bus_unlifted(Cpu&, uint32_t a) { die("call to an address with no lifted function:", a); }
void bus_syscall(Cpu& c, uint32_t) { syscall_effect(c); }
void bus_brk(Cpu&, uint32_t pc, uint32_t code) { throw Stop{pc, code}; }
uint32_t bus_mfc0(Cpu& c, unsigned reg) { return mfc0_value(c, reg); }
void bus_mtc0(Cpu& c, unsigned reg, uint32_t v) { mtc0_effect(c, reg, v); }
void bus_cop0(Cpu&, uint32_t, uint32_t pc) { die("unexpected COP0 operation at", pc); }
void bus_vu0(Cpu&, uint32_t s) { die("unexpected vcallms", s); }
GuestFn bus_find(uint32_t a) {
    size_t lo = 0, hi = kEeFunctionCount;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (kEeFunctions[mid].address < a) lo = mid + 1;
        else hi = mid;
    }
    return lo < kEeFunctionCount && kEeFunctions[lo].address == a ? kEeFunctions[lo].fn : nullptr;
}

// ---- the reference interpreter ----------------------------------------------------------------------------------

uint64_t sx32(uint32_t v) { return static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v))); }

struct Ref {
    Ref(Cpu& cpu, uint8_t* vu0) : c(cpu), env{vu0, 0} {}
    Cpu& c;
    ee_difftest::RefEnv env;
    bool stopped = false;
    Stop stop{};
    bool trace = false;
    unsigned nonlocal = 0, odd_returns = 0;  // jr through another register than ra; jr ra not to the caller
    std::vector<uint32_t> calls;             // the return addresses of the calls under way

    uint64_t r(unsigned n) const { return c.gpr[n].d[0]; }
    uint32_t w(unsigned n) const { return c.gpr[n].w[0]; }
    void set(unsigned n, uint64_t v) {
        if (n) c.gpr[n].d[0] = v;
    }
    uint8_t* at(uint32_t a, unsigned size) {
        const uint32_t p = a & 0x1FFFFFFFu;
        if ((a >> 28) != 0 || p + size > qilin::rt::ee::kRamSize) die("reference: access outside RDRAM at", a);
        return c.ram + p;
    }
    uint64_t load(uint32_t a, unsigned size) {
        uint64_t v = 0;
        const uint8_t* p = at(a, size);
        for (unsigned i = 0; i < size; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
        return v;
    }
    void store(uint32_t a, unsigned size, uint64_t v) {
        uint8_t* p = at(a, size);
        for (unsigned i = 0; i < size; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
    }
    void trap(uint32_t pc, uint32_t code) {
        stopped = true;
        stop = {pc, code};
    }
    bool cond(const dec::Insn& in) {
        using dec::Op;
        const int64_t s = static_cast<int64_t>(r(in.rs()));
        switch (in.op) {
        case Op::beq: case Op::beql: return r(in.rs()) == r(in.rt());
        case Op::bne: case Op::bnel: return r(in.rs()) != r(in.rt());
        case Op::blez: case Op::blezl: return s <= 0;
        case Op::bgtz: case Op::bgtzl: return s > 0;
        case Op::bltz: case Op::bltzl: case Op::bltzal: case Op::bltzall: return s < 0;
        case Op::bgez: case Op::bgezl: case Op::bgezal: case Op::bgezall: return s >= 0;
        case Op::bc1f: case Op::bc1fl: return (c.fcr31 & (1u << 23)) == 0;
        case Op::bc1t: case Op::bc1tl: return (c.fcr31 & (1u << 23)) != 0;
        case Op::bc0f: case Op::bc0fl: return mfc0_value(c, 32) == 0;
        case Op::bc0t: case Op::bc0tl: return mfc0_value(c, 32) != 0;
        default: die("reference: no condition for the branch at", 0);
        }
    }

    // One instruction that isn't a branch.
    void exec(const dec::Insn& in, uint32_t pc) {
        using dec::Op;
        const unsigned rs = in.rs(), rt = in.rt(), rd = in.rd(), sa = in.sa();
        const int32_t imm = in.simm();
        const uint32_t ea = w(rs) + static_cast<uint32_t>(imm);
        auto add32 = [&](int64_t v, unsigned d) {
            if (v != static_cast<int32_t>(v)) trap(pc, kOverflow);
            else set(d, static_cast<uint64_t>(v));
        };
        auto i32 = [&](unsigned n) { return static_cast<int64_t>(static_cast<int32_t>(w(n))); };
        switch (in.op) {
        case Op::sll: set(rd, sx32(w(rt) << sa)); break;
        case Op::srl: set(rd, sx32(w(rt) >> sa)); break;
        case Op::sra: set(rd, sx32(static_cast<uint32_t>(static_cast<int32_t>(w(rt)) >> sa))); break;
        case Op::sllv: set(rd, sx32(w(rt) << (w(rs) & 31))); break;
        case Op::srlv: set(rd, sx32(w(rt) >> (w(rs) & 31))); break;
        case Op::srav: set(rd, sx32(static_cast<uint32_t>(static_cast<int32_t>(w(rt)) >> (w(rs) & 31)))); break;
        case Op::dsll: set(rd, r(rt) << sa); break;
        case Op::dsrl: set(rd, r(rt) >> sa); break;
        case Op::dsra: set(rd, static_cast<uint64_t>(static_cast<int64_t>(r(rt)) >> sa)); break;
        case Op::dsll32: set(rd, r(rt) << (sa + 32)); break;
        case Op::dsrl32: set(rd, r(rt) >> (sa + 32)); break;
        case Op::dsra32: set(rd, static_cast<uint64_t>(static_cast<int64_t>(r(rt)) >> (sa + 32))); break;
        case Op::dsllv: set(rd, r(rt) << (r(rs) & 63)); break;
        case Op::dsrlv: set(rd, r(rt) >> (r(rs) & 63)); break;
        case Op::dsrav: set(rd, static_cast<uint64_t>(static_cast<int64_t>(r(rt)) >> (r(rs) & 63))); break;
        case Op::movz: if (r(rt) == 0) set(rd, r(rs)); break;
        case Op::movn: if (r(rt) != 0) set(rd, r(rs)); break;
        case Op::add: add32(i32(rs) + i32(rt), rd); break;
        case Op::sub: add32(i32(rs) - i32(rt), rd); break;
        case Op::addi: add32(i32(rs) + imm, rt); break;
        case Op::addu: set(rd, sx32(w(rs) + w(rt))); break;
        case Op::subu: set(rd, sx32(w(rs) - w(rt))); break;
        case Op::addiu: set(rt, sx32(w(rs) + static_cast<uint32_t>(imm))); break;
        case Op::dadd: case Op::dsub: case Op::daddi: {
            const int64_t a = static_cast<int64_t>(r(rs));
            const int64_t b = in.op == Op::daddi ? imm : static_cast<int64_t>(r(rt));
            const bool sub = in.op == Op::dsub;
            const uint64_t ua = static_cast<uint64_t>(a), ub = static_cast<uint64_t>(b);
            const uint64_t res = sub ? ua - ub : ua + ub;
            // overflow: the operands' signs agree (add) or differ (sub) and the result's sign differs from the first's
            const bool ovf = sub ? (((ua ^ ub) & (ua ^ res)) >> 63) != 0 : ((~(ua ^ ub) & (ua ^ res)) >> 63) != 0;
            if (ovf) trap(pc, kOverflow);
            else set(in.op == Op::daddi ? rt : rd, res);
            break;
        }
        case Op::daddu: set(rd, r(rs) + r(rt)); break;
        case Op::dsubu: set(rd, r(rs) - r(rt)); break;
        case Op::daddiu: set(rt, r(rs) + static_cast<uint64_t>(static_cast<int64_t>(imm))); break;
        case Op::and_: set(rd, r(rs) & r(rt)); break;
        case Op::or_: set(rd, r(rs) | r(rt)); break;
        case Op::xor_: set(rd, r(rs) ^ r(rt)); break;
        case Op::nor: set(rd, ~(r(rs) | r(rt))); break;
        case Op::slt: set(rd, static_cast<int64_t>(r(rs)) < static_cast<int64_t>(r(rt))); break;
        case Op::sltu: set(rd, r(rs) < r(rt)); break;
        case Op::slti: set(rt, static_cast<int64_t>(r(rs)) < imm); break;
        case Op::sltiu: set(rt, r(rs) < static_cast<uint64_t>(static_cast<int64_t>(imm))); break;
        case Op::andi: set(rt, r(rs) & in.uimm()); break;
        case Op::ori: set(rt, r(rs) | in.uimm()); break;
        case Op::xori: set(rt, r(rs) ^ in.uimm()); break;
        case Op::lui: set(rt, sx32(in.uimm() << 16)); break;
        case Op::tge: case Op::tgeu: case Op::tlt: case Op::tltu: case Op::teq: case Op::tne: {
            const uint64_t a = r(rs), b = r(rt);
            const int64_t sa_ = static_cast<int64_t>(a), sb = static_cast<int64_t>(b);
            bool f = false;
            switch (in.op) {
            case Op::tge: f = sa_ >= sb; break;
            case Op::tgeu: f = a >= b; break;
            case Op::tlt: f = sa_ < sb; break;
            case Op::tltu: f = a < b; break;
            case Op::teq: f = a == b; break;
            default: f = a != b; break;
            }
            if (f) trap(pc, (in.word >> 6) & 0x3FF);
            break;
        }
        case Op::tgei: case Op::tgeiu: case Op::tlti: case Op::tltiu: case Op::teqi: case Op::tnei: {
            const uint64_t a = r(rs), b = static_cast<uint64_t>(static_cast<int64_t>(imm));
            bool f = false;
            switch (in.op) {
            case Op::tgei: f = static_cast<int64_t>(a) >= imm; break;
            case Op::tgeiu: f = a >= b; break;
            case Op::tlti: f = static_cast<int64_t>(a) < imm; break;
            case Op::tltiu: f = a < b; break;
            case Op::teqi: f = a == b; break;
            default: f = a != b; break;
            }
            if (f) trap(pc, 0);
            break;
        }
        // loads and stores
        case Op::lb: set(rt, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(load(ea, 1))))); break;
        case Op::lbu: set(rt, load(ea, 1)); break;
        case Op::lh: set(rt, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(load(ea, 2))))); break;
        case Op::lhu: set(rt, load(ea, 2)); break;
        case Op::lw: set(rt, sx32(static_cast<uint32_t>(load(ea, 4)))); break;
        case Op::lwu: set(rt, load(ea, 4)); break;
        case Op::ld: set(rt, load(ea, 8)); break;
        case Op::lq:
            if (rt) {
                c.gpr[rt].d[0] = load(ea & ~15u, 8);
                c.gpr[rt].d[1] = load((ea & ~15u) + 8, 8);
            }
            break;
        case Op::sb: store(ea, 1, r(rt)); break;
        case Op::sh: store(ea, 2, r(rt)); break;
        case Op::sw: store(ea, 4, r(rt)); break;
        case Op::sd: store(ea, 8, r(rt)); break;
        case Op::sq:
            store(ea & ~15u, 8, c.gpr[rt].d[0]);
            store((ea & ~15u) + 8, 8, c.gpr[rt].d[1]);
            break;
        // The unaligned forms, byte by byte (little-endian: lwl/ldl fill the register's high bytes with the bytes from
        // the aligned unit's start up to the address; lwr/ldr fill its low bytes from the address to the unit's end).
        case Op::lwl: case Op::lwr: case Op::ldl: case Op::ldr: {
            const unsigned n = in.op == Op::lwl || in.op == Op::lwr ? 4 : 8, k = ea & (n - 1);
            const uint32_t base = ea & ~(n - 1);
            uint64_t v = r(rt);
            auto put_byte = [&](unsigned i, uint8_t b) { v = (v & ~(0xFFull << (8 * i))) | (static_cast<uint64_t>(b) << (8 * i)); };
            if (in.op == Op::lwl || in.op == Op::ldl)
                for (unsigned i = 0; i <= k; ++i) put_byte(n - 1 - k + i, *at(base + i, 1));
            else
                for (unsigned i = 0; i < n - k; ++i) put_byte(i, *at(ea + i, 1));
            if (in.op == Op::lwl || (in.op == Op::lwr && k == 0)) v = sx32(static_cast<uint32_t>(v));
            set(rt, v);
            break;
        }
        case Op::swl: case Op::swr: case Op::sdl: case Op::sdr: {
            const unsigned n = in.op == Op::swl || in.op == Op::swr ? 4 : 8, k = ea & (n - 1);
            const uint32_t base = ea & ~(n - 1);
            const uint64_t v = r(rt);
            if (in.op == Op::swl || in.op == Op::sdl)
                for (unsigned i = 0; i <= k; ++i) *at(base + i, 1) = static_cast<uint8_t>(v >> (8 * (n - 1 - k + i)));
            else
                for (unsigned i = 0; i < n - k; ++i) *at(ea + i, 1) = static_cast<uint8_t>(v >> (8 * i));
            break;
        }
        case Op::lwc1: c.fpr[rt] = static_cast<uint32_t>(load(ea, 4)); break;
        case Op::swc1: store(ea, 4, c.fpr[rt]); break;
        case Op::lqc2:
            if (rt)
                for (unsigned i = 0; i < 4; ++i) c.vf[rt].u[i] = static_cast<uint32_t>(load((ea & ~15u) + 4 * i, 4));
            break;
        case Op::sqc2:
            for (unsigned i = 0; i < 4; ++i) store((ea & ~15u) + 4 * i, 4, c.vf[rt].u[i]);
            break;
        case Op::mfc1: set(rt, sx32(c.fpr[rd])); break;
        case Op::mtc1: c.fpr[rd] = w(rt); break;
        case Op::mfc0: set(rt, sx32(mfc0_value(c, rd))); break;
        case Op::mtc0: mtc0_effect(c, rd, w(rt)); break;
        case Op::syscall: syscall_effect(c); break;
        case Op::break_: trap(pc, (in.word >> 6) & 0xFFFFF); break;
        default: helper(in, pc); break;
        }
        c.gpr[0] = U128{};
    }

    // MMI, multiply/divide, FPU, COP2: part D's reference, by name, with the operands by role (as its run.cpp).
    void helper(const dec::Insn& in, uint32_t pc) {
        using dec::Form;
        std::string name(dec::mnemonic(in.op));
        for (char& ch : name)
            if (ch == '.') ch = '_';
        if (name.size() > 2 && name.ends_with("_i") && (name.starts_with("qmfc2") || name.starts_with("qmtc2")))
            name.resize(name.size() - 2);
        ee_difftest::Args a{};
        const unsigned rs = in.rs(), rt = in.rt(), rd = in.rd(), sa = in.sa();
        a.dest = (in.word >> 21) & 15;
        a.bc = in.word & 3;
        a.fsf = (in.word >> 21) & 3;
        a.ftf = (in.word >> 23) & 3;
        switch (dec::form(in.op)) {
        case Form::d_s_t: case Form::d_t_s: case Form::mult: a.d = rd, a.s = rs, a.t = rt; break;
        case Form::z_s_t: case Form::s_t: a.s = rs, a.t = rt; break;
        case Form::d_t_sa: a.d = rd, a.t = rt, a.sa = sa; break;
        case Form::d_t: a.d = rd, a.t = rt; break;
        case Form::d_s: a.d = rd, a.s = rs; break;
        case Form::d: a.d = rd; break;
        case Form::s: a.s = rs; break;
        case Form::s_simm: a.s = rs, a.imm = static_cast<int32_t>(in.uimm()); break;
        case Form::f_d_s_t: a.d = sa, a.s = rd, a.t = rt; break;
        case Form::f_d_s: a.d = sa, a.s = rd; break;
        case Form::f_d_t: a.d = sa, a.t = rt; break;
        case Form::f_s_t: a.s = rd, a.t = rt; break;
        case Form::c2_t_vf:
            if (name == "qmfc2") a.d = rt, a.s = rd;
            else a.s = rt, a.d = rd;
            break;
        case Form::v_d_s_t: a.d = sa, a.s = rd, a.t = rt; break;
        case Form::v_d_s_bc: a.d = sa, a.s = rd, a.t = rt, name = name.substr(0, name.size() - 1) + "bc"; break;
        case Form::v_d_s_q: case Form::v_d_s_i: a.d = sa, a.s = rd; break;
        case Form::v_a_s_t: a.s = rd, a.t = rt; break;
        case Form::v_a_s_bc: a.s = rd, a.t = rt, name = name.substr(0, name.size() - 1) + "bc"; break;
        case Form::v_a_s_q: case Form::v_a_s_i: a.s = rd; break;
        case Form::v_t_s: a.d = rt, a.s = rd; break;
        case Form::v_clip: a.s = rd, a.t = rt; break;
        case Form::v_div: a.s = rd, a.t = rt; break;
        case Form::v_sqrt: a.t = rt; break;
        case Form::v_i_d_s_t: a.d = sa, a.s = rd, a.t = rt; break;
        case Form::v_iaddi: a.d = rt, a.s = rd, a.imm = static_cast<int32_t>(sa ^ 16) - 16; break;
        case Form::v_mfir: a.d = rt, a.s = rd; break;
        case Form::v_mtir: a.d = rt, a.s = rd; break;
        case Form::v_lqi: case Form::v_lqd: a.d = rt, a.s = rd; break;
        case Form::v_sqi: case Form::v_sqd: a.s = rd, a.t = rt; break;
        case Form::v_ilwr: a.d = rt, a.t = rt, a.s = rd; break;
        case Form::v_rinit: a.s = rd; break;
        case Form::v_rnext: a.d = rt; break;
        case Form::none: break;
        default: die("reference: no operand layout for the word at", pc);
        }
        if (!ee_difftest::ref_exec(name, c, a, env)) {
            std::fprintf(stderr, "progtest: reference has no %s\n", name.c_str());
            std::exit(2);
        }
    }

    // Runs from `entry` until a return to kMagicRa, a trap, or too many steps (false).
    bool run(uint32_t entry) {
        uint32_t pc = entry;
        for (long steps = 0; steps < 4000000; ++steps) {
            if (pc == kMagicRa) return true;
            const dec::Insn in = dec::decode(static_cast<uint32_t>(load(pc, 4)));
            if (!in.valid()) die("reference: invalid word at", pc);
            if (!dec::has_delay_slot(in.op)) {
                exec(in, pc);
                if (stopped) return true;
                pc += 4;
                continue;
            }
            using dec::Op;
            const uint32_t slot = pc + 4;
            bool taken = true;
            uint32_t target = 0;
            switch (in.op) {
            case Op::j: case Op::jal: target = in.jump_target(pc); break;
            case Op::jr: case Op::jalr: target = w(in.rs()); break;
            default:
                taken = cond(in);
                target = in.branch_target(pc);
                break;
            }
            if (in.op == Op::jal || in.op == Op::bltzal || in.op == Op::bgezal || in.op == Op::bltzall || in.op == Op::bgezall)
                set(31, pc + 8);
            if (in.op == Op::jalr) set(in.rd(), pc + 8);
            if (in.op == Op::jr && in.rs() != 31) ++nonlocal;
            if (in.op == Op::jr && in.rs() == 31 && target != kMagicRa && (calls.empty() || calls.back() != target)) ++odd_returns;
            if (in.op == Op::jr && in.rs() == 31 && !calls.empty() && calls.back() == target) calls.pop_back();
            if (dec::is_link(in.op) && taken) calls.push_back(pc + 8);
            if (dec::is_likely(in.op) && !taken) {
                pc += 8;
                continue;
            }
            const dec::Insn ds = dec::decode(static_cast<uint32_t>(load(slot, 4)));
            if (!ds.valid() || dec::has_delay_slot(ds.op)) die("reference: bad delay slot at", slot);
            exec(ds, slot);
            if (stopped) return true;
            if (trace && taken) std::fprintf(stderr, "  ref: 0x%08x -> 0x%08x (sp %08x)\n", pc, target, w(29));
            pc = taken ? target : pc + 8;
        }
        return false;
    }
};

// ---- states ----------------------------------------------------------------------------------------------------

uint32_t rand_float() {
    static const uint32_t specials[] = {0x00000000, 0x80000000, 0x7FFFFFFF, 0xFF7FFFFF, 0x3F800000, 0xBF800000,
                                        0x00400000, 0x7F800000, 0x40000000, 0x4B000000, 0x00800000, 0xCF000000};
    switch (rn(4)) {
    case 0: return specials[rn(sizeof specials / sizeof specials[0])];
    case 1: return static_cast<uint32_t>(rnd());
    default: return static_cast<uint32_t>(rnd() & 0x80000000u) | ((110 + rn(40)) << 23) | static_cast<uint32_t>(rnd() & 0x7FFFFFu);
    }
}
uint64_t rand_reg() {
    switch (rn(6)) {
    case 0: return sx32(static_cast<uint32_t>(rnd()));        // a proper 32-bit value
    case 1: return rn(64) - 32;                              // small
    case 2: return sx32(0x80000000u - 2 + rn(4));             // near the 32-bit edge
    default: return rnd();                                   // any 64-bit value (32-bit ops must sign-extend)
    }
}

void rand_state(Cpu& c) {
    for (auto& g : c.gpr) g.d[0] = rand_reg(), g.d[1] = rnd();
    c.gpr[0] = U128{};
    c.gpr[23].d[0] = kData + 0x800;
    c.gpr[29].d[0] = kStackTop - 16 * rn(8);
    c.gpr[31].d[0] = kMagicRa;
    for (auto& w : c.hi.w) w = static_cast<uint32_t>(rnd());
    for (auto& w : c.lo.w) w = static_cast<uint32_t>(rnd());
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
    c.vr = 0x3F800000u | static_cast<uint32_t>(rnd() & 0x7FFFFFu);
    c.vstatus = static_cast<uint32_t>(rnd()) & 0xFFFu;
    c.vmac = static_cast<uint32_t>(rnd()) & 0xFFFFu;
    c.vclip = static_cast<uint32_t>(rnd()) & 0xFFFFFFu;
    for (auto& x : c.cop0) x = static_cast<uint32_t>(rnd());
    c.pc = 0;
    c.cycles = 0;
}

bool same(const Cpu& x, const Cpu& y, std::string& what) {
#define CMP(f)                                       \
    if (std::memcmp(&x.f, &y.f, sizeof(x.f)) != 0) { \
        what = #f;                                   \
        return false;                                \
    }
    CMP(gpr) CMP(hi) CMP(lo) CMP(sa) CMP(fpr) CMP(fcr31) CMP(facc) CMP(vf) CMP(vi) CMP(vacc) CMP(vq) CMP(vp) CMP(vi_reg)
    CMP(vr) CMP(vstatus) CMP(vmac) CMP(vclip) CMP(cop0)
#undef CMP
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: qilin_ee_progtest <progtest_image.bin> [states per program] [seed]\n");
        return 2;
    }
    const long states = argc > 2 ? std::strtol(argv[2], nullptr, 10) : 40;
    if (argc > 3) g_rng = std::strtoull(argv[3], nullptr, 0);
    std::vector<uint32_t> bin;
    {
        FILE* f = std::fopen(argv[1], "rb");
        if (!f) die("can't open the image", 0);
        uint32_t w;
        while (std::fread(&w, 4, 1, f) == 1) bin.push_back(w);
        std::fclose(f);
    }
    if (bin.size() < 4 || bin[0] != 0x50524F47u) die("not a progtest image", 0);
    const uint32_t base = bin[1], words = bin[2], count = bin[3];
    const uint32_t* mains = bin.data() + 4;
    const uint32_t* kinds = mains + count;
    const uint32_t* image = kinds + count;
    if (bin.size() != 4 + 2 * size_t{count} + words) die("truncated image", 0);
    if (kEeFunctionCount == 0) die("no lifted functions", 0);

    std::vector<uint8_t> ram_l(kRamBytes), ram_r(kRamBytes), scratch_l(qilin::rt::ee::kScratchSize), scratch_r(qilin::rt::ee::kScratchSize);
    std::memcpy(ram_l.data() + base, image, size_t{words} * 4);
    std::memcpy(ram_r.data() + base, image, size_t{words} * 4);
    Bus bus{};
    bus.read = bus_read;
    bus.write = bus_write;
    bus.unlifted = bus_unlifted;
    bus.syscall = bus_syscall;
    bus.brk = bus_brk;
    bus.mfc0 = bus_mfc0;
    bus.mtc0 = bus_mtc0;
    bus.cop0_op = bus_cop0;
    bus.vu0_callms = bus_vu0;
    bus.find = bus_find;

    static Cpu lifted, ref;
    uint64_t runs = 0, fails = 0, traps = 0, nonlocal_runs = 0, nonlocal_taken = 0, odd_returns = 0;
    std::printf("ee_progtest: %u programs, %ld states each, seed 0x%016" PRIx64 "\n", count, states, g_rng);
    for (uint32_t p = 0; p < count; ++p) {
        g_prog = mains[p];
        const GuestFn fn = bus_find(mains[p]);
        if (!fn) die("main not lifted:", mains[p]);
        unsigned pfails = 0;
        for (long n = 0; n < states; ++n) {
            rand_state(lifted);
            lifted.ram = ram_l.data();
            lifted.scratch = scratch_l.data();
            lifted.bus = &bus;
            ref = lifted;
            ref.ram = ram_r.data();
            ref.scratch = scratch_r.data();
            for (uint32_t i = 0; i < kDataSize; ++i) ram_l[kData + i] = ram_r[kData + i] = static_cast<uint8_t>(rnd());
            for (uint32_t i = 0; i < kStackSize; ++i)
                ram_l[kStackTop - kStackSize + i] = ram_r[kStackTop - kStackSize + i] = static_cast<uint8_t>(rnd());
            for (auto& b : g_vu0_lifted) b = static_cast<uint8_t>(rnd());
            std::memcpy(g_vu0_ref, g_vu0_lifted, sizeof g_vu0_ref);

            // the lifted program
            bool l_stopped = false;
            Stop l_stop{};
            g_vu0 = g_vu0_lifted;
            try {
                fn(lifted);
            } catch (const Stop& s) {
                l_stopped = true;
                l_stop = s;
            } catch (const BadAccess& b) {
                std::fprintf(stderr, "program %u (main 0x%08x) state %ld: the lifted program accessed 0x%08x; the reference's way:\n", p,
                             mains[p], n, b.address);
                Ref rf(ref, g_vu0_ref);
                rf.trace = true;
                g_vu0 = g_vu0_ref;
                rf.run(mains[p]);
                ++fails;
                ++runs;
                continue;
            } catch (const std::exception& x) {
                std::fprintf(stderr, "program %u (main 0x%08x) state %ld: %s\n", p, mains[p], n, x.what());
                ++fails;
                ++runs;
                continue;
            }
            // the reference
            Ref rf(ref, g_vu0_ref);
            g_vu0 = g_vu0_ref;
            if (!rf.run(mains[p])) die("the reference ran too long in the program at", mains[p]);
            ++runs;
            traps += rf.stopped;
            nonlocal_taken += rf.nonlocal;
            odd_returns += rf.odd_returns;
            nonlocal_runs += (kinds[p] & 1) != 0;
            std::string what;
            bool ok = l_stopped == rf.stopped && (!l_stopped || (l_stop.pc == rf.stop.pc && l_stop.code == rf.stop.code));
            if (!ok) what = "stop";
            if (ok) ok = same(lifted, ref, what);
            if (ok && std::memcmp(&ram_l[kData], &ram_r[kData], kDataSize) != 0) ok = false, what = "data";
            if (ok && std::memcmp(&ram_l[kStackTop - kStackSize], &ram_r[kStackTop - kStackSize], kStackSize) != 0) ok = false, what = "stack";
            if (ok && std::memcmp(g_vu0_lifted, g_vu0_ref, sizeof g_vu0_ref) != 0) ok = false, what = "vu0";
            if (!ok) {
                ++fails;
                if (++pfails <= 2) {
                    std::fprintf(stderr, "MISMATCH program %u (main 0x%08x, kind %u) state %ld: %s (lifted %s 0x%08x/%u, reference %s 0x%08x/%u)\n",
                                 p, mains[p], kinds[p], n, what.c_str(), l_stopped ? "trap" : "return", l_stop.pc, l_stop.code,
                                 rf.stopped ? "trap" : "return", rf.stop.pc, rf.stop.code);
                    for (unsigned i = 0; i < 16; ++i)
                        if (lifted.vi[i] != ref.vi[i]) std::fprintf(stderr, "  vi%u lifted %04x ref %04x\n", i, lifted.vi[i], ref.vi[i]);
                    for (unsigned i = 0; i < 32; ++i)
                        if (std::memcmp(&lifted.vf[i], &ref.vf[i], 16))
                            std::fprintf(stderr, "  vf%u lifted %08x %08x %08x %08x ref %08x %08x %08x %08x\n", i, lifted.vf[i].u[0], lifted.vf[i].u[1],
                                         lifted.vf[i].u[2], lifted.vf[i].u[3], ref.vf[i].u[0], ref.vf[i].u[1], ref.vf[i].u[2], ref.vf[i].u[3]);
                    for (unsigned i = 0; i < 32; ++i)
                        if (lifted.fpr[i] != ref.fpr[i]) std::fprintf(stderr, "  f%u lifted %08x ref %08x\n", i, lifted.fpr[i], ref.fpr[i]);
                    for (unsigned i = 0; i < 32; ++i)
                        if (std::memcmp(&lifted.gpr[i], &ref.gpr[i], 16))
                            std::fprintf(stderr, "  gpr%u lifted %016" PRIx64 "_%016" PRIx64 " ref %016" PRIx64 "_%016" PRIx64 "\n", i,
                                         lifted.gpr[i].d[1], lifted.gpr[i].d[0], ref.gpr[i].d[1], ref.gpr[i].d[0]);
                }
            }
        }
    }
    std::printf("ee_progtest: %" PRIu64 " runs (%" PRIu64 " ended by a trap, %" PRIu64 " of programs with a non-local jump; %" PRIu64
                " non-local jumps and %" PRIu64 " jr ra not to the caller taken), %" PRIu64 " mismatches\n",
                runs, traps, nonlocal_runs, nonlocal_taken, odd_returns, fails);
    return fails ? 1 : 0;
}
