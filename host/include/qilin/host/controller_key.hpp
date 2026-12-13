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
    for (unsigned index = 0;; ++index) {
        std::string key = numbered + std::to_string(index);
        if (unused(key)) return key;
    }
}

}  // namespace qilin::host
