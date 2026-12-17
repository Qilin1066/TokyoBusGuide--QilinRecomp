// Builds taken unchecked (`qilin lift --unchecked`, `qilin vu --unchecked`; docs/tools.md): another version of either
// disc, whose boot ELF isn't the pinned one, as Ridge Racer 7's recompiler takes other releases. The tools find what
// they need by themselves and stop at the first thing they can't handle with a message naming the disc, its build and
// its hashes, for the player to report.
#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>

#include "identify.hpp"

namespace qilin {

// The first thing an unchecked build can't get past: its what() is the whole message for the player.
struct UncheckedStop : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// The game an unchecked disc is: the supported game whose boot ELF SYSTEM.CNF names (as identify tells the games
// apart). Throws UncheckedStop for a disc that is neither.
const GameInfo& unchecked_game(const Game& g, const std::filesystem::path& disc, std::string_view tool);

// `tool` stops, unchecked, at `what`: the message, naming the disc (`disc`, its file), the game, the serial and version
// SYSTEM.CNF gives, and SYSTEM.CNF's and the boot ELF's SHA-256.
std::string unchecked_stop(const Game& g, const std::filesystem::path& disc, std::string_view tool, std::string_view what);

// The line said before an unchecked build is worked on (standard output).
std::string unchecked_notice(const Game& g, const GameInfo& game);

}  // namespace qilin
