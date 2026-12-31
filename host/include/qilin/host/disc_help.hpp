// A read of the player's disc image that failed: its drive slept, dropped out or was unplugged, or a phone's card or
// shared folder went away. It ended the game on the spot, with the progress since the last save. It is tried again for
// two seconds instead, and then waits, the game with it, until the player has connected the drive again (or quits).
// Not for a read past the image's end: trying again can't help a dump that is cut short, and the caller says so.
//
// The thread that needs the bytes calls read(); the window's thread asks wanted(), shows the question ("Try again",
// "Quit") and calls again(). Any number of threads can wait. The game can't go on without them, so read() has no other
// end; music and voices, which it can do without, use read_patiently and fall silent.
// Runtime code: no std::format.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <thread>

namespace qilin::host {

// One try: opens the image anew and reads (what it had open died with its drive); false: not this time. It must also
// say false for another disc in the first one's place.
using DiscRead = std::function<bool()>;

inline constexpr std::chrono::milliseconds kDiscPatience{2000}, kDiscEvery{200};

// Tried until it works, for `patience` (at least twice); on the calling thread. False: it never did.
inline bool read_patiently(const DiscRead& read, std::chrono::milliseconds patience = kDiscPatience, std::chrono::milliseconds every = kDiscEvery) {
    const auto until = std::chrono::steady_clock::now() + patience;
    for (bool last = false;;) {
        try {
            if (read()) return true;
        } catch (const std::exception&) {  // (out of memory: again in a moment)
        }
        if (last) return false;
        std::this_thread::sleep_for(every);
        last = std::chrono::steady_clock::now() >= until;
    }
}

class DiscHelp {
public:
    explicit DiscHelp(std::chrono::milliseconds patience = kDiscPatience, std::chrono::milliseconds every = kDiscEvery)
        : patience_(patience), every_(every) {}
    DiscHelp(const DiscHelp&) = delete;
    DiscHelp& operator=(const DiscHelp&) = delete;

    // Returns once the bytes are there, however often the player has to be asked.
    void read(const DiscRead& read) {
        while (!read_patiently(read, patience_, every_)) {
            std::unique_lock held(mutex_);
            const uint64_t asked = answers_;
            ++waiting_;
            answered_.wait(held, [&] { return answers_ != asked; });
            --waiting_;
        }
    }
    // Whether a read waits for the player.
    bool wanted() const {
        const std::lock_guard held(mutex_);
        return waiting_ != 0;
    }
    // The player's "Try again".
    void again() {
        {
            const std::lock_guard held(mutex_);
            ++answers_;
        }
        answered_.notify_all();
    }

private:
    const std::chrono::milliseconds patience_, every_;
    mutable std::mutex mutex_;
    std::condition_variable answered_;
    uint64_t answers_ = 0;
    unsigned waiting_ = 0;
};

}  // namespace qilin::host
