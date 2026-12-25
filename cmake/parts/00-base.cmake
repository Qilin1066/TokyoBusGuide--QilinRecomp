# 00-base (part A): what every other fragment builds on.
#
#   qilin_warnings   INTERFACE: our own code's warnings (QILIN_WERROR: as errors)
#   qilin_tool()     a developer tool's macOS floor (13.3: std::format)
#   qilin_paths      INTERFACE: runtime/include (UTF-8 paths and command lines)
#   qilin_report     runtime/src/report.cpp: qilin::rt::log, fatal (every part's messages)
#   the host layer   host/host.cmake (shared): SDL3, the Vulkan headers and volk, Dear ImGui (FetchContent, pinned,
#                    static), and qilin_host_tokyobus (host/: the window, Vulkan, sound, input, the picture's passes);
#                    FreeType
#   qilin_game_icon  Windows: the game's icon, an object the game executables and the player kit link
#
# cmake/toolchain.cmake (included here) sets floating point exact (-ffp-contract=off), the processor presets, the
# lifted code's level, LTO and PGO (qilin_game_target()).

# Minimum compilers for the C++23 language and library features we use: GCC 14, Clang 19, Xcode 16 (AppleClang 16),
# Visual Studio 2022 17.10 (std::expected, std::print, std::ranges, std::string::contains).
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 14)
    message(FATAL_ERROR "GCC ${CMAKE_CXX_COMPILER_VERSION} is too old: C++23 <print> needs GCC 14 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
    message(FATAL_ERROR "Clang ${CMAKE_CXX_COMPILER_VERSION} is too old: needs Clang 19 or newer")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "AppleClang ${CMAKE_CXX_COMPILER_VERSION} is too old: needs Xcode 16 or newer")
elseif(MSVC AND MSVC_VERSION LESS 1940)
    message(FATAL_ERROR "MSVC ${MSVC_VERSION} is too old: needs Visual Studio 2022 17.10 or newer")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "64-bit hosts only (docs/platforms.md)")
endif()
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# iPadOS and iOS: the game's runtime only (the iOS kit). QILIN_IOS is defined for every compile.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(QILIN_IOS ON)
    add_compile_definitions(QILIN_IOS=1)
else()
    set(QILIN_IOS OFF)
endif()

include(${CMAKE_SOURCE_DIR}/cmake/toolchain.cmake)

