// The F1 menu's Wheel page (menu_wheel.hpp).
#include <cfloat>  // before imgui.h (menu.cpp says why)

#include "menu_wheel.hpp"

#include "menu_widgets.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <iterator>
#include <string>

namespace tokyobus {
namespace ImGui = qilin::widgets;  // (each text shown is said in the menu's language)

namespace {

// A bar from -1..1 (centred) or 0..1.
void meter(const char* label, float value, bool centred) {
    char text[64];
    std::snprintf(text, sizeof text, centred ? "%+.0f%%" : "%.0f%%", static_cast<double>(value * 100.0f));
    if (centred) {
        ImGui::ProgressBar(std::clamp((value + 1.0f) * 0.5f, 0.0f, 1.0f), ImVec2(ImGui::GetFontSize() * 16.0f, 0), text);
    } else {
        ImGui::ProgressBar(std::clamp(value, 0.0f, 1.0f), ImVec2(ImGui::GetFontSize() * 16.0f, 0), text);
    }
    ImGui::SameLine();
    ImGui::TextUnformatted(label);
}

bool percent(const char* label, unsigned& v, int most = 100) {
    int x = static_cast<int>(v);
    if (!ImGui::SliderInt(label, &x, 0, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) return false;
    v = static_cast<unsigned>(x);
    return true;
}

// A binding as the page shows it, with the device's name. The file keeps only the device's GUID, so after a restart
// a binding read "Button 4" with no word of which device: the name is the connected device's, or said missing.
std::string described(const WheelBinding& b, const WheelInput& input) {
    if (b.empty() || !b.name.empty()) return b.describe();
    WheelBinding named = b;
    for (const auto& d : input.devices())
        if (d->guid == b.device) {
            named.name = d->name;
            break;
        }
    if (named.name.empty()) named.name = "a device not connected";
    return named.describe();
}

// The listening state between frames: which control is waiting for "Find it".
struct Waiting {
    int what = -1;  // -1 none, 0 steering, 1 accelerator, 2 brake, 10+i button i
} waiting;

}  // namespace

void wheel_page_closed(WheelInput& input) {
    if (waiting.what < 0) return;
    input.stop_listening();
    waiting.what = -1;
}

bool wheel_page(WheelSettings& s, WheelInput& input, bool tbg2) {
    bool changed = false;
    ImGui::PushID("wheel");
    changed |= ImGui::Checkbox("Use a steering wheel", &s.enabled);
    ImGui::SameLine();
    ImGui::TextDisabled("(any wheel: direct drive, belt or gear driven; pedals and shifters on any USB plug)");
    ImGui::BeginDisabled(!s.enabled);

    // ---- The wheel ----
    ImGui::SeparatorText("Wheel");
    const WheelBinding steer = input.steering_binding();
    {
        const std::string current = s.steering.empty()
                                        ? (steer.empty() ? std::string("Automatic: no wheel connected")
                                                         : "Automatic: " + described(steer, input))
                                        : described(s.steering, input);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 22.0f);
        if (ImGui::BeginCombo("Wheel device", current.c_str())) {
            if (ImGui::Selectable("Automatic (the first wheel)", s.steering.empty())) {
                s.steering = {};
                changed = true;
            }
            for (const auto& d : input.devices()) {
                const std::string label = d->name + (d->wheel ? " " + qilin::text::say("(wheel)") : std::string());
                if (::ImGui::Selectable(label.c_str(), s.steering.device == d->guid)) {
                    s.steering = WheelBinding{WheelBinding::Kind::axis, d->guid, d->name, 0, 0};
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (waiting.what == 0) {
            ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Turn the wheel...");
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) { input.stop_listening(); waiting.what = -1; }
        } else if (ImGui::Button("Find it")) {
            input.listen(WheelInput::Listen::steering);
            waiting.what = 0;
        }
    }
    ImGui::TextDisabled("%s", input.force_status().c_str());
    {
        int source = s.angle_source == "moza" ? 1 : 0;
#if !defined(QILIN_IOS) && !defined(__ANDROID__) && !defined(QILIN_MENU_HANDHELD)  // (MOZA's DLL is for Windows)
        if (ImGui::RadioButton("Its steering axis", &source, 0)) { s.angle_source = "axis"; changed = true; }
        ImGui::SameLine();
        if (ImGui::RadioButton("MOZA physical angle (Windows, MOZA_SDK.dll)", &source, 1)) { s.angle_source = "moza"; changed = true; }
#endif
        if (source == 1) {
            ImGui::TextDisabled("%s", input.moza_status().c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Retry MOZA")) input.retry_moza();
        }
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::SliderFloat("Wheel rotation (lock to lock, as the wheel is set)", &s.rotation, 90.0f, 3600.0f,
                           "%.0f degrees", ImGuiSliderFlags_AlwaysClamp)) {
        // (The range can't be more than the wheel turns: the slider below stops there, and the file's value follows.)
        if (s.angle_source != "moza") s.steering_range = std::min(s.steering_range, std::max(s.rotation, 30.0f));
        changed = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    changed |= ImGui::SliderFloat("Steering range (the wheel's turn for the bus's full lock)", &s.steering_range, 30.0f,
                                  std::max(s.rotation, 30.0f), "%.0f degrees", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    changed |= ImGui::SliderFloat("Centre dead zone", &s.steering_deadzone, 0.0f, 45.0f, "%.1f degrees",
                                  ImGuiSliderFlags_AlwaysClamp);
    changed |= ImGui::Checkbox("Turn the other way", &s.steering_invert);
    ImGui::SameLine();
    if (ImGui::Button("This is the centre")) {
        // The axis reading now is the centre (with the angle source an axis).
        const float v = input.read(steer);
        s.steering_centre = std::clamp(v, -0.5f, 0.5f);
        changed = true;
    }
    ImGui::Text("Wheel at %+.0f degrees", static_cast<double>(input.angle()));
    meter("Steering", input.last().steering, true);

    // ---- Pedals ----
    ImGui::SeparatorText("Pedals");
    changed |= ImGui::Checkbox("Both pedals on one axis (combined)", &s.combined_pedals);
    auto pedal = [&](const char* name, PedalSettings& p, int which, float value) {
        ImGui::PushID(name);
        const std::string axis = p.axis.empty() ? (s.combined_pedals ? "(none)" : "(the wheel's own, if it has it)") : described(p.axis, input);
        ImGui::TextUnformatted((qilin::text::say(name) + ": " + qilin::text::say(axis)).c_str());
        ImGui::SameLine();
        if (waiting.what == which) {
            const auto [rest, far] = input.pedal_range();
            if (input.pedal_candidate().empty()) ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Press it all the way and let go...");
            else ImGui::Text("%s: %.2f to %.2f", input.pedal_candidate().describe().c_str(), static_cast<double>(rest),
                             static_cast<double>(far));
            ImGui::SameLine();
            if (ImGui::Button("Done") && !input.pedal_candidate().empty()) {
                p.axis = input.pedal_candidate();
                p.rest = rest;
                p.full = far;
                if (p.rest == p.full) p.full = p.rest >= 0 ? -1.0f : 1.0f;
                changed = true;
                input.stop_listening();
                waiting.what = -1;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) { input.stop_listening(); waiting.what = -1; }
        } else {
            if (ImGui::Button("Find and calibrate")) {
                input.listen(WheelInput::Listen::pedal);
                waiting.what = which;
            }
            ImGui::SameLine();
            if (ImGui::Button("Clear")) { p = PedalSettings{}; changed = true; }
        }
        // (At most 45% each: the travel is never cut by more, so a higher setting did nothing more.)
        changed |= percent("Dead zone, released", p.deadzone_low, 45);
        changed |= percent("Dead zone, floored", p.deadzone_high, 45);
        changed |= percent("Gentler at the start", p.gentle, 100);
        if (s.combined_pedals) {
            // One axis for both: the brake's side has dead zones of its own (the file's brake_deadzone_*), which the page
            // didn't show.
            changed |= percent("Brake's side: dead zone, released", s.brake.deadzone_low, 45);
            changed |= percent("Brake's side: dead zone, floored", s.brake.deadzone_high, 45);
            changed |= percent("Brake's side: gentler at the start", s.brake.gentle, 100);
        }
        meter(name, value, false);
        ImGui::PopID();
    };
    pedal(s.combined_pedals ? "Pedals (accelerator's end)" : "Accelerator", s.accelerator, 1, input.last().accelerator);
    if (!s.combined_pedals) pedal("Brake", s.brake, 2, input.last().brake);
    else meter("Brake", input.last().brake, false);

    // ---- Buttons ----
    ImGui::SeparatorText("Buttons (from any device: a shifter's gates, a handbrake, a button box)");
    changed |= ImGui::Checkbox("The wheel's own buttons and D-pad as a PlayStation wheel's", &s.default_buttons);
    if (ImGui::BeginTable("wheelbuttons", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        // (Shares of its width by name: worked out from the rows, they are 0/0 in the first frame.)
        for (const float share : {1.2f, 1.2f, 0.6f}) ::ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, share);
        for (unsigned i = 0; i < kWheelButtonCount; ++i) {
            // Only tbg2's own wheel support reads the Driving Force's extra two (as the controller, nothing does).
            if (i >= 16 && (!tbg2 || s.tbg2_mode == "pad")) continue;
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(wheel_button_label(i));
            ImGui::TableNextColumn();
            const bool down = input.read(s.buttons[i]) >= 0.5f;
            ImGui::TextColored(down ? ImVec4(0.4f, 1, 0.4f, 1) : ImGui::GetStyleColorVec4(ImGuiCol_Text), "%s",
                               described(s.buttons[i], input).c_str());
            ImGui::TableNextColumn();
            if (waiting.what == 10 + static_cast<int>(i)) {
                ImGui::TextColored(ImVec4(1, 0.8f, 0.3f, 1), "Press it...");
                if (auto h = input.heard()) {
                    s.buttons[i] = *h;
                    changed = true;
                    waiting.what = -1;
                }
            } else {
                if (ImGui::SmallButton("Bind")) {
                    input.listen(WheelInput::Listen::button);
                    waiting.what = 10 + static_cast<int>(i);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear")) { s.buttons[i] = {}; changed = true; }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (waiting.what == 0)
        if (auto h = input.heard()) {
            s.steering = *h;
            changed = true;
            waiting.what = -1;
        }

    // ---- Force feedback ----
    ImGui::SeparatorText("Force feedback");
    changed |= ImGui::Checkbox("Force feedback", &s.force_feedback);
    ImGui::BeginDisabled(!s.force_feedback);
    changed |= percent("Strength", s.force_strength);
    changed |= percent("Centring spring", s.centring);
    changed |= percent("Damper (weight)", s.damper);
    if (tbg2) changed |= ImGui::Checkbox("The game's own effects (its spring and bumps)", &s.game_forces);
    changed |= ImGui::Checkbox("The motor turns the other way", &s.force_invert);
    ImGui::EndDisabled();

    // ---- The game ----
    ImGui::SeparatorText("How the game reads it");
    if (tbg2) {
        int mode = s.tbg2_mode == "pad" ? 1 : 0;
        if (ImGui::RadioButton("As a Logitech Driving Force (the game's own wheel support)", &mode, 0)) { s.tbg2_mode = "lgdev"; changed = true; }
        if (ImGui::RadioButton("As the controller (left stick and buttons)", &mode, 1)) { s.tbg2_mode = "pad"; changed = true; }
    } else {
        ImGui::TextWrapped("Tokyo Bus Guide has no wheel support of its own: the wheel steers with the controller's "
                           "left stick and the pedals press two pressure-sensitive buttons (R2 and L2, its accelerator and brake).");
    }
    if (!tbg2 || s.tbg2_mode == "pad") {
        // The 16 buttons tokyobus.ini accepts for pad_accelerator/pad_brake (one set there to a D-pad direction or
        // Start showed here as R2, the list's last, and a look at the menu could change it).
        static const char* kButtons[] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2", "L3", "R3",
                                         "Start", "Select", "Up", "Down", "Left", "Right"};
        constexpr int kCount = static_cast<int>(std::size(kButtons));
        int acc = std::min<int>(s.pad.accelerator, kCount - 1), brk = std::min<int>(s.pad.brake, kCount - 1);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        if (ImGui::Combo("Accelerator presses", &acc, kButtons, kCount)) { s.pad.accelerator = static_cast<Control>(acc); changed = true; }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        if (ImGui::Combo("Brake presses", &brk, kButtons, kCount)) { s.pad.brake = static_cast<Control>(brk); changed = true; }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        changed |= ImGui::SliderFloat("Stick for the wheel's turn", &s.pad.steering_gain, 0.25f, 4.0f, "%.2fx",
                                      ImGuiSliderFlags_AlwaysClamp);
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    if (changed) input.configure(s);
    return changed;
}

}  // namespace tokyobus
