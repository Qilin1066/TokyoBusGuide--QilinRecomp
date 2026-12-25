// Whether the app is in front, on an iPad or a phone (display.cpp).
//
// The system says so in up to four steps, and not always all of them: Control Centre or a call over the game
// gives "will leave" and then "back in front"; the home screen "will leave", "has left", "will come back" and
// "back in front". Some systems say a step twice. Away from the first word of leaving, whichever that is, and
// in front again at "back in front" alone, whatever came or went missing before it.
#pragma once

#include <atomic>
#include <cstdint>

namespace qilin::host {

class AppFront {
public:
    enum class Word : uint8_t { will_leave, has_left, will_come_back, in_front, ending };
    enum class Turn : uint8_t { none, left, back };  // what a word changed

    // (From the system's own call. Each leaving and each return is told once.)
    Turn said(Word word) {
        switch (word) {
        case Word::will_leave:
        case Word::has_left:
        case Word::ending: return away_.exchange(true, std::memory_order_acq_rel) ? Turn::none : Turn::left;
        case Word::in_front:
            if (!away_.load(std::memory_order_acquire)) return Turn::none;
            returned_.store(true, std::memory_order_release);  // (before `away_`: who sees the app in front sees this too)
            return away_.exchange(false, std::memory_order_acq_rel) ? Turn::back : Turn::none;
        case Word::will_come_back: break;  // (not yet: the system allows no drawing before it is)
        }
        return Turn::none;
    }

    bool away() const { return away_.load(std::memory_order_acquire); }
    // The app has come back since this was last asked: the window's images may be out of date.
    bool take_return() { return returned_.load(std::memory_order_relaxed) && returned_.exchange(false, std::memory_order_acq_rel); }

private:
    std::atomic<bool> away_{false}, returned_{false};
};

}  // namespace qilin::host
