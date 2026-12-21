// VIF0 and VIF1 (vif.hpp).
#include "vif.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include "dmac.hpp"
#include "intc.hpp"
#include "machine.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus {

namespace {

// Command numbers (bits 24-30 of the command word).
enum : uint32_t {
    kNop = 0x00, kStcycl = 0x01, kOffset = 0x02, kBase = 0x03, kItop = 0x04, kStmod = 0x05, kMskpath3 = 0x06, kMark = 0x07,
    kFlushe = 0x10, kFlush = 0x11, kFlusha = 0x13, kMscal = 0x14, kMscalf = 0x15, kMscnt = 0x17, kStmask = 0x20,
    kStrow = 0x30, kStcol = 0x31, kMpg = 0x4A, kDirect = 0x50, kDirecthl = 0x51,
};

// Bytes of one input vector of an UNPACK (vn: elements - 1, vl: 0 32-bit, 1 16-bit, 2 8-bit, 3 5:5:5:1).
uint32_t vector_bytes(uint32_t vn, uint32_t vl) { return vl == 3 ? 2u : (vn + 1) * (4u >> vl); }

uint32_t write_length(uint32_t cycle) {
    const uint32_t wl = (cycle >> 8) & 0xFFu;
    return wl ? wl : 256u;
}

}  // namespace

Vif::Vif(unsigned unit) : unit_(unit) {}

Vif& vif(unsigned unit) {
    static Vif v0(0), v1(1);
    return unit ? v1 : v0;
}

void Vif::reset() {
    cycle = mode = num = mask = code_reg = itops = itop = base = ofst = tops = top = mark = err = 0;
    std::memset(row, 0, sizeof row);
    std::memset(col, 0, sizeof col);
    stop_requested_ = stop_stalled_ = force_stalled_ = false;
    dbf = interrupt_stalled_ = interrupted_ = command_error_ = mark_set_ = path3_masked_ = fifo_to_memory_ = have_cmd_ = false;
    cmd_ = need_ = 0;
    buf_.clear();
    fifo_.clear();
}

uint32_t Vif::data_words(uint32_t cmd) const {
    const uint32_t c = (cmd >> 24) & 0x7Fu;
    const uint32_t n = (cmd >> 16) & 0xFFu;
    const uint32_t imm = cmd & 0xFFFFu;
    switch (c) {
        case kStmask: return 1;
        case kStrow:
        case kStcol: return 4;
        case kMpg: return (n ? n : 256u) * 2u;
        case kDirect:
        case kDirecthl: return unit_ ? (imm ? imm : 65536u) * 4u : 0u;
        default: break;
    }
    if ((c & 0x60u) == 0x60u) {
        const uint32_t vn = (c >> 2) & 3u, vl = c & 3u;
        if (vl == 3 && vn != 3) qilin::rt::fatal("VIF%u: UNPACK %02x (a 5:5:5:1 format other than V4-5) is not defined", unit_, c);
        const uint32_t total = n ? n : 256u;
        const uint32_t cl = cycle & 0xFFu, wl = write_length(cycle);
        uint32_t in = total;
        if (wl > cl) in = (total / wl) * cl + std::min(total % wl, cl);
        return (in * vector_bytes(vn, vl) + 3u) / 4u;
    }
    return 0;
}

size_t Vif::feed(std::span<const uint32_t> words) {
    size_t i = 0;
    while (i < words.size()) {
        if (stalled()) return i;
        if (!have_cmd_) {
            cmd_ = words[i++];
            code_reg = cmd_;
            need_ = data_words(cmd_);
            have_cmd_ = true;
            buf_.clear();
            // DIRECT data starts on a quadword: the words before it in its quadword are the command and padding.
        }
        const size_t take = std::min<size_t>(need_ - buf_.size(), words.size() - i);
        buf_.insert(buf_.end(), words.begin() + static_cast<std::ptrdiff_t>(i), words.begin() + static_cast<std::ptrdiff_t>(i + take));
        i += take;
        if (buf_.size() < need_) {
            update_num();
            return i;
        }
        have_cmd_ = false;
        num = 0;
        const bool valid = execute(cmd_, buf_.data());
        if (stop_requested_) {
            stop_requested_ = false;
            stop_stalled_ = true;
        }
        if (!valid && !(err & 4u)) command_error_ = true;  // ERR.ME1 masks invalid opcodes
        if (valid && (cmd_ >> 31) && !(err & 1u)) {  // ERR.MII masks command interrupts
            interrupted_ = true;
            interrupt_stalled_ = ((cmd_ >> 24) & 0x7Fu) != kMark;
            intc::raise(unit_ ? intc::kVif1 : intc::kVif0);
        }
    }
    return i;
}

