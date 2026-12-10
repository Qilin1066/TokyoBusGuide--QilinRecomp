// A vector unit (VU0 or VU1) as its translated microprograms see it (docs/vu.md).
//
// Each microprogram the games upload is translated at build time (recomp/src/vu_lift.*, `qilin vu`) to one C++
// function `void vu1_<hash>(Vu&, uint32_t start)`; `start` is an instruction index (8-byte units, as MSCAL gives
// it). The function runs until the program's end (the instruction after the one with the E bit), leaves `tpc` where
// MSCNT continues, and returns. tokyobus/src/vu_programs.* finds the translation for what is in micro memory.
//
// Runtime code: no std::format here.
#pragma once

#include <cstddef>
#include <cstdint>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/report.hpp"

namespace qilin::rt::vu {

using Vf = ee::Vf;  // x, y, z, w as raw bits (the VU's floats are not IEEE)

// Status flag bits.
inline constexpr uint32_t kStatusZ = 1u << 0, kStatusS = 1u << 1, kStatusU = 1u << 2, kStatusO = 1u << 3,
                          kStatusI = 1u << 4, kStatusD = 1u << 5;
// MAC flag nibbles (x is the high bit of each): Z 0..3, S 4..7, U 8..11, O 12..15.

struct Vu;
using ProgramFn = void (*)(Vu&, uint32_t start);
using XgkickFn = void (*)(Vu&, uint32_t qword_address);

struct Vu {
    Vf vf[32];        // vf0 = (0, 0, 0, 1.0): never written
    uint16_t vi[16];  // vi0 = 0: never written
    Vf acc;
    uint32_t q = 0, p = 0, i = 0, r = 0x3f800000;  // R: a 23-bit random mantissa under the exponent of 1.0
    uint32_t status = 0, mac = 0, clip = 0;
    uint32_t tpc = 0;               // where MSCNT continues: the instruction after the last program's end
    uint32_t top = 0, itop = 0;     // VIF1's TOP and ITOP, as XTOP and XITOP read them (the machine sets them)
    uint8_t* mem = nullptr;         // data memory: 4 KiB (VU0) or 16 KiB (VU1)
    uint32_t mem_qwords = 0;        // its size in quadwords: 256 or 1024 (a power of two: addresses wrap)
    unsigned unit = 1;
    XgkickFn xgkick = nullptr;      // VU1's XGKICK: the GIF packet at `qword_address` of data memory, by PATH1
    void* user = nullptr;           // the machine's
    const uint32_t* micro = nullptr;  // micro memory (lower, upper per instruction): a patched branch reads it
    uint64_t cycles = 0;            // advanced by translated code: each block adds its issue cycles

    Vu() { reset(); }
    void reset() {
        for (Vf& v : vf) v = Vf{};
        vf[0].u[3] = 0x3f800000;
        for (uint16_t& v : vi) v = 0;
        acc = Vf{};
        q = p = i = 0, r = 0x3f800000, status = mac = clip = 0, tpc = 0;
    }
};

// One translated program (the table `qilin vu` writes, kVuPrograms[]).
struct ProgramEntry {
    uint64_t hash;           // program_hash(load, words)
    unsigned unit;           // 0 or 1
    uint32_t load;           // load address in micro memory (instruction index)
    uint32_t size;           // instructions
    const uint32_t* words;   // its 2*size words (lower, upper per instruction), to match micro memory against
    ProgramFn fn;
    const uint32_t* entries; // the start addresses the translation knows (sorted)
    uint32_t entry_count;
    // Branches the game rewrites in micro memory (docs/vu.md, "Branches the game patches"): instruction indices
    // whose lower word may hold any `B` (the upper word must stay as translated). Matching ignores their offset.
    const uint32_t* patched;
    uint32_t patched_count;
};

// A lower word that is `B` (any offset).
inline bool is_b(uint32_t lower) { return (lower >> 25) == 0x20u; }



// The identity of a program: 64-bit FNV-1a over its load address (4 bytes, little-endian) then its bytes.
inline uint64_t program_hash(uint32_t load, const uint8_t* bytes, size_t size) {
    uint64_t h = 0xcbf29ce484222325ull;
    const auto mix = [&h](uint8_t b) { h = (h ^ b) * 0x100000001b3ull; };
    for (int k = 0; k < 4; ++k) mix(static_cast<uint8_t>(load >> (8 * k)));
    for (size_t k = 0; k < size; ++k) mix(bytes[k]);
    return h;
}

// What translated code calls when it cannot go on (an MSCAL/JR to an address it has no entry for, an undefined
// instruction executed, running past the program's end): rt::fatal with the program's hash and the address.
[[noreturn]] QILIN_NOINLINE inline void unknown_entry(Vu& vu, uint64_t hash, uint32_t address) {
    rt::fatal("VU%u program %016llx: no translated entry at 0x%04x (byte address 0x%05x); translate with "
              "`qilin vu --all-entries` (docs/vu.md)",
              vu.unit, static_cast<unsigned long long>(hash), address, address * 8);
}
[[noreturn]] QILIN_NOINLINE inline void bad_instruction(Vu& vu, uint64_t hash, uint32_t address, const char* why) {
    rt::fatal("VU%u program %016llx at 0x%04x: %s", vu.unit, static_cast<unsigned long long>(hash), address, why);
}

// A patched branch at `site`: where the `B` in micro memory goes (an instruction index), checked to be a `B`.
inline uint32_t patched_branch_target(Vu& vu, uint64_t hash, uint32_t site, uint32_t mask) {
    const uint32_t lower = vu.micro[2 * site];
    if (!is_b(lower)) bad_instruction(vu, hash, site, "the patched branch is no longer a B");
    const int32_t imm = static_cast<int32_t>(lower << 21) >> 21;  // 11 bits, signed
    return static_cast<uint32_t>(static_cast<int32_t>(site) + 1 + imm) & mask;
}

}  // namespace qilin::rt::vu
