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
    const std::string numbered = family + ":";
    if (path && *path) {
        // Keep exact family and path matches ahead of all compatibility lookups.
        for (const auto& [key, last] : last_paths)
            if (last == path && key.starts_with(numbered) && unused(key)) return key;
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
        const auto unique_on_path = [&](const auto& compatible) -> const std::string* {
            const std::string* match = nullptr;
            for (const auto& [key, last] : last_paths) {
                if (!compatible(key) || !same_path(last) || !unused(key)) continue;
                if (match) return nullptr;
                match = &key;
            }
            return match;
        };
        if (const auto* key = unique_on_path([&](const std::string& key) { return key.starts_with(numbered); }))
            return *key;
        // A driver can change a display name or report a serial only on some
        // opens. Reuse the transport's anonymous binding within the same model,
        // but never equate two different known serial numbers.
        const auto model_end = family.find(':');
        if (model_end != std::string::npos) {
            const std::string_view model(family.data(), model_end + 1);
            const std::string_view identity = std::string_view(family).substr(model.size());
            const auto compatible = [&](std::string_view key) {
                if (!key.starts_with(model)) return false;
                const auto saved = key.substr(model.size());
                const bool anonymous = identity.starts_with("n:") || (model == "wii:" && identity.starts_with("p:"));
                const bool saved_anonymous = saved.starts_with("n:") || (model == "wii:" && saved.starts_with("p:"));
                return anonymous || saved_anonymous;
            };
            const bool other_serial = identity.starts_with("s:") &&
                std::any_of(last_paths.begin(), last_paths.end(), [&](const auto& entry) {
                    const std::string_view key(entry.first);
                    return key.starts_with(model) && key.substr(model.size()).starts_with("s:") &&
                           !key.starts_with(numbered) && same_path(entry.second);
                });
            if (!other_serial)
                if (const auto* key = unique_on_path(compatible)) return *key;
        }
    }
    // A known anonymous device is identified by its transport path. Do not give
    // its key to a controller arriving on an unknown path. A unique serial can
    // follow the same controller to another port.
    bool reserve_paths = family.find(":n:") != std::string::npos;
    if (!reserve_paths) {
        unsigned remembered = 0;
        for (const auto& [key, last] : last_paths) {
            if (key.starts_with(numbered) && ++remembered == 2) {
                reserve_paths = true;
                break;
            }
        }
    }
    for (unsigned index = 0;; ++index) {
        std::string key = numbered + std::to_string(index);
        if (unused(key) && (!reserve_paths || !last_paths.contains(key))) return key;
    }
}

}  // namespace qilin::host