void Vif::write_fifo(std::span<const uint32_t, 4> words) {
    const auto remaining = std::span<const uint32_t>(words).subspan(fifo_.empty() ? feed(words) : 0);
    if (fifo_.size() + remaining.size() > (unit_ ? 64u : 32u))
        qilin::rt::fatal("VIF%u: the CPU wrote to a full FIFO", unit_);
    fifo_.insert(fifo_.end(), remaining.begin(), remaining.end());
}

void Vif::drain_fifo() {
    const size_t taken = feed(fifo_);
    fifo_.erase(fifo_.begin(), fifo_.begin() + static_cast<std::ptrdiff_t>(taken));
}

void Vif::update_num() {
    const uint32_t command = (cmd_ >> 24) & 0x7Fu;
    const uint32_t field = (cmd_ >> 16) & 0xFFu;
    const uint32_t total = field ? field : 256u;
    const uint32_t buffered = static_cast<uint32_t>(buf_.size());
    uint32_t done = 0;
    if (command == kMpg) {
        done = buffered / 2;
    } else if ((command & 0x60u) == 0x60u) {
        const uint32_t cl = cycle & 0xFFu, wl = write_length(cycle);
        done = buffered * 4 / vector_bytes((command >> 2) & 3u, command & 3u);
        if (wl > cl && cl != 0) done += (done / cl) * (wl - cl);
    } else {
        return;
    }
    num = (total - std::min(total, done)) & 0xFFu;
}

void Vif::run_program(uint32_t pc) {
    Ports& p = machine().ports();
    if (unit_ == 1) {
        top = tops & 0x3FFu;
        itop = itops;
        dbf = !dbf;
        tops = base + (dbf ? ofst : 0u);
        if (p.vu_tops) p.vu_tops(1, itop, top);
    } else {
        itop = itops & 0xFFu;
        if (p.vu_tops) p.vu_tops(0, itop, 0);
    }
    if (!p.vu_run) qilin::rt::fatal("VIF%u: a VU program is started, and the VU runtime (part E) is not linked", unit_);
    p.vu_run(unit_, pc == kVuContinue ? pc : pc & (unit_ ? 0x7FFu : 0x1FFu));
}

bool Vif::execute(uint32_t cmd, const uint32_t* d) {
    const uint32_t c = (cmd >> 24) & 0x7Fu;
    const uint32_t imm = cmd & 0xFFFFu;
    const uint32_t n = (cmd >> 16) & 0xFFu;
    Ports& p = machine().ports();
    switch (c) {
        case kNop: return true;
        case kStcycl: cycle = imm; return true;
        case kOffset:
            if (unit_ == 0) break;
            ofst = imm & 0x3FFu;
            dbf = false;
            tops = base;
            return true;
        case kBase:
            if (unit_ == 0) break;
            base = imm & 0x3FFu;
            return true;
        case kItop: itops = imm & 0x3FFu; return true;
        case kStmod: mode = imm & 3u; return true;
        case kMskpath3: {
            if (unit_ == 0) break;
            const bool was = path3_masked_;
            path3_masked_ = (imm >> 15) & 1u;
            if (was && !path3_masked_) dmac::path3_unmasked();
            return true;
        }
        case kMark:
            mark = imm;
            mark_set_ = true;
            return true;
        case kFlushe:
        case kFlush:
        case kFlusha:
            return true;  // programs and transfers run to their end synchronously: nothing is ever in flight
        case kMscal:
        case kMscalf: run_program(imm); return true;
        case kMscnt: run_program(kVuContinue); return true;
        case kStmask: mask = d[0]; return true;
        case kStrow: std::memcpy(row, d, 16); return true;
        case kStcol: std::memcpy(col, d, 16); return true;
        case kMpg: {
            const uint32_t bytes = (n ? n : 256u) * 8u;
            const uint32_t at = imm * 8u;
            if (!code || !code_bytes) qilin::rt::fatal("VIF%u: MPG, and the VU runtime (part E) gave no micro memory", unit_);
            for (uint32_t k = 0; k < bytes; k += 4) std::memcpy(code + ((at + k) & (code_bytes - 1)), reinterpret_cast<const uint8_t*>(d) + k, 4);
            if (p.vu_code_written) p.vu_code_written(unit_, at & (code_bytes - 1), bytes);
            return true;
        }
        case kDirect:
        case kDirecthl: {
            if (unit_ == 0) break;
            const uint32_t q = imm ? imm : 65536u;
            if (!p.gif) qilin::rt::fatal("VIF1 DIRECT: the GS (part F) is not linked");
            std::vector<U128> qw(q);
            std::memcpy(qw.data(), d, q * 16u);
            p.gif(2, qw);
            return true;
        }
        default:
            if ((c & 0x60u) == 0x60u) {
                unpack(cmd, d);
                return true;
            }
            break;
    }
    return false;
}

