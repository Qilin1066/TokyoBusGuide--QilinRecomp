// The Emotion Engine's CPU core (Toshiba/Sony R5900) instruction decoder.
//
// The R5900 is a little-endian MIPS III core (64-bit integer registers, no
// ll/sc, no 64-bit multiply/divide) with parts of MIPS IV (movz, movn, pref),
// 128-bit general registers and the "multimedia" instructions (MMI) that use
// them, a second multiply/divide pipeline (hi1/lo1), a shift-amount register
// (SA) for qfsrv, quadword loads and stores (lq/sq), a single-precision FPU
// that is not IEEE (COP1), and VU0 in macro mode as coprocessor 2.
//
// Every bit an instruction doesn't define must be zero: a word with a
// reserved bit set decodes as invalid. Retail compilers never emit one and
// the recompiler fails loudly on it (docs/ee-lift.md).
//
// The text form (`disasm`) follows GNU objdump's `-m mips:5900` output with
// its default aliases (nop, move, li, b, beqz, ...) and ABI register names,
// so tools/check/verify_ee_decoder.py can compare the two word by word.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace qilin::ee {

// Operand layouts, as objdump prints them.
enum class Form : uint8_t {
    none,      // no operands
    d_s_t,     // rd, rs, rt
    d_t_s,     // rd, rt, rs (variable shifts)
    d_t_sa,    // rd, rt, sa
    d_s,       // rd, rs
    d_t,       // rd, rt
    d,         // rd
    s,         // rs
    s_t,       // rs, rt
    z_s_t,     // zero, rs, rt (div, divu, div1, divu1)
    mult,      // rs, rt; or rd, rs, rt when rd != 0
    jalr,      // rs when rd is ra, else rd, rs
    trap,      // rs, rt[, code]
    code20,    // syscall [code]
    brk,       // break [code[, code2]]
    sync,      // sync[.p]
    t_s_simm,  // rt, rs, signed immediate (decimal)
    t_s_uimm,  // rt, rs, unsigned immediate (hex)
    t_uimm,    // rt, unsigned immediate (lui)
    s_simm,    // rs, signed immediate (trap immediates, mtsab/mtsah)
    mem,       // rt, offset(rs)
    fmem,      // $fT, offset(rs)
    vmem,      // $vfT, offset(rs)
    op_mem,    // 0xop, offset(rs) (cache, pref)
    br_s_t,    // rs, rt, target
    br_s,      // rs, target
    br,        // target (bc0f, bc1t, ...)
    jump,      // target (j, jal)
    c0_t_d,    // rt, $rd (mfc0/mtc0)
    c0_t,      // rt (mfbpc, mtiab, ...: the register is in the mnemonic)
    c0_t_n,    // rt, n (mfps/mtps/mfpc/mtpc: the counter number)
    c1_t_s,    // rt, $fS (mfc1/mtc1)
    c1_t_c,    // rt, $C (cfc1/ctc1)
    f_d_s_t,   // $fD, $fS, $fT
    f_d_s,     // $fD, $fS
    f_d_t,     // $fD, $fT (sqrt.s)
    f_s_t,     // $fS, $fT (adda.s, c.eq.s, ...)
    c2_t_vf,   // rt, $vfD (qmfc2/qmtc2)
    c2_t_vi,   // rt, $viD (cfc2/ctc2)
    // VU0 macro mode (dest = the x/y/z/w mask in bits 21-24)
    v_d_s_t,   // .dest $vfD dest, $vfS dest, $vfT dest
    v_d_s_bc,  // .dest $vfD dest, $vfS dest, $vfT bc
    v_d_s_q,   // .dest $vfD dest, $vfS dest, $Q
    v_d_s_i,   // .dest $vfD dest, $vfS dest, $I
    v_a_s_t,   // .dest $ACC dest, $vfS dest, $vfT dest
    v_a_s_bc,  // .dest $ACC dest, $vfS dest, $vfT bc
    v_a_s_q,   // .dest $ACC dest, $vfS dest, $Q
    v_a_s_i,   // .dest $ACC dest, $vfS dest, $I
    v_t_s,     // .dest $vfT dest, $vfS dest (vmove, vabs, vftoi, vitof, vmr32)
    v_clip,    // .xyz $vfS xyz, $vfT w
    v_div,     // $Q, $vfS fsf, $vfT ftf
    v_sqrt,    // $Q, $vfT ftf
    v_mtir,    // $viT, $vfS fsf
    v_mfir,    // .dest $vfT dest, $viS
    v_ilwr,    // .dest $viT, ($viS) dest
    v_lqi,     // .dest $vfT dest, ($viS++)
    v_sqi,     // .dest $vfS dest, ($viT++)
    v_lqd,     // .dest $vfT dest, (--$viS)
    v_sqd,     // .dest $vfS dest, (--$viT)
    v_i_d_s_t, // $viD, $viS, $viT
    v_iaddi,   // $viT, $viS, imm5
    v_rnext,   // .dest $vfT dest, $R
    v_rinit,   // $R, $vfS fsf
    v_callms,  // imm (bytes)
    v_callmsr, // $vi27
};

