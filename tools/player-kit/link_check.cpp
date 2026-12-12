// Stands in for the code `qilin lift` and `qilin vu` make from the player's own disc (empty tables: no functions, no
// VU programs), so that the game's program (part I's main.cpp and everything it links) links without it: CMake builds
// this as tokyobus_kit_link_check, and the player kit's checks link it with the kit's archives as the launcher links
// the lifted code. Started with no disc, the program stops at once with its usage (exit 2).
//
// The tables' names are docs/architecture.md's ("Interfaces between the parts"): kEeFunctions/kEeFunctionCount,
// kEeCodeAreas, kEePatchedEntries and kEePortEntries (the lifter's, part C), kVuPrograms/kVuProgramCount (the VU
// translator's, part E) and kTokyobusGameKey (main.cpp). If their declarations move, this file follows them.
#include <cstddef>
#include <cstdint>

#include "qilin/rt/ee.hpp"
#include "qilin/rt/vu.hpp"

extern const qilin::rt::ee::FunctionEntry kEeFunctions[] = {{0, nullptr}};
extern const size_t kEeFunctionCount = 0;
extern const uint32_t kEeCodeAreas[][2] = {{0, 0}};
extern const size_t kEeCodeAreaCount = 0;
extern const uint32_t kEePatchedEntries[][2] = {{0, 0}};
extern const size_t kEePatchedEntryCount = 0;
extern const uint32_t kEePortEntries[] = {0};
extern const size_t kEePortEntryCount = 0;
extern const qilin::rt::vu::ProgramEntry kVuPrograms[] = {{}};
extern const size_t kVuProgramCount = 0;
// A real key, so that the program gets as far as its usage line (exit 2) rather than stopping at "unknown game key".
extern const char kTokyobusGameKey[] = "tbg1";
