# 90-tests-host (part A): the host layer's and the settings' tests, the launcher (tools/player-kit/launcher, Toy
# Commander's master copy, unchanged), the scripts' syntax test, and the player kit (tools/player-kit/kit.cmake).
# Last of the fragments: the launcher's build test runs part B's `qilin identify`, and the player kit merges the games'
# targets (40-game).

set(qilin_src ${CMAKE_SOURCE_DIR})

# ---- The host layer's tests ----
if(TARGET qilin_host)
    # The Vulkan layer's own test: a device, an offscreen frame, read back. Skips (exit 77) where there's no Vulkan 1.3
    # device; CI's Linux jobs have Mesa's and set QILIN_REQUIRE_GRAPHICS, which makes a skip a failure.
    add_executable(qilin_vktest ${qilin_src}/host/tests/vktest.cpp)
    target_link_libraries(qilin_vktest PRIVATE qilin_host qilin_warnings)
    add_test(NAME qilin_vktest COMMAND qilin_vktest)
    set_tests_properties(qilin_vktest PROPERTIES SKIP_RETURN_CODE 77)
    # A controller reaches the game (SDL's virtual gamepad). Needs a window: skips where there's no display (CI's Linux
    # jobs run it under Xvfb, required).
    add_executable(qilin_padtest ${qilin_src}/host/tests/padtest.cpp)
    target_link_libraries(qilin_padtest PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_padtest COMMAND qilin_padtest)
    set_tests_properties(qilin_padtest PROPERTIES SKIP_RETURN_CODE 77)
    # The sound output with no sound system, then one, and a device that stops taking sound: none of it stops the
    # program (SDL's "dummy" driver stands for the card).
    add_executable(qilin_audio_out_test ${qilin_src}/host/tests/audio_out_test.cpp)
    target_link_libraries(qilin_audio_out_test PRIVATE qilin_host SDL3::SDL3-static qilin_warnings)
    add_test(NAME qilin_audio_out_test COMMAND qilin_audio_out_test)
    set_tests_properties(qilin_audio_out_test PROPERTIES TIMEOUT 60)
    # The data folder from TOKYOBUS_SAVE_DIR named in Japanese and with accents: created where it says, a file written
    # and read back there.
    add_executable(qilin_paths_test ${qilin_src}/host/tests/paths_test.cpp)
    target_link_libraries(qilin_paths_test PRIVATE qilin_host qilin_warnings)
    add_test(NAME qilin_paths_test COMMAND qilin_paths_test)
    if(WIN32)
        # The data folder without TOKYOBUS_SAVE_DIR or QILIN_SAVE_DIR, from each layout of a download or a build.
        add_test(NAME qilin_portable_paths_test COMMAND ${CMAKE_COMMAND}
                 "-DPROGRAM=$<TARGET_FILE:qilin_paths_test>" -DGAME=tokyobus1 -DEXE=tokyobus_tbg1 -DBESIDE=OFF
                 "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/portable-paths-check/$<CONFIG>"
                 -P "${qilin_src}/host/tests/portable_paths_test.cmake")
    endif()
    # One copy of the game to a data folder (paths.hpp's lock).
    add_executable(qilin_folder_lock_test ${qilin_src}/host/tests/folder_lock_test.cpp)
    target_link_libraries(qilin_folder_lock_test PRIVATE qilin_host qilin_warnings)
    add_test(NAME qilin_folder_lock_test COMMAND qilin_folder_lock_test)
    # Checked cache files (the pipeline cache's).
    add_executable(qilin_cache_file_test ${qilin_src}/host/tests/cache_file_test.cpp)
    target_link_libraries(qilin_cache_file_test PRIVATE qilin_host qilin_warnings)
    add_test(NAME qilin_cache_file_test COMMAND qilin_cache_file_test)
endif()
# No window, no GPU: the picture's layout, the frame times, the sticks' dead zone, a capture's files.
add_executable(qilin_layout_test ${qilin_src}/host/tests/layout_test.cpp)
target_include_directories(qilin_layout_test PRIVATE ${qilin_src}/host/include)
target_link_libraries(qilin_layout_test PRIVATE qilin_warnings)
add_test(NAME qilin_layout_test COMMAND qilin_layout_test)
add_executable(qilin_frame_times_test ${qilin_src}/host/tests/frame_times_test.cpp)
target_include_directories(qilin_frame_times_test PRIVATE ${qilin_src}/host/include)
target_link_libraries(qilin_frame_times_test PRIVATE qilin_warnings)
add_test(NAME qilin_frame_times_test COMMAND qilin_frame_times_test)
add_executable(qilin_analog_test ${qilin_src}/host/tests/analog_test.cpp)
target_include_directories(qilin_analog_test PRIVATE ${qilin_src}/host/include)
target_link_libraries(qilin_analog_test PRIVATE qilin_warnings)
add_test(NAME qilin_analog_test COMMAND qilin_analog_test)
add_executable(qilin_capture_test ${qilin_src}/host/tests/capture_test.cpp ${qilin_src}/host/src/capture.cpp)
target_include_directories(qilin_capture_test PRIVATE ${qilin_src}/host/include)
target_link_libraries(qilin_capture_test PRIVATE qilin_warnings qilin_paths)
add_test(NAME qilin_capture_test COMMAND qilin_capture_test)

# ---- The settings, the pause, the texture packs (tokyobus/src: part A's) ----
add_executable(tokyobus_settings_test ${qilin_src}/tokyobus/tests/settings_test.cpp ${qilin_src}/tokyobus/src/settings.cpp
               ${qilin_src}/tokyobus/src/pause.cpp)
