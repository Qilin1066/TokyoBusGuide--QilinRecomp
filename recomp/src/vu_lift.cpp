// The VU microprogram translator (vu_lift.hpp; docs/vu.md, "Translation" and "Timing").
#include "vu_lift.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>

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
        flag_liveness();
        boundary_scan(out.boundary_notes);
        out.entries.assign(leaders_.begin(), leaders_.end());
        for (const auto& [site, targets] : p_.patched_branches) out.patched.push_back(site);
        stats_.instructions = n_;
        stats_.entries = static_cast<uint32_t>(leaders_.size());
        // The blocks first: what they use and write decides the locals and the write-back.
        for (uint32_t a : leaders_) block(a);
        const std::string wb = write_back();
        std::string c;
        c += std::format("// VU{} program, load 0x{:04x}, {} instructions, {} entries.\n", p_.unit, p_.load, n_,
                         leaders_.size());
        c += std::format("void {}(qilin::rt::vu::Vu& vu, uint32_t start) {{\n", out.name);
        c += "    using namespace qilin::rt::vu;\n";
        c += locals();
        const bool jumps = !p_.patched_branches.empty() ||
                           std::any_of(insns_.begin(), insns_.end(),
                                       [](const Insn& in) { return in.lower.op == LOp::Jr || in.lower.op == LOp::Jalr; });
        c += jumps ? "dispatch:\n    switch (start) {\n" : "    switch (start) {\n";
        for (uint32_t a : leaders_) c += std::format("    case 0x{}: goto L_{};\n", hex4(a), hex4(a));
        c += "    default: goto L_unknown;\n    }\n";
        // The blocks, with the write-back wherever the registers must be in `vu` (kWriteBack: before XGKICK and a
        // patched branch's look-up).
        for (size_t at = 0;;) {
            const size_t k = code_.find(kWriteBack, at);
            c.append(code_, at, k == std::string::npos ? std::string::npos : k - at);
            if (k == std::string::npos) break;
            c += wb;
            at = k + std::string_view(kWriteBack).size();
        }
        // The ways out: the end (E bit), a start or jump with no entry, an instruction that can't run. The registers
        // go back to `vu` first, so whatever runs next (the next MSCAL, MSCNT, a stop's report) sees them.
        if (exit_used_) c += "L_exit:\n    " + wb + "\n    return;\n";
        c += std::format("L_unknown:\n    {}\n    unknown_entry(vu, 0x{:016x}ull, start);\n", wb, hash_);
        if (bad_used_) c += std::format("L_bad:\n    {}\n    bad_instruction(vu, 0x{:016x}ull, bad_at_, bad_why_);\n", wb, hash_);
        c += "}\n";
        out.code = std::move(c);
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
    // Flag liveness (docs/vu.md, "Flags only where read"), by instruction (index from load).
    static constexpr uint8_t kLiveMac = 1, kLiveStatus = 2;
    std::vector<uint8_t> extra_use_;   // flag reads moved earlier by the schedule (a read of an older value)
    std::vector<bool> need_flags_;     // the upper op's MAC/status results can be read
    bool collecting_ = false;          // planning blocks only to collect extra_use_

    // Registers in locals (docs/vu.md, "Registers in locals"): every register the code names is a local of the
    // function, loaded from `vu` at the top and stored back (those ever written) wherever the function leaves or calls
    // out with `vu`. Recorded as the code is written.
    enum Sp : unsigned { kAcc, kQ, kP, kI, kR, kStatus, kMac, kClip, kSpCount };
    static constexpr const char* kSpName[kSpCount] = {"acc", "q_", "p_", "i_", "r_", "status_", "mac_", "clip_"};
    static constexpr const char* kSpField[kSpCount] = {"acc", "q", "p", "i", "r", "status", "mac", "clip"};
    static constexpr std::string_view kWriteBack = "\x01WB\x01";  // where the write-back goes (run() fills it in)
    std::array<bool, 32> vf_used_{}, vf_def_{};
    std::array<bool, 16> vi_used_{}, vi_def_{};
    std::array<bool, kSpCount> sp_used_{}, sp_def_{};
    bool mem_used_ = false, mask_used_ = false, exit_used_ = false, bad_used_ = false;

    std::string sp(Sp s) {
        sp_used_[s] = true;
        return kSpName[s];
    }
    std::string sp_def(Sp s) {
        sp_def_[s] = true;
        return sp(s);
    }
    std::string mem() {
        mem_used_ = mask_used_ = true;
        return "mem_, mmask_";
    }

    // The locals' declarations, loaded from `vu`. Registers the code never writes are const.
    std::string locals() const {
        std::string c;
        if (mem_used_) c += "    uint8_t* const mem_ = vu.mem;\n";
        if (mask_used_) c += "    const uint32_t mmask_ = vu.mem_qwords - 1u;\n";
        for (unsigned r = 0; r < 32; ++r)
            if (vf_used_[r]) c += std::format("    {}op::V vf{} = op::load(vu.vf[{}]);\n", vf_def_[r] ? "" : "const ", r, r);
        for (unsigned r = 1; r < 16; ++r)
            if (vi_used_[r]) c += std::format("    {}uint16_t vi{} = vu.vi[{}];\n", vi_def_[r] ? "" : "const ", r, r);
        for (unsigned s = 0; s < kSpCount; ++s) {
            if (!sp_used_[s]) continue;
            if (s == kAcc) c += std::format("    {}op::V acc = op::load(vu.acc);\n", sp_def_[s] ? "" : "const ");
            else c += std::format("    uint32_t {} = vu.{};\n", kSpName[s], kSpField[s]);
        }
        c += "    uint64_t cycles_ = vu.cycles;\n";
        if (bad_used_) c += "    uint32_t bad_at_ = 0;\n    const char* bad_why_ = \"\";\n";
        return c;
    }

    // The registers the code writes, stored back to `vu` (one line).
    std::string write_back() const {
        std::string c;
        for (unsigned r = 1; r < 32; ++r)
            if (vf_def_[r]) c += std::format("op::store(vu.vf[{}], vf{}); ", r, r);
        for (unsigned r = 1; r < 16; ++r)
            if (vi_def_[r]) c += std::format("vu.vi[{}] = vi{}; ", r, r);
        for (unsigned s = 0; s < kSpCount; ++s) {
            if (!sp_def_[s]) continue;
            if (s == kAcc) c += "op::store(vu.acc, acc); ";
            else c += std::format("vu.{} = {}; ", kSpField[s], kSpName[s]);
        }
        return c + "vu.cycles = cycles_;";
    }

    // A stop: the registers back to `vu`, then bad_instruction.
    std::string bad_stop(uint32_t a, const char* why) {
        bad_used_ = true;
        return std::format("{{ bad_at_ = 0x{}; bad_why_ = \"{}\"; goto L_bad; }}", hex4(a), why);
    }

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

    // Which FMAC ops' MAC/status results can be read. Backward liveness over instructions: a flag read (FMxxx reads
    // MAC; FSxxx and FSSET read the status) uses it, an FMAC op overwrites MAC (never the status: its sticky bits
    // accumulate), and at the program's end both are live as the options say. The successors of an instruction are
    // the next one and, for a branch's delay slot, the branch's targets (JR/JALR and patched branches: every entry),
    // for an end's delay slot the end: a union over the contexts an instruction runs in, so conservative.
    // A read the schedule makes see an older value (a write still in flight) is a use where that value is saved.
    void flag_liveness() {
        need_flags_.assign(n_, true);
        extra_use_.assign(n_, 0);
        // The schedule's earlier reads: plan every block (without emitting) to collect them.
        const VuLiftStats saved = stats_;
        collecting_ = true;
        for (uint32_t a : leaders_) {
            Plan pl;
            plan_block(a, pl);
        }
        collecting_ = false;
        stats_ = saved;
        const uint8_t at_exit = (o_.mac_live_at_exit ? kLiveMac : 0) | (o_.status_live_at_exit ? kLiveStatus : 0);
        std::vector<uint8_t> use(n_, 0), live_in(n_, 0);
        std::vector<std::vector<uint32_t>> succ(n_);  // indices from load; n_ stands for the program's end
        for (uint32_t k = 0; k < n_; ++k) {
            const Insn& in = insns_[k];
            switch (in.lower.op) {
            case LOp::Fmand: case LOp::Fmeq: case LOp::Fmor: use[k] |= kLiveMac; break;
            case LOp::Fsand: case LOp::Fseq: case LOp::Fsor: case LOp::Fsset: use[k] |= kLiveStatus; break;
            default: break;
            }
            use[k] |= extra_use_[k];
            if (k + 1 < n_) succ[k].push_back(k + 1);
            if (k == 0) continue;
            const Insn& prev = insns_[k - 1];
            const uint32_t b = p_.load + k - 1;  // the branch or end whose delay slot this is
            if (prev.upper.e) succ[k].push_back(n_);
            if (!prev.lower.is_branch()) continue;
            const LOp op = prev.lower.op;
            const auto to = [&](uint32_t t) {
                t &= mask_;
                if (inside(t)) succ[k].push_back(t - p_.load);  // (outside: unknown_entry stops the game)
            };
            if (op == LOp::Jr || op == LOp::Jalr || p_.patched_branches.contains(b)) {
                for (uint32_t t : leaders_) to(t);
            } else {
                to(branch_target(prev.lower, b));
            }
        }
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t k = n_; k-- > 0;) {
                uint8_t out = 0;
                for (uint32_t t : succ[k]) out |= t == n_ ? at_exit : live_in[t];
                const Insn& in = insns_[k];
                const uint8_t def = in.upper.sets_mac() ? kLiveMac : 0;
                const uint8_t li = static_cast<uint8_t>(use[k] | (out & ~def));
                need_flags_[k] = !in.upper.sets_mac() || out != 0;
                if (li != live_in[k]) live_in[k] = li, changed = true;
            }
        }
        for (uint32_t k = 0; k < n_; ++k) {
            if (!insns_[k].upper.sets_mac()) continue;
            ++stats_.flag_ops;
            if (!need_flags_[k]) ++stats_.flagless_ops;
        }
    }

    // The block boundaries (docs/vu.md, "Block boundaries"): each block is scheduled from an empty pipeline and what
    // is pending lands at its end. For every edge into a known entry this measures what the hardware would still have
    // in flight there: a Q, P or flag result that the successor reads (or sets, FSSET/FCSET) before it lands, where the
    // translation gives the new value and the hardware the old one (a value hazard), and VF results the successor
    // waits for, which only cost cycles the translation doesn't count (a stall). The successor is scheduled again with
    // the predecessor's pipeline, so its issue cycles are the hardware's. Edges through JR/JALR or a patched branch go
    // to whichever entry the register says: those with anything in flight are counted apart, every entry scanned as
    // their successor (a hazard there is possible, not certain); a patched branch goes to the targets the game writes.
    void boundary_scan(std::vector<std::string>& notes) {
        const VuLiftStats saved = stats_;
        const std::vector<uint8_t> saved_use = extra_use_;
        collecting_ = true;
        uint32_t edges = 0, hazards = 0, possible = 0, stall_edges = 0, stall_cycles = 0, unknown = 0;
        for (uint32_t a : leaders_) {
            Plan pa;
            plan_block(a, pa);
            if (pa.path.empty()) continue;
            const uint32_t last = pa.path.back();
            std::vector<uint32_t> succ;
            bool through_register = false;
            if (pa.end == End::Fall) succ.push_back(last + 1);
            if (pa.end == End::Branch) {
                const uint32_t b = pa.path[pa.path.size() - 2];
                const Lower& l = at(b).lower;
                if (const auto pb = p_.patched_branches.find(b); pb != p_.patched_branches.end()) {
                    for (uint32_t t : pb->second) succ.push_back(t & mask_);  // the targets the game writes there
                } else if (l.op == LOp::Jr || l.op == LOp::Jalr) {
                    through_register = true;  // any entry: each is scanned, a hazard counted as possible
                    succ.assign(leaders_.begin(), leaders_.end());
                } else {
                    succ.push_back(branch_target(l, b) & mask_);
                    if (l.op != LOp::B && l.op != LOp::Bal) succ.push_back(last + 1);
                }
            }
            Seed seed;
            bool any = pa.q_pending || pa.p_pending || !pa.flags_out.empty();
            const auto rel = [&](uint32_t c) { return c > pa.end_cycle ? c - pa.end_cycle : 0u; };
            for (unsigned r = 0; r < 32; ++r)
                for (unsigned f = 0; f < 4; ++f) {
                    seed.ready[r][f] = rel(pa.ready[r][f]);
                    any |= seed.ready[r][f] > 0;
                }
            seed.q_busy = rel(pa.q_busy), seed.p_busy = rel(pa.p_busy);
            any |= seed.q_busy > 0 || seed.p_busy > 0;
            if (!any) continue;
            std::sort(succ.begin(), succ.end());
            succ.erase(std::unique(succ.begin(), succ.end()), succ.end());
            if (through_register) ++unknown;
            for (uint32_t s : succ) {
                if (!inside(s) || !leaders_.count(s)) continue;
                if (!through_register) ++edges;
                Plan cold, warm;
                plan_block(s, cold);
                plan_block(s, warm, &seed);
                const auto note = [&](const char* what, uint32_t site) {
                    ++(through_register ? possible : hazards);
                    notes.push_back(std::format("{:04x} -> {:04x}{}: {} at {:04x}", last * 8, s * 8,
                                                through_register ? " (if the register goes there)" : "", what, site * 8));
                };
                const uint32_t rq = pa.q_pending ? rel(pa.q_busy) : 0, rp = pa.p_pending ? rel(pa.p_busy) : 0;
                for (size_t j = 0; j < warm.path.size(); ++j) {
                    const Insn& in = at(warm.path[j]);
                    const uint32_t c = warm.cycle[j];
                    const LOp lop = in.lower.op;
                    if (c < rq) {
                        const bool reads_q = in.upper.form == UForm::Q && in.upper.op != UOp::Invalid && in.upper.op != UOp::Nop &&
                                             lop != LOp::Waitq && !is_div(lop);
                        const bool reads_id = lop == LOp::Fsand || lop == LOp::Fseq || lop == LOp::Fsor;
                        if (reads_q) note("Q read before the divider's result lands", warm.path[j]);
                        else if (reads_id) note("status read before the divider's I/D bits land", warm.path[j]);
                    }
                    if (c < rp && lop == LOp::Mfp) note("P read before the EFU's result lands", warm.path[j]);
                    for (const Plan::InFlight& w : pa.flags_out) {
                        if (c >= rel(w.lands)) continue;
                        bool hit = false;
                        if (w.kind == FlagKind::Clip)
                            hit = lop == LOp::Fcand || lop == LOp::Fceq || lop == LOp::Fcor || lop == LOp::Fcget || lop == LOp::Fcset;
                        else
                            hit = lop == LOp::Fmand || lop == LOp::Fmeq || lop == LOp::Fmor || lop == LOp::Fsand ||
                                  lop == LOp::Fseq || lop == LOp::Fsor || lop == LOp::Fsset;
                        if (hit) {
                            note(w.kind == FlagKind::Clip ? "clip flag read or set before a CLIPW's judgement lands"
                                                          : "MAC/status read or set before an FMAC op's flags land",
                                 warm.path[j]);
                            break;
                        }
                    }
                }
                if (!through_register && warm.end_cycle > cold.end_cycle) ++stall_edges, stall_cycles += warm.end_cycle - cold.end_cycle;
            }
        }
        collecting_ = false;
        extra_use_ = saved_use;
        stats_ = saved;
        stats_.boundary_edges_in_flight = edges;
        stats_.boundary_value_hazards = hazards;
        stats_.boundary_stall_edges = stall_edges;
        stats_.boundary_stall_cycles = stall_cycles;
        stats_.boundary_through_register = unknown;
        stats_.boundary_possible_hazards = possible;
    }

    std::string target_jump(uint32_t t) const {
        if (inside(t) && leaders_.count(t)) return std::format("goto L_{};", hex4(t));
        return std::format("{{ start = 0x{}; goto L_unknown; }}", hex4(t));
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
        // Upper flag writes at j that land later (docs/vu.md, "MAC / status / clip flags"): computed into these
        // locals at issue, put into the registers before the first instruction issued at or after landing.
        std::map<size_t, std::string> late_flags;
        // What is still in flight when the block ends (cycles from the block's start; docs/vu.md, "Block boundaries").
        struct InFlight {
            FlagKind kind;
            uint32_t lands;
        };
        uint32_t end_cycle = 0;  // the cycles the block spends
        std::array<std::array<uint32_t, 4>, 32> ready{};
        uint32_t q_busy = 0, p_busy = 0;  // the divider / EFU free (their result in Q / P) from these cycles
        bool q_pending = false, p_pending = false;
        std::vector<InFlight> flags_out;
    };
    // The pipeline as a predecessor leaves it, in cycles from the successor's start (0: nothing in flight).
    struct Seed {
        std::array<std::array<uint32_t, 4>, 32> ready{};
        uint32_t q_busy = 0, p_busy = 0;
    };

    void plan_block(uint32_t start, Plan& pl, const Seed* seed = nullptr) {
        // The path: from start to the block's end.
        uint32_t a = start;
        for (;;) {
            if (!inside(a)) {
                pl.end = End::OffEnd;
                return finish_plan(pl, seed);
            }
            if (a != start && leaders_.count(a)) {
                pl.end = End::Fall;
                return finish_plan(pl, seed);
            }
            const Insn& in = at(a);
            pl.path.push_back(a);
            if (in.lower.is_branch() || in.upper.e) {
                if (in.lower.is_branch() && in.upper.e) {
                    pl.end = End::Bad, pl.bad = "a branch with the E bit";
                    return finish_plan(pl, seed);
                }
                if (!inside(a + 1)) {
                    pl.end = End::OffEnd;
                    return finish_plan(pl, seed);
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
                return finish_plan(pl, seed);
            }
            ++a;
        }
    }

    void finish_plan(Plan& pl, const Seed* seed) {
        // Issue cycles.
        std::array<std::array<uint32_t, 4>, 32> ready{};
        uint32_t q_done = 0, p_done = 0, t = 0;
        if (seed) ready = seed->ready, q_done = seed->q_busy, p_done = seed->p_busy;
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
        std::vector<size_t> late;  // upper flag writes something reads or sets under, while in flight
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
                pl.before[j].push_back(commit_q(pl.q_var[q.j]));
                q.live = false;
            }
            if (pp.live && t >= pp.done) {
                pl.before[j].push_back(std::format("{} = {};", sp_def(kP), pl.p_var[pp.j]));
                pp.live = false;
            }
            if (q.live && in.upper.form == UForm::Q && in.upper.op != UOp::Invalid) ++stats_.early_q_reads;
            if (pp.live && lop == LOp::Mfp) ++stats_.early_q_reads;
            // Flag reads and the lower unit's flag writes (FSSET, FCSET) see or change the flags as they are at
            // their issue cycle: an upper write still in flight (this instruction's own included) has not landed.
            const bool status_write = lop == LOp::Fsset, clip_write = lop == LOp::Fcset;
            if (in.lower.reads_flags() || status_write || clip_write) {
                FlagKind k = status_write ? FlagKind::Status : clip_write ? FlagKind::Clip : FlagKind::Mac;
                switch (lop) {
                case LOp::Fsand: case LOp::Fseq: case LOp::Fsor: k = FlagKind::Status; break;
                case LOp::Fcand: case LOp::Fceq: case LOp::Fcor: case LOp::Fcget: k = FlagKind::Clip; break;
                default: break;
                }
                const bool clip_kind = k == FlagKind::Clip;
                std::vector<FlagWrite> all = writes;
                if (clip_kind ? in.upper.sets_clip() : in.upper.sets_mac()) all.push_back({j, t, k});
                bool first = true;
                for (const FlagWrite& w : all) {
                    if ((w.kind == FlagKind::Clip) != clip_kind || w.cycle + kFmacLatency <= t) continue;
                    // A read sees the flags from before the earliest write in flight: those are used there.
                    if (first && collecting_ && !clip_kind && !status_write)
                        extra_use_[pl.path[w.j] - p_.load] |= k == FlagKind::Mac ? kLiveMac : kLiveStatus;
                    if (first) {
                        if (in.lower.reads_flags()) ++stats_.delayed_flag_reads;
                        if (status_write || clip_write) ++stats_.flag_sets_in_flight;
                    }
                    first = false;
                    late.push_back(w.j);
                }
                if (in.lower.reads_flags())
                    (k == FlagKind::Mac ? pl.mac_src : k == FlagKind::Status ? pl.status_src : pl.clip_src)[j] = sp(flag_reg(k));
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
                            pl.before[j - 1].push_back(std::format("{} = {};", var, vi(r)));
                            pl.vi_src[{j, r}] = var;
                            ++stats_.old_vi_branches;
                        }
                    }
                }
            }
            // Results. (An op translated without its flags writes none.)
            if (in.upper.sets_mac() && (collecting_ || need_flags_[pl.path[j] - p_.load])) writes.push_back({j, t, FlagKind::Mac});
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
                pl.before[j].push_back(commit_q(pl.q_var[q.j]));
                q.live = false;
            }
            if (lop == LOp::Waitp && pp.live) {
                pl.before[j].push_back(std::format("{} = {};", sp_def(kP), pl.p_var[pp.j]));
                pp.live = false;
            }
        }
        // The flag writes that land late: one read or set under is enough, and a later write of the same flags
        // issued before such a write lands must land after it (writes land in issue order), so it lands late too.
        // Each lands before the first instruction issued at or after its landing cycle, or at the block's end.
        std::sort(late.begin(), late.end());
        late.erase(std::unique(late.begin(), late.end()), late.end());
        std::vector<FlagWrite> landing;
        for (const FlagWrite& w : writes) {
            bool is_late = std::binary_search(late.begin(), late.end(), w.j);
            for (const FlagWrite& e : landing)
                if ((e.kind == FlagKind::Clip) == (w.kind == FlagKind::Clip) && w.cycle < e.cycle + kFmacLatency) is_late = true;
            if (!is_late) continue;
            landing.push_back(w);
            if (collecting_) continue;
            size_t at_j = w.j + 1;
            while (at_j < pl.path.size() && pl.cycle[at_j] < w.cycle + kFmacLatency) ++at_j;
            const bool is_clip = w.kind == FlagKind::Clip;
            const std::string var = std::format("{}{}", is_clip ? "fc" : "fm", w.j);
            pl.late_flags[w.j] = var;
            ++stats_.late_flag_writes;
            if (is_clip) {
                pl.decls.push_back("uint32_t " + var + " = 0;");
                const std::string c = sp_def(kClip);
                pl.before[at_j].push_back(std::format("{} = (({} << 6) | {}) & 0xffffffu;", c, c, var));
            } else {
                // (the op leaves Z/S/U/O and their sticky copies in fs: `status` keeps its other bits and gains those)
                pl.decls.push_back("uint32_t " + var + " = 0, fs" + std::to_string(w.j) + " = 0;");
                const std::string m = sp_def(kMac), st = sp_def(kStatus);
                pl.before[at_j].push_back(std::format("{} = {}; {} = ({} & ~0xfu) | fs{};", m, var, st, st, w.j));
            }
        }
        // What is in flight at the block's end (for the boundary scan).
        pl.end_cycle = pl.path.empty() ? 0 : pl.cycle.back() + 1;
        pl.ready = ready;
        pl.q_busy = q_done, pl.p_busy = p_done;
        pl.q_pending = q.live, pl.p_pending = pp.live;
        pl.flags_out.clear();
        for (const FlagWrite& w : writes)
            if (w.cycle + kFmacLatency > pl.end_cycle) pl.flags_out.push_back({w.kind, w.cycle + kFmacLatency});
        // At the block's end everything pending lands (docs/vu.md: the pipeline is drained between blocks).
        std::string tail;
        if (q.live) tail += commit_q(pl.q_var[q.j]) + " ";
        if (pp.live) tail += std::format("{} = {}; ", sp_def(kP), pl.p_var[pp.j]);
        pl.before[pl.path.size()].push_back(tail);
    }

    // The registers' locals (docs/vu.md, "Registers in locals"). vi0 is the constant 0; vf0 is read from `vu` like the
    // others but never written (the hardware drops writes to either).
    std::string vf(unsigned r) {
        vf_used_[r] = true;
        return std::format("vf{}", r);
    }
    std::string vf_def(unsigned r) {
        vf_def_[r] = true;
        return vf(r);
    }
    std::string vi(unsigned r) {
        if (r == 0) return "uint16_t(0)";
        vi_used_[r] = true;
        return std::format("vi{}", r);
    }
    std::string vi_def(unsigned r) {
        vi_def_[r] = true;
        return vi(r);
    }
    std::string set_vi(unsigned r, const std::string& v) {
        if (r == 0) return std::format("(void)({});", v);
        return std::format("{} = static_cast<uint16_t>({});", vi_def(r), v);
    }
    std::string fld(unsigned r, unsigned f) { return std::format("op::lane<{}>({})", f, vf(r)); }
    // A VF register's fields in D written with `v`.
    std::string put_vf(unsigned r, uint8_t dest, const std::string& v) {
        const std::string d = vf_def(r);
        return std::format("{} = op::put<{}>({}, {});", d, dmask(dest), d, v);
    }
    Sp flag_reg(FlagKind k) const { return k == FlagKind::Mac ? kMac : k == FlagKind::Status ? kStatus : kClip; }
    std::string commit_q(const std::string& var) {
        const std::string q = sp_def(kQ), st = sp_def(kStatus);
        return std::format("op::commit_q({}, {}, {});", q, st, var);
    }

    // The upper op's result as an expression (its fields outside the dest mask undefined: written through put<D>).
    // `flags`: the op's MAC/status results can be read (else op::<name><D, false> leaves them alone). `late`: the
    // local its MAC goes to while in flight (the status's to fs<j>), else they go to the registers.
    std::string upper_expr(const Upper& u, bool flags, const std::string* late = nullptr, size_t j = 0) {
        const std::string D = flags ? dmask(u.dest) : dmask(u.dest) + ", false";
        const std::string F = flags ? "" : "<false>";
        const auto fl = [&] {
            if (flags && late) return *late + ", fs" + std::to_string(j);
            const std::string m = flags ? sp_def(kMac) : sp(kMac), st = flags ? sp_def(kStatus) : sp(kStatus);
            return m + ", " + st;
        };
        const auto b = [&]() -> std::string {
            switch (u.form) {
            case UForm::Vec: return vf(u.ft);
            case UForm::Bc: return std::format("op::bc<{}>({})", u.bc, vf(u.ft));
            case UForm::I: return std::format("op::splat({})", sp(kI));
            case UForm::Q: return std::format("op::splat({})", sp(kQ));
            }
            return "";
        };
        const std::string s = vf(u.fs);
        switch (u.op) {
        case UOp::Add: case UOp::Adda: return std::format("op::add<{}>({}, {}, {})", D, fl(), s, b());
        case UOp::Sub: case UOp::Suba: return std::format("op::sub<{}>({}, {}, {})", D, fl(), s, b());
        case UOp::Mul: case UOp::Mula: return std::format("op::mul<{}>({}, {}, {})", D, fl(), s, b());
        case UOp::Madd: case UOp::Madda: return std::format("op::madd<{}>({}, {}, {}, {})", D, fl(), sp(kAcc), s, b());
        case UOp::Msub: case UOp::Msuba: return std::format("op::msub<{}>({}, {}, {}, {})", D, fl(), sp(kAcc), s, b());
        case UOp::Max: return std::format("op::max({}, {})", s, b());
        case UOp::Mini: return std::format("op::mini({}, {})", s, b());
        case UOp::Opmula: return std::format("op::opmula{}({}, {}, {})", F, fl(), s, vf(u.ft));
        case UOp::Opmsub: return std::format("op::opmsub{}({}, {}, {}, {})", F, fl(), sp(kAcc), s, vf(u.ft));
        case UOp::Abs: return std::format("op::abs({})", s);
        case UOp::Itof0: return std::format("op::itof<0>({})", s);
        case UOp::Itof4: return std::format("op::itof<4>({})", s);
        case UOp::Itof12: return std::format("op::itof<12>({})", s);
        case UOp::Itof15: return std::format("op::itof<15>({})", s);
        case UOp::Ftoi0: return std::format("op::ftoi<0>({})", s);
        case UOp::Ftoi4: return std::format("op::ftoi<4>({})", s);
        case UOp::Ftoi12: return std::format("op::ftoi<12>({})", s);
        case UOp::Ftoi15: return std::format("op::ftoi<15>({})", s);
        case UOp::Clip: case UOp::Nop: case UOp::Invalid: break;
        }
        return "";
    }

    // The lower op's statement(s); branches set tk/jt (declared by the block).
    std::string lower_code(const Plan& pl, size_t j, uint32_t a, const Lower& l) {
        const uint8_t D = l.dest;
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
        const auto lq = [&](const std::string& at) { return std::format("op::lq({}, {})", mem(), at); };
        const auto src = [&](const std::map<size_t, std::string>& m) { return m.at(j); };
        switch (l.op) {
        case LOp::Invalid: return bad_stop(a, "undefined lower instruction");
        case LOp::Nop: case LOp::Loi: case LOp::Waitq: case LOp::Waitp: return "";
        case LOp::Move: return l.ft ? put_vf(l.ft, D, vf(l.fs)) : "";
        case LOp::Mr32: return l.ft ? put_vf(l.ft, D, std::format("op::mr32({})", vf(l.fs))) : "";
        case LOp::Lq: return l.ft ? put_vf(l.ft, D, lq(addr(l.fs, l.imm))) : "";
        case LOp::Sq: return std::format("op::sq<{}>({}, {}, {});", dmask(D), mem(), vf(l.fs), addr(l.ft, l.imm));
        case LOp::Lqi:
            return (l.ft ? put_vf(l.ft, D, lq(addr(l.fs, 0))) + " " : std::string()) +
                   (l.fs ? std::format("++{};", vi_def(l.fs)) : std::string());
        case LOp::Sqi:
            return std::format("op::sq<{}>({}, {}, {}); ", dmask(D), mem(), vf(l.fs), addr(l.ft, 0)) +
                   (l.ft ? std::format("++{};", vi_def(l.ft)) : std::string());
        case LOp::Lqd:
            return (l.fs ? std::format("--{}; ", vi_def(l.fs)) : std::string()) +
                   (l.ft ? put_vf(l.ft, D, lq(l.fs ? addr(l.fs, 0) : addr(0, -1))) : std::string());
        case LOp::Sqd:
            return (l.ft ? std::format("--{}; ", vi_def(l.ft)) : std::string()) +
                   std::format("op::sq<{}>({}, {}, {});", dmask(D), mem(), vf(l.fs), l.ft ? addr(l.ft, 0) : addr(0, -1));
        case LOp::Mfir:
            return l.ft ? put_vf(l.ft, D, std::format("op::splat(static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>({}))))", vi(l.fs)))
                        : "";
        case LOp::Mtir: return set_vi(l.ft, fld(l.fs, l.fsf));
        case LOp::Mfp: return l.ft ? put_vf(l.ft, D, std::format("op::splat({})", sp(kP))) : "";
        case LOp::Rnext: {
            const std::string r = sp_def(kR);
            return std::format("{} = op::rnext({});", r, r) + (l.ft ? " " + put_vf(l.ft, D, std::format("op::splat({})", r)) : "");
        }
        case LOp::Rget: return l.ft ? put_vf(l.ft, D, std::format("op::splat({})", sp(kR))) : "";
        case LOp::Rinit: return std::format("{} = 0x3f800000u | ({} & 0x7fffffu);", sp_def(kR), fld(l.fs, l.fsf));
        case LOp::Rxor: {
            const std::string r = sp_def(kR);
            return std::format("{} = 0x3f800000u | (({} ^ {}) & 0x7fffffu);", r, r, fld(l.fs, l.fsf));
        }
        case LOp::Ilw: return set_vi(l.ft, std::format("op::ilw<{}>({}, {})", dmask(D), mem(), addr(l.fs, l.imm)));
        case LOp::Ilwr: return set_vi(l.ft, std::format("op::ilw<{}>({}, {})", dmask(D), mem(), addr(l.fs, 0)));
        case LOp::Isw: return std::format("op::isw<{}>({}, {}, {});", dmask(D), mem(), addr(l.fs, l.imm), vi(l.ft));
        case LOp::Iswr: return std::format("op::isw<{}>({}, {}, {});", dmask(D), mem(), addr(l.fs, 0), vi(l.ft));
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
        case LOp::Esadd: return std::format("{} = op::efu::esadd(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Ersadd: return std::format("{} = op::efu::ersadd(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Eleng: return std::format("{} = op::efu::eleng(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Erleng: return std::format("{} = op::efu::erleng(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Eatanxy: return std::format("{} = op::efu::eatanxy(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Eatanxz: return std::format("{} = op::efu::eatanxz(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Esum: return std::format("{} = op::efu::esum(op::to_vf({}));", pl.p_var.at(j), vf(l.fs));
        case LOp::Esqrt: return std::format("{} = op::efu::esqrt({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Ersqrt: return std::format("{} = op::efu::ersqrt({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Ercpr: return std::format("{} = op::efu::ercpr({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Esin: return std::format("{} = op::efu::esin({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Eatan: return std::format("{} = op::efu::eatan({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Eexp: return std::format("{} = op::efu::eexp({});", pl.p_var.at(j), fld(l.fs, l.fsf));
        case LOp::Fceq: return set_vi(1, std::format("({} & 0xffffffu) == 0x{:x}u", src(pl.clip_src), l.imm));
        case LOp::Fcset: return std::format("{} = 0x{:x}u;", sp_def(kClip), l.imm);
        case LOp::Fcand: return set_vi(1, std::format("({} & 0x{:x}u) != 0", src(pl.clip_src), l.imm));
        case LOp::Fcor: return set_vi(1, std::format("(({} | 0x{:x}u) & 0xffffffu) == 0xffffffu", src(pl.clip_src), l.imm));
        case LOp::Fcget: return set_vi(l.ft, std::format("{} & 0xfffu", src(pl.clip_src)));
        case LOp::Fseq: return set_vi(l.ft, std::format("({} & 0xfffu) == 0x{:x}u", src(pl.status_src), l.imm));
        case LOp::Fsset: {
            const std::string st = sp_def(kStatus);
            return std::format("{} = ({} & 0x3fu) | 0x{:x}u;", st, st, l.imm & 0xfc0);
        }
        case LOp::Fsand: return set_vi(l.ft, std::format("{} & 0x{:x}u", src(pl.status_src), l.imm));
        case LOp::Fsor: return set_vi(l.ft, std::format("({} | 0x{:x}u) & 0xfffu", src(pl.status_src), l.imm));
        case LOp::Fmeq: return set_vi(l.ft, std::format("({} & 0xffffu) == {}", src(pl.mac_src), vi(l.fs)));
        case LOp::Fmand: return set_vi(l.ft, std::format("{} & {}", src(pl.mac_src), vi(l.fs)));
        case LOp::Fmor: return set_vi(l.ft, std::format("{} | {}", src(pl.mac_src), vi(l.fs)));
        case LOp::Xtop: return set_vi(l.ft, "vu.top & 0x3ffu");
        case LOp::Xitop: return set_vi(l.ft, "vu.itop & 0x3ffu");
        case LOp::Xgkick:
            // The GIF's hook gets `vu`: the registers go back first (it reads data memory only, but nothing it is
            // given is stale). The cycle count is the block's start's, as before the locals.
            mask_used_ = true;
            return std::format("{} vu.xgkick(vu, {} & mmask_);", kWriteBack, vi(l.fs));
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

    // One instruction: the upper op's result computed from the old registers, the lower op, then the upper's write
    // (it wins where both write).
    std::string insn_code(const Plan& pl, size_t j) {
        const uint32_t a = pl.path[j];
        const Insn& in = at(a);
        const Upper& u = in.upper;
        std::string s;
        if (u.op == UOp::Invalid) {
            ++stats_.invalid;
            return bad_stop(a, "undefined upper instruction");
        }
        if (in.lower.op == LOp::Invalid) ++stats_.invalid;
        const std::string lower = lower_code(pl, j, a, in.lower);
        const std::string then = lower.empty() ? "" : " " + lower;
        const bool fl = need_flags_[a - p_.load];
        const auto late_it = pl.late_flags.find(j);
        const std::string* late = late_it == pl.late_flags.end() ? nullptr : &late_it->second;
        const int dst = u.vf_dest();
        if (u.op == UOp::Nop) {
            s = lower;
        } else if (u.op == UOp::Clip) {
            // (in flight under a read or FCSET: the judgement alone, shifted in when it lands)
            const std::string c = sp_def(kClip);
            if (late) s = std::format("{} = op::clip(0u, {}, {});", *late, vf(u.fs), fld(u.ft, 3)) + then;
            else s = std::format("{} = op::clip({}, {}, {});", c, c, vf(u.fs), fld(u.ft, 3)) + then;
        } else if (u.writes_acc()) {
            // (opmula writes x, y and z whatever its dest field says)
            const uint8_t d = u.op == UOp::Opmula ? 0xe : u.dest;
            const std::string acc = sp_def(kAcc);
            s = std::format("{} = op::put<{}>({}, {});", acc, dmask(d), acc, upper_expr(u, fl, late, j)) + then;
        } else if (dst <= 0) {
            // The result goes nowhere (vf0 or no fields); the flags still change.
            s = fl ? "(void)" + upper_expr(u, fl, late, j) + ";" + then : lower;
        } else if (lower.empty() || in.lower.op == LOp::Loi) {
            s = put_vf(static_cast<unsigned>(dst), u.dest, upper_expr(u, fl, late, j));
        } else {
            const std::string e = upper_expr(u, fl, late, j);
            s = std::format("{{ const op::V u = {};{} {} }}", e, then, put_vf(static_cast<unsigned>(dst), u.dest, "u"));
        }
        if (in.lower.op == LOp::Loi) s += std::format(" {} = 0x{:08x}u;", sp_def(kI), static_cast<uint32_t>(in.lower.imm));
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
        c += std::format("    cycles_ += {};\n", spent);
        const uint32_t last = pl.path.empty() ? start : pl.path.back();
        switch (pl.end) {
        case End::Fall: c += "    " + target_jump(last + 1) + "\n"; break;
        case End::OffEnd: c += "    " + bad_stop(last + 1, "ran past the program's end") + "\n"; break;
        case End::Bad: c += "    " + bad_stop(pl.path.front(), pl.bad.c_str()) + "\n"; break;
        case End::Stop:
            exit_used_ = true;
            c += std::format("    vu.tpc = 0x{:x};\n    goto L_exit;\n", last + 1);
            break;
        case End::Branch: {
            const uint32_t b = pl.path[pl.path.size() - 2];
            const Lower& l = at(b).lower;
            if (l.op == LOp::Jr || l.op == LOp::Jalr) {
                c += std::format("    start = jt & 0x{:x};\n    goto dispatch;\n", mask_);
            } else {
                const uint32_t t = branch_target(l, b) & mask_;
                if (p_.patched_branches.contains(b)) {
                    // The game rewrites this B: go where micro memory's says (an entry, or unknown_entry stops). The
                    // look-up gets `vu` (and may stop the game): the registers go back first.
                    c += std::format("    {}\n    start = patched_branch_target(vu, 0x{:016x}ull, 0x{}, 0x{:x});\n    goto dispatch;\n",
                                     kWriteBack, hash_, hex4(b), mask_);
                } else if (l.op == LOp::B || l.op == LOp::Bal) {
                    c += "    " + target_jump(t) + "\n";
                } else {
                    c += "    if (tk) " + target_jump(t) + "\n";
                    c += "    " + (inside(last + 1) ? target_jump(last + 1) : bad_stop(last + 1, "ran past the program's end")) + "\n";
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
