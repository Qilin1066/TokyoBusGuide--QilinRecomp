#pragma once

#include <new>
#include <vector>

#include <vulkan/vulkan_core.h>

namespace qilin::android {

template<class T, class Allocator, class Query>
VkResult enumerate_vulkan(std::vector<T, Allocator>& entries, Query query) {
    // A driver's count can change between the count and fill calls.
    for (unsigned attempt = 0; attempt < 8; ++attempt) {
        uint32_t count = 0;
        auto result = query(&count, nullptr);
        if (result != VK_SUCCESS) return result;
        if (count > entries.max_size()) return VK_ERROR_OUT_OF_HOST_MEMORY;
        try {
            entries.resize(count);
        } catch (const std::bad_alloc&) {
            return VK_ERROR_OUT_OF_HOST_MEMORY;
        }
        if (count == 0) return VK_SUCCESS;
        result = query(&count, entries.data());
        if (result == VK_INCOMPLETE) continue;
        if (result != VK_SUCCESS) return result;
        if (count > entries.size()) return VK_ERROR_INITIALIZATION_FAILED;
        entries.resize(count);
        return VK_SUCCESS;
    }
    return VK_INCOMPLETE;
}

}  // namespace qilin::android
