// tbg2's frame-rate functions found by their shape, not their address (docs/machine.md, "Frame rate"; docs/ee-lift.md,
// "Functions the port replaces"). For the pinned build, `qilin lift` checks that the search finds the addresses
// identify.cpp's GameInfo::port_entries fixes; for a build taken unchecked (`qilin lift --unchecked`), the search is
// how they are found, and a program in which it finds no single answer stops the lift.
//
// The setter, SetFrameRate(n): a function (from its `addiu sp, sp, -N`, to its `jr ra`) that
//   - reads the vertical blanks a picture from a word B (`lui rX, %hi(B)`, `lw rS, %lo(B)(rX)`), compares it with n
//     (`beq rS, a0`), checks n against its table (`sltiu rT, a0, 7`) and stores n in B (`sw a0, %lo(B)(..)`);
//   - stores each of the floats 1.0 to 6.0 (`lui rV, 0x3f80` ... `0x40c0`, then `sw rV, %lo(S)(..)`) in one word S,
//     not B (the float the game's timing multiplies by);
//   - calls something (`jal`: what waits a vertical blank when n changes).
// The start of a frame: the main loop's call after its wait, which it gives B (`lui rX, %hi(B)`; `jal wait`;
// `lw a0, %lo(B)(rX)` in the delay slot; then `jal F`), and which the loop also calls straight after asking the setter
// for 1 (`jal setter`; `addiu a0, zero, 1`; `jal F`). Every such F must be the same function.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "ps2elf.hpp"

namespace qilin {

struct FrameRateEntries {
    uint32_t setter = 0;       // SetFrameRate(n) (tbg2 1.02: 0x194fe0)
    uint32_t frame_start = 0;  // the main loop's start of a frame (0x1c3990)
    uint32_t blanks = 0;       // the int n (0x1e54740)
    uint32_t scale = 0;        // the float n (0x1eaab8)
};

// The entries, or nothing with `why` saying what wasn't found (none, or more than one).
std::optional<FrameRateEntries> find_frame_rate(const ps2::LoadedImage& image, std::string* why = nullptr);

}  // namespace qilin
