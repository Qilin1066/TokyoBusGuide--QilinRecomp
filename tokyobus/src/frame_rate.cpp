#include "frame_rate.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>

#include "kernel.hpp"
#include "machine.hpp"
#include "qilin/rt/report.hpp"
#include "settings.hpp"

namespace tokyobus {
namespace {

// tbg2 (SLPM-65982 1.02).
constexpr uint32_t kSetFrameRate = 0x00194fe0;  // SetFrameRate(n): returns the n before; stores n, the float, and
                                                // tells 0x1c3850 (which waits a vertical blank) when n changes
constexpr uint32_t kFrameStart = 0x001c3990;    // the main loop's start of a frame (GS paths, vertical blank, VIF1)
constexpr uint32_t kBlanks = 0x01e54740;        // int: n, the main loop's wait (`table[n] - 30` lines, then a blank)
constexpr uint32_t kScale = 0x001eaab8;         // float: n, what the game's timing multiplies by
constexpr uint32_t kMaxBlanks = 6;              // the setter's table: 1-6 (anything else: 1.0)

std::atomic<unsigned> g_choice{kGameFrameRateOriginal};
// The game's main thread only (the setter and the frame's start both run there).
uint32_t g_asked = 0;          // the n the game last asked for; 0: it hasn't yet
uint64_t g_last_blank = 0;     // the vertical blanks counted at the last frame's start
bool g_have_last = false;

uint32_t read32(uint32_t address) {
    uint32_t v = 0;
    std::memcpy(&v, machine().host(address, 4), 4);
    return v;
}

void write32(uint32_t address, uint32_t v) { std::memcpy(machine().host(address, 4), &v, 4); }

void set_reg(Cpu& c, unsigned r, uint32_t v) {
    c.gpr[r].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v)));
}

// The n the game runs at for what it asked: 1 at 60 where it asked for more.
uint32_t effective(uint32_t asked, unsigned choice) {
    return choice == kGameFrameRate60 && asked >= 2 && asked <= kMaxBlanks ? 1u : asked;
}

// SetFrameRate(n) in place of the game's: the game's own with the n it runs at, returning the n the game asked for
// before (a caller that keeps it to put it back later gets its own value back).
void tbg2_set_frame_rate(Cpu& c) {
    const uint32_t asked = c.gpr[4].w[0];
    const uint32_t before = g_asked ? g_asked : read32(kBlanks);
    g_asked = asked;
    set_reg(c, 4, effective(asked, g_choice.load(std::memory_order_relaxed)));
    machine().call_game(kSetFrameRate, c);
    set_reg(c, 2, before);
}

// The start of a frame: the game's own, then a changed choice applied (through the game's setter, as the game calls
// it), then, while the game runs faster than it asked, the float set to the vertical blanks the last frame took.
void tbg2_frame_start(Cpu& c) {
    Machine& m = machine();
    m.call_game(kFrameStart, c);
    const unsigned choice = g_choice.load(std::memory_order_relaxed);
    if (g_asked) {
        const uint32_t want = effective(g_asked, choice);
        if (read32(kBlanks) != want) {
            const uint64_t a0 = c.gpr[4].d[0], v0 = c.gpr[2].d[0], ra = c.gpr[31].d[0];
            set_reg(c, 4, want);
            m.call_game(kSetFrameRate, c);
            c.gpr[4].d[0] = a0, c.gpr[2].d[0] = v0, c.gpr[31].d[0] = ra;
            qilin::rt::log("frame rate: the game asked for a picture every %u vertical blanks, runs at %u", g_asked, want);
        }
    }
    const uint64_t now = kernel::stats().vblanks;
    if (g_asked > 1 && read32(kBlanks) == 1) {
        const uint64_t took = g_have_last ? now - g_last_blank : 1;
        const float blanks = static_cast<float>(std::clamp<uint64_t>(took, 1, g_asked));
        uint32_t bits;
        std::memcpy(&bits, &blanks, 4);
        write32(kScale, bits);
    }
    g_last_blank = now;
    g_have_last = true;
}

}  // namespace

bool game_frame_rate_supported(const char* game) { return std::strcmp(game, "tbg2") == 0; }

void install_frame_rate(const char* game) {
    if (!game_frame_rate_supported(game)) return;
    Machine& m = machine();
    m.replace(kSetFrameRate, tbg2_set_frame_rate);
    m.replace(kFrameStart, tbg2_frame_start);
}

void set_game_frame_rate(unsigned choice) { g_choice.store(choice, std::memory_order_relaxed); }

}  // namespace tokyobus
