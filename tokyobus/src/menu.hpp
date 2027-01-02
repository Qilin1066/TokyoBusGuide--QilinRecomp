// The settings menu over the game, as the other Qilin recomps have it: F1 or Escape (a controller: Back and Start
// together, which alone are SELECT and START) open and close it. It has Picture, Performance and Play pages, and Close
// and Quit top right; while it's open the game is paused (pause.hpp), and closing it saves the settings (settings.hpp).
// A hint says how to open it for the first seconds of a run. F3 shows the frame times and their graph; F9 captures the
// next frames for a report.
//
// Controls are set by pressing them: Add on a DualShock 2 control's row, then the key, the pad's button or a click.
// The picture's own settings (the display's: scaling, smoothing, SMAA, FSR, the CRT look, vsync) show at once (Look
// at the picture hides the menu until any key or button); the renderer's (anisotropy, texture packs) reach it through
// Hooks::render_changed; the render resolution, the aspect ratio, the graphics device and the sound device wait for
// the next start.
//
// The menu doesn't know the GS renderer: it draws with Dear ImGui (MIT; its SDL3 backend for input, its Vulkan backend
// for drawing) over the picture the display shows (display.hpp's overlay, inside the window's presentation, after the
// game's frame), and tells the rest of the program what changed through Hooks. Everything here runs on the main thread.
// Runtime code: no std::format.
#pragma once

#include "qilin/host/menu_shortcut.hpp"
#include "qilin/host/menu_preview_input.hpp"

#include "pad_wheel_sdl.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <vector>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>

#include "control_jobs.hpp"
#include "qilin/host/display.hpp"
#include "save_history.hpp"
#include "settings.hpp"
#include "menu_touch.hpp"
#include "touch_controls.hpp"

// A phone or tablet: the menu without what only a computer has (a window, screens to choose, F keys).
// Defined by hand too, to draw that menu in a test (menu_layout_test.cpp).
#if (defined(QILIN_IOS) || defined(__ANDROID__)) && !defined(QILIN_MENU_HANDHELD)
#define QILIN_MENU_HANDHELD 1
#endif

struct ImDrawList;
struct ImFont;
union SDL_Event;

namespace tokyobus {

class Menu {
public:
    // What the menu tells the rest of the program (each may be empty).
    struct Hooks {
        // The renderer's settings changed (anisotropy, texture packs; the rest are read at the start): the main loop
        // hands them to the renderer (part F).
        std::function<void(const RenderSettings&)> render_changed;
        // The game's frame rate changed (game_frame_rate, frame_rate.hpp's set_game_frame_rate); `..._supported`: the
        // game can run at 60 throughout (tbg2), else the choice is shown but the game keeps its own.
        std::function<void(unsigned)> game_frame_rate_changed;
        bool game_frame_rate_supported = false;
        // Whether the game has a widened projection (widescreen.hpp; tbg2 hasn't): else the aspect ratio and the HUD's
        // place beside it are shown disabled, saying the picture stays 4:3, rather than offered and doing nothing.
        bool widescreen_supported = true;
        // Read the texture packs' load folder again (texture_packs.hpp's reload).
        std::function<void()> reload_texture_packs;
        // What the machine knows, for F9's capture (info.txt): a few lines, or empty.
        std::function<std::string()> capture_info;
        // The steering wheel (pad_wheel_sdl.hpp), for the Wheel page; nullptr: no page. `tbg2`: the game has its own
        // wheel support (LGDEV), which the page explains.
        WheelInput* wheel = nullptr;
        bool tbg2 = false;
        // tbg1's controller layout now (pad_wheel.hpp, tbg1_pad_layout); empty: 0.
        std::function<unsigned()> pad_layout;
        // What each of the DualShock's controls does in the bus now (control_jobs.hpp); empty: nothing is said.
        std::function<ControlJobs()> control_jobs;
    };
    // Without a window there is no menu (ok() is false); the game runs as before.
    // `queue`: the lock the GPU's queue is used under (the main loop's). `title`: the game's name for the menu's title
    // ("Tokyo Bus Guide", "Tokyo Bus Guide 2").
    Menu(qilin::host::Display& display, Settings& settings, std::filesystem::path folder, std::mutex& queue, std::string title, Hooks hooks);
    ~Menu();
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;

