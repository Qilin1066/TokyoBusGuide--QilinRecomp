// The game's frame rate (docs/machine.md, "Frame rate"): `[performance] game_frame_rate` (settings.hpp).
//
// tbg2 has a frame-rate setting of its own: SetFrameRate(n) (EE 0x194fe0) stores n, the vertical blanks a picture
// (1 in the menus, 2 while driving), which its main loop waits by, and n as a float (0x1eaab8) that its timing
// multiplies by (77 reads in 26 functions: the bus, the traffic, the clock). At 60 the port stores 1 where
// the game asks for more (the game is told what it asked for), and at the start of each frame (0x1c3990) sets the
// float to the vertical blanks the last frame took (at most what the game asked for), so a host that can't keep up
// still runs the game at its speed. Both are natives at the lifter's port entries (Machine::replace).
// tbg1 has no such setting: it steps everything a fixed amount a picture (its fades are counted in pictures, its
// pace only waits), so it keeps its own rate.
//
// Runtime code: no std::format.
#pragma once

namespace tokyobus {

// Whether the game (kTokyobusGameKey: "tbg1", "tbg2") can run at 60 throughout.
bool game_frame_rate_supported(const char* game);
// The natives for the game, if it has any (Machine::replace). After Machine::set_port_entries, before the game starts.
void install_frame_rate(const char* game);
// settings.hpp's kGameFrameRateOriginal or kGameFrameRate60 (any thread): from the game's next frame.
void set_game_frame_rate(unsigned choice);

}  // namespace tokyobus
