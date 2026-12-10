# TokyoBusGuide--QilinRecomp: static recompilation of Tokyo Bus Guide and Tokyo Bus Guide 2 (PlayStation 2).
# The build is split into fragments, one per part of the project (docs/architecture.md), included in name order.
cmake_minimum_required(VERSION 3.28)

# macOS: what players run (the runtime) is built for macOS 10.15, the oldest macOS a Vulkan 1.3 MoltenVK runs on; so
# runtime code avoids std::format, which Apple's libc++ only has from 13.3. The developer tools (qilin, the tests) need
# 13.3 and are built for it (qilin_tool(), cmake/parts/00-base.cmake).
if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 10.15 CACHE STRING "oldest macOS the runtime runs on")
endif()
# iPadOS and iOS (-DCMAKE_SYSTEM_NAME=iOS, tools/player-kit/ios.cmake): iOS 16.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 16.0 CACHE STRING "oldest iOS the runtime runs on")
endif()

# The single source of the version number (CHANGELOG.md).
project(TokyoBusGuideQilinRecomp VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

option(QILIN_WERROR "Treat warnings as errors" OFF)
option(QILIN_HOST "Build the window, sound and input layer (SDL3, Vulkan)" ON)

enable_testing()

file(GLOB QILIN_PARTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/parts/*.cmake")
list(SORT QILIN_PARTS)
foreach(part IN LISTS QILIN_PARTS)
    include("${part}")
endforeach()
