// The host's steering wheel (library tokyobus_wheel, SDL3; docs/wheels.md): every joystick SDL sees (a wheel base,
// separate pedals, a shifter, a button box), read through the WheelSettings' bindings into one WheelState a frame;
// force feedback on the steering device through SDL haptics (spring, damper and constant force effects, or all of it
// as one constant force where the driver only has that, or rumble); and what the F1 menu's Wheel page needs: the
// devices, "Find it" listening, live readings.
//
// The machine's frame, on the main thread after SDL's events are pumped:
//     const WheelState w = wheel.poll();
//     tbg2, wheel.tbg2_mode == "lgdev":  iop.lgdev().set_input(w);  wheel.set_force(iop.lgdev().force());
//     otherwise (tbg1, tbg2 pad mode):   iop.pads().set_wheel(0, w, settings.wheel.pad);  wheel.set_force({});
// (While the menu is open or the window has no focus: wheel.set_force({}) and wheel.pause(true).)
//
// Runtime code: no std::format here.
#pragma once

#include <SDL3/SDL.h>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pad_wheel.hpp"
#include "pad_wheel_moza.hpp"
#include "settings_wheel.hpp"

namespace tokyobus {

class WheelInput {
public:
    explicit WheelInput(const WheelSettings& settings);  // starts SDL's joystick and haptic parts
    ~WheelInput();
    WheelInput(const WheelInput&) = delete;
    WheelInput& operator=(const WheelInput&) = delete;

    void configure(const WheelSettings& settings);  // the menu changed them
    const WheelSettings& settings() const { return settings_; }

    // The wheel now (disconnected: none, or the settings say off). `seconds`: since the last poll (the damper's
    // speed in the software force).
    WheelState poll(float seconds = 1.0f / 60.0f);
    // The game's force (WheelForce{} for none: then only the player's centring spring and damper).
    void set_force(const WheelForce& game);
    void pause(bool paused);  // the menu or another window: no force at all

    // ---- For the menu ----
    struct Device {
        SDL_JoystickID id = 0;
        SDL_Joystick* joystick = nullptr;
        std::string guid, name;
        bool wheel = false;  // SDL calls it a wheel
        SDL_Haptic* haptic = nullptr;
        std::vector<float> rest;        // its axes when listening began (or first heard of since)
        std::vector<bool> rest_known;
        std::vector<bool> rest_buttons;  // its buttons then (held ones are not what the player pressed)
        std::vector<Uint8> rest_hats;
    };
    const std::vector<std::unique_ptr<Device>>& devices() const { return devices_; }
    float read(const WheelBinding& b) const;   // an axis -1..1, a button or hat 0/1; 0 for a device not there
    WheelBinding steering_binding() const;     // the settings' or, empty, the first wheel's axis 0
    // The joystick is the wheel in use (the steering device, or a pedal's), so not to be read as a pad as well
    // (qilin::host::Display::set_pad_excluded). False while the wheel is off.
    bool uses(SDL_JoystickID id) const;
    float angle() const { return angle_; }     // the wheel's last angle (degrees from the centre)
    const WheelState& last() const { return last_; }
    const std::string& force_status() const { return force_status_; }
    const std::string& moza_status() const { return moza_.status(); }
    void retry_moza();

    // "Find it": the player turns the wheel, presses a pedal or a button; heard() gives the binding once.
    enum class Listen { none, steering, pedal, button };
    void listen(Listen what);
    Listen listening() const { return listen_; }
    std::optional<WheelBinding> heard();
    // While listening for a pedal: the axis moved most, and its released and furthest readings (the menu's Done).
    const WheelBinding& pedal_candidate() const { return pedal_candidate_; }
    std::pair<float, float> pedal_range() const { return {pedal_rest_, pedal_far_}; }
    void stop_listening() { listen_ = Listen::none; }

private:
    void scan();
    Device* find(const std::string& guid) const;
    void close_haptics();
    void open_haptics(Device& d);
    float pedal(const PedalSettings& p, size_t which);

    WheelSettings settings_;
    Uint32 started_ = 0;  // the SDL parts this started (SDL_INIT_JOYSTICK, SDL_INIT_HAPTIC)
    std::vector<std::unique_ptr<Device>> devices_;
    int joystick_count_ = -1;
    WheelState last_;
    float angle_ = 0.0f, last_position_ = 0.0f, velocity_ = 0.0f;
    struct PedalRest {
        SDL_JoystickID device = 0;
        int axis = -1;
        float reading = 0.0f;
    };
    std::array<PedalRest, 2> auto_rest_{};  // independent calibration for each current device and axis
    SDL_JoystickID sampled_steering_ = 0;
    MozaAngle moza_;
    bool moza_tried_ = false;

    // Force feedback on the steering device.
    Device* force_device_ = nullptr;
    SDL_HapticEffectID spring_ = -1, damper_ = -1, constant_ = -1;
    bool running_[3] = {};
    bool paused_ = false, rumbling_ = false;
    std::string force_status_ = "No force feedback device";

    Listen listen_ = Listen::none;
    std::optional<WheelBinding> heard_;
    WheelBinding pedal_candidate_;
    float pedal_rest_ = 0.0f, pedal_far_ = 0.0f;
};

}  // namespace tokyobus
