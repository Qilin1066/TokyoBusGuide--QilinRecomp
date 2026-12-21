// find_frame_rate (recomp/src/frame_rate_find.hpp) on a synthetic program with tbg2's shapes at other addresses: the
// setter, the main loop's two calls of the start of a frame, and a near miss of each. No game files needed. Run by ctest.
#include <cstdint>
#include <cstring>
#include <print>
#include <string>
#include <vector>

#include "frame_rate_find.hpp"

using namespace qilin;

namespace {

int failures = 0;
#define CHECK(cond)                                                                     \
    do {                                                                                \
        if (!(cond)) {                                                                  \
            std::println(stderr, "{}:{}: CHECK failed: {}", __FILE__, __LINE__, #cond); \
            ++failures;                                                                 \
        }                                                                               \
    } while (0)

constexpr uint32_t kBase = 0x00200000;
constexpr uint32_t kSetter = 0x00200100, kWait = 0x00200300, kFrame = 0x00200400, kLoop = 0x00200500, kNear = 0x00200600;
// B = 0x00315000 + 0x4740 (lui 0x0031, %lo 0x4740 positive); S = 0x00300000 - 0x5548 (lui 0x0030, %lo negative).
constexpr uint32_t kBlanks = 0x00314740, kScale = 0x002faab8;

uint32_t jal(uint32_t target) { return 0x0c000000u | (target >> 2 & 0x03ffffffu); }
uint32_t lui(unsigned r, uint32_t v) { return 0x3c000000u | r << 16 | v; }

// The setter as tbg2 1.02's (SetFrameRate), at `kSetter`, its wait call to `wait`.
std::vector<uint32_t> setter(bool all_floats) {
    std::vector<uint32_t> w = {
        0x27bdffe0,              // addiu sp, sp, -32
        lui(2, 0x0031),          // lui v0, %hi(B)
        0xffbf0010,              // sd ra, 16(sp)
        0x7fb00000,              // sq s0, 0(sp)
        0x8c504740,              // lw s0, %lo(B)(v0)
        0x12040020,              // beq s0, a0, out
        0x00000000,              // nop
        lui(2, 0x0031),          // lui v0, %hi(B)
        0x2c810007,              // sltiu at, a0, 7
        0x10200010,              // beqz at, default
        0xac444740,              // sw a0, %lo(B)(v0)
    };
    const uint32_t floats[] = {0x3f80, 0x4000, 0x4040, 0x4080, 0x40a0, all_floats ? 0x40c0u : 0x40b0u};
    for (const uint32_t f : floats) {
        w.push_back(lui(3, f));      // lui v1, f
        w.push_back(lui(2, 0x0030));  // lui v0, %hi(S)
        w.push_back(0x10000004);     // b join
        w.push_back(0xac43aab8);     // sw v1, %lo(S)(v0)
    }
    w.push_back(jal(0x00200800));  // jal (waits a vertical blank)
    w.push_back(0x00000000);
    w.push_back(0x0200102d);       // daddu v0, s0, zero
    w.push_back(0x03e00008);       // jr ra
    w.push_back(0x27bd0020);       // addiu sp, sp, 32
    return w;
}

ps2::LoadedImage program(bool all_floats, bool second_frame) {
    std::vector<uint32_t> words(0x1000 / 4, 0);
    const auto put = [&](uint32_t at, const std::vector<uint32_t>& w) {
        for (size_t i = 0; i < w.size(); ++i) words[(at - kBase) / 4 + i] = w[i];
    };
    put(kSetter, setter(all_floats));
    put(kWait, {0x03e00008, 0});
    put(kFrame, {0x03e00008, 0});
    put(kLoop, {
                   0x27bdfff0,             // addiu sp, sp, -16
                   jal(kSetter), 0x24040001,  // jal setter; addiu a0, zero, 1
                   jal(kFrame), 0,         // jal frame
                   lui(2, 0x0031),         // lui v0, %hi(B)
                   jal(kWait), 0x8c444740,  // jal wait; lw a0, %lo(B)(v0)
                   jal(second_frame ? kNear : kFrame), 0,
                   0x1000fffa, 0,          // b loop
               });
    // Near misses: the wait's call given another word, and the setter asked for 2.
    put(kNear + 0x40, {lui(2, 0x0031), jal(kWait), 0x8c444744, jal(kNear), 0, jal(kSetter), 0x24040002, jal(kNear), 0});
    ps2::LoadedImage img;
    img.base = kBase;
    img.entry = kLoop;
    img.memory.resize(words.size() * 4);
    std::memcpy(img.memory.data(), words.data(), img.memory.size());
    img.code.push_back({kBase, kBase + static_cast<uint32_t>(img.memory.size()), ".text"});
    return img;
}

}  // namespace

int main() {
    {
        std::string why;
        const auto found = find_frame_rate(program(true, false), &why);
        CHECK(found.has_value());
        if (found) {
            CHECK(found->setter == kSetter);
            CHECK(found->frame_start == kFrame);
            CHECK(found->blanks == kBlanks);
            CHECK(found->scale == kScale);
        } else {
            std::println(stderr, "{}", why);
        }
    }
    {
        // One float missing: not the setter.
        std::string why;
        CHECK(!find_frame_rate(program(false, false), &why));
        CHECK(why.find("setter") != std::string::npos);
    }
    {
        // The loop's two calls disagree: no single start of a frame.
        std::string why;
        CHECK(!find_frame_rate(program(true, true), &why));
        CHECK(why.find("start of a frame") != std::string::npos);
    }
    if (failures) std::println(stderr, "{} failure(s)", failures);
    return failures ? 1 : 0;
}
