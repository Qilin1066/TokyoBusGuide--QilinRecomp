#pragma once

#include <algorithm>
#include <filesystem>
#include <expected>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "qilin/disc_sectors.hpp"
#include "qilin/path.hpp"

namespace qilin::disc_sectors {

struct ImageFile {
    std::filesystem::path path;
    std::optional<Layout> declared_layout;
    uint64_t track_offset = 0;
};

inline std::string cue_upper(std::string text) {
    for (char& c : text)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return text;
}

inline std::expected<std::string, std::string> cue_file_name(std::string_view fields) {
    const auto trim_spaces = [](std::string_view text) {
        const auto first = text.find_first_not_of(" \t\r");
        if (first == std::string_view::npos) return std::string_view{};
        return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
    };
    fields = trim_spaces(fields);
    const auto split = fields.find_last_of(" \t");
    if (split == std::string_view::npos) return std::unexpected("the CUE FILE must name a BINARY track");
    auto name = trim_spaces(fields.substr(0, split));
    auto type = fields.substr(split + 1);
    if (type.starts_with('"') && type.ends_with('"') && type.size() > 1) type = type.substr(1, type.size() - 2);
    if (name.starts_with('"') && name.ends_with('"') && name.size() > 1) name = name.substr(1, name.size() - 2);
    if (name.empty() || name.find('"') != std::string_view::npos || cue_upper(std::string(type)) != "BINARY")
        return std::unexpected("the CUE FILE must name a BINARY track");
    return std::string(name);
}

inline std::optional<uint64_t> cue_sector(std::string_view time) {
    if (time.size() != 8 || time[2] != ':' || time[5] != ':') return std::nullopt;
    for (const size_t i : {0u, 1u, 3u, 4u, 6u, 7u})
        if (time[i] < '0' || time[i] > '9') return std::nullopt;
    const unsigned minutes = (time[0] - '0') * 10 + (time[1] - '0');
    const unsigned seconds = (time[3] - '0') * 10 + (time[4] - '0');
    const unsigned frames = (time[6] - '0') * 10 + (time[7] - '0');
    if (seconds >= 60 || frames >= 75) return std::nullopt;
    return (uint64_t{minutes} * 60 + seconds) * 75 + frames;
}

// A sheet Notepad saved as "Unicode" (UTF-16, either order, told by its mark) as UTF-8; any other as it is.
inline std::string cue_from_utf16(std::string text) {
    const bool little = text.starts_with("\xff\xfe"), big = text.starts_with("\xfe\xff");
    if ((!little && !big) || text.size() % 2 != 0) return text;
    const auto unit = [&](size_t i) {
        const char32_t first = static_cast<unsigned char>(text[i]), second = static_cast<unsigned char>(text[i + 1]);
        return little ? second << 8 | first : first << 8 | second;
    };
    std::string out;
    for (size_t i = 2; i < text.size(); i += 2) {
        char32_t c = unit(i);
        if (c >= 0xD800 && c < 0xDC00 && i + 2 < text.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) < 0xE000)
            c = 0x10000 + ((c & 0x3FF) << 10) + (unit(i += 2) & 0x3FF);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        if (c < 0x80) {
            out += char(c);
            continue;
        }
        const int more = c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        out += char((0xFF00u >> (more + 1) & 0xFFu) | c >> (6 * more));
        for (int k = more - 1; k >= 0; --k) out += char(0x80u | (c >> (6 * k) & 0x3Fu));
    }
    return out;
}

