// The window and what's shown in it: SDL3 for the window and its events,
// Vulkan to present. Headless, it draws into an image of its own instead, for
// tests and for machines without a display.
//
// The picture is drawn into the window through a look (plain, or a CRT
// television), at a size the settings choose, after SMAA and FSR 1 where they
// are on (post.hpp), with a second picture in a corner where the game has one,
// and anything drawn over it (the settings menu) after. F11 or Alt+Enter
// switch borderless full screen.
//
// Runtime code: no std::format (macOS 10.15).
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "qilin/host/pad.hpp"
#include "qilin/host/frame_times.hpp"
#include "qilin/host/picture.hpp"
#include "qilin/host/vulkan.hpp"

namespace qilin::host {

class Display {
public:
    struct Options {
        const char* title = QILIN_APP_TITLE;  // the window's, and what the system's sound mixer calls the program
        uint32_t width = 1280, height = 720;  // the window's, or the headless target's, size
        bool headless = false;
        bool fullscreen = false;              // borderless, at the desktop's mode
        std::string monitor;                  // the display's name; empty or missing: the main one
        bool stick_as_dpad = true;            // the left stick also presses the D-pad's bits past half way
        // Steering wheels, pedals and throttles (SDL's joystick types) opened as pads too, where SDL has a gamepad
        // mapping for them. False: left alone, for a game that reads its wheel itself (set_pad_excluded too).
        // Those SDL has none for get a layout made from what they have (wheel.hpp).
        bool wheels_as_pads = true;
        // A folder that may hold a gamecontrollerdb.txt (SDL's layouts for controllers it doesn't know),
        // besides the program's own; empty: only that.
        std::string controller_db_folder;
        // The window as it was left (window_geometry): its place, or kCentered; a place no display there
        // now reaches is let go. `maximized` counts while not full screen.
        static constexpr int kCentered = INT32_MIN;
        int x = kCentered, y = kCentered;
        bool maximized = false;
        Picture picture;
        // Whether gameplay consumes the right stick.
        bool wait_for_right_stick_release = true;
    };
    explicit Display(const Options& options);
    ~Display();
    Display(const Display&) = delete;
    Display& operator=(const Display&) = delete;

