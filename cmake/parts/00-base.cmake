# 00-base (part A): what every other fragment builds on.
#
#   qilin_warnings   INTERFACE: our own code's warnings (QILIN_WERROR: as errors)
#   qilin_tool()     a developer tool's macOS floor (13.3: std::format)
#   qilin_paths      INTERFACE: runtime/include (UTF-8 paths and command lines)
#   qilin_report     runtime/src/report.cpp: qilin::rt::log, fatal (every part's messages)
#   the host layer   SDL3, the Vulkan headers and volk, Dear ImGui, FreeType (FetchContent, pinned, static), and
#                    qilin_host (host/: the window, Vulkan, sound, input, the picture's passes)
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

# ---- The game's icon (Windows) ----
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
# Fetched at configure time, pinned, built statically: SDL3, the Vulkan headers and volk (which loads Vulkan at run time,
# so no SDK is needed to build or run), Dear ImGui (the settings menu and the launcher), FreeType.
if(QILIN_HOST)
    include(FetchContent)
    set(FETCHCONTENT_QUIET ON)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)  # synthetic input: not needed
    if(QILIN_IOS)
        # Not used on iPadOS: OpenGL ES, the camera, and HIDAPI (its Bluetooth controllers would need a Bluetooth
        # permission; controllers come through Apple's GameController).
        set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
        set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
        set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
    endif()
    FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL GIT_TAG release-3.4.20 GIT_SHALLOW ON)
    FetchContent_Declare(VulkanHeaders GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers
                         GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON)
    # volk is one C file: fetched without its own CMake project (SOURCE_SUBDIR points nowhere).
    FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON
                         SOURCE_SUBDIR no-cmake)
    FetchContent_MakeAvailable(SDL3 VulkanHeaders volk)
    # SDL's Wayland protocol headers, made from its own XML, before the system's (zig's compiler, the Linux download's,
    # searches /usr/include first, whose older wayland-client-protocol.h lacks what SDL uses).
    if(TARGET SDL3-static AND EXISTS "${sdl3_BINARY_DIR}/wayland-generated-protocols" AND NOT MSVC)
        target_compile_options(SDL3-static BEFORE PRIVATE "-iquote${sdl3_BINARY_DIR}/wayland-generated-protocols")
    endif()
    add_library(qilin_volk STATIC ${volk_SOURCE_DIR}/volk.c)
    target_include_directories(qilin_volk PUBLIC ${volk_SOURCE_DIR})
    target_link_libraries(qilin_volk PUBLIC Vulkan::Headers ${CMAKE_DL_LIBS})
    target_compile_definitions(qilin_volk PUBLIC VK_NO_PROTOTYPES)
    if(QILIN_IOS)
        # MoltenVK linked statically: volk's pointers go into namespace volk (VOLK_NAMESPACE, volk.c compiled as C++),
        # given MoltenVK's vkGetInstanceProcAddr (host/src/moltenvk.cpp); the surface is a Metal layer's.
        set_source_files_properties(${volk_SOURCE_DIR}/volk.c PROPERTIES LANGUAGE CXX)
        target_compile_definitions(qilin_volk PUBLIC VOLK_NAMESPACE VK_USE_PLATFORM_METAL_EXT)
    endif()

    # Dear ImGui (MIT), the sister projects' commit (v1.93.0): its core and its SDL3 and Vulkan backends. Its Vulkan
    # backend loads its functions through volk (no prototypes).
    FetchContent_Declare(imgui
        URL https://github.com/ocornut/imgui/archive/c1aaac65e896a45f81f47a4d68f9959e0f86c859.tar.gz
        URL_HASH SHA256=b3d8f99838bb3ff05e14185562345f85e00c032da4d8fc277608d7898d847114)
    FetchContent_MakeAvailable(imgui)
    add_library(qilin_imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp ${imgui_SOURCE_DIR}/imgui_draw.cpp ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp)
    target_include_directories(qilin_imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
    target_compile_definitions(qilin_imgui PUBLIC IMGUI_IMPL_VULKAN_NO_PROTOTYPES VK_NO_PROTOTYPES IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
    target_link_libraries(qilin_imgui PUBLIC SDL3::SDL3-static Vulkan::Headers)
    if(MSVC)
        target_compile_options(qilin_imgui PRIVATE /W0)  # third-party code: its warnings aren't ours
    else()
        target_compile_options(qilin_imgui PRIVATE -w)
    endif()

    # FreeType (the FreeType Licence), for text the renderer or the menu may draw with the games' own fonts: pinned,
    # static, none of its optional parts. (Savannah's file, or SourceForge's copy of the same; the hash is checked.)
    foreach(part ZLIB BZIP2 PNG HARFBUZZ BROTLI)
        set(FT_DISABLE_${part} ON CACHE BOOL "" FORCE)
    endforeach()
    FetchContent_Declare(freetype
        URL https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz
            https://sourceforge.net/projects/freetype/files/freetype2/2.13.3/freetype-2.13.3.tar.xz/download
        URL_HASH SHA256=0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289)
    set(qilin_saved_shared ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_MakeAvailable(freetype)
    set(BUILD_SHARED_LIBS ${qilin_saved_shared})

    # SMAA's tables and AMD FSR 1's constants (both MIT), for the passes before the picture is shown (host/src/post.cpp):
    # the files named in host/shaders/post/third_party.txt, each fetched once and checked against its SHA-256.
    set(QILIN_POST_SOURCES ${CMAKE_BINARY_DIR}/_deps/qilin_post)
    file(STRINGS ${CMAKE_SOURCE_DIR}/host/shaders/post/third_party.txt post_pins REGEX "^[0-9a-f]")
    foreach(pin IN LISTS post_pins)
        separate_arguments(pin)
        list(GET pin 0 pin_hash)
        list(GET pin 1 pin_path)
        list(GET pin 2 pin_url)
        if(NOT EXISTS ${QILIN_POST_SOURCES}/${pin_path})
            file(DOWNLOAD ${pin_url} ${QILIN_POST_SOURCES}/${pin_path} EXPECTED_HASH SHA256=${pin_hash} TLS_VERIFY ON)
        endif()
    endforeach()

    # The host layer. Its shaders are SPIR-V compiled ahead into host/src/shaders.inc and post_shaders.inc (from
    # host/shaders: present.vert, plain.frag, crt.frag, post/fsr.comp, post/smaa.glsl), so no shader compiler is needed.
    set(qilin_host_dir ${CMAKE_SOURCE_DIR}/host)
    add_library(qilin_host STATIC ${qilin_host_dir}/src/vulkan.cpp ${qilin_host_dir}/src/display.cpp ${qilin_host_dir}/src/post.cpp
                ${qilin_host_dir}/src/fsr_constants.cpp ${qilin_host_dir}/src/audio.cpp ${qilin_host_dir}/src/paths.cpp
                ${qilin_host_dir}/src/capture.cpp ${qilin_host_dir}/src/image.cpp ${qilin_host_dir}/src/cache_file.cpp
                ${qilin_host_dir}/src/pipeline_cache.cpp)
    target_include_directories(qilin_host PUBLIC ${qilin_host_dir}/include PRIVATE ${QILIN_POST_SOURCES})
    target_link_libraries(qilin_host PUBLIC qilin_volk qilin_paths PRIVATE SDL3::SDL3-static qilin_warnings)
    if(QILIN_IOS)
        target_sources(qilin_host PRIVATE ${qilin_host_dir}/src/ios.cpp ${qilin_host_dir}/src/moltenvk.cpp)
        set_source_files_properties(${qilin_host_dir}/src/ios.cpp PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
    # Vulkan structures are written {sType} with the rest zeroed: that's the idiom, not a mistake.
    if(NOT QILIN_REAL_MSVC)  # (clang-cl too)
        set_source_files_properties(${qilin_host_dir}/src/vulkan.cpp ${qilin_host_dir}/src/display.cpp ${qilin_host_dir}/src/post.cpp
                                    ${qilin_host_dir}/src/audio.cpp ${qilin_host_dir}/src/paths.cpp ${qilin_host_dir}/tests/vktest.cpp
                                    ${qilin_host_dir}/src/pipeline_cache.cpp
                                    PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
    # AMD's header, built for the CPU: its warnings aren't ours.
    set_source_files_properties(${qilin_host_dir}/src/fsr_constants.cpp PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W0,-w>")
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
# (host/include for picture.hpp, pad.hpp and image.hpp. texture_packs.cpp's PNG reader and writer are qilin_host's
# image.cpp, linked by the game; the texture tests stand in their own.)
target_include_directories(tokyobus_settings PUBLIC ${CMAKE_SOURCE_DIR}/tokyobus/src ${CMAKE_SOURCE_DIR}/host/include)
target_link_libraries(tokyobus_settings PUBLIC qilin_report qilin_paths Threads::Threads tokyobus_wheel_core PRIVATE qilin_warnings)
if(WIN32)
    target_link_libraries(tokyobus_settings PRIVATE dbghelp)  # (TOKYOBUS_PROFILE's names of the host's own functions)
endif()
qilin_game_target(tokyobus_settings)
if(QILIN_HOST)
    add_library(tokyobus_window STATIC ${CMAKE_SOURCE_DIR}/tokyobus/src/menu.cpp)
    target_link_libraries(tokyobus_window PUBLIC tokyobus_settings tokyobus_wheel qilin_host qilin_imgui SDL3::SDL3-static PRIVATE qilin_warnings)
    target_compile_definitions(tokyobus_window PRIVATE TOKYOBUS_VERSION="${PROJECT_VERSION}")
    qilin_game_target(tokyobus_window)
    if(NOT QILIN_REAL_MSVC)
        target_compile_options(tokyobus_window PRIVATE -Wno-missing-field-initializers)
    endif()
endif()
