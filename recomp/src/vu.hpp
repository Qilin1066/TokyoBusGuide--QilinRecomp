// VU0/VU1 micro-instructions: the decoder and the disassembler (docs/vu.md).
//
// A micro-instruction is 64 bits, a pair: the upper word (bits 63..32, the FMAC unit: vector float arithmetic) and
// the lower word (bits 31..0: loads and stores, integer arithmetic, branches, the divider, the EFU, the flags,
// XGKICK). In memory the lower word comes first (little-endian). The upper word's top five bits are the I, E, M, D
// and T bits; with I set, the lower word is not an instruction but a float loaded into the I register (`loi`).
//
// Instruction addresses here are instruction indices (8-byte units), as MSCAL, branches and the VI link registers
// count them.
#pragma once

#include <cstdint>
#include <string>

namespace qilin::vu {

// The dest field: x is bit 3, w bit 0 (as encoded).
inline constexpr uint8_t kX = 8, kY = 4, kZ = 2, kW = 1;

enum class UOp : uint8_t {
    Invalid,
    Nop,
    Add, Sub, Madd, Msub, Max, Mini, Mul,     // fd = fs op ft / bc / i / q
    Adda, Suba, Madda, Msuba, Mula,           // acc = ...
    Opmula, Opmsub,                           // the outer product (cross product halves)
    Abs, Clip,                                // abs ft = |fs|; clipw.xyz fs, ft.w
    Itof0, Itof4, Itof12, Itof15, Ftoi0, Ftoi4, Ftoi12, Ftoi15,
};

// The second operand of an upper op.
enum class UForm : uint8_t { Vec, Bc, I, Q };

struct Upper {
    UOp op = UOp::Invalid;
    UForm form = UForm::Vec;
    uint8_t dest = 0;  // kX|kY|kZ|kW
    uint8_t bc = 0;    // broadcast component of ft: 0 x, 1 y, 2 z, 3 w
    uint8_t fd = 0, fs = 0, ft = 0;
    bool i = false, e = false, m = false, d = false, t = false;  // the flag bits of the upper word

    bool writes_acc() const;
    // The VF register written (fd for the fd forms, ft for abs/itof/ftoi), or -1 (acc, clip, nop).
    int vf_dest() const;
    bool sets_mac() const;   // writes the MAC flags and the status flag's Z/S/U/O bits
    bool sets_clip() const;
};

enum class LOp : uint8_t {
    Invalid,
    Loi,  // the I bit: the lower word is a float for I (imm holds its bits)
    Nop,  // move.0 (the assembler's nop): nothing
    // vector moves and memory
    Move, Mr32, Lq, Sq, Lqi, Lqd, Sqi, Sqd, Mfir, Mtir, Mfp, Rnext, Rget, Rinit, Rxor,
    // integer
    Ilw, Isw, Ilwr, Iswr, Iadd, Isub, Iaddi, Iand, Ior, Iaddiu, Isubiu,
    // divider and EFU
    Div, Sqrt, Rsqrt, Waitq, Esadd, Ersadd, Eleng, Erleng, Eatanxy, Eatanxz, Esum, Esqrt, Ersqrt, Ercpr, Esin, Eatan,
    Eexp, Waitp,
    // flags
    Fceq, Fcset, Fcand, Fcor, Fcget, Fseq, Fsset, Fsand, Fsor, Fmeq, Fmand, Fmor,
    // branches
    B, Bal, Jr, Jalr, Ibeq, Ibne, Ibltz, Ibgtz, Iblez, Ibgez,
    // VIF/GIF
    Xtop, Xitop, Xgkick,
};

struct Lower {
    LOp op = LOp::Invalid;
    uint8_t dest = 0;
    uint8_t ft = 0, fs = 0, fd = 0;  // VF or VI numbers by op: it = ft, is = fs, id = fd
    uint8_t fsf = 0, ftf = 0;        // field selectors (div, sqrt, rsqrt, mtir, rinit, rxor, efu)
    int32_t imm = 0;                 // imm11/imm5 sign-extended, imm12/imm15/imm24 zero-extended, loi bits

    bool is_branch() const;            // b .. ibgez
    bool is_conditional() const;       // ibeq .. ibgez
    bool writes_vi(unsigned* reg) const;  // the VI register written (0 is never reported)
    int vf_dest() const;               // the VF register written, or -1
    bool reads_flags() const;          // fsand/fseq/fsor/fmand/fmeq/fmor/fcand/fceq/fcor/fcget
    unsigned latency() const;          // div unit / EFU latency in cycles, else 0
};

struct Insn {
    uint32_t upper_word = 0, lower_word = 0;
    Upper upper;
    Lower lower;
    bool valid() const { return upper.op != UOp::Invalid && lower.op != LOp::Invalid; }
};

Upper decode_upper(uint32_t word);
Lower decode_lower(uint32_t word);
Insn decode(uint32_t lower_word, uint32_t upper_word);

// The branch target (instruction index) of b/bal/ib*: pc + 1 + imm11.
inline uint32_t branch_target(const Lower& l, uint32_t pc) { return static_cast<uint32_t>(static_cast<int32_t>(pc) + 1 + l.imm); }

// "add.xyz vf1, vf2, vf3", "nop", "loi 1.5" ...; `pc` (instruction index) resolves branch targets.
std::string disasm_upper(const Upper& u);
std::string disasm_lower(const Lower& l, uint32_t pc);
// "upper | lower" with [E] [M] [D] [T] [I] marks.
std::string disasm(const Insn& in, uint32_t pc);

}  // namespace qilin::vu
