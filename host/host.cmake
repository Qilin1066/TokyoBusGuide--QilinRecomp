# The host layer's build (host/): the same file in every port that carries the
# host group, the Dreamcast ports and Tokyo Bus Guide (docs/shared-code.md;
# tools/shared/sync.py keeps the copies identical). Included after
# qilin_warnings and QILIN_IOS exist, from the top CMakeLists.txt or a file it
# includes (paths here are this folder's, so either works). It defines:
#   qilin_file_store                 checked file storage (no SDL or Vulkan), and its test;
#   option QILIN_HOST                and with it: SDL3, the Vulkan headers, volk (qilin_volk),
#                                    Dear ImGui (qilin_imgui), FSR 1 and SMAA's files
#                                    (QILIN_THIRD_PARTY), fetched and pinned;
#   qilin_host_library(<game> <title> [DATA_BESIDE])
#                                    qilin_host_<game>: the window, Vulkan, sound and pads, with
#                                    the game's short name (QILIN_APP: messages, the data folder)
#                                    and title (QILIN_APP_TITLE). DATA_BESIDE: a build of the game
#                                    outside a launcher's kit keeps its data in data/ beside it
#                                    on Windows (paths.cpp). Its own variable for the data
#                                    folder is <GAME>_SAVE_DIR (the short name in capitals);
#   qilin_host_tests(<game> [DATA_BESIDE] [KIT_GAME <name>] [EXE <name>])
#                                    the host layer's tests, built with qilin_host_<game>.
#                                    KIT_GAME: the launcher's name for the game, where a program
#                                    carrying several games gives it set_app_name (the data
#                                    folder's name); EXE: the game program's name (both <game>
#                                    if not given), for the portable data folder's test.
set(QILIN_HOST_DIR ${CMAKE_CURRENT_LIST_DIR})

# ---- Checked file storage: whole files through a temporary, read with their size checked ----
# Independent of SDL and Vulkan: the settings, the saves' history, flash memory.
# With them, waiting for memory another program has taken (short_memory.hpp), and the file writer: the files written during play (settings, F9's capture) on a thread of their own,
# counted for a crash to wait for (writes_under_way.hpp).
find_package(Threads REQUIRED)
add_library(qilin_file_store STATIC ${QILIN_HOST_DIR}/src/file_store.cpp ${QILIN_HOST_DIR}/src/file_writer.cpp
    ${QILIN_HOST_DIR}/src/short_memory.cpp ${QILIN_HOST_DIR}/src/writes_under_way.cpp ${QILIN_HOST_DIR}/src/thread_priority.cpp
    ${QILIN_HOST_DIR}/src/sent_messages.cpp)
target_include_directories(qilin_file_store PUBLIC ${QILIN_HOST_DIR}/include)
target_link_libraries(qilin_file_store PRIVATE qilin_warnings PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
add_executable(qilin_file_store_test ${QILIN_HOST_DIR}/tests/file_store_test.cpp)
target_link_libraries(qilin_file_store_test PRIVATE qilin_file_store qilin_warnings)
add_test(NAME qilin_file_store_test COMMAND qilin_file_store_test)
add_executable(qilin_file_writer_test ${QILIN_HOST_DIR}/tests/file_writer_test.cpp)
target_link_libraries(qilin_file_writer_test PRIVATE qilin_file_store qilin_warnings)
add_test(NAME qilin_file_writer_test COMMAND qilin_file_writer_test)
# The threads a picture waits for, ahead of the rest (thread_priority.hpp).
add_executable(qilin_thread_priority_test ${QILIN_HOST_DIR}/tests/thread_priority_test.cpp)
target_link_libraries(qilin_thread_priority_test PRIVATE qilin_file_store qilin_warnings)
add_test(NAME qilin_thread_priority_test COMMAND qilin_thread_priority_test)
add_test(NAME qilin_thread_priority_off_test COMMAND qilin_thread_priority_test off)
set_tests_properties(qilin_thread_priority_off_test PROPERTIES ENVIRONMENT "QILIN_PRIORITY=normal")

# ---- The host platform: window, input and audio (SDL3), Vulkan ----
# The sister projects' host layer (PunchOutWii--QilinRecomp's host/). Fetched at
# configure time, pinned, built statically: SDL3, the Vulkan headers and volk
# (which loads Vulkan at run time, so no SDK is needed to build or run).
option(QILIN_HOST "Build the host platform layer (window, Vulkan, input, audio)" ON)
if(NOT QILIN_HOST)
    return()
endif()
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
    # Not used on iPadOS: OpenGL ES (no OpenGL anywhere), the camera, and
    # HIDAPI, whose Bluetooth controllers would need a Bluetooth
    # permission; controllers come through Apple's GameController.
    set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
    set(SDL_CAMERA OFF CACHE BOOL "" FORCE)
    set(SDL_HIDAPI OFF CACHE BOOL "" FORCE)
elseif(ANDROID)
    # The game draws with Vulkan. SDL's OpenGL ES renderer would need
    # libGLESv2 and libEGL in the link the phone makes of the game
    # (DeviceBuild.java), which the APK's kit doesn't carry.
    set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL GIT_TAG release-3.4.20 GIT_SHALLOW ON)
