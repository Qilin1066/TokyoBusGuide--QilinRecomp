// The VU microprogram translator (vu_lift.hpp; docs/vu.md, "Translation" and "Timing").
#include "vu_lift.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
#include <stdexcept>

#include "qilin/rt/vu.hpp"

namespace qilin {

using namespace vu;

uint64_t VuProgram::hash() const {
    return rt::vu::program_hash(load, reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4);
}

std::string vu_fn_name(unsigned unit, uint64_t hash) { return std::format("vu{}_{:016x}", unit, hash); }

namespace {

constexpr unsigned kFmacLatency = 4;

// Fields (x = 8 .. w = 1) of a single-field selector (0 = x .. 3 = w).
constexpr uint8_t field_bit(unsigned f) { return static_cast<uint8_t>(8u >> f); }

struct Src {
    unsigned reg;
    uint8_t fields;
};

// The VF registers and fields an instruction reads (for stalls).
void vf_sources(const Insn& in, std::vector<Src>& out) {
    const Upper& u = in.upper;
    switch (u.op) {
    case UOp::Invalid: case UOp::Nop: break;
    case UOp::Opmula: case UOp::Opmsub: out.push_back({u.fs, 0xe}), out.push_back({u.ft, 0xe}); break;
    case UOp::Clip: out.push_back({u.fs, 0xe}), out.push_back({u.ft, 1}); break;
    case UOp::Abs: case UOp::Itof0: case UOp::Itof4: case UOp::Itof12: case UOp::Itof15: case UOp::Ftoi0:
    case UOp::Ftoi4: case UOp::Ftoi12: case UOp::Ftoi15:
        out.push_back({u.fs, u.dest});
        break;
    default:
        out.push_back({u.fs, u.dest});
        if (u.form == UForm::Vec) out.push_back({u.ft, u.dest});
        if (u.form == UForm::Bc) out.push_back({u.ft, field_bit(u.bc)});
        break;
    }
    const Lower& l = in.lower;
    switch (l.op) {
    case LOp::Sq: case LOp::Sqi: case LOp::Sqd: case LOp::Move: out.push_back({l.fs, l.dest}); break;
    case LOp::Mr32: out.push_back({l.fs, 0xf}); break;
    case LOp::Mtir: case LOp::Rinit: case LOp::Rxor: case LOp::Esqrt: case LOp::Ersqrt: case LOp::Ercpr:
    case LOp::Esin: case LOp::Eatan: case LOp::Eexp:
        out.push_back({l.fs, field_bit(l.fsf)});
        break;
    case LOp::Div: case LOp::Rsqrt: out.push_back({l.fs, field_bit(l.fsf)}), out.push_back({l.ft, field_bit(l.ftf)}); break;
    case LOp::Sqrt: out.push_back({l.ft, field_bit(l.ftf)}); break;
    case LOp::Esadd: case LOp::Ersadd: case LOp::Eleng: case LOp::Erleng: out.push_back({l.fs, 0xe}); break;
    case LOp::Eatanxy: out.push_back({l.fs, 0xc}); break;
    case LOp::Eatanxz: out.push_back({l.fs, 0xa}); break;
    case LOp::Esum: out.push_back({l.fs, 0xf}); break;
    default: break;
    }
}

// The VI registers a branch reads.
std::vector<unsigned> branch_vi(const Lower& l) {
    switch (l.op) {
    case LOp::Ibeq: case LOp::Ibne: return {l.ft, l.fs};
    case LOp::Ibltz: case LOp::Ibgtz: case LOp::Iblez: case LOp::Ibgez: case LOp::Jr: case LOp::Jalr: return {l.fs};
    default: return {};
    }
}

bool is_efu(LOp op) { return op >= LOp::Esadd && op <= LOp::Eexp; }
bool is_div(LOp op) { return op == LOp::Div || op == LOp::Sqrt || op == LOp::Rsqrt; }

enum class FlagKind { Mac, Status, Clip };

const char* flag_field(FlagKind k) { return k == FlagKind::Mac ? "mac" : k == FlagKind::Status ? "status" : "clip"; }

std::string hex4(uint32_t v) { return std::format("{:04x}", v); }

std::string dmask(uint8_t d) { return std::format("0x{:x}", d); }

class Lifter {
public:
    Lifter(const VuProgram& p, const VuLiftOptions& o) : p_(p), o_(o) {
        n_ = p.size();
        mask_ = p.unit ? 0x7ffu : 0x1ffu;
        hash_ = p.hash();
        insns_.reserve(n_);
        for (uint32_t k = 0; k < n_; ++k) insns_.push_back(decode(p.words[2 * k], p.words[2 * k + 1]));
    }

