// The EE lifter: one guest function to one C++ function `void ee_xxxxxxxx(qilin::rt::ee::Cpu&)` against
// runtime/include/qilin/rt/ee.hpp, with the runtime's helpers (ee_mmi/ee_fpu/ee_cop2/ee_muldiv.hpp) for anything
// beyond plain integer C++. docs/ee-lift.md has the design; the commands `qilin insns`, `qilin cfg`, `qilin lift`
// are here too.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "command.hpp"
#include "ee_cfg.hpp"

namespace qilin::ee {

std::string fn_name(uint32_t address);  // "ee_00100008"

struct Lifted {
    bool ok = false;
    std::string code;  // the definition
    std::string why;   // when !ok: the first thing the lifter can't do (the definition then stops loudly)
    uint32_t why_at = 0;
    // Its loops' back-edges: with q::back_edge, and without (short counted loops, ee_lift.cpp's prove_short_loop).
    size_t back_edges = 0, short_loops = 0;
};

Lifted lift(const Cfg& cfg, const Function& f);

struct LiftStats {
    size_t functions = 0, lifted = 0, failed = 0, files = 0, lines = 0, bytes = 0, back_edges = 0, short_loops = 0;
};

// Writes ee_lifted.hpp, ee_NNN.cpp and ee_functions.cpp into `out` (created). `per_file`: functions per ee_NNN.cpp.
LiftStats lift_program(const Cfg& cfg, const std::filesystem::path& out, size_t per_file = 400);

// game_key.cpp's text: kTokyobusGameKey (main.cpp), the game the translation is of ("tbg1", "tbg2"). `qilin lift` writes
// it beside the lifted code, so that a build that compiles every .cpp there (the player kit's launcher) links: the CMake
// build makes its own (40-game.cmake) and compiles only ee_*.cpp and vu*.cpp, so it never sees this one.
std::string game_key_source(std::string_view key);
// Writes `out`/game_key.cpp for `key`, leaving a file with the same text alone (its time unchanged, so nothing that
// depends on it is rebuilt). Throws std::runtime_error when the file can't be written.
void write_game_key(const std::filesystem::path& out, std::string_view key);

int cmd_insns(const cli::Args& a);
int cmd_cfg(const cli::Args& a);
int cmd_lift(const cli::Args& a);
int cmd_disasm(const cli::Args& a);

}  // namespace qilin::ee