FetchContent_Declare(VulkanHeaders GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers
                     GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON)
# volk is one C file: fetched without its own CMake project (SOURCE_SUBDIR points nowhere).
FetchContent_Declare(volk GIT_REPOSITORY https://github.com/zeux/volk GIT_TAG vulkan-sdk-1.4.363.0 GIT_SHALLOW ON
                     SOURCE_SUBDIR no-cmake)
FetchContent_MakeAvailable(SDL3 VulkanHeaders volk)
# SDL's Wayland protocol headers, made from its own XML, before the
# system's: SDL adds them as a system folder, and zig's compiler (the
# Linux download's) searches the system's /usr/include first, whose
# older wayland-client-protocol.h lacks what SDL uses
# (WL_KEYBOARD_KEY_STATE_REPEATED). SDL includes them in quotes, and
# -iquote folders come before every -I and -isystem one. (An option, not
# an include folder: CMake would merge that into SDL's system one.)
if(TARGET SDL3-static AND EXISTS "${sdl3_BINARY_DIR}/wayland-generated-protocols" AND NOT MSVC)
    target_compile_options(SDL3-static BEFORE PRIVATE "-iquote${sdl3_BINARY_DIR}/wayland-generated-protocols")
endif()
add_library(qilin_volk STATIC ${volk_SOURCE_DIR}/volk.c)
target_include_directories(qilin_volk PUBLIC ${volk_SOURCE_DIR})
target_link_libraries(qilin_volk PUBLIC Vulkan::Headers ${CMAKE_DL_LIBS})
target_compile_definitions(qilin_volk PUBLIC VK_NO_PROTOTYPES)
if(QILIN_IOS)
    # MoltenVK is linked in statically (iOS has no dlopen for it), and
    # its library defines every Vulkan function under its own name: volk's
    # pointers of the same names go into namespace volk (VOLK_NAMESPACE,
    # which compiles volk.c as C++), and volk is given MoltenVK's
    # vkGetInstanceProcAddr (host/src/moltenvk.cpp). The window's
    # surface is a Metal layer's (VK_EXT_metal_surface).
    set_source_files_properties(${volk_SOURCE_DIR}/volk.c PROPERTIES LANGUAGE CXX)
    target_compile_definitions(qilin_volk PUBLIC VOLK_NAMESPACE VK_USE_PLATFORM_METAL_EXT)
endif()

# Dear ImGui (MIT) for the settings menu, as the other Qilin recomps draw
# theirs: the same commit (v1.93.0), its core and its SDL3 and Vulkan
# backends, fetched and pinned. Its Vulkan backend loads its functions
# through volk (no prototypes). Where a proxy refuses the archive, clone it
# at that commit and configure with -DFETCHCONTENT_SOURCE_DIR_IMGUI=<clone>.
include(${CMAKE_CURRENT_LIST_DIR}/fetch_file.cmake)
qilin_declare_archive(imgui https://github.com/ocornut/imgui/archive/c1aaac65e896a45f81f47a4d68f9959e0f86c859.tar.gz
    b3d8f99838bb3ff05e14185562345f85e00c032da4d8fc277608d7898d847114)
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

