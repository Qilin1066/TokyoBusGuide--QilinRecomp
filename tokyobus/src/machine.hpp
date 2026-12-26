// The machine: the EE's memory, the lifted functions, and the ports to the other parts (GS, VU, IOP, sound).
//
// One Machine per process (machine()). Guest memory is 32 MiB of RDRAM (with 64 KiB of guard after it so that a
// 16-byte access at its end needs no check) and the 16 KiB scratchpad. Every guest thread has its own Cpu (its
// registers) sharing that memory and the Bus (bus.cpp: the hardware registers behind the fast paths).
//
// The other parts are reached only through Ports (function objects set by the game's executable, machine_parts.cpp),
// so the machine library and its tests build and run without them; a port the game needs and nobody set stops the game
// naming the part.
//
// Runtime code: no std::format.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "qilin/rt/ee.hpp"

namespace tokyobus {

using qilin::rt::ee::Cpu;
using qilin::rt::ee::GuestFn;
using qilin::rt::ee::U128;

inline constexpr uint32_t kRamGuard = 64u << 10;

// What the machine asks of the other parts. Any may be empty: using an empty one stops the game, naming it.
struct Ports {
    // Part F, the GS: its privileged registers (0x12000000-0x12001FFF, 64-bit), a GIF transfer by path (1 VU1 XGKICK,
    // 2 VIF1 DIRECT, 3 the GIF's DMA channel), the start of a vertical blank (the frame is shown), SetGsCrt.
    std::function<void(uint32_t address, uint64_t value)> gs_write;
    std::function<uint64_t(uint32_t address)> gs_read;
    std::function<void(int path, std::span<const U128> qwords)> gif;
    std::function<void()> vblank;
    std::function<void(int interlaced, int mode, int field)> set_crt;
    // GS-to-host transfers (BITBLTBUF/TRXDIR 1) are read through the GIF FIFO (VIF1's DMA in the other direction):
    // the GS fills `out` with up to out.size() quadwords and says how many.
    std::function<size_t(std::span<U128> out)> gs_readback;

    // Part E, the VU runtime: each unit's data and micro memory (VU0 4 KiB + 4 KiB, VU1 16 KiB + 16 KiB), a program
    // run synchronously from `pc` (in 8-byte units; kVuContinue: from where it stopped, MSCNT), a micro memory change
    // (MPG: the runtime matches the new program by content), the VIF1 TOP and ITOP a program reads (xtop, xitop).
    uint8_t* vu_data[2] = {nullptr, nullptr};
    uint8_t* vu_code[2] = {nullptr, nullptr};
    std::function<void(unsigned unit, uint32_t pc)> vu_run;
    std::function<void(unsigned unit, uint32_t address, uint32_t bytes)> vu_code_written;
    std::function<void(unsigned unit, uint32_t itop, uint32_t top)> vu_tops;

    // Part G, SIF and the IOP's services: the SIF registers (0x1000F200-0x1000F26F), the kernel's SIF DMA calls
    // (sceSifSetDma: `descriptors` points at `count` sceSifDmaData {u32 data, addr, size, mode} in guest memory;
    // returns the transfer id, 0 for none), sceSifDmaStat (below 0: done), and a SIF DMA channel started by the game
    // through its registers (5 SIF0, 6 SIF1, 7 SIF2).
    std::function<uint32_t(uint32_t address)> sif_read;
    std::function<void(uint32_t address, uint32_t value)> sif_write;
    std::function<uint32_t(uint32_t descriptors, uint32_t count)> sif_set_dma;
    std::function<int32_t(uint32_t id)> sif_dma_stat;
    std::function<void()> sif_set_dchain;  // sceSifSetDChain: the EE's SIF0 chain (re)armed
    std::function<void(unsigned channel)> sif_channel;
    // sceSifSetReg / sceSifGetReg (the kernel's SIF registers: 0x80000000 | n are the kernel's own words).
    std::function<void(uint32_t reg, uint32_t value)> sif_set_reg;
    std::function<uint32_t(uint32_t reg)> sif_get_reg;
    // The IOP's timed work (replies, CD reads finishing): run what is due (called by whoever holds the core: a guest
    // thread at a kernel call, or the clock thread while every guest thread waits), and when the next is due (now_ns()
    // time, INT64_MAX: nothing queued).
    std::function<void()> iop_poll;
    std::function<int64_t()> iop_next_due_ns;
};

inline constexpr uint32_t kVuContinue = ~0u;

// The boot ELF as loaded.
struct BootImage {
    uint32_t entry = 0;
    uint32_t gp = 0;        // from .reginfo
    uint32_t low = 0, high = 0;  // the loaded range (end of the last PT_LOAD's memory image)
    std::string name;       // as SYSTEM.CNF names it ("cdrom0:\SLPM_650.32;1")
};

class Machine {
public:
    Machine();
    ~Machine();
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    uint8_t* ram() { return ram_; }
    uint8_t* scratch() { return scratch_; }
    const qilin::rt::ee::Bus* bus() const { return &bus_; }
    Ports& ports() { return ports_; }

