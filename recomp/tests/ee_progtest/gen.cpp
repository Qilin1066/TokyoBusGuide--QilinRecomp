// The executed differential test of lifted code, part 1: the generator (docs/ee-lift.md, "Verification").
//
// Writes random R5900 programs into one image, takes them through the control-flow pass and the lifter exactly as a
// game's ELF is (`Cfg`, `lift_program`), and writes the lifted C++ (compiled into qilin_ee_progtest at build time)
// with the image's words (which run.cpp's reference interprets).
//
// A program is a few functions: main, mid, leaf (and in some programs a trampoline that leaves through `jr ra` to
// another function, and a context restore that jumps to a landing pad in main). Their bodies are random
// instructions of every kind the lifter handles: integer (with random 64-bit register values, so 32-bit sign
// extension shows), loads and stores of every width incl. lwl/lwr/ldl/ldr/swl/swr/sdl/sdr and lq/sq, MMI, multiply
// and divide, FPU, COP2 macro mode, syscalls and COP0 moves (the runner's machine reads and writes registers there),
// traps and the trapping adds; and control flow: forward branches of every kind (incl. likely, bc1t/f, bc0t/f) whose
// targets may be any later instruction, delay slots included; loops of one to three turns; calls (jal, jalr, the
// conditional bltzal/bgezal and their likely forms), a tail call. Delay slots hold random instructions too (which may
// change the branch's own operands).
//
// Usage: qilin_ee_progtest_gen <out dir> [programs] [seed]
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <print>
#include <set>
#include <string>
#include <vector>

#include "ee.hpp"
#include "ee_cfg.hpp"
#include "ee_lift.hpp"

using namespace qilin;