# SMAA 1x and AMD FidelityFX FSR 1 for the picture (host/src/post.cpp, host/src/smaa,
# host/src/fsr): the upstream files the port builds with, downloaded once at their pinned
# commits and checked by hash (both MIT: host/THIRD_PARTY.md). Their shaders are compiled once
# to SPIR-V and committed (tools/fsr_spirv.sh, tools/smaa_spirv.sh); the player kit carries
# their licences from ${QILIN_THIRD_PARTY}/smaa/LICENSE.txt and fsr1/LICENSE.txt.
set(QILIN_THIRD_PARTY ${CMAKE_BINARY_DIR}/third_party)
set(fsr https://raw.githubusercontent.com/GPUOpen-Effects/FidelityFX-FSR/a21ffb8f6c13233ba336352bdff293894c706575)
set(smaa https://raw.githubusercontent.com/iryoku/smaa/71c806a838bdd7d517df19192a20f0c61b3ca29d)
qilin_fetch_file(${fsr}/ffx-fsr/ffx_a.h ${QILIN_THIRD_PARTY}/fsr1/ffx_a.h f60e2722fcd13989523b9164d776ab382b3692791767f3bf8bb19967f763f3fb)
qilin_fetch_file(${fsr}/ffx-fsr/ffx_fsr1.h ${QILIN_THIRD_PARTY}/fsr1/ffx_fsr1.h 93c3922362ea7fc99cbcc698ca30c98de4f8c246d1fbb0b09e015ddef38ce3a5)
qilin_fetch_file(${fsr}/license.txt ${QILIN_THIRD_PARTY}/fsr1/LICENSE.txt db089274ce766da70f5b7d791029c3486f9f9e27c8c79c652689603d3192e802)
qilin_fetch_file(${smaa}/Textures/AreaTex.h ${QILIN_THIRD_PARTY}/smaa/AreaTex.h 1933bf43ce86ba71f7ed5f0fa94b148610c634dc3395b9bc67a817d51ee73af2)
qilin_fetch_file(${smaa}/Textures/SearchTex.h ${QILIN_THIRD_PARTY}/smaa/SearchTex.h 1fac315ab5f87b60083c9b8387af17f056204d3d1bf21500f2acc5b3e8c1a37a)
qilin_fetch_file(${smaa}/SMAA.hlsl ${QILIN_THIRD_PARTY}/smaa/SMAA.hlsl 4db53d92ef0b45661f8450303589ffabce93c352cae4282a6f32dd2b80efbeb9)
qilin_fetch_file(${smaa}/LICENSE.txt ${QILIN_THIRD_PARTY}/smaa/LICENSE.txt 2b848b67ba50ac40b53e11cf1ccdaee2a190ca83b4652cba695a5f1ce81f52ae)

# glslang, built from its own source, only to regenerate that committed SPIR-V: the
# qilin_shader_compiler target, then GLSLANG_VALIDATOR=<build>/_deps/glslang-build/StandAlone/glslang
# for the two scripts.
option(QILIN_SHADER_COMPILER "Build glslang, to regenerate the committed SPIR-V" OFF)
if(QILIN_SHADER_COMPILER)
    set(ENABLE_OPT OFF CACHE BOOL "" FORCE)
    set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
    set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
    set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(ENABLE_GLSLANG_BINARIES ON CACHE BOOL "" FORCE)
    set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(glslang GIT_REPOSITORY https://github.com/KhronosGroup/glslang GIT_TAG 15.1.0 GIT_SHALLOW ON
                         EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(glslang)
    add_custom_target(qilin_shader_compiler DEPENDS glslang-standalone)
endif()

# Vulkan structures are written {sType} with the rest zeroed: that's the idiom, not a mistake.
# (On the sources, so it comes after -Wextra on the command line. Not for MSVC's own compiler;
# clang-cl takes it.)
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set_source_files_properties(
        ${QILIN_HOST_DIR}/src/vulkan.cpp ${QILIN_HOST_DIR}/src/display.cpp ${QILIN_HOST_DIR}/src/post.cpp
        ${QILIN_HOST_DIR}/src/pipeline_cache.cpp ${QILIN_HOST_DIR}/src/audio.cpp ${QILIN_HOST_DIR}/src/paths.cpp
        ${QILIN_HOST_DIR}/src/ios.cpp ${QILIN_HOST_DIR}/tests/vktest.cpp ${QILIN_HOST_DIR}/tests/pipeline_cache_test.cpp
        PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
endif()

function(qilin_host_library game title)
    cmake_parse_arguments(PARSE_ARGV 2 arg "DATA_BESIDE" "" "")
    set(dir ${QILIN_HOST_DIR})
    add_library(qilin_host_${game} STATIC ${dir}/src/vulkan.cpp ${dir}/src/display.cpp ${dir}/src/post.cpp ${dir}/src/audio.cpp
        ${dir}/src/paths.cpp ${dir}/src/image.cpp ${dir}/src/png_read.cpp ${dir}/src/png_write.cpp ${dir}/src/capture.cpp ${dir}/src/cache_file.cpp ${dir}/src/pipeline_cache.cpp
        ${dir}/src/crash_report.cpp ${dir}/src/quit_request.cpp ${dir}/src/start_mark.cpp ${dir}/src/heat.cpp ${dir}/src/thread_priority_desktop.cpp ${dir}/src/fsr/fsr_constants.cpp)
    target_include_directories(qilin_host_${game} PUBLIC ${dir}/include PRIVATE ${dir}/src ${QILIN_THIRD_PARTY}/fsr1 ${QILIN_THIRD_PARTY}/smaa)
    # The runtime's path helpers (image.cpp).
    if(EXISTS ${dir}/../recomp/runtime/path.hpp)
        target_include_directories(qilin_host_${game} PRIVATE ${dir}/../recomp/runtime)
    else()
        target_include_directories(qilin_host_${game} PRIVATE ${dir}/../runtime/include)
    endif()
    target_compile_definitions(qilin_host_${game} PUBLIC QILIN_APP="${game}" QILIN_APP_TITLE="${title}")
    if(arg_DATA_BESIDE)
        target_compile_definitions(qilin_host_${game} PRIVATE QILIN_DATA_BESIDE)
    endif()
    target_link_libraries(qilin_host_${game} PUBLIC qilin_volk PRIVATE SDL3::SDL3-static qilin_file_store qilin_warnings)
    if(QILIN_IOS)
        target_sources(qilin_host_${game} PRIVATE ${dir}/src/ios.cpp ${dir}/src/moltenvk.cpp)
    endif()
endfunction()

function(qilin_host_tests game)
    cmake_parse_arguments(PARSE_ARGV 1 arg "DATA_BESIDE" "KIT_GAME;EXE" "")
    set(dir ${QILIN_HOST_DIR})
    # The Vulkan layer's own test: a device, an offscreen frame, read back. Skips
    # (exit 77) where there's no Vulkan 1.3 device; Linux CI runs it under Xvfb and
    # Mesa with QILIN_REQUIRE_GRAPHICS=1, which makes a skip a failure.
    add_executable(qilin_vktest ${dir}/tests/vktest.cpp)
    target_link_libraries(qilin_vktest PRIVATE qilin_host_${game} qilin_warnings)
    add_test(NAME qilin_vktest COMMAND qilin_vktest)
    set_tests_properties(qilin_vktest PROPERTIES SKIP_RETURN_CODE 77)
    # The hidden window's surface lost three times before a graphics card is chosen: made again. (It ended the start.)
    add_executable(qilin_first_surfaces_test ${dir}/tests/first_surfaces_test.cpp)
    target_link_libraries(qilin_first_surfaces_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_first_surfaces_test COMMAND qilin_first_surfaces_test)
    set_tests_properties(qilin_first_surfaces_test PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 ENVIRONMENT QILIN_LOSE_FIRST_SURFACES=3)
    # The pipeline cache's file: its header checks, then on a device the saver
    # thread, a failed write kept pending, the end's write. Skips (77) after the
    # header checks where there's no Vulkan 1.3 device (a failure with
    # QILIN_REQUIRE_GRAPHICS).
    add_executable(qilin_pipeline_cache_test ${dir}/tests/pipeline_cache_test.cpp)
    target_link_libraries(qilin_pipeline_cache_test PRIVATE qilin_host_${game} qilin_warnings)
    add_test(NAME qilin_pipeline_cache_test COMMAND qilin_pipeline_cache_test)
    set_tests_properties(qilin_pipeline_cache_test PROPERTIES SKIP_RETURN_CODE 77)
    # Controllers reach the game (SDL's virtual joysticks): opened at start-up
    # and later, each taking its port by its first press. On SDL's offscreen
    # driver by default (nothing shown, no focus taken; skipped, 77, where Vulkan
    # has no headless surface); a real window only with QILIN_WINDOW_TESTS=1 or
    # QILIN_REQUIRE_GRAPHICS (CI's Test steps).
    add_executable(qilin_padtest ${dir}/tests/padtest.cpp)
    target_link_libraries(qilin_padtest PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_padtest COMMAND qilin_padtest)
    set_tests_properties(qilin_padtest PROPERTIES SKIP_RETURN_CODE 77)
    # A wheel's pedals, found though its first report comes late (SDL's virtual joystick; no window).
    add_executable(qilin_wheel_rest_test ${dir}/tests/wheel_rest_test.cpp)
    target_link_libraries(qilin_wheel_rest_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_wheel_rest_test COMMAND qilin_wheel_rest_test)
    set_tests_properties(qilin_wheel_rest_test PROPERTIES SKIP_RETURN_CODE 77)
    # The data folder under a name outside the ANSI code page (read as Unicode on
    # Windows), with a save and a settings file in it: named by QILIN_SAVE_DIR, and
    # by the game's own variable, which comes first.
    add_executable(qilin_paths_test ${dir}/tests/paths_test.cpp)
    if(EXISTS ${dir}/../recomp/runtime/path.hpp)
        target_include_directories(qilin_paths_test PRIVATE ${dir}/../recomp/runtime)  # (the runtime's path helpers, checked too)
    endif()
    target_link_libraries(qilin_paths_test PRIVATE qilin_host_${game} qilin_file_store qilin_warnings)
    add_test(NAME qilin_paths_test COMMAND qilin_paths_test)
    add_test(NAME qilin_paths_game_variable_test COMMAND qilin_paths_test --game-variable)
    add_test(NAME qilin_paths_relative_test COMMAND qilin_paths_test --relative)
    if(NOT WIN32 AND NOT APPLE)
        add_test(NAME qilin_paths_xdg_test COMMAND qilin_paths_test --xdg-relative)
    endif()
    if(WIN32)
        # The data folder without either variable, from each layout of a download or a build.
        if(arg_DATA_BESIDE)
            set(beside ON)
        else()
            set(beside OFF)
        endif()
        if(NOT arg_KIT_GAME)
            set(arg_KIT_GAME ${game})
        endif()
        if(NOT arg_EXE)
            set(arg_EXE ${arg_KIT_GAME})
        endif()
        add_test(NAME qilin_portable_paths_test COMMAND ${CMAKE_COMMAND}
                 "-DPROGRAM=$<TARGET_FILE:qilin_paths_test>" "-DGAME=${arg_KIT_GAME}" "-DEXE=${arg_EXE}" -DBESIDE=${beside}
                 "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/portable-paths-check/$<CONFIG>"
                 -P "${dir}/tests/portable_paths_test.cmake")
    endif()
    # One copy of the game to a data folder (paths.hpp's lock).
    add_executable(qilin_folder_lock_test ${dir}/tests/folder_lock_test.cpp)
    target_link_libraries(qilin_folder_lock_test PRIVATE qilin_host_${game} qilin_warnings)
    add_test(NAME qilin_folder_lock_test COMMAND qilin_folder_lock_test)
    # Checked cache files (the pipeline cache's).
    add_executable(qilin_cache_file_test ${dir}/tests/cache_file_test.cpp)
    target_link_libraries(qilin_cache_file_test PRIVATE qilin_host_${game} qilin_warnings)
    add_test(NAME qilin_cache_file_test COMMAND qilin_cache_file_test)

    # A capture's files, the PNG and tar writers (capture.cpp), read back by an
    # independent reading of each format (from Ridge Racer 7's and Mario Kart: Double Dash!!'s).
    add_executable(qilin_capture_test ${dir}/tests/capture_test.cpp ${dir}/src/capture.cpp ${dir}/src/png_write.cpp)
    target_include_directories(qilin_capture_test PRIVATE ${dir}/include)
    target_link_libraries(qilin_capture_test PRIVATE qilin_warnings)
    add_test(NAME qilin_capture_test COMMAND qilin_capture_test)

    # PNG files read and written: every filter as SDL's reader has it, damaged files, whole or not at all.
    add_executable(qilin_image_test ${dir}/tests/image_test.cpp)
    target_link_libraries(qilin_image_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_image_test COMMAND qilin_image_test)

    # No window, no GPU: the frame times, the picture's layout, the sticks' dead zone, the rumble's retries, the menu's Back+Start shortcut.
    # The sound's mono, balance and night mode. The layout made for a wheel; a disc read that fails; where the window goes, devices' names, pictures that don't arrive, the sound's cushion, Linux's input devices, the app leaving the front.
    foreach(name audio_shape frame_times layout analog rumble menu_shortcut wheel window_place window_watch app_front disc_help)
        add_executable(qilin_${name}_test ${dir}/tests/${name}_test.cpp)
        target_include_directories(qilin_${name}_test PRIVATE ${dir}/include)
        target_link_libraries(qilin_${name}_test PRIVATE qilin_warnings Threads::Threads)
        add_test(NAME qilin_${name}_test COMMAND qilin_${name}_test)
    endforeach()

    # The language a game starts in (SDL's list of the player's).
    add_executable(qilin_player_language_test ${dir}/tests/player_language_test.cpp)
    target_link_libraries(qilin_player_language_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_player_language_test COMMAND qilin_player_language_test)

    # What a crash says (each in a child process whose messages the test reads), the system's request to
    # end, a start that never showed a picture, and memory refused.
    add_executable(qilin_crash_report_test ${dir}/tests/crash_report_test.cpp)
    target_link_libraries(qilin_crash_report_test PRIVATE qilin_host_${game} qilin_file_store qilin_warnings)
    add_test(NAME qilin_crash_report_test COMMAND qilin_crash_report_test)
    set_tests_properties(qilin_crash_report_test PROPERTIES TIMEOUT 60)

    # The sound queue under SDL's real callbacks (its dummy device), with
    # pushes, rate changes and volume from other threads (from Punch-Out's).
    add_executable(qilin_audio_callback_test ${dir}/tests/audio_callback_test.cpp)
    target_link_libraries(qilin_audio_callback_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_audio_callback_test COMMAND qilin_audio_callback_test)
    set_tests_properties(qilin_audio_callback_test PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_AUDIO_DEVICE_SAMPLE_FRAMES=128" TIMEOUT 90)
    # The sound output with no sound system, then one, and a device that stops
    # taking sound: none of it stops the program (it picks SDL's drivers itself).
    add_executable(qilin_audio_out_test ${dir}/tests/audio_out_test.cpp)
    target_link_libraries(qilin_audio_out_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_audio_out_test COMMAND qilin_audio_out_test)
    set_tests_properties(qilin_audio_out_test PROPERTIES TIMEOUT 60)
    # What a device of a low rate (a Bluetooth headset with its microphone in use) is given to play, by SDL's driver that
    # writes the sound to a file.
    add_executable(qilin_audio_low_rate_test ${dir}/tests/audio_low_rate_test.cpp)
    target_link_libraries(qilin_audio_low_rate_test PRIVATE qilin_host_${game} SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_audio_low_rate_test COMMAND qilin_audio_low_rate_test)
    set_tests_properties(qilin_audio_low_rate_test PROPERTIES TIMEOUT 60)
endfunction()
