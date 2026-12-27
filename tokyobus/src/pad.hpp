// padman (RPC 0x80000100, and 0x80000101 bound but unused), as libpad (tbg1 "PsIIlibpad 2130", tbg2 3020) drives
// it: scePadPortOpen gives the IOP a 256-byte, 64-byte aligned EE buffer per port and slot, two 128-byte halves the
// IOP writes in turn each frame (the EE reads the one with the higher frame count). One DualShock 2 per port (no
// multitap: neither game loads MTAPMAN), digital (0x41), analog (0x73) or analog with pressures (0x79).
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <cstdint>
#include <mutex>

#include "pad_wheel.hpp"
#include "settings.hpp"

namespace tokyobus::iop {

class Iop;
struct RpcCall;

// The two motors as the game drives them: the small one on/off, the large one 0-255.
struct Rumble {
    bool small_motor = false;  // (not "small": a macro in Windows headers)
    uint8_t large_motor = 0;
};

class Pads {
public:
    explicit Pads(Iop& iop);
    void install();
    void reset();
    // The controller's state, from the host's input (settings.hpp compose()). Port 0 or 1. Any thread.
    void set_input(unsigned port, const PadState& state, bool connected = true);
    // A steering wheel standing in for the DualShock on `port` (tbg1, or tbg2 with its wheel_tbg2_mode = pad): its
    // steering on the left stick, its pedals on `mapping`'s buttons (pad_wheel.hpp). A disconnected wheel (the
    // default) changes nothing. Any thread.
    void set_wheel(unsigned port, const WheelState& wheel, const WheelPadMapping& mapping = {});
    void vsync();  // write the EE's buffers
    Rumble rumble(unsigned port) const;
    // The strongest since the last call: a knock the game began and ended in between is still told, once. (The game
    // sets its motors as often as once a vertical blank, and is looked at at each.)
    Rumble take_rumble(unsigned port);

    // The EE buffer's layout (as libpad reads it).
    static constexpr uint32_t kHalf = 0x80;
    static constexpr uint32_t kData = 0x00, kActData = 0x30, kCombData = 0x40, kModeTable = 0x50, kFrame = 0x58,
                              kLength = 0x60, kModeConfig = 0x64, kModeCurId = 0x65, kModel = 0x66, kDataReady = 0x67,
                              kNrModes = 0x68, kModeCurOffs = 0x69, kNrActuators = 0x6A, kNrActComb = 0x6B,
                              kState = 0x70, kReqState = 0x71, kCurrentTask = 0x72, kButtonMask = 0x79;

private:
    struct Port {
        bool open = false;
        uint32_t ee_buffer = 0;
        uint32_t iop_act = 0;  // where the EE DMAs its actuator requests
        uint32_t frame = 0;
        bool analog = false;
        uint32_t pressure_mask = 0;
        std::array<uint8_t, 6> align{0, 1, 0xFF, 0xFF, 0xFF, 0xFF};
        PadState input;
        bool connected = true;
        WheelState wheel;
        WheelPadMapping wheel_mapping;
        Rumble knock;  // take_rumble's, since it was last asked
    };
    void command(RpcCall& c);
    void write(unsigned port);

    Iop& iop_;
    std::array<Port, 2> ports_;
    mutable std::mutex input_lock_;
};

}  // namespace tokyobus::iop
