// The settings menu's pages drawn (nowhere: no window, no graphics card) in its five languages at a
// phone's, a tablet's and a computer's size: no row wider than the window, no window past the screen's
// edge or under a phone's cutout. A failure names the size, the language and the page. Built twice:
// tokyobus_menu_layout_phone_test has QILIN_MENU_HANDHELD, a phone's or tablet's pages.
// Steam's game mode, as the test wants it (the real one asks a Linux session's environment).
#include "qilin/host/game_mode.hpp"
namespace qilin::host {
static bool g_game_mode = false;
static int g_full_asked = 0;  // Display::set_fullscreen's calls
inline bool test_game_mode() { return g_game_mode; }
}  // namespace qilin::host
#define steam_game_mode test_game_mode
#include "../src/menu.cpp"
#include "../src/menu_wheel.cpp"

#include <cmath>
#include <cstring>
#include <functional>
#include <utility>
#include <memory>

#include <imgui_internal.h>

// The host's display, as far as the menu asks it.
namespace qilin::host {
struct Display::Impl {
    Gpu gpu;
    FrameTimes times;
    std::string note = "fullscreen at 3840x2160 120.00 Hz: the desktop's 144.00 Hz isn't a multiple of 60 Hz (frames would be uneven)";
    std::string name = "NVIDIA GeForce RTX 4070 SUPER";
};
Display::Display(const Options&) : impl_(std::make_unique<Impl>()) {}
Display::~Display() = default;
void Display::set_overlay(std::function<void(VkCommandBuffer)>) {}
void Display::set_event_hook(std::function<bool(const void*)>) {}
void* Display::sdl_window() const { return nullptr; }
Gpu& Display::gpu() { return impl_->gpu; }
VkFormat Display::swap_format() const { return VK_FORMAT_UNDEFINED; }
uint32_t Display::swap_image_count() const { return 3; }
const FrameTimes& Display::frame_times() const { return impl_->times; }
const std::string& Display::mode_note() const { return impl_->note; }
const std::string& Display::device_name() const { return impl_->name; }
uint32_t Display::buttons_for_binding() const { return 0; }
Display::PadState Display::pad_state(unsigned) const { return {}; }
std::vector<std::string> Display::refused_controllers() const { return {"Nintendo Switch Pro Controller"}; }
void Display::set_stick_deadzone(unsigned) {}
bool Display::focused() const { return true; }
bool Display::cursor_hidden() const { return false; }
bool Display::fsr_available() const { return true; }
double Display::refresh_rate() const { return 144.0; }
std::vector<std::string> Display::monitors() const { return {"DELL U2723QE", "LG TV"}; }
void Display::move_to(const std::string&) {}
bool Display::fullscreen() const { return true; }
void Display::set_fullscreen(bool) { ++g_full_asked; }
void Display::set_picture(const Picture&) {}
VkPipelineCache Display::pipeline_cache() const { return VK_NULL_HANDLE; }
std::vector<Display::Controller> Display::controllers() const {
    Controller c;
    c.name = "PlayStation DualSense Wireless Controller", c.player = 0, c.buttons = 0x7FFFFF, c.lx = 0.5f, c.rt = 1, c.battery = 80, c.charging = true;
    return {c, c};
}
}  // namespace qilin::host

namespace tokyobus {

struct Screen {
    const char* name;
    float w, h;  // what the system leaves free (a phone's cutout taken off)
    float dpi;
};

struct MenuLayoutTest {
    int failures = 0, drawn = 0;

