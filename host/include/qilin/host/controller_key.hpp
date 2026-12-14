#pragma once

#include <algorithm>
#include <map>
#include <string_view>
#include <string>
#include <vector>

namespace qilin::host {

// Match a previously seen device path before falling back to connection order.
// A family identifies a controller by its GUID and serial or its GUID and name.
inline std::string controller_key(const std::string& family, const char* path, const std::vector<std::string>& open,
                           const std::map<std::string, std::string>& last_paths) {
    const auto unused = [&](const std::string& key) { return std::find(open.begin(), open.end(), key) == open.end(); };
    const auto key_family = [](std::string_view key) -> std::string_view {
        const auto split = key.rfind(':');
        if (split == key.npos) return {};
        const auto index = key.substr(split + 1);
        if (index.empty() || index.find_first_not_of("0123456789") != index.npos) return {};
        return key.substr(0, split);
    };
    const auto model_end = family.find(':');
    const auto model = std::string_view(family).substr(0, model_end == family.npos ? 0 : model_end + 1);
    const auto identity = std::string_view(family).substr(model.size());
    const auto anonymous = [&](std::string_view identifier) {
        return identifier.starts_with("n:") || (model == "wii:" && identifier.starts_with("p:"));
    };
    const bool known_serial = identity.starts_with("s:");
    const std::string* remembered = nullptr;
    unsigned remembered_count = 0;
    for (const auto& [key, last] : last_paths) {
        if (key_family(key) == family) {
            remembered = &key;
            ++remembered_count;
        }
    }
    if (path && *path) {
        const auto same_path = [path](std::string_view last) {
#if defined(_WIN32)
            // SDL's Windows HID paths can vary in ASCII case. Preserve case on POSIX.
            const std::string_view current(path);
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
            return std::equal(last.begin(), last.end(), current.begin(), current.end(),
                              [&](char a, char b) { return lower(a) == lower(b); });
#else
            return last == path;
#endif
        };
        const auto other_serial = [&](const auto& entry) {
            const auto saved = key_family(entry.first);
            return saved != family && saved.starts_with(model) && saved.substr(model.size()).starts_with("s:") &&
                   same_path(entry.second);
        };
        const bool allow_compatible = !model.empty() &&
            (!known_serial || !std::any_of(last_paths.begin(), last_paths.end(), other_serial));
        const std::string* match = nullptr;
        unsigned best_rank = 0;
        unsigned matches = 0;
        for (const auto& [key, last] : last_paths) {
            const auto saved = key_family(key);
            if (saved.empty() || !same_path(last)) continue;
            unsigned rank = 0;
            if (saved == family) {
                rank = last == path ? 3 : 2;
            } else if (allow_compatible && saved.starts_with(model) &&
                       (anonymous(identity) || anonymous(saved.substr(model.size())))) {
                rank = 1;
            }
            if (rank == 0 || rank < best_rank) continue;
            if (rank > best_rank) {
                best_rank = rank;
                matches = 0;
            }
            match = &key;
            ++matches;
        }
        // Equal matches cannot identify a device. An occupied match also
        // cannot be reassigned to a different controller on the same path.
        if (matches == 1 && unused(*match)) return *match;
    }

    // A single explicitly identified controller can move to a new port
    // without changing its key, even if its saved slot number is not zero.
    if (known_serial && remembered_count == 1 && unused(*remembered)) return *remembered;

    // Unknown anonymous paths and duplicate serials get an unreserved key.
    const bool reserve_paths = anonymous(identity) || remembered_count > 1;
    const std::string numbered = family + ":";
    for (unsigned index = 0;; ++index) {
        std::string key = numbered + std::to_string(index);
        if (unused(key) && (!reserve_paths || !last_paths.contains(key))) return key;
    }
}

}  // namespace qilin::host
