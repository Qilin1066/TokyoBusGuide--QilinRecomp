// The F1 menu's Wheel page (Dear ImGui; library tokyobus_wheel): the device picker with "Find it", the steering's
// rotation and range with a live meter, the pedals (split or combined, calibration, dead zones) with meters, button
// bindings from any device (a shifter, a handbrake), force feedback (strength, centring, damper, the game's own
// effects), the MOZA physical angle, and how a wheel plays each game. docs/wheels.md.
//
// Part A's menu.cpp adds the tab (one hook):
//     if (ImGui::BeginTabItem("Wheel")) { if (wheel_page(s_.wheel, *hooks_.wheel, tbg2)) changed = true; ImGui::EndTabItem(); }
// with a WheelInput* reachable from the menu (the machine's), and the settings saved as for the other pages.
#pragma once

#include "pad_wheel_sdl.hpp"
#include "settings_wheel.hpp"

namespace tokyobus {

// Draws the page; true when it changed `s` (it has already given them to `input`: input.configure(s)).
bool wheel_page(WheelSettings& s, WheelInput& input, bool tbg2);
// The menu closed: a "Find it" or "Bind" still waiting is cancelled, so what is turned or pressed while driving isn't
// taken as the binding when the page is next shown.
void wheel_page_closed(WheelInput& input);

}  // namespace tokyobus
