// The games' own waits, slept through instead of spun (docs/machine.md, "The games' waits").
//
// On the console a game that has made its picture may spin until the next: nothing else wants the processor. Here that
// kept a core of the computer busy for most of every picture (tbg1: until 14.2 or 26.25 ms after its last one, on the
// processor's cycle counter; tbg2: on timer 1's lines, then on the vertical blank's bit). The functions that do nothing
// but wait are the lifter's port entries too (GameInfo::wait_entries): their natives sleep until the time the game waits
// for has come (kernel::idle_wait: the interrupts due meanwhile are delivered as ever), and then run the game's own
// function, which finds its wait over. What the game sees (when it goes on, what it reads) is as before.
//
// Runtime code: no std::format.
#pragma once

namespace tokyobus {

// The natives for the game's waits (kTokyobusGameKey: "tbg1", "tbg2"), where the lifted code has their entries (another
// version of a disc, lifted unchecked, has none: it spins as on the console). After Machine::set_port_entries, before the
// game starts. TOKYOBUS_IDLE_WAITS=0 leaves them out.
void install_game_waits(const char* game);

}  // namespace tokyobus
