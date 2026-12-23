// The VU difftest's cases: random programs and their translations (gen.cpp writes vu_difftest_cases.cpp).
#pragma once

#include <cstddef>
#include <cstdint>

#include "qilin/rt/vu.hpp"

struct VuCase {
    const uint32_t* words;
    uint32_t size, load;
    qilin::rt::vu::ProgramFn fn;
    bool flags_at_exit;  // translated with the MAC/status flags live at its end (else they are not compared)
    int expect_vi1;      // a hand-written case: the vi1 it must leave (-1: a random program, no expectation)
};

extern const VuCase kVuCases[];
extern const std::size_t kVuCaseCount;