    bool ok() const { return ok_; }
    // tbg1's controller layout now (pad_wheel.hpp, tbg1_pad_layout); 0 for tbg2.
    unsigned pad_layout() const { return !hooks_.tbg2 && hooks_.pad_layout ? hooks_.pad_layout() : 0; }
    // Open and showing: the game is paused under it, and is given no input.
    bool is_open() const { return open_; }
    // Open, or opening: the game's pause is the menu's.
    bool wants_pause() const { return open_ || opening_; }
    // What was changed in a menu still open, written as closing it would (the app leaves the front: main.cpp).
    void keep_changes() {
        if (open_) save();
    }
    // Opens the menu for the player, saying why.
    void open_for(const std::string& why);
    // The disc image can't be read: the menu opens (or is open) with that question over it. "Try again", or the menu
    // closed in any other way, ends it.
    void ask_about_disc();
    bool asks_about_disc() const { return disc_question_; }
    // Once per pass of the main loop, after the display's poll: opens once
    // the game's frames have stopped, builds the menu's (or the hint's, or
    // the frame times') drawing.
    void tick();
    bool quit_requested() const { return quit_; }
    // Text shown in the window's corner for a while (what the settings file had wrong, at the start).
    void notify(const std::string& text, uint64_t ms = 20000);
    // Why the game stands still without the menu, shown until the next call; "": it goes on. Apart from the notices, so
    // that neither takes the other away (a save that couldn't be written).
    void pause_note(const std::string& why) { pause_note_ = why; }
    void set_restore_note(const std::string& text) { restore_note_ = text; }
    // Whether the controls changed since the last call (the main loop's table of them is rebuilt).
    bool take_controls_changed();
    // "Try it" beside the rumble's strength was pressed a moment ago: the main loop drives the motors.
    bool trying_rumble() const;
    // The pads' buttons (qilin::host::kPad*, every controller's together: Display::buttons) as the game may see them:
    // Back and Start held back while they may be the menu's shortcut, and hidden once it has fired (menu_shortcut.hpp).
    uint32_t game_pad_buttons(uint32_t buttons);
    // What the fingers on the controls drawn on the screen press (main.cpp puts it on the game's pad).
    TouchState touch_state() const { return open_ || opening_ ? TouchState{} : touch_.state(); }
    // One came down on them since the last call (for a tick of the phone's motor).
    bool take_touch_press() { return touch_.take_press(); }
    // Open, and nothing in it changing: it needn't be drawn again just now (it is a few times a second all the same).
    bool resting() const;
    // The sound off or on again, its volume kept: saved, and said in the corner (the mute key).
    void switch_mute();
    // The picture as last shown to screenshots/ in the data folder, where it went said in the corner (F12, the screenshot key).
    void screenshot();
    // A line under the frame times (F3): what holds them back, or empty.
    void set_frame_detail(const char* line) { frame_detail_ = line; }
    // F9's capture for a report (captures/capture-<date>-<time>.tar in the data folder: the next frames as PNG, the log,
    // the settings and what the program knows of the machine). `source` gives the game's last picture (RGBA8, its size)
    // or false when there is none yet; the main loop calls frame_shown() after each new one is shown.
    void set_frame_source(std::function<bool(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height)> source) { frame_source_ = std::move(source); }
    void frame_shown();
    // As F9 does (TOKYOBUS_CAPTURE, a development aid, may ask so at a vertical blank).
    void request_capture();
    // TOKYOBUS_MENU (a development aid, main.cpp): the menu driven as a player would. "open", "close", "page=<Picture|
    // Performance|Play|Wheel>", "set=<section>.<key>=<value>" (as tokyobus.ini has it, applied as the page's control
    // would apply it), "capture" (F9), "restore=<n>" (the Play page's "Restore and restart" for the n'th newest copy of
    // the memory card, without the restart: done at the next start). False: no such action (or a setting that can't be
    // read, or no such copy).
    bool script(const std::string& action);

    void finish_pending_capture();

private:
    friend struct MenuLayoutTest;
    qilin::MenuShortcut menu_shortcut_;
    qilin::MenuPreviewInput preview_input_;
    bool handle(const void* sdl_event);
    void toggle();
    void close();
    void save();                 // on the file writer's thread (qilin/host/file_writer.hpp)
    void take_written_files();   // what the writer said since: a failed settings save, where F9's capture went
    void draw_menu();
    void picture_page();
    void performance_page();
    void play_page();
    void render_changed();
    void draw_hint();
    void say_at_foot(const char* id, const char* words) const;
    std::string foot_words() const;  // the notice and the pause's note, now
    void draw_banner();
    bool key_bound(const char* name) const;
    std::string report_details() const;
    void open_data_folder();
    bool take_capture_frame();
    void finish_capture(bool exiting = false);
    void draw_frame_times();
    void begin_capture(int control);
    void end_capture(uint32_t release_buttons);
    void note_activity(const SDL_Event& e);  // for resting()
    void test_controllers();
    void steering_settings();
    uint32_t buttons_to_bind() const;
    void picture_colours();
    void one_press();
    bool move_touch(const SDL_Event& e, float x, float y);  // while the controls are being moved
    // Asked of the disk on the file writer's thread: a drive asleep or a slow network folder doesn't hold the menu.
    void ask_saves(bool history);
    bool capture_ready();
    void bind(const Binding& b);
    // Fingers: the controller drawn on the screen (touch_controls.hpp), and the menu itself (menu_touch.hpp).
    bool finger(const SDL_Event& e);
    bool controller_connected() const;
    void place_touch();         // the layout for the window as it is now
    bool update_touch();        // once a picture: whether any of it shows
    void menu_finger_input();   // the menu's finger to ImGui, before its frame
    void menu_finger_scroll();  // and what it scrolls, in it
    void draw_touch(ImDrawList* to, const TouchLayout& l, bool whole) const;
    void touch_settings();
    bool small_button(const char* label) const;  // a table's; larger where a finger works the menu