// INDEX 01 locates logical sector zero within the file. INDEX 00 may
// describe a pregap stored before it.
inline std::expected<ImageFile, std::string> image_file(const std::filesystem::path& chosen) {
    namespace fs = std::filesystem;
    if (cue_upper(utf8_path(chosen.extension())) != ".CUE") return ImageFile{chosen, std::nullopt};
    std::error_code ec;
    const auto size = fs::file_size(chosen, ec);
    if (ec || size > 64 * 1024) return std::unexpected("can't read the CUE sheet or it is larger than 64 KiB");
    std::ifstream sheet(chosen, std::ios::binary);
    if (!sheet) return std::unexpected("can't open the CUE sheet");
    // The whole sheet, then its lines: CR LF, LF, or a lone CR (a sheet written by classic Mac tools) end a line.
    std::string text((std::istreambuf_iterator<char>(sheet)), std::istreambuf_iterator<char>());
    if (sheet.bad()) return std::unexpected("can't read the CUE sheet");
    if (text.starts_with("\xef\xbb\xbf")) text.erase(0, 3);
    else text = cue_from_utf16(std::move(text));
    if (text.find('\0') != std::string::npos) return std::unexpected("the CUE sheet contains a NUL byte");
    std::replace(text.begin(), text.end(), '\r', '\n');
    std::istringstream lines(text);
    ImageFile result;
    bool index = false;
    std::optional<uint64_t> pregap;
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string tag;
        if (!(words >> tag)) continue;
        tag = cue_upper(std::move(tag));
        // PREGAP and POSTGAP describe silence or gaps that are not in the file: the data's place is the same.
        if (tag == "REM" || tag == "TITLE" || tag == "PERFORMER" || tag == "SONGWRITER" || tag == "CATALOG" || tag == "FLAGS" ||
            tag == "ISRC" || tag == "CDTEXTFILE" || tag == "PREGAP" || tag == "POSTGAP")
            continue;
        if (tag == "FILE") {
            if (!result.path.empty()) return std::unexpected("the CUE sheet must name one binary file");
            std::string fields;
            std::getline(words, fields);
            auto name = cue_file_name(fields);
            if (!name) return std::unexpected(name.error());
            std::replace(name->begin(), name->end(), '\\', '/');
            const auto relative = native_path(*name);
            if (name->find(':') != std::string::npos || relative.has_root_path() ||
                std::ranges::find(relative, fs::path("..")) != relative.end())
                return std::unexpected("the CUE track must be beside the sheet or in a subfolder");
            // (With "/" in it nothing opens in a folder given as \\?\C:\..., as the launcher gives a very deep one.)
            result.path = (chosen.parent_path() / relative).make_preferred();
        } else if (tag == "TRACK") {
            std::string number, mode, extra;
            if (result.path.empty() || result.declared_layout || !(words >> number >> mode) || number != "01" || (words >> extra))
                return std::unexpected("the CUE sheet must describe one data track numbered 01");
            mode = cue_upper(std::move(mode));
            if (mode == "MODE1/2048") result.declared_layout = Layout{};
            else if (mode == "MODE1/2352") result.declared_layout = Layout{raw_size, 1};
            else if (mode == "MODE2/2352") result.declared_layout = Layout{raw_size, 2};
            else return std::unexpected("the CUE track must be MODE1/2048, MODE1/2352 or MODE2/2352 Form 1");
        } else if (tag == "INDEX") {
            std::string number, time, extra;
            if (!result.declared_layout || index || !(words >> number >> time) || (words >> extra))
                return std::unexpected("the CUE track needs an INDEX 01 time in MM:SS:FF format");
            const auto sector = cue_sector(time);
            if (!sector) return std::unexpected("invalid CUE track time: " + time);
            if (number == "00" && !pregap) {
                pregap = *sector;
                continue;
            }
            if (number != "01" || (pregap && *pregap > *sector))
                return std::unexpected("the CUE track's INDEX 00 must precede INDEX 01");
            result.track_offset = *sector * result.declared_layout->stride;
            index = true;
        } else {
            return std::unexpected("unsupported CUE directive: " + tag);
        }
    }
    if (!index) return std::unexpected("the CUE sheet needs a FILE, TRACK 01 and INDEX 01");
    return result;
}

inline bool same_layout(Layout a, Layout b) { return a.stride == b.stride && a.mode == b.mode; }

}  // namespace qilin::disc_sectors
