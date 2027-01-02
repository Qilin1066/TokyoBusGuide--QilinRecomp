// A read of the player's disc image that fails (its drive slept, dropped out or was unplugged) waits here instead of
// ending the game: qilin/host/disc_help.hpp's rules, for both of the game's readers (cdvd.hpp's Disc on the guest's threads
// and the IOP's host thread, the sound modules' on theirs). It is tried again for two seconds; then, once there is a window
// to ask in, the player is asked (main.cpp, Menu::ask_about_disc) and the read goes on waiting. Without a window (a run
// from a terminal, a test) it fails, and the caller ends the game with its message.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

#include "qilin/host/disc_help.hpp"

namespace tokyobus {

class DiscWait {
public:
    explicit DiscWait(std::chrono::milliseconds patience = qilin::host::kDiscPatience, std::chrono::milliseconds every = qilin::host::kDiscEvery)
        : patience_(patience), every_(every), help_(patience, every) {}

    // `read` until it works. False: it never did, and there is no player to ask; or the game is ending, on a thread that
    // has more to do (goes_on). Any other thread that reads as the game ends stays here: the process ends with it.
    bool read(const qilin::host::DiscRead& read);

    // There is a window: from now on a read that keeps failing waits for the player.
    void ask_player() { asks_ = true; }
    // Whether one does; and the player's "Try again".
    bool wanted() const { return help_.wanted(); }
    void again() { help_.again(); }
    // Whether a read is being tried again or waits, or the system itself hasn't answered one for a second (a network drive
    // out of reach can keep it for a minute): its thread may hold the IOP's lock meanwhile. The game is paused for as long
    // (main.cpp), so that what doesn't read, its music and voices, doesn't run on without the rest.
    bool trouble() const;
    // Around each read of the image, for that.
    class Reading {
    public:
        explicit Reading(DiscWait& wait) : wait_(wait), from_(std::chrono::steady_clock::now()) { wait_.moved_ = now_ms(), ++wait_.reading_; }
        ~Reading() {
            wait_.read_us_ += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - from_).count();
            wait_.moved_ = now_ms(), --wait_.reading_;
        }
        Reading(const Reading&) = delete;
        Reading& operator=(const Reading&) = delete;

    private:
        DiscWait& wait_;
        const std::chrono::steady_clock::time_point from_;
    };

    // How long the image has been read, in microseconds since the start (two readers at once count twice).
    int64_t read_us() const { return read_us_; }

    // The game ends (the window closed, Quit): nothing waits for the player any more. Again as often as one likes: a read
    // may have begun to wait just now.
    void end() {
        ended_ = true;
        help_.again();
    }
    bool ended() const { return ended_; }
    // Whether a read was given up for that: what was to be made of it is not to be told to the game any more.
    bool gave_up() const { return gave_up_; }
    // This thread has other work queued that must still be done at the end (a memory card save): its reads then fail.
    static void goes_on();

private:
    const std::chrono::milliseconds patience_, every_;
    qilin::host::DiscHelp help_;
    std::atomic<bool> asks_{false}, ended_{false}, gave_up_{false};
    std::atomic<unsigned> trouble_{0}, reading_{0};
    std::atomic<int64_t> moved_{0};  // when a read last began or ended
    std::atomic<int64_t> read_us_{0};
    static int64_t now_ms();
};

// The program's one.
DiscWait& disc_wait();

}  // namespace tokyobus