    // The lifted functions (address order). Looked up through a table indexed by address for the range they cover.
    void set_functions(const qilin::rt::ee::FunctionEntry* table, size_t count);
    GuestFn find(uint32_t address) const {
        const uint32_t i = (address - fn_base_) >> 2;
        if (i < fn_dense_.size() && (address & 3) == 0) return fn_dense_[i];
        return find_slow(address);
    }
    // The lifted function `address` is in (its start), or 0 (diagnostics).
    uint32_t function_containing(uint32_t address) const;
    // Code the game copies elsewhere and runs there: calls to `to` go to the function lifted at `from`.
    void alias_function(uint32_t to, uint32_t from);

    // The code's map from the lifter (ee_functions.cpp): its areas, and the entries the game overwrites at run time
    // with `j target; nop` ({site, target}). Call after load_elf: the code's bytes now are its original.
    void set_code_map(std::span<const uint32_t[2]> areas, std::span<const uint32_t[2]> patched);
    // At a cache flush (FlushCache, iFlushCache): the code as the game left it against the original. A patched entry
    // that now holds `j target; nop` is redirected (Bus::redirect), one restored is not; any other change to code
    // stops the game naming it.
    void check_code();
    // The functions the port may run natively in place of the game's (the lifter's kEePortEntries, GameInfo::
    // port_entries: lifted with the same redirect check as the patched entries). Call after set_functions.
    void set_port_entries(std::span<const uint32_t> entries);
    // `native` runs in place of the game's function at `address`, which must be one of the port entries (else the game
    // stops). Before the game starts.
    void replace(uint32_t address, GuestFn native);
    bool has_port_entry(uint32_t address) const {
        for (const Replacement& r : replacements_)
            if (r.site == address) return true;
        return false;
    }
    // The game's own function at `address` (lifted), run on `c` even where `replace` put a native: how a native calls
    // the function it stands in for.
    void call_game(uint32_t address, Cpu& c);
    // Bus::redirect: a port entry's native (but once, on this thread, right after call_game asked for the game's own),
    // or the function a patched entry now jumps to, or nullptr.
    GuestFn redirect(uint32_t address) const {
        for (const Replacement& r : replacements_)
            if (r.site == address) {
                if (t_game_own_ == address) {
                    t_game_own_ = 0;
                    return nullptr;
                }
                return r.native;
            }
        for (const Patch& p : patches_)
            if (p.site == address) return p.active.load(std::memory_order_acquire);
        return nullptr;
    }

    // Loads an ELF image (its PT_LOAD segments, .bss zeroed) into RDRAM. Stops the game if it isn't a MIPS ELF.
    BootImage load_elf(std::span<const uint8_t> elf);

    // A Cpu sharing this machine's memory and bus.
    void init_cpu(Cpu& cpu, void* thread) const;

    // Guest memory as host pointers (RDRAM, its mirrors, the scratchpad): nullptr when [address, address+size) isn't
    // all in one of them.
    uint8_t* host(uint32_t address, uint32_t size);
    const char* guest_string(uint32_t address);  // a NUL-terminated string in RDRAM, or stops the game

    // The game's boot image once loaded.
    BootImage boot;

private:
    GuestFn find_slow(uint32_t address) const;

    uint8_t* ram_ = nullptr;
    uint8_t* scratch_ = nullptr;
    qilin::rt::ee::Bus bus_{};
    Ports ports_;
    const qilin::rt::ee::FunctionEntry* fns_ = nullptr;
    size_t fn_count_ = 0;
    uint32_t fn_base_ = 0;
    std::vector<GuestFn> fn_dense_;
    std::vector<qilin::rt::ee::FunctionEntry> aliases_;
    struct Patch {
        uint32_t site = 0, target = 0;
        std::atomic<GuestFn> active{nullptr};
    };
    std::array<Patch, 16> patch_storage_;
    std::span<Patch> patches_;
    std::vector<std::pair<uint32_t, uint32_t>> code_areas_;
    std::vector<uint8_t> code_original_;  // the areas' bytes as loaded, one after another
    struct Replacement {
        uint32_t site = 0;
        GuestFn native = nullptr;  // nullptr: the game's own
    };
    std::vector<Replacement> replacements_;  // one per port entry (set before the game starts, read only after)
    inline static thread_local uint32_t t_game_own_ = 0;  // call_game's entry, until its redirect check has run
};

// The one machine (made by the first call).
Machine& machine();

// Reads a file from an ISO 9660 disc image (cooked or raw data sectors) by its path ("SYSTEM.CNF", "MODULES/SIO2MAN.IRX";
// case-insensitive, ";1" optional). Empty and `found` false when it isn't there; stops the game if the image can't be read.
std::vector<uint8_t> read_disc_file(const std::string& image, const std::string& path, bool& found);

// bus.cpp: the now_ns() time performance counter `n` has counted to `count` (compared as a signed word, as a game's slt
// does): now when it has, or when it doesn't count (nothing to wait for).
int64_t perf_reaches_ns(unsigned n, uint32_t count);

}  // namespace tokyobus