    VuLifted run() {
        VuLifted out;
        out.name = vu_fn_name(p_.unit, hash_);
        find_leaders();
        out.entries.assign(leaders_.begin(), leaders_.end());
        for (const auto& [site, targets] : p_.patched_branches) out.patched.push_back(site);
        stats_.instructions = n_;
        stats_.entries = static_cast<uint32_t>(leaders_.size());
        std::string& c = code_;
        c += std::format("// VU{} program, load 0x{:04x}, {} instructions, {} entries.\n", p_.unit, p_.load, n_,
                         leaders_.size());
        c += std::format("void {}(qilin::rt::vu::Vu& vu, uint32_t start) {{\n", out.name);
        c += "    using namespace qilin::rt::vu;\n";
        const bool jumps = !p_.patched_branches.empty() ||
                           std::any_of(insns_.begin(), insns_.end(),
                                       [](const Insn& in) { return in.lower.op == LOp::Jr || in.lower.op == LOp::Jalr; });
        c += jumps ? "dispatch:\n    switch (start) {\n" : "    switch (start) {\n";
        for (uint32_t a : leaders_) c += std::format("    case 0x{}: goto L_{};\n", hex4(a), hex4(a));
        c += std::format("    default: unknown_entry(vu, 0x{:016x}ull, start);\n    }}\n", hash_);
        for (uint32_t a : leaders_) block(a);
        c += "}\n";
        out.code = std::move(code_);
        stats_.blocks = static_cast<uint32_t>(leaders_.size());
        out.stats = stats_;
        return out;
    }

private:
    const VuProgram& p_;
    const VuLiftOptions& o_;
    uint32_t n_ = 0;
    uint32_t mask_ = 0x7ff;  // micro memory in instructions, less one (branches wrap)
    uint64_t hash_ = 0;
    std::vector<Insn> insns_;
    std::set<uint32_t> leaders_;  // absolute
    std::string code_;
    VuLiftStats stats_;

    bool inside(uint32_t a) const { return a >= p_.load && a < p_.load + n_; }
    const Insn& at(uint32_t a) const { return insns_[a - p_.load]; }

    void find_leaders() {
        leaders_.insert(p_.load);
        for (uint32_t a : p_.extra_entries)
            if (inside(a)) leaders_.insert(a);
        for (const auto& [site, targets] : p_.patched_branches) {
            if (!inside(site) || at(site).lower.op != LOp::B)
                throw std::runtime_error(std::format("VU program {:016x}: the patched branch at 0x{:04x} is not a B", hash_, site));
            for (uint32_t t : targets)
                if (inside(t & mask_)) leaders_.insert(t & mask_);
        }
        for (uint32_t k = 0; k < n_; ++k) {
            const uint32_t a = p_.load + k;
            const Insn& in = insns_[k];
            if (o_.all_entries) leaders_.insert(a);
            if (in.upper.e && inside(a + 2)) leaders_.insert(a + 2);
            if (in.lower.is_branch()) {
                if (inside(a + 2)) leaders_.insert(a + 2);
                if (in.lower.op != LOp::Jr && in.lower.op != LOp::Jalr) {
                    const uint32_t t = branch_target(in.lower, a) & mask_;
                    if (inside(t)) leaders_.insert(t);
                }
            }
        }
    }

    std::string target_jump(uint32_t t) const {
        if (inside(t) && leaders_.count(t)) return std::format("goto L_{};", hex4(t));
        return std::format("unknown_entry(vu, 0x{:016x}ull, 0x{});", hash_, hex4(t));
    }

    // ---------------------------------------------------------------- one block

    enum class End { Branch, Stop, Fall, OffEnd, Bad };

    struct Plan {
        std::vector<uint32_t> path;  // absolute addresses
        std::vector<uint32_t> cycle;
        End end = End::Fall;
        std::string bad;  // End::Bad: why
        // before path[j]: lines to emit
        std::map<size_t, std::vector<std::string>> before;
        // what flag reads and branches read
        std::map<size_t, std::string> mac_src, status_src, clip_src;
        std::map<std::pair<size_t, unsigned>, std::string> vi_src;
        std::vector<std::string> decls;
        std::map<size_t, std::string> q_var, p_var;  // div/efu at j: its local
    };

