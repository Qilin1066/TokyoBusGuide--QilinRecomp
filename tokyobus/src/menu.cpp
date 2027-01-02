// The settings menu (menu.hpp), the sister projects' with this game's pages. Runtime code: no std::format.
// <cfloat> first: imgui.h uses FLT_MAX, and Darwin's <math.h>, reached first through the headers below, includes
// <float.h> for its infinity and NaN alone, after which a later include of it gives nothing more.
#include <cfloat>

#include "menu.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <cmath>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iterator>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <system_error>
#include <ctime>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "menu_language.hpp"
#include "menu_wheel.hpp"
#include "menu_widgets.hpp"
#include "pad_words.hpp"
#include "pause.hpp"
#include "qilin/host/analog.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/host/capture.hpp"
#include "qilin/host/file_writer.hpp"
#include "qilin/host/game_mode.hpp"
#include "qilin/host/audio.hpp"
#include "qilin/host/image.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/report.hpp"
#include "save_history.hpp"

#ifndef TOKYOBUS_VERSION
#define TOKYOBUS_VERSION "?"
#endif

namespace tokyobus {
namespace host = qilin::host;
namespace ImGui = qilin::widgets;  // (each text shown is said in the menu's language)

namespace {

constexpr uint64_t kHintMs = 8000;     // how long the hint shows at the start
constexpr uint64_t kCaptureMs = 6000;  // how long a control waits to be pressed
#if defined(__ANDROID__)
constexpr const char* kHint = "Touch the screen for the controls. Back (controller: Back + Start): settings";
constexpr const char* kKeys = "Back (controller: Back + Start): this menu.";
#elif defined(QILIN_IOS)
constexpr const char* kHint = "Touch the screen for the controls; the cog at the top opens the settings (controller: Back + Start)";
constexpr const char* kKeys = "Controller: Back + Start (keyboard: F1 or Esc): this menu.";
#else
constexpr const char* kHint = "F1 or Esc (controller: Back + Start): settings";
constexpr const char* kKeys = "F1 or Esc (controller: Back + Start): this menu. F3: frame times. F9: a capture. F11 or Alt+Enter: full screen. F12: a screenshot.";
#endif
#if defined(QILIN_MENU_HANDHELD)
constexpr const char* kCloseLabel = "Close";
#else
constexpr const char* kCloseLabel = "Close (Esc)";
#endif
constexpr uint64_t kBannerMs = 6000;   // how long the capture's banner shows
constexpr unsigned kCaptureFrames = 4; // F9: this many pictures in a row
// The menu waits this long for the game's frames to stop (pause.hpp) before it opens over a game that hasn't (one
// loading, say, with no flips to hold it at).
constexpr uint64_t kPauseWaitMs = 1000;

// ImGui's Vulkan backend loads its functions through volk's loader.
VkInstance g_instance = VK_NULL_HANDLE;
PFN_vkVoidFunction load(const char* name, void*) { return vkGetInstanceProcAddr(g_instance, name); }
void check(VkResult r) {
    if (r < 0) qilin::rt::log("settings menu: Vulkan error %d", int(r));
}

uint32_t lowest_bit(uint32_t v) { return v & (~v + 1); }

// Where the menu draws: the window less what the system covers (an iPad's rounded corners, the home indicator's strip:
// SDL's safe area; the whole window on a desktop), in ImGui's coordinates (the window's).
void usable_area(SDL_Window* window, ImVec2& pos, ImVec2& size) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    pos = vp->WorkPos, size = vp->WorkSize;
    SDL_Rect safe{};
    if (!window || !SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) return;
    const float x0 = std::max(pos.x, vp->Pos.x + float(safe.x)), y0 = std::max(pos.y, vp->Pos.y + float(safe.y));
    const float x1 = std::min(pos.x + size.x, vp->Pos.x + float(safe.x + safe.w));
    const float y1 = std::min(pos.y + size.y, vp->Pos.y + float(safe.y + safe.h));
    if (x1 > x0 && y1 > y0) pos = ImVec2(x0, y0), size = ImVec2(x1 - x0, y1 - y0);
}

// The window's shape, width over height (0 when it has none yet): aspect_ratio = auto's.
float window_aspect(SDL_Window* window) {
    int w = 0, h = 0;
    if (!window || !SDL_GetWindowSizeInPixels(window, &w, &h) || w <= 0 || h <= 0) return 0.0f;
    return float(w) / float(h);
}

float menu_scale(SDL_Window* window) {
    float dpi = SDL_GetWindowDisplayScale(window);
    // ImGui's framebuffer scale already accounts for physical pixels per window coordinate.
    const float density = SDL_GetWindowPixelDensity(window);
    if (std::isfinite(density) && density > 0.0f) dpi /= density;
    if (!std::isfinite(dpi) || dpi <= 0.0f) return 1.0f;
#if defined(QILIN_IOS)
    dpi = std::max(1.0f, dpi);
#endif
    return dpi;
}

// `size`: the settings' menu_size, percent. `fingers`: room for them.
void scale_style(float dpi, unsigned size, bool fingers = false) {
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    if (fingers) {
        style.FramePadding = ImVec2(9, 10);
        style.ItemSpacing = ImVec2(9, 8);
        style.TouchExtraPadding = ImVec2(4, 4);
        style.GrabMinSize = 26;
        style.ScrollbarSize = 18;
    }
    style.FontScaleMain = 1.25f * float(size) / 100.0f;
    style.ScaleAllSizes(style.FontScaleMain * dpi);
    style.FontScaleDpi = dpi;
    ImGui::GetStyle() = style;
}

void follow_scale(SDL_Window* window, float& dpi, unsigned& sized, unsigned size, bool& fingers_sized, bool fingers) {
    // (Not while a slider is held: the menu's own size, dragged, would move from under the mouse.)
    if (ImGui::IsAnyItemActive()) return;
    const float current = menu_scale(window);
    size = std::clamp(size, Settings::kMenuSizeLeast, Settings::kMenuSizeMost);
    if (current == dpi && size == sized && fingers == fingers_sized) return;
    scale_style(current, size, fingers);
    dpi = current, sized = size, fingers_sized = fingers;
}

// A question over the menu, its words no wider than what is free (after it, end_question).
bool begin_question(SDL_Window* window, const char* name) {
    ImVec2 at, size;
    usable_area(window, at, size);
    return ImGui::begin_question(name, at, size);
}

// Esc, or a controller's B: everything stays as it is.
bool question_left() {
    return ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
}

// A button that asks first: true once "do it" is chosen. `question`: what would be lost.
bool asked(SDL_Window* window, const char* button, const char* question, const char* keep, const char* go) {
    bool yes = false;
    ImGui::PushID(button);
    if (ImGui::Button(button)) ImGui::OpenPopup("Sure?");
    if (begin_question(window, "Sure?")) {
        ImGui::TextUnformatted(question);
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button(keep) || question_left()) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button(go)) {
            yes = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::end_question();
    }
    ImGui::PopID();
    return yes;
}

}  // namespace

Menu::Menu(host::Display& display, Settings& settings, std::filesystem::path folder, std::mutex& queue, std::string title, Hooks hooks)
    : display_(display), s_(settings), folder_(std::move(folder)), queue_(queue), title_(std::move(title)), hooks_(std::move(hooks)) {
    restore_pending_ = save_restore_pending(folder_);
    auto* window = static_cast<SDL_Window*>(display.sdl_window());
    if (!window) return;
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;  // the settings file is the only file
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    dpi_ = menu_scale(window);
    qilin::text::choose_language(s_.menu_language);
    sized_ = std::clamp(s_.menu_size, Settings::kMenuSizeLeast, Settings::kMenuSizeMost);
    scale_style(dpi_, sized_);

    sdl_backend_ = ImGui_ImplSDL3_InitForVulkan(window);
    // Every controller works the menu, not only the first one SDL lists (which can be a virtual pad, or a wheel's base).
    if (sdl_backend_) ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll);
    host::Gpu& gpu = display.gpu();
    g_instance = gpu.instance;
    if (!sdl_backend_ || !ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, load)) {
        qilin::rt::log("the settings menu can't start (its SDL or Vulkan side)");
        return;
    }
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_3;
    ii.Instance = gpu.instance;
    ii.PhysicalDevice = gpu.physical;
    ii.Device = gpu.device;
    ii.QueueFamily = gpu.family;
    ii.Queue = gpu.queue;
    ii.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_SAMPLED_IMAGE_POOL_SIZE;
    ii.MinImageCount = std::max(2u, display.swap_image_count());
    ii.ImageCount = ii.MinImageCount;
    ii.PipelineCache = display.pipeline_cache();  // (kept between runs with the game's)
    ii.UseDynamicRendering = true;
    VkFormat format = display.swap_format();
    if (format != VK_FORMAT_UNDEFINED) {
        auto& rendering = ii.PipelineInfoMain.PipelineRenderingCreateInfo;
        rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
        rendering.colorAttachmentCount = 1;
        rendering.pColorAttachmentFormats = &format;
    }
    ii.CheckVkResultFn = check;
    vulkan_backend_ = ImGui_ImplVulkan_Init(&ii);
    if (!vulkan_backend_) {
        qilin::rt::log("the settings menu can't start (its Vulkan side)");
        return;
    }
    // Drawn inside the window's presentation, while the display holds the queue's lock (Display::set_queue_lock): the
    // backend's own submissions (its font texture's uploads) are made under it too.
    display.set_overlay([this, format](VkCommandBuffer cb) mutable {
        if (!drawn_) return;
        const VkFormat current = display_.swap_format();
        if (current == VK_FORMAT_UNDEFINED) return;
        if (current != format) {
            // The old swapchain's draws have finished. Match the new attachment before recording.
            ImGui_ImplVulkan_PipelineInfo pipeline{};
            auto& rendering = pipeline.PipelineRenderingCreateInfo;
            rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
            rendering.colorAttachmentCount = 1;
            rendering.pColorAttachmentFormats = &current;
            ImGui_ImplVulkan_CreateMainPipeline(&pipeline);
            format = current;
        }
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cb);
    });
    display.set_event_hook([this](const void* e) { return handle(e); });
    ok_ = true;
#if defined(__ANDROID__)
    // The phone's Back opens and closes the menu, as Esc does (it left the game, its progress with it).
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
#endif
    // At the game's first start only: someone who has settings has seen it.
    hint_ = s_.first_start;
    hint_until_ = SDL_GetTicks() + kHintMs;
    qilin::rt::log("%s", kHint);
}

Menu::~Menu() {
    // The game ended with the menu open (the window closed, Alt+F4, the system's quit): its changes are saved as
    // closing it would have (the Quit button's were already). They were lost before.
    if (open_ && !quit_) {
        save();
        (void)qilin::host::wait_for_file_writes();  // (and a failure said in the log, as before)
        take_written_files();
    }
    display_.set_overlay(nullptr);
    display_.set_event_hook(nullptr);
    if (vulkan_backend_) {
        const std::lock_guard q(queue_);
        vkDeviceWaitIdle(display_.gpu().device);
        ImGui_ImplVulkan_Shutdown();
    }
    if (sdl_backend_) ImGui_ImplSDL3_Shutdown();
    if (ImGui::GetCurrentContext()) ImGui::DestroyContext();
    if (open_ || opening_) request_pause(false);
}

void Menu::notify(const std::string& text, uint64_t ms) {
    if (!ok_) return;
    banner_ = text;
    banner_until_ = SDL_GetTicks() + ms;
}

void Menu::render_changed() {
    if (hooks_.render_changed)
        hooks_.render_changed(render_settings_of(s_, window_aspect(static_cast<SDL_Window*>(display_.sdl_window()))));
}

uint32_t Menu::game_pad_buttons(uint32_t buttons) {
    using qilin::MenuShortcut;
    constexpr uint32_t back = qilin::host::kPadBack, start = qilin::host::kPadStart;
    const uint64_t now = SDL_GetTicks();
    // Each player's controller by its own Back and Start (the shortcut is one controller's chord); a controller
    // without a place yet passes its own through as before.
    uint32_t placed = 0, shown_bits = 0;
    for (unsigned player = 0; player < 4; ++player) {
        const qilin::host::Display::PadState p = display_.pad_state(player);
        if (!p.connected) continue;
        placed |= p.buttons & (back | start);
        const unsigned physical = ((p.buttons & back) ? MenuShortcut::kBack : 0u) | ((p.buttons & start) ? MenuShortcut::kStart : 0u);
        const unsigned shown = menu_shortcut_.game_buttons(p.controller_instance, physical, now);
        shown_bits |= ((shown & MenuShortcut::kBack) ? back : 0u) | ((shown & MenuShortcut::kStart) ? start : 0u);
    }
    return (buttons & ~placed) | shown_bits;
}

