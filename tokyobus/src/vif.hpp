// VIF0 and VIF1: the interfaces in front of the VUs. They take a stream of 32-bit words (from their DMA channels, or
// written to their FIFOs at 0x10004000 / 0x10005000) and act on the commands in it: unpacking data into VU memory,
// uploading microprograms (MPG), starting them (MSCAL, MSCALF, MSCNT: run synchronously, to their end, by part E's
// runtime), and (VIF1) passing GIF packets on to the GS as PATH2 (DIRECT, DIRECTHL).
//
// Registers: VIF0 at 0x10003800, VIF1 at 0x10003C00 (STAT, FBRST +0x10, ERR +0x20, MARK +0x30, CYCLE +0x40, MODE
// +0x50, NUM +0x60, MASK +0x70, CODE +0x80, ITOPS +0x90, BASE +0xA0, OFST +0xB0, TOPS +0xC0, ITOP +0xD0, TOP +0xE0,
// R0-R3 +0x100.., C0-C3 +0x140..).
//
// A command with its interrupt bit set raises the VIF's INTC cause and stalls the VIF after it (STAT.VIS, INT) until
// the game writes FBRST.STC: the words after it wait (and the DMA channel feeding it stops, dmac.cpp).
//
// Runtime code: no std::format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace tokyobus {

class Vif {
public:
    explicit Vif(unsigned unit);

    // The words of the stream. Returns how many were taken: fewer than given when the VIF stalls (interrupt).
    size_t feed(std::span<const uint32_t> words);
    void write_fifo(std::span<const uint32_t, 4> words);
    bool fifo_to_memory() const { return fifo_to_memory_; }
    bool stalled() const { return stop_stalled_ || force_stalled_ || interrupt_stalled_ || command_error_; }

    uint32_t read(uint32_t reg) const;   // reg: address & 0x3FF
    void write(uint32_t reg, uint32_t value);
    void reset();

    // The VU memories the VIF writes (set by the machine from part E's ports; tests give their own).
    uint8_t* data = nullptr;
    uint8_t* code = nullptr;
    uint32_t data_bytes = 0, code_bytes = 0;

    // PATH3 masked by MSKPATH3 (VIF1).
    bool path3_masked() const { return path3_masked_; }

    // The registers (public for the tests and the machine).
    uint32_t cycle = 0, mode = 0, num = 0, mask = 0, code_reg = 0, itops = 0, itop = 0, base = 0, ofst = 0, tops = 0, top = 0;
    uint32_t mark = 0, err = 0;
    uint32_t row[4] = {}, col[4] = {};
    bool dbf = false;

private:
    // Words a command needs after its own word (its data), from the command word.
    uint32_t data_words(uint32_t cmd) const;
    bool execute(uint32_t cmd, const uint32_t* d);
    void unpack(uint32_t cmd, const uint32_t* d);
    void run_program(uint32_t pc);
    void update_num();
    void drain_fifo();

    unsigned unit_;
    bool stop_requested_ = false, stop_stalled_ = false, force_stalled_ = false;
    bool interrupt_stalled_ = false, interrupted_ = false, command_error_ = false, mark_set_ = false;
    bool path3_masked_ = false, fifo_to_memory_ = false;
    bool have_cmd_ = false;
    uint32_t cmd_ = 0, need_ = 0;
    std::vector<uint32_t> buf_, fifo_;
};

// The machine's two VIFs.
Vif& vif(unsigned unit);

}  // namespace tokyobus