    // Handle the window's events. False once the player has closed it.
    bool poll();
    // After poll() gave false: the window stays after all, to tell the player something first (a save
    // the disk doesn't take). False, and nothing changed, if the system asked the program to end
    // rather than the player the window to close.
    bool stay_open();
    // The pads' buttons and the mouse's left button held now (PadButton bits),
    // as of the last poll: every controller connected, together (the menu's),
    // but those set_pad_excluded names. Nothing is held while another window
    // has the keyboard's focus.
    uint32_t buttons() const;
    // Physical mouse input also remains available to the settings controls.
    uint32_t buttons_for_menu() const;
    // Those, less the d-pad directions only a stick holds (stick_as_dpad): what binding a
    // control takes, since play reads a pad's own d-pad and its stick apart.
    uint32_t buttons_for_binding() const;
    // A key by its SDL name ("X", "Space", "Left Shift"): a code for key_down,
    // or -1 if there's no such key. Whether it's held, as of the last poll
    // (never, headless).
    int key_code(const char* name) const;
    bool key_down(int code) const;
    // The sticks, -1 to 1 each way (y up), dead zone removed (set_stick_deadzone):
    // of every controller's, the one pushed furthest.
    void right_stick(float& x, float& y) const;
    void left_stick(float& x, float& y) const;
    // The triggers, 0 (let go) to 1 (pulled all the way), as of the last poll: every controller's furthest.
    void triggers(float& left, float& right) const;
    // The sticks' dead zone, as a percentage of their travel from the centre
    // (analog.hpp: round, not per axis). 25 unless set; at most 50.
    void set_stick_deadzone(unsigned percent);
    // The first pad as it is, for consoles with analogue controls: the
    // buttons (PadButton bits, the d-pad's alone: the stick isn't folded
    // into it), the sticks -1 to 1 each way (y down, as SDL gives them, no
    // dead zone) and the triggers 0 to 1. All zero with no pad.
    struct PadState {
        bool connected = false;
        uint32_t buttons = 0;
        float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
        uint32_t controller_instance = 0;  // connection ID, changes on reconnect
        bool wheel = false;  // a steering wheel: its paddles are LB and RB, its pedals the triggers
        float tilt = 0;  // the right side down, in radians (read_tilt; 0 without a sensor)
    };
    // A player's pad: port A's (0) or another player's (1-3). Every
    // controller SDL lists is opened; each takes a place when it first has a
    // button pressed (so a virtual pad or a wheel's base listed first doesn't
    // take port A from the player's real one): the first place whose
    // controller is unplugged, else the next. All zero for a place nobody
    // has. Waiting controllers join in first-press order. buttons() is every controller's together (the menu's).
    PadState pad_state() const;
    PadState pad_state(unsigned player) const;
    // The name of a place's controller (empty: nobody has it yet), how many
    // controllers are connected, and the places given up (each controller
    // joins again by pressing a button).
    std::string player_controller(unsigned player) const;
    unsigned controllers_connected() const;
    // Every controller open, as it is now, for a page that tests them: the buttons as SDL has them (none taken by the
    // menu left out), the sticks (y down) and triggers without a dead zone; all at rest while another window has the
    // focus. `player`: its place, or -1; `battery`: in percent, or -1 where it has none or doesn't say.
    struct Controller {
        std::string name;
        int player = -1;
        uint32_t buttons = 0;
        bool b_held = false;  // the button printed B or Circle, wherever it is (a Nintendo pad's B is below its A)
        float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
        int battery = -1;
        bool charging = false, rumbles = false;
    };
    std::vector<Controller> controllers() const;
    void reset_player_order();
    // Just before this display goes and another is made in its place (after a lost graphics device): the
    // controllers stay open, each with its id and its player's port, and the next display takes them over.
    void leave_pads();
    // After a lost graphics device, once all else that draws is gone (the renderer, the menu): lets go
    // of the device and waits until a card can be drawn with again, however long that takes; the
    // window stays, answers, and can be closed. `step` is run some hundred times a second, with how
    // often no card was there yet, and ends the wait by giving false. Without a window, which nobody
    // could close, 90 seconds at most. After it this display only goes (leave_pads, its destructor).
    enum class CardWait { Back, Closed, None };
    CardWait wait_for_card(const std::function<bool(unsigned none_yet)>& step);
    // Controllers the game reads some other way (its steering wheel: an SDL_JoystickID, which `excluded` says true
    // for) aren't read as pads, nor rumbled, from the next poll; asked at every poll, so a binding changed in the
    // menu takes effect at once. Empty: none.
    void set_pad_excluded(std::function<bool(uint32_t)> excluded);
    // The pad's gyroscope, as of the last poll: radians a second about its
    // own axes (x to its right, y up, z towards the player; anticlockwise
    // looking down an axis is positive), as SDL gives them. False (and 0s)
    // without a finite sample from a pad. has_gyro reports sensor availability.
    bool gyro(float& x, float& y, float& z) const;
    bool has_gyro() const;
    // Whether the next polls read how far the controllers, and a phone or tablet itself, are tilted (tilt.hpp): off
    // until asked for. PadState::tilt, and the device's own here.
    void read_tilt(bool wanted);
    float device_tilt() const;
    // Whether the window has the keyboard's focus (headless: always). While
    // another window has it, the buttons, keys and pads all read as nothing
    // held, and no pad rumbles.
    bool focused() const;
    // Idle for three seconds over this window, or captured for relative input.
    // Mouse activity restores the cursor; other windows are not affected.
    bool cursor_hidden() const;
    // Keep raw input available to the menu while gameplay waits for neutral controls.
    void wait_for_gameplay_release();
    bool gameplay_input_blocked() const;
    // iPadOS, iOS and Android: the app isn't in front (the system's "will enter
    // the background" until "did enter the foreground": app_front.hpp).
    // Nothing is presented meanwhile (the system allows no GPU work there);
    // the caller should stop its own drawing too, its clock and its sound, and
    // keep polling. Always false elsewhere.
    bool in_background() const;
    // Whether a phone's or tablet's system has asked for memory back since the last call: what isn't needed now
    // should be let go, or the system may end the app.
    bool take_low_memory();
    // How often the window's surface was made again (tests).
    unsigned surfaces_remade() const;
    // Run as the app leaves the front, or the system ends it, from inside poll():
    // what is only in memory is written there, and other threads' GPU work is
    // stopped, as the system may stop the app right after without another word.
    // In a second or two at most: the system ends an app that takes long.
    void set_background_step(std::function<void()> step);
    // The screen's shape, width over height: the window's drawing area (the
    // desktop's, fullscreen), or the headless target's. 0 while minimised.
    float screen_aspect() const;
    // Resize a headless target, for the same aspect/resize path used by a window.
    // Returns false for a window, an empty extent, or a size above the device limits.
    // Call on the display thread.
    bool resize_headless(uint32_t width, uint32_t height);
    // The refresh rate of the display the window is on, in Hz (its current
    // mode, fullscreen or not); 0 headless or when the system doesn't say.
    double refresh_rate() const;
    double refresh_hz() const { return refresh_rate(); }
    // If the mouse moved over the window since the last poll: where, over the
    // picture last presented, -1 to 1 each way (y up; beyond 1 off the picture).
    bool mouse_moved(float& x, float& y) const;
    // How far the mouse moved over the window during the last poll (window
    // pixels, y down), and whether its right button is held.
    void mouse_delta(float& dx, float& dy) const;
    bool mouse_right() const;
    // The pointer hidden and held in the window, its movement still
    // reported (for games that steer with the mouse), or let go.
    void capture_mouse(bool on);
    // Rumble. While it is on, call it again at each poll: it is asked of the
    // pad a third of a second at a time, so that a program that stops stops
    // the rumble. Nothing while another window has the focus.
    // On or off, on every pad.
    void rumble(bool on);
    // On every pad, with the two motors' strengths, 0 (off) to 1: `low` the large, slow motor (a DualShock 2's right
    // one), `high` the small, fast one. Both 0: off.
    void rumble(float low, float high);
    // On a player's pad (0 the first, as pad_state), 0 (off) to 1 (full), both motors alike.
    void rumble(unsigned player, float strength);
    // The device's own motor (a phone's), 0 (off) to 1, for a game played with the controls on its screen: as rumble(),
    // to be called at each poll while it is on. Nothing where there is none. phone_tap: one short knock, for a finger
    // that came down on a control.
    void phone_rumble(float strength);
    void phone_tap();
    void rumble(int player, float strength) { rumble(static_cast<unsigned>(player), strength); }  // (rumble(0, 0.5f))
    // Show a frame of RGBA8 pixels, at `aspect` (displayed width / height);
    // `lines`: the console picture's height in its own pixels (whole
    // multiples and the CRT's raster go by it). Black around it.
    void present(uint32_t width, uint32_t height, const uint8_t* rgba, float aspect, uint32_t lines);
    // Show an image drawn on this display's GPU (in TRANSFER_SRC_OPTIMAL
    // layout, with sampled usage and a colour view, its work submitted to the
    // same queue before this call). It is left as it was given. False means
    // the window could not accept it, so the caller can retry the latest frame.
    // `new_picture` false: the same picture again (a paused game under the
    // menu), not counted in frame_times(). A nonzero source_revision names the
    // contents of the view: presented again with the same revision, SMAA's and
    // FSR's results are kept rather than done again. Give a new revision
    // whenever the contents change (0: always done again).
    bool present_image(VkImage image, VkImageView view, uint32_t width, uint32_t height, float aspect, uint32_t lines,
                       bool new_picture = true, uint64_t source_revision = 0);
    // Two pictures: the television's, placed as above, and a second (the
    // one) in the window's bottom-right corner over it, at the size
    // set_inset gives (not drawn while that is 0). Uploaded, or drawn on this
    // display's GPU (as present_image's).
    struct Frame {
        uint32_t width = 0, height = 0;
        const uint8_t* rgba = nullptr;
        float aspect = 16.0f / 9.0f;
        uint32_t lines = 0;
    };
    void present_pair(const Frame& main, const Frame& second);
    struct Drawn {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        uint32_t width = 0, height = 0;
        float aspect = 16.0f / 9.0f;
        uint32_t lines = 0;
    };
    void present_images(const Drawn& main, const Drawn& second);
    // The second picture's width, as a fraction of the window's (clamped to
    // 0.05-0.5; 0: not shown), from the next present.
    void set_inset(float fraction);
    // Where the mouse is, as of the last poll, 0 to 1 across and down: on
    // the second picture as last drawn, or on the main one where the second
    // isn't over it. False when it isn't on that picture.
    bool mouse_on_inset(float& u, float& v) const;
    bool mouse_on_picture(float& u, float& v) const;
    // Show the last picture again, not as a new one (not counted in
    // frame_times(): the next new one counts the time since the last): for a
    // menu over a paused game. The last uploaded one (with its second, if it
    // had one), or black before any. `drawn_too`: the last picture whatever it
    // was, a drawn image too, which the caller keeps alive and unchanged until
    // its next present (else a drawn image is never shown again from here).
    void present_again(bool drawn_too = false);
    // The time until the next new picture isn't a frame time (a pause).
    void pause_frame_times();
    // The cache the pictures' own pipelines (the looks with the player's colours, SMAA, FSR) are made through from now
    // on, so they are kept with the caller's (null: none). Set it back to null before the cache goes; a lost device
    // (wait_for_card) forgets it.
    void set_pipeline_cache(VkPipelineCache cache);
    VkPipelineCache pipeline_cache() const;
    // Whether FSR 1 can be had here (its passes are compute shaders: post.hpp).
    bool fsr_available() const;
    // The intervals between new pictures presented (present and
    // present_image), over the last 20 s (frame_times.hpp).
    const FrameTimes& frame_times() const;
    // Fullscreen's mode, when it isn't the desktop's (or why it couldn't be
    // even): for the log. Empty otherwise.
    const std::string& mode_note() const;
    // Since the last call: frames presented, the time spent waiting to present
    // them (for the GPU, for the previous one to reach the screen, for a
    // swapchain image; with vsync, mostly the wait for the display; attempts
    // that timed out included), the waits that timed out (the picture dropped),
    // and the uploads and effect passes recorded.
    struct PresentStats {
        uint32_t presents = 0, gpu_timeouts = 0, present_timeouts = 0, acquire_timeouts = 0;
        uint32_t uploads = 0, smaa_passes = 0, fsr_passes = 0;
        double wait_ms = 0;
    };
    PresentStats take_present_stats();
    // The lock every use of the GPU's queue takes, when other threads use it
    // too (a renderer submitting its own work): from then on the display
    // takes it only while it uses the queue (recording, submitting and
    // presenting a picture; waiting for the device to be idle), never while
    // it waits for the screen (the last present to be shown, a swapchain
    // image, its own fence), so that the others' submissions don't wait for
    // the screen's refresh. Without one, the caller locks as it sees fit.
    void set_queue_lock(std::mutex* lock);
    Gpu& gpu();
    // Headless: the last frame presented, as RGBA8 at the target's size.
    std::vector<uint8_t> read_back();
    // A window: the next picture presented, as the window shows it (the overlay too), handed to `done` as RGBA8 at the
    // window's size once it is drawn (on the presenting thread). For development aids (a run's shots of its own
    // window); nothing else is read. A window whose images can't be copied from calls `done` with no pixels or dimensions.
    // Each request gets the next accepted present. An empty callback cancels pending requests, including those
    // for a frame currently being recorded. A close event completes pending requests with no pixels or dimensions.
    // A headless display or a window that has closed replies immediately with no pixels or dimensions.
    void read_window_next(std::function<void(std::vector<uint8_t> rgba, uint32_t width, uint32_t height)> done);
    const std::string& device_name() const;