    void plan_block(uint32_t start, Plan& pl) {
        // The path: from start to the block's end.
        uint32_t a = start;
        for (;;) {
            if (!inside(a)) {
                pl.end = End::OffEnd;
                return finish_plan(pl);
            }
            if (a != start && leaders_.count(a)) {
                pl.end = End::Fall;
                return finish_plan(pl);
            }
            const Insn& in = at(a);
            pl.path.push_back(a);
            if (in.lower.is_branch() || in.upper.e) {
                if (in.lower.is_branch() && in.upper.e) {
                    pl.end = End::Bad, pl.bad = "a branch with the E bit";
                    return finish_plan(pl);
                }
                if (!inside(a + 1)) {
                    pl.end = End::OffEnd;
                    return finish_plan(pl);
                }
                const Insn& slot = at(a + 1);
                pl.path.push_back(a + 1);
                if (slot.lower.is_branch()) {
                    pl.end = End::Bad, pl.bad = "a branch in a delay slot";
                } else if (slot.upper.e) {
                    pl.end = End::Bad, pl.bad = "the E bit in a delay slot";
                } else {
                    pl.end = in.upper.e ? End::Stop : End::Branch;
                }
                return finish_plan(pl);
            }
            ++a;
        }
    }

    void finish_plan(Plan& pl) {
        // Issue cycles.
        std::array<std::array<uint32_t, 4>, 32> ready{};
        uint32_t q_done = 0, p_done = 0, t = 0;
        struct FlagWrite {
            size_t j;
            uint32_t cycle;
            FlagKind kind;
        };
        std::vector<FlagWrite> writes;
        struct Pending {
            size_t j;
            uint32_t done;
            bool live;
        } q{0, 0, false}, pp{0, 0, false};
        std::vector<Src> srcs;
        pl.cycle.resize(pl.path.size());
        for (size_t j = 0; j < pl.path.size(); ++j) {
            const Insn& in = at(pl.path[j]);
            if (j) t = pl.cycle[j - 1] + 1;
            srcs.clear();
            vf_sources(in, srcs);
            for (const Src& s : srcs) {
                if (s.reg == 0) continue;
                for (unsigned f = 0; f < 4; ++f)
                    if (s.fields & field_bit(f)) t = std::max(t, ready[s.reg][f]);
            }
            const LOp lop = in.lower.op;
            if (lop == LOp::Waitq || is_div(lop)) t = std::max(t, q_done);
            if (lop == LOp::Waitp || is_efu(lop)) t = std::max(t, p_done);
            pl.cycle[j] = t;
            // Q and P land before the first instruction issued at or after their completion.
            if (q.live && t >= q.done) {
                pl.before[j].push_back(std::format("op::commit_q(vu, {});", pl.q_var[q.j]));
                q.live = false;
            }
            if (pp.live && t >= pp.done) {
                pl.before[j].push_back(std::format("vu.p = {};", pl.p_var[pp.j]));
                pp.live = false;
            }
            if (q.live && in.upper.form == UForm::Q && in.upper.op != UOp::Invalid) ++stats_.early_q_reads;
            if (pp.live && lop == LOp::Mfp) ++stats_.early_q_reads;
            // Flag reads: the value before the earliest write still in flight (this instruction's own included).
            if (in.lower.reads_flags()) {
                FlagKind k = FlagKind::Mac;
                switch (lop) {
                case LOp::Fsand: case LOp::Fseq: case LOp::Fsor: k = FlagKind::Status; break;
                case LOp::Fcand: case LOp::Fceq: case LOp::Fcor: case LOp::Fcget: k = FlagKind::Clip; break;
                default: break;
                }
                std::vector<FlagWrite> all = writes;
                if (k == FlagKind::Clip ? in.upper.sets_clip() : in.upper.sets_mac()) all.push_back({j, t, k});
                std::string src = std::format("vu.{}", flag_field(k));
                for (const FlagWrite& w : all) {
                    const bool kind_ok = k == FlagKind::Clip ? w.kind == FlagKind::Clip : w.kind != FlagKind::Clip;
                    if (!kind_ok || w.cycle + kFmacLatency <= t) continue;
                    const std::string var = std::format("f{}_{}", w.j, flag_field(k));
                    if (std::find(pl.decls.begin(), pl.decls.end(), "uint32_t " + var + " = 0;") == pl.decls.end()) {
                        pl.decls.push_back("uint32_t " + var + " = 0;");
                        pl.before[w.j].push_back(std::format("{} = vu.{};", var, flag_field(k)));
                    }
                    src = var;
                    ++stats_.delayed_flag_reads;
                    break;
                }
                (k == FlagKind::Mac ? pl.mac_src : k == FlagKind::Status ? pl.status_src : pl.clip_src)[j] = src;
            }
            // The branch quirk.
            if (o_.branch_reads_old_vi && j > 0 && (in.lower.is_conditional() || lop == LOp::Jr || lop == LOp::Jalr)) {
                const Insn& prev = at(pl.path[j - 1]);
                unsigned w = 0;
                if (pl.path[j - 1] + 1 == pl.path[j] && prev.lower.writes_vi(&w)) {
                    for (unsigned r : branch_vi(in.lower)) {
                        if (r != w) continue;
                        const std::string var = std::format("vi{}_{}", j, r);
                        if (!pl.vi_src.count({j, r})) {
                            pl.decls.push_back("uint16_t " + var + " = 0;");
                            pl.before[j - 1].push_back(std::format("{} = vu.vi[{}];", var, r));
                            pl.vi_src[{j, r}] = var;
                            ++stats_.old_vi_branches;
                        }
                    }
                }
            }
            // Results.
            if (in.upper.sets_mac()) writes.push_back({j, t, FlagKind::Mac});
            if (in.upper.sets_clip()) writes.push_back({j, t, FlagKind::Clip});
            const auto mark = [&](int reg, uint8_t fields) {
                if (reg <= 0) return;
                for (unsigned f = 0; f < 4; ++f)
                    if (fields & field_bit(f)) ready[static_cast<unsigned>(reg)][f] = t + kFmacLatency;
            };
            mark(in.upper.vf_dest(), in.upper.dest);
            mark(in.lower.vf_dest(), in.lower.dest);
            if (is_div(lop)) {
                const std::string var = std::format("q{}", j);
                pl.decls.push_back("fp::DivR " + var + "{};");
                pl.q_var[j] = var;
                q = {j, t + in.lower.latency(), true};
                q_done = t + in.lower.latency();
            }
            if (is_efu(lop)) {
                const std::string var = std::format("p{}", j);
                pl.decls.push_back("uint32_t " + var + " = 0;");
                pl.p_var[j] = var;
                pp = {j, t + in.lower.latency(), true};
                p_done = t + in.lower.latency();
            }
            // waitq / waitp: what is pending lands now (before the next instruction).
            if (lop == LOp::Waitq && q.live) {
                pl.before[j].push_back(std::format("op::commit_q(vu, {});", pl.q_var[q.j]));
                q.live = false;
            }
            if (lop == LOp::Waitp && pp.live) {
                pl.before[j].push_back(std::format("vu.p = {};", pl.p_var[pp.j]));
                pp.live = false;
            }
        }
        // At the block's end everything pending lands (docs/vu.md: the pipeline is drained between blocks).
        std::string tail;
        if (q.live) tail += std::format("op::commit_q(vu, {}); ", pl.q_var[q.j]);
        if (pp.live) tail += std::format("vu.p = {}; ", pl.p_var[pp.j]);
        pl.before[pl.path.size()].push_back(tail);
    }

