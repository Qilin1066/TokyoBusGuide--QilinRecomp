// The Emotion Engine's state as lifted code sees it, and its memory access.
//
// This header is the contract between the lifter (recomp/src/ee_lift.*), the
// runtime helpers (runtime/include/qilin/rt/ee_*.hpp) and the machine
// (tokyobus/src). Change it only together with all three (docs/architecture.md).
//
// The EE is little-endian like every host we build for: guest memory is plain
// host memory, no byte swapping.
//
// Runtime code: no std::format here.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstring>

#include "qilin/rt/report.hpp"

#if defined(_MSC_VER) && !defined(__clang__)
#define QILIN_ALWAYS_INLINE __forceinline
#define QILIN_NOINLINE __declspec(noinline)
#else
#define QILIN_ALWAYS_INLINE inline __attribute__((always_inline))
#define QILIN_NOINLINE __attribute__((noinline))
#endif

namespace qilin::rt::ee {

// A 128-bit general register (the EE's GPRs are 128 bits; MIPS III code sees the low 64).
union alignas(16) U128 {
    uint64_t d[2];
    uint32_t w[4];
    uint16_t h[8];
    uint8_t b[16];
    int64_t sd[2];
    int32_t sw[4];
    int16_t sh[8];
    int8_t sb[16];
};
static_assert(sizeof(U128) == 16);

// A VU0 vector register as COP2 macro mode sees it: x, y, z, w, as raw bits (the VU's floats are not IEEE).
union alignas(16) Vf {
    uint32_t u[4];
    float f[4];
};

struct Cpu;
using GuestFn = void (*)(Cpu&);

// One lifted function (the lifter's table, in address order).
struct FunctionEntry {
    uint32_t address;
    GuestFn fn;
};

// The memory map (physical = virtual & 0x1FFFFFFF for kuseg/kseg0/kseg1; RDRAM's uncached 0x2/0x3 mirrors & 0x0FFFFFFF).
inline constexpr uint32_t kRamSize = 32u << 20;          // RDRAM, 0x00000000
inline constexpr uint32_t kScratchBase = 0x70000000;      // scratchpad (by virtual address only)
inline constexpr uint32_t kScratchSize = 16u << 10;

// What the machine provides behind the fast paths (tokyobus/src/machine). Set before any lifted code runs.
struct Bus {
    // Anything not RDRAM or the scratchpad: hardware registers (0x10000000..), the GS's privileged registers
    // (0x12000000..), the BIOS (0x1FC00000..), VU memory (0x11000000..). `size` is 1, 2, 4, 8 or 16 bytes;
    // `data` points at size bytes in host order. An address nothing answers to is rt::fatal.
    void (*read)(Cpu& cpu, uint32_t address, void* data, unsigned size);
    void (*write)(Cpu& cpu, uint32_t address, const void* data, unsigned size);
    // A call through a register (jr/jalr) to an address with no lifted function: rt::fatal with the address (must not
    // return; [[noreturn]] cannot apply to a function pointer).
    void (*unlifted)(Cpu& cpu, uint32_t address);
    // syscall, break, and a trap that fires (teq, tge, ...): code is the instruction's code field.
    void (*syscall)(Cpu& cpu, uint32_t pc);
    void (*brk)(Cpu& cpu, uint32_t pc, uint32_t code);
    // COP0 reads and writes the machine cares about (Status, Count, Compare, ...); eret, ei, di; cache, sync.
    uint32_t (*mfc0)(Cpu& cpu, unsigned reg);
    void (*mtc0)(Cpu& cpu, unsigned reg, uint32_t value);
    void (*cop0_op)(Cpu& cpu, uint32_t word, uint32_t pc);
    // VU0 micro-mode call from macro mode (vcallms, vcallmsr): runs the translated VU0 program at `start`
    // (in 8-byte instruction units, as the instruction gives it).
    void (*vu0_callms)(Cpu& cpu, uint32_t start);
    // Function lookup for indirect calls: nullptr when nothing is lifted at `address`.
    GuestFn (*find)(uint32_t address);
    // A function whose entry the game overwrites at run time with `j target; nop` (tbg1 points malloc/free/realloc/
    // calloc at its own pool allocator so): the lifter emits this check first in those functions only (the cfg's
    // patched entries). Non-null: the function lifted at the jump's target, which runs instead.
    GuestFn (*redirect)(uint32_t address);
    // A loop's back-edge while g_attention is set (back_edge): an interrupt waits to be taken, or the running thread
    // is to give up the core. `pc` is the branch's address. May be null (nothing ever sets g_attention then).
    void (*attend)(Cpu& cpu, uint32_t pc);
};

struct Cpu {
    U128 gpr[32];          // gpr[0] stays zero: the lifter never writes it
    U128 hi, lo;           // hi/lo in d[0]; hi1/lo1 (the MMI pipeline 1 halves) in d[1]
    uint32_t sa;           // the shift amount register (mtsa/mfsa)
    uint32_t pc;           // the current instruction's address, kept by lifted code only where it calls out

