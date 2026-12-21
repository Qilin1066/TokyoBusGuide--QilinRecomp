// tbg2's frame-rate functions by their shape (frame_rate_find.hpp). Developer tool code: std::format is fine here.
#include "frame_rate_find.hpp"

#include <array>
#include <format>
#include <set>
#include <vector>

namespace qilin {

namespace {

constexpr unsigned kA0 = 4, kSp = 29;
constexpr uint32_t kJrRa = 0x03e00008;
// The floats 1.0 to 6.0's upper halves (lui), in order.
constexpr std::array<uint16_t, 6> kFloats = {0x3f80, 0x4000, 0x4040, 0x4080, 0x40a0, 0x40c0};

unsigned op(uint32_t w) { return w >> 26; }
unsigned rs(uint32_t w) { return (w >> 21) & 31; }
unsigned rt(uint32_t w) { return (w >> 16) & 31; }
int32_t simm(uint32_t w) { return static_cast<int16_t>(w & 0xffff); }
bool is_lui(uint32_t w) { return op(w) == 0x0f && rs(w) == 0; }
bool is_jal(uint32_t w) { return op(w) == 0x03; }
uint32_t jal_target(uint32_t w, uint32_t at) { return ((at + 4) & 0xf0000000u) | ((w & 0x03ffffffu) << 2); }

// The words of the code ranges, read once.
struct Code {
    const ps2::LoadedImage& image;
    bool in(uint32_t a) const {
        for (const auto& r : image.code)
            if (a >= r.begin && a + 4 <= r.end) return true;
        return false;
    }
    uint32_t at(uint32_t a) const { return image.read32(a); }
};

struct Setter {
    uint32_t start = 0, blanks = 0, scale = 0;
};

// The setter's shape from `start` (an `addiu sp, sp, -N`) to its `jr ra`; nothing if it isn't that.
std::optional<Setter> setter_at(const Code& c, uint32_t start) {
    constexpr uint32_t kMaxWords = 96;
    std::array<std::optional<uint32_t>, 32> hi{};      // a register's value from its last lui
    std::array<std::optional<uint32_t>, 32> loaded{};  // a register's source address from its last lw
    std::set<uint32_t> compared;                       // B: words loaded into a register compared with a0
    std::set<uint32_t> n_stored;                       // words a0 is stored in
    std::array<std::set<uint32_t>, kFloats.size()> float_stored;
    bool bound = false, calls = false;
    for (uint32_t k = 0, a = start; k < kMaxWords && c.in(a); ++k, a += 4) {
        const uint32_t w = c.at(a);
        const unsigned o = op(w);
        if (k && o == 0x09 && rs(w) == kSp && rt(w) == kSp && simm(w) < 0) break;  // the next function's frame
        const auto address = [&](unsigned base) -> std::optional<uint32_t> {
            if (!hi[base]) return std::nullopt;
            return *hi[base] + static_cast<uint32_t>(simm(w));
        };
        if (o == 0x23) {  // lw
            loaded[rt(w)] = address(rs(w));
            hi[rt(w)].reset();
        } else if (o == 0x2b) {  // sw
            const auto to = address(rs(w));
            if (to && rt(w) == kA0) n_stored.insert(*to);
            if (to && hi[rt(w)])
                for (size_t f = 0; f < kFloats.size(); ++f)
                    if (*hi[rt(w)] == uint32_t(kFloats[f]) << 16) float_stored[f].insert(*to);
        } else if (o == 0x04) {  // beq
            const unsigned other = rs(w) == kA0 ? rt(w) : rt(w) == kA0 ? rs(w) : 32;
            if (other < 32 && loaded[other]) compared.insert(*loaded[other]);
        } else if (o == 0x0b && rs(w) == kA0 && (w & 0xffff) == kFloats.size() + 1) {  // sltiu rT, a0, 7
            bound = true;
        } else if (is_jal(w)) {
            calls = true;
        } else if (is_lui(w)) {
            hi[rt(w)] = (w & 0xffff) << 16;
            loaded[rt(w)].reset();
            continue;
        }
        // Anything else that writes a register forgets what was known of it: rd for register operations, rt for
        // immediates and other loads.
        if (o == 0x00 || o == 0x1c) hi[(w >> 11) & 31].reset(), loaded[(w >> 11) & 31].reset();
        else if ((o >= 0x08 && o <= 0x0e) || (o >= 0x18 && o <= 0x1b) || (o >= 0x1e && o <= 0x27 && o != 0x23) || o == 0x37)
            hi[rt(w)].reset(), loaded[rt(w)].reset();
        if (w == kJrRa) break;
    }
    if (!bound || !calls) return std::nullopt;
    // The one word compared with n and stored with n.
    std::optional<uint32_t> blanks;
    for (const uint32_t b : compared)
        if (n_stored.contains(b)) {
            if (blanks) return std::nullopt;
            blanks = b;
        }
    if (!blanks) return std::nullopt;
    // Every float stored in the same word, which isn't B.
    std::optional<uint32_t> scale;
    for (const std::set<uint32_t>& s : float_stored) {
        if (s.size() != 1) return std::nullopt;
        if (scale && *scale != *s.begin()) return std::nullopt;
        scale = *s.begin();
    }
    if (!scale || *scale == *blanks) return std::nullopt;
    return Setter{start, *blanks, *scale};
}

std::string hexes(const std::vector<uint32_t>& v) {
    std::string out;
    for (const uint32_t x : v) out += std::format("{}0x{:08x}", out.empty() ? "" : ", ", x);
    return out;
}

}  // namespace

std::optional<FrameRateEntries> find_frame_rate(const ps2::LoadedImage& image, std::string* why) {
    const Code c{image};
    const auto fail = [&](std::string text) -> std::optional<FrameRateEntries> {
        if (why) *why = std::move(text);
        return std::nullopt;
    };
    // The setter.
    std::vector<Setter> setters;
    for (const auto& r : image.code)
        for (uint32_t a = (r.begin + 3) & ~3u; a + 4 <= r.end; a += 4) {
            const uint32_t w = c.at(a);
            if (op(w) != 0x09 || rs(w) != kSp || rt(w) != kSp || simm(w) >= 0) continue;  // addiu sp, sp, -N
            if (auto s = setter_at(c, a)) setters.push_back(*s);
        }
    if (setters.size() != 1) {
        std::vector<uint32_t> at;
        for (const Setter& s : setters) at.push_back(s.start);
        return fail(setters.empty() ? std::string("no function has the frame-rate setter's shape (SetFrameRate: n compared with and "
                                                  "stored in one word, the floats 1.0 to 6.0 stored in another)")
                                    : "more than one function has the frame-rate setter's shape: " + hexes(at));
    }
    const Setter& s = setters.front();
    // The start of a frame: after the main loop's wait, given B; and after the setter, asked for 1.
    std::set<uint32_t> after_wait, after_setter;
    for (const auto& r : image.code)
        for (uint32_t a = ((r.begin + 3) & ~3u) + 4; a + 12 <= r.end; a += 4) {
            const uint32_t w = c.at(a), slot = c.at(a + 4), next = c.at(a + 8);
            if (!is_jal(w) || !is_jal(next)) continue;
            const uint32_t f = jal_target(next, a + 8);
            // jal setter; addiu a0, zero, 1; jal F
            if (jal_target(w, a) == s.start && slot == (0x24000000u | kA0 << 16 | 1u)) after_setter.insert(f);
            // lui rX, %hi(B); jal wait; lw a0, %lo(B)(rX); jal F
            const uint32_t before = c.at(a - 4);
            if (op(slot) == 0x23 && rt(slot) == kA0 && is_lui(before) && rt(before) == rs(slot) &&
                ((before & 0xffff) << 16) + static_cast<uint32_t>(simm(slot)) == s.blanks)
                after_wait.insert(f);
        }
    if (after_wait.size() != 1 || after_setter != after_wait) {
        return fail(std::format("the start of a frame wasn't found as one function: after the main loop's wait (given 0x{:08x}): {}; "
                                "after asking the setter 0x{:08x} for 1: {}",
                                s.blanks, after_wait.empty() ? "none" : hexes(std::vector<uint32_t>(after_wait.begin(), after_wait.end())), s.start,
                                after_setter.empty() ? "none" : hexes(std::vector<uint32_t>(after_setter.begin(), after_setter.end()))));
    }
    return FrameRateEntries{s.start, *after_wait.begin(), s.blanks, s.scale};
}

}  // namespace qilin