# ---- The players' downloads (tools/player-kit) ----
option(QILIN_PLAYER_KIT "Build the player kit (tools/player-kit): the games' runtime as archives, for the downloads" OFF)
option(QILIN_REQUIRE_LAUNCHER_TESTS "Require the launcher's build test (CI): a native build, not a cross-compile" OFF)
if(QILIN_REQUIRE_LAUNCHER_TESTS AND CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "the launcher's build test needs a native build")
endif()
if(APPLE AND QILIN_PLAYER_KIT AND "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES)
    # A universal build is neither processor to cmake/toolchain.cmake: its x86-64 half gets the SSSE3 every Intel Mac has.
    add_compile_options("SHELL:-Xarch_x86_64 -mssse3")
endif()

# ---- Warnings for our own targets ----
add_library(qilin_warnings INTERFACE)
if(MSVC)
    target_compile_options(qilin_warnings INTERFACE /W4 /permissive- /utf-8 /Zc:__cplusplus)
    if(QILIN_REAL_MSVC)
        target_compile_options(qilin_warnings INTERFACE /Zc:preprocessor)  # (clang-cl's preprocessor is standard already)
    endif()
    # fopen/strerror etc. are standard C++; MSVC's "use the _s variants" advice is not.
    target_compile_definitions(qilin_warnings INTERFACE _CRT_SECURE_NO_WARNINGS)
    if(QILIN_WERROR)
        target_compile_options(qilin_warnings INTERFACE /WX)
    endif()
else()
    target_compile_options(qilin_warnings INTERFACE -Wall -Wextra -Wpedantic -Wshadow)
    if(QILIN_WERROR)
        target_compile_options(qilin_warnings INTERFACE -Werror)
    endif()
endif()
if(MINGW)
    # Windows 10's API: MinGW's headers default to an older Windows, MSVC's SDK to the newest.
    target_compile_definitions(qilin_warnings INTERFACE _WIN32_WINNT=0x0A00 WINVER=0x0A00)
endif()

# Developer tools on macOS: macOS 13.3 or later (std::format). The runtime itself is built for 10.15 (CMakeLists.txt).
function(qilin_tool target)
    if(APPLE)
        target_compile_options(${target} PRIVATE -mmacosx-version-min=13.3)
        target_link_options(${target} PRIVATE -mmacosx-version-min=13.3)
    endif()
endfunction()

find_package(Threads REQUIRED)

# ---- UTF-8 paths and command lines (runtime/include/qilin/path.hpp, command_line.hpp) ----
add_library(qilin_paths INTERFACE)
target_include_directories(qilin_paths INTERFACE ${CMAKE_SOURCE_DIR}/runtime/include)
if(WIN32)
    target_link_libraries(qilin_paths INTERFACE shell32)  # CommandLineToArgvW: the UTF-16 command line
endif()

# ---- The runtime's messages (report.hpp): log, crash_line, fatal ----
# Its own library, so that every part (the runtime, the machine, the settings, the tools' tests) links one copy:
# qilin_rt (20-runtime) links it rather than compiling report.cpp again.
add_library(qilin_report STATIC ${CMAKE_SOURCE_DIR}/runtime/src/report.cpp)
target_include_directories(qilin_report PUBLIC ${CMAKE_SOURCE_DIR}/runtime/include)
target_link_libraries(qilin_report PUBLIC Threads::Threads PRIVATE qilin_warnings)

# ---- The game's icon and manifest (Windows) ----
# The launcher's icon (tools/player-kit/launcher/launcher.ico) for the games too: an object 40-game links into each
# game executable and the player kit ships as kit/lib/icon.o. launcher.cmake (90-tests-host) declares the same option.
if(WIN32)
    option(QILIN_WINDOWS_RESOURCES "Compile the launcher's and the game's icon and file details (needs windres or rc)" ON)
    if(QILIN_WINDOWS_RESOURCES)
        enable_language(RC)
        add_library(qilin_game_icon OBJECT ${CMAKE_SOURCE_DIR}/tools/player-kit/game_icon.rc)
    elseif(QILIN_PLAYER_KIT)
        message(FATAL_ERROR "the player kit needs QILIN_WINDOWS_RESOURCES=ON (the game's icon)")
    endif()
endif()

# ---- The sources' downloads ----
# A pinned source archive as FetchContent_Declare(... URL ${<out>} URL_HASH SHA256=<sha256>) takes it, downloaded here
# first: a server that refused or broke off once ended the whole configure. Each address in turn, tried again after 5,
# 15 and 45 seconds, and only a file with the pinned hash is kept. Given the source already
# (FETCHCONTENT_SOURCE_DIR_<NAME>, or FETCHCONTENT_FULLY_DISCONNECTED), nothing is downloaded.
function(qilin_fetch_archive out name file sha256)
    list(GET ARGN 0 first)
    set(${out} ${first} PARENT_SCOPE)
    string(TOUPPER ${name} upper)
    if(FETCHCONTENT_SOURCE_DIR_${upper} OR FETCHCONTENT_FULLY_DISCONNECTED)
        return()
    endif()
    set(to ${CMAKE_BINARY_DIR}/_deps/archives/${file})
    set(${out} ${to} PARENT_SCOPE)
    if(EXISTS ${to})
        file(SHA256 ${to} got)
        if(got STREQUAL sha256)
            return()
        endif()
        file(REMOVE ${to})
    endif()
    set(why "")
    foreach(pause 5 15 45 last)
        foreach(url IN LISTS ARGN)
            file(DOWNLOAD ${url} ${to}.partial TLS_VERIFY ON INACTIVITY_TIMEOUT 60 TIMEOUT 600 STATUS status)
            list(GET status 0 code)
            if(code EQUAL 0)
                file(SHA256 ${to}.partial got)
                if(got STREQUAL sha256)
                    file(RENAME ${to}.partial ${to})
                    return()
                endif()
                set(status "it isn't the pinned file: SHA-256 ${got}")
            endif()
            file(REMOVE ${to}.partial)
            message(STATUS "can't download ${url} (${status})")
            string(APPEND why "\n  ${url}: ${status}")
        endforeach()
        if(NOT pause STREQUAL "last")
            message(STATUS "${file}: again in ${pause} s")
            execute_process(COMMAND ${CMAKE_COMMAND} -E sleep ${pause})
        endif()
    endforeach()
    message(FATAL_ERROR "can't download ${file}:${why}")
endfunction()

# ---- FFmpeg (a hook, off) ----
# The PS2's films are MPEG-2 streams the IPU decodes. The plan is a native IPU (tokyobus/src/ipu*, part I); should the
# games' films (tbg2's in CDROM.FPD, if it has any) need a full MPEG-2 decoder instead, cmake/ffmpeg.cmake (the PS3
# sister project's pinned libavcodec build, target qilin_ffmpeg) is kept for it. Its decoder list is RR7's (MPEG-2
# video and ATRAC3plus) and would want trimming first.
option(QILIN_FFMPEG "Build FFmpeg's libavcodec (cmake/ffmpeg.cmake, target qilin_ffmpeg) for MPEG-2 films" OFF)
if(QILIN_FFMPEG)
    include(FetchContent)
    include(${CMAKE_SOURCE_DIR}/cmake/ffmpeg.cmake)
endif()

# ---- The host platform: window, input and audio (SDL3), Vulkan ----
# host/host.cmake, the host layer's build as every port sharing it has it (docs/shared-code.md; Toy Commander's master
# copy, kept identical by tools/shared/sync.py): qilin_file_store, and with QILIN_HOST SDL3, the Vulkan headers and volk
# (which loads Vulkan at run time, so no SDK is needed to build or run), Dear ImGui (the settings menu and the
# launcher), SMAA's and FSR 1's pinned files (${QILIN_THIRD_PARTY}), all fetched at configure time, pinned, static.
include(${CMAKE_SOURCE_DIR}/host/host.cmake)
if(QILIN_HOST)
    # FreeType (the FreeType Licence), for text the renderer or the menu may draw with the games' own fonts: pinned,
    # static, none of its optional parts. (Savannah's file, or SourceForge's copy of the same; the hash is checked.)
    foreach(part ZLIB BZIP2 PNG HARFBUZZ BROTLI)
        set(FT_DISABLE_${part} ON CACHE BOOL "" FORCE)
    endforeach()
    qilin_fetch_archive(qilin_freetype freetype freetype-2.13.3.tar.xz 0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289
        https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz
        https://sourceforge.net/projects/freetype/files/freetype2/2.13.3/freetype-2.13.3.tar.xz/download)
    FetchContent_Declare(freetype
        URL ${qilin_freetype}
        URL_HASH SHA256=0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289)
    set(qilin_saved_shared ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_MakeAvailable(freetype)
    set(BUILD_SHARED_LIBS ${qilin_saved_shared})

    # The host layer, qilin_host_tokyobus: the window, Vulkan, presentation and the picture's passes (SMAA, FSR 1),
    # sound, input, the data folder. QILIN_APP is "tokyobus" (TOKYOBUS_SAVE_DIR); the program names the game's own
    # folder, tokyobus1 or tokyobus2, with set_app_name. No DATA_BESIDE: the saves stay in the per-user folder.
    qilin_host_library(tokyobus "Tokyo Bus Guide")
    target_link_libraries(qilin_host_tokyobus PUBLIC qilin_paths)  # (the game's code reaches path.hpp through it)
endif()

# ---- The game's side of part A: settings, pause, texture packs, fault reports, trace, profile; the settings menu ----
# Built always (CI compiles them), for 40-game to link into tokyobus_tbg1 and tokyobus_tbg2 (docs/settings.md).
#   tokyobus_settings  tokyobus/src/{settings,pause,texture_packs,fault,trace,host_profile,save_history,frame_tools}.cpp: no
#                      window, no GPU
#   tokyobus_window    tokyobus/src/menu.cpp: the F1 menu (Dear ImGui over the display); needs QILIN_HOST
add_library(tokyobus_settings STATIC
    ${CMAKE_SOURCE_DIR}/tokyobus/src/settings.cpp ${CMAKE_SOURCE_DIR}/tokyobus/src/pause.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/texture_packs.cpp ${CMAKE_SOURCE_DIR}/tokyobus/src/fault.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/trace.cpp ${CMAKE_SOURCE_DIR}/tokyobus/src/host_profile.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/save_history.cpp ${CMAKE_SOURCE_DIR}/tokyobus/src/frame_tools.cpp)
# (host/include for picture.hpp, pad.hpp and image.hpp. texture_packs.cpp's PNG reader and writer are qilin_host_tokyobus's
# image.cpp, linked by the game; the texture tests stand in their own.)
target_include_directories(tokyobus_settings PUBLIC ${CMAKE_SOURCE_DIR}/tokyobus/src ${CMAKE_SOURCE_DIR}/host/include)
target_link_libraries(tokyobus_settings PUBLIC qilin_report qilin_paths Threads::Threads tokyobus_wheel_core PRIVATE qilin_file_store qilin_warnings)
if(WIN32)
    target_link_libraries(tokyobus_settings PRIVATE dbghelp)  # (TOKYOBUS_PROFILE's names of the host's own functions)
    target_link_libraries(tokyobus_settings PRIVATE winmm)    # (use_fine_timers' timeBeginPeriod)
endif()
qilin_game_target(tokyobus_settings)
if(QILIN_HOST)
    add_library(tokyobus_window STATIC ${CMAKE_SOURCE_DIR}/tokyobus/src/menu.cpp)
    target_link_libraries(tokyobus_window PUBLIC tokyobus_settings tokyobus_wheel qilin_host_tokyobus qilin_imgui SDL3::SDL3-static PRIVATE qilin_file_store qilin_warnings)
    target_compile_definitions(tokyobus_window PRIVATE TOKYOBUS_VERSION="${PROJECT_VERSION}")
    qilin_game_target(tokyobus_window)
    if(NOT QILIN_REAL_MSVC)
        target_compile_options(tokyobus_window PRIVATE -Wno-missing-field-initializers)
    endif()
endif()