namespace {

uint64_t g_rng = 0x9E3779B97F4A7C15ull;
uint64_t rnd() {
    uint64_t z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
uint32_t rn(uint32_t n) { return static_cast<uint32_t>(rnd() % n); }
bool chance(uint32_t percent) { return rn(100) < percent; }

// Registers random instructions may write: at, v0-v1, a0-a3, t0-t9, s0-s5. Reserved: s6 (loop counter), s7 (the
// data area's base), s8 (frame pointer), sp, ra, gp, k0/k1.
constexpr unsigned kPool[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 24, 25};
constexpr unsigned kS6 = 22, kS7 = 23, kFp = 30, kSp = 29, kRa = 31;
unsigned dst() { return kPool[rn(sizeof kPool / sizeof kPool[0])]; }
unsigned src() {
    const uint32_t x = rn(16);
    if (x == 0) return 0;
    if (x == 1) return kS7;
    return dst();
}

uint32_t r_type(unsigned rs, unsigned rt, unsigned rd, unsigned sa, unsigned funct) {
    return (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct;
}
uint32_t i_type(unsigned op, unsigned rs, unsigned rt, uint32_t imm) { return (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF); }

// A random word from `make` that decodes, isn't control flow, and passes `ok`.
template <typename F, typename Ok>
uint32_t pick(F make, Ok ok) {
    for (int i = 0; i < 2000; ++i) {
        const uint32_t w = make();
        const ee::Insn in = ee::decode(w);
        if (in.valid() && !ee::has_delay_slot(in.op) && ok(in)) return w;
    }
    std::println(stderr, "progtest gen: no valid word found");
    std::exit(1);
}

bool writes_reserved(const ee::Insn& in) {
    // The GPR an instruction may write, by its fields (conservative: rd and rt both checked where either may be one).
    auto bad = [](unsigned r) { return r == kS6 || r == kS7 || r == kFp || r == kSp || r == kRa || r == 26 || r == 27 || r == 28; };
    switch (ee::form(in.op)) {
    case ee::Form::d_s_t: case ee::Form::d_t_s: case ee::Form::d_t_sa: case ee::Form::d_s: case ee::Form::d_t:
    case ee::Form::d: case ee::Form::mult:
        return bad(in.rd());
    case ee::Form::t_s_simm: case ee::Form::t_s_uimm: case ee::Form::t_uimm: case ee::Form::c1_t_s:
    case ee::Form::c2_t_vf: case ee::Form::c0_t_d:
        return bad(in.rt());
    default: return false;
    }
}

// Ops random words may not be: those that leave the program or need the machine (generated on purpose instead, where
// the test wants them), COP1/COP2 control registers, vcallms.
bool excluded(ee::Op op) {
    using ee::Form;
    switch (ee::form(op)) {
    case Form::code20: case Form::brk: case Form::sync: case Form::op_mem: case Form::c0_t_d: case Form::c0_t:
    case Form::c0_t_n: case Form::c1_t_c: case Form::c2_t_vi: case Form::v_callms: case Form::v_callmsr: case Form::trap:
        return true;
    case Form::none: return op != ee::Op::vnop && op != ee::Op::vwaitq;
    default: return false;
    }
}

struct Flags {
    bool traps = true;
};

// One random instruction that isn't control flow.
uint32_t simple(const Flags& fl) {
    const uint32_t kind = rn(1000);
    auto ok = [](const ee::Insn& in) { return !writes_reserved(in) && !excluded(in.op); };
    if (kind < 330) {  // SPECIAL integer ops (and mult/div/hi/lo/sa moves)
        static const unsigned functs[] = {0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x0A, 0x0B, 0x10, 0x11, 0x12, 0x13, 0x14,
                                          0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x21, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28,
                                          0x29, 0x2A, 0x2B, 0x2D, 0x2F, 0x38, 0x3A, 0x3B, 0x3C, 0x3E, 0x3F};
        return pick([&] {
            const unsigned f = functs[rn(sizeof functs / sizeof functs[0])];
            const bool shift = f == 0x00 || f == 0x02 || f == 0x03 || f >= 0x38;
            const bool hilo = f >= 0x10 && f <= 0x13;
            const bool sa_mov = f == 0x28 || f == 0x29;
            unsigned rs = src(), rt = src(), rd = dst();
            if (shift) rs = 0;
            if (f == 0x1A || f == 0x1B) rd = 0;
            if (hilo || sa_mov) {
                if (f == 0x10 || f == 0x12 || f == 0x28) rs = rt = 0;
                else rt = rd = 0;
            }
            if ((f == 0x18 || f == 0x19) && chance(40)) rd = 0;
            return r_type(rs, rt, rd, shift ? rn(32) : 0, f);
        }, ok);
    }
    if (kind < 480) {  // I-type
        static const unsigned ops[] = {0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x19};
        return pick([&] {
            const unsigned op = ops[rn(sizeof ops / sizeof ops[0])];
            uint32_t imm = static_cast<uint32_t>(rnd());
            if (chance(50)) imm = rn(64) - 32;
            return i_type(op, op == 0x0F ? 0 : src(), dst(), imm);
        }, ok);
    }
    if (kind < 660) {  // loads and stores off s7 (the data area: s7-0x800 .. s7+0x3F0)
        static const unsigned ops[] = {0x20, 0x24, 0x21, 0x25, 0x23, 0x27, 0x37, 0x1E, 0x28, 0x29, 0x2B, 0x3F, 0x1F,
                                       0x22, 0x26, 0x1A, 0x1B, 0x2A, 0x2E, 0x2C, 0x2D, 0x31, 0x39, 0x36, 0x3E};
        const unsigned op = ops[rn(sizeof ops / sizeof ops[0])];
        unsigned size = 1;
        switch (op) {
        case 0x21: case 0x25: case 0x29: size = 2; break;
        case 0x23: case 0x27: case 0x2B: case 0x31: case 0x39: size = 4; break;
        case 0x37: case 0x3F: size = 8; break;
        case 0x1E: case 0x1F: case 0x36: case 0x3E: size = 16; break;
        default: size = 1; break;  // the unaligned forms take any address
        }
        int32_t off = static_cast<int32_t>(rn(0xBF0)) - 0x800;
        off &= ~static_cast<int32_t>(size - 1);
        const bool load = (op < 0x28 && op != 0x1F) || op == 0x37;
        const bool cop = op == 0x31 || op == 0x39 || op == 0x36 || op == 0x3E;
        const unsigned rt = cop ? rn(32) : load ? dst() : src();
        return pick([&] { return i_type(op, kS7, rt, static_cast<uint32_t>(off)); }, ok);
    }
    if (kind < 760) {  // MMI
        return pick([&] {
            return (0x1Cu << 26) | r_type(src(), src(), chance(10) ? 0 : dst(), rn(32), rn(64));
        }, ok);
    }
    if (kind < 860) {  // FPU: S and W formats, mfc1/mtc1
        return pick([&] {
            const uint32_t x = rn(10);
            if (x == 0) return (0x11u << 26) | r_type(0, dst(), rn(32), 0, 0);  // mfc1
            if (x == 1) return (0x11u << 26) | r_type(4, src(), rn(32), 0, 0);  // mtc1
            return (0x11u << 26) | r_type(x < 9 ? 16 : 20, rn(32), rn(32), rn(32), rn(64));
        }, ok);
    }
    if (kind < 960) {  // COP2 macro mode, qmfc2/qmtc2
        return pick([&] {
            const uint32_t x = rn(10);
            if (x == 0) return (0x12u << 26) | r_type(1, dst(), rn(32), 0, rn(2));  // qmfc2(.i)
            if (x == 1) return (0x12u << 26) | r_type(5, src(), rn(32), 0, rn(2));  // qmtc2(.i)
            return (0x12u << 26) | (1u << 25) | static_cast<uint32_t>(rnd() & 0x1FFFFFF);
        }, [&](const ee::Insn& in) {
            // Integer-register fields name vi0-vi15 only (the helpers and the reference agree on those; what the
            // fields' high bit does is part D's to define, and no game sets it).
            using ee::Form;
            switch (ee::form(in.op)) {
            case Form::v_i_d_s_t: case Form::v_iaddi: case Form::v_mfir: case Form::v_mtir: case Form::v_lqi:
            case Form::v_lqd: case Form::v_sqi: case Form::v_sqd: case Form::v_ilwr:
                if (in.rt() >= 16 || in.rd() >= 16 || (ee::form(in.op) == Form::v_i_d_s_t && in.sa() >= 16)) return false;
                break;
            default: break;
            }
            return ok(in);
        });
    }
    if (kind < 975) return 0x0000000C;  // syscall: the runner's machine changes registers
    if (kind < 985) {                   // mfc0 / mtc0 (the machine reads registers there too)
        // (COP0 registers 0-23: 24 and 25 are the debug and performance-counter groups, other instructions)
        if (chance(50)) return (0x10u << 26) | r_type(0, dst(), rn(24), 0, 0);
        return (0x10u << 26) | r_type(4, src(), rn(24), 0, 0);
    }
    if (!fl.traps) return r_type(src(), src(), dst(), 0, 0x21);
    if (kind < 993) {  // the trapping adds
        static const unsigned functs[] = {0x20, 0x22, 0x2C, 0x2E};
        if (chance(30)) return i_type(chance(50) ? 0x08 : 0x18, src(), dst(), chance(80) ? rn(64) - 32 : static_cast<uint32_t>(rnd()));
        return r_type(src(), src(), dst(), 0, functs[rn(4)]);
    }
    // traps: tge tgeu tlt tltu teq tne (code in bits 6-15), and their immediate forms
    static const unsigned tf[] = {0x30, 0x31, 0x32, 0x33, 0x34, 0x36};
    static const unsigned ti[] = {8, 9, 10, 11, 12, 14};
    if (chance(50)) return (src() << 21) | (src() << 16) | (rn(1024) << 6) | tf[rn(6)];
    return i_type(0x01, src(), ti[rn(6)], static_cast<uint32_t>(rnd()));
}

// An instruction for a delay slot: anything simple that leaves ra and the reserved registers alone.
uint32_t slot_insn(const Flags& fl) { return simple(fl); }

// ---- assembling -------------------------------------------------------------------------------------------------

struct Asm {
    uint32_t base = 0;
    std::vector<uint32_t> w;
    std::vector<int64_t> labels;  // address, -1 unbound
    struct Fix {
        size_t at;
        int label;
        char kind;  // 'b' branch, 'j' jump, 'h' %hi, 'l' %lo
    };
    std::vector<Fix> fixes;

    uint32_t here() const { return base + 4 * static_cast<uint32_t>(w.size()); }
    int label() {
        labels.push_back(-1);
        return static_cast<int>(labels.size() - 1);
    }
    void bind(int l) { labels[l] = here(); }
    void emit(uint32_t x) { w.push_back(x); }
    void fix(uint32_t x, int l, char kind) {
        fixes.push_back({w.size(), l, kind});
        w.push_back(x);
    }
    void resolve() {
        for (const Fix& f : fixes) {
            const int64_t t = labels[f.label];
            if (t < 0) {
                std::println(stderr, "progtest gen: unbound label");
                std::exit(1);
            }
            const uint32_t at = base + 4 * static_cast<uint32_t>(f.at), a = static_cast<uint32_t>(t);
            uint32_t& x = w[f.at];
            switch (f.kind) {
            case 'b': x |= ((a - at - 4) >> 2) & 0xFFFF; break;
            case 'j': x |= (a >> 2) & 0x03FFFFFF; break;
            case 'h': x |= ((a + 0x8000) >> 16) & 0xFFFF; break;
            default: x |= a & 0xFFFF; break;
            }
        }
    }
};

// What a body may call.
struct Callees {
    int mid = -1, leaf = -1, tramp = -1, restore = -1, pad = -1;
};

// A random body of `n` items at the current position. Items: a simple instruction, a forward branch (target: a later
// item's start or, sometimes, the delay slot of a later branch), a loop (s6 counts down from 1..3; no branch enters it
// from outside), a call.
void body(Asm& as, int n, const Callees& cal, const Flags& fl) {
    struct Item {
        char kind;        // 's' simple, 'b' branch, 'L' loop start (li s6), 'E' loop end (decrement + bnez), 'c' call
        int loop = 0;     // loop id of the item (0: none)
        int target = -1;  // 'b': target item; 'c': which callee
        bool to_slot = false;
        int label = -1, slot_label = -1;
    };
    std::vector<Item> items;
    int loop_id = 0, open = 0, open_len = 0;
    for (int i = 0; i < n; ++i) {
        const uint32_t x = rn(100);
        if (open && (open_len > 4 + static_cast<int>(rn(10)) || i == n - 1)) {
            items.push_back({'E', open});
            open = 0;
            continue;
        }
        if (open) ++open_len;
        if (!open && x < 6 && i < n - 3) {
            items.push_back({'L', 0});
            open = ++loop_id;
            open_len = 0;
            continue;
        }
        if (x < 26) items.push_back({'b', open});
        else if (x < 32 && (cal.mid >= 0 || cal.leaf >= 0)) items.push_back({'c', open});
        else items.push_back({'s', open});
    }
    if (open) items.push_back({'E', open});
    items.push_back({'s', 0});  // something after every branch to land on
    for (auto& it : items) {
        it.label = as.label();
        it.slot_label = as.label();
    }
    // Forward targets: later items in the same loop or in none (a branch out of a loop is fine, into one is not).
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].kind != 'b') continue;
        std::vector<size_t> ok;
        for (size_t k = i + 1; k < items.size(); ++k)
            if (items[k].loop == 0 || items[k].loop == items[i].loop) ok.push_back(k);
        items[i].target = static_cast<int>(ok[rn(static_cast<uint32_t>(ok.size()))]);
        const char tk = items[static_cast<size_t>(items[i].target)].kind;
        items[i].to_slot = (tk == 'b' || tk == 'c' || tk == 'E') && chance(35);
    }
    std::vector<int> loop_head(static_cast<size_t>(loop_id) + 1, -1);
    for (size_t i = 0; i < items.size(); ++i) {
        Item& it = items[i];
        as.bind(it.label);
        switch (it.kind) {
        case 's': as.emit(simple(fl)); break;
        case 'L': {
            as.emit(i_type(0x19, 0, kS6, 1 + rn(3)));  // daddiu s6, zero, 1..3
            const int head = as.label();
            as.bind(head);
            loop_head[static_cast<size_t>(items[i + 1].loop)] = head;
            break;
        }
        case 'E': {
            as.emit(i_type(0x19, kS6, kS6, 0xFFFF));  // daddiu s6, s6, -1
            const uint32_t likely = chance(25) ? 0x14u : 0x05u;  // bnel / bne
            as.fix(i_type(likely, kS6, 0, 0), loop_head[static_cast<size_t>(it.loop)], 'b');
            as.bind(it.slot_label);
            as.emit(slot_insn(fl));
            break;
        }
        case 'b': {
            const Item& t = items[static_cast<size_t>(it.target)];
            const int to = it.to_slot ? t.slot_label : t.label;
            const uint32_t k = rn(16);
            uint32_t x = 0;
            const unsigned s1 = dst();  // conditions on a register that varies
            if (k == 12 || k == 13) {
                // An unconditional b or j: its fall-through is reached by a conditional branch around it (code after
                // an unconditional branch that nothing reaches would be dead, which the pass reports as unknown).
                const int around = as.label();
                as.fix(i_type(0x05, dst(), dst(), 0), around, 'b');  // bne x, y, around
                as.emit(slot_insn(fl));
                as.fix(k == 12 ? i_type(0x04, 0, 0, 0) : 0x02u << 26, to, k == 12 ? 'b' : 'j');
                as.bind(it.slot_label);
                as.emit(slot_insn(fl));
                as.bind(around);
                break;
            }
            if (k < 2) {  // beq with two different registers (beq x, x is unconditional)
                const unsigned p = dst();
                unsigned q = src();
                if (q == p) q = 0;
                x = i_type(0x04, p, q, 0);
            } else if (k < 4) x = i_type(0x05, src(), src(), 0);  // bne
            else if (k == 4) x = i_type(0x06, s1, 0, 0);           // blez
            else if (k == 5) x = i_type(0x07, src(), 0, 0);        // bgtz
            else if (k == 6) x = i_type(0x01, src(), 0, 0);        // bltz
            else if (k == 7) x = i_type(0x01, s1, 1, 0);           // bgez (not of zero: that is unconditional)
            else if (k == 8) {                                       // beql bnel blezl bgtzl
                const unsigned op = 0x14 + rn(4), p = dst();
                unsigned q = op < 0x16 ? src() : 0;
                if (op == 0x14 && q == p) q = 0;
                x = i_type(op, p, q, 0);
            } else if (k == 9) x = i_type(0x01, dst(), 2 + rn(2), 0);         // bltzl bgezl
            else if (k == 10) x = (0x11u << 26) | (8u << 21) | (rn(4) << 16);  // bc1f bc1t bc1fl bc1tl
            else if (k == 11) x = (0x10u << 26) | (8u << 21) | (rn(4) << 16);  // bc0f bc0t bc0fl bc0tl
            else x = i_type(0x05, src(), dst(), 0);                            // bne
            as.fix(x, to, 'b');
            as.bind(it.slot_label);
            as.emit(slot_insn(fl));
            break;
        }
        case 'c': {
            // a callee: mid or leaf (or the trampoline, or the context restore through mid's buffer)
            int callee = cal.leaf;
            if (cal.mid >= 0 && chance(50)) callee = cal.mid;
            if (cal.tramp >= 0 && chance(15)) callee = cal.tramp;
            if (callee < 0) callee = cal.mid;
            const uint32_t k = rn(10);
            if (k < 5 || callee == cal.tramp) {
                as.fix(0x03u << 26, callee, 'j');  // jal
            } else if (k < 7) {
                as.fix(i_type(0x0F, 0, 25, 0), callee, 'h');   // lui t9, %hi
                as.fix(i_type(0x09, 25, 25, 0), callee, 'l');  // addiu t9, t9, %lo
                as.emit(r_type(25, 0, kRa, 0, 0x09));          // jalr t9
            } else {
                static const unsigned rt[] = {0x10, 0x11, 0x12, 0x13};  // bltzal bgezal bltzall bgezall
                as.fix(i_type(0x01, src(), rt[rn(4)], 0), callee, 'b');
            }
            as.bind(it.slot_label);
            as.emit(slot_insn(fl));
            break;
        }
        }
    }
    (void)cal.restore;
}

