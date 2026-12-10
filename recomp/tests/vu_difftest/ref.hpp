// The VU difftest's reference: an interpreter written separately from the translator and from vu_ops.hpp, to the
// semantics docs/vu.md states (float model, the timing rules), run instruction by instruction with a dynamic
// cycle count. Used only by the test (no interpreter runs in the game).
#pragma once

#include <cstdint>
#include <vector>

#include "qilin/rt/vu.hpp"

namespace vuref {

// Runs the program (`n` instructions loaded at `load`, words lower/upper) from `start` to its end.
// Returns false (with `why`) on what the translation stops on (a branch out of the program, an undefined instruction).
// `old_vi`: the branch rule's alternative (VuLiftOptions::branch_reads_old_vi).
bool run(qilin::rt::vu::Vu& vu, const uint32_t* words, uint32_t n, uint32_t load, uint32_t start, const char** why,
         bool old_vi = false);

}  // namespace vuref
