// qilin_vu_programs_test: tokyobus/src/vu_programs.* with a made-up table: MPG upload, matching by content,
// MSCAL and MSCNT, a re-upload of the same bytes not costing a new match, a different program at the same
// address chosen by its content, XGKICK reaching the GIF hook.
#include <cstdio>
#include <vector>

#include "vu_programs.hpp"

using namespace tokyobus;

namespace {

int failures = 0;
void expect(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), ++failures;
}

int calls_a = 0, calls_b = 0;
uint32_t last_start = 0;
void prog_a(Vu& vu, uint32_t start) { ++calls_a, last_start = start, vu.tpc = 3, vu.xgkick(vu, 2); }
void prog_b(Vu& vu, uint32_t start) { ++calls_b, last_start = start, vu.tpc = 1; }

const uint32_t kA[] = {0x8000033c, 0x400002ff, 0x8000033c, 0x2ff, 0x8000033c, 0x400002ff, 0x8000033c, 0x2ff};
const uint32_t kB[] = {0x8000033c, 0x400002ff, 0x8000033c, 0x2ff, 0x00000000, 0x2ff, 0x00000000, 0x2ff};
const uint32_t kEntriesA[] = {0, 2}, kEntriesB[] = {0};
// C: a branch at 0x10 that the game rewrites (B 0 as translated), then a NOP.
const uint32_t kC[] = {0x40000000, 0x2ff, 0x8000033c, 0x2ff};
const uint32_t kEntriesC[] = {0x10}, kPatchedC[] = {0x10};
int calls_c = 0;
void prog_c(Vu&, uint32_t) { ++calls_c; }

}  // namespace

int main() {
    const ProgramEntry table[] = {
        {0x1, 1, 0, 4, kA, prog_a, kEntriesA, 2, nullptr, 0},
        {0x2, 1, 0, 4, kB, prog_b, kEntriesB, 1, nullptr, 0},
        {0x3, 1, 0x10, 2, kC, prog_c, kEntriesC, 1, kPatchedC, 1},
    };
    VuUnits u(table);
    int kicks = 0;
    u.gif = [&](std::span<const qilin::rt::ee::U128> q) { kicks += q.size() == 1022 ? 1 : 100; };
    expect(u.lookup(1, 0) == nullptr, "nothing uploaded: no program");
    u.upload(1, 0, kA, 4);
    u.run(1, 0);
    expect(calls_a == 1 && last_start == 0 && kicks == 1, "MSCAL runs program A from 0, its XGKICK reaches the GIF");
    u.run(1, kVuRunContinue);
    expect(calls_a == 2 && last_start == 3, "MSCNT continues at tpc");
    const uint64_t m = u.matches(1);
    u.upload(1, 0, kA, 4);
    u.run(1, 2);
    expect(u.matches(1) == m, "the same bytes again: no new match");
    u.upload(1, 0, kB, 4);
    u.run(1, 0);
    expect(calls_b == 1, "program B by its content at the same address");
    expect(u.runs(1) == 4, "four runs");
    const uint32_t c_patched[] = {0x40000123, 0x2ff, 0x8000033c, 0x2ff};
    u.upload(1, 0x10, c_patched, 2);
    u.run(1, 0x10);
    expect(calls_c == 1, "a program found with its patched branch holding another B");
    expect(qilin::rt::vu::patched_branch_target(u.vu(1), 3, 0x10, 0x7ff) == ((0x11 + 0x123) & 0x7ff), "the patched B's target");
    const uint32_t c_other[] = {0x40000123, 0x2ff, 0x8000033c, 0x400002ff};
    u.upload(1, 0x10, c_other, 2);
    expect(u.lookup(1, 0x10) == nullptr, "any other change: no program");
    const uint32_t c_not_b[] = {0x80000123, 0x2ff, 0x8000033c, 0x2ff};
    u.upload(1, 0x10, c_not_b, 2);
    expect(u.lookup(1, 0x10) == nullptr, "the patched word not a B: no program");
    if (failures) return 1;
    std::printf("vu_programs_test: all passed\n");
    return 0;
}