// Every R5900 instruction: identifier, mnemonic, operand layout.
#define QILIN_EE_OPS(X)                                                                                         \
    /* SPECIAL */                                                                                               \
    X(sll, "sll", d_t_sa) X(srl, "srl", d_t_sa) X(sra, "sra", d_t_sa) X(sllv, "sllv", d_t_s)                    \
    X(srlv, "srlv", d_t_s) X(srav, "srav", d_t_s) X(jr, "jr", s) X(jalr, "jalr", jalr) X(movz, "movz", d_s_t)   \
    X(movn, "movn", d_s_t) X(syscall, "syscall", code20) X(break_, "break", brk) X(sync, "sync", sync)          \
    X(mfhi, "mfhi", d) X(mthi, "mthi", s) X(mflo, "mflo", d) X(mtlo, "mtlo", s) X(dsllv, "dsllv", d_t_s)        \
    X(dsrlv, "dsrlv", d_t_s) X(dsrav, "dsrav", d_t_s) X(mult, "mult", mult) X(multu, "multu", mult)             \
    X(div, "div", z_s_t) X(divu, "divu", z_s_t) X(add, "add", d_s_t) X(addu, "addu", d_s_t)                     \
    X(sub, "sub", d_s_t) X(subu, "subu", d_s_t) X(and_, "and", d_s_t) X(or_, "or", d_s_t)                       \
    X(xor_, "xor", d_s_t) X(nor, "nor", d_s_t) X(mfsa, "mfsa", d) X(mtsa, "mtsa", s) X(slt, "slt", d_s_t)       \
    X(sltu, "sltu", d_s_t) X(dadd, "dadd", d_s_t) X(daddu, "daddu", d_s_t) X(dsub, "dsub", d_s_t)               \
    X(dsubu, "dsubu", d_s_t) X(tge, "tge", trap) X(tgeu, "tgeu", trap) X(tlt, "tlt", trap)                      \
    X(tltu, "tltu", trap) X(teq, "teq", trap) X(tne, "tne", trap) X(dsll, "dsll", d_t_sa)                       \
    X(dsrl, "dsrl", d_t_sa) X(dsra, "dsra", d_t_sa) X(dsll32, "dsll32", d_t_sa) X(dsrl32, "dsrl32", d_t_sa)     \
    X(dsra32, "dsra32", d_t_sa)                                                                                 \
    /* REGIMM */                                                                                                \
    X(bltz, "bltz", br_s) X(bgez, "bgez", br_s) X(bltzl, "bltzl", br_s) X(bgezl, "bgezl", br_s)                 \
    X(tgei, "tgei", s_simm) X(tgeiu, "tgeiu", s_simm) X(tlti, "tlti", s_simm) X(tltiu, "tltiu", s_simm)         \
    X(teqi, "teqi", s_simm) X(tnei, "tnei", s_simm) X(bltzal, "bltzal", br_s) X(bgezal, "bgezal", br_s)         \
    X(bltzall, "bltzall", br_s) X(bgezall, "bgezall", br_s) X(mtsab, "mtsab", s_simm)                           \
    X(mtsah, "mtsah", s_simm)                                                                                   \
    /* primary */                                                                                               \
    X(j, "j", jump) X(jal, "jal", jump) X(beq, "beq", br_s_t) X(bne, "bne", br_s_t) X(blez, "blez", br_s)       \
    X(bgtz, "bgtz", br_s) X(addi, "addi", t_s_simm) X(addiu, "addiu", t_s_simm) X(slti, "slti", t_s_simm)       \
    X(sltiu, "sltiu", t_s_simm) X(andi, "andi", t_s_uimm) X(ori, "ori", t_s_uimm) X(xori, "xori", t_s_uimm)     \
    X(lui, "lui", t_uimm) X(beql, "beql", br_s_t) X(bnel, "bnel", br_s_t) X(blezl, "blezl", br_s)               \
    X(bgtzl, "bgtzl", br_s) X(daddi, "daddi", t_s_simm) X(daddiu, "daddiu", t_s_simm) X(ldl, "ldl", mem)        \
    X(ldr, "ldr", mem) X(lq, "lq", mem) X(sq, "sq", mem) X(lb, "lb", mem) X(lh, "lh", mem) X(lwl, "lwl", mem)   \
    X(lw, "lw", mem) X(lbu, "lbu", mem) X(lhu, "lhu", mem) X(lwr, "lwr", mem) X(lwu, "lwu", mem)                \
    X(sb, "sb", mem) X(sh, "sh", mem) X(swl, "swl", mem) X(sw, "sw", mem) X(sdl, "sdl", mem)                    \
    X(sdr, "sdr", mem) X(swr, "swr", mem) X(cache, "cache", op_mem) X(lwc1, "lwc1", fmem)                       \
    X(pref, "pref", op_mem) X(lqc2, "lqc2", vmem) X(ld, "ld", mem) X(swc1, "swc1", fmem)                        \
    X(sqc2, "sqc2", vmem) X(sd, "sd", mem)                                                                      \
    /* MMI: the R5900's own */                                                                                  \
    X(madd, "madd", mult) X(maddu, "maddu", mult) X(plzcw, "plzcw", d_s) X(mfhi1, "mfhi1", d)                   \
    X(mthi1, "mthi1", s) X(mflo1, "mflo1", d) X(mtlo1, "mtlo1", s) X(mult1, "mult1", mult)                      \
    X(multu1, "multu1", mult) X(div1, "div1", z_s_t) X(divu1, "divu1", z_s_t) X(madd1, "madd1", mult)           \
    X(maddu1, "maddu1", mult) X(pmfhl_lw, "pmfhl.lw", d) X(pmfhl_uw, "pmfhl.uw", d)                             \
    X(pmfhl_slw, "pmfhl.slw", d) X(pmfhl_lh, "pmfhl.lh", d) X(pmfhl_sh, "pmfhl.sh", d)                          \
    X(pmthl_lw, "pmthl.lw", s) X(psllh, "psllh", d_t_sa) X(psrlh, "psrlh", d_t_sa) X(psrah, "psrah", d_t_sa)    \
    X(psllw, "psllw", d_t_sa) X(psrlw, "psrlw", d_t_sa) X(psraw, "psraw", d_t_sa)                               \
    /* MMI0 */                                                                                                  \
    X(paddw, "paddw", d_s_t) X(psubw, "psubw", d_s_t) X(pcgtw, "pcgtw", d_s_t) X(pmaxw, "pmaxw", d_s_t)         \
    X(paddh, "paddh", d_s_t) X(psubh, "psubh", d_s_t) X(pcgth, "pcgth", d_s_t) X(pmaxh, "pmaxh", d_s_t)         \
    X(paddb, "paddb", d_s_t) X(psubb, "psubb", d_s_t) X(pcgtb, "pcgtb", d_s_t) X(paddsw, "paddsw", d_s_t)       \
    X(psubsw, "psubsw", d_s_t) X(pextlw, "pextlw", d_s_t) X(ppacw, "ppacw", d_s_t) X(paddsh, "paddsh", d_s_t)   \
    X(psubsh, "psubsh", d_s_t) X(pextlh, "pextlh", d_s_t) X(ppach, "ppach", d_s_t) X(paddsb, "paddsb", d_s_t)   \
    X(psubsb, "psubsb", d_s_t) X(pextlb, "pextlb", d_s_t) X(ppacb, "ppacb", d_s_t) X(pext5, "pext5", d_t)       \
    X(ppac5, "ppac5", d_t)                                                                                      \
    /* MMI1 */                                                                                                  \
    X(pabsw, "pabsw", d_t) X(pceqw, "pceqw", d_s_t) X(pminw, "pminw", d_s_t) X(padsbh, "padsbh", d_s_t)         \
    X(pabsh, "pabsh", d_t) X(pceqh, "pceqh", d_s_t) X(pminh, "pminh", d_s_t) X(pceqb, "pceqb", d_s_t)           \
    X(padduw, "padduw", d_s_t) X(psubuw, "psubuw", d_s_t) X(pextuw, "pextuw", d_s_t)                            \
    X(padduh, "padduh", d_s_t) X(psubuh, "psubuh", d_s_t) X(pextuh, "pextuh", d_s_t)                            \
    X(paddub, "paddub", d_s_t) X(psubub, "psubub", d_s_t) X(pextub, "pextub", d_s_t) X(qfsrv, "qfsrv", d_s_t)   \
    /* MMI2 */                                                                                                  \
    X(pmaddw, "pmaddw", d_s_t) X(psllvw, "psllvw", d_t_s) X(psrlvw, "psrlvw", d_t_s) X(pmsubw, "pmsubw", d_s_t) \
    X(pmfhi, "pmfhi", d) X(pmflo, "pmflo", d) X(pinth, "pinth", d_s_t) X(pmultw, "pmultw", d_s_t)               \
    X(pdivw, "pdivw", s_t) X(pcpyld, "pcpyld", d_s_t) X(pmaddh, "pmaddh", d_s_t) X(phmadh, "phmadh", d_s_t)     \
    X(pand, "pand", d_s_t) X(pxor, "pxor", d_s_t) X(pmsubh, "pmsubh", d_s_t) X(phmsbh, "phmsbh", d_s_t)         \
    X(pexeh, "pexeh", d_t) X(prevh, "prevh", d_t) X(pmulth, "pmulth", d_s_t) X(pdivbw, "pdivbw", s_t)           \
    X(pexew, "pexew", d_t) X(prot3w, "prot3w", d_t)                                                             \
    /* MMI3 */                                                                                                  \
    X(pmadduw, "pmadduw", d_s_t) X(psravw, "psravw", d_t_s) X(pmthi, "pmthi", s) X(pmtlo, "pmtlo", s)           \
    X(pinteh, "pinteh", d_s_t) X(pmultuw, "pmultuw", d_s_t) X(pdivuw, "pdivuw", s_t) X(pcpyud, "pcpyud", d_s_t) \
    X(por, "por", d_s_t) X(pnor, "pnor", d_s_t) X(pexch, "pexch", d_t) X(pcpyh, "pcpyh", d_t)                   \
    X(pexcw, "pexcw", d_t)                                                                                      \
    /* COP0 */                                                                                                  \
    X(mfc0, "mfc0", c0_t_d) X(mtc0, "mtc0", c0_t_d) X(bc0f, "bc0f", br) X(bc0t, "bc0t", br)                     \
    X(bc0fl, "bc0fl", br) X(bc0tl, "bc0tl", br) X(tlbr, "tlbr", none) X(tlbwi, "tlbwi", none)                   \
    X(tlbwr, "tlbwr", none) X(tlbp, "tlbp", none) X(eret, "eret", none) X(ei, "ei", none) X(di, "di", none)     \
    X(mfbpc, "mfbpc", c0_t) X(mfiab, "mfiab", c0_t) X(mfiabm, "mfiabm", c0_t) X(mfdab, "mfdab", c0_t)           \
    X(mfdabm, "mfdabm", c0_t) X(mfdvb, "mfdvb", c0_t) X(mfdvbm, "mfdvbm", c0_t) X(mtbpc, "mtbpc", c0_t)         \
    X(mtiab, "mtiab", c0_t) X(mtiabm, "mtiabm", c0_t) X(mtdab, "mtdab", c0_t) X(mtdabm, "mtdabm", c0_t)         \
    X(mtdvb, "mtdvb", c0_t) X(mtdvbm, "mtdvbm", c0_t) X(mfps, "mfps", c0_t_n) X(mfpc, "mfpc", c0_t_n)           \
    X(mtps, "mtps", c0_t_n) X(mtpc, "mtpc", c0_t_n)                                                             \
    /* COP1 */                                                                                                  \
    X(mfc1, "mfc1", c1_t_s) X(cfc1, "cfc1", c1_t_c) X(mtc1, "mtc1", c1_t_s) X(ctc1, "ctc1", c1_t_c)             \
    X(bc1f, "bc1f", br) X(bc1t, "bc1t", br) X(bc1fl, "bc1fl", br) X(bc1tl, "bc1tl", br)                         \
    X(add_s, "add.s", f_d_s_t) X(sub_s, "sub.s", f_d_s_t) X(mul_s, "mul.s", f_d_s_t)                            \
    X(div_s, "div.s", f_d_s_t) X(sqrt_s, "sqrt.s", f_d_t) X(abs_s, "abs.s", f_d_s) X(mov_s, "mov.s", f_d_s)     \
    X(neg_s, "neg.s", f_d_s) X(rsqrt_s, "rsqrt.s", f_d_s_t) X(adda_s, "adda.s", f_s_t)                          \
    X(suba_s, "suba.s", f_s_t) X(mula_s, "mula.s", f_s_t) X(madd_s, "madd.s", f_d_s_t)                          \
    X(msub_s, "msub.s", f_d_s_t) X(madda_s, "madda.s", f_s_t) X(msuba_s, "msuba.s", f_s_t)                      \
    X(cvt_w_s, "cvt.w.s", f_d_s) X(max_s, "max.s", f_d_s_t) X(min_s, "min.s", f_d_s_t) X(c_f_s, "c.f.s", f_s_t) \
    X(c_eq_s, "c.eq.s", f_s_t) X(c_lt_s, "c.lt.s", f_s_t) X(c_le_s, "c.le.s", f_s_t)                            \
    X(cvt_s_w, "cvt.s.w", f_d_s)                                                                                \
    /* COP2: moves and branches */                                                                              \
    X(qmfc2, "qmfc2", c2_t_vf) X(qmfc2_i, "qmfc2.i", c2_t_vf) X(cfc2, "cfc2", c2_t_vi)                          \
    X(cfc2_i, "cfc2.i", c2_t_vi) X(qmtc2, "qmtc2", c2_t_vf) X(qmtc2_i, "qmtc2.i", c2_t_vf)                      \
    X(ctc2, "ctc2", c2_t_vi) X(ctc2_i, "ctc2.i", c2_t_vi) X(bc2f, "bc2f", br) X(bc2t, "bc2t", br)               \
    X(bc2fl, "bc2fl", br) X(bc2tl, "bc2tl", br)                                                                 \
    /* COP2: VU0 macro mode, special1 */                                                                        \
    X(vaddx, "vaddx", v_d_s_bc) X(vaddy, "vaddy", v_d_s_bc) X(vaddz, "vaddz", v_d_s_bc)                         \
    X(vaddw, "vaddw", v_d_s_bc) X(vsubx, "vsubx", v_d_s_bc) X(vsuby, "vsuby", v_d_s_bc)                         \
    X(vsubz, "vsubz", v_d_s_bc) X(vsubw, "vsubw", v_d_s_bc) X(vmaddx, "vmaddx", v_d_s_bc)                       \
    X(vmaddy, "vmaddy", v_d_s_bc) X(vmaddz, "vmaddz", v_d_s_bc) X(vmaddw, "vmaddw", v_d_s_bc)                   \
    X(vmsubx, "vmsubx", v_d_s_bc) X(vmsuby, "vmsuby", v_d_s_bc) X(vmsubz, "vmsubz", v_d_s_bc)                   \
    X(vmsubw, "vmsubw", v_d_s_bc) X(vmaxx, "vmaxx", v_d_s_bc) X(vmaxy, "vmaxy", v_d_s_bc)                       \
    X(vmaxz, "vmaxz", v_d_s_bc) X(vmaxw, "vmaxw", v_d_s_bc) X(vminix, "vminix", v_d_s_bc)                       \
    X(vminiy, "vminiy", v_d_s_bc) X(vminiz, "vminiz", v_d_s_bc) X(vminiw, "vminiw", v_d_s_bc)                   \
    X(vmulx, "vmulx", v_d_s_bc) X(vmuly, "vmuly", v_d_s_bc) X(vmulz, "vmulz", v_d_s_bc)                         \
    X(vmulw, "vmulw", v_d_s_bc) X(vmulq, "vmulq", v_d_s_q) X(vmaxi, "vmaxi", v_d_s_i) X(vmuli, "vmuli", v_d_s_i) \
    X(vminii, "vminii", v_d_s_i) X(vaddq, "vaddq", v_d_s_q) X(vmaddq, "vmaddq", v_d_s_q)                        \
    X(vaddi, "vaddi", v_d_s_i) X(vmaddi, "vmaddi", v_d_s_i) X(vsubq, "vsubq", v_d_s_q)                          \
    X(vmsubq, "vmsubq", v_d_s_q) X(vsubi, "vsubi", v_d_s_i) X(vmsubi, "vmsubi", v_d_s_i)                        \
    X(vadd, "vadd", v_d_s_t) X(vmadd, "vmadd", v_d_s_t) X(vmul, "vmul", v_d_s_t) X(vmax, "vmax", v_d_s_t)       \
    X(vsub, "vsub", v_d_s_t) X(vmsub, "vmsub", v_d_s_t) X(vopmsub, "vopmsub", v_d_s_t)                          \
    X(vmini, "vmini", v_d_s_t) X(viadd, "viadd", v_i_d_s_t) X(visub, "visub", v_i_d_s_t)                        \
    X(viaddi, "viaddi", v_iaddi) X(viand, "viand", v_i_d_s_t) X(vior, "vior", v_i_d_s_t)                        \
    X(vcallms, "vcallms", v_callms) X(vcallmsr, "vcallmsr", v_callmsr)                                          \
    /* COP2: VU0 macro mode, special2 */                                                                        \
    X(vaddax, "vaddax", v_a_s_bc) X(vadday, "vadday", v_a_s_bc) X(vaddaz, "vaddaz", v_a_s_bc)                   \
    X(vaddaw, "vaddaw", v_a_s_bc) X(vsubax, "vsubax", v_a_s_bc) X(vsubay, "vsubay", v_a_s_bc)                   \
    X(vsubaz, "vsubaz", v_a_s_bc) X(vsubaw, "vsubaw", v_a_s_bc) X(vmaddax, "vmaddax", v_a_s_bc)                 \
    X(vmadday, "vmadday", v_a_s_bc) X(vmaddaz, "vmaddaz", v_a_s_bc) X(vmaddaw, "vmaddaw", v_a_s_bc)             \
    X(vmsubax, "vmsubax", v_a_s_bc) X(vmsubay, "vmsubay", v_a_s_bc) X(vmsubaz, "vmsubaz", v_a_s_bc)             \
    X(vmsubaw, "vmsubaw", v_a_s_bc) X(vitof0, "vitof0", v_t_s) X(vitof4, "vitof4", v_t_s)                       \
    X(vitof12, "vitof12", v_t_s) X(vitof15, "vitof15", v_t_s) X(vftoi0, "vftoi0", v_t_s)                        \
    X(vftoi4, "vftoi4", v_t_s) X(vftoi12, "vftoi12", v_t_s) X(vftoi15, "vftoi15", v_t_s)                        \
    X(vmulax, "vmulax", v_a_s_bc) X(vmulay, "vmulay", v_a_s_bc) X(vmulaz, "vmulaz", v_a_s_bc)                   \
    X(vmulaw, "vmulaw", v_a_s_bc) X(vmulaq, "vmulaq", v_a_s_q) X(vabs, "vabs", v_t_s)                           \
    X(vmulai, "vmulai", v_a_s_i) X(vclipw, "vclipw", v_clip) X(vaddaq, "vaddaq", v_a_s_q)                       \
    X(vmaddaq, "vmaddaq", v_a_s_q) X(vaddai, "vaddai", v_a_s_i) X(vmaddai, "vmaddai", v_a_s_i)                  \
    X(vsubaq, "vsubaq", v_a_s_q) X(vmsubaq, "vmsubaq", v_a_s_q) X(vsubai, "vsubai", v_a_s_i)                    \
    X(vmsubai, "vmsubai", v_a_s_i) X(vadda, "vadda", v_a_s_t) X(vmadda, "vmadda", v_a_s_t)                      \
    X(vmula, "vmula", v_a_s_t) X(vsuba, "vsuba", v_a_s_t) X(vmsuba, "vmsuba", v_a_s_t)                          \
    X(vopmula, "vopmula", v_a_s_t) X(vnop, "vnop", none) X(vmove, "vmove", v_t_s) X(vmr32, "vmr32", v_t_s)      \
    X(vlqi, "vlqi", v_lqi) X(vsqi, "vsqi", v_sqi) X(vlqd, "vlqd", v_lqd) X(vsqd, "vsqd", v_sqd)                 \
    X(vdiv, "vdiv", v_div) X(vsqrt, "vsqrt", v_sqrt) X(vrsqrt, "vrsqrt", v_div) X(vwaitq, "vwaitq", none)       \
    X(vmtir, "vmtir", v_mtir) X(vmfir, "vmfir", v_mfir) X(vilwr, "vilwr", v_ilwr) X(viswr, "viswr", v_ilwr)     \
    X(vrnext, "vrnext", v_rnext) X(vrget, "vrget", v_rnext) X(vrinit, "vrinit", v_rinit)                        \
    X(vrxor, "vrxor", v_rinit)