    void run(const Screen& screen, unsigned language) {
        Settings s = default_settings();
        s.menu_language = language;
        qilin::host::Display display({});
        std::mutex queue;
        WheelInput wheel(s.wheel);
        Menu::Hooks hooks;
        hooks.wheel = &wheel, hooks.tbg2 = true, hooks.game_frame_rate_supported = true;
        hooks.reload_texture_packs = [] {};
        hooks.control_jobs = [] {
            ControlJobs jobs{};
            jobs.fill({"Another view (the other way round)", "Back"});
            return jobs;
        };
        Menu menu(display, s, "C:/Users/Player/Saved Games/Tokyo Bus Guide", queue, "Tokyo Bus Guide 2", hooks);
        qilin::text::choose_language(language);  // (without a window the menu doesn't)
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        io.DisplaySize = ImVec2(screen.w, screen.h);
        menu.dpi_ = screen.dpi, menu.sized_ = s.menu_size;
        scale_style(screen.dpi, s.menu_size);
        menu.open_ = menu.history_loaded_ = true;
#if defined(QILIN_MENU_HANDHELD)
        menu.finger_menu_ = true;
        scale_style(screen.dpi, s.menu_size, true);
#endif
        menu.save_history_ = {{{}, "Memory card / 2026-12-24 18:03:22 (1 of 2)"}, {{}, "Memory card / 2026-12-24 17:55:01 (2 of 2)"}};
        menu.note_ = "Pad paddle P1 moved here from L3 (left stick, pressed).";
        menu.about_note_ = "Copied: paste it into the report.";

        // A few frames (a window's size settles over two), then every window's.
        const auto page = [&](const char* name, const std::function<void()>& before, void (Menu::*draw)() = &Menu::draw_menu) {
            for (int frame = 0; frame < 6; ++frame) {
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                if (frame == 1 && before) before();
                (menu.*draw)();
                ::ImGui::Render();
                // (Every frame, and by itself: not a number compares as fitting.)
                for (const ImGuiWindow* w : ::ImGui::GetCurrentContext()->Windows) {
                    const ImGuiWindowTempData& d = w->DC;
                    for (const float v : {d.CursorStartPos.x, d.CursorStartPos.y, d.CursorMaxPos.x, d.CursorMaxPos.y, d.IdealMaxPos.x, d.IdealMaxPos.y})
                        if (!std::isfinite(v)) std::printf("FAIL %s, %s: %s, frame %d: a place that is no number\n", screen.name, name, w->Name, frame), ++failures;
                }
                if (auto* textures = ::ImGui::GetDrawData()->Textures)
                    for (ImTextureData* t : *textures)
                        if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
            }
            ++drawn;
            const auto fail = [&](const ImGuiWindow& w, const char* what, float is, float room) {
                std::printf("FAIL %s, %s, %s: %s %s (%.0f of %.0f)\n", screen.name, qilin::text::kLanguages[language - 1].name, name, w.Name, what, double(is), double(room));
                ++failures;
            };
            for (const ImGuiWindow* w : ::ImGui::GetCurrentContext()->Windows) {
                if (!w->Active || w->Hidden) continue;
                if (w->ContentSize.x > w->WorkRect.GetWidth() + 1) fail(*w, "has a row wider than it", w->ContentSize.x, w->WorkRect.GetWidth());
                if (w->Flags & ImGuiWindowFlags_ChildWindow || w->Size.x < 60) continue;
                if (w->Pos.x < -0.5f || w->Pos.x + w->Size.x > screen.w + 0.5f) fail(*w, "is past the screen's side", w->Pos.x + w->Size.x, screen.w);
                if (w->Pos.y < -0.5f || w->Pos.y + w->Size.y > screen.h + 0.5f) fail(*w, "is past the screen's top or foot", w->Pos.y + w->Size.y, screen.h);
            }
        };
        const auto tab = [](int index) {
            return [index] {
                auto& bars = ::ImGui::GetCurrentContext()->TabBars;
                for (int b = 0; b < bars.GetMapSize(); ++b)
                    if (auto* bar = bars.TryGetMapData(b); bar && index < bar->Tabs.Size) ::ImGui::TabBarQueueFocus(bar, &bar->Tabs[index]);
            };
        };
        // Pressed as by a click: `label` on the menu, or on page `index`.
        const auto press = [](const char* label) {
            return [label] { ::ImGui::ActivateItemByID(::ImGui::FindWindowByName("Settings")->GetID(qilin::widgets::named(label).c_str())); };
        };
        const auto press_on = [](int index, const char* label) {
            return [index, label] {
                auto& bars = ::ImGui::GetCurrentContext()->TabBars;
                for (int b = 0; b < bars.GetMapSize(); ++b)
                    if (auto* bar = bars.TryGetMapData(b); bar && index < bar->Tabs.Size)
                        ::ImGui::ActivateItemByID(ImHashStr(qilin::widgets::named(label).c_str(), 0, bar->Tabs[index].ID));
            };
        };
        const auto asked = [&](const char* what) {
            if (::ImGui::GetCurrentContext()->OpenPopupStack.Size != 1) std::printf("FAIL the question didn't open: %s\n", what), ++failures;
            ::ImGui::ClosePopupToLevel(0, false);
        };
        page("the hint", {}, &Menu::draw_hint);
        menu.notify("tokyobus.ini: 2 lines didn't read and went back to the default (the old file is tokyobus.ini.bad):\n  line 3: vsync is true or false\n  Settings changes won't be saved this run.", 60000);
        page("a notice", {}, &Menu::draw_banner);
        menu.notify("Drag each control to where you want it. Touch between them when you are done.", 60000);
        page("the controls being moved", {}, &Menu::draw_banner);
        {   // The pause's note and a notice stand beside each other: neither takes the other away, whichever came first.
            const bool was = std::exchange(menu.ok_, true);
            const auto shows = [&](const std::string& want, const char* what) {
                if (menu.foot_words() != want) std::printf("FAIL %s: %s\n", what, menu.foot_words().c_str()), ++failures;
            };
            const std::string notice = "The capture couldn't be written to C:/Users/Player/Saved Games/Tokyo Bus Guide/captures/1.zip";
            menu.banner_until_ = 0;
            for (const char* const note : {"Paused: another app is in front. Touch the picture to go on.", "Paused: another window is in front.",
                                           "Paused: waiting for the disc image's drive."}) {
                menu.pause_note(note);
                shows(note, "the pause's note alone");
                page("the pause's note", {}, &Menu::draw_banner);
                menu.notify(notice, 60000);
                shows(notice + "\n" + note, "a notice while the game is held");
                page("the pause's note and a notice", {}, &Menu::draw_banner);
                menu.pause_note("");
                shows(notice, "a notice stays when the game goes on");
                menu.pause_note(note);
                menu.banner_until_ = 0;
                shows(note, "the pause's note outlasts a notice");
                menu.pause_note("");
                shows("", "nothing is left of either");
            }
            // The picture looked at with the menu out of the way: the disc's question brings it back.
            menu.peek_ = true;
            menu.ask_about_disc();
            if (menu.peek_ || !menu.asks_about_disc()) std::printf("FAIL the disc's question isn't to be seen\n"), ++failures;
            menu.disc_question_ = false;
            menu.ok_ = was;
        }
        page("Picture", {});
        page("Picture, back to the defaults", [] {
            auto& bars = ::ImGui::GetCurrentContext()->TabBars;
            const char* label = "Picture settings back to the defaults";
            for (int b = 0; b < bars.GetMapSize(); ++b)
                if (auto* bar = bars.TryGetMapData(b); bar && bar->Tabs.Size > 0)
                    ::ImGui::ActivateItemByID(ImHashStr(qilin::widgets::named(label).c_str(), 0, ImHashStr(label, 0, bar->Tabs[0].ID)));
        });
        asked("the picture");
        s.look = qilin::host::Look::crt, s.fsr = true, s.hud_placement = "custom", s.gpu = "AMD Radeon RX 9070 XT";
        page("Picture, a television", {});
        page("Picture, its colours", press_on(0, "Colours"));
        s.colour_aid = qilin::host::ColourAid::deutan;
        page("Picture, its colours with the aid", {});
        page("Performance", tab(1));
        page("Play", tab(2));
        s.touch = TouchMode::always;
        s.controls[kCtlCross].clear();  // ("Default" beside it)
        page("Play, the controls on the screen", {});
        s.touch_places[0] = {-40, 30};
        page("Play, the controls moved", {});
        page("Play, the controllers' test", press_on(2, "Test the controllers"));
        s.tilt_steering = true;
        page("Play, the steering and the pedals", press_on(2, "Steering and pedals"));
        page("Play, previous saves", press_on(2, "Previous saves"));
        s.wheel.enabled = true, s.wheel.angle_source = "moza";
        page("Wheel", tab(3));
        s.wheel.combined_pedals = true, s.wheel.tbg2_mode = "pad";
        page("Wheel, combined pedals", {});
        page("Quit?", press("Quit the game"));
        asked("quit");
        menu.disc_question_ = true;
        page("Disc?", {});
        asked("the disc");
        menu.disc_question_ = false;
        ::ImGui::DestroyContext();
    }

