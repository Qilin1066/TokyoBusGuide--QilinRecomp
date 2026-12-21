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
// D: kicks the packet at quadword 1022, the end of VU1 data memory.
const uint32_t kD[] = {0x8000033c, 0x400002ff, 0x00000000, 0x400002ff};
const uint32_t kEntriesD[] = {0x40};
void prog_d(Vu& vu, uint32_t) { vu.xgkick(vu, 1022); }

using qilin::rt::ee::U128;
U128 tag(uint64_t nloop, bool eop, uint64_t flg, uint64_t nreg) {
    U128 q{};
    q.d[0] = nloop | uint64_t(eop) << 15 | flg << 58 | nreg << 60;
    return q;
}

}  // namespace

int main() {
    const ProgramEntry table[] = {
        {0x1, 1, 0, 4, kA, prog_a, kEntriesA, 2, nullptr, 0},
        {0x2, 1, 0, 4, kB, prog_b, kEntriesB, 1, nullptr, 0},
        {0x3, 1, 0x10, 2, kC, prog_c, kEntriesC, 1, kPatchedC, 1},
        {0x4, 1, 0x40, 2, kD, prog_d, kEntriesD, 1, nullptr, 0},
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

    // XGKICK sends its packet alone: PACKED 2 x 3 registers, then IMAGE 2 with EOP = 1 + 6 + 1 + 2 quadwords.
    std::vector<U128> mem(1024);
    mem[10] = tag(2, false, 0, 3), mem[17] = tag(2, true, 2, 0);
    expect(VuUnits::packet_qwords(mem.data(), 1024, 10) == 10, "PACKED then IMAGE with EOP: 10 quadwords");
    mem[30] = tag(3, true, 1, 3);  // REGLIST 9 registers: 5 quadwords
    expect(VuUnits::packet_qwords(mem.data(), 1024, 30) == 6, "REGLIST rounds its halves up");
    const std::vector<U128> none(1024, tag(1, false, 2, 0));  // IMAGE 1 quadword, again and again
    expect(VuUnits::packet_qwords(none.data(), 1024, 40) == 0, "no EOP in the memory: 0");
    // A packet at 1022 of 5 quadwords runs on at the memory's start (it was cut at the end).
    auto* data = reinterpret_cast<U128*>(u.data(1));
    for (size_t i = 0; i < 1024; ++i) data[i] = U128{};
    data[1022] = tag(4, true, 0, 1);
    data[1023].d[0] = 0x111, data[0].d[0] = 0x222, data[1].d[0] = 0x333, data[2].d[0] = 0x444;
    std::vector<U128> got;
    u.gif = [&](std::span<const U128> q) { got.assign(q.begin(), q.end()); };
    u.upload(1, 0x40, kD, 2);
    u.run(1, 0x40);
    expect(got.size() == 5 && got[1].d[0] == 0x111 && got[2].d[0] == 0x222 && got[4].d[0] == 0x444,
           "a packet past the end of VU1 memory wraps to its start");
    if (failures) return 1;
    std::printf("vu_programs_test: all passed\n");
    return 0;
}
