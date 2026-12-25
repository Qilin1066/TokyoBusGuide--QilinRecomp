// Builds taken unchecked (unchecked.hpp). Developer tool code: std::format is fine here.
#include "unchecked.hpp"

#include <format>

#include "qilin/path.hpp"
#include "sha256.hpp"

namespace qilin {

namespace {

// "Tokyo Bus Guide 2 (Japan), SLPM-65982 version 1.03" (the version SYSTEM.CNF gives); "a PlayStation 2 disc, ...".
std::string what_disc(const Game& g, const GameInfo* game) {
    return std::format("{}, {}{}", game ? std::string(game->build) : std::string("a PlayStation 2 disc"),
                       g.cnf.serial.empty() ? std::string("no serial") : g.cnf.serial,
                       g.cnf.version.empty() ? std::string() : " version " + g.cnf.version);
}

const GameInfo* by_boot_file(const Game& g) {
    for (const GameInfo& known : known_games())
        if (g.cnf.elf == "/" + std::string(known.elf)) return &known;
    return nullptr;
}

std::string hashes(const Game& g) {
    std::string cnf = "(unreadable)";
    try {
        if (const disc::Entry* e = g.disc->find("/SYSTEM.CNF")) cnf = sha256_hex(g.disc->read_file(e->path));
    } catch (const std::exception&) {
    }
    return std::format("  SYSTEM.CNF SHA-256 {}\n  {} SHA-256 {} ({} bytes)", cnf, g.cnf.elf.substr(g.cnf.elf.starts_with('/') ? 1 : 0),
                       g.sha256, g.elf_bytes.size());
}

}  // namespace

const GameInfo& unchecked_game(const Game& g, const std::filesystem::path& disc, std::string_view tool) {
    if (const GameInfo* game = by_boot_file(g)) return *game;
    throw UncheckedStop(unchecked_stop(g, disc, tool, std::format("this disc isn't Tokyo Bus Guide or Tokyo Bus Guide 2: its SYSTEM.CNF boots {}, "
                                                            "not SLPM_650.32 or SLPM_659.82", g.cnf.boot2)));
}

std::string unchecked_stop(const Game& g, const std::filesystem::path& disc, std::string_view tool, std::string_view what) {
    return std::format("qilin {}: stopped (experimental build): {}.\n"
                       "The disc: {} ({}), a version this project has no description of.\n{}\n"
                       "Please report this message, with these hashes, as an issue at "
                       "https://github.com/Qilin1066/TokyoBusGuide--QilinRecomp/issues",
                       tool, what, what_disc(g, by_boot_file(g)), utf8_path(disc.filename()), hashes(g));
}

std::string unchecked_notice(const Game& g, const GameInfo& game) {
    return std::format("experimental build: {}: its program isn't the one this project describes ({} version {}'s): going on with what the "
                       "recompiler finds by itself; it stops at the first thing it can't handle.\n{}",
                       what_disc(g, &game), game.serial, game.version, hashes(g));
}

}  // namespace qilin
