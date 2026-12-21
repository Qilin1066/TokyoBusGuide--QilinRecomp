// Function discovery and control-flow recovery for the EE program (the boot ELF), docs/ee-lift.md.
//
// What the program gives: one RWX segment holding .text, then the read-only and writable data, no symbols, the gp
// value in .reginfo. Every instruction is an aligned little-endian word with a delay slot after every branch and
// jump. What has to be found: where the code ends, every function start (the entry, `jal` targets, `j` tail calls,
// code addresses built with lui/addiu, code addresses stored in the data: constructor lists, callbacks, thread
// entries), and every switch's jump table (GCC keeps them in .rodata):
//     sltiu  rC, rI, N          the bound (and `beqz rC, default`)
//     sll    rS, rI, 2
//     lui    rB, %hi(table)     (or addiu rB, gp, %gp_rel(table))
//     addu   rB, rB, rS
//     lw     rT, %lo(table)(rB)
//     jr     rT
//
// Pipeline (repeated until no new start turns up):
//   1. Explore every known start by recursive descent, bounded by the next known start. A branch or `j` past the
//      bound is a tail call and its target a start; `jr` through a register read from a jump table is a switch.
//   2. The code ends after the last function reached from the entry by calls and jumps (later rounds may extend
//      it). Gaps below that end that hold instructions are functions nothing calls directly (reached only through
//      pointers): their first instruction is a start.
//   3. Code addresses in constants (lui/addiu pairs) and in the data become starts when they fall in a gap.
// Then every word is accounted for: code, padding (zero words between functions), a jump table, data (past the
// code's end), or unknown (in the code, but none of these).
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "ee.hpp"
#include "ps2elf.hpp"

namespace qilin::ee {

struct JumpTable {
    uint32_t at = 0;                // the jr
    uint32_t table = 0;             // the table's address
    std::vector<uint32_t> targets;  // in index order
    bool proven = false;            // its size is the sltiu bound the code checks the index against
};

// How a function was found, strongest evidence first.
enum class Origin : uint8_t { Entry, Call, TailCall, Constant, DataPointer, Gap };
const char* origin_name(Origin o);

struct Function {
    uint32_t start = 0;
    uint32_t bound = 0;            // the next known start (exploring stops there)
    uint32_t end = 0;              // one past the highest instruction reached
    Origin origin = Origin::Call;
    std::vector<uint32_t> insns;   // addresses reached, ascending (delay slots included)
    std::set<uint32_t> labels;     // branch and table targets inside the function
    std::set<uint32_t> calls;      // jal/bal targets
    std::set<uint32_t> tails;      // targets of `j` out of the function (tail calls)
    std::set<uint32_t> branches_out;  // targets of conditional branches (and b) out of the function: should not exist
    std::vector<JumpTable> tables;
    std::vector<uint32_t> indirect_calls;  // jalr
    std::vector<uint32_t> indirect_jumps;  // jr through a register that is neither ra nor a switch
    // Of those, the non-local jumps: the function loads sp from memory before it (a context restore: the C++
    // runtime's __builtin_eh_return epilogue, a longjmp). Lifted as a throw to the landing pad's activation.
    std::set<uint32_t> nonlocal_jumps;
    // Landing pads: code nothing branches to that the runtime's unwinder enters by a non-local jump (dead code after
    // an unconditional branch in a function with a frame pointer); explored as part of the function.
    std::set<uint32_t> pads;
    std::vector<uint32_t> returns;         // jr ra
    std::vector<uint32_t> bad;             // a word reached that doesn't decode, or a branch in a delay slot
    bool falls_through = false;            // execution runs past `bound` into the next function
};

struct Coverage {
    uint64_t words = 0, code = 0, padding = 0, tables = 0, data = 0, dead = 0, unknown = 0;
    // dead: instructions inside a function's span that nothing reaches (after an unconditional branch: GCC leaves
    // some, e.g. a loop's increment after a `break`)
    std::vector<std::pair<uint32_t, uint32_t>> unknown_spans;  // [lo, hi)
};

struct DataPointer {
    uint32_t at = 0, target = 0;
};

class Cfg {
public:
    explicit Cfg(const ps2::LoadedImage& image);

    const ps2::LoadedImage& image() const { return *image_; }
    const std::map<uint32_t, Function>& functions() const { return functions_; }
    const Coverage& coverage() const { return coverage_; }
    uint32_t code_begin() const { return lo_; }
    uint32_t code_end() const { return code_end_; }  // first word past the main code area (.text)
    // Where code is: the main area from the start of the executable range, and islands of code past the data
    // (static constructors and other sections the linker put there), each [begin, end).
    const std::vector<std::pair<uint32_t, uint32_t>>& code_areas() const { return areas_; }
    int rounds() const { return rounds_; }
    // Code addresses stored in the data (one per word that holds one), and the constants built in code.
    const std::vector<DataPointer>& data_pointers() const { return data_pointers_; }
    const std::set<uint32_t>& code_constants() const { return constants_; }
    bool is_start(uint32_t a) const { return functions_.contains(a); }
    // Functions whose entry the game overwrites at run time with `j target; nop`, each with that target: found from
    // the patcher's shape (a function that builds `0x08000000 | x >> 2` and stores it) and the {site, target} table
    // it reads (pairs of function starts, ended by a zero word). tbg1: malloc/free/realloc/calloc to its pool.
    const std::map<uint32_t, uint32_t>& patched_entries() const { return patched_; }
    // Functions the port may run natively in place of the game's (identify.hpp's GameInfo::port_entries: tbg2's
    // frame rate, docs/machine.md "Frame rate"): lifted with the patched entries' redirect check, which the machine
    // answers. Throws std::runtime_error for an address that isn't a function start.
    void set_port_entries(std::span<const uint32_t> entries);
    const std::set<uint32_t>& port_entries() const { return port_; }
    Insn insn(uint32_t a) const;
    uint32_t word(uint32_t a) const;
    std::string summary() const;

private:
    void run();
    Function explore(uint32_t start, Origin origin, uint32_t bound, const std::set<uint32_t>& pads = {}) const;
    void find_pads();
    void find_entry_patches();
    bool read_table(const Function& f, uint32_t at, JumpTable& out) const;
    bool in_text(uint32_t a) const { return a >= lo_ && a < hi_ && (a & 3) == 0; }
    bool plausible_start(uint32_t a) const;
    void explore_all(std::map<uint32_t, Origin>& found);
    void account();
    void compute_areas();
    bool in_area(uint32_t a) const;

    const ps2::LoadedImage* image_;
    uint32_t lo_ = 0, hi_ = 0;  // the executable range the ELF gives (whole RWX segment)
    uint32_t code_end_ = 0;
    std::vector<std::pair<uint32_t, uint32_t>> areas_;
    std::vector<Insn> decoded_;
    std::map<uint32_t, Origin> starts_;
    std::map<uint32_t, Function> functions_;
    std::set<uint32_t> constants_;
    std::vector<DataPointer> data_pointers_;
    std::set<uint32_t> table_words_;  // addresses of jump table entries
    std::map<uint32_t, uint32_t> patched_;  // site -> target
    std::set<uint32_t> port_;               // GameInfo::port_entries
    std::set<uint32_t> rejected_;     // weak starts whose code didn't decode or ran into the next function
    Coverage coverage_;
    int rounds_ = 0;
};

}  // namespace qilin::ee
