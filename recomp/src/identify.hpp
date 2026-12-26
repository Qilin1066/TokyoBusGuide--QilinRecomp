// Which game a disc holds: the boot ELF's SHA-256 against the builds this port supports (docs/architecture.md).
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "cnf.hpp"
#include "iso.hpp"
#include "ps2elf.hpp"

namespace qilin {

inline constexpr const char kTbg1ProgramSha256[] = "28e9a95f45bc670f176e73215541ed2b8ab12088c32fd12145d285aa588e6cba";
inline constexpr const char kTbg2ProgramSha256[] = "0d4640f3131ad1b778d944bd11bd68bfc9371d195a786363691498f3ef61c834";

struct GameInfo {
    std::string_view key;     // "tbg1", "tbg2"
    std::string_view title;
    std::string_view serial;  // "SLPM-65032"
    std::string_view version; // SYSTEM.CNF VER
    std::string_view elf;     // "SLPM_650.32"
    std::string_view sha256;
    std::string_view build;   // the launcher's build name (games.sh G_BUILD): "Tokyo Bus Guide (Japan)"
    // Files a trimmed image may lack (padding the game never reads), and files a folder must hold (disc paths).
    std::span<const std::string_view> padding;
    std::span<const std::string_view> required;
    // Functions the port may run natively in place of the game's (the lifter gives them the redirect check, the
    // machine registers the natives: tbg2's frame rate, docs/machine.md "Frame rate").
    std::span<const uint32_t> port_entries;
    // More of them, that only wait (for a counter, for the vertical blank): the port sleeps there (docs/machine.md, "The
    // games' waits"). An unchecked build has none: the game spins, as on the console.
    std::span<const uint32_t> wait_entries;
};

std::span<const GameInfo> known_games();
// Null if the hash is not a supported build.
const GameInfo* game_by_sha256(std::string_view sha256_hex);
const GameInfo* game_by_key(std::string_view key);

// Everything the tools need from a disc: SYSTEM.CNF, the boot ELF's bytes, parsed headers and loaded image, the game.
struct Game {
    std::unique_ptr<disc::Disc> disc;
    SystemCnf cnf;
    std::vector<uint8_t> elf_bytes;
    std::string sha256;
    ps2::Elf elf;
    ps2::LoadedImage image;  // image.gp is the gp value from .reginfo
    const GameInfo* info = nullptr;
};

// Opens an .iso or a folder and reads its boot ELF. Throws std::runtime_error (with the hash) for a build that is not
// supported, unless `allow_unknown` (then info is null).
Game open_game(const std::filesystem::path& path, bool allow_unknown = false);

// `qilin identify`: the players' launcher's contract (tools/player-kit/launcher/ADOPTING.md, "The identify
// contract"). Which game an .iso or folder is (SYSTEM.CNF's BOOT2 file), whether its boot ELF is the supported build
// (SHA-256), and whether the dump is whole (no file the game reads past the end of a trimmed image, none of
// `required` missing from a folder). Never writes anything, never throws.
struct Identity {
    int exit = 2;              // 0 the supported build (and `build`, if given); 3 readable but not it; 2 unusable
    std::string title, id, version, message;
    const GameInfo* game = nullptr;  // the game the disc is, when known (also for exit 2 on an incomplete dump)
    bool truncated = false;          // an image shorter than its volume
    std::vector<std::string> missing;  // files the game needs that the image or folder lacks
    std::string detail;              // for standard error (a technical reason), may be empty
};
// `build` is a GameInfo::build name (empty: any supported game); `games` is the table (tests pass their own).
Identity identify(const std::filesystem::path& input, std::string_view build, std::span<const GameInfo> games = known_games());
// The contract's one JSON object (no newline at the end).
std::string identity_json(const Identity& id);

}  // namespace qilin
