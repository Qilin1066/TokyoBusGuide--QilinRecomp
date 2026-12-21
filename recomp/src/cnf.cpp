#include "cnf.hpp"

#include <stdexcept>
#include <string_view>

#include "iso.hpp"

namespace qilin {

namespace {
std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
    return s;
}
}  // namespace

SystemCnf parse_system_cnf(std::span<const uint8_t> bytes) {
    if (bytes.size() > 4096) throw std::runtime_error("SYSTEM.CNF is too large (" + std::to_string(bytes.size()) + " bytes)");
    std::string_view text;
    if (!bytes.empty()) text = std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    while (!text.empty() && text.back() == '\0') text.remove_suffix(1);
    if (text.find('\0') != std::string_view::npos) throw std::runtime_error("SYSTEM.CNF contains an embedded NUL");
    SystemCnf cnf;
    size_t at = 0;
    int line_number = 0;
    while (at < text.size()) {
        const size_t end = text.find_first_of("\r\n", at);
        const std::string_view line = trim(text.substr(at, end - at));
        at = end == std::string_view::npos ? text.size() : end + 1;
        if (end != std::string_view::npos && text[end] == '\r' && at < text.size() && text[at] == '\n') ++at;
        ++line_number;
        if (line.empty() || line.front() == '#' || line.front() == ';') continue;
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos)
            throw std::runtime_error("SYSTEM.CNF line " + std::to_string(line_number) + " has no '=': " + std::string(line));
        std::string key(trim(line.substr(0, eq)));
        const std::string value(trim(line.substr(eq + 1)));
        for (char& c : key) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
        if (key == "BOOT2") cnf.boot2 = value;
        else if (key == "VER") cnf.version = value;
        else if (key == "VMODE") cnf.vmode = value;
        cnf.entries.emplace_back(key, value);
    }
    if (cnf.boot2.empty()) throw std::runtime_error("SYSTEM.CNF has no BOOT2 line (not a PS2 game disc?)");
    std::string head = cnf.boot2.substr(0, 7);
    for (char& c : head) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    if (head != "CDROM0:") throw std::runtime_error("BOOT2 is not on the disc: " + cnf.boot2);
    cnf.elf = disc::Disc::normalize(cnf.boot2);
    if (cnf.elf == "/") throw std::runtime_error("SYSTEM.CNF BOOT2 names no executable");
    // "/SLPM_650.32" -> "SLPM-65032"
    std::string name = cnf.elf.substr(cnf.elf.rfind('/') + 1);
    for (char c : name) {
        if (c == '_') cnf.serial.push_back('-');
        else if (c != '.') cnf.serial.push_back(c);
    }
    return cnf;
}

}  // namespace qilin