bool Menu::trying_rumble() const { return open_ && SDL_GetTicks() < rumble_until_; }

bool Menu::take_controls_changed() {
    const bool was = controls_changed_;
    controls_changed_ = false;
    return was;
}

// Written on the file writer's thread: this one draws and presents, and the write's sync to the disk (F3, closing
// the menu) stopped the picture. A newer one asked before it begins is written in its place; a failure is said at the
// next tick, as before. The way out waits for it (main.cpp).
void Menu::save() {
    if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();  // (there the setting is the desktop's)
    const std::filesystem::path file = settings_file(folder_);
    qilin::host::file_writer().post([folder = folder_, settings = s_, failed = settings_failed_] {
        if (!save_settings(folder, settings)) failed->store(true);
    }, "settings " + qilin::utf8_path(file));
}

void Menu::take_written_files() {
    if (settings_failed_->exchange(false)) {
        qilin::rt::log("the settings can't be saved to %s", qilin::utf8_path(settings_file(folder_)).c_str());
        notify("Settings changes couldn't be saved.");
    }
    std::optional<std::string> banner;
    {
        const std::lock_guard hold(written_->m);
        banner.swap(written_->capture_banner);
        if (written_->saves_asked == saves_asked_) {
            if (written_->restore_pending) restore_pending_ = *std::exchange(written_->restore_pending, std::nullopt);
            if (written_->save_history) save_history_ = *std::exchange(written_->save_history, std::nullopt);
        }
    }
    if (banner) {
        banner_ = *banner;
        banner_until_ = SDL_GetTicks() + kBannerMs;
        qilin::rt::log("%s", banner_.c_str());
    }
}

void Menu::ask_saves(bool history) {
    qilin::host::file_writer().post([folder = folder_, history, question = ++saves_asked_, mailbox = written_] {
        const bool pending = save_restore_pending(folder);
        std::optional<std::vector<SaveBackup>> found;
        if (history) found = save_backups(folder);
        const std::lock_guard hold(mailbox->m);
        mailbox->saves_asked = question, mailbox->restore_pending = pending;
        if (history) mailbox->save_history = std::move(found);
    });
}

void Menu::switch_mute() {
    if (!ok_) return;
    s_.muted = !s_.muted;
    save();
    notify(s_.muted ? "The sound is off." : "The sound is on.", 2000);
}

// Whatever the player or the system does keeps the menu lively for a while (its windows settle over a few frames);
// a stick's or a trigger's trembling about its middle doesn't.
void Menu::note_activity(const SDL_Event& e) {
    constexpr uint64_t kLivelyMs = 500;
    if (e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_JOYSTICK_AXIS_MOTION) {
        if (e.type != SDL_EVENT_GAMEPAD_AXIS_MOTION) return;
        const std::pair<uint32_t, uint8_t> axis{e.gaxis.which, e.gaxis.axis};
        if (std::abs(int(e.gaxis.value)) > 6000) axes_held_.insert(axis);
        else if (!axes_held_.erase(axis)) return;
    } else if (e.type == SDL_EVENT_GAMEPAD_REMOVED) {
        std::erase_if(axes_held_, [&](const auto& axis) { return axis.first == e.gdevice.which; });
    } else if (e.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE || e.type == SDL_EVENT_JOYSTICK_UPDATE_COMPLETE || e.type == SDL_EVENT_GAMEPAD_UPDATE_COMPLETE) {
        return;
    }
    active_until_ = SDL_GetTicks() + kLivelyMs;
}

bool Menu::resting() const {
    constexpr uint64_t kAgainMs = 250;
    const uint64_t now = SDL_GetTicks();
    if (!open_ || !drawn_ || live_ || pads_tested_ || close_asked_ || quit_ || capture_ >= 0 || wait_release_ || now < rumble_until_ || now < active_until_ || now < touch_try_until_) return false;
    if (!axes_held_.empty() || display_.buttons_for_binding() != 0) return false;  // (held, it moves on by itself)
    return now - drawn_at_ < kAgainMs;
}

bool Menu::handle(const void* event) {
    const SDL_Event& e = *static_cast<const SDL_Event*>(event);
    if (!ok_) return false;
    note_activity(e);
    if (e.type == SDL_EVENT_LOCALE_CHANGED && s_.menu_language == 0) qilin::text::choose_language(0);
    switch (e.type) {
        case SDL_EVENT_FINGER_DOWN:
        case SDL_EVENT_FINGER_MOTION:
        case SDL_EVENT_FINGER_UP:
        case SDL_EVENT_FINGER_CANCELED: return finger(e);
        // (SDL gives a finger as the mouse too: it would press everything twice.)
        case SDL_EVENT_MOUSE_MOTION:
            if (e.motion.which == SDL_TOUCH_MOUSEID) return true;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.which == SDL_TOUCH_MOUSEID) return true;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: touch_last_ = false; break;
        default: break;
    }
    const bool lost_focus = e.type == SDL_EVENT_WINDOW_FOCUS_LOST || e.type == SDL_EVENT_WILL_ENTER_BACKGROUND ||
                            e.type == SDL_EVENT_DID_ENTER_BACKGROUND;
    if (lost_focus) {
        menu_shortcut_.clear();
        preview_input_.clear();
        touch_.release();
        menu_touch_.cancel();
    }
    const bool sync_backend = e.type == SDL_EVENT_MOUSE_BUTTON_UP || e.type == SDL_EVENT_WINDOW_MOUSE_ENTER ||
                              e.type == SDL_EVENT_WINDOW_MOUSE_LEAVE || e.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
                              e.type == SDL_EVENT_WINDOW_FOCUS_LOST;
    if (sync_backend) ImGui_ImplSDL3_ProcessEvent(&e);
    if (e.type == SDL_EVENT_WILL_ENTER_BACKGROUND || e.type == SDL_EVENT_DID_ENTER_BACKGROUND)
        ImGui::GetIO().AddFocusEvent(false);
    if (e.type == SDL_EVENT_GAMEPAD_REMOVED || e.type == SDL_EVENT_GAMEPAD_REMAPPED)
        menu_shortcut_.remove(e.gdevice.which);

    bool pad_shortcut = false;
    if ((e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP) &&
        (e.gbutton.button == SDL_GAMEPAD_BUTTON_BACK || e.gbutton.button == SDL_GAMEPAD_BUTTON_START)) {
        pad_shortcut = menu_shortcut_.button(e.gbutton.which, e.gbutton.button == SDL_GAMEPAD_BUTTON_START,
                                             e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, open_,
                                             display_.focused() && !peek_ && !preview_input_.waiting() && capture_ < 0 && !wait_release_ && !pads_tested_,
                                             SDL_GetTicks());
    }
    if (capture_ >= 0 && lost_focus) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
    }
    // Not while another window has the keyboard: controllers send their events whichever window has it, so Back and
    // Start pressed in another program would open this menu and pause the game.
    if (!display_.focused() && (e.type == SDL_EVENT_KEY_DOWN || e.type == SDL_EVENT_KEY_UP ||
        e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_UP ||
        e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_MOUSE_WHEEL ||
        e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP ||
        e.type == SDL_EVENT_GAMEPAD_AXIS_MOTION || e.type == SDL_EVENT_TEXT_INPUT)) return false;
    const auto preview_event = preview_input_.update(e, peek_);
    if (preview_event.reveal) {
        peek_ = false;
        auto& io = ImGui::GetIO();
        io.ClearEventsQueue();
        io.ClearInputKeys();
        io.ClearInputMouse();
    }
    if (preview_event.consume) return true;
    // Setting a control: the key pressed (pad buttons and clicks are read in tick).
    if (capture_ >= 0 && e.type == SDL_EVENT_KEY_DOWN) {
        if (!capture_ready()) return true;
        if (!e.key.repeat) {
            const char* name = SDL_GetScancodeName(e.key.scancode);
            if (e.key.scancode == SDL_SCANCODE_ESCAPE || e.key.key == SDLK_AC_BACK) {
                end_capture(0);
                note_.clear();
            } else if (name && *name && !key_reserved(name)) {
                bind({Binding::kKey, 0, name});
            } else if (name && *name) {
                // (Said, rather than nothing happening: the wait goes on for another key.)
                note_ = std::string(name) + " is kept for the program (F1 and Esc: this menu, F3: frame times, F9: a capture, "
                                            "F11: full screen): press another key.";
            }
        }
        return true;
    }
    const bool shown = open_ || opening_;
    switch (e.type) {
        case SDL_EVENT_KEY_DOWN:
            // Give an active editor or popup the first chance to handle Escape (Android's Back is one
            // here, which ImGui doesn't know as such).
            if ((e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK) && open_ &&
                (ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup))) {
                if (e.key.key != SDLK_AC_BACK) break;
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
                ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
                return true;
            }
            if (!e.key.repeat && (e.key.key == SDLK_F1 || e.key.key == SDLK_ESCAPE || e.key.key == SDLK_AC_BACK)) {
                toggle();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F9) {  // a capture of the next frames, for a report
                request_capture();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F3) {  // the frame-time readout, kept in the settings
                s_.performance_overlay = !s_.performance_overlay;
                save();
                return true;
            }
            if (!e.key.repeat && e.key.key == SDLK_F12 && !key_bound("F12")) {
                screenshot();
                return true;
            }
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
            if (capture_ >= 0 || wait_release_) break;
            // Back and Start together (alone they're SELECT and START); with the menu open, Start alone closes it too.
            if (pad_shortcut) {
                toggle();
                return true;
            }
            break;
        }
        default: break;
    }
    // (A key held since before the menu or a question came up only repeats: ImGui would take that for a new press, and
    // answer. It makes its own repeats of the keys it has seen pressed.)
    const bool repeated = e.type == SDL_EVENT_KEY_DOWN && e.key.repeat;
    if (!repeated && !sync_backend && (open_ || e.type == SDL_EVENT_GAMEPAD_ADDED || e.type == SDL_EVENT_GAMEPAD_REMOVED))
        ImGui_ImplSDL3_ProcessEvent(&e);
    if (!shown) return false;
    switch (e.type) {  // the game doesn't see input while the menu is up
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_MOUSE_MOTION:
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        case SDL_EVENT_MOUSE_WHEEL:
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION: return true;
        default: return false;
    }
}

void Menu::open_for(const std::string& why) {
    if (!ok_ || wants_pause()) return;
    notify(why);
    toggle();
}

void Menu::ask_about_disc() {
    if (!ok_) return;
    disc_question_ = true;
    peek_ = false;  // (the menu out of the way of the picture, or of the controls being moved: it comes back to ask)
    active_until_ = SDL_GetTicks() + 500;  // (drawn now, had the menu been open and at rest)
    if (!wants_pause()) toggle();
}

void Menu::toggle() {
    if (open_ || opening_) {
        close();
        return;
    }
    touch_.release();
    opening_ = true;
    opening_since_ = SDL_GetTicks();
    request_pause(true);  // the game's frames, vertical blanks and sound stop at their next; tick() opens then
}

bool Menu::controller_connected() const {
    for (unsigned port = 0; port < 4; ++port)
        if (display_.pad_state(port).connected) return true;
    return SDL_HasGamepad();  // (one that hasn't had a button pressed yet)
}

void Menu::place_touch() {
    auto* const window = static_cast<SDL_Window*>(display_.sdl_window());
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height) || width <= 0 || height <= 0) return;
    SDL_Rect safe{};
    if (!SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) safe = {0, 0, width, height};
    touch_.place(touch_layout({float(safe.x), float(safe.y), float(safe.w), float(safe.h)}, menu_scale(window), s_.touch_size, s_.touch_left_handed,
                              touch_shoulders(hooks_.tbg2, pad_layout()), s_.touch_places));
}

bool Menu::update_touch() {
    if (touch_device_ || s_.touch == TouchMode::always || touch_.show() != TouchControls::Show::None) {
        place_touch();
        touch_.update(s_.touch, touch_device_, controller_connected(), SDL_GetTicks());
    }
    return touch_.show() != TouchControls::Show::None;
}