// Prologue: frame of 64 bytes, ra/s6/s8 saved. Epilogue: restored, jr ra.
void prologue(Asm& as, bool frame_pointer) {
    as.emit(i_type(0x09, kSp, kSp, static_cast<uint32_t>(-64)));
    as.emit(i_type(0x3F, kSp, kRa, 0));   // sd ra, 0(sp)
    as.emit(i_type(0x3F, kSp, kS6, 8));   // sd s6, 8(sp)
    as.emit(i_type(0x3F, kSp, kFp, 16));  // sd s8, 16(sp)
    if (frame_pointer) as.emit(r_type(kSp, 0, kFp, 0, 0x2D));  // daddu s8, sp, zero
}
void epilogue(Asm& as, bool frame_pointer) {
    if (frame_pointer) as.emit(r_type(kFp, 0, kSp, 0, 0x2D));  // daddu sp, s8, zero
    as.emit(i_type(0x37, kSp, kRa, 0));
    as.emit(i_type(0x37, kSp, kS6, 8));
    as.emit(i_type(0x37, kSp, kFp, 16));
    as.emit(r_type(kRa, 0, 0, 0, 0x08));  // jr ra
    as.emit(i_type(0x09, kSp, kSp, 64));
}
void pad_words(Asm& as) {
    as.emit(0);
    as.emit(0);
    while (as.here() & 15) as.emit(0);
}