enum class Op : uint16_t {
    invalid,
#define QILIN_EE_ENUM(id, name, form) id,
    QILIN_EE_OPS(QILIN_EE_ENUM)
#undef QILIN_EE_ENUM
    count_
};

std::string_view mnemonic(Op op);  // "" for invalid
Form form(Op op);

struct Insn {
    uint32_t word = 0;
    Op op = Op::invalid;

    bool valid() const { return op != Op::invalid; }
    unsigned rs() const { return (word >> 21) & 31; }  // also COP2 dest's top bit lives in 21-24
    unsigned rt() const { return (word >> 16) & 31; }  // also ft
    unsigned rd() const { return (word >> 11) & 31; }  // also fs
    unsigned sa() const { return (word >> 6) & 31; }   // also fd
    unsigned funct() const { return word & 63; }
    unsigned fs() const { return rd(); }
    unsigned ft() const { return rt(); }
    unsigned fd() const { return sa(); }
    unsigned dest() const { return (word >> 21) & 15; }  // VU0: x is bit 24, w bit 21
    int32_t simm() const { return static_cast<int16_t>(word & 0xFFFF); }
    uint32_t uimm() const { return word & 0xFFFF; }
    // A branch's target (pc: the branch's own address).
    uint32_t branch_target(uint32_t pc) const { return pc + 4 + (static_cast<uint32_t>(simm()) << 2); }
    // j/jal's target.
    uint32_t jump_target(uint32_t pc) const { return ((pc + 4) & 0xF0000000u) | ((word & 0x03FFFFFFu) << 2); }
};

Insn decode(uint32_t word);

// objdump's text: "mnemonic\toperands" (a tab between, as objdump prints it),
// or ".word\t0x........" for a word that is not an instruction.
std::string disasm(const Insn& in, uint32_t pc);

// ---- properties for the analysis passes and the lifter ----
bool is_branch(Op op);         // conditional relative branches (beq.., bltz.., bc0/1/2x), incl. likely
bool is_likely(Op op);         // branch-likely: the delay slot runs only when taken
bool is_link(Op op);           // writes ra (bltzal, bgezal, ..., jal) or rd (jalr)
bool has_delay_slot(Op op);    // every branch and jump
bool is_unconditional(const Insn& in);  // j, jal, jr, jalr, b (beq x,x), bgez zero, bal
bool is_store(Op op);
bool is_load(Op op);

}  // namespace qilin::ee