    qilin::host::Display& display_;
    Settings& s_;
    std::filesystem::path folder_;
    std::mutex& queue_;
    std::string title_;
    Hooks hooks_;
    bool ok_ = false, opening_ = false, open_ = false, quit_ = false, close_asked_ = false;
    bool disc_question_ = false;  // (until the menu closes)
    bool focus_next_ = false;  // focus the settings window at the next draw (each visit's first)
    bool sdl_backend_ = false, vulkan_backend_ = false;
    bool hint_ = false, drawn_ = false, peek_ = false, controls_changed_ = false;
    float dpi_ = 1.0f;
    unsigned sized_ = 100;       // Settings::menu_size as the style has it
    uint64_t rumble_until_ = 0;  // "Try it" (SDL ticks)
    uint64_t hint_until_ = 0;  // SDL ticks (ms)
    // F9: the frames still wanted, those taken (PNG), when it was pressed (SDL ticks, and the frames shown by then), and
    // the banner that says where the capture went, until when.
    std::function<bool(std::vector<uint8_t>&, uint32_t&, uint32_t&)> frame_source_;
    unsigned frames_wanted_ = 0;
    std::vector<std::shared_ptr<std::vector<uint8_t>>> frames_;  // (filled on the file writer's thread)
    uint64_t capture_last_frame_ms_ = 0, capture_last_picture_ms_ = 0, frames_shown_ = 0;
    bool capture_stuck_ = false;
    std::string banner_, pause_note_;
    uint64_t banner_until_ = 0;
    uint64_t opening_since_ = 0;
    // Setting a control by pressing it.
    int capture_ = -1;           // the Control being set, or -1
    uint64_t capture_until_ = 0;
    uint32_t capture_held_ = 0;  // held inputs to ignore during capture, or wait for after it
    bool wait_release_ = false;  // after a pad button was taken: gamepad navigation back once it's let go
    std::string note_;           // said under the table (what moved where)
    std::string select_page_;    // script(): the tab to bring forward at the next drawing
    // The Play page's save recovery (save_history.hpp): the copies listed, and why a restore wasn't done.
    std::vector<SaveBackup> save_history_;
    bool history_loaded_ = false;
    bool restore_pending_ = false;
    unsigned saves_asked_ = 0;  // only the newest answer counts
    std::string restore_note_;
    std::vector<std::string> refused_pads_;  // controllers this account may not read (Linux)
    uint64_t refused_asked_ = 0;
    struct TouchPicture {  // what the controls look like: drawn again only as it changes
        TouchLayout layout;
        TouchControls::Show show = TouchControls::Show::None;
        TouchControls::Stick stick;
        uint32_t pressed = 0;
        uint16_t pad = 0;
        float brake = 0, gas = 0;
        unsigned opacity = 0;
        bool operator==(const TouchPicture&) const = default;
    };
    TouchControls touch_;
    TouchPicture touch_drawn_;
    ImFont* touch_font_ = nullptr;  // sharp at any size
    MenuTouch menu_touch_;
    MenuTouch::Step menu_step_;
    unsigned scroll_window_ = 0;    // the ImGui window the finger scrolls (its id; 0: none yet)
#if defined(QILIN_MENU_HANDHELD)
    const bool touch_device_ = true;
#else
    const bool touch_device_ = false;
#endif
    bool touch_last_ = false;       // the player's last input was a finger's
    bool finger_menu_ = false;      // the menu was opened by one: laid out for fingers until it closes
    bool finger_sized_ = false;     // the style is
    uint64_t touch_try_until_ = 0;  // the controls shown over the menu while their settings change
    // "Move them": the menu away, and a finger drags each to where the player wants it.
    struct Moving {
        bool on = false;
        TouchPart part = TouchPart::Count;
        uint64_t finger = 0;
        float x = 0, y = 0;  // where it came down
        TouchOffset from;
    } moving_;
    // resting(): when something last happened, when it was last drawn, the sticks held away from their middle, and
    // whether something on the page moves by itself (the controllers' test, the wheel's page).
    uint64_t active_until_ = 0, drawn_at_ = 0;
    std::set<std::pair<uint32_t, uint8_t>> axes_held_;
    bool live_ = false;
    // The controllers' test on show: no controller works the menu then, or its own buttons couldn't be tested; nor after
    // it until its buttons are let go.
    bool testing_ = false, pads_tested_ = false, end_test_ = false;
    uint64_t test_end_since_ = 0, test_over_ = 0;  // SDL ticks: B held since, the test closed at (0: neither)
    std::string frame_detail_;
    std::string about_note_;     // said under the About part's buttons
    // Set by the file writer's thread (it may outlive the menu): a settings save failed; F9's banner.
    std::shared_ptr<std::atomic<bool>> settings_failed_ = std::make_shared<std::atomic<bool>>(false);
    struct Written {
        std::mutex m;
        std::optional<std::string> capture_banner;
        unsigned saves_asked = 0;  // which question the two below answer
        std::optional<bool> restore_pending;
        std::optional<std::vector<SaveBackup>> save_history;
    };
    std::shared_ptr<Written> written_ = std::make_shared<Written>();
};

}  // namespace tokyobus