bool Menu::finger(const SDL_Event& e) {
    // (A mouse as a finger, which SDL makes on phones; a laptop's touchpad; a pen, which is the mouse too.)
    if (e.tfinger.touchID == SDL_MOUSE_TOUCHID || e.tfinger.touchID == SDL_PEN_TOUCHID) return open_;
    if (const SDL_TouchDeviceType kind = SDL_GetTouchDeviceType(e.tfinger.touchID);
        kind == SDL_TOUCH_DEVICE_INDIRECT_ABSOLUTE || kind == SDL_TOUCH_DEVICE_INDIRECT_RELATIVE) return open_;
    auto* const window = static_cast<SDL_Window*>(display_.sdl_window());
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window, &width, &height)) return open_;
    const uint64_t id = e.tfinger.fingerID, now = SDL_GetTicks();
    const float x = e.tfinger.x * float(width), y = e.tfinger.y * float(height);
    const bool down = e.type == SDL_EVENT_FINGER_DOWN;
    if (down) touch_last_ = true;
    if (open_) {
        if (moving_.on) return move_touch(e, x, y);
        if (peek_) {  // a touch comes back from looking at the picture, and presses nothing in the menu
            if (down) peek_ = false;
            return true;
        }
        if (down && capture_ >= 0) {  // a control waits for a key or a button: a finger gives it up
            end_capture(0);
            note_.clear();
            return true;
        }
        if (down) menu_touch_.down(id, x, y, 10 * menu_scale(window), now);
        else if (e.type == SDL_EVENT_FINGER_MOTION) menu_touch_.move(id, x, y);
        else if (e.type == SDL_EVENT_FINGER_UP) menu_touch_.up(id);
        else menu_touch_.cancel();
        return true;
    }
    if (opening_) return true;
    if (down) {
        place_touch();
        touch_.down(id, x, y, now);
    } else if (e.type == SDL_EVENT_FINGER_MOTION) {
        touch_.move(id, x, y);
    } else {
        touch_.up(id, e.type == SDL_EVENT_FINGER_UP, now);
    }
    if (touch_.take_settings()) toggle();
    return true;
}

// A finger on a control drags it; one that comes down beside them all is done, and the menu comes back.
bool Menu::move_touch(const SDL_Event& e, float x, float y) {
    const uint64_t id = e.tfinger.fingerID;
    if (e.type == SDL_EVENT_FINGER_DOWN) {
        if (moving_.part != TouchPart::Count) return true;  // (one at a time)
        place_touch();
        const TouchPart part = touch_part_at(touch_.layout(), x, y);
        if (part == TouchPart::Count) moving_ = {}, peek_ = false;
        else moving_ = {true, part, id, x, y, s_.touch_places[size_t(part)]};
        return true;
    }
    if (moving_.part == TouchPart::Count || id != moving_.finger) return true;
    if (e.type == SDL_EVENT_FINGER_MOTION) {
        auto* const window = static_cast<SDL_Window*>(display_.sdl_window());
        int width = 0, height = 0;
        SDL_Rect safe{};
        if (!SDL_GetWindowSize(window, &width, &height)) return true;
        if (!SDL_GetWindowSafeArea(window, &safe) || safe.w <= 0 || safe.h <= 0) safe = {0, 0, width, height};
        s_.touch_places[size_t(moving_.part)] = touch_moved(moving_.part, moving_.from, {float(safe.x), float(safe.y), float(safe.w), float(safe.h)},
                                                            s_.touch_left_handed, x - moving_.x, y - moving_.y);
    } else {
        moving_.part = TouchPart::Count;
    }
    return true;
}

void Menu::menu_finger_input() {
    menu_step_ = menu_touch_.step(SDL_GetTicks());
    if (!menu_step_.pointer && !menu_step_.leave) return;
    // (After the backend's own frame, which gives the mouse's place: the finger's is the one that counts.)
    ImGuiIO& io = ImGui::GetIO();
    io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
    if (menu_step_.leave) {
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
        return;
    }
    io.AddMousePosEvent(menu_step_.x, menu_step_.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, menu_step_.button);
}

void Menu::menu_finger_scroll() {
    if (!menu_step_.scrolls) {
        scroll_window_ = 0;
        return;
    }
    if (!scroll_window_) {
        // The window the finger began on, or the one around it that scrolls (a list is one of its own).
        ImGuiWindow* on = nullptr;
        ImGui::FindHoveredWindowEx(ImVec2(menu_step_.from_x, menu_step_.from_y), false, &on, nullptr);
        while (on && on->ScrollMax.y <= 0 && (on->Flags & ImGuiWindowFlags_ChildWindow)) on = on->ParentWindow;
        if (!on) return;
        scroll_window_ = on->ID;
    }
    if (ImGuiWindow* on = ImGui::FindWindowByID(scroll_window_); on && menu_step_.scroll != 0)
        ImGui::SetScrollY(on, std::clamp(on->Scroll.y - menu_step_.scroll, 0.0f, on->ScrollMax.y));
}

bool Menu::small_button(const char* label) const { return finger_menu_ ? ImGui::Button(label) : ImGui::SmallButton(label); }

// White, on a darker edge so they show over a bright picture; what is held is lit.
void Menu::draw_touch(ImDrawList* to, const TouchLayout& l, bool whole) const {
    const float u = l.unit, solid = float(s_.touch_opacity) / 100.0f;
    const uint32_t pressed = touch_.pressed();
    const auto ink = [&](float grey, float alpha) { return ImGui::GetColorU32(ImVec4(grey, grey, grey, alpha * solid)); };
    // (Words a good deal more solid than their buttons: a blue B over a blue sky.)
    const float words = std::min(1.0f, solid * 1.6f);
    const auto held = [&](TouchKey k) { return ((pressed >> unsigned(k)) & 1u) != 0; };
    const auto label = [&](ImVec2 at, const char* text, float size, ImVec4 colour) {
        ImFont* const font = touch_font_ ? touch_font_ : ImGui::GetFont();
        const ImVec2 box = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
        const ImVec2 from(std::round(at.x - box.x / 2), std::round(at.y - box.y / 2));
        to->AddText(font, size, ImVec2(from.x + u, from.y + u), ImGui::GetColorU32(ImVec4(0, 0, 0, 0.7f * words)), text);
        colour.w = words;
        to->AddText(font, size, from, ImGui::GetColorU32(colour), text);
    };
    // Round, or a bar with round ends.
    const auto plate = [&](const TouchSpot& s, ImVec4 fill, bool lit, float corner) {
        const ImVec2 a(s.x - s.w, s.y - s.h), b(s.x + s.w, s.y + s.h);
        fill.w *= solid;
        to->AddRectFilled(a, b, ImGui::GetColorU32(fill), corner);
        to->AddRect(a, b, ink(0, 0.55f), corner, 4.0f * u);
        to->AddRect(a, b, ink(1, lit ? 1.0f : 0.85f), corner, 2.0f * u);
    };
    const auto small = [](const TouchSpot& s) { return std::min(s.w, s.h); };
    {  // the settings' cog
        const auto& s = l.at(TouchKey::Settings);
        const float v = s.w / 18;  // (it doesn't shrink with the rest)
        const bool lit = held(TouchKey::Settings);
        plate(s, lit ? ImVec4(1, 1, 1, 0.5f) : ImVec4(0, 0, 0, 0.35f), lit, small(s));
        for (int k = 0; k < 8; ++k) {
            const float angle = float(k) * 0.7853982f, c = std::cos(angle), n = std::sin(angle);
            to->AddLine(ImVec2(s.x + c * 6 * v, s.y + n * 6 * v), ImVec2(s.x + c * 11 * v, s.y + n * 11 * v), ink(1, 1), 3.6f * v);
        }
        to->AddCircle(ImVec2(s.x, s.y), 6 * v, ink(1, 1), 0, 3.4f * v);
    }
    if (!whole) return;
    // The pedals fill from the foot as far as they are pressed.
    for (const auto& [key, name] : {std::pair{TouchKey::Brake, "Brake"}, std::pair{TouchKey::Gas, "Gas"}}) {
        const auto& s = l.at(key);
        const float corner = 14 * u, far = touch_.trigger(key);
        plate(s, ImVec4(0, 0, 0, 0.35f), far > 0, corner);
        if (far > 0) to->AddRectFilled(ImVec2(s.x - s.w, s.y + s.h - 2 * s.h * far), ImVec2(s.x + s.w, s.y + s.h), ink(1, 0.5f), corner);
        const std::string word = qilin::text::say(name);
        label(ImVec2(s.x, s.y), word.c_str(), (word.size() > 5 ? 18.0f : 22.0f) * u, ImVec4(1, 1, 1, 1));
    }
    // The four faces, by the shapes and colours on the pad, and what each does in the bus where that is known
    // (control_jobs.hpp: each game's controls as they are chosen in it now). Short words, where there are any.
    const ControlJobs jobs = hooks_.control_jobs ? hooks_.control_jobs() : ControlJobs{};
    const auto caption = [&](TouchKey k) -> const char* {
        const Control c = k == TouchKey::Cross ? kCtlCross : k == TouchKey::Circle ? kCtlCircle : k == TouchKey::Square ? kCtlSquare : kCtlTriangle;
        return touch_caption(jobs[c].drive);
    };
    for (const TouchKey k : {TouchKey::Cross, TouchKey::Circle, TouchKey::Square, TouchKey::Triangle}) {
        static const ImVec4 kColours[] = {ImVec4(0.55f, 0.7f, 1.0f, 1), ImVec4(1.0f, 0.42f, 0.4f, 1), ImVec4(1.0f, 0.6f, 0.85f, 1), ImVec4(0.35f, 0.9f, 0.7f, 1)};
        const auto& s = l.at(k);
        const bool lit = held(k);
        ImVec4 colour = kColours[size_t(k)];
        plate(s, lit ? ImVec4(colour.x, colour.y, colour.z, 0.75f) : ImVec4(0, 0, 0, 0.35f), lit, small(s));
        if (lit) colour = ImVec4(1, 1, 1, 1);
        colour.w = words;
        const ImU32 line = ImGui::GetColorU32(colour), under = ImGui::GetColorU32(ImVec4(0, 0, 0, 0.6f * words));
        const char* const does = caption(k);
        const float r = (does ? 10 : 12) * u, y = s.y - (does ? 6 * u : 0);
        for (const auto& [ink_, wide] : {std::pair{under, 6.0f * u}, std::pair{line, 3.6f * u}}) {
            if (k == TouchKey::Cross) {
                to->AddLine(ImVec2(s.x - r, y - r), ImVec2(s.x + r, y + r), ink_, wide);
                to->AddLine(ImVec2(s.x - r, y + r), ImVec2(s.x + r, y - r), ink_, wide);
            } else if (k == TouchKey::Circle) {
                to->AddCircle(ImVec2(s.x, y), 1.1f * r, ink_, 0, wide);
            } else if (k == TouchKey::Square) {
                to->AddRect(ImVec2(s.x - r, y - r), ImVec2(s.x + r, y + r), ink_, 0, wide);
            } else {
                to->AddTriangle(ImVec2(s.x, y - 1.2f * r), ImVec2(s.x + 1.15f * r, y + 0.8f * r), ImVec2(s.x - 1.15f * r, y + 0.8f * r), ink_, wide);
            }
        }
        if (does) label(ImVec2(s.x, s.y + 16 * u), qilin::text::say(does).c_str(), 11 * u, ImVec4(1, 1, 1, 1));
    }
    for (const auto& [key, name] : {std::pair{TouchKey::Select, "SELECT"}, std::pair{TouchKey::Start, "START"}, std::pair{TouchKey::L2, "L2"}, std::pair{TouchKey::R2, "R2"},
                                    std::pair{TouchKey::L1, "L1"}, std::pair{TouchKey::R1, "R1"}}) {
        const auto& s = l.at(key);
        if (s.w <= 0) continue;
        const bool lit = held(key);
        plate(s, lit ? ImVec4(1, 1, 1, 0.5f) : ImVec4(0, 0, 0, 0.35f), lit, small(s));
        const char* const does = key == TouchKey::L2 ? caption(key) : nullptr;
        label(ImVec2(s.x, does ? s.y - 0.35f * s.h : s.y), name, (does ? 12 : 14) * s.h / 16, ImVec4(1, 1, 1, 1));
        if (does) label(ImVec2(s.x, s.y + 0.35f * s.h), qilin::text::say(does).c_str(), 11 * s.h / 16, ImVec4(1, 1, 1, 1));
    }
    {  // the D-pad: a disc with four arrows
        const auto& s = l.at(TouchKey::Pad);
        plate(s, ImVec4(0, 0, 0, 0.35f), false, small(s));
        const uint16_t ways = touch_.pad();
        const auto arrow = [&](float dx, float dy, uint16_t bit) {
            const float r = s.w, x = s.x + dx * r * 0.6f, y = s.y + dy * r * 0.6f, h = r * 0.2f;
            const ImVec2 tip(x + dx * h, y + dy * h), one(x - dx * h - dy * h * 1.3f, y - dy * h + dx * h * 1.3f),
                two(x - dx * h + dy * h * 1.3f, y - dy * h - dx * h * 1.3f);
            if (ways & bit) to->AddCircleFilled(ImVec2(x, y), r * 0.36f, ink(1, 0.45f));
            to->AddTriangleFilled(tip, two, one, ink(1, 1));
        };
        arrow(0, -1, kPs2Up), arrow(0, 1, kPs2Down), arrow(-1, 0, kPs2Left), arrow(1, 0, kPs2Right);
    }
    // The stick: where the thumb has it, or faintly where it might land.
    const TouchControls::Stick now = touch_.stick();
    const ImVec2 middle(now.held ? now.x : l.stick.x, now.held ? now.y : l.stick.y), top(now.held ? now.at_x : l.stick.x, now.held ? now.at_y : l.stick.y);
    const float faint = now.held ? 1.0f : 0.55f;
    to->AddCircleFilled(middle, l.stick.w, ink(0, 0.3f * faint));
    to->AddCircle(middle, l.stick.w, ink(0, 0.55f * faint), 0, 4.0f * u);
    to->AddCircle(middle, l.stick.w, ink(1, 0.85f * faint), 0, 2.0f * u);
    to->AddCircleFilled(top, 24 * u, ink(1, (now.held ? 0.7f : 0.45f) * faint));
    to->AddCircle(top, 24 * u, ink(0, 0.5f * faint), 0, 1.5f * u);
}

