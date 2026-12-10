// LGDEV.IRX (tbg2): Logitech's USB device driver ("LgDev_tb_rb_Driver" 1.11.036, "Wheel Joystick"; liblgdev on the
// EE at 0x1c5d18..0x1c7800), RPC server 0x046D046D (Logitech's USB vendor id twice). Through it tbg2 drives with a
// Logitech wheel: it enumerates, opens the device, reads its position every frame (asynchronously) and plays force
// effects (a centring spring and bumps). Answered natively: with no wheel (WheelState::connected false) it says
// "no device" and the game drives with the pad; with one, the wheel is a Driving Force (device type 0x12) whose
// position comes from set_input and whose force effects add up in force() for the host's haptics.
// docs/iop.md ("LGDEV") has the protocol as read from liblgdev, the IRX and the game's own calls.
//
// Runtime code: no std::format here.
#pragma once

#include <array>
#include <cstdint>
#include <mutex>

#include "pad_wheel.hpp"

namespace tokyobus::iop {

class Iop;
struct RpcCall;

class LgDev {
public:
    explicit LgDev(Iop& iop);
    void install();
    void reset();
    void vsync();  // a wheel plugged in or pulled out: tell the game (liblgdev's enumeration hint)

    // The wheel as the host sees it (pad_wheel_sdl.hpp); disconnected: no device. Any thread.
    void set_input(const WheelState& wheel);
    // The game's force effects playing now, added up (call from the guest's context, e.g. once a frame).
    WheelForce force();

    static constexpr uint32_t kServer = 0x046D046D;
    static constexpr uint32_t kVersion = 0x010B2400;   // 1.11.036, as liblgdev wants it exactly
    static constexpr uint32_t kNoDevice = 0x80000003;  // an error (bit 31): liblgdev's callers test only that bit
    static constexpr uint32_t kBadParameter = 0x80000004;
    static constexpr uint32_t kDeviceType = 0x12;      // Driving Force (tbg2 plays with 0x11 and 0x12)
    static constexpr uint32_t kHandle = 1;
    static constexpr unsigned kMaxEffects = 64;

    // The Driving Force's buttons as LGDEV reports them (position +0x14), by what tbg2 makes of them (0x183e88).
    static uint32_t device_buttons(const WheelState& wheel);
    // The 0x18-byte position (lgDevRead): +2 steering s16, +0xE accelerator u16, +0x10 brake u16, +0x12 hat
    // (0 up, clockwise to 7; 8 none), +0x14 buttons.
    static std::array<uint8_t, 0x18> position(const WheelState& wheel);

private:
    struct Effect {
        bool used = false, playing = false;
        uint64_t start = 0;  // EE cycle of its start
        std::array<uint8_t, 0x3C> p{};
    };
    void call(RpcCall& c);
    bool valid_handle(uint32_t h) const { return open_ && h == kHandle; }
    Effect* effect(uint32_t id);
    static float effect_force(const Effect& e, uint64_t now, WheelForce& spring);

    Iop& iop_;
    mutable std::mutex input_lock_;
    WheelState input_;
    bool presented_ = false;  // what the game was last told (enumeration, hint)
    bool open_ = false;
    uint32_t hint_address_ = 0;  // EE word liblgdev polls for "devices changed" (lgDevEnumHint)
    std::array<uint32_t, 8> properties_{};
    std::array<Effect, kMaxEffects> effects_{};
};

}  // namespace tokyobus::iop
