// Pausing the game under the settings menu (menu.hpp).
//
// The game's guest threads run one at a time on host threads (the machine's scheduler, part I), and what drives the
// game's progress is held rather than the threads themselves: its vertical blanks and its sound. Each is a thread of
// the runtime's own, held at a point where it holds no lock and is in none of the game's code:
//
// - the vertical blank: the machine's thread that starts each blank (the VBLANK_START/END interrupts, INTC, and the
//   GS's present at the blank), before it raises the interrupt. A PS2 game waits for the blank each frame (its own
//   VSync handler, or a semaphore it signals), so it stops within a frame, and the paused picture is the last one it
//   made. When the pause ends the blanks go on from the next one, not catching up;
// - the sound: the SPU2's mixer thread (part H), before it mixes a block, so the game's sound streams (the IOP's
//   sound modules, served natively) aren't read on and stop being fed.
//
// What is not held: the console's clocks the game reads (the EE's timers and the CD's real-time clock: they're the
// machine's to stop or not), and work waiting on none of these (a CD read finishing), which stops by itself once the
// game does.
//
// Runtime code: no std::format.
#pragma once

#include <cstdint>

namespace tokyobus {

enum class HoldPoint : unsigned { vertical_blank, sound, count };

// From the window's thread: ask for the pause, or end it (every held thread goes on).
void request_pause(bool on);
bool pause_requested();
// How many pauses have ended so far (timer.cpp: the time under one isn't the computer's sleep).
uint32_t pauses_ended();
// Whether that thread is held now.
bool held_at(HoldPoint where);
// The game's frames have stopped: the vertical blank's thread is held.
inline bool frames_held() { return held_at(HoldPoint::vertical_blank); }

// From the runtime's thread at that point: returns at once unless a pause is asked for, or else waits until it's
// over. True if it waited.
bool hold_while_paused(HoldPoint where);

// [display] pause_unfocused: whether the game waits because another window has the focus. `settling`: the renderer was just
// made again. Not before the window has shown a picture (`shown`): the pause would stand on a black screen, and the player
// has nothing to touch or click there. `held`: it waits for that already.
constexpr bool waits_unfocused(bool wanted, bool focused, bool settling, bool shown, bool held) {
    return wanted && !focused && !settling && (shown || held);
}

}  // namespace tokyobus
