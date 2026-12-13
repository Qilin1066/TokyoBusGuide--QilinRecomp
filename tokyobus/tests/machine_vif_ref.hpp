// A reference for VIF UNPACK, written separately from tokyobus/src/vif.cpp and in another way: the input read as a
// stream of bits (element by element), the write cycle walked as two nested counters (cycles of WL, positions in a
// cycle) instead of from the vector's index, the mask and mode applied in a separate pass over a field table.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace machine_test {

struct UnpackRef {
    uint32_t cycle = 0, mode = 0, mask = 0;
    uint32_t row[4] = {}, col[4] = {};
    uint32_t tops = 0;
    unsigned unit = 1;

    // `mem` is the VU's data memory (qwords quadwords). cmd: the command word; in: its data words.
    void run(uint32_t cmd, const std::vector<uint32_t>& in, uint32_t* mem, uint32_t qwords) {
        const unsigned format = (cmd >> 24) & 0xF;  // vn<<2 | vl
        const bool use_mask = (cmd >> 28) & 1;
        const unsigned imm = cmd & 0xFFFF;
        unsigned count = (cmd >> 16) & 0xFF;
        if (count == 0) count = 256;
        const unsigned elements = (format >> 2) + 1;
        const unsigned vl = format & 3;
        const unsigned bits = vl == 3 ? 16 : 32u >> vl;
        const bool sign = !((imm >> 14) & 1);
        unsigned start = imm & 0x3FF;
        if (unit == 1 && ((imm >> 15) & 1)) start += tops;
        const unsigned cl = cycle & 0xFF, wl = (cycle >> 8) & 0xFF;

        size_t bitpos = 0;
        auto take = [&](unsigned n) -> uint32_t {
            uint32_t v = 0;
            for (unsigned b = 0; b < n; ++b, ++bitpos) {
                const uint32_t word = in[bitpos / 32];
                v |= ((word >> (bitpos % 32)) & 1u) << b;
            }
            return v;
        };

        unsigned written = 0, dest = start;
        while (written < count) {
            // One write cycle: WL positions (fewer at the end).
            for (unsigned pos = 0; pos < wl && written < count; ++pos, ++written) {
                const bool from_data = wl <= cl || pos < cl;
                uint32_t field[4] = {0, 0, 0, 0};
                if (from_data) {
                    if (vl == 3) {
                        const uint32_t x = take(16);
                        field[0] = (x & 31) * 8;
                        field[1] = ((x >> 5) & 31) * 8;
                        field[2] = ((x >> 10) & 31) * 8;
                        field[3] = (x >> 15) ? 128 : 0;
                    } else {
                        uint32_t e[4] = {0, 0, 0, 0};
                        for (unsigned k = 0; k < elements; ++k) {
                            uint32_t x = take(bits);
                            if (sign && bits < 32 && (x >> (bits - 1)) & 1) x |= ~0u << bits;
                            e[k] = x;
                        }
                        if (elements == 1) field[0] = field[1] = field[2] = field[3] = e[0];
                        else if (elements == 2) field[0] = e[0], field[1] = e[1], field[2] = e[0], field[3] = e[1];
                        else if (elements == 3) field[0] = e[0], field[1] = e[1], field[2] = e[2], field[3] = 0;
                        else std::memcpy(field, e, 16);
                    }
                }
                const unsigned row_of_mask = pos < 3 ? pos : 3;
                uint32_t* q = mem + ((wl <= cl ? dest + pos : dest + pos) % qwords) * 4;
                for (unsigned f = 0; f < 4; ++f) {
                    unsigned how = use_mask ? (mask >> (2 * (4 * row_of_mask + f))) & 3 : 0;
                    if (!from_data && how == 0) how = 1;
                    if (how == 3) continue;
                    uint32_t value = how == 1 ? row[f] : how == 2 ? col[row_of_mask] : field[f];
                    if (how == 0 && vl != 3 && mode == 1) value += row[f];
                    if (how == 0 && vl != 3 && mode == 2) {
                        value += row[f];
                        row[f] = value;
                    } else if (how == 0 && vl != 3 && mode == 3) row[f] = value;
                    q[f] = value;
                }
            }
            dest += wl <= cl ? cl : wl;
        }
    }
};

}  // namespace machine_test
