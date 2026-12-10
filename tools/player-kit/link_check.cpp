// Stands in for the code `qilin lift` and `qilin vu` make from the player's own disc (empty tables: no functions, no
// VU programs), so that the game's program (part I's main.cpp and everything it links) links without it: CMake builds
// this as tokyobus_kit_link_check, and the player kit's checks link it with the kit's archives as the launcher links
// the lifted code. Started with no disc, the program stops at once with its usage (exit 2).
//
// The tables' names are docs/architecture.md's ("Interfaces between the parts"): kEeFunctions/kEeFunctionCount (the
// lifter's, part C) and kVuPrograms/kVuProgramCount (the VU translator's, part E). If their declarations move, this
// file follows them.
#include <cstddef>

#include "qilin/rt/ee.hpp"

extern const qilin::rt::ee::FunctionEntry kEeFunctions[] = {{0, nullptr}};
extern const size_t kEeFunctionCount = 0;
// (kVuPrograms: added here once part E's table type is in runtime/include/qilin/rt/vu.hpp.)
