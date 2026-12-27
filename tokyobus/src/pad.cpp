// padman (pad.hpp, docs/iop.md for the request layouts as libpad sends them).
#include "pad.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include "iop.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;

// libpad's scePadGetState values and request states.
inline constexpr uint8_t kPadStateDisconn = 0, kPadStateStable = 6;
inline constexpr uint8_t kReqComplete = 0;

Pads::Pads(Iop& iop) : iop_(iop) {}

void Pads::reset() {
    std::lock_guard lock(input_lock_);
    for (Port& p : ports_) {
        const PadState input = p.input;
        const bool connected = p.connected;
        const WheelState wheel = p.wheel;
        const WheelPadMapping mapping = p.wheel_mapping;
        p = Port{};
        p.input = input;
        p.connected = connected;
        p.wheel = wheel;
        p.wheel_mapping = mapping;
    }
}

void Pads::install() {
    reset();
    for (Port& p : ports_) p.iop_act = iop_.heap_alloc(0x40);
    iop_.add_server({0x80000100, 0x80, [this](RpcCall& c) { command(c); }, "padman"});
    iop_.add_server({0x80000101, 0x80, [](RpcCall& c) {
                         rt::fatal("IOP: padman's second server (0x80000101) function 0x%x is not implemented", c.fn);
                     }, "padman"});
}

void Pads::set_input(unsigned port, const PadState& state, bool connected) {
    if (port >= ports_.size()) return;
    std::lock_guard lock(input_lock_);
    ports_[port].input = state;
    ports_[port].connected = connected;
}

void Pads::set_wheel(unsigned port, const WheelState& wheel, const WheelPadMapping& mapping) {
    if (port >= ports_.size()) return;
    std::lock_guard lock(input_lock_);
    ports_[port].wheel = wheel;
    ports_[port].wheel_mapping = mapping;
}

Rumble Pads::rumble(unsigned port) const {
    Rumble r;
    if (port >= ports_.size()) return r;
    const Port& p = ports_[port];
    if (!p.open || p.iop_act == 0) return r;
    // The EE's actuator record as it DMAs it: [4] = 1 when set, [8] = 6 bytes, [12..17] the bytes; SetActAlign
    // said which byte drives which motor (0 the small one, 1 the large one, 0xFF none).
    const uint8_t* a = const_cast<Iop&>(iop_).iop_ptr(p.iop_act, 0x40);
    if (rd32(a + 4) != 1) return r;
    for (unsigned i = 0; i < 6; ++i) {
        if (p.align[i] == 0) r.small_motor = a[12 + i] != 0;
        else if (p.align[i] == 1) r.large_motor = a[12 + i];
    }
    return r;
}

static Rumble stronger(const Rumble& a, const Rumble& b) {
    return {a.small_motor || b.small_motor, std::max(a.large_motor, b.large_motor)};
}

Rumble Pads::take_rumble(unsigned port) {
    if (port >= ports_.size()) return {};
    return stronger(rumble(port), std::exchange(ports_[port].knock, Rumble{}));
}

