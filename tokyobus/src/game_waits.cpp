#include "game_waits.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "intc.hpp"
#include "kernel.hpp"
#include "machine.hpp"
#include "qilin/rt/report.hpp"
#include "timer.hpp"

namespace tokyobus {
namespace {

// (Atomic: an interrupt handler on the clock thread may write the word meanwhile; that is what the game waits for.)
uint32_t read32(uint32_t address) {
    return std::atomic_ref(*reinterpret_cast<uint32_t*>(machine().host(address, 4))).load(std::memory_order_relaxed);
}

// ---- tbg1 (SLPM-65032 1.04) ----
constexpr uint32_t kTbg1Pace = 0x00139180;   // spins on PCR0 until the picture's time has passed, then flips
constexpr uint32_t kTbg1Blank = 0x0016a760;  // spins until the vertical blank's handler has counted one and is in it
constexpr uint32_t kTbg1Driving = 0x0030a7d0;                         // byte: 1 driving, 0 in the menus
constexpr uint32_t kTbg1DrivingCycles = 0x762400, kTbg1MenuCycles = 0x400000;  // 26.25 and 14.2 ms

void tbg1_pace(Cpu& c) {
    const uint32_t mode = read32(kTbg1Driving) & 0xFFu;
    if (mode <= 1) kernel::idle_wait(c, kTbg1Pace, perf_reaches_ns(0, mode ? kTbg1DrivingCycles : kTbg1MenuCycles), nullptr);
    machine().call_game(kTbg1Pace, c);
}

// The handler's count (gp - 28292) other than the last one waited for (gp - 30176), and its flag (gp - 28296) up.
bool tbg1_blank_come(const Cpu& c) {
    const uint32_t gp = c.gpr[28].w[0];
    return read32(gp - 30176) != read32(gp - 28292) && read32(gp - 28296) != 0;
}
// The whole function: the game's own would look at the flag again, which a thread woken late finds down (the blank's end,
// 1.4 ms on), and wait for another blank. It ends as the game's does, with the count it waited for noted.
void tbg1_blank(Cpu& c) {
    kernel::idle_wait(c, kTbg1Blank, INT64_MAX, tbg1_blank_come);
    const uint32_t gp = c.gpr[28].w[0], count = read32(gp - 28292);
    std::memcpy(machine().host(gp - 30176, 4), &count, 4);
}

// ---- tbg2 (SLPM-65982 1.02) ----
constexpr uint32_t kTbg2Lines = 0x0012faf0;  // (n): spins until timer 1 has counted `table[n] - 30` lines
constexpr uint32_t kTbg2LineTable = 0x001f16b0;
constexpr uint32_t kTbg2Blank = 0x00107170;  // clears INTC_STAT's VBLANK bit, spins until it is set, clears it (the SDK's)

void tbg2_lines(Cpu& c) {
    const int32_t lines = static_cast<int32_t>(read32(kTbg2LineTable + (c.gpr[4].w[0] << 2))) - 30;
    if (lines > 0) kernel::idle_wait(c, kTbg2Lines, timer::reaches_ns(1, static_cast<uint32_t>(lines)), nullptr);
    machine().call_game(kTbg2Lines, c);
}

// The whole function (it clears the bit first, so a sleep before it would wait for one blank and it for the next). The
// game's holds its interrupts off around each clear, one store here. Its caller (sceGsSyncV) reads nothing it leaves in
// registers.
constexpr uint32_t kBlankBit = 1u << intc::kVblankStart;
void tbg2_blank(Cpu& c) {
    intc::write_i_stat(kBlankBit);
    kernel::idle_wait(c, kTbg2Blank, INT64_MAX, [](const Cpu&) { return (intc::i_stat() & kBlankBit) != 0; });
    intc::write_i_stat(kBlankBit);
}

// sceSifCheckStatRpc: is the IOP still at work on this call? Six loops do nothing but ask it again (loading, mostly);
// asked from one of those it answers once the call is over. Its other callers get their answer at once.
constexpr uint32_t kTbg2RpcBusy = 0x0010ae28;
constexpr uint32_t kTbg2RpcLoops[] = {0x001bb908, 0x001bcc08, 0x001bccf0, 0x001bd1e0, 0x001bd688, 0x001c6f30};  // (ra)
bool tbg2_rpc_over(const Cpu& c) {
    const uint32_t client = c.gpr[4].w[0], packet = read32(client);
    return packet == 0 || read32(client + 4) != read32(packet + 24) || (read32(packet + 16) & 1) == 0;
}
void tbg2_rpc_busy(Cpu& c) {
    if (std::ranges::find(kTbg2RpcLoops, c.gpr[31].w[0]) != std::end(kTbg2RpcLoops))
        kernel::idle_wait(c, kTbg2RpcBusy, INT64_MAX, tbg2_rpc_over);
    machine().call_game(kTbg2RpcBusy, c);
}

}  // namespace

void install_game_waits(const char* game) {
    if (const char* e = std::getenv("TOKYOBUS_IDLE_WAITS"); e && *e == '0') return;
    struct Wait {
        const char* game;
        uint32_t address;
        GuestFn native;
    };
    constexpr Wait kWaits[] = {
        {"tbg1", kTbg1Pace, tbg1_pace}, {"tbg1", kTbg1Blank, tbg1_blank}, {"tbg2", kTbg2Lines, tbg2_lines}, {"tbg2", kTbg2Blank, tbg2_blank},
        {"tbg2", kTbg2RpcBusy, tbg2_rpc_busy}};
    Machine& m = machine();
    for (const Wait& w : kWaits) {
        if (std::strcmp(w.game, game) != 0) continue;
        if (m.has_port_entry(w.address)) m.replace(w.address, w.native);
        else qilin::rt::log("the game's wait at %08x isn't in the lifted code's port entries: it spins, as on the console", w.address);
    }
}

}  // namespace tokyobus
