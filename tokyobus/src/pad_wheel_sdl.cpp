// The host's steering wheel through SDL3 (pad_wheel_sdl.hpp, docs/wheels.md).
#include "pad_wheel_sdl.hpp"

#include <algorithm>
#include <cmath>

#include "qilin/rt/report.hpp"
#include "steering.hpp"

namespace tokyobus {

namespace rt = qilin::rt;

namespace {

float axis_of(SDL_Joystick* j, int axis) {
    const Sint16 v = SDL_GetJoystickAxis(j, axis);
    return v < 0 ? static_cast<float>(v) / 32768.0f : static_cast<float>(v) / 32767.0f;
}

// Whether the device has said where this axis is: SDL gives 0 until its first report, and some bases send that only once
// something is moved. A pedal read at 0 then stood half way down, and one without calibration took the middle for its
// rest: let go, it counted as floored.
bool reported(SDL_Joystick* j, int axis) { return SDL_GetJoystickAxisInitialState(j, axis, nullptr); }

std::optional<float> read_axis(const WheelInput::Device* device, const WheelBinding& binding) {
    if (!device || binding.kind != WheelBinding::Kind::axis || binding.value != 0 ||
        binding.index < 0 || binding.index >= SDL_GetNumJoystickAxes(device->joystick)) return std::nullopt;
    return axis_of(device->joystick, binding.index);
}

std::string guid_of(SDL_JoystickID id) {
    char text[64] = {};
    SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), text, sizeof text);
    return text;
}

// A wheel's own buttons by default (Logitech's and Thrustmaster's usual order: the PlayStation-style face buttons,
// the paddles, the shoulder buttons, share/options, the stick clicks); its first hat is the D-pad.
constexpr Control kDefaultButtons[12] = {kCtlCross, kCtlSquare, kCtlCircle, kCtlTriangle, kCtlR1, kCtlL1,
                                         kCtlR2,    kCtlL2,     kCtlSelect, kCtlStart,    kCtlR3, kCtlL3};
constexpr uint16_t kControlBits[16] = {kPs2Cross, kPs2Circle, kPs2Square, kPs2Triangle, kPs2L1, kPs2R1,
                                       kPs2L2,    kPs2R2,     kPs2L3,     kPs2R3,       kPs2Start, kPs2Select,
                                       kPs2Up,    kPs2Down,   kPs2Left,   kPs2Right};

}  // namespace

WheelInput::WheelInput(const WheelSettings& settings) : settings_(settings) {
    // Apart: a wheel still steers where SDL's haptics can't start (no force feedback then). Only what started here is
    // quit at the end (SDL counts its users: quitting a part that didn't start would stop the host's controllers).
    if (SDL_InitSubSystem(SDL_INIT_JOYSTICK)) started_ |= SDL_INIT_JOYSTICK;
    else rt::log("wheel: SDL's joystick support didn't start: %s", SDL_GetError());
    if (SDL_InitSubSystem(SDL_INIT_HAPTIC)) started_ |= SDL_INIT_HAPTIC;
    else rt::log("wheel: SDL's force feedback support didn't start (the wheel works without it): %s", SDL_GetError());
    scan();
}

WheelInput::~WheelInput() {
    close_haptics();
    for (auto& d : devices_) SDL_CloseJoystick(d->joystick);
    devices_.clear();
    moza_.close();
    if (started_) SDL_QuitSubSystem(started_);
}

void WheelInput::configure(const WheelSettings& settings) {
    const bool steering_changed = settings.steering != settings_.steering || settings.enabled != settings_.enabled ||
                                  settings.angle_source != settings_.angle_source || settings.moza_sdk != settings_.moza_sdk;
    if (steering_changed || settings.force_feedback != settings_.force_feedback) close_haptics();
    if (steering_changed) sampled_steering_ = 0;
    if (settings.accelerator != settings_.accelerator) auto_rest_[0] = {};
    if (settings.brake != settings_.brake) auto_rest_[1] = {};
    if (settings.angle_source != settings_.angle_source || settings.moza_sdk != settings_.moza_sdk) retry_moza();
    settings_ = settings;
}