void Menu::touch_settings() {
    ImGui::SeparatorText("Controls on the screen");
    static const char* const kShow[] = {"On phones and tablets, when touched", "Always", "Off"};
    int show = int(s_.touch);
    if (ImGui::Combo("Show them", &show, kShow, 3)) s_.touch = TouchMode(show);
    if (touch_device_ && s_.touch != TouchMode::always)
        ImGui::TextDisabled(s_.touch == TouchMode::off ? "(touch the screen for the settings button alone)"
                                                       : "(gone while a controller is connected)");
    if (s_.touch == TouchMode::off || (!touch_device_ && s_.touch != TouchMode::always)) return;
    ImGui::TextWrapped("The higher your thumb is on Gas or Brake, the further it is pressed. Slide from one onto a button to hold both. "
                       "Steer by dragging your other thumb to the side, from wherever it lands.");
    ImGui::TextWrapped("%s", hooks_.tbg2 ? "With the game's standard controls, square and circle are the indicators. Up is the forward gear and Down the reverse gear, at a standstill."
                         : pad_layout() ? "With the controls chosen in the game, L2 shuts the doors, L1 and R1 are the indicators."
                                        : "With the game's standard controls, cross shuts the doors, square and circle are the indicators.");
    bool trying = false;
    const auto slider = [&](const char* label, unsigned* value, unsigned least, unsigned most) {
        int v = int(*value);
        if (ImGui::SliderInt(label, &v, int(least), int(most), "%d%%", ImGuiSliderFlags_AlwaysClamp)) *value = unsigned(v);
        trying |= ImGui::IsItemActive();
    };
    slider("Their size", &s_.touch_size, Settings::kTouchSizeLeast, Settings::kTouchSizeMost);
    slider("How solid they are", &s_.touch_opacity, Settings::kTouchOpacityLeast, 100);
    trying |= ImGui::Checkbox("Left-handed (steer on the right)", &s_.touch_left_handed);
#if defined(__ANDROID__)  // (SDL has no motor of an iPhone's or iPad's to play)
    if (touch_device_) {
        ImGui::Checkbox("Feel each press", &s_.touch_feel);
        ImGui::Checkbox("Rumble on this device when no controller is connected", &s_.phone_rumble);
    }
#endif
    if (touch_device_ && ImGui::Button("Move them")) moving_ = {}, moving_.on = peek_ = true;  // (with a finger only)
    if (s_.touch_places != TouchPlaces{}) {
        if (touch_device_) ImGui::SameLine();
        if (ImGui::Button("Back to their own places")) s_.touch_places = {}, trying = true;
    }
    // Shown over the menu while they change.
    const uint64_t now = SDL_GetTicks();
    if (trying) touch_try_until_ = now + 1200;
    if (now < touch_try_until_) {
        place_touch();
        draw_touch(ImGui::GetForegroundDrawList(), touch_.layout(), true);
    }
}

void Menu::close() {
    if (open_) save();
    if (open_) ImGui::SetWindowFocus(nullptr);
    open_ = opening_ = peek_ = live_ = disc_question_ = false;
    testing_ = pads_tested_ = false;
    end_test_ = true;  // (left open, the test had the controller at once when the menu was next opened with it)
    moving_ = {};
    menu_touch_.cancel();
    touch_try_until_ = 0;
    preview_input_.clear();
    capture_ = -1;
    if (hooks_.wheel) wheel_page_closed(*hooks_.wheel);
    drawn_ = false;
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
    wait_release_ = false;
    request_pause(false);
}

// The buttons held now that a control can be given, the right stick pushed one way among them.
uint32_t Menu::buttons_to_bind() const {
    uint32_t held = display_.buttons_for_binding();
    for (const host::Display::Controller& c : display_.controllers())
        for (const uint32_t way : kRightStickWays) held |= right_stick_push(way, c.rx, c.ry) > 0.5f ? way : 0u;
    return held;
}

void Menu::begin_capture(int control) {
    capture_ = control;
    capture_until_ = SDL_GetTicks() + kCaptureMs;
    capture_held_ = buttons_to_bind();
    wait_release_ = false;
    note_.clear();
    auto& io = ImGui::GetIO();
    io.ConfigFlags = (io.ConfigFlags & ~ImGuiConfigFlags_NavEnableGamepad) | ImGuiConfigFlags_NoMouse;
}

void Menu::end_capture(uint32_t release_buttons) {
    capture_ = -1;
    capture_held_ = release_buttons;
    wait_release_ = true;
}

bool Menu::capture_ready() {
    if (!display_.focused()) {
        end_capture(0);
        note_ = "Binding cancelled: the window lost focus.";
        return false;
    }
    if (SDL_GetTicks() >= capture_until_) {
        end_capture(0);
        note_ = "Nothing was pressed: unchanged.";
        return false;
    }
    return true;
}

void Menu::bind(const Binding& b) {
    note_.clear();
    for (unsigned c = 0; c < kControlCount; ++c) {
        auto& list = s_.controls[c];
        if (!std::erase(list, b)) continue;
        if (int(c) != capture_) note_ = binding_label(b) + " moved here from " + control_label(Control(c)) + ".";
    }
    s_.controls[static_cast<size_t>(capture_)].push_back(b);
    controls_changed_ = true;
    uint32_t release_buttons = 0;
    if (b.kind == Binding::kPad) release_buttons = b.pad;
    if (b.kind == Binding::kMouse) release_buttons = b.pad ? b.pad : host::kPadClick;
    end_capture(release_buttons);
}

void Menu::tick() {
    if (!ok_) return;
    take_written_files();
    if (opening_) {
        const bool stopped = frames_held();
        if (stopped || SDL_GetTicks() - opening_since_ >= kPauseWaitMs) {
            if (!stopped)
                qilin::rt::log("the settings menu opened while the game's frames haven't stopped (no flip within %llu ms): "
                               "it is held at its next",
                               static_cast<unsigned long long>(kPauseWaitMs));
            opening_ = false, open_ = true, hint_ = false;
            active_until_ = SDL_GetTicks() + 500;
            history_loaded_ = false;  // (a save since the last visit added a copy)
            ask_saves(false);
            finger_menu_ = touch_last_ || (touch_device_ && !controller_connected());
            touch_.release();
            focus_next_ = true;  // (see draw: the window is focused at each visit's first frame)
            ImGui::GetIO().ClearEventsQueue();
            ImGui::GetIO().ClearInputKeys();
            ImGui::GetIO().ClearInputMouse();
        }
    }
    ImGuiIO& io = ImGui::GetIO();
    if (open_ && capture_ >= 0 && capture_ready()) {
        // A pad button or a click pressed since it began sets the control.
        const uint32_t held = buttons_to_bind();
        const uint32_t fresh = held & ~capture_held_;
        capture_held_ &= held;  // let go, a button counts again
        if (fresh) {
            const uint32_t bit = lowest_bit(fresh);
            bind(bit == host::kPadClick ? Binding{Binding::kMouse, 0, {}} : Binding{Binding::kPad, bit, {}});
        }
    }
    // The mouse and the pad's navigation come back once the press that set a control is let go.
    if (wait_release_ && (buttons_to_bind() & capture_held_) == 0) {
        io.ConfigFlags = (io.ConfigFlags | ImGuiConfigFlags_NavEnableGamepad) & ~ImGuiConfigFlags_NoMouse;
        wait_release_ = false;
    }
    const bool touch = update_touch() && (!open_ || peek_);
    // (Once the controls are up the hint has done its work, and would lie over them.)
    if (hint_ && (SDL_GetTicks() >= hint_until_ || touch_.show() == TouchControls::Show::All)) hint_ = false;
    // Finish partial reports if the game pauses or no readable frame arrives for a second.
    if (frames_wanted_) {
        const auto now = SDL_GetTicks();
        if (open_ || now - capture_last_picture_ms_ >= 1000) {
            capture_stuck_ = !open_ && now - capture_last_frame_ms_ >= 1000;
            if (!open_) {
                if (capture_stuck_) qilin::rt::log("F9: no new frame for a second: finishing the capture");
                else qilin::rt::log("F9: no readable frame for a second: finishing the capture");
            }
            if (frames_.empty()) take_capture_frame();
            finish_capture();
            capture_stuck_ = false;
        }
    }
    const bool banner = !foot_words().empty();
    if (!open_ && !hint_ && !banner && !s_.performance_overlay && !touch) {
        drawn_ = false;
        touch_drawn_ = {};
        return;
    }
    // The controls alone, and nothing about them changed: the last frame's drawing stays.
    TouchPicture picture;
    if (touch && !open_ && !hint_ && !banner && !s_.performance_overlay)
        picture = {touch_.layout(), touch_.show(), touch_.stick(), touch_.pressed(), touch_.pad(), touch_.trigger(TouchKey::Brake), touch_.trigger(TouchKey::Gas), s_.touch_opacity};
    if (drawn_ && picture.show != TouchControls::Show::None && picture == touch_drawn_) return;
    touch_drawn_ = picture;
    if ((touch || touch_try_until_ || moving_.on) && !touch_font_) {
        ImFontAtlas* const fonts = ImGui::GetIO().Fonts;
        if (fonts->Fonts.empty()) fonts->AddFontDefault();  // (the menu's stays the first)
        touch_font_ = fonts->AddFontDefaultVector();
    }
    if (!peek_) moving_ = {};  // (a key or a button came back from it)
    drawn_at_ = SDL_GetTicks();
    // The test over: the controllers work the menu again once its buttons are let go (one stuck: after a second).
    if (testing_) pads_tested_ = true, test_over_ = 0;
    else if (pads_tested_ && test_over_ == 0) test_over_ = SDL_GetTicks();
    if (pads_tested_ && test_over_ && (display_.buttons_for_binding() == 0 || SDL_GetTicks() - test_over_ >= 1000)) pads_tested_ = false, test_over_ = 0;
    live_ = testing_ = false;  // (the pages say so again)
    qilin::text::name_buttons();
    ImGui_ImplVulkan_NewFrame();
    // (Not while a slider is held: the menu's own size, dragged, would move from under the mouse.)
    if (!ImGui::IsAnyItemActive()) follow_scale(static_cast<SDL_Window*>(display_.sdl_window()), dpi_, sized_, s_.menu_size, finger_sized_, open_ && finger_menu_);
    // SDL's ImGui backend shows the cursor again at every NewFrame: not while it is hidden for resting.
    if (display_.cursor_hidden()) ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    else ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplSDL3_NewFrame();
    menu_finger_input();
    if (!display_.focused() || peek_ || preview_input_.waiting() || pads_tested_)
        ImGui::GetIO().BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    ImGui::NewFrame();
    menu_finger_scroll();
    if (moving_.on) {
        place_touch();
        draw_touch(ImGui::GetBackgroundDrawList(), touch_.layout(), true);
        say_at_foot("##moving", "Drag each control to where you want it. Touch between them when you are done.");
    } else if (touch) {
        draw_touch(ImGui::GetBackgroundDrawList(), touch_.layout(), touch_.show() == TouchControls::Show::All);
    }
    if (open_ && !peek_) draw_menu();
    if (!open_ && hint_ && !banner) draw_hint();  // (both have the same corner)
    if (banner) draw_banner();
    if (s_.performance_overlay) draw_frame_times();
    ImGui::Render();
    drawn_ = true;
    if (!open_) return;
    display_.set_picture(picture_of(s_));  // shown at once, under the menu
    if (quit_) {
        save();
    } else if (close_asked_) {
        close_asked_ = false;
        close();
    }
}