    // COP1, the FPU: single precision only, not IEEE (no infinities, NaNs or denormals; see ee_fpu.hpp).
    uint32_t fpr[32];      // raw bits
    uint32_t fcr31;        // control/status: C bit 23, flags
    uint32_t facc;         // the accumulator of madd.s/msub.s/adda.s/...

    // COP2 in macro mode (VU0's registers).
    Vf vf[32];             // vf0 = (0,0,0,1), never written
    uint16_t vi[16];       // vi0 = 0
    Vf vacc;
    uint32_t vq, vp, vi_reg, vr;  // Q, P, I, R
    uint32_t vstatus, vmac, vclip;

    uint32_t cop0[32];     // shadow of the COP0 registers the machine keeps

    uint8_t* ram;          // kRamSize bytes (+ 64 KiB of guard so 16-byte accesses at the end don't need a check)
    uint8_t* scratch;      // kScratchSize bytes
    const Bus* bus;
    void* thread;          // the machine's guest-thread record for this Cpu
    uint64_t cycles;       // advanced by lifted code per block (the machine's notion of time)
};

// --- Memory access: the fast paths inline, everything else through the bus. ---------------------------------

// The RDRAM offset for `a`, or ~0u when it is not RDRAM (scratchpad, hardware, BIOS, ...).
QILIN_ALWAYS_INLINE uint32_t ram_offset(uint32_t a) {
    const uint32_t seg = a >> 28;
    // RDRAM is at 0x0 (cached), 0x2 (uncached) and 0x3 (uncached accelerated) as the kernel's TLB maps it, and
    // in kseg0/kseg1 (0x8, 0xA). The offset is a's low 28 bits in all five. (0x3 was masked with 0x1FFFFFFF:
    // 0x30100000 became 0x10100000, never RAM, and went to the bus; 0x9 and 0xB are kseg0/1 of the registers.)
    if (((0x050Du >> seg) & 1u) == 0) return ~0u;  // 0x0, 0x2, 0x3, 0x8, 0xA
    const uint32_t p = a & 0x0FFFFFFFu;
    return p < kRamSize ? p : ~0u;
}

template <typename T>
QILIN_ALWAYS_INLINE T load(Cpu& c, uint32_t a) {
    const uint32_t o = ram_offset(a);
    T v;
    if (o != ~0u) [[likely]] {
        std::memcpy(&v, c.ram + o, sizeof(T));
    } else if ((a - kScratchBase) <= kScratchSize - sizeof(T)) {
        std::memcpy(&v, c.scratch + (a - kScratchBase), sizeof(T));
    } else {
        c.bus->read(c, a, &v, sizeof(T));
    }
    return v;
}

template <typename T>
QILIN_ALWAYS_INLINE void store(Cpu& c, uint32_t a, T v) {
    const uint32_t o = ram_offset(a);
    if (o != ~0u) [[likely]] {
        std::memcpy(c.ram + o, &v, sizeof(T));
    } else if ((a - kScratchBase) <= kScratchSize - sizeof(T)) {
        std::memcpy(c.scratch + (a - kScratchBase), &v, sizeof(T));
    } else {
        c.bus->write(c, a, &v, sizeof(T));
    }
}

QILIN_ALWAYS_INLINE U128 load128(Cpu& c, uint32_t a) { return load<U128>(c, a & ~15u); }
QILIN_ALWAYS_INLINE void store128(Cpu& c, uint32_t a, const U128& v) { store<U128>(c, a & ~15u, v); }

// Address-error checks: the EE raises an exception on a misaligned lw/sw/ld/sd/lq/sq (lq/sq mask instead).
// The game never relies on that; lifted code calls this only in the checked build (QILIN_EE_CHECK_ALIGN).
[[noreturn]] void misaligned(Cpu& c, uint32_t pc, uint32_t address, unsigned size);

// --- Loops' back-edges. ----------------------------------------------------------------------------------------
//
// Lifted code checks this word on every branch back to an earlier address in its function (every loop goes through
// one), so a thread spinning on memory an interrupt handler writes takes the interrupt there, where the console could
// take it too, rather than waiting for a kernel call or a hardware access. The machine sets it while something waits
// for such a point and clears it when nothing does: one relaxed load and a branch when nothing is pending.
inline std::atomic<uint32_t> g_attention{0};

QILIN_ALWAYS_INLINE void back_edge(Cpu& c, uint32_t pc) {
    if (g_attention.load(std::memory_order_relaxed) != 0) [[unlikely]] {
        if (c.bus->attend) c.bus->attend(c, pc);
    }
}

// --- Calls through registers. --------------------------------------------------------------------------------

QILIN_ALWAYS_INLINE void call_indirect(Cpu& c, uint32_t target) {
    if (const GuestFn f = c.bus->find(target)) [[likely]] {
        f(c);
        return;
    }
    c.bus->unlifted(c, target);
}

}  // namespace qilin::rt::ee