void WheelInput::retry_moza() {
    moza_.close();
    moza_tried_ = false;
}

// ---- Devices ----

void WheelInput::scan() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&count);
    // Gone: closed (their haptics first).
    for (size_t i = 0; i < devices_.size();) {
        bool there = false;
        for (int k = 0; ids && k < count; ++k) there = there || ids[k] == devices_[i]->id;
        if (there && SDL_JoystickConnected(devices_[i]->joystick)) { ++i; continue; }
        if (force_device_ == devices_[i].get()) close_haptics();
        SDL_CloseJoystick(devices_[i]->joystick);
        devices_.erase(devices_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    // New: opened (a joystick open twice is shared with the host's gamepad layer: SDL counts the references).
    for (int k = 0; ids && k < count; ++k) {
        if (std::ranges::any_of(devices_, [&](const auto& d) { return d->id == ids[k]; })) continue;
        auto d = std::make_unique<Device>();
        d->id = ids[k];
        d->joystick = SDL_OpenJoystick(ids[k]);
        if (!d->joystick) continue;
        d->guid = guid_of(ids[k]);
        const char* n = SDL_GetJoystickName(d->joystick);
        d->name = n ? n : "";
        d->wheel = SDL_GetJoystickType(d->joystick) == SDL_JOYSTICK_TYPE_WHEEL;
        devices_.push_back(std::move(d));
    }
    SDL_free(ids);
    joystick_count_ = count;
}

WheelInput::Device* WheelInput::find(const std::string& guid) const {
    for (const auto& d : devices_)
        if (d->guid == guid) return d.get();
    return nullptr;
}

WheelBinding WheelInput::steering_binding() const {
    if (!settings_.steering.empty()) return settings_.steering;
    for (const auto& d : devices_)
        if (d->wheel && SDL_GetNumJoystickAxes(d->joystick) > 0)
            return WheelBinding{WheelBinding::Kind::axis, d->guid, d->name, 0, 0};
    return {};
}

bool WheelInput::uses(SDL_JoystickID id) const {
    if (!settings_.enabled) return false;
    const WheelBinding steer = steering_binding();
    const auto* steering = find(steer.device);
    if (steering && steering->id == id && (read_axis(steering, steer) || settings_.angle_source == "moza")) return true;
    const auto bound_to = [&](const WheelBinding& b) {
        const auto* device = find(b.device);
        return device && device->id == id && read_axis(device, b).has_value();
    };
    return bound_to(settings_.accelerator.axis) ||
           (!settings_.combined_pedals && bound_to(settings_.brake.axis));
}

float WheelInput::read(const WheelBinding& b) const {
    const Device* d = b.empty() ? nullptr : find(b.device);
    if (!d || b.index < 0) return 0.0f;
    switch (b.kind) {
    case WheelBinding::Kind::button:
        return b.index < SDL_GetNumJoystickButtons(d->joystick) && SDL_GetJoystickButton(d->joystick, b.index) ? 1.0f : 0.0f;
    case WheelBinding::Kind::hat:
        return b.index < SDL_GetNumJoystickHats(d->joystick) && (SDL_GetJoystickHat(d->joystick, b.index) & b.value) ? 1.0f : 0.0f;
    case WheelBinding::Kind::axis: {
        if (b.index >= SDL_GetNumJoystickAxes(d->joystick)) return 0.0f;
        const float v = axis_of(d->joystick, b.index);
        if (b.value == 0) return v;
        return v * static_cast<float>(b.value) > 0.5f ? 1.0f : 0.0f;  // an axis pressed like a button
    }
    default: return 0.0f;
    }
}

float WheelInput::pedal(const PedalSettings& p, size_t which) {
    WheelBinding axis = p.axis;
    if (axis.empty()) {
        // Not bound: the steering wheel's axes 1 and 2, if it is a wheel (most bases with their own pedals).
        const WheelBinding s = steering_binding();
        const Device* d = s.empty() ? nullptr : find(s.device);
        if (!d || !d->wheel) return 0.0f;
        axis = WheelBinding{WheelBinding::Kind::axis, d->guid, d->name, static_cast<int>(which) + 1, 0};
    }
    const auto* device = find(axis.device);
    const auto travel = read_axis(device, axis);
    if (!travel || !reported(device->joystick, axis.index)) return 0.0f;
    float rest = p.rest, full = p.full;
    if (!p.calibrated()) {
        auto& saved = auto_rest_[which];
        if (saved.device != device->id || saved.axis != axis.index) saved = {device->id, axis.index, *travel};
        rest = saved.reading;
        full = rest >= 0.0f ? -1.0f : 1.0f;
    }
    return pedal_travel(*travel, rest, full, static_cast<float>(p.deadzone_low) / 100.0f,
                        static_cast<float>(p.deadzone_high) / 100.0f);
}

// ---- The frame ----

WheelState WheelInput::poll(float seconds) {
    int count = 0;
    SDL_free(SDL_GetJoysticks(&count));
    if (count != joystick_count_ || std::ranges::any_of(devices_, [](const auto& d) { return !SDL_JoystickConnected(d->joystick); }))
        scan();

    // Listening ("Find it"): what moved furthest since listening began, or a button newly pressed.
    if (listen_ != Listen::none) {
        float best = 0.0f, rest_value = 0.0f, now_value = 0.0f;
        WheelBinding found;
        for (const auto& d : devices_) {
            for (size_t a = 0; a < d->rest.size(); ++a) {
                const float now = axis_of(d->joystick, static_cast<int>(a));
                // (First heard of now: this is its rest, not a move from 0.)
                if (!d->rest_known[a]) {
                    if (reported(d->joystick, static_cast<int>(a))) d->rest_known[a] = true, d->rest[a] = now;
                    continue;
                }
                const float moved = std::fabs(now - d->rest[a]);
                if (moved > best) {
                    best = moved;
                    found = WheelBinding{WheelBinding::Kind::axis, d->guid, d->name, static_cast<int>(a), 0};
                    rest_value = d->rest[a];
                    now_value = now;
                }
            }
            if (listen_ == Listen::button && !heard_) {
                for (int b = 0; b < SDL_GetNumJoystickButtons(d->joystick) && !heard_; ++b) {
                    const bool held = static_cast<size_t>(b) < d->rest_buttons.size() && d->rest_buttons[static_cast<size_t>(b)];
                    if (SDL_GetJoystickButton(d->joystick, b) && !held)
                        heard_ = WheelBinding{WheelBinding::Kind::button, d->guid, d->name, b, 0};
                }
                for (int h = 0; h < SDL_GetNumJoystickHats(d->joystick) && !heard_; ++h) {
                    const Uint8 held = static_cast<size_t>(h) < d->rest_hats.size() ? d->rest_hats[static_cast<size_t>(h)] : 0;
                    const Uint8 v = SDL_GetJoystickHat(d->joystick, h) & static_cast<Uint8>(~held);
                    for (const int dir : {SDL_HAT_UP, SDL_HAT_RIGHT, SDL_HAT_DOWN, SDL_HAT_LEFT})
                        if ((v & dir) && !heard_) heard_ = WheelBinding{WheelBinding::Kind::hat, d->guid, d->name, h, dir};
                }
            }
        }
        if (listen_ == Listen::button && heard_) {
            listen_ = Listen::none;
        } else if (listen_ == Listen::steering && best > 0.12f) {
            heard_ = found;
            listen_ = Listen::none;
        } else if (listen_ == Listen::button && best > 0.6f) {
            found.value = now_value > rest_value ? 1 : -1;  // an axis pressed like a button, that way round
            heard_ = found;
            listen_ = Listen::none;
        } else if (listen_ == Listen::pedal && best > std::max(0.3f, std::fabs(pedal_far_ - pedal_rest_))) {
            pedal_candidate_ = found;
            pedal_rest_ = rest_value;
            pedal_far_ = now_value;
        }
    }

    WheelState w;
    const WheelBinding steer = steering_binding();
    const Device* steering = find(steer.device);
    std::optional<float> degrees;
    if (settings_.enabled && steering && settings_.angle_source == "moza") {
        if (!moza_.is_open() && !moza_tried_) {
            moza_tried_ = true;
            std::string path = settings_.moza_sdk;
            if (path.empty()) {
                const char* base = SDL_GetBasePath();
                path = std::string(base ? base : "") + "MOZA_SDK.dll";
            }
            moza_.open(path);
        }
        if (const auto a = moza_.read()) degrees = static_cast<float>(*a);
    }
    // The range of the wheel's turn that gives the game's full lock. An axis spans `rotation` degrees and no more: a
    // range beyond it (a 270-degree wheel left at the 540 default, or the rotation lowered after the range was set)
    // never reached the game's full lock, which an axis's end now gives. (MOZA's physical angle has no such end.)
    float range = settings_.steering_range;
    if (settings_.enabled && !degrees) {
        if (const auto raw = read_axis(steering, steer)) {
            degrees = angle_of_axis(*raw, settings_.rotation, settings_.steering_centre);
            range = std::min(range, settings_.rotation);
        }
    }
    if (!degrees) {
        if (force_device_) close_haptics();
        sampled_steering_ = 0;
        angle_ = last_position_ = velocity_ = 0.0f;
        last_ = w;
        return w;
    }
    w.connected = true;
    angle_ = *degrees * (settings_.steering_invert ? -1.0f : 1.0f);
    w.steering = steering_of_angle(angle_, range, settings_.steering_deadzone);
    velocity_ = sampled_steering_ == steering->id && std::isfinite(seconds) && seconds > 0.0f
        ? std::clamp((w.steering - last_position_) / seconds / 2.0f, -1.0f, 1.0f)
        : 0.0f;
    sampled_steering_ = steering->id;
    last_position_ = w.steering;

    // Pedals.
    if (settings_.combined_pedals) {
        const PedalSettings& p = settings_.accelerator;
        const Device* const pedals = find(p.axis.device);
        if (const auto sample = read_axis(pedals, p.axis); sample && reported(pedals->joystick, p.axis.index))
            split_combined_pedals(*sample, p.calibrated() ? p.rest : 0.0f, p.calibrated() ? p.full : -1.0f,
                                  w.accelerator, w.brake,
                                  static_cast<float>(p.deadzone_low) / 100.0f, static_cast<float>(p.deadzone_high) / 100.0f,
                                  static_cast<float>(settings_.brake.deadzone_low) / 100.0f,
                                  static_cast<float>(settings_.brake.deadzone_high) / 100.0f);
    } else {
        w.accelerator = pedal(settings_.accelerator, 0);
        w.brake = pedal(settings_.brake, 1);
    }
    w.accelerator = steered(w.accelerator, 100, settings_.accelerator.gentle);
    w.brake = steered(w.brake, 100, settings_.brake.gentle);

    // Buttons: the bound ones from any device, and the steering device's own by default.
    for (unsigned i = 0; i < kWheelButtonCount; ++i) {
        if (read(settings_.buttons[i]) < 0.5f) continue;
        if (i < 16) w.buttons |= kControlBits[i];
        else w.extra |= static_cast<uint8_t>(1u << (i - 16));
    }
    if (settings_.default_buttons) {
        const Device* d = steering;
        const int n = std::min(SDL_GetNumJoystickButtons(d->joystick), 12);
        for (int b = 0; b < n; ++b)
            if (settings_.buttons[kDefaultButtons[b]].empty() && SDL_GetJoystickButton(d->joystick, b))
                w.buttons |= kControlBits[kDefaultButtons[b]];
        if (SDL_GetNumJoystickHats(d->joystick) > 0) {
            const Uint8 h = SDL_GetJoystickHat(d->joystick, 0);
            if ((h & SDL_HAT_UP) && settings_.buttons[kCtlUp].empty()) w.buttons |= kPs2Up;
            if ((h & SDL_HAT_DOWN) && settings_.buttons[kCtlDown].empty()) w.buttons |= kPs2Down;
            if ((h & SDL_HAT_LEFT) && settings_.buttons[kCtlLeft].empty()) w.buttons |= kPs2Left;
            if ((h & SDL_HAT_RIGHT) && settings_.buttons[kCtlRight].empty()) w.buttons |= kPs2Right;
        }
    }
    last_ = w;
    return w;
}

// ---- Listening ----

void WheelInput::listen(Listen what) {
    scan();
    listen_ = what;
    heard_.reset();
    pedal_candidate_ = {};
    pedal_rest_ = pedal_far_ = 0.0f;
    for (auto& d : devices_) {
        d->rest.clear();
        d->rest_known.clear();
        d->rest_buttons.clear();
        d->rest_hats.clear();
        for (int a = 0; a < SDL_GetNumJoystickAxes(d->joystick); ++a) d->rest.push_back(axis_of(d->joystick, a)), d->rest_known.push_back(reported(d->joystick, a));
        for (int b = 0; b < SDL_GetNumJoystickButtons(d->joystick); ++b) d->rest_buttons.push_back(SDL_GetJoystickButton(d->joystick, b));
        for (int h = 0; h < SDL_GetNumJoystickHats(d->joystick); ++h) d->rest_hats.push_back(SDL_GetJoystickHat(d->joystick, h));
    }
}

std::optional<WheelBinding> WheelInput::heard() {
    auto h = heard_;
    heard_.reset();
    return h;
}

// ---- Force feedback ----

void WheelInput::close_haptics() {
    if (force_device_ && force_device_->haptic) {
        SDL_StopHapticEffects(force_device_->haptic);
        SDL_CloseHaptic(force_device_->haptic);  // (destroys its effects)
        force_device_->haptic = nullptr;
    }
    if (force_device_ && rumbling_) SDL_RumbleJoystick(force_device_->joystick, 0, 0, 0);
    force_device_ = nullptr;
    spring_ = damper_ = constant_ = -1;
    running_[0] = running_[1] = running_[2] = false;
    rumbling_ = false;
    force_status_ = "No force feedback device";
}

void WheelInput::open_haptics(Device& d) {
    force_device_ = &d;
    d.haptic = (started_ & SDL_INIT_HAPTIC) ? SDL_OpenHapticFromJoystick(d.joystick) : nullptr;
    if (!d.haptic) {
        force_status_ = "No force feedback motor (" + std::string(SDL_GetError()) + "): rumble if it has it";
        return;
    }
    const Uint32 features = SDL_GetHapticFeatures(d.haptic);
    if (features & SDL_HAPTIC_AUTOCENTER) SDL_SetHapticAutocenter(d.haptic, 0);  // the centring is ours
    if (features & SDL_HAPTIC_GAIN) SDL_SetHapticGain(d.haptic, 100);
    SDL_HapticEffect e{};
    if (features & SDL_HAPTIC_SPRING) {
        e.condition.type = SDL_HAPTIC_SPRING;
        e.condition.direction.type = SDL_HAPTIC_STEERING_AXIS;
        e.condition.length = SDL_HAPTIC_INFINITY;
        spring_ = SDL_CreateHapticEffect(d.haptic, &e);
    }
    if (features & SDL_HAPTIC_DAMPER) {
        e = {};
        e.condition.type = SDL_HAPTIC_DAMPER;
        e.condition.direction.type = SDL_HAPTIC_STEERING_AXIS;
        e.condition.length = SDL_HAPTIC_INFINITY;
        damper_ = SDL_CreateHapticEffect(d.haptic, &e);
    }
    if (features & SDL_HAPTIC_CONSTANT) {
        e = {};
        e.constant.type = SDL_HAPTIC_CONSTANT;
        e.constant.direction.type = SDL_HAPTIC_STEERING_AXIS;
        e.constant.length = SDL_HAPTIC_INFINITY;
        constant_ = SDL_CreateHapticEffect(d.haptic, &e);
    }
    if (spring_ < 0 && damper_ < 0 && constant_ < 0) {
        force_status_ = "The wheel's driver has none of spring, damper or constant force: rumble";
        SDL_CloseHaptic(d.haptic);
        d.haptic = nullptr;
        return;
    }
    std::string kinds = spring_ >= 0 ? "spring" : "";
    if (damper_ >= 0) kinds += kinds.empty() ? "damper" : ", damper";
    if (constant_ >= 0) kinds += kinds.empty() ? "constant force" : ", constant force";
    force_status_ = "Force feedback: " + kinds + "." + (spring_ < 0 || damper_ < 0 ? " The rest is made as a constant force." : "");
}

void WheelInput::pause(bool paused) {
    paused_ = paused;
    if (paused) set_force({});
}

void WheelInput::set_force(const WheelForce& game) {
    const WheelBinding steer = steering_binding();
    Device* d = steer.empty() ? nullptr : find(steer.device);
    if (!d || d->id != sampled_steering_ || !settings_.enabled || !settings_.force_feedback) {
        if (force_device_) close_haptics();
        return;
    }
    if (d != force_device_) {
        close_haptics();
        if (paused_) return;
        open_haptics(*d);
    }
    // In the game's direction: device_force turns it to the device's (steering_invert, force_invert).
    ForceSettings in_game_direction = settings_.force();
    in_game_direction.invert = false;
    const ForceMix m = paused_ ? ForceMix{} : mix_force(game, in_game_direction);
    SDL_Haptic* h = force_device_->haptic;
    if (!h) {  // rumble: the size of the push
        const float level = std::fabs(software_force(ForceMix{m.constant, 0, 0, 1, 0}, 0, 0));
        const auto r = static_cast<Uint16>(std::lround(level * 65535.0f));
        if (r == 0 && !rumbling_) return;
        SDL_RumbleJoystick(force_device_->joystick, r, r, 100);
        rumbling_ = r != 0;
        return;
    }
    auto run = [&](int which, SDL_HapticEffectID id, bool on, const SDL_HapticEffect& e) {
        if (id < 0) return;
        if (!on) {
            if (running_[which]) SDL_StopHapticEffect(h, id);
            running_[which] = false;
            return;
        }
        SDL_UpdateHapticEffect(h, id, &e);
        if (!running_[which]) running_[which] = SDL_RunHapticEffect(h, id, 1);
    };
    auto condition = [](Uint16 type, float coefficient, float centre, float saturation) {
        SDL_HapticEffect e{};
        e.condition.type = type;
        e.condition.direction.type = SDL_HAPTIC_STEERING_AXIS;
        e.condition.length = SDL_HAPTIC_INFINITY;
        const auto c = static_cast<Sint16>(std::lround(std::clamp(coefficient, 0.0f, 1.0f) * 32767.0f));
        const auto s = static_cast<Uint16>(std::lround(std::clamp(saturation, 0.0f, 1.0f) * 65535.0f));
        e.condition.right_coeff[0] = e.condition.left_coeff[0] = c;
        e.condition.right_sat[0] = e.condition.left_sat[0] = s;
        e.condition.center[0] = static_cast<Sint16>(std::lround(std::clamp(centre, -1.0f, 1.0f) * 32767.0f));
        return e;
    };
    // What the driver can't do as a condition goes into the constant force, made here from the wheel's position.
    const DeviceForce device = device_force(m, spring_ >= 0, damper_ >= 0, last_.steering, velocity_,
                                            settings_.steering_invert, settings_.force_invert);
    const float constant = device.constant;
    run(0, spring_, m.spring > 0.0f, condition(SDL_HAPTIC_SPRING, m.spring, device.spring_centre, m.spring_saturation));
    run(1, damper_, m.damper > 0.0f, condition(SDL_HAPTIC_DAMPER, m.damper, 0.0f, 1.0f));
    SDL_HapticEffect e{};
    e.constant.type = SDL_HAPTIC_CONSTANT;
    e.constant.direction.type = SDL_HAPTIC_STEERING_AXIS;
    e.constant.length = SDL_HAPTIC_INFINITY;
    e.constant.level = static_cast<Sint16>(std::lround(std::clamp(constant, -1.0f, 1.0f) * 32767.0f));
    run(2, constant_, constant != 0.0f, e);
}

}  // namespace tokyobus