void Vif::unpack(uint32_t cmd, const uint32_t* d) {
    const uint32_t c = (cmd >> 24) & 0x7Fu;
    const uint32_t imm = cmd & 0xFFFFu;
    const uint32_t vn = (c >> 2) & 3u, vl = c & 3u;
    const bool masked = (c >> 4) & 1u;
    const bool usn = (imm >> 14) & 1u;
    const bool flg = (imm >> 15) & 1u;
    const uint32_t total = ((cmd >> 16) & 0xFFu) ? ((cmd >> 16) & 0xFFu) : 256u;
    const uint32_t cl = cycle & 0xFFu, wl = write_length(cycle);
    if (!data || !data_bytes) qilin::rt::fatal("VIF%u: UNPACK, and the VU runtime (part E) gave no data memory", unit_);
    const uint32_t qwords = data_bytes / 16u;
    uint32_t addr = imm & 0x3FFu;
    if (unit_ == 1 && flg) addr += tops;
    const uint8_t* in = reinterpret_cast<const uint8_t*>(d);
    const uint32_t vb = vector_bytes(vn, vl);
    const uint32_t unpack_mode = vl == 3 ? 0u : mode;
    // One input vector at p to its four words.
    const auto decode = [&](const uint8_t* p, uint32_t (&v)[4]) {
        auto elem = [&](unsigned k) -> uint32_t {
            switch (vl) {
                case 0: {
                    uint32_t x;
                    std::memcpy(&x, p + k * 4, 4);
                    return x;
                }
                case 1: {
                    uint16_t x;
                    std::memcpy(&x, p + k * 2, 2);
                    return usn ? x : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(x)));
                }
                default: {
                    const uint8_t x = p[k];
                    return usn ? x : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(x)));
                }
            }
        };
        if (vl == 3) {  // V4-5: 5:5:5:1
            uint16_t x;
            std::memcpy(&x, p, 2);
            v[0] = (x & 0x1Fu) << 3;
            v[1] = ((x >> 5) & 0x1Fu) << 3;
            v[2] = ((x >> 10) & 0x1Fu) << 3;
            v[3] = ((x >> 15) & 1u) << 7;
        } else if (vn == 0) {  // S: the one value in every field
            v[0] = v[1] = v[2] = v[3] = elem(0);
        } else if (vn == 1) {  // V2: x, y; z and w as x and y (undefined on the console)
            v[0] = elem(0);
            v[1] = elem(1);
            v[2] = v[0];
            v[3] = v[1];
        } else if (vn == 2) {  // V3: w undefined on the console: the next element's bits are not read here, 0
            v[0] = elem(0);
            v[1] = elem(1);
            v[2] = elem(2);
            v[3] = 0;
        } else {
            for (unsigned k = 0; k < 4; ++k) v[k] = elem(k);
        }
    };

    // The common case: no mask, no row/column mode, every vector written (cycle WL <= CL): straight copies, no
    // division per vector (data memory's size is a power of two).
    if (!masked && unpack_mode == 0 && wl <= cl && (qwords & (qwords - 1u)) == 0) {
        uint32_t at = addr, k = 0;  // the current block of WL vectors starts at `at`; k: the vector within it
        for (uint32_t i = 0; i < total; ++i) {
            uint32_t v[4] = {0, 0, 0, 0};
            decode(in + static_cast<size_t>(i) * vb, v);
            std::memcpy(data + static_cast<size_t>((at + k) & (qwords - 1u)) * 16u, v, 16);
            if (++k == wl) k = 0, at += cl;
        }
        return;
    }

    uint32_t read = 0;  // input vectors taken
    for (uint32_t i = 0; i < total; ++i) {
        uint32_t qa, cyc;
        bool fill = false;
        if (wl <= cl) {
            qa = addr + (i / wl) * cl + (i % wl);
            cyc = i % wl;
        } else {
            qa = addr + i;
            cyc = i % wl;
            fill = cyc >= cl;
        }
        uint32_t v[4] = {0, 0, 0, 0};
        if (!fill) {
            decode(in + static_cast<size_t>(read) * vb, v);
            ++read;
        }
        uint8_t* dst = data + static_cast<size_t>(qa % qwords) * 16u;
        const uint32_t mrow = std::min(cyc, 3u);
        for (unsigned f = 0; f < 4; ++f) {
            uint32_t m = masked ? (mask >> ((mrow * 4 + f) * 2)) & 3u : 0u;
            if (fill && m == 0) m = 1;  // a filled vector's fields with no data: the row (a stated reading)
            uint32_t out;
            switch (m) {
                case 0:
                    out = v[f];
                    if (unpack_mode == 1) out += row[f];
                    else if (unpack_mode == 2) {
                        out += row[f];
                        row[f] = out;
                    } else if (unpack_mode == 3) row[f] = out;
                    break;
                case 1: out = row[f]; break;
                case 2: out = col[mrow]; break;
                default: continue;  // write protected
            }
            std::memcpy(dst + f * 4, &out, 4);
        }
    }
}