void Pads::command(RpcCall& c) {
    const uint32_t cmd = c.arg(0);
    const uint32_t port_no = c.send.size() >= 8 ? c.arg(4) : 0;
    auto port = [&]() -> Port& {
        if (port_no >= ports_.size()) rt::fatal("IOP: padman command 0x%x for port %u", cmd, port_no);
        return ports_[port_no];
    };
    switch (cmd) {
    case 0x10: c.ret(0xC, 1); return;  // init
    case 0x12: c.ret(0xC, iop_.config().game == Game::kTbg1 ? 0x402 : 0x422); return;  // module version (PADMAN.IRX's)
    case 0x01: {  // scePadPortOpen: {cmd, port, slot, -, EE buffer}
        Port& p = port();
        if (c.arg(8) != 0) { c.ret(0xC, 0); return; }  // only slot 0: no multitap
        p.open = true;
        p.ee_buffer = c.arg(0x10);
        p.frame = 0;
        p.analog = false;
        p.pressure_mask = 0;
        c.ret(0xC, 1);
        c.ret(0x14, p.iop_act);
        return;
    }
    case 0x0E: port().open = false; c.ret(0xC, 1); return;  // scePadPortClose
    case 0x0F:  // scePadEnd
        for (Port& p : ports_) p.open = false;
        c.ret(0xC, 1);
        return;
    case 0x06: {  // scePadSetMainMode: {cmd, port, slot, mode, lock}
        Port& p = port();
        p.analog = c.arg(0xC) == 1;
        c.ret(0x14, 1);
        return;
    }
    case 0x08: {  // scePadSetActAlign: 6 bytes at +12
        Port& p = port();
        // (A request shorter than that was read past its end: what lay beyond became the motors' alignment.)
        if (c.send.size() < 0xC + 6) rt::fatal("IOP: scePadSetActAlign with %zu bytes sent (its 6 bytes are at +12)", c.send.size());
        std::memcpy(p.align.data(), c.send.data() + 0xC, 6);
        c.ret(0x14, 1);
        return;
    }
    case 0x0A: port().pressure_mask = c.arg(0xC); c.ret(0x10, 1); return;  // scePadSetButtonInfo (pressures)
    case 0x0B: c.ret(0x1C, 1); return;                                    // scePadSetVrefParam
    case 0x0C: c.ret(0xC, 2); return;                                     // scePadGetPortMax
    case 0x0D: c.ret(0xC, 1); return;                                     // scePadGetSlotMax
    case 0x14: {
        // Called with a port; libpad returns the word at +8. Its meaning isn't known: 0 (logged once).
        static bool said = false;
        if (!said) rt::log("IOP: padman command 0x14 (port %u): answered 0", port_no);
        said = true;
        c.ret(8, 0);
        return;
    }
    default: rt::fatal("IOP: padman command 0x%x is not implemented", cmd);
    }
}

void Pads::write(unsigned index) {
    Port& p = ports_[index];
    PadState in;
    bool connected;
    {
        std::lock_guard lock(input_lock_);
        in = apply_wheel_to_pad(p.input, p.wheel, p.wheel_mapping);
        connected = p.connected || p.wheel.connected;
    }
    const uint32_t frame = ++p.frame;
    uint8_t h[kHalf] = {};
    const uint8_t id = !p.analog ? 0x41 : p.pressure_mask ? 0x79 : 0x73;
    if (connected) {
        const uint16_t wire = static_cast<uint16_t>(~in.buttons);
        h[kData + 0] = 0;
        h[kData + 1] = id;
        h[kData + 2] = static_cast<uint8_t>(wire);
        h[kData + 3] = static_cast<uint8_t>(wire >> 8);
        uint32_t length = 4;
        if (p.analog) {
            h[kData + 4] = in.right_x;
            h[kData + 5] = in.right_y;
            h[kData + 6] = in.left_x;
            h[kData + 7] = in.left_y;
            length = 8;
            if (p.pressure_mask) {
                std::memcpy(h + kData + 8, in.pressure.data(), in.pressure.size());
                length = 20;
            }
        }
        wr32(h + kLength, length);
        // The actuators: two motors, the small one (on/off) and the large one (8 bits), driven together.
        const uint8_t act[8] = {1, 0, 0, 0x31, 1, 1, 1, 0x34};
        std::memcpy(h + kActData, act, sizeof act);
        const uint8_t comb[4] = {2, 0, 1, 0};
        std::memcpy(h + kCombData, comb, sizeof comb);
        wr16(h + kModeTable, 4);      // digital
        wr16(h + kModeTable + 2, 7);  // DualShock (analog)
        h[kModeConfig] = 2;
        h[kModeCurId] = id;
        h[kModel] = 2;  // DualShock 2: pressures
        h[kDataReady] = 1;
        h[kNrModes] = 2;
        h[kModeCurOffs] = p.analog ? 1 : 0;
        h[kNrActuators] = 2;
        h[kNrActComb] = 1;
        h[kState] = kPadStateStable;
        h[kReqState] = kReqComplete;
        h[kCurrentTask] = 1;
        const uint8_t mask[4] = {0xFF, 0xFF, 0x03, 0x00};  // the pressure-sensitive buttons
        std::memcpy(h + kButtonMask, mask, 4);
    } else {
        h[kState] = kPadStateDisconn;
        h[kReqState] = kReqComplete;
    }
    wr32(h + kFrame, frame);
    std::memcpy(iop_.ee_ptr(p.ee_buffer + (frame & 1) * kHalf, kHalf), h, kHalf);
}

void Pads::vsync() {
    for (unsigned i = 0; i < ports_.size(); ++i) {
        if (!ports_[i].open) continue;
        ports_[i].knock = stronger(ports_[i].knock, rumble(i));
        write(i);
    }
}

}  // namespace tokyobus::iop
