// The EE control-flow pass (ee_cfg.hpp).
#include "ee_cfg.hpp"

#include <algorithm>
#include <format>
#include <optional>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

namespace qilin::ee {

const char* origin_name(Origin o) {
    switch (o) {
    case Origin::Entry: return "entry";
    case Origin::Call: return "call";
    case Origin::TailCall: return "tail call";
    case Origin::Constant: return "constant";
    case Origin::DataPointer: return "data pointer";
    case Origin::Gap: return "gap";
    }
    return "?";
}

namespace {

// The GPR an instruction writes (for the backward scans), or -1.
int gpr_written(const Insn& in) {
    switch (form(in.op)) {
    case Form::d_s_t:
    case Form::d_t_s:
    case Form::d_t_sa:
    case Form::d_s:
    case Form::d_t:
    case Form::d: return static_cast<int>(in.rd());
    case Form::t_s_simm:
    case Form::t_s_uimm:
    case Form::t_uimm:
    case Form::c0_t_d:
    case Form::c0_t:
    case Form::c1_t_s:
    case Form::c1_t_c:
    case Form::c2_t_vf:
    case Form::c2_t_vi: return in.op == Op::mtc0 || in.op == Op::mtc1 || in.op == Op::ctc1 || in.op == Op::qmtc2 ||
                                       in.op == Op::qmtc2_i || in.op == Op::ctc2 || in.op == Op::ctc2_i
                                   ? -1
                                   : static_cast<int>(in.rt());
    case Form::mem: return is_load(in.op) ? static_cast<int>(in.rt()) : -1;
    case Form::mult: return static_cast<int>(in.rd());
    case Form::jalr: return static_cast<int>(in.rd());
    case Form::jump: return in.op == Op::jal ? 31 : -1;
    default: return -1;
    }
}

constexpr bool is_padding(uint32_t w) { return w == 0; }

}  // namespace

void Cfg::set_port_entries(std::span<const uint32_t> entries) {
    for (const uint32_t a : entries) {
        if (!is_start(a)) throw std::runtime_error(std::format("the port's entry 0x{:08x} is not a function start", a));
        port_.insert(a);
    }
}

Cfg::Cfg(const ps2::LoadedImage& image) : image_(&image) {
    if (image.code.empty()) throw std::runtime_error("the ELF has no executable range");
    lo_ = image.code.front().begin;
    hi_ = image.code.front().end;
    for (const auto& r : image.code) {
        lo_ = std::min(lo_, r.begin);
        hi_ = std::max(hi_, r.end);
    }
    lo_ = (lo_ + 3) & ~3u;
    hi_ &= ~3u;
    decoded_.resize((hi_ - lo_) / 4);
    for (uint32_t a = lo_; a < hi_; a += 4) decoded_[(a - lo_) / 4] = decode(image.read32(a));
    run();
}

uint32_t Cfg::word(uint32_t a) const { return in_text(a) ? decoded_[(a - lo_) / 4].word : image_->read32(a); }
Insn Cfg::insn(uint32_t a) const { return in_text(a) ? decoded_[(a - lo_) / 4] : Insn{}; }

// ---- switches ----------------------------------------------------------------------------------------------------

bool Cfg::read_table(const Function& f, uint32_t at, JumpTable& out) const {
    constexpr uint32_t kWindow = 48 * 4;
    const uint32_t floor = at - f.start > kWindow ? at - kWindow : f.start;
    // The last write of `reg` before `from`, scanning back to `floor`.
    auto def = [&](unsigned reg, uint32_t from) -> std::optional<uint32_t> {
        for (uint32_t a = from; a > floor;) {
            a -= 4;
            if (gpr_written(insn(a)) == static_cast<int>(reg)) return a;
        }
        return std::nullopt;
    };
    // A register's value if it is a constant built in the window.
    auto eval = [&](auto& self, unsigned reg, uint32_t from, int depth) -> std::optional<uint32_t> {
        if (reg == 0) return 0u;
        if (depth > 6) return std::nullopt;
        const auto d = def(reg, from);
        if (!d) {
            if (reg == 28 && image_->gp) return image_->gp;
            return std::nullopt;
        }
        const Insn in = insn(*d);
        switch (in.op) {
        case Op::lui: return in.uimm() << 16;
        case Op::addiu:
        case Op::daddiu:
            if (auto v = self(self, in.rs(), *d, depth + 1)) return *v + static_cast<uint32_t>(in.simm());
            return std::nullopt;
        case Op::ori:
            if (auto v = self(self, in.rs(), *d, depth + 1)) return *v | in.uimm();
            return std::nullopt;
        case Op::addu:
        case Op::daddu: {
            auto a = self(self, in.rs(), *d, depth + 1);
            auto b = self(self, in.rt(), *d, depth + 1);
            if (a && b) return *a + *b;
            return std::nullopt;
        }
        default: return std::nullopt;
        }
    };
    const Insn jr = insn(at);
    const auto load_at = def(jr.rs(), at);
    if (!load_at) return false;
    const Insn load = insn(*load_at);
    if (load.op != Op::lw) return false;
    // The load's base: const + index.
    uint32_t base_reg = load.rs(), from = *load_at, offset = static_cast<uint32_t>(load.simm());
    std::optional<uint32_t> base;
    unsigned index = 0;
    for (int step = 0; step < 4 && !base; ++step) {
        const auto d = def(base_reg, from);
        if (!d) return false;
        const Insn in = insn(*d);
        if (in.op == Op::addiu || in.op == Op::daddiu) {
            offset += static_cast<uint32_t>(in.simm());
            base_reg = in.rs();
            from = *d;
            continue;
        }
        if (in.op != Op::addu && in.op != Op::daddu) return false;
        if (auto a = eval(eval, in.rs(), *d, 0)) {
            base = *a;
            index = in.rt();
        } else if (auto b = eval(eval, in.rt(), *d, 0)) {
            base = *b;
            index = in.rs();
        } else {
            return false;
        }
        from = *d;
    }
    if (!base) return false;
    out.at = at;
    out.table = *base + offset;
    if (out.table & 3 || !image_->contains(out.table, 4)) return false;
    // The index's scaling (sll k, i, 2) and the bound (sltiu c, i, N).
    unsigned raw = index;
    uint32_t scale_at = from;
    if (const auto d = def(index, from)) {
        const Insn in = insn(*d);
        scale_at = *d;
        if (in.op == Op::sll && in.sa() == 2) raw = in.rt();
        else if (in.op == Op::addu && in.rs() == in.rt()) raw = 0;  // i+i, then again: rarely; give up on the bound
        else return false;
    }
    std::optional<uint32_t> count;
    // The bound can be far before the jump (the compiler schedules the table's load late): look further back.
    const uint32_t bound_floor = at - f.start > 256 * 4 ? at - 256 * 4 : f.start;
    for (uint32_t a = scale_at; a > bound_floor && raw;) {
        a -= 4;
        const Insn in = insn(a);
        if (in.op == Op::sltiu && in.rs() == raw) {
            count = in.uimm() == 0 ? 0u : static_cast<uint32_t>(in.simm());
            break;
        }
        // The index changes before: no bound (unless in a likely branch's delay slot: that runs only when taken).
        if (gpr_written(in) == static_cast<int>(raw) && !is_likely(insn(a - 4).op)) break;
    }
    out.targets.clear();
    if (count && *count > 0 && *count < 4096) {
        out.proven = true;
        for (uint32_t i = 0; i < *count; ++i) {
            if (!image_->contains(out.table + 4 * i, 4)) return false;
            const uint32_t t = image_->read32(out.table + 4 * i);
            if (!in_text(t)) return false;
            out.targets.push_back(t);
        }
        return true;
    }
    // No bound found: entries while they point into this function's neighbourhood.
    out.proven = false;
    for (uint32_t i = 0; i < 1024 && image_->contains(out.table + 4 * i, 4); ++i) {
        const uint32_t t = image_->read32(out.table + 4 * i);
        if (!in_text(t) || t < f.start || t >= f.bound) break;
        out.targets.push_back(t);
    }
    return !out.targets.empty();
}

// ---- exploring one function -----------------------------------------------------------------------------------

Function Cfg::explore(uint32_t start, Origin origin, uint32_t bound, const std::set<uint32_t>& pads) const {
    Function f;
    f.start = start;
    f.bound = bound;
    f.origin = origin;
    std::set<uint32_t> seen;
    std::vector<uint32_t> work{start};
    for (uint32_t p : pads) {
        f.pads.insert(p);
        f.labels.insert(p);
        work.push_back(p);
    }
    auto inside = [&](uint32_t a) { return a >= start && a < bound; };
    auto go = [&](uint32_t a, bool is_jump_target, bool is_j = false) {
        if (inside(a)) {
            if (is_jump_target) f.labels.insert(a);
            work.push_back(a);
        } else if (is_j) {
            f.tails.insert(a);
        } else if (is_jump_target) {
            f.branches_out.insert(a);
        } else {
            f.falls_through = true;
        }
    };
    while (!work.empty()) {
        uint32_t a = work.back();
        work.pop_back();
        while (true) {
            if (!seen.insert(a).second) break;
            const Insn in = insn(a);
            if (!in.valid()) {
                f.bad.push_back(a);
                break;
            }
            if (!has_delay_slot(in.op)) {
                if (in.op == Op::eret) break;
                if (!inside(a + 4)) {
                    // Running off the end after a `break` (and nops): an exception that doesn't come back.
                    uint32_t b = a;
                    while (b > start && word(b) == 0) b -= 4;
                    if (insn(b).op != Op::break_) f.falls_through = true;
                    break;
                }
                a += 4;
                continue;
            }
            // The delay slot.
            const uint32_t slot = a + 4;
            if (!inside(slot)) {
                f.bad.push_back(a);
                break;
            }
            const Insn ds = insn(slot);
            seen.insert(slot);
            if (!ds.valid() || has_delay_slot(ds.op)) f.bad.push_back(slot);
            const uint32_t next = a + 8;
            switch (in.op) {
            case Op::j: {
                const uint32_t t = in.jump_target(a);
                go(t, true, true);
                break;
            }
            case Op::jal:
                f.calls.insert(in.jump_target(a));
                go(next, false);
                break;
            case Op::jalr:
                f.indirect_calls.push_back(a);
                go(next, false);
                break;
            case Op::jr:
                if (in.rs() == 31) {
                    f.returns.push_back(a);
                } else {
                    JumpTable t;
                    if (read_table(f, a, t)) {
                        for (uint32_t x : t.targets) go(x, true);
                        f.tables.push_back(std::move(t));
                    } else {
                        f.indirect_jumps.push_back(a);
                    }
                }
                break;
            case Op::bltzal:
            case Op::bgezal:
            case Op::bltzall:
            case Op::bgezall:
                f.calls.insert(in.branch_target(a));
                go(next, false);
                break;
            default:  // conditional branches (and b)
                go(in.branch_target(a), true);
                if (!is_unconditional(in)) go(next, false);
                break;
            }
            break;
        }
    }
    f.insns.assign(seen.begin(), seen.end());
    f.end = f.insns.empty() ? start : f.insns.back() + 4;
    // Non-local jumps: a jr (not ra, not a switch) in a function that loads sp from memory (a context restore).
    if (!f.indirect_jumps.empty()) {
        bool loads_sp = false;
        for (uint32_t a : f.insns) {
            const Insn in = insn(a);
            if ((in.op == Op::lw || in.op == Op::ld || in.op == Op::lq) && in.rt() == 29) loads_sp = true;
        }
        if (loads_sp) f.nonlocal_jumps.insert(f.indirect_jumps.begin(), f.indirect_jumps.end());
    }
    // a target that is a delay slot of a reached branch is fine; a label never reached is impossible by construction
    return f;
}

// ---- the whole program ----------------------------------------------------------------------------------------

bool Cfg::plausible_start(uint32_t a) const {
    if (!in_text(a) || word(a) == 0 || !insn(a).valid()) return false;
    if (a > lo_ && insn(a - 4).op == Op::eret) return true;  // eret has no delay slot
    // Back over padding (zero words) to the previous function's last word: a jump's delay slot, or the jump itself
    // (its delay slot a nop).
    uint32_t y = a;
    do {
        if (y <= lo_) return true;
        y -= 4;
    } while (word(y) == 0 && y > lo_ && a - y < 64);
    // jr, j, eret, or b (a function may end with a loop's unconditional branch back).
    auto ends = [&](uint32_t x) {
        const Insn in = insn(x);
        return in.op == Op::jr || in.op == Op::j || in.op == Op::eret ||
               (is_unconditional(in) && !is_link(in.op));
    };
    if (y + 4 == a) return y >= lo_ + 4 && ends(y - 4);  // no padding: y is the delay slot
    return ends(y) || (y >= lo_ + 4 && ends(y - 4));
}

// addiu sp, sp, -n: a function that makes a stack frame.
static bool prologue_word(uint32_t w) { return (w >> 16) == 0x27BD && (w & 0x8000); }

void Cfg::compute_areas() {
    // The main area: up to the end of the last function the strong evidence (entry, calls, tail calls) reaches, and
    // anything found below that. Past it, islands: chains of functions with less than 4 KiB between them.
    code_end_ = lo_;
    for (const auto& [a, f] : functions_)
        if (f.origin <= Origin::TailCall || a < code_end_) code_end_ = std::max(code_end_, f.end);
    areas_.assign(1, {lo_, code_end_});
    for (auto it = functions_.lower_bound(code_end_); it != functions_.end(); ++it) {
        const auto& [a, f] = *it;
        if (areas_.size() > 1 && a <= areas_.back().second + 4096) areas_.back().second = std::max(areas_.back().second, f.end);
        else areas_.emplace_back(a, f.end);
    }
}

bool Cfg::in_area(uint32_t a) const {
    auto it = std::upper_bound(areas_.begin(), areas_.end(), std::pair{a, ~0u});
    if (it == areas_.begin()) return false;
    --it;
    return a >= it->first && a < it->second;
}

// Explores every start (bound: the next start) and collects the strong evidence: calls and `j` tail calls.
void Cfg::explore_all(std::map<uint32_t, Origin>& found) {
    functions_.clear();
    std::vector<std::pair<uint32_t, Origin>> upgraded;
    for (auto it = starts_.begin(); it != starts_.end(); ++it) {
        const auto next = std::next(it);
        const uint32_t bound = next == starts_.end() ? hi_ : next->first;
        Function f = explore(it->first, it->second, bound);
        auto add = [&](uint32_t a, Origin o) {
            if (!in_text(a) || !insn(a).valid()) return;
            if (const auto s = starts_.find(a); s != starts_.end()) {
                if (o < s->second) upgraded.emplace_back(a, o);  // a gap start that turns out to be called
                return;
            }
            rejected_.erase(a);  // strong evidence wins over an earlier rejection
            auto [i, inserted] = found.emplace(a, o);
            if (!inserted && o < i->second) i->second = o;
        };
        for (uint32_t c : f.calls) add(c, Origin::Call);
        for (uint32_t t : f.tails) add(t, Origin::TailCall);
        functions_.emplace(f.start, std::move(f));
    }
    for (const auto& [a, o] : upgraded) {
        starts_[a] = std::min(starts_[a], o);
        functions_[a].origin = starts_[a];
    }
}

void Cfg::run() {
    starts_[image_->entry] = Origin::Entry;
    rounds_ = 0;
    // Weak evidence comes in stages, each one only once everything before it has settled.
    for (int stage = 0; stage < 4 && rounds_ < 1000;) {
        // The strong evidence to a fixed point.
        while (rounds_ < 1000) {
            ++rounds_;
            std::map<uint32_t, Origin> found;
            explore_all(found);
            // A weak start that reaches a word that doesn't decode, or runs into the next start, isn't a function.
            bool dropped = false;
            auto reject = [&](uint32_t a) {
                const auto it = starts_.find(a);
                if (it == starts_.end() || it->second <= Origin::TailCall) return;
                rejected_.insert(a);
                starts_.erase(it);
                dropped = true;
            };
            for (const auto& [a, f] : functions_) {
                // A weak start that reaches a word that doesn't decode isn't a function; one that a function runs
                // into, or that a function's branch reaches, is that function's code.
                if (!f.bad.empty() && f.origin > Origin::TailCall) {
                    reject(a);
                    continue;
                }
                if (!f.falls_through && f.branches_out.empty()) continue;
                // Explore it again up to the next strong start: every weak start its code reaches goes.
                auto next = starts_.upper_bound(a);
                while (next != starts_.end() && next->second > Origin::TailCall) ++next;
                const Function g = explore(a, f.origin, next == starts_.end() ? hi_ : next->first);
                // (also those its reach passes: dead code a gap start was put at, inside it)
                for (auto w = starts_.upper_bound(a); w != next && w->first < g.end;) reject((w++)->first);
            }
            if (std::getenv("QILIN_CFG_DEBUG")) std::fprintf(stderr, "round %d stage %d: found %zu dropped %d starts %zu\n", rounds_, stage, found.size(), int(dropped), starts_.size());
            if (found.empty() && !dropped) break;
            for (const auto& [a, o] : found) starts_.emplace(a, o);
        }
        compute_areas();
        // What no function reaches, below the end, and the jump tables' words.
        std::set<uint32_t> table_words;
        for (const auto& [a, f] : functions_)
            for (const auto& t : f.tables)
                for (uint32_t i = 0; i < t.targets.size(); ++i) table_words.insert(t.table + 4 * i);
        std::vector<uint8_t> reached((hi_ - lo_) / 4, 0);
        for (const auto& [s, f] : functions_)
            for (uint32_t x : f.insns) reached[(x - lo_) / 4] = 1;
        auto in_gap = [&](uint32_t x) {
            return in_text(x) && in_area(x) && !reached[(x - lo_) / 4] && !table_words.contains(x);
        };
        std::map<uint32_t, Origin> weak;
        std::set<uint32_t> in_pointer_table;  // targets of data words next to another code address (ctor lists, vtables)
        auto add = [&](uint32_t x, Origin o) {
            if (!in_text(x) || starts_.contains(x) || rejected_.contains(x) || reached[(x - lo_) / 4]) return;
            if (in_area(x)) {
                if (in_gap(x) && plausible_start(x)) weak.emplace(x, o);
                return;
            }
            // A new island of code past the data: only a function that makes a stack frame (or follows another's
            // end) and explores cleanly: returns, calls and jumps only to instructions, never off its end.
            const bool after_padding = (x & 7) == 0 && x >= lo_ + 4 && word(x - 4) == 0 && in_pointer_table.contains(x);
            if (o == Origin::Gap || !(plausible_start(x) || prologue_word(word(x)) || after_padding)) return;
            auto next = starts_.upper_bound(x);
            const Function g = explore(x, o, next == starts_.end() ? hi_ : next->first);
            bool ok = g.bad.empty() && !g.falls_through && g.branches_out.empty() &&
                      (!g.returns.empty() || !g.tails.empty());
            // its calls and jumps go to code already known (an island's code calls the main program's)
            for (uint32_t t : g.calls) ok = ok && in_text(t) && insn(t).valid() && (in_area(t) || starts_.contains(t));
            for (uint32_t t : g.tails) ok = ok && in_text(t) && insn(t).valid() && (in_area(t) || starts_.contains(t));
            // and no padding inside it (four zero words in a row: data, or two functions)
            for (size_t i = 0; ok && i + 3 < g.insns.size(); ++i)
                if (g.insns[i + 3] == g.insns[i] + 12 && word(g.insns[i]) == 0 && word(g.insns[i] + 4) == 0 &&
                    word(g.insns[i] + 8) == 0 && word(g.insns[i] + 12) == 0)
                    ok = false;
            if (std::getenv("QILIN_CFG_DEBUG"))
                std::fprintf(stderr, "island candidate 0x%08x (%s): %s bad %zu falls %d out %zu ret %zu\n", x, origin_name(o),
                             ok ? "ok" : "no", g.bad.size(), int(g.falls_through), g.branches_out.size(), g.returns.size());
            if (ok) weak.emplace(x, o);
        };
        if (stage == 0) {
            // Gaps that hold code: the first instruction past the padding of a gap that follows a function's end.
            // Each gap's first plausible start, explored at once (bounded by the next start) to see where the
            // next gap begins: so one pass finds a run of functions nothing calls directly.
            for (uint32_t x = lo_; x < hi_; x += 4) {
                if (!in_gap(x)) continue;
                const size_t before = weak.size();
                add(x, Origin::Gap);
                if (weak.size() == before) continue;
                auto next = starts_.upper_bound(x);
                const uint32_t bound = next == starts_.end() ? hi_ : next->first;
                const Function g = explore(x, Origin::Gap, bound);
                if (!g.bad.empty() || g.falls_through) {
                    weak.erase(x);
                    rejected_.insert(x);
                    continue;
                }
                for (uint32_t y : g.insns) reached[(y - lo_) / 4] = 1;
            }
        } else if (stage == 1) {
            // Constants built in code: lui r, hi then addiu/ori r', r, lo, in address order within a function.
            constants_.clear();
            for (const auto& [s, f] : functions_) {
                uint32_t hi[32] = {};
                bool have[32] = {};
                for (uint32_t x : f.insns) {
                    const Insn in = insn(x);
                    if (in.op == Op::lui) {
                        hi[in.rt()] = in.uimm() << 16;
                        have[in.rt()] = true;
                        continue;
                    }
                    if ((in.op == Op::addiu || in.op == Op::ori) && have[in.rs()]) {
                        const uint32_t v = in.op == Op::addiu ? hi[in.rs()] + static_cast<uint32_t>(in.simm())
                                                              : (hi[in.rs()] | in.uimm());
                        if (in_text(v)) constants_.insert(v);
                    }
                    const int w = gpr_written(in);
                    if (w > 0) have[w] = false;
                }
            }
            for (uint32_t v : constants_) add(v, Origin::Constant);
        } else if (stage == 2) {
            // Code addresses in the data (constructor lists, callback and handler tables).
            data_pointers_.clear();
            for (uint32_t x = lo_; x + 4 <= image_->end(); x += 4) {
                // Every word that isn't reached code or a jump table (pointer tables sit inside code areas too).
                if (in_text(x) && (reached[(x - lo_) / 4] || table_words.contains(x))) continue;
                const uint32_t v = image_->read32(x);
                auto is_ptr = [&](uint32_t y) {
                    if (!image_->contains(y, 4)) return false;
                    const uint32_t u = image_->read32(y);
                    return in_text(u) && insn(u).valid() && word(u) != 0;
                };
                if (in_text(v) && (is_ptr(x - 4) || is_ptr(x + 4))) in_pointer_table.insert(v);
                if (in_text(v)) {
                    data_pointers_.push_back({x, v});
                    add(v, Origin::DataPointer);
                }
            }
        }
        if (weak.empty()) {
            ++stage;
            continue;
        }
        for (const auto& [x, o] : weak) starts_.emplace(x, o);
        stage = 0;  // new code: look at the gaps again first
    }
    table_words_.clear();
    for (const auto& [a, f] : functions_)
        for (const auto& t : f.tables)
            for (uint32_t i = 0; i < t.targets.size(); ++i) table_words_.insert(t.table + 4 * i);
    compute_areas();
    find_pads();
    account();
    find_entry_patches();
}

void Cfg::find_entry_patches() {
    for (const auto& [start, f] : functions_) {
        // The shape: lui r, 0x0800 (the j opcode), a srl by 2, an or and a store in the same function.
        bool j_op = false, srl2 = false, orr = false, store = false;
        for (uint32_t a : f.insns) {
            const Insn in = insn(a);
            if (in.op == Op::lui && in.uimm() == 0x0800) j_op = true;
            else if (in.op == Op::srl && in.sa() == 2) srl2 = true;
            else if (in.op == Op::or_) orr = true;
            else if (in.op == Op::sw) store = true;
        }
        if (!(j_op && srl2 && orr && store)) continue;
        // The tables it addresses (lui hi; addiu lo): {site, target} pairs of function starts up to a zero word.
        uint32_t hi[32] = {};
        bool has_hi[32] = {};
        for (uint32_t a : f.insns) {
            const Insn in = insn(a);
            if (in.op == Op::lui) {
                hi[in.rt()] = in.uimm() << 16;
                has_hi[in.rt()] = true;
                continue;
            }
            if (in.op != Op::addiu || !has_hi[in.rs()]) continue;
            const uint32_t table = hi[in.rs()] + static_cast<uint32_t>(in.simm());
            if ((table & 3) != 0 || !image_->contains(table, 8)) continue;
            std::vector<std::pair<uint32_t, uint32_t>> pairs;
            uint32_t at = table;
            bool ok = true;
            while (image_->contains(at, 8)) {
                const uint32_t site = image_->read32(at), target = image_->read32(at + 4);
                if (site == 0) break;
                if (!is_start(site) || !is_start(target)) {
                    ok = false;
                    break;
                }
                pairs.emplace_back(site, target);
                at += 8;
            }
            if (!ok || pairs.empty()) continue;
            for (const auto& [site, target] : pairs) patched_[site] = target;
        }
    }
}

// Landing pads (docs/ee-lift.md, "Non-local control"): in a function that keeps a frame pointer (`move s8,sp` in
// its first instructions, as GCC does for a function with exception regions), each run of unreached instructions
// that starts right after an unconditional branch's delay slot. The runtime's unwinder enters one by restoring the
// context and jumping there (a non-local jump); nothing in the code branches to it. A candidate stays only if the
// function, explored with it, still reaches only valid words inside its bound.
void Cfg::find_pads() {
    for (auto& [a, f] : functions_) {
        bool frame_pointer = false;
        for (size_t i = 0; i < f.insns.size() && i < 24; ++i) {
            const Insn in = insn(f.insns[i]);
            if ((in.op == Op::addu || in.op == Op::daddu || in.op == Op::or_) && in.rd() == 30 &&
                ((in.rs() == 29 && in.rt() == 0) || (in.rs() == 0 && in.rt() == 29)))
                frame_pointer = true;
        }
        if (!frame_pointer) continue;
        std::set<uint32_t> pads;
        for (size_t i = 1; i < f.insns.size(); ++i) {
            const uint32_t slot = f.insns[i - 1], x = slot + 4;
            if (f.insns[i] == x || x >= f.end || word(x) == 0 || !insn(x).valid()) continue;
            const Insn br = insn(slot - 4);
            if (!has_delay_slot(br.op) || !is_unconditional(br) || is_link(br.op) || br.op == Op::jr) continue;
            const Function g = explore(a, f.origin, f.bound, {x});
            if (g.bad.empty() && g.falls_through == f.falls_through && g.branches_out == f.branches_out &&
                g.calls.size() >= f.calls.size())
                pads.insert(x);
        }
        if (pads.empty()) continue;
        Function g = explore(a, f.origin, f.bound, pads);
        if (!g.bad.empty()) continue;
        f = std::move(g);
    }
}

void Cfg::account() {
    coverage_ = {};
    std::vector<uint8_t> code((hi_ - lo_) / 4, 0);
    for (const auto& [s, f] : functions_) {
        for (uint32_t a = f.start; a < f.end; a += 4)
            if (!code[(a - lo_) / 4]) code[(a - lo_) / 4] = 2;
        for (uint32_t a : f.insns) code[(a - lo_) / 4] = 1;
    }
    uint32_t span_lo = 0;
    bool in_span = false;
    for (uint32_t a = lo_; a < hi_; a += 4) {
        ++coverage_.words;
        bool unknown = false;
        if (code[(a - lo_) / 4] == 1) ++coverage_.code;
        else if (table_words_.contains(a)) ++coverage_.tables;
        else if (!in_area(a)) ++coverage_.data;
        else if (is_padding(word(a))) ++coverage_.padding;
        else if (code[(a - lo_) / 4] == 2 && insn(a).valid()) ++coverage_.dead;
        else if (insn(a).op == Op::jr && insn(a).rs() == 31 && a >= lo_ + 8 && code[(a - lo_) / 4 - 1] == 1 &&
                 insn(a - 8).op == Op::jr)
            ++coverage_.dead;  // a second `jr ra` after a return's delay slot (the SDK's kernel-call stubs)
        else {
            ++coverage_.unknown;
            unknown = true;
        }
        if (unknown && !in_span) {
            span_lo = a;
            in_span = true;
        } else if (!unknown && in_span) {
            coverage_.unknown_spans.emplace_back(span_lo, a);
            in_span = false;
        }
    }
    if (in_span) coverage_.unknown_spans.emplace_back(span_lo, hi_);
}

std::string Cfg::summary() const {
    std::string s;
    size_t out = 0, by_origin[6] = {}, tables = 0, proven = 0, entries = 0, icalls = 0, ijumps = 0, bad = 0, falls = 0,
           nonlocal = 0, pads = 0, with_pads = 0;
    for (const auto& [a, f] : functions_) {
        ++by_origin[static_cast<int>(f.origin)];
        tables += f.tables.size();
        for (const auto& t : f.tables) {
            proven += t.proven;
            entries += t.targets.size();
        }
        icalls += f.indirect_calls.size();
        ijumps += f.indirect_jumps.size();
        nonlocal += f.nonlocal_jumps.size();
        pads += f.pads.size();
        with_pads += !f.pads.empty();
        bad += f.bad.size();
        falls += f.falls_through;
        out += f.branches_out.size();
    }
    s += std::format("executable range 0x{:08x}..0x{:08x}, code ends at 0x{:08x} ({} rounds)\n", lo_, hi_, code_end_,
                     rounds_);
    for (size_t i = 1; i < areas_.size(); ++i)
        s += std::format("code island 0x{:08x}..0x{:08x}\n", areas_[i].first, areas_[i].second);
    s += std::format("functions: {}", functions_.size());
    for (int i = 0; i < 6; ++i) s += std::format("  {} {}", origin_name(static_cast<Origin>(i)), by_origin[i]);
    s += std::format("\nswitches: {} ({} with a proven bound), {} table entries\n", tables, proven, entries);
    s += std::format("indirect calls (jalr): {}, indirect jumps (jr, not ra, not a switch): {}, of them non-local: {}\n",
                     icalls, ijumps, nonlocal);
    s += std::format("landing pads: {} in {} functions\n", pads, with_pads);
    s += std::format("falls into the next function: {}, branches out of their function: {}, bad words reached: {}, weak starts rejected: {}\n", falls, out, bad, rejected_.size());
    s += std::format("code constants (lui/addiu): {}, code addresses in data: {}\n", constants_.size(),
                     data_pointers_.size());
    {
        // Code addresses that aren't function starts: an indirect call there would stop the game (bus->unlifted).
        size_t c_start = 0, c_label = 0, d_start = 0, d_label = 0;
        std::vector<uint32_t> c_labels;
        auto reached_code = [&](uint32_t v) {
            auto it = functions_.upper_bound(v);
            if (it == functions_.begin()) return false;
            const auto& g = std::prev(it)->second;
            return std::binary_search(g.insns.begin(), g.insns.end(), v);
        };
        for (uint32_t v : constants_) {
            if (functions_.contains(v)) ++c_start;
            else if (reached_code(v)) {
                ++c_label;
                c_labels.push_back(v);
            }
        }
        for (const auto& p : data_pointers_) {
            if (functions_.contains(p.target)) ++d_start;
            else if (reached_code(p.target)) ++d_label;
        }
        s += std::format("code constants at function starts: {}, inside functions: {}", c_start, c_label);
        for (size_t i = 0; i < c_labels.size() && i < 8; ++i) s += std::format(" 0x{:08x}", c_labels[i]);
        s += std::format("\ndata words equal to function starts: {}, to other reached instructions: {} (most are not pointers)\n",
                         d_start, d_label);
    }
    const Coverage& c = coverage_;
    s += std::format("words: {}  code {}  padding {}  jump tables {}  data {}  dead {}  unknown {}\n", c.words, c.code,
                     c.padding, c.tables, c.data, c.dead, c.unknown);
    for (size_t i = 0; i < c.unknown_spans.size() && i < 40; ++i)
        s += std::format("  unknown 0x{:08x}..0x{:08x} ({} words)\n", c.unknown_spans[i].first,
                         c.unknown_spans[i].second, (c.unknown_spans[i].second - c.unknown_spans[i].first) / 4);
    for (const auto& [a, f] : functions_) {
        for (uint32_t b : f.bad) s += std::format("  bad word at 0x{:08x} in fn 0x{:08x} ({})\n", b, a, origin_name(f.origin));
        for (uint32_t j : f.indirect_jumps)
            s += std::format("  {} jump at 0x{:08x} in fn 0x{:08x}\n", f.nonlocal_jumps.contains(j) ? "non-local" : "indirect", j, a);
        for (uint32_t p : f.pads) s += std::format("  landing pad 0x{:08x} in fn 0x{:08x}\n", p, a);
        for (uint32_t t : f.branches_out) s += std::format("  branch out to 0x{:08x} from fn 0x{:08x}\n", t, a);
        for (const auto& t : f.tables)
            if (!t.proven)
                s += std::format("  switch at 0x{:08x} in fn 0x{:08x}: no bound found, table 0x{:08x} read as {} entries\n",
                                 t.at, a, t.table, t.targets.size());
        if (f.falls_through) s += std::format("  fn 0x{:08x} ({}) runs into 0x{:08x}\n", a, origin_name(f.origin), f.bound);
    }
    return s;
}

}  // namespace qilin::ee