    // The menu, just opened, and its question answer the first press of a key or of a controller's button, the question
    // with its first answer, whatever opened it and whatever the mouse did before; what was held as the menu came up
    // presses nothing.
    void first_press() {
        Settings s = default_settings();
        s.menu_language = 1;
        qilin::host::Display display({});
        std::mutex queue;
        WheelInput wheel(s.wheel);
        Menu::Hooks hooks;
        hooks.wheel = &wheel, hooks.tbg2 = true, hooks.game_frame_rate_supported = true;
        hooks.reload_texture_packs = [] {};
        Menu menu(display, s, "C:/Users/Player/Saved Games/Tokyo Bus Guide", queue, "Tokyo Bus Guide 2", hooks);
        qilin::text::choose_language(1);  // (without a window the menu doesn't)
        IMGUI_CHECKVERSION();
        ::ImGui::CreateContext();
        ImGuiIO& io = ::ImGui::GetIO();
        io.IniFilename = nullptr, io.LogFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.DisplaySize = ImVec2(1280, 800);
        menu.dpi_ = 1.0f, menu.sized_ = s.menu_size;
        scale_style(1.0f, s.menu_size);
        menu.open_ = menu.history_loaded_ = true;
#if defined(QILIN_MENU_HANDHELD)
        menu.finger_menu_ = true;
        scale_style(1.0f, s.menu_size, true);
#endif
        menu.save_history_ = {{{}, "Memory card / 2026-12-24 18:03:22 (1 of 2)"}, {{}, "Memory card / 2026-12-24 17:55:01 (2 of 2)"}};
        menu.note_ = "Pad paddle P1 moved here from L3 (left stick, pressed).";
        menu.about_note_ = "Copied: paste it into the report.";

        const ImGuiContext& g = *::ImGui::GetCurrentContext();
        const auto frames = [&](int count) {
            for (; count; --count) {
                io.DeltaTime = 1.0f / 60;
                ::ImGui::NewFrame();
                menu.draw_menu();
                ::ImGui::Render();
                if (auto* textures = ::ImGui::GetDrawData()->Textures)
                    for (ImTextureData* t : *textures)
                        if (t->Status != ImTextureStatus_OK) t->SetTexID(ImTextureID(1)), t->SetStatus(t->Status == ImTextureStatus_WantDestroy ? ImTextureStatus_Destroyed : ImTextureStatus_OK);
            }
        };
        const auto tap = [&](ImGuiKey key) {
            io.AddKeyEvent(key, true), frames(2);
            io.AddKeyEvent(key, false), frames(2);
        };
        const auto click = [&](float x, float y) {
            io.AddMousePosEvent(x, y), frames(2);
            io.AddMouseButtonEvent(0, true), frames(2);
            io.AddMouseButtonEvent(0, false), frames(2);
        };
        const auto visit = [&] {  // as tick() and close() begin and end one
            menu.close_asked_ = menu.quit_ = false;
            ::ImGui::SetWindowFocus(nullptr);
            io.ClearInputKeys(), io.ClearInputMouse();
            menu.focus_next_ = true;
        };
        const char* const kWays[] = {"the mouse", "the mouse, then moved", "the mouse, then clicked beside", "a key"};
        for (const ImGuiKey press : {ImGuiKey_Enter, ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight}) {  // (B: everything stays)
            const auto fail = [&](const char* where, const char* what) { std::printf("FAIL %s, %s: %s\n", where, ::ImGui::GetKeyName(press), what), ++failures; };
            for (int way = 0; way < 4; ++way) {
                visit(), frames(4);
                const ImGuiID quit = ::ImGui::FindWindowByName("Settings")->GetID(qilin::widgets::named("Quit the game").c_str());
                if (way == 3) {
                    for (int k = 0; k < 6 && g.NavId != quit; ++k) tap(k % 3 == 2 ? ImGuiKey_UpArrow : ImGuiKey_RightArrow);
                    if (g.NavId == quit) tap(ImGuiKey_Enter);
                } else {
                    bool found = false;  // (its place on the page's first lines, from the right)
                    for (float y = 14; y < 120 && !found; y += 14)
                        for (float x = 1270; x > 300 && !found; x -= 24) io.AddMousePosEvent(x, y), frames(1), found = g.HoveredId == quit;
                    click(io.MousePos.x, io.MousePos.y);
                }
                frames(3);
                if (g.OpenPopupStack.Size != 1) {
                    fail(kWays[way], "the question isn't there");
                    continue;
                }
                if (way == 1) io.AddMousePosEvent(300, 500), frames(2), io.AddMousePosEvent(320, 510), frames(2);
                if (way == 2) {
                    const ImGuiWindow& w = *g.OpenPopupStack[0].Window;
                    click(w.Pos.x + w.Size.x / 2, w.Pos.y + 4), click(5, 795);
                }
                if (!g.NavCursorVisible) fail(kWays[way], "no answer is highlighted");
                tap(press);
                if (menu.quit_) fail(kWays[way], "the first press quits");
                if (g.OpenPopupStack.Size) fail(kWays[way], "the first press does nothing"), ::ImGui::ClosePopupToLevel(0, false);
            }
            if (press == ImGuiKey_GamepadFaceRight) continue;  // (in the menu itself B takes the highlight away)
            click(640, 790);  // (no highlight, as a mouse leaves it)
            visit(), io.AddKeyEvent(press, true), frames(30);
            if (menu.close_asked_ || menu.quit_ || g.OpenPopupStack.Size) fail("held as the menu opens", "it presses something");
            io.AddKeyEvent(press, false), frames(2);
            if (!g.NavCursorVisible || !g.NavId) fail("the menu opened", "nothing is highlighted");
        }
        ++drawn;
#if !defined(QILIN_MENU_HANDHELD)
        // Steam's game mode: the window is over the whole screen, and the player's own setting is shown, changed and saved.
        const auto wrong = [&](const char* what) { std::printf("FAIL Steam's game mode: %s\n", what), ++failures; };
        const auto box = [&](bool press) {
            for (int k = 0; k < 3; ++k) {
                ::ImGui::NewFrame();
                ::ImGui::Begin("One page", nullptr, ImGuiWindowFlags_NoSavedSettings);
                if (press && !k) ::ImGui::ActivateItemByID(::ImGui::GetID(qilin::widgets::named("Full screen (F11 or Alt+Enter)", qilin::widgets::tick_room()).c_str()));
                menu.picture_page();
                ::ImGui::End();
                ::ImGui::Render();
            }
        };
        menu.folder_ = std::filesystem::temp_directory_path() / "tokyobus_menu_layout_test";
        std::filesystem::create_directories(menu.folder_);
        qilin::host::g_game_mode = true, qilin::host::g_full_asked = 0;
        s.fullscreen = false;
        menu.save();
        if (s.fullscreen) wrong("saving puts the window's full screen in the setting");
        box(true);
        if (!s.fullscreen) wrong("the box doesn't change the setting");
        box(true);
        if (s.fullscreen) wrong("the box doesn't take it back");
        if (qilin::host::g_full_asked) wrong("the box changes the window");
        qilin::host::g_game_mode = false;
        menu.save();
        if (!s.fullscreen) wrong("on the desktop the window's isn't saved");
        qilin::host::file_writer().wait();
        std::error_code gone;
        std::filesystem::remove_all(menu.folder_, gone);
#endif
    }
};

}  // namespace tokyobus

int main() {
    SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");  // (no sound device is asked for)
    using tokyobus::Screen;
#if defined(QILIN_MENU_HANDHELD)
    // A 2400x1080 phone with its cutout at the left, a 4:3 tablet with its bar at the top, a small tablet.
    constexpr Screen kScreens[] = {{"phone", 2280, 1080, 2.75f}, {"tablet", 2048, 1488, 2.0f}, {"small tablet", 1280, 800, 1.33f}};
#else
    // A small window, a handheld computer, a large monitor at 150%.
    constexpr Screen kScreens[] = {{"960x720", 960, 720, 1.0f}, {"1280x800", 1280, 800, 1.0f}, {"4K", 3840, 2160, 1.5f}};
#endif
    tokyobus::MenuLayoutTest test;
    for (const Screen& screen : kScreens)
        for (unsigned language = 1; language <= qilin::text::kLanguages.size(); ++language) test.run(screen, language);
    test.first_press();
    std::printf("%s: %d pages drawn\n", test.failures ? "FAILED" : "ok", test.drawn);
    return test.failures ? 1 : 0;
}
