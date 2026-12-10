// The R5900 decoder and disassembler (ee.hpp).
#include "ee.hpp"

#include <array>
#include <format>

namespace qilin::ee {

namespace {

struct OpInfo {
    std::string_view name;
    Form form;
};

constexpr OpInfo kOps[] = {
    {"", Form::none},
#define QILIN_EE_INFO(id, name, form) {name, Form::form},
    QILIN_EE_OPS(QILIN_EE_INFO)
#undef QILIN_EE_INFO
};
static_assert(std::size(kOps) == static_cast<size_t>(Op::count_));

// Fields that must be zero.
constexpr uint32_t kRs = 0x03E00000, kRt = 0x001F0000, kRd = 0x0000F800, kSa = 0x000007C0;

// `op` when every bit of `zero` is clear in `w`, else invalid.
constexpr Op need(uint32_t w, Op op, uint32_t zero) { return (w & zero) == 0 ? op : Op::invalid; }

Op special(uint32_t w) {
    using enum Op;
    switch (w & 63) {
    case 0: return need(w, sll, kRs);
    case 2: return need(w, srl, kRs);
    case 3: return need(w, sra, kRs);
    case 4: return need(w, sllv, kSa);
    case 6: return need(w, srlv, kSa);
    case 7: return need(w, srav, kSa);
    case 8: return need(w, jr, kRt | kRd | kSa);
    case 9: return need(w, jalr, kRt | kSa);
    case 10: return need(w, movz, kSa);
    case 11: return need(w, movn, kSa);
    case 12: return syscall;
    case 13: return break_;
    case 15: {
        const uint32_t stype = (w >> 6) & 31;
        if (stype != 0 && stype != 0x10) return invalid;
        return need(w, sync, kRs | kRt | kRd);
    }
    case 16: return need(w, mfhi, kRs | kRt | kSa);
    case 17: return need(w, mthi, kRt | kRd | kSa);
    case 18: return need(w, mflo, kRs | kRt | kSa);
    case 19: return need(w, mtlo, kRt | kRd | kSa);
    case 20: return need(w, dsllv, kSa);
    case 22: return need(w, dsrlv, kSa);
    case 23: return need(w, dsrav, kSa);
    case 24: return need(w, mult, kSa);
    case 25: return need(w, multu, kSa);
    case 26: return need(w, div, kRd | kSa);
    case 27: return need(w, divu, kRd | kSa);
    case 32: return need(w, add, kSa);
    case 33: return need(w, addu, kSa);
    case 34: return need(w, sub, kSa);
    case 35: return need(w, subu, kSa);
    case 36: return need(w, and_, kSa);
    case 37: return need(w, or_, kSa);
    case 38: return need(w, xor_, kSa);
    case 39: return need(w, nor, kSa);
    case 40: return need(w, mfsa, kRs | kRt | kSa);
    case 41: return need(w, mtsa, kRt | kRd | kSa);
    case 42: return need(w, slt, kSa);
    case 43: return need(w, sltu, kSa);
    case 44: return need(w, dadd, kSa);
    case 45: return need(w, daddu, kSa);
    case 46: return need(w, dsub, kSa);
    case 47: return need(w, dsubu, kSa);
    case 48: return tge;
    case 49: return tgeu;
    case 50: return tlt;
    case 51: return tltu;
    case 52: return teq;
    case 54: return tne;
    case 56: return need(w, dsll, kRs);
    case 58: return need(w, dsrl, kRs);
    case 59: return need(w, dsra, kRs);
    case 60: return need(w, dsll32, kRs);
    case 62: return need(w, dsrl32, kRs);
    case 63: return need(w, dsra32, kRs);
    default: return invalid;
    }
}

Op regimm(uint32_t w) {
    using enum Op;
    switch ((w >> 16) & 31) {
    case 0: return bltz;
    case 1: return bgez;
    case 2: return bltzl;
    case 3: return bgezl;
    case 8: return tgei;
    case 9: return tgeiu;
    case 10: return tlti;
    case 11: return tltiu;
    case 12: return teqi;
    case 14: return tnei;
    case 16: return bltzal;
    case 17: return bgezal;
    case 18: return bltzall;
    case 19: return bgezall;
    case 24: return mtsab;
    case 25: return mtsah;
    default: return invalid;
    }
}

// Operand-layout checks shared by the MMI sub-tables.
Op mmi_form(uint32_t w, Op op) {
    switch (form(op)) {
    case Form::d_s_t:
    case Form::d_t_s: return op;
    case Form::d_t: return need(w, op, kRs);
    case Form::d: return need(w, op, kRs | kRt);
    case Form::s: return need(w, op, kRt | kRd);
    case Form::s_t: return need(w, op, kRd);
    default: return Op::invalid;
    }
}

Op mmi0(uint32_t w) {
    using enum Op;
    static constexpr Op t[32] = {paddw,  psubw,  pcgtw,  pmaxw,  paddh,   psubh,   pcgth,  pmaxh,
                                 paddb,  psubb,  pcgtb,  invalid, invalid, invalid, invalid, invalid,
                                 paddsw, psubsw, pextlw, ppacw,  paddsh,  psubsh,  pextlh, ppach,
                                 paddsb, psubsb, pextlb, ppacb,  invalid, invalid, pext5,  ppac5};
    return mmi_form(w, t[(w >> 6) & 31]);
}

Op mmi1(uint32_t w) {
    using enum Op;
    static constexpr Op t[32] = {invalid, pabsw,   pceqw,   pminw,  padsbh,  pabsh,   pceqh,   pminh,
                                 invalid, invalid, pceqb,   invalid, invalid, invalid, invalid, invalid,
                                 padduw,  psubuw,  pextuw,  invalid, padduh,  psubuh,  pextuh,  invalid,
                                 paddub,  psubub,  pextub,  qfsrv,   invalid, invalid, invalid, invalid};
    return mmi_form(w, t[(w >> 6) & 31]);
}

Op mmi2(uint32_t w) {
    using enum Op;
    static constexpr Op t[32] = {pmaddw, invalid, psllvw, psrlvw, pmsubw, invalid, invalid, invalid,
                                 pmfhi,  pmflo,   pinth,  invalid, pmultw, pdivw,  pcpyld, invalid,
                                 pmaddh, phmadh,  pand,   pxor,   pmsubh, phmsbh, invalid, invalid,
                                 invalid, invalid, pexeh, prevh,  pmulth, pdivbw, pexew,  prot3w};
    return mmi_form(w, t[(w >> 6) & 31]);
}

Op mmi3(uint32_t w) {
    using enum Op;
    static constexpr Op t[32] = {pmadduw, invalid, invalid, psravw, invalid, invalid, invalid, invalid,
                                 pmthi,   pmtlo,   pinteh,  invalid, pmultuw, pdivuw, pcpyud, invalid,
                                 invalid, invalid, por,     pnor,    invalid, invalid, invalid, invalid,
                                 invalid, invalid, pexch,   pcpyh,   invalid, invalid, pexcw,  invalid};
    return mmi_form(w, t[(w >> 6) & 31]);
}

Op mmi(uint32_t w) {
    using enum Op;
    switch (w & 63) {
    case 0: return need(w, madd, kSa);
    case 1: return need(w, maddu, kSa);
    case 4: return need(w, plzcw, kRt | kSa);
    case 8: return mmi0(w);
    case 9: return mmi2(w);
    case 16: return need(w, mfhi1, kRs | kRt | kSa);
    case 17: return need(w, mthi1, kRt | kRd | kSa);
    case 18: return need(w, mflo1, kRs | kRt | kSa);
    case 19: return need(w, mtlo1, kRt | kRd | kSa);
    case 24: return need(w, mult1, kSa);
    case 25: return need(w, multu1, kSa);
    case 26: return need(w, div1, kRd | kSa);
    case 27: return need(w, divu1, kRd | kSa);
    case 32: return need(w, madd1, kSa);
    case 33: return need(w, maddu1, kSa);
    case 40: return mmi1(w);
    case 41: return mmi3(w);
    case 48: {
        static constexpr Op t[5] = {pmfhl_lw, pmfhl_uw, pmfhl_slw, pmfhl_lh, pmfhl_sh};
        const unsigned f = (w >> 6) & 31;
        return f < 5 ? need(w, t[f], kRs | kRt) : invalid;
    }
    case 49: return need(w, pmthl_lw, kRt | kRd | kSa);
    case 52: return need(w, psllh, kRs);
    case 54: return need(w, psrlh, kRs);
    case 55: return need(w, psrah, kRs);
    case 60: return need(w, psllw, kRs);
    case 62: return need(w, psrlw, kRs);
    case 63: return need(w, psraw, kRs);
    default: return invalid;
    }
}

Op cop0(uint32_t w) {
    using enum Op;
    const unsigned rd = (w >> 11) & 31;
    const uint32_t low = w & 0x7FF;
    switch ((w >> 21) & 31) {
    case 0:
    case 4: {
        const bool to = ((w >> 21) & 31) == 4;
        if (rd == 24) {
            static constexpr Op f[8] = {mfbpc, invalid, mfiab, mfiabm, mfdab, mfdabm, mfdvb, mfdvbm};
            static constexpr Op t[8] = {mtbpc, invalid, mtiab, mtiabm, mtdab, mtdabm, mtdvb, mtdvbm};
            return low < 8 ? (to ? t[low] : f[low]) : invalid;
        }
        if (rd == 25) {
            if (low & 0x7C0) return invalid;
            if (low & 1) return to ? mtpc : mfpc;
            return (low >> 1) == 0 ? (to ? mtps : mfps) : invalid;
        }
        return low == 0 ? (to ? mtc0 : mfc0) : invalid;
    }
    case 8:
        switch ((w >> 16) & 31) {
        case 0: return bc0f;
        case 1: return bc0t;
        case 2: return bc0fl;
        case 3: return bc0tl;
        default: return invalid;
        }
    case 16:
        if (w & 0x01FFFFC0) return invalid;
        switch (w & 63) {
        case 1: return tlbr;
        case 2: return tlbwi;
        case 6: return tlbwr;
        case 8: return tlbp;
        case 0x18: return eret;
        case 0x38: return ei;
        case 0x39: return di;
        default: return invalid;
        }
    default: return invalid;
    }
}

Op cop1(uint32_t w) {
    using enum Op;
    switch ((w >> 21) & 31) {
    case 0: return need(w, mfc1, 0x7FF);
    case 2: return need(w, cfc1, 0x7FF);
    case 4: return need(w, mtc1, 0x7FF);
    case 6: return need(w, ctc1, 0x7FF);
    case 8:
        switch ((w >> 16) & 31) {
        case 0: return bc1f;
        case 1: return bc1t;
        case 2: return bc1fl;
        case 3: return bc1tl;
        default: return invalid;
        }
    case 16: {
        constexpr uint32_t kFt = kRt, kFs = kRd, kFd = kSa;
        switch (w & 63) {
        case 0: return add_s;
        case 1: return sub_s;
        case 2: return mul_s;
        case 3: return div_s;
        case 4: return need(w, sqrt_s, kFs);
        case 5: return need(w, abs_s, kFt);
        case 6: return need(w, mov_s, kFt);
        case 7: return need(w, neg_s, kFt);
        case 0x16: return rsqrt_s;
        case 0x18: return need(w, adda_s, kFd);
        case 0x19: return need(w, suba_s, kFd);
        case 0x1A: return need(w, mula_s, kFd);
        case 0x1C: return madd_s;
        case 0x1D: return msub_s;
        case 0x1E: return need(w, madda_s, kFd);
        case 0x1F: return need(w, msuba_s, kFd);
        case 0x24: return need(w, cvt_w_s, kFt);
        case 0x28: return max_s;
        case 0x29: return min_s;
        case 0x30: return need(w, c_f_s, kFd);
        case 0x32: return need(w, c_eq_s, kFd);
        case 0x34: return need(w, c_lt_s, kFd);
        case 0x36: return need(w, c_le_s, kFd);
        default: return invalid;
        }
    }
    case 20: return (w & 63) == 0x20 ? need(w, cvt_s_w, kRt) : invalid;
    default: return invalid;
    }
}

Op vu_special1(uint32_t w) {
    using enum Op;
    static constexpr Op t[60] = {
        vaddx,  vaddy,  vaddz,  vaddw,  vsubx,  vsuby,   vsubz,   vsubw,  vmaddx,  vmaddy,  vmaddz,  vmaddw,
        vmsubx, vmsuby, vmsubz, vmsubw, vmaxx,  vmaxy,   vmaxz,   vmaxw,  vminix,  vminiy,  vminiz,  vminiw,
        vmulx,  vmuly,  vmulz,  vmulw,  vmulq,  vmaxi,   vmuli,   vminii, vaddq,   vmaddq,  vaddi,   vmaddi,
        vsubq,  vmsubq, vsubi,  vmsubi, vadd,   vmadd,   vmul,    vmax,   vsub,    vmsub,   vopmsub, vmini,
        viadd,  visub,  viaddi, invalid, viand, vior,    invalid, invalid, vcallms, vcallmsr, invalid, invalid};
    const Op op = t[w & 63];
    constexpr uint32_t kDest = 0x01E00000;
    switch (op) {
    case viadd:
    case visub:
    case viand:
    case vior:
    case viaddi: return need(w, op, kDest);
    case vcallms: return need(w, op, kDest);
    case vcallmsr: return (w & 0x01FFFFC0) == (27u << 11) ? op : invalid;
    case vopmsub: return ((w >> 21) & 15) == 0xE ? op : invalid;
    default: return op;
    }
}

Op vu_special2(uint32_t w) {
    using enum Op;
    static constexpr Op t[0x44] = {
        vaddax,  vadday,  vaddaz,  vaddaw,  vsubax,  vsubay,  vsubaz,  vsubaw,   // 0x00
        vmaddax, vmadday, vmaddaz, vmaddaw, vmsubax, vmsubay, vmsubaz, vmsubaw,  // 0x08
        vitof0,  vitof4,  vitof12, vitof15, vftoi0,  vftoi4,  vftoi12, vftoi15,  // 0x10
        vmulax,  vmulay,  vmulaz,  vmulaw,  vmulaq,  vabs,    vmulai,  vclipw,   // 0x18
        vaddaq,  vmaddaq, vaddai,  vmaddai, vsubaq,  vmsubaq, vsubai,  vmsubai,  // 0x20
        vadda,   vmadda,  vmula,   invalid, vsuba,   vmsuba,  vopmula, vnop,     // 0x28
        vmove,   vmr32,   invalid, invalid, vlqi,    vsqi,    vlqd,    vsqd,     // 0x30
        vdiv,    vsqrt,   vrsqrt,  vwaitq,  vmtir,   vmfir,   vilwr,   viswr,    // 0x38
        vrnext,  vrget,   vrinit,  vrxor};                                       // 0x40
    const unsigned index = (((w >> 6) & 31) << 2) | (w & 3);
    if (index >= std::size(t)) return invalid;
    const Op op = t[index];
    constexpr uint32_t kDest = 0x01E00000;
    const unsigned dest = (w >> 21) & 15;
    switch (op) {
    case vclipw:
    case vopmula: return dest == 0xE ? op : invalid;
    case vnop:
    case vwaitq: return need(w, op, kDest | kRt | kRd);
    case vsqrt: return need(w, op, 0x00600000 | kRd);  // fsf and fs unused
    case vmtir: return need(w, op, 0x01800000);        // ftf unused
    case vrnext:
    case vrget: return need(w, op, kRd);
    case vrinit:
    case vrxor: return need(w, op, 0x01800000 | kRt);
    default: return op;
    }
}

Op cop2(uint32_t w) {
    using enum Op;
    if (w & 0x02000000) {
        const unsigned f = w & 63;
        return f >= 0x3C ? vu_special2(w) : vu_special1(w);
    }
    const bool i = w & 1;
    switch ((w >> 21) & 31) {
    case 1: return need(w, i ? qmfc2_i : qmfc2, 0x7FE);
    case 2: return need(w, i ? cfc2_i : cfc2, 0x7FE);
    case 5: return need(w, i ? qmtc2_i : qmtc2, 0x7FE);
    case 6: return need(w, i ? ctc2_i : ctc2, 0x7FE);
    case 8:
        switch ((w >> 16) & 31) {
        case 0: return bc2f;
        case 1: return bc2t;
        case 2: return bc2fl;
        case 3: return bc2tl;
        default: return invalid;
        }
    default: return invalid;
    }
}

Op primary(uint32_t w) {
    using enum Op;
    switch (w >> 26) {
    case 0: return special(w);
    case 1: return regimm(w);
    case 2: return j;
    case 3: return jal;
    case 4: return beq;
    case 5: return bne;
    case 6: return need(w, blez, kRt);
    case 7: return need(w, bgtz, kRt);
    case 8: return addi;
    case 9: return addiu;
    case 10: return slti;
    case 11: return sltiu;
    case 12: return andi;
    case 13: return ori;
    case 14: return xori;
    case 15: return need(w, lui, kRs);
    case 16: return cop0(w);
    case 17: return cop1(w);
    case 18: return cop2(w);
    case 20: return beql;
    case 21: return bnel;
    case 22: return need(w, blezl, kRt);
    case 23: return need(w, bgtzl, kRt);
    case 24: return daddi;
    case 25: return daddiu;
    case 26: return ldl;
    case 27: return ldr;
    case 28: return mmi(w);
    case 30: return lq;
    case 31: return sq;
    case 32: return lb;
    case 33: return lh;
    case 34: return lwl;
    case 35: return lw;
    case 36: return lbu;
    case 37: return lhu;
    case 38: return lwr;
    case 39: return lwu;
    case 40: return sb;
    case 41: return sh;
    case 42: return swl;
    case 43: return sw;
    case 44: return sdl;
    case 45: return sdr;
    case 46: return swr;
    case 47: return cache;
    case 49: return lwc1;
    case 51: return pref;
    case 54: return lqc2;
    case 55: return ld;
    case 57: return swc1;
    case 62: return sqc2;
    case 63: return sd;
    default: return invalid;
    }
}

constexpr const char* kGpr[32] = {"zero", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2",
                                  "t3",   "t4", "t5", "t6", "t7", "s0", "s1", "s2", "s3", "s4", "s5",
                                  "s6",   "s7", "t8", "t9", "k0", "k1", "gp", "sp", "s8", "ra"};

std::string dest_text(unsigned dest) {
    std::string s;
    if (dest & 8) s += 'x';
    if (dest & 4) s += 'y';
    if (dest & 2) s += 'z';
    if (dest & 1) s += 'w';
    return s;
}

constexpr char kXyzw[4] = {'x', 'y', 'z', 'w'};

std::string hex(uint32_t v) { return std::format("0x{:x}", v); }

}  // namespace

std::string_view mnemonic(Op op) { return kOps[static_cast<size_t>(op)].name; }
Form form(Op op) { return kOps[static_cast<size_t>(op)].form; }

Insn decode(uint32_t word) { return Insn{word, primary(word)}; }

std::string disasm(const Insn& in, uint32_t pc) {
    using enum Op;
    const uint32_t w = in.word;
    if (!in.valid()) return std::format(".word\t0x{:x}", w);
    const unsigned rs = in.rs(), rt = in.rt(), rd = in.rd(), sa = in.sa();
    const char *S = kGpr[rs], *T = kGpr[rt], *D = kGpr[rd];
    std::string name(mnemonic(in.op));
    std::string ops;
    auto target = [&] { return std::format("{:x}", in.branch_target(pc)); };

    // objdump's aliases first.
    switch (in.op) {
    case sll:
        if (w == 0) return "nop";
        if (w == 0x40) return "ssnop";
        if (w == 0xC0) return "ehb";
        break;
    case addu:
    case daddu:
    case or_:
        if (rt == 0) return std::format("move\t{},{}", D, S);
        break;
    case subu:
        if (rs == 0) return std::format("negu\t{},{}", D, T);
        break;
    case sub:
        if (rs == 0) return std::format("neg\t{},{}", D, T);
        break;
    case dsubu:
        if (rs == 0) return std::format("dnegu\t{},{}", D, T);
        break;
    case dsub:
        if (rs == 0) return std::format("dneg\t{},{}", D, T);
        break;
    case nor:
        if (rt == 0) return std::format("not\t{},{}", D, S);
        break;
    case addiu:
        if (rs == 0) return std::format("li\t{},{}", T, in.simm());
        break;
    case ori:
        if (rs == 0) return std::format("li\t{},0x{:x}", T, in.uimm());
        break;
    case beq:
        if (rs == 0 && rt == 0) return "b\t" + target();
        if (rt == 0) return std::format("beqz\t{},{}", S, target());
        break;
    case bne:
        if (rt == 0) return std::format("bnez\t{},{}", S, target());
        break;
    case beql:
        if (rt == 0) return std::format("beqzl\t{},{}", S, target());
        break;
    case bnel:
        if (rt == 0) return std::format("bnezl\t{},{}", S, target());
        break;
    case bgez:
        if (rs == 0) return "b\t" + target();
        break;
    case bgezal:
        if (rs == 0) return "bal\t" + target();
        break;
    default: break;
    }

    const std::string dest = dest_text(in.dest());
    const unsigned fsf = (w >> 21) & 3, ftf = (w >> 23) & 3;
    switch (form(in.op)) {
    case Form::none: return name;
    case Form::d_s_t: ops = std::format("{},{},{}", D, S, T); break;
    case Form::d_t_s: ops = std::format("{},{},{}", D, T, S); break;
    case Form::d_t_sa: ops = std::format("{},{},{}", D, T, sa); break;
    case Form::d_s: ops = std::format("{},{}", D, S); break;
    case Form::d_t: ops = std::format("{},{}", D, T); break;
    case Form::d: ops = D; break;
    case Form::s: ops = S; break;
    case Form::s_t: ops = std::format("{},{}", S, T); break;
    case Form::z_s_t: ops = std::format("zero,{},{}", S, T); break;
    case Form::mult:
        ops = rd ? std::format("{},{},{}", D, S, T) : std::format("{},{}", S, T);
        break;
    case Form::jalr: ops = rd == 31 ? std::string(S) : std::format("{},{}", D, S); break;
    case Form::trap: {
        const uint32_t code = (w >> 6) & 0x3FF;
        ops = code ? std::format("{},{},{}", S, T, hex(code)) : std::format("{},{}", S, T);
        break;
    }
    case Form::code20: {
        const uint32_t code = (w >> 6) & 0xFFFFF;
        return code ? std::format("{}\t{}", name, hex(code)) : name;
    }
    case Form::brk: {
        const uint32_t c1 = (w >> 16) & 0x3FF, c2 = (w >> 6) & 0x3FF;
        if (c1 == 0 && c2 == 0) return name;
        return c2 ? std::format("{}\t{},{}", name, hex(c1), hex(c2)) : std::format("{}\t{}", name, hex(c1));
    }
    case Form::sync: return sa == 0x10 ? "sync.p" : "sync";
    case Form::t_s_simm: ops = std::format("{},{},{}", T, S, in.simm()); break;
    case Form::t_s_uimm: ops = std::format("{},{},{}", T, S, hex(in.uimm())); break;
    case Form::t_uimm: ops = std::format("{},{}", T, hex(in.uimm())); break;
    case Form::s_simm: ops = std::format("{},{}", S, in.simm()); break;
    case Form::mem: ops = std::format("{},{}({})", T, in.simm(), S); break;
    case Form::fmem: ops = std::format("$f{},{}({})", rt, in.simm(), S); break;
    case Form::vmem: ops = std::format("$vf{},{}({})", rt, in.simm(), S); break;
    case Form::op_mem: ops = std::format("{},{}({})", hex(rt), in.simm(), S); break;
    case Form::br_s_t: ops = std::format("{},{},{}", S, T, target()); break;
    case Form::br_s: ops = std::format("{},{}", S, target()); break;
    case Form::br: ops = target(); break;
    case Form::jump: ops = std::format("{:x}", in.jump_target(pc)); break;
    case Form::c0_t_d: ops = std::format("{},${}", T, rd); break;
    case Form::c0_t: ops = T; break;
    case Form::c0_t_n: ops = std::format("{},{}", T, (w >> 1) & 31); break;
    case Form::c1_t_s: ops = std::format("{},$f{}", T, rd); break;
    case Form::c1_t_c: ops = std::format("{},${}", T, rd); break;
    case Form::f_d_s_t: ops = std::format("$f{},$f{},$f{}", sa, rd, rt); break;
    case Form::f_d_s: ops = std::format("$f{},$f{}", sa, rd); break;
    case Form::f_d_t: ops = std::format("$f{},$f{}", sa, rt); break;
    case Form::f_s_t: ops = std::format("$f{},$f{}", rd, rt); break;
    case Form::c2_t_vf: ops = std::format("{},$vf{}", T, rd); break;
    case Form::c2_t_vi: ops = std::format("{},$vi{}", T, rd); break;
    case Form::v_d_s_t:
        return std::format("{}.{}\t$vf{}{},$vf{}{},$vf{}{}", name, dest, sa, dest, rd, dest, rt, dest);
    case Form::v_d_s_bc:
        return std::format("{}.{}\t$vf{}{},$vf{}{},$vf{}{}", name, dest, sa, dest, rd, dest, rt, kXyzw[w & 3]);
    case Form::v_d_s_q: return std::format("{}.{}\t$vf{}{},$vf{}{},$Q", name, dest, sa, dest, rd, dest);
    case Form::v_d_s_i: return std::format("{}.{}\t$vf{}{},$vf{}{},$I", name, dest, sa, dest, rd, dest);
    case Form::v_a_s_t: return std::format("{}.{}\t$ACC{},$vf{}{},$vf{}{}", name, dest, dest, rd, dest, rt, dest);
    case Form::v_a_s_bc:
        return std::format("{}.{}\t$ACC{},$vf{}{},$vf{}{}", name, dest, dest, rd, dest, rt, kXyzw[w & 3]);
    case Form::v_a_s_q: return std::format("{}.{}\t$ACC{},$vf{}{},$Q", name, dest, dest, rd, dest);
    case Form::v_a_s_i: return std::format("{}.{}\t$ACC{},$vf{}{},$I", name, dest, dest, rd, dest);
    case Form::v_t_s: return std::format("{}.{}\t$vf{}{},$vf{}{}", name, dest, rt, dest, rd, dest);
    case Form::v_clip: return std::format("{}.xyz\t$vf{}xyz,$vf{}w", name, rd, rt);
    case Form::v_div: ops = std::format("$Q,$vf{}{},$vf{}{}", rd, kXyzw[fsf], rt, kXyzw[ftf]); break;
    case Form::v_sqrt: ops = std::format("$Q,$vf{}{}", rt, kXyzw[ftf]); break;
    case Form::v_mtir: ops = std::format("$vi{},$vf{}{}", rt, rd, kXyzw[fsf]); break;
    case Form::v_mfir: return std::format("{}.{}\t$vf{}{},$vi{}", name, dest, rt, dest, rd);
    case Form::v_ilwr: return std::format("{}.{}\t$vi{},($vi{}){}", name, dest, rt, rd, dest);
    case Form::v_lqi: return std::format("{}.{}\t$vf{}{},($vi{}++)", name, dest, rt, dest, rd);
    case Form::v_sqi: return std::format("{}.{}\t$vf{}{},($vi{}++)", name, dest, rd, dest, rt);
    case Form::v_lqd: return std::format("{}.{}\t$vf{}{},(--$vi{})", name, dest, rt, dest, rd);
    case Form::v_sqd: return std::format("{}.{}\t$vf{}{},(--$vi{})", name, dest, rd, dest, rt);
    case Form::v_i_d_s_t: ops = std::format("$vi{},$vi{},$vi{}", sa, rd, rt); break;
    case Form::v_iaddi: {
        const int imm = static_cast<int>(sa ^ 16) - 16;
        ops = std::format("$vi{},$vi{},{}", rt, rd, imm);
        break;
    }
    case Form::v_rnext: return std::format("{}.{}\t$vf{}{},$R", name, dest, rt, dest);
    case Form::v_rinit: ops = std::format("$R,$vf{}{}", rd, kXyzw[fsf]); break;
    case Form::v_callms: ops = hex(((w >> 6) & 0x7FFF) << 3); break;
    case Form::v_callmsr: ops = "$vi27"; break;
    }
    return name + "\t" + ops;
}

bool is_branch(Op op) {
    using enum Op;
    switch (op) {
    case beq: case bne: case blez: case bgtz: case beql: case bnel: case blezl: case bgtzl:
    case bltz: case bgez: case bltzl: case bgezl: case bltzal: case bgezal: case bltzall: case bgezall:
    case bc0f: case bc0t: case bc0fl: case bc0tl: case bc1f: case bc1t: case bc1fl: case bc1tl:
    case bc2f: case bc2t: case bc2fl: case bc2tl:
        return true;
    default: return false;
    }
}

bool is_likely(Op op) {
    using enum Op;
    switch (op) {
    case beql: case bnel: case blezl: case bgtzl: case bltzl: case bgezl: case bltzall: case bgezall:
    case bc0fl: case bc0tl: case bc1fl: case bc1tl: case bc2fl: case bc2tl:
        return true;
    default: return false;
    }
}

bool is_link(Op op) {
    using enum Op;
    switch (op) {
    case bltzal: case bgezal: case bltzall: case bgezall: case jal: case jalr: return true;
    default: return false;
    }
}

bool has_delay_slot(Op op) {
    using enum Op;
    return is_branch(op) || op == j || op == jal || op == jr || op == jalr;
}

bool is_unconditional(const Insn& in) {
    using enum Op;
    switch (in.op) {
    case j: case jal: case jr: case jalr: return true;
    case beq: return in.rs() == in.rt();
    case bgez: case bgezal: return in.rs() == 0;
    default: return false;
    }
}

bool is_load(Op op) {
    using enum Op;
    switch (op) {
    case lb: case lbu: case lh: case lhu: case lw: case lwu: case lwl: case lwr: case ld: case ldl: case ldr:
    case lq: case lwc1: case lqc2:
        return true;
    default: return false;
    }
}

bool is_store(Op op) {
    using enum Op;
    switch (op) {
    case sb: case sh: case sw: case swl: case swr: case sd: case sdl: case sdr: case sq: case swc1: case sqc2:
        return true;
    default: return false;
    }
}

}  // namespace qilin::ee
