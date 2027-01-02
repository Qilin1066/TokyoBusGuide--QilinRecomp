// What the DualShock 2's controls do in the bus, for the settings menu: the games say it in Japanese only, on a page of
// their own options. Read from the game's memory, so that it is right after the player changed it there as well.
//
// Runtime code: no std::format.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "pad_state.hpp"

namespace tokyobus {

struct ControlJob {
    const char* drive = nullptr;  // at the wheel
    const char* menu = nullptr;   // in the game's menus
    bool operator==(const ControlJob&) const = default;
};
using ControlJobs = std::array<ControlJob, kControlCount>;

// tbg2's key configuration (docs/wheels.md): 128 bytes for each of six, the one chosen in bits 12 to 16 of the word its
// pointer at 0x1d15b88 leads to; an action's code is the first byte of its four. `ram`: the machine's 32 MB.
inline constexpr uint32_t kTbg2KeyTable = 0x1e571d0, kTbg2OptionsPointer = 0x1d15b88;
inline ControlJobs tbg2_control_jobs(const uint8_t* ram) {
    // By action, as the game names them (0x205c90).
    static constexpr const char* kActions[31] = {
        "OK", "Back", nullptr, nullptr, nullptr, nullptr,  // (the four ways in a menu say themselves)
        "Accelerator", "Brake", nullptr, "Steering", "Steering",  // (8: a wheel's axis)
        "Horn", "Announcement", "Hand signal to another driver",
        "Forward gear (when standing)", "Reverse gear (when standing)", "Mirror: below the front", "Mirror: inside the bus",
        "Mirror: left side", "Mirror: right side", "Left indicator", "Right indicator", "Hazard lights", "Headlights",
        "Another view", "Another view (the other way round)", "Look up", "Look down", "Look left", "Look right", "The game's menu"};
    // By code: the DualShock 2's buttons and its sticks' ways. (From 0x18 on: a wheel's, and the menus' own.)
    static constexpr Control kCodes[24] = {
        kCtlCircle, kCtlCross, kCtlTriangle, kCtlSquare, kCtlUp, kCtlDown, kCtlLeft, kCtlRight, kCtlL1, kCtlR1, kCtlL2, kCtlR2, kCtlL3, kCtlR3, kCtlStart, kCtlSelect,
        kCtlLeftUp, kCtlLeftDown, kCtlLeftLeft, kCtlLeftRight, kCtlRightUp, kCtlRightDown, kCtlRightLeft, kCtlRightRight};
    ControlJobs jobs{};
    jobs[kCtlCircle].menu = kActions[0], jobs[kCtlCross].menu = kActions[1];  // (the table has them by the menus' own codes)
    const auto word = [ram](uint32_t at) {
        uint32_t v = 0;
        if (at < (32u << 20) - 4) std::memcpy(&v, ram + at, 4);
        return v;
    };
    const uint32_t chosen = word(word(kTbg2OptionsPointer) & 0x1FFFFFFu) >> 12 & 31u;
    const uint32_t table = kTbg2KeyTable + 128u * (chosen < 6 ? chosen : 0u) + 4;
    for (unsigned a = 0; a < 31; ++a) {
        const uint32_t key = word(table + 4 * a);
        if (!kActions[a] || (key & 0xFF) >= 24 || (key >> 16 & 1u)) continue;  // (0x2a: none)
        ControlJob& job = jobs[kCodes[key & 0xFF]];
        const char*& to = a < 6 ? job.menu : job.drive;
        if (!to) to = kActions[a];
    }
    return jobs;
}

// The word on a button drawn on the screen for that work, or none where there is no room for what it does.
inline const char* touch_caption(const char* drive) {
    const std::string_view work = drive ? drive : "";
    for (const char* same : {"Doors", "Horn"})
        if (work == same) return same;
    if (work == "Left indicator" || work == "Right indicator") return "Indicator";
    return nullptr;
}

// tbg1's, in the controller layout chosen in its options (tbg1_pad_layout): its standard one, and the two with the pedals
// on cross and square, or on the right stick, and the face buttons' work on the shoulders (docs/wheels.md).
inline ControlJobs tbg1_control_jobs(unsigned layout) {
    ControlJobs jobs{};
    jobs[kCtlLeftLeft].drive = jobs[kCtlLeftRight].drive = "Steering";
    const Control gas = layout == 0 ? kCtlR2 : layout == 1 ? kCtlCross : kCtlRightDown, brake = layout == 0 ? kCtlL2 : layout == 1 ? kCtlSquare : kCtlRightUp;
    jobs[gas].drive = "Accelerator", jobs[brake].drive = "Brake";
    if (layout == 0) jobs[kCtlR1].drive = "Accelerator", jobs[kCtlL1].drive = "Brake";
    jobs[layout == 0 ? kCtlCross : kCtlL2].drive = "Doors";
    // (Seen in the bus, each pressed by itself. Up's work couldn't be seen: nothing is said of it.)
    jobs[layout == 0 ? kCtlSquare : kCtlL1].drive = "Left indicator", jobs[layout == 0 ? kCtlCircle : kCtlR1].drive = "Right indicator";
    jobs[layout == 0 ? kCtlTriangle : kCtlR2].drive = "Another view";
    jobs[kCtlDown].drive = "Hazard lights", jobs[kCtlStart].drive = "The game's menu";
    return jobs;
}

}  // namespace tokyobus