    std::string vf(unsigned r) const { return std::format("vu.vf[{}]", r); }
    std::string vi(unsigned r) const { return std::format("vu.vi[{}]", r); }
    std::string set_vi(unsigned r, const std::string& v) const {
        if (r == 0) return std::format("(void)({});", v);
        return std::format("vu.vi[{}] = static_cast<uint16_t>({});", r, v);
    }
    std::string fld(unsigned r, unsigned f) const { return std::format("vu.vf[{}].u[{}]", r, f); }

    std::string upper_code(const Upper& u, const std::string& dst) const {
        const std::string D = dmask(u.dest);
        std::string b;
        switch (u.form) {
        case UForm::Vec: b = vf(u.ft); break;
        case UForm::Bc: b = std::format("op::bc({}, {})", vf(u.ft), u.bc); break;
        case UForm::I: b = "op::splat(vu.i)"; break;
        case UForm::Q: b = "op::splat(vu.q)"; break;
        }
        const std::string s = vf(u.fs);
        switch (u.op) {
        case UOp::Add: case UOp::Adda: return std::format("op::add<{}>(vu, {}, {}, {});", D, dst, s, b);
        case UOp::Sub: case UOp::Suba: return std::format("op::sub<{}>(vu, {}, {}, {});", D, dst, s, b);
        case UOp::Mul: case UOp::Mula: return std::format("op::mul<{}>(vu, {}, {}, {});", D, dst, s, b);
        case UOp::Madd: case UOp::Madda: return std::format("op::madd<{}>(vu, {}, vu.acc, {}, {});", D, dst, s, b);
        case UOp::Msub: case UOp::Msuba: return std::format("op::msub<{}>(vu, {}, vu.acc, {}, {});", D, dst, s, b);
        case UOp::Max: return std::format("op::max<{}>({}, {}, {});", D, dst, s, b);
        case UOp::Mini: return std::format("op::mini<{}>({}, {}, {});", D, dst, s, b);
        case UOp::Opmula: return std::format("op::opmula(vu, {}, {});", s, vf(u.ft));
        case UOp::Opmsub: return std::format("op::opmsub(vu, {}, {}, {});", dst, s, vf(u.ft));
        case UOp::Abs: return std::format("op::abs<{}>({}, {});", D, dst, s);
        case UOp::Clip: return std::format("op::clip(vu, {}, {});", s, fld(u.ft, 3));
        case UOp::Itof0: return std::format("op::itof<{}, 0>({}, {});", D, dst, s);
        case UOp::Itof4: return std::format("op::itof<{}, 4>({}, {});", D, dst, s);
        case UOp::Itof12: return std::format("op::itof<{}, 12>({}, {});", D, dst, s);
        case UOp::Itof15: return std::format("op::itof<{}, 15>({}, {});", D, dst, s);
        case UOp::Ftoi0: return std::format("op::ftoi<{}, 0>({}, {});", D, dst, s);
        case UOp::Ftoi4: return std::format("op::ftoi<{}, 4>({}, {});", D, dst, s);
        case UOp::Ftoi12: return std::format("op::ftoi<{}, 12>({}, {});", D, dst, s);
        case UOp::Ftoi15: return std::format("op::ftoi<{}, 15>({}, {});", D, dst, s);
        case UOp::Nop: case UOp::Invalid: break;
        }
        return "";
    }