    // The picture's settings, from the next present.
    void set_picture(const Picture& p);
    const Picture& picture() const;
    bool fullscreen() const;
    void set_fullscreen(bool on);
    // The window went into or out of full screen since the last call (F11, Alt+Enter, the menu,
    // the window manager), so the setting can follow it.
    bool take_fullscreen_changed();
    // The window's place, size and whether it is maximized, to be kept for the next start's Options.
    // False (and nothing set) full screen, minimised or headless; the place and size stay as they
    // are given while it is maximized (they are the restored window's).
    bool window_geometry(int& x, int& y, uint32_t& width, uint32_t& height, bool& maximized) const;
    // The displays connected, by name, and moving the window to one (empty: the main one).
    std::vector<std::string> monitors() const;
    void move_to(const std::string& monitor);

    // For a UI drawn over the picture: the SDL window (SDL_Window*), the
    // window images' format and count. Null and 0 when headless.
    void* sdl_window() const;
    VkFormat swap_format() const;
    uint32_t swap_image_count() const;
    // Called with every SDL event (an SDL_Event*) before the display's own
    // handling; true: taken, the display ignores it.
    void set_event_hook(std::function<bool(const void* sdl_event)> hook);
    // Called inside each present's drawing (dynamic rendering into the window
    // image, after the picture), to draw over it.
    void set_overlay(std::function<void(VkCommandBuffer)> overlay);
    // Windows holds poll() for as long as the window is moved or resized with the mouse: `step` runs
    // meanwhile, every few milliseconds, from inside poll(), and may present (nothing else of the
    // display's: no poll, no settings). Empty: none.
    void set_live_resize(std::function<void()> step);
    // The controllers this account may not open, by name (Linux without the rules that let it): for
    // the menu. Empty elsewhere.
    std::vector<std::string> refused_controllers() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace qilin::host