constexpr uint32_t kBase = 0x00100000, kProgSpan = 0x1000;

struct Program {
    uint32_t main = 0;
    unsigned kind = 0;  // bit 0: non-local jump, bit 1: trampoline
};

Program make_program(Asm& as, unsigned index) {
    Program p;
    const bool nonlocal = index % 5 == 1, tramp = index % 4 == 2;
    p.kind = (nonlocal ? 1u : 0u) | (tramp ? 2u : 0u);
    Flags fl;
    Callees cal;
    const int l_main = as.label(), l_mid = as.label(), l_leaf = as.label(), l_tramp = as.label(), l_restore = as.label(),
              l_pad = as.label(), l_exit = as.label();
    // main
    as.bind(l_main);
    p.main = as.here();
    prologue(as, nonlocal);
    if (nonlocal) {
        as.emit(i_type(0x2B, kS7, kSp, 0x400));  // sw sp, 0x400(s7)   (the buffer the restore reads)
        as.emit(i_type(0x3F, kS7, kFp, 0x410));  // sd s8, 0x410(s7)
    }
    cal.mid = l_mid;
    cal.leaf = l_leaf;
    cal.tramp = tramp ? l_tramp : -1;
    body(as, 20 + static_cast<int>(rn(60)), cal, fl);
    if (nonlocal) {
        // The way out of the normal path, then the landing pad (nothing branches to it: the restore jumps there).
        as.fix(i_type(0x04, 0, 0, 0), l_exit, 'b');
        as.emit(r_type(kFp, 0, kSp, 0, 0x2D));  // daddu sp, s8, zero (in the delay slot, as GCC puts it)
        as.bind(l_pad);
        Callees none;
        none.leaf = l_leaf;
        body(as, 4 + static_cast<int>(rn(12)), none, fl);
        as.bind(l_exit);
    }
    epilogue(as, nonlocal);
    pad_words(as);
    // mid
    as.bind(l_mid);
    prologue(as, false);
    Callees mc;
    mc.leaf = l_leaf;
    mc.tramp = tramp ? l_tramp : -1;
    body(as, 10 + static_cast<int>(rn(40)), mc, fl);
    if (nonlocal) {
        // Half the time (by a random register's bit): the context restore, which never comes back here.
        const int skip = as.label();
        as.emit(i_type(0x0C, src(), 8, 1));               // andi t0, x, 1
        as.fix(i_type(0x04, 8, 0, 0), skip, 'b');         // beqz t0, skip
        as.emit(0);
        as.emit(i_type(0x19, kS7, 4, 0x400));             // daddiu a0, s7, 0x400
        as.fix(i_type(0x0F, 0, 5, 0), l_pad, 'h');        // lui a1, %hi(pad)
        as.fix(i_type(0x09, 5, 5, 0), l_pad, 'l');        // addiu a1, a1, %lo(pad)
        as.fix(0x03u << 26, l_restore, 'j');              // jal restore
        as.emit(0);
        as.bind(skip);
        as.emit(simple(fl));
    }
    epilogue(as, false);
    pad_words(as);
    // leaf
    as.bind(l_leaf);
    prologue(as, false);
    body(as, 6 + static_cast<int>(rn(30)), Callees{}, fl);
    epilogue(as, false);
    pad_words(as);
    // the trampoline: leaves through `jr ra` with ra pointing at leaf, restoring ra in the delay slot, so leaf returns
    // to the trampoline's caller
    as.bind(l_tramp);
    as.emit(simple(fl));
    as.emit(r_type(kRa, 0, 15, 0, 0x2D));       // daddu t7, ra, zero
    as.fix(i_type(0x0F, 0, kRa, 0), l_leaf, 'h');  // lui ra, %hi(leaf)
    as.fix(i_type(0x09, kRa, kRa, 0), l_leaf, 'l');
    as.emit(r_type(kRa, 0, 0, 0, 0x08));        // jr ra
    as.emit(r_type(15, 0, kRa, 0, 0x2D));       // daddu ra, t7, zero
    pad_words(as);
    // the context restore (a longjmp's shape): s8 and sp from the buffer at a0, then jr a1
    as.bind(l_restore);
    as.emit(i_type(0x37, 4, kFp, 0x10));  // ld s8, 16(a0)
    as.emit(i_type(0x23, 4, kSp, 0));     // lw sp, 0(a0)
    as.emit(r_type(5, 0, 0, 0, 0x08));    // jr a1
    as.emit(simple(fl));
    pad_words(as);
    return p;
}

