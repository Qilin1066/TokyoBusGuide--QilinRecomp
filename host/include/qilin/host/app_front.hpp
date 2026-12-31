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

// The native window the picture's surface was made on. A phone gives the game another one each time it was away, and
// SDL's words on the app don't say so for sure: a pause and its end that come within one of the game's pictures cancel
// each other out (Android_SendLifecycleEvent), and neither is told. So the window is looked at itself. The surface
// holds on to its window, so another one never has the same address.
class SurfaceWindow {
public:
    void made_on(const void* window) { window_ = window; }
    // Null: it has none just now (between two), and there is nothing to make a surface on.
    bool another(const void* now) const { return now && now != window_; }

private:
    const void* window_ = nullptr;
};

}  // namespace qilin::host
