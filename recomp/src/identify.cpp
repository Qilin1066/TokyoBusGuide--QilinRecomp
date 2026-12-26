#include "identify.hpp"

#include <cerrno>
#include <cstdio>
#include <format>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "qilin/disc_image_path.hpp"
#include "qilin/path.hpp"
#include "sha256.hpp"

namespace qilin {

namespace {
// tbg2's disc pads itself out with three files the game never reads (docs/disc-and-elf.md); its data are the two
// packs. tbg1 has no padding, and its data are 3,700 files in folders: a folder of it is not checked file by file.
// Where a player reports a version of either disc this port isn't made for.
constexpr std::string_view kIssues = "https://github.com/Qilin1066/TokyoBusGuide--QilinRecomp/issues";
constexpr std::string_view kTbg2Padding[] = {"/NULL.1G", "/NULL.2G", "/DUMMY.DAT"};
constexpr std::string_view kTbg2Required[] = {"/SOUND.FPD", "/CDROM.FPD"};
// tbg2's frame rate (docs/machine.md, "Frame rate"): its setter (vertical blanks a picture, and the float the game's
// timing reads) and the start of its frame (the GS waited for, the vertical blank, the frame's VIF1 chain started).
constexpr uint32_t kTbg2PortEntries[] = {0x00194fe0, 0x001c3990};
// The functions that spin until a picture's time or the vertical blank has come, and the one tbg2's loading loops ask
// (game_waits.cpp).
constexpr uint32_t kTbg1WaitEntries[] = {0x00139180, 0x0016a760};
constexpr uint32_t kTbg2WaitEntries[] = {0x00107170, 0x0010ae28, 0x0012faf0};
constexpr GameInfo kGames[] = {
    {"tbg1", "Tokyo Bus Guide: Kyou kara Kimi mo Untenshu (SuperLite 2000 Vol. 5)", "SLPM-65032", "1.04", "SLPM_650.32",
     kTbg1ProgramSha256, "Tokyo Bus Guide (Japan)", {}, {}, {}, kTbg1WaitEntries},
    {"tbg2", "Tokyo Bus Guide 2 (SuperLite 2000 Vol. 41)", "SLPM-65982", "1.02", "SLPM_659.82",
     kTbg2ProgramSha256, "Tokyo Bus Guide 2 (Japan)", kTbg2Padding, kTbg2Required,
     kTbg2PortEntries, kTbg2WaitEntries},
};
}  // namespace

std::span<const GameInfo> known_games() { return kGames; }

const GameInfo* game_by_sha256(std::string_view hex) {
    for (const GameInfo& g : kGames)
        if (g.sha256 == hex) return &g;
    return nullptr;
}

const GameInfo* game_by_key(std::string_view key) {
    for (const GameInfo& g : kGames)
        if (g.key == key) return &g;
    return nullptr;
}

Game open_game(const std::filesystem::path& path, bool allow_unknown) {
    Game g;
    g.disc = disc::Disc::open(path);
    const disc::Entry* cnf = g.disc->find("/SYSTEM.CNF");
    if (!cnf) throw std::runtime_error(utf8_path(path) + ": no SYSTEM.CNF (not a PS2 disc?)");
    g.cnf = parse_system_cnf(g.disc->read_file(cnf->path));
    const disc::Entry* elf = g.disc->find(g.cnf.elf);
    if (!elf) throw std::runtime_error(utf8_path(path) + ": SYSTEM.CNF boots " + g.cnf.boot2 + ", which is not on the disc");
    if (elf->size > (32u << 20)) throw std::runtime_error(g.cnf.elf + " is too large for an EE program");
    g.elf_bytes = g.disc->read_file(elf->path);
    g.sha256 = sha256_hex(g.elf_bytes);
    g.info = game_by_sha256(g.sha256);
    if (!g.info && !allow_unknown)
        throw std::runtime_error(utf8_path(path) + ": unsupported build: " + g.cnf.elf + " (" + g.cnf.serial + ") has SHA-256 " + g.sha256 +
                                 "; supported: tbg1 (SLPM-65032 VER 1.04), tbg2 (SLPM-65982 VER 1.02)");
    g.elf = ps2::parse_elf(g.elf_bytes, ps2::kEtExec);
    g.image = ps2::load_image(g.elf, g.elf_bytes);
    return g;
}

namespace {

// What a game is, as a player reads it: "Tokyo Bus Guide (Japan), SLPM-65032 version 1.04".
std::string describe(const GameInfo& g) { return std::format("{}, {} version {}", g.build, g.serial, g.version); }

// What this download wants: one build, or any of them.
std::string wanted(const GameInfo* build, std::span<const GameInfo> games) {
    if (build) return describe(*build);
    std::string out;
    for (size_t i = 0; i < games.size(); ++i) out += (i ? i + 1 < games.size() ? "; " : " or " : "") + describe(games[i]);
    return out;
}

// Text from the disc for the JSON and the message: printable ASCII only.
std::string printable(std::string_view s) {
    std::string out;
    for (const char c : s.substr(0, 64)) out += c >= 0x20 && c < 0x7f ? c : '?';
    return out;
}

// "SOUND.FPD and CDROM.FPD", at most four names.
std::string file_list(const std::vector<std::string>& paths) {
    const size_t shown = paths.size() > 4 ? 3 : paths.size();
    std::string out;
    for (size_t i = 0; i < shown; ++i) {
        if (i) out += i + 1 < shown || shown < paths.size() ? ", " : " and ";
        out += paths[i].substr(paths[i].starts_with('/') ? 1 : 0);
    }
    if (shown < paths.size()) out += std::format(" and {} more", paths.size() - shown);
    return out;
}

std::string gigabytes(uint64_t bytes) { return std::format("{:.1f} GB", static_cast<double>(bytes) / 1e9); }

// " (NTSC, an .iso image)": the video mode SYSTEM.CNF gives and the kind of input, for a disc that isn't the one wanted.
std::string what_kind(const std::filesystem::path& input, bool folder, std::string_view vmode) {
    std::string kind = "a folder of its files";
    if (!folder) {
        std::string ext = utf8_path(input.extension());
        for (char& c : ext)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        kind = ext.size() < 2 ? "a disc image" : std::string(ext == ".iso" ? "an " : "a ") + ext + " image";
    }
    return " (" + (vmode.empty() ? std::string() : printable(vmode) + ", ") + kind + ")";
}

// Why a file that is there can't be opened (empty: it can). A held or forbidden image was "not a PlayStation 2 disc
// image", which sent players looking for another dump.
std::string why_closed(const std::filesystem::path& file) {
    errno = 0;
    std::FILE* f = open_file(file, "rb");
    if (!f) return std::generic_category().message(errno ? errno : EIO);
    std::fclose(f);
    return {};
}
Identity cannot_open(Identity r, const std::filesystem::path& file, const std::string& why, const std::string& for_what) {
    r.detail = "cannot open " + utf8_path(file) + ": " + why;
    r.message = "Can't open " + utf8_path(file.filename()) + ": another program may have it open, it may not be downloaded from "
                "its cloud folder yet, or it isn't yours to read. Close the other program, or copy the file to another folder, "
                "and choose it again." + for_what;
    return r;
}

}  // namespace

Identity identify(const std::filesystem::path& input, std::string_view build, std::span<const GameInfo> games) {
    Identity r;
    const GameInfo* wanted_build = nullptr;
    if (!build.empty()) {
        for (const GameInfo& g : games)
            if (g.build == build) wanted_build = &g;
        if (!wanted_build) {
            r.exit = 1;
            r.message = "This download asks for a game this recompiler doesn't know.";
            r.detail = "--build \"" + std::string(build) + "\" names no known build";
            return r;
        }
    }
    const std::string for_what = " This download is for " + wanted(wanted_build, games) + ".";
    std::error_code ec;
    const bool folder = std::filesystem::is_directory(input, ec);
    if (!folder && !std::filesystem::is_regular_file(input, ec)) {
        r.message = "There is no file there. Choose your disc image (.iso, raw .bin or single-track .cue)." + for_what;
        return r;
    }
    // A .cue sheet is only a description: what it says wrong, or the track file it names missing, is said as such (not
    // "this isn't a PlayStation 2 disc image", which sent players looking for another dump).
    if (!folder) {
        if (const std::string why = why_closed(input); !why.empty()) return cannot_open(std::move(r), input, why, for_what);
        const auto sheet = disc_sectors::image_file(input);
        if (!sheet) {
            r.detail = sheet.error();
            r.message = "This .cue sheet can't be used: " + sheet.error() + ". Choose the disc image itself (.iso or .bin), or a .cue "
                        "that describes one data track." + for_what;
            return r;
        }
        if (sheet->path != input && !std::filesystem::is_regular_file(sheet->path, ec)) {
            r.detail = "the CUE sheet's track file " + utf8_path(sheet->path) + " is missing";
            r.message = "This .cue sheet names " + utf8_path(sheet->path.filename()) + ", which isn't where the sheet says. Keep the .cue "
                        "and its track file together, or choose the track file itself." + for_what;
            return r;
        }
        if (const std::string why = why_closed(sheet->path); !why.empty()) return cannot_open(std::move(r), sheet->path, why, for_what);
    }

    std::unique_ptr<disc::Disc> d;
    try {
        d = disc::Disc::open(input);
    } catch (const std::exception& e) {
        r.detail = e.what();
        r.message = folder ? "This folder can't be read as a PlayStation 2 disc's files." + for_what
                           : "This file isn't a PlayStation 2 disc image that can be read (ISO 9660 with 2048-byte sectors or raw 2352-byte data sectors)." + for_what;
        return r;
    }
    r.truncated = d->truncated();
    const char* const copy_again = " Copy your disc again, the whole disc (not trimmed), and choose the new image.";

    // SYSTEM.CNF names the program, and so the game.
    const disc::Entry* cnf_file = d->find("/SYSTEM.CNF");
    if (!cnf_file || cnf_file->size > 64 * 1024) {
        r.message = "This isn't a PlayStation 2 game disc (it has no SYSTEM.CNF)." + for_what;
        return r;
    }
    if (!d->readable(*cnf_file)) {
        r.missing.push_back(cnf_file->path);
        r.message = "This disc image is incomplete: it stops before even the disc's first files." + std::string(copy_again);
        return r;
    }
    SystemCnf cnf;
    try {
        cnf = parse_system_cnf(d->read_file(cnf_file->path));
    } catch (const std::exception& e) {
        r.detail = e.what();
        r.message = "This disc's SYSTEM.CNF doesn't start a PlayStation 2 game (is it a PlayStation 1 disc?)." + for_what;
        return r;
    }
    r.id = printable(cnf.serial);
    r.version = printable(cnf.version);
    const GameInfo* g = nullptr;
    for (const GameInfo& known : games)
        if (cnf.elf == "/" + std::string(known.elf)) g = &known;
    const auto another_game = [&] {
        Identity other = r;
        other.exit = 3;
        other.message = "This is another PlayStation 2 game, " + r.id + (r.version.empty() ? "" : " version " + r.version) +
                        what_kind(input, folder, cnf.vmode) + "." + for_what;
        return other;
    };

    // The boot name identifies known releases for diagnostics. A reissue can use a new boot name
    // while retaining a known program, so also check its executable.
    const disc::Entry* elf = d->find(cnf.elf);
    if (!elf || !d->readable(*elf)) {
        if (!g) return another_game();
        r.game = g;
        if (elf) r.missing.push_back(elf->path);
        r.message = std::format("This looks like {} ({}), but its program {} is {}.{}", g->build, g->serial, g->elf,
                                elf ? "past the end of the image: the copy is incomplete" : "missing", copy_again);
        return r;
    }
    // Another version of the game (its program isn't the build this port is made from): said after the dump is
    // checked whole, so that an incomplete copy of it is reported as one (and `missing` filled for build-tokyobus.ps1).
    std::string other_version;
    try {
        if (elf->size > (32u << 20)) {
            if (!g) return another_game();
            throw std::runtime_error(std::string(g->elf) + " is too large for an EE program");
        }
        const std::string sha = sha256_hex(d->read_file(elf->path));
        if (!g) {
            for (const GameInfo& known : games)
                if (sha == known.sha256) {
                    g = &known;
                    break;
                }
            if (!g) return another_game();
        }
        r.game = g;
        r.title = g->build;
        if (sha != g->sha256) {
            // The game (tokyobus/src/main.cpp) is made from one program, its size and its addresses (the frame rate's,
            // frame_rate.cpp), so it can't start another version, even one `qilin lift --unchecked` lifts: the player
            // is told so, and what to report (also on standard error).
            r.detail = std::format("another version: SYSTEM.CNF SHA-256 {}, {} SHA-256 {}", sha256_hex(d->read_file(cnf_file->path)), g->elf, sha);
            other_version = std::format(
                "This is {}, {}{}{}, but not the version this port is made for: its program {} is different (SHA-256 {}). The game "
                "can't play another version yet. Please report it at {}, with this message, so that it can be added.{}",
                g->build, r.id, r.version.empty() ? "" : " version " + r.version, what_kind(input, folder, cnf.vmode), g->elf, sha, kIssues,
                for_what);
        }
    } catch (const std::exception& e) {
        if (!g) return another_game();
        r.title.clear();
        r.game = g;
        r.detail = e.what();
        r.message = std::format("This looks like {}, but its program {} can't be read.{}", g->build, g->elf, copy_again);
        return r;
    }

    // The dump is whole: no file the game reads lies past the end of a trimmed image, none it needs is missing from a
    // folder. Such a disc is unusable (exit 2), whichever game this download wants: the player must dump it again.
    const auto padding = [&](const std::string& path) {
        for (const std::string_view p : g->padding)
            if (p == path) return true;
        return false;
    };
    if (d->is_image()) {
        for (const disc::Entry& e : d->files())
            if (!d->readable(e) && !padding(e.path)) r.missing.push_back(e.path);
    } else {
        for (const std::string_view p : g->required)
            if (!d->find(p)) r.missing.emplace_back(p);
    }
    if (!r.missing.empty()) {
        // No title: the launcher, given a disc for several games, replaces the message of an answer that has one with
        // "This is <title>. This download is for ..." (input.cpp, identify_input), and this message is the one to show.
        r.title.clear();
        if (d->is_image())
            r.message = std::format("This is a copy of {}, but an incomplete one: the image file holds {} of the disc's {}, and the game's "
                                    "{} {} past its end.{}",
                                    describe(*g), gigabytes(d->image_bytes()), gigabytes(uint64_t(d->volume_sectors()) * disc::kSectorSize),
                                    r.missing.size() == 1 ? "file" : "files", file_list(r.missing) + (r.missing.size() == 1 ? " lies" : " lie"),
                                    copy_again);
        else
            r.message = std::format("This folder holds {}, but the game's {} {} missing from it. Copy {} from your disc into it, or choose "
                                    "your disc's .iso file.",
                                    describe(*g), r.missing.size() == 1 ? "file" : "files", file_list(r.missing) + (r.missing.size() == 1 ? " is" : " are"),
                                    r.missing.size() == 1 ? "it" : "them");
        return r;
    }
    if (!other_version.empty()) {
        r.exit = 3;
        r.message = std::move(other_version);
        return r;
    }
    if (wanted_build && wanted_build != g) {
        r.exit = 3;
        r.message = "This is " + describe(*g) + "." + for_what;
        return r;
    }
    r.exit = 0;
    r.message = r.id == g->serial && r.version == g->version
        ? "This is " + describe(*g) + ": the right disc."
        : std::format("This is {}, {} version {}. Its boot program matches {} exactly. This release is experimental.",
                      g->build, r.id, r.version.empty() ? "unknown" : r.version, describe(*g));
    if (r.truncated) r.message += " The image is trimmed, but only of padding the game never reads.";
    return r;
}

namespace {
// The length of the well-formed UTF-8 sequence at s[at] (a byte of 0x80 or more), or 0 if it isn't one.
size_t utf8_sequence(std::string_view s, size_t at) {
    const auto byte = [&](size_t i) { return at + i < s.size() ? static_cast<unsigned char>(s[at + i]) : 0u; };
    const unsigned lead = byte(0);
    const auto tail = [&](size_t i, unsigned lo = 0x80, unsigned hi = 0xBF) { return byte(i) >= lo && byte(i) <= hi; };
    if (lead >= 0xC2 && lead <= 0xDF) return tail(1) ? 2 : 0;
    if (lead >= 0xE0 && lead <= 0xEF) {
        const bool second = lead == 0xE0 ? tail(1, 0xA0) : lead == 0xED ? tail(1, 0x80, 0x9F) : tail(1);
        return second && tail(2) ? 3 : 0;
    }
    if (lead >= 0xF0 && lead <= 0xF4) {
        const bool second = lead == 0xF0 ? tail(1, 0x90) : lead == 0xF4 ? tail(1, 0x80, 0x8F) : tail(1);
        return second && tail(2) && tail(3) ? 4 : 0;
    }
    return 0;
}
}  // namespace

std::string identity_json(const Identity& id) {
    // JSON is UTF-8: a disc's file names (in `missing` and the message) are bytes, so a byte that isn't part of a
    // well-formed sequence becomes U+FFFD rather than making the launcher's parser refuse the whole answer.
    const auto quote = [](std::string_view s) {
        std::string out = "\"";
        for (size_t i = 0; i < s.size(); ++i) {
            const char c = s[i];
            if (c == '"' || c == '\\') out += '\\', out += c;
            else if (static_cast<unsigned char>(c) < 0x20) out += std::format("\\u{:04x}", static_cast<unsigned>(c));
            else if (static_cast<unsigned char>(c) < 0x80) out += c;
            else if (const size_t n = utf8_sequence(s, i)) {
                out += s.substr(i, n);
                i += n - 1;
            } else {
                out += "\\ufffd";
            }
        }
        return out + "\"";
    };
    std::string missing;
    for (const std::string& m : id.missing) missing += (missing.empty() ? "" : ", ") + quote(m);
    return std::format(R"({{"ok": {}, "title": {}, "id": {}, "version": {}, "message": {}, "game": {}, "truncated": {}, "missing": [{}]}})",
                       id.exit == 0, quote(id.title), quote(id.id), quote(id.version), quote(id.message),
                       quote(id.game ? id.game->key : std::string_view()), id.truncated, missing);
}

}  // namespace qilin
