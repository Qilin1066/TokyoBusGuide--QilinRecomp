// A read of the player's disc image that fails (its drive slept, dropped out or was unplugged) waits here instead of
// ending the game: qilin/host/disc_help.hpp's rules, for both of the game's readers (cdvd.hpp's Disc on the guest's threads
// and the IOP's host thread, the sound modules' on theirs). It is tried again for two seconds; then, once there is a window
// to ask in, the player is asked (main.cpp, Menu::ask_about_disc) and the read goes on waiting. Without a window (a run
// from a terminal, a test) it fails, and the caller ends the game with its message.
#pragma once

#include <atomic>
#include <chrono>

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
    // Whether a read is being tried again or waits: its thread may hold the IOP's lock meanwhile.
    bool trouble() const { return trouble_ != 0; }

    // The game ends (the window closed, Quit): nothing waits for the player any more. Again as often as one likes: a read
    // may have begun to wait just now.
    void end() {
        ended_ = true;
        help_.again();
    }
    bool ended() const { return ended_; }
    // This thread has other work queued that must still be done at the end (a memory card save): its reads then fail.
    static void goes_on();

private:
    const std::chrono::milliseconds patience_, every_;
    qilin::host::DiscHelp help_;
    std::atomic<bool> asks_{false}, ended_{false};
    std::atomic<unsigned> trouble_{0};
};

// The program's one.
DiscWait& disc_wait();

}  // namespace tokyobus
