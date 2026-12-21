// Finding the VU microprograms a game uploads, and `qilin vu` (docs/vu.md, "Where the programs are").
//
// Two forms are recognised in a block of bytes (the boot ELF's loaded image, or a disc file):
//  - DMA packets carrying VIF MPG commands: a DMA tag (cnt/next/call/ret/end with the data after it; ref/refe/refs
//    pointing at it), its VIF stream parsed command by command (NOP, STCYCL, OFFSET, BASE, ITOP, STMOD, MSKPATH3,
//    MARK, FLUSH*, MSCAL/MSCALF/MSCNT, STMASK, STROW, STCOL, MPG, DIRECT/DIRECTHL, UNPACK) to its end; every MPG's
//    instructions must decode. Contiguous MPGs of one packet make one program; MSCALs in the packets are entries.
//  - Raw microcode that the program uploads by building the MPG at run time: clusters of VU NOP pairs, extended over
//    valid instructions and cut where the EE code refers to (lui/addiu, lui/ori pairs: the upload's start and end).
//    The load address is not in the data: 0 is assumed (docs/vu.md says how it was checked for each game).
#pragma once

#include <cstdint>
#include <span>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "command.hpp"
#include "vu_lift.hpp"

namespace qilin {

struct FoundVu {
    VuProgram program;
    std::string form;      // "mpg packet" or "raw"
    uint32_t address = 0;  // where it is: EE address (ELF) or file offset
    std::string where;     // "ELF" or the disc file's path
    std::string note;
};

// `base`: the address of bytes[0]. `refs`: addresses the code refers to (for raw blobs; empty: none known).
std::vector<FoundVu> vu_find(std::span<const uint8_t> bytes, uint32_t base, std::span<const uint32_t> refs,
                             const std::string& where);

// 32-bit constants made by lui + addiu/ori in `code` (the EE's instructions at `base`).
std::vector<uint32_t> ee_address_constants(std::span<const uint8_t> code, uint32_t base);

// A VU branch the game rewrites at run time (docs/vu.md, "Branches the game patches"): EE code that builds an MPG of
// one instruction at `site` whose lower word is `B (table[i] - (site + 1)) & 0x7ff`, the target a word loaded from
// `table` (indexed). `targets`: the table's words (up to the first that is no instruction index).
struct VuBranchPatch {
    uint32_t site = 0;      // instruction index in micro memory
    uint32_t table = 0;     // EE address of the targets
    uint32_t ee_at = 0;     // where the EE code builds the B
    std::vector<uint32_t> targets;
};

// Found by following constants through straight-line EE code (lui/addiu/ori, an indexed load from a constant
// base, subu, andi 0x7ff, or with 0x40000000 and with an MPG header 0x4a01xxxx). `image` at `image_base`: the
// loaded ELF (the tables are read from it).
std::vector<VuBranchPatch> vu_branch_patches(std::span<const uint8_t> code, uint32_t code_base,
                                             std::span<const uint8_t> image, uint32_t image_base);

// Removes from `out` the translations (vu0_/vu1_ + 16 hex digits + .cpp) an earlier `qilin vu` wrote that `kept` (this
// run's program names) doesn't name: the build compiles every .cpp in the folder, and a program of an earlier run
// (--scan-disc's, or the other game's) stayed in it for good. Returns how many were removed.
size_t remove_stale_vu_files(const std::filesystem::path& out, const std::set<std::string>& kept);

// qilin vu <game> [--out <dir>] [--disasm] [--scan-disc] [--all-entries]
int cmd_vu(const cli::Args& args);

}  // namespace qilin
