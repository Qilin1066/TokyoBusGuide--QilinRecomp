// The Bus (runtime/include/qilin/rt/ee.hpp): everything behind the lifted code's fast paths. The hardware register
// map 0x10000000-0x1000FFFF, the VU memories 0x11000000-0x1100FFFF, the GS's privileged registers 0x12000000-
// 0x12001FFF; COP0; syscall/break; calls to addresses nothing was lifted at.
//
// An address nothing answers to stops the game naming it, the access, and the lifted function it came from.
// TOKYOBUS_TRACE_HW=1 logs every hardware access (a development aid).
//
// Runtime code: no std::format.
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "dmac.hpp"
#include "intc.hpp"
#include "kernel.hpp"
#include "machine.hpp"
#include "qilin/rt/report.hpp"
#include "timer.hpp"
#include "vif.hpp"

namespace tokyobus {

namespace {

bool g_trace = [] {
    const char* e = std::getenv("TOKYOBUS_TRACE_HW");
    return e && *e && *e != '0';
}();

std::mutex g_kputs_mutex;
std::string g_kputs;
int64_t g_count_offset = 0;

// The performance counters (COP0 register 25): PCCR and PCR0/PCR1. A counter counts processor cycles (event 1),
// taken from the host's clock as Count is, while PCCR.CTE and any of its mode bits (EXL, K, S, U) are set; any other
// event is not modelled and stops the game. tbg1 times its frames with PCR0 (0x142098 sets it, 0x139174 reads it).
struct PerfCounters {
    std::mutex mutex;
    uint32_t pccr = 0;
    uint32_t value[2] = {0, 0};  // at `since` (or for good, when not counting)
    double since[2] = {0, 0};    // cycles of the host's clock when `value` was taken
};
PerfCounters g_perf;

double cycles_now() { return static_cast<double>(now_ns()) * (kEeClock / 1e9); }

bool perf_counting(uint32_t pccr, unsigned n) {
    const uint32_t field = pccr >> (n ? 11 : 1);
    return (pccr & 0x80000000u) && (field & 0xFu) != 0;
}

uint32_t perf_read(unsigned n) {
    if (!perf_counting(g_perf.pccr, n)) return g_perf.value[n];
    return g_perf.value[n] + static_cast<uint32_t>(static_cast<int64_t>(cycles_now() - g_perf.since[n]));
}

// mtps/mfps/mtpc/mfpc: `word`'s bit 0 picks a counter (PCR0 or PCR1, by bit 1) over PCCR.
uint32_t perf_op(Cpu& c, uint32_t word, uint32_t pc) {
    const std::lock_guard lk(g_perf.mutex);
    const bool to = ((word >> 21) & 31u) == 4u;
    const unsigned rt = (word >> 16) & 31u;
    const double now = cycles_now();
    if (!(word & 1u)) {
        if (!to) return g_perf.pccr;
        const uint32_t v = c.gpr[rt].w[0];
        for (unsigned n = 0; n < 2; ++n) {
            g_perf.value[n] = perf_read(n);
            g_perf.since[n] = now;
            const unsigned event = (v >> (n ? 15 : 5)) & 31u;
            if (perf_counting(v, n) && event != 1)
                qilin::rt::fatal("performance counter %u set to count event %u at %08x (only processor cycles, event 1, are modelled; in the function at %08x)",
                                 n, event, pc, machine().function_containing(pc));
        }
        g_perf.pccr = v;
        return 0;
    }
    const unsigned n = (word >> 1) & 1u;
    if (!to) return perf_read(n);
    g_perf.value[n] = c.gpr[rt].w[0];
    g_perf.since[n] = now;
    return 0;
}

// The physical address: kuseg's 0x2 and 0x3 are RDRAM's uncached mirrors (the kernel's TLB), the low 28 bits; the
// rest as kseg0/kseg1 drop the top three. (0x3's 0x1FFFFFFF mask sent 0x30000000-0x3000FFFF to the hardware registers
// and 0x31000000 to VU memory.)
uint32_t physical(uint32_t a) {
    const uint32_t seg = a >> 28;
    return a & (seg == 0x2 || seg == 0x3 ? 0x0FFFFFFFu : 0x1FFFFFFFu);
}

[[noreturn]] void unknown(Cpu& c, const char* what, uint32_t address, unsigned size, uint64_t value) {
    const uint32_t fn = machine().function_containing(c.pc);
    qilin::rt::fatal("%s of %u bytes at %08x (value %llx) that nothing answers to (pc %08x, in the function at %08x, ra %08x)", what, size,
                     address, static_cast<unsigned long long>(value), c.pc, fn, c.gpr[31].w[0]);
}

uint8_t* vu_memory(uint32_t p, uint32_t& bytes_left, bool& code, unsigned& unit, uint32_t& offset) {
    Ports& ports = machine().ports();
    const uint32_t o = p - 0x11000000u;
    uint32_t base, size;
    if (o < 0x4000u) unit = 0, code = true, base = 0, size = 0x1000u;
    else if (o < 0x8000u) unit = 0, code = false, base = 0x4000u, size = 0x1000u;
    else if (o < 0xC000u) unit = 1, code = true, base = 0x8000u, size = 0x4000u;
    else unit = 1, code = false, base = 0xC000u, size = 0x4000u;
    offset = (o - base) & (size - 1);  // VU0's 4 KiB are mirrored through their 16 KiB window
    bytes_left = size - offset;
    uint8_t* mem = code ? ports.vu_code[unit] : ports.vu_data[unit];
    return mem ? mem + offset : nullptr;
}

void kputchar(uint8_t ch) {
    const std::lock_guard lk(g_kputs_mutex);
    if (ch == '\n') {
        qilin::rt::log("EE: %s", g_kputs.c_str());
        g_kputs.clear();
    } else if (ch != '\r') {
        g_kputs.push_back(static_cast<char>(ch));
    }
}

uint32_t gif_read(uint32_t p) {
    switch (p) {
        case 0x10003000: return 0;  // CTRL: write-only
        case 0x10003010: return dmac::gif_mode();
        case 0x10003020: return dmac::gif_status();
        default: return 0;  // TAG0-3, CNT, P3CNT, P3TAG: nothing in flight
    }
}

// The GIF's, VIFs' registers and FIFOs, VU memory and the GS's registers: what a VIF1 chain running alongside
// changes (dmac.hpp, "VIF1 alongside the EE"); the DMAC's registers wait in dmac.cpp.
bool vif1_side(uint32_t p) {
    return (p >= 0x10003000u && p < 0x10008000u) || (p >= 0x11000000u && p < 0x11010000u) ||
           (p >= 0x12000000u && p < 0x12002000u);
}

// The bits of a 32-bit register at `p` that a 1 written to clears or toggles (I_STAT, I_MASK, D_STAT, a timer's
// EQUF/OVFF): a narrower store must not write back the 1s they read as.
uint32_t write_one_bits(uint32_t p) {
    if (p == 0x1000F000u || p == 0x1000F010u || p == 0x1000E010u) return ~0u;
    if (timer::handles(p) && (p & 0x7FFu) == 0x10u) return 0xC00u;
    return 0;
}

uint32_t reg_read(Cpu& c, uint32_t p, unsigned size) {
    if (timer::handles(p)) return timer::read(p);
    if (dmac::handles(p)) return dmac::read(p);
    if (p >= 0x10003000u && p < 0x100030B0u) return gif_read(p);
    if (p >= 0x10003800u && p < 0x10003A00u) return vif(0).read(p - 0x10003800u);
    if (p >= 0x10003C00u && p < 0x10003E00u) return vif(1).read(p - 0x10003C00u);
    switch (p) {
        case 0x1000F000: return intc::i_stat();
        case 0x1000F010: return intc::i_mask();
        case 0x1000F130: return 0;  // SIO_ISR
        default: break;
    }
    if (p >= 0x1000F200u && p < 0x1000F270u) {
        Ports& ports = machine().ports();
        if (!ports.sif_read) qilin::rt::fatal("a SIF register %08x is read: SIF (part G) is not linked", p);
        return ports.sif_read(p);
    }
    unknown(c, "a read", p, size, 0);
}

void reg_write(Cpu& c, uint32_t p, uint32_t v, unsigned size) {
    if (timer::handles(p)) return timer::write(p, v);
    if (dmac::handles(p)) return dmac::write(p, v);
    if (p >= 0x10003800u && p < 0x10003A00u) return vif(0).write(p - 0x10003800u, v);
    if (p >= 0x10003C00u && p < 0x10003E00u) return vif(1).write(p - 0x10003C00u, v);
    switch (p) {
        case 0x10003000:  // GIF_CTRL: RST (bit 0), PSE (bit 3)
            if (v & 8u) qilin::rt::fatal("GIF_CTRL.PSE (a pause of the GIF) is not implemented");
            return;
        case 0x10003010: return dmac::set_gif_mode(v);
        case 0x1000F000: intc::write_i_stat(v); return;
        case 0x1000F010: intc::write_i_mask(v); return;
        case 0x1000F180: kputchar(static_cast<uint8_t>(v)); return;
        default: break;
    }
    if (p >= 0x1000F200u && p < 0x1000F270u) {
        Ports& ports = machine().ports();
        if (!ports.sif_write) qilin::rt::fatal("a SIF register %08x is written: SIF (part G) is not linked", p);
        return ports.sif_write(p, v);
    }
    unknown(c, "a write", p, size, v);
}

void bus_read(Cpu& c, uint32_t a, void* data, unsigned size) {
    kernel::delivery_point(c);
    const uint32_t p = physical(a);
    if (vif1_side(p)) dmac::sync();
    const uint32_t seg = a >> 28;
    if (seg == 0x7) unknown(c, "a read (past the scratchpad)", a, size, 0);
    if (p >= 0x10000000u && p < 0x10010000u) {
        if (size == 16 && (p == 0x10004000u || p == 0x10005000u || p == 0x10006000u)) {
            U128 value{};
            if (p == 0x10005000u && vif(1).fifo_to_memory()) {
                Ports& ports = machine().ports();
                if (ports.gs_readback && !ports.gs_readback(std::span<U128>(&value, 1))) value = {};
            }
            std::memcpy(data, &value, sizeof value);
            return;
        }
        if (size > 4) unknown(c, "a read wider than 32 bits of a register", a, size, 0);
        const uint32_t v = reg_read(c, p & ~3u, size) >> ((p & 3u) * 8u);
        std::memcpy(data, &v, size);
        if (g_trace) qilin::rt::log("hw: read%u %08x -> %08x (pc %08x)", size * 8, p, v, c.pc);
        return;
    }
    if (p >= 0x11000000u && p < 0x11010000u) {
        uint32_t left, offset;
        bool code;
        unsigned unit;
        uint8_t* m = vu_memory(p, left, code, unit, offset);
        if (!m) qilin::rt::fatal("VU%u memory at %08x is read: the VU runtime (part E) is not linked", unit, p);
        if (left < size) unknown(c, "a read across VU memory's end", a, size, 0);
        std::memcpy(data, m, size);
        return;
    }
    if (p >= 0x12000000u && p < 0x12002000u) {
        Ports& ports = machine().ports();
        if (!ports.gs_read) qilin::rt::fatal("GS register %08x is read: the GS (part F) is not linked", p);
        const uint64_t v = ports.gs_read(p & ~7u) >> ((p & 7u) * 8u);
        std::memcpy(data, &v, size > 8 ? 8 : size);
        // (A 128-bit load of a 64-bit register: its upper half 0, not what the caller's buffer held.)
        if (size > 8) std::memset(static_cast<uint8_t*>(data) + 8, 0, size - 8);
        if (g_trace) qilin::rt::log("hw: GS read %08x -> %llx (pc %08x)", p, static_cast<unsigned long long>(v), c.pc);
        return;
    }
    if (p >= 0x1FC00000u && p < 0x20000000u) unknown(c, "a read of the BIOS (there is none here)", a, size, 0);
    unknown(c, "a read", a, size, 0);
}

void bus_write(Cpu& c, uint32_t a, const void* data, unsigned size) {
    kernel::delivery_point(c);
    const uint32_t p = physical(a);
    if (vif1_side(p)) dmac::sync();
    const uint32_t seg = a >> 28;
    uint64_t v64 = 0;
    std::memcpy(&v64, data, size > 8 ? 8 : size);
    if (seg == 0x7) unknown(c, "a write (past the scratchpad)", a, size, v64);
    if (p >= 0x10000000u && p < 0x10010000u) {
        if (g_trace) qilin::rt::log("hw: write%u %08x <- %llx (pc %08x)", size * 8, p, static_cast<unsigned long long>(v64), c.pc);
        if (p == 0x10004000u || p == 0x10005000u) {
            if (size != 16) unknown(c, "a VIF FIFO write narrower than 128 bits", a, size, v64);
            uint32_t w[4];
            std::memcpy(w, data, 16);
            vif(p == 0x10005000u).write_fifo(w);
            return;
        }
        if (p == 0x10006000u) {
            if (size != 16) unknown(c, "a GIF FIFO write narrower than 128 bits", a, size, v64);
            U128 q;
            std::memcpy(&q, data, sizeof q);
            dmac::gif_write_fifo(q);
            return;
        }
        if (size > 4) {
            if (size == 8 && (p & 7u) == 0) {  // a 64-bit store to a 32-bit register: its low half
                reg_write(c, p, static_cast<uint32_t>(v64), 4);
                return;
            }
            unknown(c, "a write wider than 32 bits to a register", a, size, v64);
        }
        if (size < 4) {
            if (p == 0x1000F180u) {
                kputchar(static_cast<uint8_t>(v64));
                return;
            }
            // A byte or halfword: the register's other bytes as they read, but for the bits a 1 written to acts on
            // (cleared or toggled): those the store didn't reach are written 0, as the hardware's byte lanes leave them.
            const uint32_t shift = (p & 3u) * 8u;
            const uint32_t mask = (size == 1 ? 0xFFu : 0xFFFFu) << shift;
            const uint32_t old = reg_read(c, p & ~3u, 4) & ~write_one_bits(p & ~3u);
            reg_write(c, p & ~3u, (old & ~mask) | ((static_cast<uint32_t>(v64) << shift) & mask), 4);
            return;
        }
        reg_write(c, p, static_cast<uint32_t>(v64), 4);
        return;
    }
    if (p >= 0x11000000u && p < 0x11010000u) {
        uint32_t left, offset;
        bool code;
        unsigned unit;
        uint8_t* m = vu_memory(p, left, code, unit, offset);
        if (!m) qilin::rt::fatal("VU%u memory at %08x is written: the VU runtime (part E) is not linked", unit, p);
        if (left < size) unknown(c, "a write across VU memory's end", a, size, v64);
        std::memcpy(m, data, size);
        if (code) {
            Ports& ports = machine().ports();
            if (ports.vu_code_written) ports.vu_code_written(unit, offset, size);
        }
        return;
    }
    if (p >= 0x12000000u && p < 0x12002000u) {
        Ports& ports = machine().ports();
        if (!ports.gs_write) qilin::rt::fatal("GS register %08x is written: the GS (part F) is not linked", p);
        if (g_trace) qilin::rt::log("hw: GS write %08x <- %llx (pc %08x)", p, static_cast<unsigned long long>(v64), c.pc);
        if (size >= 8) {
            ports.gs_write(p & ~7u, v64);
        } else {
            // A narrower store: the register's other bytes as they read.
            const uint32_t shift = (p & 7u) * 8u;
            const uint64_t mask = (size == 4 ? 0xFFFFFFFFull : size == 2 ? 0xFFFFull : 0xFFull) << shift;
            uint64_t old = ports.gs_read ? ports.gs_read(p & ~7u) : 0;
            // CSR: SIGNAL, FINISH, HSINT, VSINT, EDWINT are cleared and FLUSH, RESET act by a 1 written: the bytes
            // the store didn't reach must not write them back as they read.
            if ((p & ~7u) == 0x12001000u) old &= ~uint64_t{0x31F};
            ports.gs_write(p & ~7u, (old & ~mask) | ((v64 << shift) & mask));
        }
        return;
    }
    if (p >= 0x1FC00000u && p < 0x20000000u) unknown(c, "a write to the BIOS (there is none here)", a, size, v64);
    unknown(c, "a write", a, size, v64);
}

[[noreturn]] void bus_unlifted(Cpu& c, uint32_t address) {
    const uint32_t fn = machine().function_containing(c.pc);
    qilin::rt::fatal("a call through a register to %08x, where nothing is lifted (pc %08x, in the function at %08x, ra %08x)", address,
                     c.pc, fn, c.gpr[31].w[0]);
}

void bus_brk(Cpu& c, uint32_t pc, uint32_t code) {
    const uint32_t fn = machine().function_containing(pc);
    // (GPRs here may be stale: the lifted code keeps them in locals.)
    if (code == 0x00100000u)
        qilin::rt::fatal("an integer overflow exception (add/sub) at %08x, in the function at %08x", pc, fn);
    qilin::rt::fatal("break %u (or a trap) at %08x, in the function at %08x (ra %08x, a0 %08x)", code, pc, fn, c.gpr[31].w[0], c.gpr[4].w[0]);
}

uint32_t bus_mfc0(Cpu& c, unsigned reg) {
    switch (reg) {
        case 9: return static_cast<uint32_t>(static_cast<int64_t>(static_cast<double>(now_ns()) * (kEeClock / 1e9)) + g_count_offset);
        case 12: {
            // EIE is the kernel's (interrupts on or off for every thread: di/ei); the rest, IE included, the
            // thread's own. (Folding IE into "off" broke `di; mfc0; ...; or EIE; mtc0` sequences, tbg1 0x142098:
            // they wrote IE 0 back and left interrupts off for good.)
            uint32_t s = c.cop0[12] & ~0x10000u;
            if (kernel::interrupts_enabled()) s |= 0x10000u;
            return s;
        }
        case 32: return dmac::cpcond0() ? 1u : 0u;  // CPCOND0 (the lifter's bc0f/bc0t ask for it as "register 32")
        default: return c.cop0[reg & 31];
    }
}

void bus_mtc0(Cpu& c, unsigned reg, uint32_t value) {
    switch (reg) {
        case 9:
            g_count_offset = static_cast<int64_t>(value) - static_cast<int64_t>(static_cast<double>(now_ns()) * (kEeClock / 1e9));
            return;
        case 12:
            c.cop0[12] = value;
            kernel::set_interrupts_enabled((value & 0x10001u) == 0x10001u);
            return;
        default:
            c.cop0[reg & 31] = value;
            return;
    }
}

void bus_cop0_op(Cpu& c, uint32_t word, uint32_t pc) {
    const uint32_t op = word >> 26;
    if (op == 0x2F) return;                    // cache: the host's memory is coherent
    if (op == 0 && (word & 0x3Fu) == 0x0F) return;  // sync
    if (op == 0x10 && ((word >> 21) & 31u) == 0x10) {
        switch (word & 0x3Fu) {
            case 0x38:
                kernel::set_interrupts_enabled(true);
                kernel::delivery_point(c);
                return;
            case 0x39: kernel::set_interrupts_enabled(false); return;
            case 0x18: {
                // eret. The SDK's kernel-mode stubs in user text (tbg1 0x1420f0; tbg2 0x110b3c, 0x110d78, 0x111674:
                // raise Status.ERL or EXL, do a privileged store, `mtc0 ra, ErrorEPC/EPC; eret`) leave to their own
                // return address, which the lifted code's `return` after this reaches. Any other eret target is not.
                uint32_t& status = c.cop0[12];
                uint32_t target;
                if (status & 4u) {
                    target = c.cop0[30];
                    status &= ~4u;
                } else if (status & 2u) {
                    target = c.cop0[14];
                    status &= ~2u;
                } else {
                    qilin::rt::fatal("eret at %08x with neither Status.ERL nor EXL set (in the function at %08x)", pc,
                                     machine().function_containing(pc));
                }
                if (target != c.gpr[31].w[0])
                    qilin::rt::fatal("eret at %08x to %08x, not its function's return address %08x (in the function at %08x)",
                                     pc, target, c.gpr[31].w[0], machine().function_containing(pc));
                return;
            }
            default: break;
        }
    }
    if (op == 0x10 && (((word >> 21) & 31u) == 0 || ((word >> 21) & 31u) == 4) && ((word >> 11) & 31u) == 25 &&
        (word & 0x7FEu) == ((word & 1u) ? (word & 2u) : 0u)) {
        const uint32_t v = perf_op(c, word, pc);
        const unsigned rt = (word >> 16) & 31u;
        if (((word >> 21) & 31u) == 0 && rt != 0) c.gpr[rt].d[0] = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(v)));
        return;
    }
    qilin::rt::fatal("COP0 instruction %08x at %08x is not implemented (in the function at %08x)", word, pc, machine().function_containing(pc));
}