uint32_t Vif::read(uint32_t reg) const {
    switch (reg) {
        case 0x000: {
            uint32_t s = 0;
            if (mark_set_) s |= 1u << 6;
            if (dbf) s |= 1u << 7;
            if (stop_stalled_) s |= 1u << 8;
            if (force_stalled_) s |= 1u << 9;
            if (interrupt_stalled_) s |= 1u << 10;
            if (interrupted_) s |= 1u << 11;
            if (command_error_) s |= 1u << 13;
            if (fifo_to_memory_) s |= 1u << 23;
            s |= static_cast<uint32_t>((fifo_.size() + 3) / 4) << 24;
            if (have_cmd_ && !stalled()) s |= 1u;  // waiting for data
            return s;
        }
        case 0x020: return err;
        case 0x030: return mark;
        case 0x040: return cycle;
        case 0x050: return mode;
        case 0x060: return num;
        case 0x070: return mask;
        case 0x080: return code_reg;
        case 0x090: return itops;
        case 0x0A0: return base;
        case 0x0B0: return ofst;
        case 0x0C0: return tops;
        case 0x0D0: return itop;
        case 0x0E0: return top;
        case 0x100: case 0x110: case 0x120: case 0x130: return row[(reg - 0x100) >> 4];
        case 0x140: case 0x150: case 0x160: case 0x170: return col[(reg - 0x140) >> 4];
        default: return 0;
    }
}

void Vif::write(uint32_t reg, uint32_t value) {
    switch (reg) {
        case 0x000:
            if (unit_ == 1) fifo_to_memory_ = (value & (1u << 23)) != 0;
            return;
        case 0x010:          // FBRST
            if (value & 1u) {
                const auto saved_row = std::to_array(row);
                const auto saved_col = std::to_array(col);
                const bool unmask_path3 = path3_masked_;
                reset();
                std::ranges::copy(saved_row, row);
                std::ranges::copy(saved_col, col);
                if (unmask_path3) dmac::path3_unmasked();
            }
            if (value & 2u) force_stalled_ = true;
            if (value & 4u) {
                if (have_cmd_) stop_requested_ = true;
                else stop_stalled_ = true;
            }
            if (value & 8u) {  // STC: the stall is over
                const bool was = stalled();
                stop_requested_ = stop_stalled_ = force_stalled_ = interrupt_stalled_ = interrupted_ = command_error_ = false;
                drain_fifo();
                if (was && !stalled()) dmac::vif_resumed(unit_);
            }
            return;
        case 0x020: err = value & 7u; return;
        case 0x030:
            mark = value & 0xFFFFu;
            mark_set_ = false;
            return;
        case 0x100: case 0x110: case 0x120: case 0x130: row[(reg - 0x100) >> 4] = value; return;
        case 0x140: case 0x150: case 0x160: case 0x170: col[(reg - 0x140) >> 4] = value; return;
        default:
            qilin::rt::fatal("VIF%u: a write of %08x to its register +%03x, which is read-only or not one", unit_, value, reg);
    }
}

}  // namespace tokyobus
