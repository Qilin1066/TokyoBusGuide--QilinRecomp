#include <cstddef>
#include <cstdio>

#include "../vulkan_enumeration.hpp"

namespace {
template<class T>
struct RefuseAllocation {
    using value_type = T;
    T* allocate(std::size_t) { throw std::bad_alloc{}; }
    void deallocate(T*, std::size_t) noexcept {}
};

bool check(bool passed, const char* name) {
    if (!passed) std::fprintf(stderr, "Turnip enumeration: %s failed\n", name);
    return passed;
}
}

int main() {
    using qilin::android::enumerate_vulkan;
    std::vector<int> entries;
    uint32_t count_calls = 0, fills = 0;
    const auto growing = [&](uint32_t* count, int* values) {
        if (!values) {
            *count = ++count_calls;
            return VK_SUCCESS;
        }
        ++fills;
        if (*count == 1) return VK_INCOMPLETE;
        values[0] = 3;
        values[1] = 8;
        return VK_SUCCESS;
    };
    bool passed = check(enumerate_vulkan(entries, growing) == VK_SUCCESS && entries == std::vector{3, 8} &&
                            count_calls == 2 && fills == 2, "retry a growing list");
    fills = 0;
    const auto unstable = [&](uint32_t* count, int* values) {
        *count = 1;
        if (!values) return VK_SUCCESS;
        ++fills;
        return VK_INCOMPLETE;
    };
    passed &= check(enumerate_vulkan(entries, unstable) == VK_INCOMPLETE && fills == 8, "bound retries");
    const auto inconsistent = [](uint32_t* count, int* values) {
        *count = values ? 2 : 1;
        return VK_SUCCESS;
    };
    passed &= check(enumerate_vulkan(entries, inconsistent) == VK_ERROR_INITIALIZATION_FAILED,
                    "reject a reported count larger than the buffer");
    std::vector<int, RefuseAllocation<int>> exhausted;
    fills = 0;
    VkResult exhausted_result = VK_ERROR_UNKNOWN;
    try {
        exhausted_result = enumerate_vulkan(exhausted, unstable);
    } catch (const std::bad_alloc&) {
        // An exception escaping the enumeration would bypass Vulkan cleanup.
    }
    passed &= check(exhausted_result == VK_ERROR_OUT_OF_HOST_MEMORY && fills == 0,
                    "return a Vulkan error when allocation fails before the fill call");
    return passed ? 0 : 1;
}