target_include_directories(tokyobus_settings_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_settings_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads tokyobus_wheel_core)
add_test(NAME tokyobus_settings_test COMMAND tokyobus_settings_test)
set_tests_properties(tokyobus_settings_test PROPERTIES TIMEOUT 20)
# The texture packs' worker: a replacement asked for while another is being read, and dumps finished at shutdown
# (each test stands in its own PNG reader and writer).
add_executable(tokyobus_texture_queue_test ${qilin_src}/tokyobus/tests/texture_queue_test.cpp ${qilin_src}/tokyobus/src/texture_packs.cpp)
target_include_directories(tokyobus_texture_queue_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_texture_queue_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads)
add_test(NAME tokyobus_texture_queue_test COMMAND tokyobus_texture_queue_test "${CMAKE_CURRENT_BINARY_DIR}/packs-queue-tbg-$<CONFIG>")
set_tests_properties(tokyobus_texture_queue_test PROPERTIES TIMEOUT 15)
add_executable(tokyobus_texture_shutdown_test ${qilin_src}/tokyobus/tests/texture_shutdown_test.cpp ${qilin_src}/tokyobus/src/texture_packs.cpp)
target_include_directories(tokyobus_texture_shutdown_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_texture_shutdown_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads)
add_test(NAME tokyobus_texture_shutdown_test COMMAND tokyobus_texture_shutdown_test "${CMAKE_CURRENT_BINARY_DIR}/packs-shutdown-tbg-$<CONFIG>")
set_tests_properties(tokyobus_texture_shutdown_test PROPERTIES TIMEOUT 15)
# Their bounds: three reads at once, the replacements kept within a budget (the least recently drawn let go first), the
# device's largest side handed to the PNG reader.
add_executable(tokyobus_texture_cache_test ${qilin_src}/tokyobus/tests/texture_cache_test.cpp ${qilin_src}/tokyobus/src/texture_packs.cpp)
target_include_directories(tokyobus_texture_cache_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_texture_cache_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads)
add_test(NAME tokyobus_texture_cache_test COMMAND tokyobus_texture_cache_test "${CMAKE_CURRENT_BINARY_DIR}/packs-cache-tbg-$<CONFIG>")
set_tests_properties(tokyobus_texture_cache_test PROPERTIES TIMEOUT 15)
# The saves' history (a copy of the memory card's folder before it changes, five kept, a restore at the next start) and
# the run's scripting by picture (TOKYOBUS_PRESS's events, TOKYOBUS_SHOT_AT).
add_executable(tokyobus_save_history_test ${qilin_src}/tokyobus/tests/save_history_test.cpp ${qilin_src}/tokyobus/src/save_history.cpp)
target_include_directories(tokyobus_save_history_test PRIVATE ${qilin_src}/tokyobus/src)
target_link_libraries(tokyobus_save_history_test PRIVATE qilin_report qilin_paths qilin_warnings)
add_test(NAME tokyobus_save_history_test COMMAND tokyobus_save_history_test "${CMAKE_CURRENT_BINARY_DIR}/save-history-tbg-$<CONFIG>")
set_tests_properties(tokyobus_save_history_test PROPERTIES TIMEOUT 30)
add_executable(tokyobus_frame_tools_test ${qilin_src}/tokyobus/tests/frame_tools_test.cpp ${qilin_src}/tokyobus/src/frame_tools.cpp)
target_include_directories(tokyobus_frame_tools_test PRIVATE ${qilin_src}/tokyobus/src)
target_link_libraries(tokyobus_frame_tools_test PRIVATE qilin_warnings)
add_test(NAME tokyobus_frame_tools_test COMMAND tokyobus_frame_tools_test)

# ---- The PowerShell scripts players start parse (no game files), on every machine that has PowerShell ----
find_program(QILIN_POWERSHELL NAMES pwsh powershell)
if(QILIN_POWERSHELL)
    add_test(NAME tokyobus_powershell_syntax_test COMMAND ${QILIN_POWERSHELL} -NoProfile -ExecutionPolicy Bypass
             -File ${qilin_src}/tools/tests/powershell_syntax_test.ps1)
endif()

# ---- The launcher (tools/player-kit/launcher/ADOPTING.md) ----
# Its build test runs the project's `qilin identify` (part B's target, 10-tools). Until that exists the test stub
# stands in, said here, so that the rest builds.
if(TARGET qilin)
    set(QILIN_LAUNCHER_QILIN qilin)
else()
    message(WARNING "no `qilin` target yet (part B's cmake/parts/10-tools.cmake): the launcher's build test runs the stub's identify")
    set(QILIN_LAUNCHER_QILIN qilin_launcher_stub)
endif()
include(${qilin_src}/tools/player-kit/launcher/launcher.cmake)
if(QILIN_REQUIRE_LAUNCHER_TESTS AND NOT TARGET qilin_launcher_build_test)
    message(FATAL_ERROR "QILIN_REQUIRE_LAUNCHER_TESTS: the launcher's build test isn't built here")
endif()
if(TARGET qilin_imgui AND NOT QILIN_IOS)
    # The downloads' launcher, `Play Tokyo Bus Guide` (Windows: .exe; macOS: the app's program), reads kit/game.txt.
    qilin_launcher_program(IMGUI_DIR ${imgui_SOURCE_DIR} LIBRARIES qilin_imgui qilin_volk SDL3::SDL3-static Threads::Threads)
endif()

# ---- The player kit (tools/player-kit/kit.cmake: QILIN_PLAYER_KIT) ----
include(${qilin_src}/tools/player-kit/kit.cmake)
