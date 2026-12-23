// The VU microprogram translator: one program (its bytes and load address) to one C++ function
// `void vu<unit>_<hash>(qilin::rt::vu::Vu&, uint32_t start)` against runtime/include/qilin/rt/vu_ops.hpp.
//
// Shape (docs/vu.md, "Translation"): a switch at the top over every entry (the program's start, the instruction
// after each end, each branch target, each instruction after a branch), then one labelled block per entry,
// straight-line code to the block's branch (its delay slot inlined), its end (E bit: the next instruction, then
// return with tpc set) or the next entry. Within a block the lifter schedules issue cycles statically (FMAC
// latency 4 with stalls on VF fields, the divider's and EFU's latencies) and from that schedule decides what a
// flag read sees (MAC/status/clip from instructions whose results are not out yet are not visible), when Q and P
// change, and what a conditional branch reads from a VI the previous instruction writes. The registers the program
// names live in the function's locals, loaded at its top and written back to the Vu wherever it leaves or hands `vu`
// to a call (XGKICK, a patched branch's look-up, a stop): docs/vu.md, "Registers in locals".
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "vu.hpp"

namespace qilin {

struct VuProgram {
    unsigned unit = 1;
    uint32_t load = 0;             // instruction index in micro memory
    std::vector<uint32_t> words;   // lower, upper per instruction
    std::vector<uint32_t> extra_entries;  // starts known otherwise (absolute instruction indices)
    // Branches the game rewrites at run time (absolute index of a `B` -> every target the game can write there,
    // read from its table: docs/vu.md, "Branches the game patches"). Translated to go where micro memory's `B`
    // says, through the dispatch; the targets become entries.
    std::map<uint32_t, std::vector<uint32_t>> patched_branches;

    uint32_t size() const { return static_cast<uint32_t>(words.size() / 2); }
    uint64_t hash() const;
};

struct VuLiftOptions {
    bool all_entries = false;        // every instruction is an entry (for programs started at arbitrary places)
    // A conditional branch or jr/jalr reading a VI written by the instruction just before it sees the value from
    // before that write. Off: both games' programs branch on a VI loaded or computed just before (ilw then jr,
    // fcor then ibne), which only works with the new value (docs/vu.md, "The integer branch rule").
    bool branch_reads_old_vi = false;
    // Whether the MAC / status flags a program leaves behind can be read after it ends (by a later run of a program
    // that reads them; nothing else reads VU1's flags). On, the safe default: every value is as the hardware's.
    // `qilin vu` turns each off when no program of the game reads that flag. Either way an FMAC op computes its flags
    // only where an instruction can read them before they are overwritten (docs/vu.md, "Flags only where read").
    bool mac_live_at_exit = true;
    bool status_live_at_exit = true;
};

struct VuLiftStats {
    uint32_t instructions = 0, entries = 0, blocks = 0;
    uint32_t delayed_flag_reads = 0;   // flag reads that see an older value than the latest write
    uint32_t flag_sets_in_flight = 0;  // FSSET/FCSET issued while an upper write of those flags is in flight
    uint32_t late_flag_writes = 0;     // upper flag writes put in the registers when they land (something reads or
                                       // sets those flags while they are in flight)
    uint32_t early_q_reads = 0;        // Q/P reads before a pending result lands (they see the old Q/P)
    uint32_t old_vi_branches = 0;      // branches that read a VI the previous instruction wrote
    uint32_t invalid = 0;              // undefined instructions (translated to a runtime stop)
    uint32_t flag_ops = 0;             // upper ops that set MAC/status
    uint32_t flagless_ops = 0;         // ... of which translated without their flags (nothing can read them)
    // Block boundaries (docs/vu.md, "Block boundaries"): edges into an entry with a result still in flight, the
    // successor reads of Q/P/flags before such a result lands (the translation, draining at the block's end, gives
    // them the new value), the edges where the successor waits for a VF result in flight and the cycles that costs
    // (not counted by the translation), and JR/JALR edges with anything in flight with the reads that would see an
    // old value at any entry they might go to.
    uint32_t boundary_edges_in_flight = 0, boundary_value_hazards = 0, boundary_stall_edges = 0,
             boundary_stall_cycles = 0, boundary_through_register = 0, boundary_possible_hazards = 0;
};

struct VuLifted {
    std::string name;   // "vu1_0123456789abcdef"
    std::string code;   // the definition (needs qilin/rt/vu_ops.hpp)
    std::vector<uint32_t> entries;
    std::vector<uint32_t> patched;  // the patched branches' sites (sorted)
    VuLiftStats stats;
    std::vector<std::string> boundary_notes;  // each value hazard at a block boundary: "<from> -> <to>: <what> at <site>"
};

std::string vu_fn_name(unsigned unit, uint64_t hash);

VuLifted vu_lift(const VuProgram& program, const VuLiftOptions& options = {});

}  // namespace qilin
