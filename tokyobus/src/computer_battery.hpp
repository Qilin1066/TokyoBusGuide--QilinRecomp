// The computer's battery, asked for on a thread of its own: some laptops take long over the answer, and the game's
// pictures would wait for it.
#pragma once

#include <atomic>
#include <chrono>
#include <system_error>
#include <thread>

#include <SDL3/SDL_power.h>

namespace tokyobus {

struct ComputerBattery {
    std::atomic<bool> there{false}, in_use{false};  // it has one; it runs on it
    std::atomic<int> percent{-1};                   // while it does, where that is known
};

// From the first call on (after SDL has started, and nobody else asks SDL then: its question isn't thread-safe).
inline const ComputerBattery& computer_battery() {
    static ComputerBattery& battery = []() -> ComputerBattery& {
        ComputerBattery& b = *new ComputerBattery;  // (never destroyed: its thread runs to the end)
        try {
            std::thread([&b] {
                for (;; std::this_thread::sleep_for(std::chrono::seconds(5))) {
                    int percent = -1;
                    const SDL_PowerState state = SDL_GetPowerInfo(nullptr, &percent);
                    if (state == SDL_POWERSTATE_NO_BATTERY) return;
                    const bool on = state == SDL_POWERSTATE_ON_BATTERY;
                    b.there = on || state == SDL_POWERSTATE_CHARGING || state == SDL_POWERSTATE_CHARGED;
                    b.percent = on ? percent : -1;
                    b.in_use = on;
                }
            }).detach();
        } catch (const std::system_error&) {
            // (No thread to be had: as a computer without a battery.)
        }
        return b;
    }();
    return battery;
}

}  // namespace tokyobus
