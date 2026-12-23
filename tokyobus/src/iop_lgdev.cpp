// LGDEV: a Driving Force made from the host's wheel, or no device (iop_lgdev.hpp, docs/iop.md).
#include "iop_lgdev.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

#include "iop.hpp"
#include "qilin/rt/report.hpp"

namespace tokyobus::iop {

namespace rt = qilin::rt;

namespace {

int32_t s32(const uint8_t* p) { return static_cast<int32_t>(rd32(p)); }

// The Driving Force's button bits (position +0x14) for the DualShock's buttons: tbg2 turns them into the same
// actions as the pad's (its wheel code at 0x183f60 and its pad code at 0x1838f0 set the same internal bits).
struct ButtonBit {
    uint16_t ps2;
    uint32_t lgdev;
};
constexpr ButtonBit kButtonBits[] = {
    {kPs2Cross, 0x00010000},  {kPs2Square, 0x00020000}, {kPs2Circle, 0x00040000}, {kPs2Triangle, 0x00080000},
    {kPs2Start, 0x00100000},  {kPs2Select, 0x00200000}, {kPs2L1, 0x00400000},     {kPs2R1, 0x00800000},
    {kPs2L2, 0x01000000},     {kPs2R2, 0x02000000},     {kPs2L3, 0x04000000},     {kPs2R3, 0x08000000},
};
constexpr uint32_t kExtra1 = 0x10000000, kExtra2 = 0x20000000;

}  // namespace

LgDev::LgDev(Iop& iop) : iop_(iop) {}

void LgDev::reset() {
    open_ = false;
    hint_address_ = 0;
    properties_ = {};
    effects_ = {};
}

void LgDev::install() {
    reset();
    iop_.add_server({kServer, 0x240, [this](RpcCall& c) { call(c); }, "lgdev"});
}

void LgDev::set_input(const WheelState& wheel) {
    std::lock_guard lock(input_lock_);
    input_ = wheel;
}

void LgDev::vsync() {
    bool connected;
    {
        std::lock_guard lock(input_lock_);
        connected = input_.connected;
    }
    if (hint_address_ == 0 || connected == presented_) return;
    // liblgdev's lgDevEnumHint reads (and clears) this word; the game (0x133180) closes what it has open and
    // enumerates again when it isn't 0.
    iop_.ee_write32_now(hint_address_, 1);
    presented_ = connected;
    if (!connected) {
        open_ = false;
        for (Effect& e : effects_) e = Effect{};
    }
}

uint32_t LgDev::device_buttons(const WheelState& wheel) {
    uint32_t bits = 0;
    for (const ButtonBit& b : kButtonBits)
        if (wheel.buttons & b.ps2) bits |= b.lgdev;
    if (wheel.extra & 1) bits |= kExtra1;
    if (wheel.extra & 2) bits |= kExtra2;
    return bits;
}

std::array<uint8_t, 0x18> LgDev::position(const WheelState& wheel) {
    std::array<uint8_t, 0x18> p{};
    if (!wheel.connected) return p;
    const float s = std::clamp(wheel.steering, -1.0f, 1.0f);
    wr16(p.data() + 0x02, static_cast<uint16_t>(static_cast<int16_t>(std::lround(s * 32767.0f))));
    wr16(p.data() + 0x0E, static_cast<uint16_t>(std::lround(std::clamp(wheel.accelerator, 0.0f, 1.0f) * 65535.0f)));
    wr16(p.data() + 0x10, static_cast<uint16_t>(std::lround(std::clamp(wheel.brake, 0.0f, 1.0f) * 65535.0f)));
    const bool up = wheel.buttons & kPs2Up, down = wheel.buttons & kPs2Down;
    const bool left = wheel.buttons & kPs2Left, right = wheel.buttons & kPs2Right;
    uint8_t hat = 8;
    if (up && right) hat = 1;
    else if (down && right) hat = 3;
    else if (down && left) hat = 5;
    else if (up && left) hat = 7;
    else if (up) hat = 0;
    else if (right) hat = 2;
    else if (down) hat = 4;
    else if (left) hat = 6;
    p[0x12] = hat;
    wr32(p.data() + 0x14, device_buttons(wheel));
    return p;
}

LgDev::Effect* LgDev::effect(uint32_t id) {
    if (id >= kMaxEffects || !effects_[id].used) return nullptr;
    return &effects_[id];
}

// One effect at `now` (EE cycles). The 0x3C-byte effect as liblgdev sends it (lgDevDownloadForceEffect): +0 type;
// +4 duration (ms, -1 forever); +8 start delay (ms); then by type (docs/wheels.md has what is read and what is
// inferred):
//   0 constant {+0xC gain 0-255, +0x10 magnitude -255..255, +0x14 direction (degrees), +0x18.. envelope};
//   1 ramp {+0xC gain, +0x10 start, +0x14 end};
//   2-6 periodic: square, sine, triangle, saw up, saw down {+0xC gain, +0x10 magnitude 0-255, +0x14 offset
//       -127..127, +0x18 phase (degrees), +0x28 period (ms)};
//   7 condition (spring), two axes of {offset, deadband, coefficient +, coefficient -, saturation +, saturation -}
//       at +0xC and +0x24 (0-255 each); a wheel has one axis: the first.
// The push of types 0-6 (-1..1), or for a condition its spring in `spring`.
float LgDev::effect_force(const Effect& e, uint64_t now, WheelForce& spring) {
    const uint8_t* p = e.p.data();
    constexpr double kCyclesPerMs = static_cast<double>(kEeHz) / 1000.0;
    const double ms = static_cast<double>(now - std::min(now, e.start)) / kCyclesPerMs - s32(p + 8);
    if (ms < 0) return 0.0f;
    const int32_t duration = s32(p + 4);
    if (duration >= 0 && ms >= duration) return 0.0f;
    const uint8_t type = p[0];
    if (type == 7) {
        // As one spring: the stronger side's coefficient and saturation (SDL's spring has both sides too, but the
        // game sets them equal), several springs adding up.
        const float coefficient = static_cast<float>(std::max(s32(p + 0x14), s32(p + 0x18))) / 255.0f;
        const float saturation = static_cast<float>(std::max(s32(p + 0x1C), s32(p + 0x20))) / 255.0f;
        spring.spring = std::min(1.0f, spring.spring + std::clamp(coefficient, 0.0f, 1.0f));
        spring.spring_centre = std::clamp(static_cast<float>(s32(p + 0x0C)) / 255.0f, -1.0f, 1.0f);
        spring.spring_saturation = spring.spring_active ? std::max(spring.spring_saturation, saturation)
                                                        : std::clamp(saturation, 0.0f, 1.0f);
        spring.spring_active = true;
        return 0.0f;
    }
    const float gain = static_cast<float>(std::clamp(s32(p + 0x0C), 0, 255)) / 255.0f;
    float f = 0.0f;
    switch (type) {
    case 0: f = static_cast<float>(std::clamp(s32(p + 0x10), -255, 255)) / 255.0f; break;
    case 1: {
        const float a = static_cast<float>(s32(p + 0x10)) / 255.0f, b = static_cast<float>(s32(p + 0x14)) / 255.0f;
        const float t = duration > 0 ? static_cast<float>(ms / duration) : 0.0f;
        f = a + (b - a) * t;
        break;
    }
    case 2: case 3: case 4: case 5: case 6: {
        const float magnitude = static_cast<float>(std::clamp(s32(p + 0x10), 0, 255)) / 255.0f;
        const float offset = static_cast<float>(std::clamp(s32(p + 0x14), -127, 127)) / 255.0f;
        const double period = std::max(1, s32(p + 0x28));
        double phase = std::fmod(ms / period + s32(p + 0x18) / 360.0, 1.0);
        if (phase < 0) phase += 1.0;
        double w = 0;
        switch (type) {
        case 2: w = phase < 0.5 ? 1.0 : -1.0; break;
        case 3: w = std::sin(phase * 2.0 * std::numbers::pi); break;
        case 4: w = phase < 0.25 ? phase * 4.0 : phase < 0.75 ? 2.0 - phase * 4.0 : phase * 4.0 - 4.0; break;
        case 5: w = phase * 2.0 - 1.0; break;
        default: w = 1.0 - phase * 2.0; break;
        }
        f = offset + magnitude * static_cast<float>(w);
        break;
    }
    default: rt::fatal("IOP: lgdev force effect of type %u is not implemented", type);
    }
    return std::clamp(f * gain, -1.0f, 1.0f);
}

WheelForce LgDev::force() {
    WheelForce out;
    {
        std::lock_guard lock(input_lock_);
        if (!input_.connected) return out;
    }
    if (!open_) return out;
    const uint64_t t = iop_.now();
    float sum = 0.0f;
    for (Effect& e : effects_) {
        if (!e.used || !e.playing) continue;
        const int32_t duration = s32(e.p.data() + 4);
        const double ms = static_cast<double>(t - std::min(t, e.start)) * 1000.0 / static_cast<double>(kEeHz);
        // (In 64 bits: the game's duration and start delay are its own words, and their sum can pass 2^31.)
        if (duration >= 0 && ms >= static_cast<double>(int64_t{duration} + s32(e.p.data() + 8))) {
            e.playing = false;  // finished
            continue;
        }
        if (e.p[0] != 7) out.constant_active = true;
        sum += effect_force(e, t, out);
    }
    out.constant = std::clamp(sum, -1.0f, 1.0f);
    return out;
}

void LgDev::call(RpcCall& c) {
    // Every request sends and receives the same 0x240-byte record: [0] the result, the rest the call's own fields.
    std::memcpy(c.recv.data(), c.send.data(), std::min(c.recv.size(), c.send.size()));
    WheelState wheel;
    {
        std::lock_guard lock(input_lock_);
        wheel = input_;
    }
    auto ok = [&] { c.ret(0, 0); };
    // The fields read or written in bulk (positions, effects) need the record to reach them: a shorter request or
    // receive buffer stops the game rather than reading or writing past it.
    auto need = [&](size_t send, size_t recv) {
        if (c.send.size() < send || c.recv.size() < recv)
            rt::fatal("IOP: lgdev function 0x%x with %zu bytes sent and %zu to receive (it needs %zu and %zu)", c.fn,
                      c.send.size(), c.recv.size(), send, recv);
    };
    switch (c.fn) {
    case 0x0C:  // lgDevInit {.., @0x5c EE hint word}: [4] the driver's version
        hint_address_ = Iop::ee_physical(c.arg(0x5C));
        presented_ = wheel.connected;
        if (wheel.connected && hint_address_) c.ee_write32(hint_address_, 1);
        ok();
        c.ret(4, kVersion);
        return;
    case 0x01:  // lgDevEnumerate(index @4) -> descriptor @0x70 (0x18 bytes)
        presented_ = wheel.connected;
        if (!wheel.connected || c.arg(4) != 0) { c.ret(0, kNoDevice); return; }
        for (uint32_t i = 0; i < 0x18; i += 4) c.ret(0x70 + i, 0);
        c.ret(0x70, kDeviceType);  // the game's record +8: the type it plays by
        c.ret(0x78, 4);            // flags: the game sets property 4 on a 0x12 with bit 2 (force feedback, read as)
        c.ret(0x7C, 1);            // its byte +0xC: copied to the game's "present" word
        ok();
        return;
    case 0x02:  // lgDevOpen(index @4) -> handle @8
        if (!wheel.connected || c.arg(4) != 0) { c.ret(0, kNoDevice); return; }
        open_ = true;
        properties_ = {};
        c.ret(8, kHandle);
        ok();
        return;
    case 0x03:  // lgDevClose(handle @8)
        if (!valid_handle(c.arg(8))) { c.ret(0, kNoDevice); return; }
        open_ = false;
        for (Effect& e : effects_) e = Effect{};
        ok();
        return;
    case 0x04: case 0x05: {  // lgDevGet/SetDeviceProperty(handle @8, property @0x58, value @0x5c)
        if (!valid_handle(c.arg(8))) { c.ret(0, kNoDevice); return; }
        const uint32_t prop = c.arg(0x58);
        if (prop >= properties_.size()) { c.ret(0, kBadParameter); return; }
        if (c.fn == 0x05) properties_[prop] = c.arg(0x5C);
        else c.ret(0x5C, properties_[prop]);
        ok();
        return;
    }
    case 0x06: {  // lgDevRead / lgDevARead(handle @8, mode @0x60) -> position @0x70
        need(0, 0x70 + 0x18);
        const auto pos = position(valid_handle(c.arg(8)) ? wheel : WheelState{});
        std::memcpy(c.recv.data() + 0x70, pos.data(), pos.size());
        c.ret(0, valid_handle(c.arg(8)) && wheel.connected ? 0 : kNoDevice);
        return;
    }
    case 0x0E: {  // lgDevReadMulti(count @0x5c, handles @8+4i, modes @0x60+4i) -> positions @0x70+0x18i
        const uint32_t n = c.arg(0x5C);
        if (n < 1 || n > 4) { c.ret(0, kBadParameter); return; }
        need(0, 0x70 + 0x18 * n);
        bool all = true;
        for (uint32_t i = 0; i < n; ++i) {
            const bool v = valid_handle(c.arg(8 + 4 * i)) && wheel.connected;
            all = all && v;
            const auto pos = position(v ? wheel : WheelState{});
            std::memcpy(c.recv.data() + 0x70 + 0x18 * i, pos.data(), pos.size());
        }
        c.ret(0, all ? 0 : kNoDevice);
        return;
    }
    case 0x07: {  // lgDevDownloadForceEffect(handle @8, effect @0x70) -> effect id @0x18
        if (!valid_handle(c.arg(8))) { c.ret(0, kNoDevice); return; }
        need(0x70 + sizeof(Effect::p), 0);
        if (c.send[0x70] > 7) rt::fatal("IOP: lgdev force effect of type %u is not implemented", c.send[0x70]);
        const auto it = std::ranges::find_if(effects_, [](const Effect& e) { return !e.used; });
        if (it == effects_.end()) { c.ret(0, kBadParameter); return; }
        *it = Effect{};
        it->used = true;
        std::memcpy(it->p.data(), c.send.data() + 0x70, it->p.size());
        c.ret(0x18, static_cast<uint32_t>(it - effects_.begin()));
        ok();
        return;
    }
    case 0x0D: {  // lgDevUpdateForceEffect(effect id @0x18, effect @0x70)
        Effect* e = effect(c.arg(0x18));
        if (!e) { c.ret(0, kBadParameter); return; }
        need(0x70 + sizeof(Effect::p), 0);
        if (c.send[0x70] > 7) rt::fatal("IOP: lgdev force effect of type %u is not implemented", c.send[0x70]);
        std::memcpy(e->p.data(), c.send.data() + 0x70, e->p.size());
        ok();
        return;
    }
    case 0x08: case 0x09: case 0x0A: {  // lgDevStart/Stop/DestroyForceEffect(effect id @0x18)
        Effect* e = effect(c.arg(0x18));
        if (!e) { c.ret(0, kBadParameter); return; }
        if (c.fn == 0x08) {
            e->playing = true;
            e->start = iop_.now();
        } else if (c.fn == 0x09) {
            e->playing = false;
        } else {
            *e = Effect{};
        }
        ok();
        return;
    }
    case 0x0F: case 0x10: {  // lgDevStart/StopForceEffectMulti(count @0x5c, ids @0x18+4i)
        const uint32_t n = c.arg(0x5C);
        if (n < 1 || n > 16) { c.ret(0, kBadParameter); return; }
        for (uint32_t i = 0; i < n; ++i)
            if (Effect* e = effect(c.arg(0x18 + 4 * i))) {
                e->playing = c.fn == 0x0F;
                e->start = iop_.now();
            }
        ok();
        return;
    }
    case 0x11:  // lgDevPrepareForIOPReboot
    case 0x12:  // sent at init when a reboot left a request pending
        ok();
        return;
    default:
        rt::fatal("IOP: lgdev function 0x%x is not implemented", c.fn);
    }
}

}  // namespace tokyobus::iop