    // The lower op's statement(s); branches set tk/jt (declared by the block).
    std::string lower_code(const Plan& pl, size_t j, uint32_t a, const Lower& l) {
        const std::string D = dmask(l.dest);
        const auto addr = [&](unsigned base, int32_t imm) {
            return imm ? std::format("static_cast<uint32_t>({} + ({}))", vi(base), imm)
                       : std::format("uint32_t({})", vi(base));
        };
        const auto bvi = [&](unsigned r) {
            if (r == 0) return std::string("uint16_t(0)");
            if (auto it = pl.vi_src.find({j, r}); it != pl.vi_src.end()) return it->second;
            return vi(r);
        };
        const auto sbvi = [&](unsigned r) { return std::format("static_cast<int16_t>({})", bvi(r)); };
        const auto put = [&](unsigned r, const std::string& v) {
            if (r == 0) return std::string();
            return std::format("op::put<{}>({}, {});", D, vf(r), v);
        };
        const auto src = [&](const std::map<size_t, std::string>& m) { return m.at(j); };
        switch (l.op) {
        case LOp::Invalid: return std::format("bad_instruction(vu, 0x{:016x}ull, 0x{}, \"undefined lower instruction\");", hash_, hex4(a));
        case LOp::Nop: case LOp::Loi: case LOp::Waitq: case LOp::Waitp: return "";
        case LOp::Move: return put(l.ft, vf(l.fs));
        case LOp::Mr32: return l.ft ? std::format("op::mr32<{}>({}, {});", D, vf(l.ft), vf(l.fs)) : "";
        case LOp::Lq: return l.ft ? std::format("op::lq<{}>(vu, {}, {});", D, vf(l.ft), addr(l.fs, l.imm)) : "";
        case LOp::Sq: return std::format("op::sq<{}>(vu, {}, {});", D, vf(l.fs), addr(l.ft, l.imm));
        case LOp::Lqi:
            return (l.ft ? std::format("op::lq<{}>(vu, {}, {}); ", D, vf(l.ft), addr(l.fs, 0)) : std::string()) +
                   (l.fs ? std::format("++{};", vi(l.fs)) : std::string());
        case LOp::Sqi:
            return std::format("op::sq<{}>(vu, {}, {}); ", D, vf(l.fs), addr(l.ft, 0)) +
                   (l.ft ? std::format("++{};", vi(l.ft)) : std::string());
        case LOp::Lqd:
            return (l.fs ? std::format("--{}; ", vi(l.fs)) : std::string()) +
                   (l.ft ? std::format("op::lq<{}>(vu, {}, {});", D, vf(l.ft), l.fs ? addr(l.fs, 0) : addr(0, -1)) : std::string());
        case LOp::Sqd:
            return (l.ft ? std::format("--{}; ", vi(l.ft)) : std::string()) +
                   std::format("op::sq<{}>(vu, {}, {});", D, vf(l.fs), l.ft ? addr(l.ft, 0) : addr(0, -1));
        case LOp::Mfir: return put(l.ft, std::format("op::splat(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>({}))))", vi(l.fs)));
        case LOp::Mtir: return set_vi(l.ft, fld(l.fs, l.fsf));
        case LOp::Mfp: return put(l.ft, "op::splat(vu.p)");
        case LOp::Rnext: return "op::rnext(vu); " + put(l.ft, "op::splat(vu.r)");
        case LOp::Rget: return put(l.ft, "op::splat(vu.r)");
        case LOp::Rinit: return std::format("vu.r = 0x3f800000u | ({} & 0x7fffffu);", fld(l.fs, l.fsf));
        case LOp::Rxor: return std::format("vu.r = 0x3f800000u | ((vu.r ^ {}) & 0x7fffffu);", fld(l.fs, l.fsf));
        case LOp::Ilw: return set_vi(l.ft, std::format("op::ilw<{}>(vu, {})", D, addr(l.fs, l.imm)));
        case LOp::Ilwr: return set_vi(l.ft, std::format("op::ilw<{}>(vu, {})", D, addr(l.fs, 0)));
        case LOp::Isw: return std::format("op::isw<{}>(vu, {}, {});", D, addr(l.fs, l.imm), vi(l.ft));
        case LOp::Iswr: return std::format("op::isw<{}>(vu, {}, {});", D, addr(l.fs, 0), vi(l.ft));
        case LOp::Iadd: return set_vi(l.fd, std::format("{} + {}", vi(l.fs), vi(l.ft)));
        case LOp::Isub: return set_vi(l.fd, std::format("{} - {}", vi(l.fs), vi(l.ft)));
        case LOp::Iand: return set_vi(l.fd, std::format("{} & {}", vi(l.fs), vi(l.ft)));
        case LOp::Ior: return set_vi(l.fd, std::format("{} | {}", vi(l.fs), vi(l.ft)));
        case LOp::Iaddi: return set_vi(l.ft, std::format("{} + ({})", vi(l.fs), l.imm));
        case LOp::Iaddiu: return set_vi(l.ft, std::format("{} + 0x{:x}", vi(l.fs), l.imm));
        case LOp::Isubiu: return set_vi(l.ft, std::format("{} - 0x{:x}", vi(l.fs), l.imm));
        case LOp::Div: return std::format("{} = fp::div({}, {});", pl.q_var.at(j), fld(l.fs, l.fsf), fld(l.ft, l.ftf));
        case LOp::Sqrt: return std::format("{} = fp::sqrt({});", pl.q_var.at(j), fld(l.ft, l.ftf));
        case LOp::Rsqrt: return std::format("{} = fp::rsqrt({}, {});", pl.q_var.at(j), fld(l.fs, l.fsf), fld(l.ft, l.ftf));
        case LOp::Esadd: return std::format("{} = op::efu::esadd({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Ersadd: return std::format("{} = op::efu::ersadd({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Eleng: return std::format("{} = op::efu::eleng({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Erleng: return std::format("{} = op::efu::erleng({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Eatanxy: return std::format("{} = op::efu::eatanxy({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Eatanxz: return std::format("{} = op::efu::eatanxz({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Esum: return std::format("{} = op::efu::esum({});", pl.p_var.at(j), vf(l.fs));
        case LOp::Esqrt: return std::format("{} = op::efu::esqrt({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Ersqrt: return std::format("{} = op::efu::ersqrt({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Ercpr: return std::format("{} = op::efu::ercpr({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Esin: return std::format("{} = op::efu::esin({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Eatan: return std::format("{} = op::efu::eatan({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Eexp: return std::format("{} = op::efu::eexp({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Fceq: return set_vi(1, std::format("({} & 0xffffffu) == 0x{:x}u", src(pl.clip_src), l.imm));
        case LOp::Fcset: return std::format("vu.clip = 0x{:x}u;", l.imm);
        case LOp::Fcand: return set_vi(1, std::format("({} & 0x{:x}u) != 0", src(pl.clip_src), l.imm));
        case LOp::Fcor: return set_vi(1, std::format("(({} | 0x{:x}u) & 0xffffffu) == 0xffffffu", src(pl.clip_src), l.imm));
        case LOp::Fcget: return set_vi(l.ft, std::format("{} & 0xfffu", src(pl.clip_src)));
        case LOp::Fseq: return set_vi(l.ft, std::format("({} & 0xfffu) == 0x{:x}u", src(pl.status_src), l.imm));
        case LOp::Fsset: return std::format("vu.status = (vu.status & 0x3fu) | 0x{:x}u;", l.imm & 0xfc0);
        case LOp::Fsand: return set_vi(l.ft, std::format("{} & 0x{:x}u", src(pl.status_src), l.imm));
        case LOp::Fsor: return set_vi(l.ft, std::format("({} | 0x{:x}u) & 0xfffu", src(pl.status_src), l.imm));
        case LOp::Fmeq: return set_vi(l.ft, std::format("({} & 0xffffu) == {}", src(pl.mac_src), vi(l.fs)));
        case LOp::Fmand: return set_vi(l.ft, std::format("{} & {}", src(pl.mac_src), vi(l.fs)));
        case LOp::Fmor: return set_vi(l.ft, std::format("{} | {}", src(pl.mac_src), vi(l.fs)));
        case LOp::Xtop: return set_vi(l.ft, "vu.top & 0x3ffu");
        case LOp::Xitop: return set_vi(l.ft, "vu.itop & 0x3ffu");
        case LOp::Xgkick: return std::format("vu.xgkick(vu, {} & (vu.mem_qwords - 1));", vi(l.fs));
        case LOp::B: return "tk = true;";
        case LOp::Bal: return "tk = true; " + set_vi(l.ft, std::format("0x{:x}", a + 2));
        case LOp::Jr: return std::format("jt = {};", bvi(l.fs));
        case LOp::Jalr: return std::format("jt = {}; ", bvi(l.fs)) + set_vi(l.ft, std::format("0x{:x}", a + 2));
        case LOp::Ibeq:
            if (bvi(l.ft) == bvi(l.fs)) return "tk = true;";
            return std::format("tk = {} == {};", bvi(l.ft), bvi(l.fs));
        case LOp::Ibne:
            if (bvi(l.ft) == bvi(l.fs)) return "tk = false;";
            return std::format("tk = {} != {};", bvi(l.ft), bvi(l.fs));
        case LOp::Ibltz: return std::format("tk = {} < 0;", sbvi(l.fs));
        case LOp::Ibgtz: return std::format("tk = {} > 0;", sbvi(l.fs));
        case LOp::Iblez: return std::format("tk = {} <= 0;", sbvi(l.fs));
        case LOp::Ibgez: return std::format("tk = {} >= 0;", sbvi(l.fs));
        }
        return "";
    }

    std::string insn_code(const Plan& pl, size_t j) {
        const uint32_t a = pl.path[j];
        const Insn& in = at(a);
        const Upper& u = in.upper;
        std::string s;
        if (u.op == UOp::Invalid) {
            ++stats_.invalid;
            return std::format("bad_instruction(vu, 0x{:016x}ull, 0x{}, \"undefined upper instruction\");", hash_, hex4(a));
        }
        if (in.lower.op == LOp::Invalid) ++stats_.invalid;
        const std::string lower = lower_code(pl, j, a, in.lower);
        const int dst = u.vf_dest();
        const bool writes_vf_fd = (u.op != UOp::Nop && !u.writes_acc() && u.op != UOp::Clip);
        if (u.op == UOp::Nop) {
            s = lower;
        } else if (u.writes_acc() || u.op == UOp::Clip) {
            s = upper_code(u, "vu.acc") + (lower.empty() ? "" : " " + lower);
        } else if (writes_vf_fd && dst <= 0) {
            // The result goes nowhere (vf0 or no fields); the flags still change.
            s = "{ Vf u0{}; " + upper_code(u, "u0") + " }" + (lower.empty() ? "" : " " + lower);
        } else if (lower.empty() || in.lower.op == LOp::Loi) {
            s = upper_code(u, vf(static_cast<unsigned>(dst)));
        } else {
            s = std::format("{{ Vf u = {}; {} {} op::put<{}>({}, u); }}", vf(static_cast<unsigned>(dst)), upper_code(u, "u"),
                            lower, dmask(u.dest), vf(static_cast<unsigned>(dst)));
        }
        if (in.lower.op == LOp::Loi) s += std::format(" vu.i = 0x{:08x}u;", static_cast<uint32_t>(in.lower.imm));
        return s;
    }

    void block(uint32_t start) {
        Plan pl;
        plan_block(start, pl);
        std::string& c = code_;
        c += std::format("L_{}: {{\n", hex4(start));
        c += "    bool tk = false; uint32_t jt = 0; (void)tk; (void)jt;\n";
        for (const std::string& d : pl.decls) c += "    " + d + "\n";
        for (size_t j = 0; j < pl.path.size(); ++j) {
            if (auto it = pl.before.find(j); it != pl.before.end())
                for (const std::string& line : it->second) c += "    " + line + "\n";
            const uint32_t a = pl.path[j];
            c += std::format("    // {:04x}: {}\n", a * 8, disasm(at(a), a));
            const std::string body = insn_code(pl, j);
            if (!body.empty()) c += "    " + body + "\n";
        }
        if (auto it = pl.before.find(pl.path.size()); it != pl.before.end())
            for (const std::string& line : it->second)
                if (!line.empty()) c += "    " + line + "\n";
        const uint32_t spent = pl.path.empty() ? 0 : pl.cycle.back() + 1;
        c += std::format("    vu.cycles += {};\n", spent);
        const uint32_t last = pl.path.empty() ? start : pl.path.back();
        switch (pl.end) {
        case End::Fall: c += "    " + target_jump(last + 1) + "\n"; break;
        case End::OffEnd:
            c += std::format("    bad_instruction(vu, 0x{:016x}ull, 0x{}, \"ran past the program's end\");\n", hash_, hex4(last + 1));
            break;
        case End::Bad:
            c += std::format("    bad_instruction(vu, 0x{:016x}ull, 0x{}, \"{}\");\n", hash_, hex4(pl.path.front()), pl.bad);
            break;
        case End::Stop: c += std::format("    vu.tpc = 0x{:x};\n    return;\n", last + 1); break;
        case End::Branch: {
            const uint32_t b = pl.path[pl.path.size() - 2];
            const Lower& l = at(b).lower;
            if (l.op == LOp::Jr || l.op == LOp::Jalr) {
                c += std::format("    start = jt & 0x{:x};\n    goto dispatch;\n", mask_);
            } else {
                const uint32_t t = branch_target(l, b) & mask_;
                if (p_.patched_branches.contains(b)) {
                    // The game rewrites this B: go where micro memory's says (an entry, or unknown_entry stops).
                    c += std::format("    start = patched_branch_target(vu, 0x{:016x}ull, 0x{}, 0x{:x});\n    goto dispatch;\n",
                                     hash_, hex4(b), mask_);
                } else if (l.op == LOp::B || l.op == LOp::Bal) {
                    c += "    " + target_jump(t) + "\n";
                } else {
                    c += "    if (tk) " + target_jump(t) + "\n";
                    c += "    " + (inside(last + 1) ? target_jump(last + 1)
                                                   : std::format("bad_instruction(vu, 0x{:016x}ull, 0x{}, \"ran past the program's end\");", hash_, hex4(last + 1))) +
                         "\n";
                }
            }
            break;
        }
        }
        c += "}\n";
    }
};

}  // namespace

VuLifted vu_lift(const VuProgram& program, const VuLiftOptions& options) { return Lifter(program, options).run(); }

}  // namespace qilin
