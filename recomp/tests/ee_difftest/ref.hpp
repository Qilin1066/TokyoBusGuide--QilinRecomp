// The reference interpreter for the EE helpers' differential test: written from docs/ee-ops.md's definitions,
// independently of runtime/include/qilin/rt/ee_*.hpp (it includes only the ee.hpp state contract).
// Integer ops work on generic lanes; float ops in doubles with explicit truncation (each step exact: see ref.cpp).
#pragma once

#include <cstdint>
#include <string_view>

#include "qilin/rt/ee.hpp"

namespace ee_difftest {

// Operands, by role: d = the destination register, s = the first source, t = the second (see run.cpp's table).
struct Args {
    unsigned d, s, t;
    unsigned dest;      // COP2 field mask, x = 8 .. w = 1
    unsigned bc;        // broadcast field 0..3
    unsigned fsf, ftf;  // COP2 lower-op field selectors 0..3
    unsigned sa;        // shift amount
    int32_t imm;        // immediates (sign-extended)
};

struct RefEnv {
    uint8_t* vu0;      // VU0 data memory, 4 KiB
    uint32_t cmsar0;
};

// Execute `op` on `c`; false if the reference doesn't know it.
bool ref_exec(std::string_view op, qilin::rt::ee::Cpu& c, const Args& a, RefEnv& env);

}  // namespace ee_difftest