void write(const std::filesystem::path& p, const std::string& text) {
    std::ofstream f(p, std::ios::binary);
    f << text;
    if (!f) {
        std::println(stderr, "progtest gen: can't write {}", p.string());
        std::exit(1);
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::println(stderr, "usage: qilin_ee_progtest_gen <out dir> [programs] [seed]");
        return 2;
    }
    const std::filesystem::path out = argv[1];
    const unsigned count = argc > 2 ? static_cast<unsigned>(std::stoul(argv[2])) : 160;
    if (argc > 3) g_rng = std::stoull(argv[3], nullptr, 0);
    constexpr unsigned kParts = 4;

    // The image: a driver at the base calling every main (so the pass finds them by their calls), then the programs.
    std::vector<uint32_t> image((count + 1) * kProgSpan / 4, 0);
    std::vector<Program> progs;
    {
        Asm d;
        d.base = kBase;
        for (unsigned i = 0; i < count; ++i) {
            d.emit((0x03u << 26) | (((kBase + (i + 1) * kProgSpan) >> 2) & 0x03FFFFFF));
            d.emit(0);
        }
        d.emit(0x03E00008);
        d.emit(0);
        if (d.w.size() * 4 > kProgSpan) {
            std::println(stderr, "progtest gen: too many programs for the driver");
            return 1;
        }
        std::copy(d.w.begin(), d.w.end(), image.begin());
    }
    for (unsigned i = 0; i < count; ++i) {
        Asm as;
        as.base = kBase + (i + 1) * kProgSpan;
        progs.push_back(make_program(as, i));
        as.resolve();
        if (as.w.size() * 4 > kProgSpan) {
            std::println(stderr, "progtest gen: program {} too long", i);
            return 1;
        }
        std::copy(as.w.begin(), as.w.end(), image.begin() + (i + 1) * kProgSpan / 4);
    }

    ps2::LoadedImage img;
    img.base = kBase;
    img.entry = kBase;
    img.memory.resize(image.size() * 4);
    std::memcpy(img.memory.data(), image.data(), img.memory.size());
    img.code.push_back({kBase, kBase + static_cast<uint32_t>(img.memory.size()), ".text"});
    {  // the programs' listing, for reading a failure
        std::string dis;
        for (size_t i = 0; i < image.size(); ++i) {
            const uint32_t a = kBase + 4 * static_cast<uint32_t>(i);
            if (image[i] || (i && image[i - 1])) dis += std::format("{:08x}: {:08x}  {}\n", a, image[i], ee::disasm(ee::decode(image[i]), a));
        }
        std::filesystem::create_directories(out);
        write(out / "progtest.dis", dis);
    }
    const ee::Cfg cfg(img);
    // Every main, mid, leaf, trampoline and restore must be a function, and nothing unknown.
    size_t pads = 0, nonlocal = 0;
    for (const auto& [a, f] : cfg.functions()) {
        pads += f.pads.size();
        nonlocal += f.nonlocal_jumps.size();
        if (!f.bad.empty() || !f.branches_out.empty()) {
            std::println(stderr, "progtest gen: function 0x{:08x} has bad words or branches out\n{}", a, cfg.summary());
            return 1;
        }
    }
    for (const Program& p : progs)
        if (!cfg.is_start(p.main)) {
            std::println(stderr, "progtest gen: main 0x{:08x} not found", p.main);
            return 1;
        }
    if (cfg.coverage().unknown) {
        std::println(stderr, "progtest gen: unknown words\n{}", cfg.summary());
        return 1;
    }
    std::filesystem::create_directories(out / "lifted");
    const ee::LiftStats st = ee::lift_program(cfg, out / "lifted", 60);
    if (st.failed) {
        std::println(stderr, "progtest gen: {} functions not lifted", st.failed);
        return 1;
    }
    // Fixed file names for the build: progtest_lifted_N.cpp include the lifted files round robin.
    std::vector<std::string> parts(kParts);
    for (size_t i = 0; i < st.files; ++i)
        parts[i % kParts] += std::format("#include \"lifted/ee_{:03}.cpp\"\n", i);
    parts[0] += "#include \"lifted/ee_functions.cpp\"\n";
    for (unsigned i = 0; i < kParts; ++i)
        write(out / std::format("progtest_lifted_{}.cpp", i), "// Generated by qilin_ee_progtest_gen.\n" + parts[i]);
    // The image and the programs for the runner: magic, base, words, programs; the mains, the kinds; the words.
    std::vector<uint32_t> bin{0x50524F47u, kBase, static_cast<uint32_t>(image.size()), static_cast<uint32_t>(progs.size())};
    for (const Program& p : progs) bin.push_back(p.main);
    for (const Program& p : progs) bin.push_back(p.kind);
    bin.insert(bin.end(), image.begin(), image.end());
    write(out / "progtest_image.bin", std::string(reinterpret_cast<const char*>(bin.data()), bin.size() * 4));
    std::println("progtest gen: {} programs, {} functions ({} landing pads, {} non-local jumps), {} lines lifted", progs.size(),
                 cfg.functions().size(), pads, nonlocal, st.lines);
    return 0;
}