void bus_vu0_callms(Cpu&, uint32_t start) {
    Ports& ports = machine().ports();
    if (!ports.vu_run) qilin::rt::fatal("vcallms %x: the VU runtime (part E) is not linked", start);
    ports.vu_run(0, start);
}

GuestFn bus_find(uint32_t address) { return machine().find(address); }
GuestFn bus_redirect(uint32_t address) { return machine().redirect(address); }

}  // namespace

int64_t perf_reaches_ns(unsigned n, uint32_t count) {
    const std::lock_guard lk(g_perf.mutex);
    const int64_t now = now_ns();
    if (!perf_counting(g_perf.pccr, n)) return now;
    const int64_t left = int64_t{static_cast<int32_t>(count)} - static_cast<int32_t>(perf_read(n));
    return left <= 0 ? now : now + static_cast<int64_t>(static_cast<double>(left) / (kEeClock / 1e9)) + 1;
}

void install_bus(qilin::rt::ee::Bus& bus) {
    bus.read = bus_read;
    bus.write = bus_write;
    bus.unlifted = bus_unlifted;
    bus.syscall = kernel::syscall;
    bus.brk = bus_brk;
    bus.mfc0 = bus_mfc0;
    bus.mtc0 = bus_mtc0;
    bus.cop0_op = bus_cop0_op;
    bus.vu0_callms = bus_vu0_callms;
    bus.find = bus_find;
    bus.redirect = bus_redirect;
    bus.attend = kernel::loop_attend;
}

}  // namespace tokyobus
