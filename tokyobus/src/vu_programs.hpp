// The VUs at run time: their memories, and the translated microprograms (`qilin vu`) run when the VIF starts them
// (docs/vu.md, "At run time"). No VU code is interpreted: MSCAL/MSCNT find the translation whose instructions are
// what micro memory holds, and an unknown program stops the game with its hash and load address.
//
// The machine (part I) wires Ports::vu_data/vu_code to data()/code(), vu_run to run(), vu_code_written to
// code_written(), vu_tops to tops(), and sets `gif` (XGKICK's PATH1) before anything runs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <span>
#include <vector>

#include "qilin/rt/vu.hpp"

// The game's translations: vu_programs_table.cpp, written by `qilin vu <game> --out <gen dir>` (an empty table holds
// one entry with fn == nullptr and kVuProgramCount 0). Pass std::span(kVuPrograms, kVuProgramCount) to VuUnits.
extern const qilin::rt::vu::ProgramEntry kVuPrograms[];
extern const std::size_t kVuProgramCount;

namespace tokyobus {

using qilin::rt::vu::ProgramEntry;
using qilin::rt::vu::Vu;

inline constexpr uint32_t kVuRunContinue = ~0u;  // run(): from where the last program stopped (MSCNT)

class VuUnits {
public:
    // `programs`: the game's table (kVuPrograms; entries with fn == nullptr are ignored).
    explicit VuUnits(std::span<const ProgramEntry> programs);
    VuUnits(const VuUnits&) = delete;
    VuUnits& operator=(const VuUnits&) = delete;

    Vu& vu(unsigned unit) { return vu_[unit & 1]; }
    uint8_t* data(unsigned unit) { return data_[unit & 1].data(); }
    uint8_t* code(unsigned unit) { return reinterpret_cast<uint8_t*>(code_[unit & 1].data()); }
    uint32_t code_bytes(unsigned unit) const { return (unit & 1) ? 16384u : 4096u; }

    // Micro memory changed at [address, address + bytes) (MPG, or the EE writing it): the next run matches again.
    void code_written(unsigned unit, uint32_t address, uint32_t bytes);
    // MPG through here (tests, or a machine that doesn't write micro memory itself): `count` instructions at `pc`.
    void upload(unsigned unit, uint32_t pc, const uint32_t* words, uint32_t count);
    void tops(unsigned unit, uint32_t itop, uint32_t top);
    // MSCAL/MSCALF (pc: instruction index) or MSCNT (kVuRunContinue): the program runs to its end.
    void run(unsigned unit, uint32_t pc);
    // Runs a program by its hash (it must be the one in micro memory at its load address).
    void run_hash(unsigned unit, uint64_t hash, uint32_t pc);

    // What the program in micro memory at `pc` is (nullptr: none of the translations).
    const ProgramEntry* lookup(unsigned unit, uint32_t pc);

    // XGKICK: the GIF packet(s) at a quadword of VU1 data memory, by PATH1 (the machine sends them to the GS).
    std::function<void(std::span<const qilin::rt::ee::U128> qwords)> gif;

    // Development aids (docs/vu.md, "Checking a change against the game"): TOKYOBUS_VU_RECORD=<file>,<every>,<max>
    // writes every n-th VU1 run (the state, data and micro memory before; the state, data memory and the XGKICKs
    // after) to a file, at most <max> runs; replay() runs a recorded file's programs again from their recorded
    // states with this build's translations and compares everything, bit for bit. Returns the mismatches (-1: the
    // file can't be read).
    int replay(const char* path);

    uint64_t runs(unsigned unit) const { return runs_[unit & 1]; }
    uint64_t matches(unsigned unit) const { return matches_[unit & 1]; }  // full content comparisons made

private:
    static void xgkick(Vu& vu, uint32_t qword);
    std::vector<qilin::rt::ee::U128> wrapped_;  // a kicked packet that wraps past the memory's end, put together

public:
    // The length of the GIF packet XGKICK sends from `start` (tests; vu_programs.cpp).
    static size_t packet_qwords(const qilin::rt::ee::U128* mem, size_t n, size_t start);

private:
    [[noreturn]] void unknown(unsigned unit, uint32_t pc);
    bool holds(unsigned unit, const ProgramEntry& p) const;

    std::span<const ProgramEntry> programs_;
    Vu vu_[2];
    std::vector<uint8_t> data_[2];
    std::vector<uint32_t> code_[2];
    std::vector<uint8_t> written_[2];  // per instruction: ever uploaded
    uint64_t generation_[2] = {1, 1};  // bumped when micro memory changes
    struct Cached {
        const ProgramEntry* program = nullptr;
        uint64_t generation = 0;
    } current_[2];
    uint64_t runs_[2] = {}, matches_[2] = {};
    // TOKYOBUS_VU_RECORD's.
    struct Kick {
        uint32_t qword;
        uint64_t hash;  // of data memory from the kicked quadword to its end
    };
    std::FILE* record_ = nullptr;
    uint64_t record_every_ = 0, record_max_ = 0, recorded_ = 0;
    std::vector<Kick> kicks_;
    bool kicks_on_ = false, replaying_ = false;
    void record(unsigned unit, uint32_t pc, const ProgramEntry& p);
};

}  // namespace tokyobus