// F3: how evenly frames reach the screen, top left. The lows are the frame rates of the slowest 1% and 0.1% of frames
// over the last 20 s.
void Menu::draw_frame_times() {
    const host::FrameTimes& t = display_.frame_times();
    const host::FrameTimes::Summary s = t.summary();
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(ImVec2(at.x + 8.0f, at.y + 8.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::Begin("##frame times", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    if (s.frames == 0) {
        ImGui::TextUnformatted("frame times: waiting for frames");
    } else {
        ::ImGui::Text("%.1f fps  %.2f ms", s.fps, s.average_ms);
        ImGui::Text("1%% low %.1f  0.1%% low %.1f", s.low1_fps, s.low01_fps);
        ImGui::Text("worst %.1f ms", s.worst_ms);
        std::array<float, 240> samples;
        const auto recent = t.recent(samples);
        ImGui::PlotLines("##ft", recent.data(), int(recent.size()), 0, nullptr, 0.0f, 50.0f, ImVec2(240.0f, 48.0f));
    }
    if (const double hz = display_.refresh_hz(); hz > 0) ImGui::Text("display %.2f Hz", hz);
    if (!frame_detail_.empty()) {
        ImGui::PushTextWrapPos(ImGui::GetStyle().WindowPadding.x + std::max(240.0f, 18 * ImGui::GetFontSize()));
        ImGui::TextUnformatted(frame_detail_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::End();
}

bool Menu::script(const std::string& action) {
    if (!ok_) return true;
    if (action == "open") {
        if (!open_ && !opening_) toggle();
        return true;
    }
    if (action == "close") {
        if (open_ || opening_) close();
        return true;
    }
    if (action == "capture") {
        request_capture();
        return true;
    }
    if (action.rfind("page=", 0) == 0) {
        select_page_ = action.substr(5);
        return select_page_ == "Picture" || select_page_ == "Performance" || select_page_ == "Play" || select_page_ == "Wheel";
    }
    if (action.rfind("set=", 0) == 0) {
        // <section>.<key>=<value>: the settings file's text with that line replaced, read back.
        const std::string rest = action.substr(4);
        const size_t dot = rest.find('.'), eq = rest.find('=');
        if (dot == std::string::npos || eq == std::string::npos || eq < dot) return false;
        const std::string section = "[" + rest.substr(0, dot) + "]", key = rest.substr(dot + 1, eq - dot - 1);
        const std::string text = settings_text(s_);
        std::string out, current;
        bool done = false;
        size_t at = 0;
        while (at < text.size()) {
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            std::string line = text.substr(at, end - at);
            if (!line.empty() && line[0] == '[') current = line;
            // "key = value" or "key=value": the name before the '=', spaces trimmed.
            const size_t e = line.find('=');
            std::string name = e == std::string::npos ? std::string() : line.substr(0, e);
            while (!name.empty() && name.back() == ' ') name.pop_back();
            while (!name.empty() && name.front() == ' ') name.erase(0, 1);
            if (current == section && line[0] != '#' && name == key) {
                line = key + " = " + rest.substr(eq + 1);
                done = true;
            }
            out += line + "\n";
            at = end + 1;
        }
        Settings next;
        std::string error;
        if (!done || !parse_settings(out, next, error)) {
            qilin::rt::log("TOKYOBUS_MENU: %s: %s", action.c_str(), done ? error.c_str() : "no such setting");
            return false;
        }
        // (What isn't in the file stays as it was: Original's comparison, and whether saving is allowed this run, so a
        // file that couldn't be read isn't overwritten after all. A setting that only the menu's own control applied
        // is applied as it does: the sticks' dead zone, the wheel's settings.)
        next.save_allowed = s_.save_allowed;
        const bool original = bool(s_.enhanced_display);
        s_ = next;
        if (original) set_original_display(s_, true);
        display_.set_picture(picture_of(s_));
        display_.set_stick_deadzone(s_.stick_deadzone);
        if (hooks_.wheel) hooks_.wheel->configure(s_.wheel);
        render_changed();
        if (hooks_.game_frame_rate_changed) hooks_.game_frame_rate_changed(s_.game_frame_rate);
        controls_changed_ = true;
        return true;
    }
    if (action.rfind("restore=", 0) == 0) {
        // The n'th newest copy (0: the newest) asked for as "Restore and restart" asks for it, without the restart.
        const std::vector<SaveBackup> list = save_backups(folder_);
        char* end = nullptr;
        const unsigned long n = std::strtoul(action.c_str() + 8, &end, 10);
        if (end == action.c_str() + 8 || *end || n >= list.size()) {
            qilin::rt::log("TOKYOBUS_MENU: %s: %zu copies in the saves' history", action.c_str(), list.size());
            return false;
        }
        std::string error;
        if (!request_save_restore(folder_, list[n].dir, error)) {
            qilin::rt::log("TOKYOBUS_MENU: %s: %s", action.c_str(), error.c_str());
            return false;
        }
        qilin::rt::log("TOKYOBUS_MENU: %s (%s) asked for at the next start", action.c_str(), list[n].label.c_str());
        return true;
    }
    return false;
}

void Menu::request_capture() {
    if (!frames_wanted_) frames_wanted_ = kCaptureFrames, frames_.clear(), capture_last_frame_ms_ = capture_last_picture_ms_ = SDL_GetTicks();
}

void Menu::frame_shown() {
    ++frames_shown_;
    if (!frames_wanted_) return;
    capture_last_frame_ms_ = SDL_GetTicks();
    if (!take_capture_frame()) return;
    capture_last_picture_ms_ = SDL_GetTicks();
    if (--frames_wanted_ == 0) finish_capture();
}

bool Menu::key_bound(const char* name) const {
    for (const auto& list : s_.controls)
        for (const Binding& b : list)
            if (b.kind == Binding::kKey && SDL_strcasecmp(b.key.c_str(), name) == 0) return true;
    return false;
}

// F12: the picture as last shown, at the size it was drawn (the internal resolution's), as a PNG in
// the data folder's screenshots/, named for the moment ("Tokyo Bus Guide 2026-12-22 18-04-05.png", with
// " (2)" and on for more in one second). Made and written on the file writer's thread; where it went
// is said where the hint goes.
void Menu::screenshot() {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!frame_source_ || !frame_source_(rgba, w, h)) {
        notify("No picture to take a screenshot of yet.", 4000);
        return;
    }
    std::vector<uint32_t> opaque(size_t{w} * h);  // (its alpha is the console's own business)
    if (rgba.size() < opaque.size() * 4) return;
    std::memcpy(opaque.data(), rgba.data(), opaque.size() * 4);
    for (uint32_t& pixel : opaque) reinterpret_cast<uint8_t*>(&pixel)[3] = 255;
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    const bool converted = localtime_s(&local, &now) == 0;
#else
    const bool converted = localtime_r(&now, &local) != nullptr;
#endif
    char stamp[32] = "unknown time";
    if (converted) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &local);
    std::string title = title_;  // (without what a file's name can't have)
    std::erase_if(title, [](char c) { return std::string_view("\\/:*?\"<>|").find(c) != std::string_view::npos; });
    qilin::host::file_writer().post([dir = folder_ / "screenshots", base = title + " " + stamp, w, h, pixels = std::move(opaque), mailbox = written_] {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        std::string said = "The screenshot couldn't be written: too many in one second.", error;
        for (unsigned n = 1; n <= 99; ++n) {
            const std::filesystem::path file = dir / qilin::native_path(base + (n > 1 ? " (" + std::to_string(n) + ")" : std::string()) + ".png");
            const qilin::host::NewPng result = host::save_new_png(file, w, h, pixels.data(), error);
            if (result == qilin::host::NewPng::kept) continue;  // (one already so named)
            said = result == qilin::host::NewPng::written ? "Screenshot: " + qilin::utf8_path(host::plain_folder(file)) : "The screenshot couldn't be written: " + error;
            break;
        }
        const std::lock_guard hold(mailbox->m);
        mailbox->capture_banner = said;
    });
}

// What a report needs of the program and the machine: no folders, no names of the player's devices.
std::string Menu::report_details() const {
    std::string info = title_ + " (Tokyo Bus Guide QilinRecomp " + TOKYOBUS_VERSION + ", " + SDL_GetPlatform() + ")\n";
    info += "computer: " + std::to_string(SDL_GetNumLogicalCPUCores()) + " threads, " + std::to_string(SDL_GetSystemRAM()) + " MB of memory\n";
    info += "graphics device: " + display_.device_name() + "\n";
    info += "driver: " + display_.gpu().driver + "\n";
    std::string layers;
    for (const std::string& layer : display_.gpu().layers) layers += (layers.empty() ? "" : ", ") + layer;
    info += "Vulkan layers of other programs: " + (layers.empty() ? std::string("none") : layers) + "\n";
    info += "render resolution: " + (s_.render_resolution ? std::to_string(s_.render_resolution) + "x" : std::string("the window's")) +
            " (as set)\n";
    info += "settings changed from the defaults: " + changed_settings(s_) + "\n";
    if (hooks_.capture_info) info += hooks_.capture_info();
    const host::FrameTimes::Summary ft = display_.frame_times().summary();
    char line[192];
    std::snprintf(line, sizeof line, "frame times: %.1f fps (%.2f ms), 1%% low %.1f, 0.1%% low %.1f, worst %.1f ms over %zu frames\n", ft.fps, ft.average_ms,
                  ft.low1_fps, ft.low01_fps, ft.worst_ms, ft.frames);
    return info + line;
}

void Menu::open_data_folder() {
    // (Saves, screenshots, captures and texture packs are all in it.)
    std::string url = "file://";
    const std::u8string generic = host::plain_folder(folder_).generic_u8string();
    const std::string path(generic.begin(), generic.end());
    if (!path.starts_with('/')) url += '/';
    for (const char ch : path) {
        const auto c = static_cast<unsigned char>(ch);
        if ((c < 0x80 && std::isalnum(c)) || c == '/' || c == ':' || c == '-' || c == '_' || c == '.' || c == '~') {
            url += ch;
        } else {
            char hex[4];
            std::snprintf(hex, sizeof hex, "%%%02X", unsigned(c));
            url += hex;
        }
    }
    about_note_.clear();
    if (!SDL_OpenURL(url.c_str())) about_note_ = std::string("The folder couldn't be opened: ") + SDL_GetError() + ". It is " + qilin::utf8_path(host::plain_folder(folder_));
}

bool Menu::take_capture_frame() {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!frame_source_ || !frame_source_(rgba, w, h) || rgba.empty() || rgba.size() != size_t{w} * h * 4) return false;
    // Made a PNG on the file writer's thread, before the archive that takes it: this one draws.
    auto png = std::make_shared<std::vector<uint8_t>>();
    frames_.push_back(png);
    qilin::host::file_writer().post([png, w, h, pixels = std::move(rgba)] { *png = qilin::host::png_rgb(pixels, w, h); });
    return true;
}

// captures/capture-<date>-<time>.tar in the data folder: the pictures, the log so far, the settings, and what the
// program knows of the machine.
void Menu::finish_pending_capture() {
    if (frames_wanted_) finish_capture(true);
    // The way out: a capture still being written is waited for, and where it went said.
    if (qilin::host::file_writer().busy()) (void)qilin::host::wait_for_file_writes();
    take_written_files();
}

// What's in it is gathered here; the tar (megabytes, synced to the disk) is written on the file writer's thread, and
// where it went said at a later tick (or at the way out: finish_pending_capture).
void Menu::finish_capture(bool exiting) {
    frames_wanted_ = 0;
    std::fflush(nullptr);  // (the log, as far as it has got)
    const std::filesystem::path dir = folder_ / "captures";
    const std::string name = qilin::host::capture_archive_name();
    const std::filesystem::path file = dir / (name + ".tar");
    std::string info = report_details();
    info += "frames captured: " + std::to_string(frames_.size()) +
            (exiting ? " (capture ended when the game closed)\n"
             : open_ ?  " (capture ended while settings paused the game)\n"
             : capture_stuck_ ? " (the game stopped drawing before capture completed)\n"
                              : "\n");
    info += "frames shown so far: " + std::to_string(frames_shown_) + "\n";
    qilin::host::file_writer().post([dir, name, file, game_log = folder_ / "tokyobus.log", details = std::move(info),
                                     pictures = std::move(frames_), settings = settings_text(s_), mailbox = written_] {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        qilin::host::TarWriter tar(file);
        for (size_t i = 0; i < pictures.size(); ++i)
            if (!pictures[i]->empty()) tar.add(name + "/frame_" + std::to_string(i + 1) + ".png", pictures[i]->data(), pictures[i]->size());
        tar.add_text(name + "/tokyobus.ini", settings);
        tar.add_text_file(name + "/tokyobus.log", game_log);
        if (std::filesystem::path before = game_log.parent_path() / "tokyobus.old.log"; std::filesystem::exists(before, ec))
            tar.add_text_file(name + "/tokyobus.old.log", before);  // (the run before: after a crash, the one that matters)
        tar.add_text(name + "/info.txt", details);
        const bool ok = tar.close();
        const std::lock_guard hold(mailbox->m);
        mailbox->capture_banner =
            ok ? "Captured for a report: " + qilin::utf8_path(host::plain_folder(file)) : "The capture couldn't be written to " + qilin::utf8_path(host::plain_folder(file));
    });
    frames_.clear();
}

// What there is to know (where F9's capture went) for a few seconds, and why the game is held, bottom left.
void Menu::draw_banner() { say_at_foot("##banner", foot_words().c_str()); }

std::string Menu::foot_words() const {
    std::string words = SDL_GetTicks() < banner_until_ ? banner_ : std::string();
    if (!words.empty() && !pause_note_.empty()) words += '\n';
    return words + pause_note_;
}

void Menu::draw_hint() { say_at_foot("##hint", kHint); }

void Menu::say_at_foot(const char* id, const char* words) const {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    const float pad = 12.0f;
    ImGui::SetNextWindowPos(ImVec2(at.x + pad, at.y + size.y - pad), ImGuiCond_Always, ImVec2(0, 1));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin(id, nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::PushTextWrapPos(std::max(ImGui::GetFontSize() * 10.0f, size.x - 4 * pad));
    ImGui::TextUnformatted(words);
    ImGui::PopTextWrapPos();
    ImGui::End();
}

void Menu::draw_menu() {
    ImVec2 at, size;
    usable_area(static_cast<SDL_Window*>(display_.sdl_window()), at, size);
    ImGui::SetNextWindowPos(at);
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowBgAlpha(0.88f);
    // close() clears ImGui's focus, and ImGui focuses a window by itself only when it is new or missed a frame:
    // with no frames between visits the window would open unfocused, and a controller or the keyboard can't move in it
    // (ToyCommander issue 11). So it is focused at the first frame of every visit.
    if (std::exchange(focus_next_, false)) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNavCursorVisible(true);  // (the first press of a controller's A or Enter counts: a hidden highlight takes none)
    }
    ImGui::Begin("Settings", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::Text("%s - settings (the game is paused)", title_.c_str());
    // Close and Quit, top right on every page.
    const ImGuiStyle& st = ImGui::GetStyle();
    const float buttons = ImGui::CalcTextSize(kCloseLabel).x + ImGui::CalcTextSize("Quit the game").x +
                          4 * st.FramePadding.x + st.ItemSpacing.x;
    const float available = ImGui::GetContentRegionAvail().x;
    const float offset = available - buttons;
    if (offset >= ImGui::GetItemRectMax().x - ImGui::GetCursorScreenPos().x + st.ItemSpacing.x)
        ImGui::SameLine(ImGui::GetCursorPosX() + offset);
    if (ImGui::Button(kCloseLabel)) close_asked_ = true;  // tick() closes it, once the frame is built
    if (available >= buttons) ImGui::SameLine();
    // Quit asks first: it is one press beside Close, where the menu opens, and the game's progress
    // since its last save goes with it.
    if (ImGui::Button("Quit the game")) ImGui::OpenPopup("Quit?");
    if (begin_question(static_cast<SDL_Window*>(display_.sdl_window()), "Quit?")) {
        ImGui::Text("Quit %s? Progress since the game last saved is lost.", title_.c_str());
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("Keep playing") || question_left()) ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ImGui::Button("Quit")) {
            quit_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::end_question();
    }
    if (disc_question_ && !ImGui::IsPopupOpen("Disc?")) ImGui::OpenPopup("Disc?");
    if (begin_question(static_cast<SDL_Window*>(display_.sdl_window()), "Disc?")) {
        ImGui::TextUnformatted("The disc image can't be read. Connect its drive again, then try again.");
        ImGui::TextUnformatted("If the drive is connected, the image may be damaged.");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ImGui::Button("Try again")) {
            close_asked_ = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Quit")) quit_ = true;
        ImGui::end_question();
    }
    ImGui::Separator();
    const auto chosen = [this](const char* page) {
        return select_page_ == page ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
    };
    if (ImGui::BeginTabBar("pages")) {
        if (ImGui::BeginTabItem("Picture", nullptr, chosen("Picture"))) {
            picture_page();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Performance", nullptr, chosen("Performance"))) {
            performance_page();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Play", nullptr, chosen("Play"))) {
            play_page();
            ImGui::EndTabItem();
        }
        if (hooks_.wheel && ImGui::BeginTabItem("Wheel", nullptr, chosen("Wheel"))) {
            live_ = true;  // (its meters follow the wheel)
            wheel_page(s_.wheel, *hooks_.wheel, hooks_.tbg2);  // (saved when the menu closes)
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    select_page_.clear();
    ImGui::End();
}

// What each controller does just now: its buttons, its sticks and triggers as the game gets them, its battery.
void Menu::test_controllers() {
    if (std::exchange(end_test_, false)) ImGui::SetNextItemOpen(false);
    if (!ImGui::TreeNode("Test the controllers")) return;
    live_ = true;
    const std::vector<host::Display::Controller> all = display_.controllers();
    testing_ = !all.empty();
    if (all.empty()) ImGui::TextDisabled("No controller is connected.");
    else ImGui::TextDisabled("Hold Pad B for a second to end the test.");
    if (!std::ranges::any_of(all, [](const host::Display::Controller& c) { return (c.buttons & host::kPadB) != 0; })) test_end_since_ = 0;
    else if (test_end_since_ == 0) test_end_since_ = SDL_GetTicks();
    else if (SDL_GetTicks() - test_end_since_ >= 1000) end_test_ = true, test_end_since_ = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        const host::Display::Controller& c = all[i];
        ImGui::PushID(int(i));
        ImGui::Bullet();
        ImGui::TextUnformatted(c.name.c_str());
        if (c.battery >= 0) ImGui::TextDisabled(c.charging ? "Battery: %d%%, charging" : "Battery: %d%%", c.battery);
        std::string pressed;
        for (uint32_t bits = c.buttons; bits; bits &= bits - 1) {
            const Binding b{Binding::kPad, lowest_bit(bits), {}};
            if (pad_button_name(b.pad)) pressed += (pressed.empty() ? "" : ", ") + qilin::text::say(binding_label(b));
        }
        ImGui::TextUnformatted(pressed.empty() ? "Press its buttons, move its sticks." : pressed.c_str());
        // The sticks as dots in their circles, with the dead zone they have in the game; the triggers as bars.
        const float r = ImGui::GetFontSize() * 2, gap = r * 0.5f;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImDrawList* const to = ImGui::GetWindowDrawList();
        const ImU32 edge = ImGui::GetColorU32(ImGuiCol_TextDisabled), dot = ImGui::GetColorU32(ImGuiCol_Text);
        const auto stick = [&](float left, float x, float y) {
            const ImVec2 middle(at.x + left + r, at.y + r);
            to->AddCircle(middle, r, edge);
            to->AddCircleFilled(ImVec2(middle.x + std::clamp(x, -1.0f, 1.0f) * r, middle.y + std::clamp(y, -1.0f, 1.0f) * r), r * 0.15f, dot);
        };
        float lx = c.lx, ly = c.ly, rx = c.rx, ry = c.ry;
        host::stick_deadzone(lx, ly, s_.stick_deadzone), host::stick_deadzone(rx, ry, s_.stick_deadzone);
        lx = steered(lx, s_.steering_reach, s_.steering_gentle);
        stick(0, lx, ly), stick(2 * r + gap, rx, ry);
        const auto trigger = [&](float left, float pull) {
            const float w = r * 0.4f, h = 2 * r;
            to->AddRectFilled(ImVec2(at.x + left, at.y + h * (1 - std::clamp(pull, 0.0f, 1.0f))), ImVec2(at.x + left + w, at.y + h), dot);
            to->AddRect(ImVec2(at.x + left, at.y), ImVec2(at.x + left + w, at.y + h), edge);
        };
        trigger(4 * r + 2 * gap, steered(trigger_travel(c.lt, s_.trigger_deadzone), 100, s_.trigger_gentle)), trigger(4.4f * r + 3 * gap, steered(trigger_travel(c.rt, s_.trigger_deadzone), 100, s_.trigger_gentle));
        ImGui::Dummy(ImVec2(4.8f * r + 3 * gap, 2 * r));
        ImGui::PopID();
    }
    ImGui::TreePop();
}

void Menu::steering_settings() {
    if (!ImGui::TreeNode("Steering and pedals")) return;
    // (The main loop's table of the controls holds these: made again, controls_changed_.)
    const auto slider = [this](const char* label, unsigned& value, int least, int most, const char* format) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, least, most, format, ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v), controls_changed_ = true;
    };
    slider("The whole way at", s_.steering_reach, 20, 100, "%d%%");
    ImGui::TextDisabled("(of the left stick's travel; a steering wheel has its own on the Wheel page)");
    slider("Gentler near the middle", s_.steering_gentle, 0, 100, "%d%%");
    std::array<float, 33> line;
    for (size_t i = 0; i < line.size(); ++i) line[i] = steered(float(i) / float(line.size() - 1), s_.steering_reach, s_.steering_gentle);
    ImGui::PlotLines("##steering", line.data(), int(line.size()), 0, nullptr, 0.0f, 1.0f, ImVec2(ImGui::GetFontSize() * 8, ImGui::GetFontSize() * 4));
    slider("Triggers gentler at the start", s_.trigger_gentle, 0, 100, "%d%%");
    slider("Keys turn it over", s_.key_steering, 0, 1000, s_.key_steering ? "%d ms" : "at once");
    slider("A key or a button presses a pedal over", s_.key_pedals, 0, 2000, s_.key_pedals ? "%d ms" : "at once");
    slider("... and as far as", s_.key_pedals_most, 30, 100, "%d%%");
    ImGui::TextDisabled("(longer: gentler starts and stops, and taps hold a pedal part of the way)");
    ImGui::Checkbox("Steer by tilting", &s_.tilt_steering);
    ImGui::TextDisabled(touch_device_ ? "(this device, or a controller with motion sensors, turned like a steering wheel)"
                                      : "(a controller with motion sensors, turned like a steering wheel)");
    if (s_.tilt_steering) {
        ImGui::TextDisabled("(while you use the accelerator or the brake; a stick pushed further goes first)");
        slider("Tilted the whole way", s_.tilt_full, 10, 60, "%d°");
    }
    ImGui::TreePop();
}

void Menu::picture_colours() {
    if (!ImGui::TreeNode("Colours")) return;
    const auto percent = [](const char* label, unsigned& value, int least, int most) {
        int v = int(value);
        if (ImGui::SliderInt(label, &v, least, most, "%d%%", ImGuiSliderFlags_AlwaysClamp)) value = unsigned(v);
    };
    percent("Brightness", s_.brightness, 50, 150);
    percent("Contrast", s_.contrast, 50, 150);
    percent("Gamma (higher: lighter shadows)", s_.gamma, 50, 200);
    percent("Saturation", s_.saturation, 0, 200);
    static constexpr const char* kAids[] = {"Off", "Weak red", "Weak green", "Weak blue"};
    int aid = int(s_.colour_aid);
    if (ImGui::Combo("Colour blindness aid", &aid, kAids, 4)) s_.colour_aid = host::ColourAid(aid);
    if (s_.colour_aid != host::ColourAid::none) percent("The aid's strength", s_.colour_aid_strength, 0, 100);
    if (ImGui::Button("The game's own colours")) {
        s_.brightness = s_.contrast = s_.gamma = s_.saturation = s_.colour_aid_strength = 100;
        s_.colour_aid = host::ColourAid::none;
    }
    ImGui::TreePop();
}

void Menu::one_press() {
    ImGui::SeparatorText("In one press");
    const auto set = [this](PicturePreset preset) {
        set_picture_preset(s_, preset);
        render_changed();
    };
    if (ImGui::Button("Light")) set(PicturePreset::light);
    ImGui::SameLine();
    if (ImGui::Button("Balanced")) set(PicturePreset::balanced);
    ImGui::SameLine();
    if (ImGui::Button("Best")) set(PicturePreset::best);
    ImGui::SameLine();
    if (ImGui::Button("Least delay")) {
        least_delay(s_);
#if !defined(QILIN_MENU_HANDHELD)
        if (display_.fullscreen()) {  // (the mode depends on vsync)
            display_.set_picture(picture_of(s_));
            display_.set_fullscreen(true);
        }
#endif
    }
    ImGui::TextDisabled("Light for a weak graphics card, Best for a strong one: they set the resolution, the texture filtering, SMAA and FSR. Least delay turns vsync off: the picture may tear.");
}

void Menu::picture_page() {
    bool original = bool(s_.enhanced_display);
    if (ImGui::Checkbox("Original", &original)) {
        set_original_display(s_, original);
        render_changed();
        // (Original sets the game's frame rate to its own, and unticking it puts the player's back: the game told, as the
        // Performance page tells it. It went on at the frame rate it had.)
        if (hooks_.game_frame_rate_changed) hooks_.game_frame_rate_changed(s_.game_frame_rate);
    }
    if (original) {
        ImGui::TextWrapped("Resume the game to compare. Untick Original to use your display settings.");
        return;
    }
#if !defined(QILIN_MENU_HANDHELD)  // iPadOS and Android: the whole screen, always
    ImGui::SeparatorText("Window");
    bool full = qilin::host::steam_game_mode() ? s_.fullscreen : display_.fullscreen();
    if (ImGui::Checkbox("Full screen (F11 or Alt+Enter)", &full)) {
        if (!qilin::host::steam_game_mode()) display_.set_fullscreen(full);  // (there for the desktop only: a window would be blurred)
        s_.fullscreen = full;
    }
    {
        const std::string current = s_.monitor.empty() ? "The main display" : s_.monitor;
        if (ImGui::BeginCombo("Display", current.c_str())) {
            if (ImGui::Selectable("The main display", s_.monitor.empty())) {
                s_.monitor.clear();
                display_.move_to("");
            }
            const std::vector<std::string> names = display_.monitors();
            for (size_t i = 0; i < names.size(); ++i) {
                ImGui::PushID(int(i));
                if (::ImGui::Selectable(names[i].c_str(), names[i] == s_.monitor)) {
                    s_.monitor = names[i];
                    display_.move_to(names[i]);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
#endif

    one_press();

    ImGui::SeparatorText("Shape");
    {
        // The picture's shape (settings.hpp): the 3D widened to it by the renderer, not stretched.
        static const char* const kAspectNames[] = {"4:3", "16:9", "16:10", "21:9", "32:9", "auto"};
        static const char* const kAspects[] = {"4:3 (the game's)", "16:9 widescreen", "16:10", "21:9 ultrawide", "32:9 super ultrawide",
                                               "Auto (the screen's shape)"};
        int aspect = 0;
        for (int i = 0; i < 6; ++i)
            if (s_.aspect_ratio == kAspectNames[i]) aspect = i;
        // (A game without a widened projection stays 4:3 whatever is chosen: shown, not offered.)
        ImGui::BeginDisabled(!hooks_.widescreen_supported);
        if (ImGui::Combo("Aspect ratio", &aspect, kAspects, 6)) s_.aspect_ratio = kAspectNames[aspect], render_changed();
        if (hooks_.widescreen_supported) ImGui::TextDisabled("Wider: the streets seen wider, not stretched.");
        else ImGui::TextDisabled("This game stays 4:3: widescreen isn't supported for it yet.");
        static const char* const kHudNames[] = {"middle", "edges", "stretched"};
        static const char* const kHuds[] = {"In the middle 4:3 (as on a 4:3 TV)", "At the screen's edges", "Stretched (as the game draws it)"};
        int hud = 0;
        for (int i = 0; i < 3; ++i)
            if (s_.hud == kHudNames[i]) hud = i;
        if (ImGui::Combo("HUD (wider than 4:3)", &hud, kHuds, 3)) s_.hud = kHudNames[hud], render_changed();
        ImGui::EndDisabled();
        static const char* const kPlacement[] = {"Original", "Custom"};
        int placement = s_.hud_placement == "custom" ? 1 : 0;
        if (ImGui::Combo("HUD placement", &placement, kPlacement, 2)) s_.hud_placement = placement ? "custom" : "original", render_changed();
        if (s_.hud_placement == "custom") {
            int x = int(s_.hud_inset_x), y = int(s_.hud_inset_y);
            if (ImGui::SliderInt("Horizontal inset", &x, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_x = unsigned(x), render_changed();
            if (ImGui::SliderInt("Vertical inset", &y, 0, 25, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.hud_inset_y = unsigned(y), render_changed();
        }
        if (ImGui::Button("HUD back to the original")) s_.hud_placement = "original", s_.hud_inset_x = s_.hud_inset_y = 0, render_changed();
    }

    ImGui::SeparatorText("Picture");
    {
        static const char* const kScales[] = {"The window's (as many times as it holds)", "1x (the game's own, 640 by 448)", "2x (1280 by 896)",
                                              "3x (1920 by 1344)", "4x (2560 by 1792)"};
        int at = int(std::min(s_.render_resolution, 4u));
        if (ImGui::Combo("Render resolution", &at, kScales, 5)) s_.render_resolution = unsigned(at), render_changed();
        ImGui::TextDisabled("Sharper edges and detail; each step asks a lot more of the graphics card.");
    }
    int mode = int(s_.scaling);
    ImGui::RadioButton("Whole multiples (sharpest)", &mode, int(host::Scaling::integer));
    ImGui::SameLine();
    ImGui::RadioButton("Fit", &mode, int(host::Scaling::fit));
    ImGui::SameLine();
    ImGui::RadioButton("Fill the window", &mode, int(host::Scaling::stretch));
    s_.scaling = host::Scaling(mode);
    {
        static const char* const kDistances[] = {"1x (original)", "2x", "4x", "8x", "16x"};
        int distance = std::countr_zero(s_.draw_distance);
        if (ImGui::Combo("Draw distance", &distance, kDistances, 5)) s_.draw_distance = 1u << distance, render_changed();
        static const char* const kAniso[] = {"Off (the game's own)", "2x", "4x", "8x", "16x"};
        int at = std::countr_zero(s_.anisotropy);
        if (ImGui::Combo("Anisotropic filtering", &at, kAniso, 5)) s_.anisotropy = 1u << at, render_changed();
        ImGui::SameLine();
        ImGui::TextDisabled("(sharper roads at a slant)");
    }
    ImGui::Checkbox("SMAA anti-aliasing", &s_.smaa);
    ImGui::SameLine();
    ImGui::TextDisabled("(smooths jagged edges)");
    ImGui::BeginDisabled(!display_.fsr_available());
    ImGui::Checkbox("AMD FSR 1 upscaling", &s_.fsr);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(!display_.fsr_available()              ? "(this graphics device has no compute shaders)"
                        : s_.scaling == host::Scaling::integer ? "(not at whole multiples)"
                                                               : "(where the picture is shown larger than it's drawn)");
    if (s_.fsr) {
        int sharp = int(s_.sharpness);
        if (ImGui::SliderInt("FSR sharpness", &sharp, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.sharpness = unsigned(sharp);
    }
    int look = int(s_.look);
    ImGui::RadioButton("Plain", &look, int(host::Look::plain));
    ImGui::SameLine();
    ImGui::RadioButton("CRT television", &look, int(host::Look::crt));
    s_.look = host::Look(look);
    if (s_.look == host::Look::crt) {
        int scan = int(s_.scanlines), mask = int(s_.mask);
        if (ImGui::SliderInt("Scanlines", &scan, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.scanlines = unsigned(scan);
        if (ImGui::SliderInt("Phosphor stripes", &mask, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.mask = unsigned(mask);
    } else {
        ImGui::Checkbox("Smooth", &s_.smooth);
    }
    picture_colours();
    if (ImGui::Button("Look at the picture")) peek_ = true;
    ImGui::SameLine();
    ImGui::TextDisabled(finger_menu_ ? "(touch the screen to come back)" : "(any key or button comes back)");
    {
        int size = int(s_.menu_size);
        if (ImGui::SliderInt("Menu size", &size, int(Settings::kMenuSizeLeast), int(Settings::kMenuSizeMost), "%d%%", ImGuiSliderFlags_AlwaysClamp))
            s_.menu_size = unsigned(size);
    }
#if defined(QILIN_MENU_HANDHELD)
    constexpr const char* kPicture = "Every setting of this page goes back to its default, but the graphics device.";
#else
    constexpr const char* kPicture = "Every setting of this page goes back to its default, but the window, the display and the graphics device.";
#endif
    if (asked(static_cast<SDL_Window*>(display_.sdl_window()), "Picture settings back to the defaults", kPicture, "Keep mine", "Back to the defaults")) {
        default_picture(s_);
        render_changed();
    }

    ImGui::SeparatorText("Texture packs");
    // The two ticks reach the GS renderer at once through render_changed, as the other Picture settings do; Reload reads
    // textures/load again (Hooks::reload_texture_packs), offered only where the game gives that hook.
    if (ImGui::Checkbox("Texture packs", &s_.texture_packs)) render_changed();
    ImGui::SameLine();
    ImGui::BeginDisabled(!hooks_.reload_texture_packs || !s_.texture_packs);
    if (ImGui::Button("Reload") && hooks_.reload_texture_packs) hooks_.reload_texture_packs();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox("Save the textures drawn", &s_.dump_textures)) render_changed();
    ImGui::TextDisabled("(replacements from textures/load, the textures drawn saved once to textures/dump, in the data folder: "
                        "<width>x<height>_<hash>.png)");

    ImGui::SeparatorText("Graphics device");
    const std::string chosen = s_.gpu.empty() ? "The best one" : s_.gpu;
    if (ImGui::BeginCombo("Device", chosen.c_str())) {
        if (ImGui::Selectable("The best one", s_.gpu.empty())) s_.gpu.clear();
        for (const std::string& name : display_.gpu().usable)
            if (::ImGui::Selectable(name.c_str(), name == s_.gpu)) s_.gpu = name;
        ImGui::EndCombo();
    }
    ImGui::TextDisabled("In use: %s. A change takes effect the next time the game starts.", display_.device_name().c_str());
    const auto& usable = display_.gpu().usable;
    if (display_.gpu().software())
        ImGui::TextWrapped("The picture is drawn by the processor, which is slow: no graphics card with a working driver was found. "
                           "Install your graphics card's driver, then start the game again.");
    else if (!s_.gpu.empty() && std::find(usable.begin(), usable.end(), s_.gpu) == usable.end())
        ImGui::TextWrapped("%s isn't there now, or its driver has no Vulkan 1.3 the game can use: the best one is used.", s_.gpu.c_str());
}

void Menu::performance_page() {
    ImGui::SeparatorText("Frame rate");
    {
        // (Under Original, the frame rates are the game's own, and the player's come back when it's unticked: a change
        // made here meanwhile would be lost, so none is offered.)
        const bool original = bool(s_.enhanced_display);
        if (original) ImGui::TextDisabled("Original is ticked on the Picture page: the game's own frame rates.");
        ImGui::BeginDisabled(original);
        static const char* const kRates[] = {"Original (59.94 frames a second, an NTSC console's)", "The display's (a display near 60 Hz)"};
        int rate = s_.frame_rate == kFrameRateDisplay ? 1 : 0;
        if (ImGui::Combo("Frame rate", &rate, kRates, 2)) s_.frame_rate = rate ? kFrameRateDisplay : kFrameRateOriginal;
        ImGui::TextDisabled(s_.frame_rate != kFrameRateDisplay ? "(the console's own pace)"
                            : display_paced_hz(s_.frame_rate, display_.refresh_hz()) > 0.0
                                ? "(no judder on a 60 Hz display; the game runs 0.1%% faster)"
                                : "(this display isn't near 60 Hz: the console's own pace is kept)");
        static const char* const kGameRates[] = {"Original (30 while driving, 60 in the menus)", "60 (driving too)"};
        int game_rate = s_.game_frame_rate == kGameFrameRate60 ? 1 : 0;
        if (ImGui::Combo("Game's frame rate", &game_rate, kGameRates, 2)) {
            s_.game_frame_rate = game_rate ? kGameFrameRate60 : kGameFrameRateOriginal;
            if (hooks_.game_frame_rate_changed) hooks_.game_frame_rate_changed(s_.game_frame_rate);
        }
        ImGui::TextDisabled(!hooks_.game_frame_rate_supported ? "(Tokyo Bus Guide 2 only: this game steps a fixed amount a picture)"
                            : s_.game_frame_rate == kGameFrameRate60 ? "(the game's own timing follows; a slower PC keeps the game's speed)"
                                                                     : "(the game's own)");
        ImGui::EndDisabled();
    }
    ImGui::SeparatorText("Latency");
    [[maybe_unused]] const bool was_vsync = s_.vsync;
    ImGui::Checkbox("Vsync (off: the lowest latency, may tear)", &s_.vsync);
    ImGui::BeginDisabled(!s_.vsync);
    ImGui::Checkbox("Low latency (with vsync: at most one frame waiting)", &s_.low_latency);
    ImGui::EndDisabled();
#if !defined(QILIN_MENU_HANDHELD)  // iPadOS and Android: the display's own refresh, no modes to choose
    const bool was_match = s_.match_refresh, was_vrr = s_.variable_refresh;
    ImGui::Checkbox("Fullscreen at a multiple of 60 Hz (120 Hz on a 144 Hz monitor)", &s_.match_refresh);
    ImGui::Checkbox("Variable refresh (G-Sync, FreeSync: on in the driver too)", &s_.variable_refresh);
    // (Vsync too: without it full screen keeps the desktop's mode, so turned on it stayed at 144 Hz with uneven frames
    // until full screen was left and entered again.)
    if ((was_match != s_.match_refresh || was_vrr != s_.variable_refresh || was_vsync != s_.vsync) && display_.fullscreen()) {
        display_.set_picture(picture_of(s_));
        display_.set_fullscreen(true);  // the mode for the new choice
    }
    if (!display_.mode_note().empty()) ImGui::TextWrapped("%s", display_.mode_note().c_str());
#endif
#if defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Ease off when the device is hot or saves its battery", &s_.ease_off);
#endif
    ImGui::SeparatorText("Measuring");
#if defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Frame rate and frame-time graph", &s_.performance_overlay);
#else
    ImGui::Checkbox("Frame rate and frame-time graph (F3)", &s_.performance_overlay);
#endif
    const host::FrameTimes::Summary ft = display_.frame_times().summary();
    if (ft.frames) ImGui::Text("Now: %.1f fps, 1%% low %.1f, worst %.1f ms", ft.fps, ft.low1_fps, ft.worst_ms);
    if (const double hz = display_.refresh_hz(); hz > 0) ImGui::Text("Display: %.2f Hz", hz);
}

void Menu::play_page() {
    ImGui::SeparatorText("Controllers");
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (n == 0)
        ImGui::TextDisabled(touch_device_ ? "None connected: touch the screen in the game to play with the controls drawn on it."
                                          : "None connected: the keyboard plays the DualShock 2.");
    for (int i = 0; i < n; ++i) {
        const char* name = SDL_GetGamepadNameForID(ids[i]);
        ImGui::BulletText("%s", name ? name : "A controller");
    }
    SDL_free(ids);
    if (n > 1) ImGui::TextDisabled("Every controller connected plays, as one DualShock 2.");
    if (ImGui::IsWindowAppearing() || SDL_GetTicks() - refused_asked_ >= 2000) refused_pads_ = display_.refused_controllers(), refused_asked_ = SDL_GetTicks();
    for (const std::string& name : refused_pads_)
        ImGui::TextWrapped("%s is connected, but this account may not read it: the steam-devices package has the rules that allow it.", name.c_str());
    ImGui::Checkbox("Rumble", &s_.rumble);
    ImGui::BeginDisabled(!s_.rumble);
    {
        int strength = int(s_.rumble_strength);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
        if (ImGui::SliderInt("Strength", &strength, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.rumble_strength = unsigned(strength);
        ImGui::SameLine();
        if (ImGui::Button("Try it")) rumble_until_ = SDL_GetTicks() + 700;
    }
    ImGui::EndDisabled();
    {
        int zone = int(s_.stick_deadzone);
        if (ImGui::SliderInt("Stick dead zone", &zone, 0, 50, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
            s_.stick_deadzone = unsigned(zone);
            display_.set_stick_deadzone(s_.stick_deadzone);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("(how far a stick moves before it steers)");
        int play = int(s_.trigger_deadzone);
        if (ImGui::SliderInt("Trigger dead zone", &play, 0, 50, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.trigger_deadzone = unsigned(play), controls_changed_ = true;
        ImGui::SameLine();
        ImGui::TextDisabled("(more for a trigger that doesn't come back all the way)");
    }
    steering_settings();
    test_controllers();
    touch_settings();
    ImGui::SeparatorText("The DualShock 2's controls (a controller's sticks are its sticks)");
    if (ImGui::BeginTable("bindings", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Button", ImGuiTableColumnFlags_WidthStretch, 0.28f);
        ImGui::TableSetupColumn("Pressed by (click one to remove it)", ImGuiTableColumnFlags_WidthStretch, 0.57f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.15f);
        ImGui::TableHeadersRow();
        const ControlJobs jobs = hooks_.control_jobs ? hooks_.control_jobs() : ControlJobs{};
        const Settings defaults = default_settings();
        for (unsigned c = 0; c < kControlCount; ++c) {
            ImGui::PushID(int(c));
            if (c == kButtonCount) {  // the stick directions, for keys
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("Keys for the sticks");
                ImGui::TableNextColumn();
                ImGui::TableNextColumn();
            }
            if (c == kCtlMute) {  // the program's own
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("The program's own");
                ImGui::TableNextColumn();
                ImGui::TableNextColumn();
            }
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(control_label(Control(c)));
            if (jobs[c].drive) ImGui::TextDisabled("%s", qilin::text::say(jobs[c].drive).c_str());
            if (jobs[c].menu) ImGui::TextDisabled("%s (in the game's menus)", qilin::text::say(jobs[c].menu).c_str());
            ImGui::TableNextColumn();
            if (capture_ == int(c)) {
                const uint64_t left = capture_until_ > SDL_GetTicks() ? (capture_until_ - SDL_GetTicks() + 999) / 1000 : 0;
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "Press a key, a pad button or click... (Esc: cancel, %u s)",
                                   unsigned(left));
            } else {
                auto& list = s_.controls[c];
                if (list.empty()) ImGui::TextDisabled("unused");
                for (size_t i = 0; i < list.size(); ++i) {
                    ImGui::PushID(int(i));
                    if (i) ImGui::SameLine();
                    if (small_button(binding_label(list[i]).c_str())) {
                        list.erase(list.begin() + std::ptrdiff_t(i));
                        controls_changed_ = true;
                        note_.clear();
                        ImGui::PopID();
                        break;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(capture_ >= 0);
            if (small_button("Add")) {
                begin_capture(int(c));
            }
            if (s_.controls[c] != defaults.controls[c]) {
                ImGui::SameLine();
                if (small_button("Default")) default_control(s_, Control(c)), controls_changed_ = true, note_.clear();
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!note_.empty()) ImGui::TextUnformatted(note_.c_str());
    if (asked(static_cast<SDL_Window*>(display_.sdl_window()), "Back to the default controls", "Every key and button set here goes back to its default.", "Keep mine", "Back to the defaults")) {
        s_.controls = default_settings().controls;
        controls_changed_ = true;
        note_.clear();
    }
    ImGui::TextDisabled("The face buttons are where they sit on the DualShock (cross is an Xbox pad's A). The pressure-sensitive buttons "
                        "are pressed all the way by a button or a key, and part way by the pull of LT and RT.");
    ImGui::TextDisabled(hooks_.tbg2 ? "LT and RT are the brake L1 and the accelerator R1 by default." : "LT and RT are the brake L2 and the accelerator R2 by default.");
    ImGui::TextDisabled("%s", kKeys);

    ImGui::SeparatorText("Sound");
    int volume = int(s_.volume);
    if (ImGui::SliderInt("Volume", &volume, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) s_.volume = unsigned(volume);
    ImGui::Checkbox("Mute", &s_.muted);
    ImGui::SameLine();
    ImGui::TextDisabled("(\"Mute the sound\" above can have a key or a button)");
    ImGui::Checkbox("Stereo", &s_.stereo);
    ImGui::SameLine();
    ImGui::TextDisabled("(off: mono)");
    ImGui::SliderInt("Balance (left, right)", &s_.balance, -100, 100, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox("Night mode (quiet things louder, loud ones held down)", &s_.night_mode);
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Mute when another window has the keyboard", &s_.mute_unfocused);
#endif
    {
        // (The devices listed when the menu first shows them: asking the system each frame is slow.)
        static std::vector<std::string> devices = qilin::host::AudioOut::playback_devices();
        const std::string shown = s_.sound_device.empty() ? "The system's default" : s_.sound_device;
        if (ImGui::BeginCombo("Sound device", shown.c_str())) {
            if (ImGui::Selectable("The system's default", s_.sound_device.empty())) s_.sound_device.clear();
            for (const std::string& name : devices)
                if (::ImGui::Selectable(name.c_str(), name == s_.sound_device)) s_.sound_device = name;
            ImGui::EndCombo();
        }
    }

    ImGui::SeparatorText("Save recovery");
    ImGui::TextWrapped("The memory card is copied before the game first changes it each time it runs; the five latest copies are "
                       "kept, and the last one of each of the seven days before. Restoring one restarts the game; the present card is kept as a copy first, so a restore can be undone.");
    if (ImGui::TreeNode("Previous saves")) {
        // (The button drawn every frame, the first included: it isn't cut short by the first load.)
        if (ImGui::Button("Refresh previous saves") || !history_loaded_) ask_saves(true), history_loaded_ = true;
        if (save_history_.empty()) ImGui::TextDisabled("No previous saves yet.");
        for (size_t i = 0; i < save_history_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::TextWrapped("%s", save_history_[i].label.c_str());
            ImGui::SameLine();
            if (ImGui::Button("Restore and restart")) {
                if (!qilin::host::steam_game_mode()) s_.fullscreen = display_.fullscreen();
                qilin::host::file_writer().wait();  // (an earlier save can't land after this one)
                if (!save_settings(folder_, s_)) restore_note_ = "The settings couldn't be saved: the restore wasn't asked for.";
                else if (request_save_restore(folder_, save_history_[i].dir, restore_note_)) {
                    restore_pending_ = true, ++saves_asked_;  // (an answer on its way is about before)
                    restart_program(folder_, restore_note_);  // (returns only if it can't: the note says so)
                }
            }
            ImGui::PopID();
        }
        ImGui::TreePop();
    }
    if (restore_pending_) {
        ImGui::TextUnformatted("A save restore is queued for the next start.");
        if (ImGui::Button("Cancel queued restore") && cancel_save_restore(folder_, restore_note_))
            restore_pending_ = false, ++saves_asked_;
    }
    if (!restore_note_.empty()) ImGui::TextWrapped("%s", restore_note_.c_str());

    ImGui::SeparatorText("The console's clock (from the next start)");
    int zone = s_.time_zone;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.0f);
    constexpr const char* kZone = "Time zone (minutes from UTC)";
    if (::ImGui::InputInt(ImGui::named(kZone, ImGui::give_way(kZone)).c_str(), &zone, 15, 60)) s_.time_zone = std::clamp(zone, -720, 840);
    ImGui::TextDisabled("540: Japan (a Japanese console's), 0: London, -300: New York.");

    qilin::text::language_list(s_.menu_language);
    ImGui::SeparatorText("Pause by itself");
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::Checkbox("Pause when another window has the focus", &s_.pause_unfocused);
    if (kSleepPauses) ImGui::Checkbox("Pause when the computer sleeps", &s_.pause_asleep);
#elif !defined(QILIN_IOS)  // (iPadOS holds an app out of the front by itself)
    ImGui::Checkbox("Pause when another app is in front", &s_.pause_unfocused);  // (split screen, the notifications, a call's screen)
#endif
    ImGui::Checkbox("Pause when a playing controller is disconnected", &s_.pause_on_disconnect);

    ImGui::SeparatorText("About");
    if (ImGui::Button("Copy details for a report"))
        about_note_ = SDL_SetClipboardText(report_details().c_str()) ? "Copied: paste it into the report." : std::string("It couldn't be copied: ") + SDL_GetError();
    ImGui::SameLine();
    if (ImGui::Button("Save a screenshot")) screenshot();
#if !defined(QILIN_MENU_HANDHELD)
    ImGui::SameLine();
    if (ImGui::Button("Open the data folder")) open_data_folder();
#endif
    if (!about_note_.empty()) ImGui::TextWrapped("%s", about_note_.c_str());
#if defined(QILIN_MENU_HANDHELD)
    ImGui::TextWrapped("%s, Tokyo Bus Guide QilinRecomp %s: a static recompilation, the game's own code compiled for this device.",
                       title_.c_str(), TOKYOBUS_VERSION);
#else
    ImGui::TextWrapped("%s, Tokyo Bus Guide QilinRecomp %s: a static recompilation, the game's own code compiled for this computer.",
                       title_.c_str(), TOKYOBUS_VERSION);
#endif
    ImGui::TextWrapped("Graphics: Vulkan. Window, sound and input: SDL3 (zlib). Menu: Dear ImGui (MIT). SMAA (MIT, Jimenez et al.). "
                       "AMD FidelityFX FSR 1 (MIT).");
    ImGui::TextWrapped("Settings file: %s", qilin::utf8_path(host::plain_folder(settings_file(folder_))).c_str());
    ImGui::TextWrapped("Data folder (saves, captures, texture packs): %s", qilin::utf8_path(host::plain_folder(folder_)).c_str());
}

}  // namespace tokyobus
