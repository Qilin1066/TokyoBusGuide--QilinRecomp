#pragma once

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace qilin::host {

// Match a previously seen device path before falling back to connection order.
// A family identifies a controller by its GUID and serial or its GUID and name.
inline std::string controller_key(const std::string& family, const char* path, const std::vector<std::string>& open,
                           const std::map<std::string, std::string>& last_paths) {
    const auto unused = [&](const std::string& key) { return std::find(open.begin(), open.end(), key) == open.end(); };
    const std::string numbered = family + ":";
    if (path && *path)
        for (const auto& [key, last] : last_paths)
            if (last == path && key.starts_with(numbered) && unused(key)) return key;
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
