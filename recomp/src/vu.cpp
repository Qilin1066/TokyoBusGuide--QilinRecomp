// VU micro-instruction decoder and disassembler (vu.hpp). Written from the VU's instruction set as Sony's VU
// User's Manual describes it (the fields, the opcode tables); checked by recomp/tests/vu_test.cpp.
#include "vu.hpp"

#include <bit>
#include <cstring>
#include <format>

namespace qilin::vu {

namespace {

inline uint8_t bits(uint32_t w, unsigned lo, unsigned n) { return static_cast<uint8_t>((w >> lo) & ((1u << n) - 1)); }
inline int32_t sext(uint32_t v, unsigned n) { return static_cast<int32_t>(v << (32 - n)) >> (32 - n); }

}  // namespace

Upper decode_upper(uint32_t w) {
    Upper u;
    u.i = (w >> 31) & 1, u.e = (w >> 30) & 1, u.m = (w >> 29) & 1, u.d = (w >> 28) & 1, u.t = (w >> 27) & 1;
    u.dest = bits(w, 21, 4), u.ft = bits(w, 16, 5), u.fs = bits(w, 11, 5), u.fd = bits(w, 6, 5);
    const unsigned op = w & 0x3f;
    const auto set = [&](UOp o, UForm f, uint8_t bc = 0) { u.op = o, u.form = f, u.bc = bc; };
    if (op < 0x1c) {
        static constexpr UOp kBc[7] = {UOp::Add, UOp::Sub, UOp::Madd, UOp::Msub, UOp::Max, UOp::Mini, UOp::Mul};
        set(kBc[op >> 2], UForm::Bc, static_cast<uint8_t>(op & 3));
        return u;
    }
    switch (op) {
    case 0x1c: set(UOp::Mul, UForm::Q); return u;
    case 0x1d: set(UOp::Max, UForm::I); return u;
    case 0x1e: set(UOp::Mul, UForm::I); return u;
    case 0x1f: set(UOp::Mini, UForm::I); return u;
    case 0x20: set(UOp::Add, UForm::Q); return u;
    case 0x21: set(UOp::Madd, UForm::Q); return u;
    case 0x22: set(UOp::Add, UForm::I); return u;
    case 0x23: set(UOp::Madd, UForm::I); return u;
    case 0x24: set(UOp::Sub, UForm::Q); return u;
    case 0x25: set(UOp::Msub, UForm::Q); return u;
    case 0x26: set(UOp::Sub, UForm::I); return u;
    case 0x27: set(UOp::Msub, UForm::I); return u;
    case 0x28: set(UOp::Add, UForm::Vec); return u;
    case 0x29: set(UOp::Madd, UForm::Vec); return u;
    case 0x2a: set(UOp::Mul, UForm::Vec); return u;
    case 0x2b: set(UOp::Max, UForm::Vec); return u;
    case 0x2c: set(UOp::Sub, UForm::Vec); return u;
    case 0x2d: set(UOp::Msub, UForm::Vec); return u;
    case 0x2e: set(UOp::Opmsub, UForm::Vec); return u;
    case 0x2f: set(UOp::Mini, UForm::Vec); return u;
    default: break;
    }
    if (op < 0x3c) return u;  // 0x30..0x3b: undefined
    // The 11-bit forms: bits 10..6 extend the opcode; no fd.
    const unsigned op11 = w & 0x7ff;
    const uint8_t bc = static_cast<uint8_t>(op11 & 3);
    u.fd = 0;
    switch (op11 >> 2) {
    case 0x03c >> 2: set(UOp::Adda, UForm::Bc, bc); return u;
    case 0x07c >> 2: set(UOp::Suba, UForm::Bc, bc); return u;
    case 0x0bc >> 2: set(UOp::Madda, UForm::Bc, bc); return u;
    case 0x0fc >> 2: set(UOp::Msuba, UForm::Bc, bc); return u;
    case 0x13c >> 2: {
        static constexpr UOp k[4] = {UOp::Itof0, UOp::Itof4, UOp::Itof12, UOp::Itof15};
        set(k[bc], UForm::Vec);
        return u;
    }
    case 0x17c >> 2: {
        static constexpr UOp k[4] = {UOp::Ftoi0, UOp::Ftoi4, UOp::Ftoi12, UOp::Ftoi15};
        set(k[bc], UForm::Vec);
        return u;
    }
    case 0x1bc >> 2: set(UOp::Mula, UForm::Bc, bc); return u;
    default: break;
    }
    switch (op11) {
    case 0x1fc: set(UOp::Mula, UForm::Q); return u;
    case 0x1fd: set(UOp::Abs, UForm::Vec); return u;
    case 0x1fe: set(UOp::Mula, UForm::I); return u;
    case 0x1ff: set(UOp::Clip, UForm::Vec); return u;
    case 0x23c: set(UOp::Adda, UForm::Q); return u;
    case 0x23d: set(UOp::Madda, UForm::Q); return u;
    case 0x23e: set(UOp::Adda, UForm::I); return u;
    case 0x23f: set(UOp::Madda, UForm::I); return u;
    case 0x27c: set(UOp::Suba, UForm::Q); return u;
    case 0x27d: set(UOp::Msuba, UForm::Q); return u;
    case 0x27e: set(UOp::Suba, UForm::I); return u;
    case 0x27f: set(UOp::Msuba, UForm::I); return u;
    case 0x2bc: set(UOp::Adda, UForm::Vec); return u;
    case 0x2bd: set(UOp::Madda, UForm::Vec); return u;
    case 0x2be: set(UOp::Mula, UForm::Vec); return u;
    case 0x2fc: set(UOp::Suba, UForm::Vec); return u;
    case 0x2fd: set(UOp::Msuba, UForm::Vec); return u;
    case 0x2fe: set(UOp::Opmula, UForm::Vec); return u;
    case 0x2ff: set(UOp::Nop, UForm::Vec); return u;
    default: return u;
    }
}

Lower decode_lower(uint32_t w) {
    Lower l;
    l.dest = bits(w, 21, 4), l.ft = bits(w, 16, 5), l.fs = bits(w, 11, 5), l.fd = bits(w, 6, 5);
    l.fsf = bits(w, 21, 2), l.ftf = bits(w, 23, 2);
    const unsigned op7 = w >> 25;
    const int32_t imm11 = sext(w & 0x7ff, 11);
    switch (op7) {
    case 0x00: l.op = LOp::Lq, l.imm = imm11; return l;
    case 0x01: l.op = LOp::Sq, l.imm = imm11; return l;
    case 0x04: l.op = LOp::Ilw, l.imm = imm11; return l;
    case 0x05: l.op = LOp::Isw, l.imm = imm11; return l;
    case 0x08: l.op = LOp::Iaddiu, l.imm = static_cast<int32_t>(((w >> 10) & 0x7800) | (w & 0x7ff)); return l;
    case 0x09: l.op = LOp::Isubiu, l.imm = static_cast<int32_t>(((w >> 10) & 0x7800) | (w & 0x7ff)); return l;
    case 0x10: l.op = LOp::Fceq, l.imm = static_cast<int32_t>(w & 0xffffff); return l;
    case 0x11: l.op = LOp::Fcset, l.imm = static_cast<int32_t>(w & 0xffffff); return l;
    case 0x12: l.op = LOp::Fcand, l.imm = static_cast<int32_t>(w & 0xffffff); return l;
    case 0x13: l.op = LOp::Fcor, l.imm = static_cast<int32_t>(w & 0xffffff); return l;
    case 0x14: l.op = LOp::Fseq, l.imm = static_cast<int32_t>(((w >> 10) & 0x800) | (w & 0x7ff)); return l;
    case 0x15: l.op = LOp::Fsset, l.imm = static_cast<int32_t>(((w >> 10) & 0x800) | (w & 0x7ff)); return l;
    case 0x16: l.op = LOp::Fsand, l.imm = static_cast<int32_t>(((w >> 10) & 0x800) | (w & 0x7ff)); return l;
    case 0x17: l.op = LOp::Fsor, l.imm = static_cast<int32_t>(((w >> 10) & 0x800) | (w & 0x7ff)); return l;
    case 0x18: l.op = LOp::Fmeq; return l;
    case 0x1a: l.op = LOp::Fmand; return l;
    case 0x1b: l.op = LOp::Fmor; return l;
    case 0x1c: l.op = LOp::Fcget; return l;
    case 0x20: l.op = LOp::B, l.imm = imm11; return l;
    case 0x21: l.op = LOp::Bal, l.imm = imm11; return l;
    case 0x24: l.op = LOp::Jr; return l;
    case 0x25: l.op = LOp::Jalr; return l;
    case 0x28: l.op = LOp::Ibeq, l.imm = imm11; return l;
    case 0x29: l.op = LOp::Ibne, l.imm = imm11; return l;
    case 0x2c: l.op = LOp::Ibltz, l.imm = imm11; return l;
    case 0x2d: l.op = LOp::Ibgtz, l.imm = imm11; return l;
    case 0x2e: l.op = LOp::Iblez, l.imm = imm11; return l;
    case 0x2f: l.op = LOp::Ibgez, l.imm = imm11; return l;
    case 0x40: break;
    default: return l;
    }
    const unsigned op6 = w & 0x3f;
    switch (op6) {
    case 0x30: l.op = LOp::Iadd; return l;
    case 0x31: l.op = LOp::Isub; return l;
    case 0x32: l.op = LOp::Iaddi, l.imm = sext(l.fd, 5); return l;
    case 0x34: l.op = LOp::Iand; return l;
    case 0x35: l.op = LOp::Ior; return l;
    default: break;
    }
    if (op6 < 0x3c) return l;
    switch (w & 0x7ff) {
    case 0x33c: l.op = l.dest == 0 ? LOp::Nop : LOp::Move; return l;
    case 0x33d: l.op = LOp::Mr32; return l;
    case 0x37c: l.op = LOp::Lqi; return l;
    case 0x37d: l.op = LOp::Sqi; return l;
    case 0x37e: l.op = LOp::Lqd; return l;
    case 0x37f: l.op = LOp::Sqd; return l;
    case 0x3bc: l.op = LOp::Div; return l;
    case 0x3bd: l.op = LOp::Sqrt; return l;
    case 0x3be: l.op = LOp::Rsqrt; return l;
    case 0x3bf: l.op = LOp::Waitq; return l;
    case 0x3fc: l.op = LOp::Mtir; return l;
    case 0x3fd: l.op = LOp::Mfir; return l;
    case 0x3fe: l.op = LOp::Ilwr; return l;
    case 0x3ff: l.op = LOp::Iswr; return l;
    case 0x43c: l.op = LOp::Rnext; return l;
    case 0x43d: l.op = LOp::Rget; return l;
    case 0x43e: l.op = LOp::Rinit; return l;
    case 0x43f: l.op = LOp::Rxor; return l;
    case 0x67c: l.op = LOp::Mfp; return l;
    case 0x6bc: l.op = LOp::Xtop; return l;
    case 0x6bd: l.op = LOp::Xitop; return l;
    case 0x6fc: l.op = LOp::Xgkick; return l;
    case 0x73c: l.op = LOp::Esadd; return l;
    case 0x73d: l.op = LOp::Ersadd; return l;
    case 0x73e: l.op = LOp::Eleng; return l;
    case 0x73f: l.op = LOp::Erleng; return l;
    case 0x77c: l.op = LOp::Eatanxy; return l;
    case 0x77d: l.op = LOp::Eatanxz; return l;
    case 0x77e: l.op = LOp::Esum; return l;
    case 0x7bc: l.op = LOp::Esqrt; return l;
    case 0x7bd: l.op = LOp::Ersqrt; return l;
    case 0x7be: l.op = LOp::Ercpr; return l;
    case 0x7bf: l.op = LOp::Waitp; return l;
    case 0x7fc: l.op = LOp::Esin; return l;
    case 0x7fd: l.op = LOp::Eatan; return l;
    case 0x7fe: l.op = LOp::Eexp; return l;
    default: return l;
    }
}

Insn decode(uint32_t lower_word, uint32_t upper_word) {
    Insn in;
    in.lower_word = lower_word, in.upper_word = upper_word;
    in.upper = decode_upper(upper_word);
    if (in.upper.i) {
        in.lower.op = LOp::Loi;
        in.lower.imm = static_cast<int32_t>(lower_word);
    } else {
        in.lower = decode_lower(lower_word);
    }
    return in;
}

// ---------------------------------------------------------------- properties

bool Upper::writes_acc() const {
    switch (op) {
    case UOp::Adda: case UOp::Suba: case UOp::Madda: case UOp::Msuba: case UOp::Mula: case UOp::Opmula: return true;
    default: return false;
    }
}

int Upper::vf_dest() const {
    switch (op) {
    case UOp::Add: case UOp::Sub: case UOp::Madd: case UOp::Msub: case UOp::Max: case UOp::Mini: case UOp::Mul:
    case UOp::Opmsub:
        return dest ? fd : -1;
    case UOp::Abs: case UOp::Itof0: case UOp::Itof4: case UOp::Itof12: case UOp::Itof15: case UOp::Ftoi0:
    case UOp::Ftoi4: case UOp::Ftoi12: case UOp::Ftoi15:
        return dest ? ft : -1;
    default: return -1;
    }
}

bool Upper::sets_mac() const {
    switch (op) {
    case UOp::Add: case UOp::Sub: case UOp::Madd: case UOp::Msub: case UOp::Mul: case UOp::Opmsub: case UOp::Adda:
    case UOp::Suba: case UOp::Madda: case UOp::Msuba: case UOp::Mula: case UOp::Opmula:
        return true;
    default: return false;
    }
}

bool Upper::sets_clip() const { return op == UOp::Clip; }

bool Lower::is_branch() const { return op >= LOp::B && op <= LOp::Ibgez; }
bool Lower::is_conditional() const { return op >= LOp::Ibeq && op <= LOp::Ibgez; }

bool Lower::writes_vi(unsigned* reg) const {
    unsigned r = 0;
    switch (op) {
    case LOp::Iadd: case LOp::Isub: case LOp::Iand: case LOp::Ior: r = fd; break;
    case LOp::Iaddi: case LOp::Iaddiu: case LOp::Isubiu: case LOp::Ilw: case LOp::Ilwr: case LOp::Mtir:
    case LOp::Fsand: case LOp::Fseq: case LOp::Fsor: case LOp::Fmand: case LOp::Fmeq: case LOp::Fmor: case LOp::Fcget:
    case LOp::Bal: case LOp::Jalr: case LOp::Xtop: case LOp::Xitop:
        r = ft;
        break;
    case LOp::Fcand: case LOp::Fceq: case LOp::Fcor: r = 1; break;
    case LOp::Lqi: case LOp::Lqd: r = fs; break;  // the post-increment / pre-decrement of is
    case LOp::Sqi: case LOp::Sqd: r = ft; break;  // of it
    default: return false;
    }
    if (r == 0) return false;
    if (reg) *reg = r;
    return true;
}

int Lower::vf_dest() const {
    switch (op) {
    case LOp::Move: case LOp::Mr32: case LOp::Lq: case LOp::Lqi: case LOp::Lqd: case LOp::Mfir: case LOp::Mfp:
    case LOp::Rnext: case LOp::Rget:
        return dest && ft ? ft : -1;
    default: return -1;
    }
}

bool Lower::reads_flags() const {
    switch (op) {
    case LOp::Fsand: case LOp::Fseq: case LOp::Fsor: case LOp::Fmand: case LOp::Fmeq: case LOp::Fmor:
    case LOp::Fcand: case LOp::Fceq: case LOp::Fcor: case LOp::Fcget:
        return true;
    default: return false;
    }
}

unsigned Lower::latency() const {
    switch (op) {
    case LOp::Div: case LOp::Sqrt: return 7;
    case LOp::Rsqrt: return 13;
    case LOp::Esadd: return 11;
    case LOp::Ersadd: case LOp::Eleng: case LOp::Ersqrt: return 18;
    case LOp::Erleng: return 24;
    case LOp::Eatanxy: case LOp::Eatanxz: case LOp::Eatan: return 54;
    case LOp::Esum: case LOp::Esqrt: case LOp::Ercpr: return 12;
    case LOp::Esin: return 29;
    case LOp::Eexp: return 44;
    default: return 0;
    }
}

// ---------------------------------------------------------------- disassembly

namespace {

std::string dest_str(uint8_t d) {
    std::string s;
    if (d & kX) s += 'x';
    if (d & kY) s += 'y';
    if (d & kZ) s += 'z';
    if (d & kW) s += 'w';
    return s;
}
constexpr char kField[4] = {'x', 'y', 'z', 'w'};

const char* uname(UOp op) {
    switch (op) {
    case UOp::Add: return "add";
    case UOp::Sub: return "sub";
    case UOp::Madd: return "madd";
    case UOp::Msub: return "msub";
    case UOp::Max: return "max";
    case UOp::Mini: return "mini";
    case UOp::Mul: return "mul";
    case UOp::Adda: return "adda";
    case UOp::Suba: return "suba";
    case UOp::Madda: return "madda";
    case UOp::Msuba: return "msuba";
    case UOp::Mula: return "mula";
    case UOp::Opmula: return "opmula";
    case UOp::Opmsub: return "opmsub";
    case UOp::Abs: return "abs";
    case UOp::Clip: return "clipw";
    case UOp::Itof0: return "itof0";
    case UOp::Itof4: return "itof4";
    case UOp::Itof12: return "itof12";
    case UOp::Itof15: return "itof15";
    case UOp::Ftoi0: return "ftoi0";
    case UOp::Ftoi4: return "ftoi4";
    case UOp::Ftoi12: return "ftoi12";
    case UOp::Ftoi15: return "ftoi15";
    case UOp::Nop: return "nop";
    case UOp::Invalid: break;
    }
    return "?";
}

}  // namespace

std::string disasm_upper(const Upper& u) {
    if (u.op == UOp::Invalid) return "(invalid upper)";
    if (u.op == UOp::Nop) return "nop";
    const std::string d = dest_str(u.dest);
    switch (u.op) {
    case UOp::Abs: case UOp::Itof0: case UOp::Itof4: case UOp::Itof12: case UOp::Itof15: case UOp::Ftoi0:
    case UOp::Ftoi4: case UOp::Ftoi12: case UOp::Ftoi15:
        return std::format("{}.{} vf{}, vf{}", uname(u.op), d, u.ft, u.fs);
    case UOp::Clip: return std::format("clipw.xyz vf{}, vf{}w", u.fs, u.ft);
    case UOp::Opmula: return std::format("opmula.xyz acc, vf{}, vf{}", u.fs, u.ft);
    case UOp::Opmsub: return std::format("opmsub.xyz vf{}, vf{}, vf{}", u.fd, u.fs, u.ft);
    default: break;
    }
    const std::string dst = u.writes_acc() ? std::string("acc") : std::format("vf{}", u.fd);
    switch (u.form) {
    case UForm::Vec: return std::format("{}.{} {}, vf{}, vf{}", uname(u.op), d, dst, u.fs, u.ft);
    case UForm::Bc:
        return std::format("{}{}.{} {}, vf{}, vf{}{}", uname(u.op), kField[u.bc], d, dst, u.fs, u.ft, kField[u.bc]);
    case UForm::I: return std::format("{}i.{} {}, vf{}, i", uname(u.op), d, dst, u.fs);
    case UForm::Q: return std::format("{}q.{} {}, vf{}, q", uname(u.op), d, dst, u.fs);
    }
    return "?";
}

std::string disasm_lower(const Lower& l, uint32_t pc) {
    const std::string d = dest_str(l.dest);
    const auto target = [&] { return std::format("0x{:04x}", branch_target(l, pc) * 8); };
    switch (l.op) {
    case LOp::Invalid: return "(invalid lower)";
    case LOp::Loi: {
        float f;
        const uint32_t v = static_cast<uint32_t>(l.imm);
        std::memcpy(&f, &v, 4);
        return std::format("loi 0x{:08x} ({})", v, f);
    }
    case LOp::Nop: return "nop";
    case LOp::Move: return std::format("move.{} vf{}, vf{}", d, l.ft, l.fs);
    case LOp::Mr32: return std::format("mr32.{} vf{}, vf{}", d, l.ft, l.fs);
    case LOp::Lq: return std::format("lq.{} vf{}, {}(vi{})", d, l.ft, l.imm, l.fs);
    case LOp::Sq: return std::format("sq.{} vf{}, {}(vi{})", d, l.fs, l.imm, l.ft);
    case LOp::Lqi: return std::format("lqi.{} vf{}, (vi{}++)", d, l.ft, l.fs);
    case LOp::Lqd: return std::format("lqd.{} vf{}, (--vi{})", d, l.ft, l.fs);
    case LOp::Sqi: return std::format("sqi.{} vf{}, (vi{}++)", d, l.fs, l.ft);
    case LOp::Sqd: return std::format("sqd.{} vf{}, (--vi{})", d, l.fs, l.ft);
    case LOp::Mfir: return std::format("mfir.{} vf{}, vi{}", d, l.ft, l.fs);
    case LOp::Mtir: return std::format("mtir vi{}, vf{}{}", l.ft, l.fs, kField[l.fsf]);
    case LOp::Mfp: return std::format("mfp.{} vf{}, p", d, l.ft);
    case LOp::Rnext: return std::format("rnext.{} vf{}, r", d, l.ft);
    case LOp::Rget: return std::format("rget.{} vf{}, r", d, l.ft);
    case LOp::Rinit: return std::format("rinit r, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Rxor: return std::format("rxor r, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Ilw: return std::format("ilw.{} vi{}, {}(vi{})", d, l.ft, l.imm, l.fs);
    case LOp::Isw: return std::format("isw.{} vi{}, {}(vi{})", d, l.ft, l.imm, l.fs);
    case LOp::Ilwr: return std::format("ilwr.{} vi{}, (vi{})", d, l.ft, l.fs);
    case LOp::Iswr: return std::format("iswr.{} vi{}, (vi{})", d, l.ft, l.fs);
    case LOp::Iadd: return std::format("iadd vi{}, vi{}, vi{}", l.fd, l.fs, l.ft);
    case LOp::Isub: return std::format("isub vi{}, vi{}, vi{}", l.fd, l.fs, l.ft);
    case LOp::Iaddi: return std::format("iaddi vi{}, vi{}, {}", l.ft, l.fs, l.imm);
    case LOp::Iand: return std::format("iand vi{}, vi{}, vi{}", l.fd, l.fs, l.ft);
    case LOp::Ior: return std::format("ior vi{}, vi{}, vi{}", l.fd, l.fs, l.ft);
    case LOp::Iaddiu: return std::format("iaddiu vi{}, vi{}, 0x{:x}", l.ft, l.fs, l.imm);
    case LOp::Isubiu: return std::format("isubiu vi{}, vi{}, 0x{:x}", l.ft, l.fs, l.imm);
    case LOp::Div: return std::format("div q, vf{}{}, vf{}{}", l.fs, kField[l.fsf], l.ft, kField[l.ftf]);
    case LOp::Sqrt: return std::format("sqrt q, vf{}{}", l.ft, kField[l.ftf]);
    case LOp::Rsqrt: return std::format("rsqrt q, vf{}{}, vf{}{}", l.fs, kField[l.fsf], l.ft, kField[l.ftf]);
    case LOp::Waitq: return "waitq";
    case LOp::Waitp: return "waitp";
    case LOp::Esadd: return std::format("esadd p, vf{}", l.fs);
    case LOp::Ersadd: return std::format("ersadd p, vf{}", l.fs);
    case LOp::Eleng: return std::format("eleng p, vf{}", l.fs);
    case LOp::Erleng: return std::format("erleng p, vf{}", l.fs);
    case LOp::Eatanxy: return std::format("eatanxy p, vf{}", l.fs);
    case LOp::Eatanxz: return std::format("eatanxz p, vf{}", l.fs);
    case LOp::Esum: return std::format("esum p, vf{}", l.fs);
    case LOp::Esqrt: return std::format("esqrt p, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Ersqrt: return std::format("ersqrt p, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Ercpr: return std::format("ercpr p, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Esin: return std::format("esin p, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Eatan: return std::format("eatan p, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Eexp: return std::format("eexp p, vf{}{}", l.fs, kField[l.fsf]);
    case LOp::Fceq: return std::format("fceq vi1, 0x{:06x}", l.imm);
    case LOp::Fcset: return std::format("fcset 0x{:06x}", l.imm);
    case LOp::Fcand: return std::format("fcand vi1, 0x{:06x}", l.imm);
    case LOp::Fcor: return std::format("fcor vi1, 0x{:06x}", l.imm);
    case LOp::Fcget: return std::format("fcget vi{}", l.ft);
    case LOp::Fseq: return std::format("fseq vi{}, 0x{:03x}", l.ft, l.imm);
    case LOp::Fsset: return std::format("fsset 0x{:03x}", l.imm);
    case LOp::Fsand: return std::format("fsand vi{}, 0x{:03x}", l.ft, l.imm);
    case LOp::Fsor: return std::format("fsor vi{}, 0x{:03x}", l.ft, l.imm);
    case LOp::Fmeq: return std::format("fmeq vi{}, vi{}", l.ft, l.fs);
    case LOp::Fmand: return std::format("fmand vi{}, vi{}", l.ft, l.fs);
    case LOp::Fmor: return std::format("fmor vi{}, vi{}", l.ft, l.fs);
    case LOp::B: return "b " + target();
    case LOp::Bal: return std::format("bal vi{}, {}", l.ft, target());
    case LOp::Jr: return std::format("jr vi{}", l.fs);
    case LOp::Jalr: return std::format("jalr vi{}, vi{}", l.ft, l.fs);
    case LOp::Ibeq: return std::format("ibeq vi{}, vi{}, {}", l.ft, l.fs, target());
    case LOp::Ibne: return std::format("ibne vi{}, vi{}, {}", l.ft, l.fs, target());
    case LOp::Ibltz: return std::format("ibltz vi{}, {}", l.fs, target());
    case LOp::Ibgtz: return std::format("ibgtz vi{}, {}", l.fs, target());
    case LOp::Iblez: return std::format("iblez vi{}, {}", l.fs, target());
    case LOp::Ibgez: return std::format("ibgez vi{}, {}", l.fs, target());
    case LOp::Xtop: return std::format("xtop vi{}", l.ft);
    case LOp::Xitop: return std::format("xitop vi{}", l.ft);
    case LOp::Xgkick: return std::format("xgkick vi{}", l.fs);
    }
    return "?";
}

std::string disasm(const Insn& in, uint32_t pc) {
    std::string s = disasm_upper(in.upper);
    if (in.upper.e) s += " [E]";
    if (in.upper.m) s += " [M]";
    if (in.upper.d) s += " [D]";
    if (in.upper.t) s += " [T]";
    if (s.size() < 36) s.resize(36, ' ');
    return s + " | " + disasm_lower(in.lower, pc);
}

}  // namespace qilin::vu
