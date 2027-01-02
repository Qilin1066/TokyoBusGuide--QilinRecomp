# 90-tests-host (part A): the host layer's and the settings' tests, the launcher (tools/player-kit/launcher, Toy
# Commander's master copy, unchanged), the scripts' syntax test, and the player kit (tools/player-kit/kit.cmake).
# Last of the fragments: the launcher's build test runs part B's `qilin identify`, and the player kit merges the games'
# targets (40-game).

set(qilin_src ${CMAKE_SOURCE_DIR})

# ---- The host layer's tests (host/host.cmake: the same as every port sharing host/ builds) ----
# With the window, Vulkan and sound: qilin_vktest and qilin_pipeline_cache_test (skip, 77, with no Vulkan 1.3 device; CI's
# Linux jobs have Mesa's and set QILIN_REQUIRE_GRAPHICS, which makes a skip a failure), qilin_padtest, the data folder
# (TOKYOBUS_SAVE_DIR and QILIN_SAVE_DIR named in Japanese and with accents; on Windows, without them, from each layout of
# a download or a build, as tokyobus1 in tokyobus_tbg1), the folder's lock, cache files, the sound output and queue;
# without: the picture's layout, the frame times, the sticks' dead zone, a capture's files, the file store.
if(TARGET qilin_host_tokyobus)
    qilin_host_tests(tokyobus KIT_GAME tokyobus1 EXE tokyobus_tbg1)
endif()

# ---- The shared files' check (tools/shared/shared.cmake, docs/shared-code.md): host/ and the tool as Toy Commander's
if(Python3_Interpreter_FOUND)
    # The headers a kit gives the player's compiler: every one the lifted code reads, and no other.
    # The Android app's texts: every one has a phrase in each language (tools/player-kit/android, Say.java).
    add_test(NAME qilin_android_text_test COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tools/tests/android_text_test.py)
    add_test(NAME qilin_kit_headers_test COMMAND Python3::Interpreter -B ${CMAKE_SOURCE_DIR}/tools/player-kit/check-kit-includes.py)
endif()
# master copy recorded them (tools/shared/host.sha256), the only group this repository carries ----
include(${qilin_src}/tools/shared/shared.cmake)

# ---- The settings, the pause, the texture packs (tokyobus/src: part A's) ----
add_executable(tokyobus_settings_test ${qilin_src}/tokyobus/tests/settings_test.cpp ${qilin_src}/tokyobus/src/settings.cpp
               ${qilin_src}/tokyobus/src/pause.cpp ${qilin_src}/tokyobus/src/widescreen.cpp)
target_include_directories(tokyobus_settings_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include ${qilin_src}/runtime/include)
target_link_libraries(tokyobus_settings_test PRIVATE qilin_report qilin_paths qilin_file_store qilin_warnings Threads::Threads tokyobus_wheel_core)
add_test(NAME tokyobus_settings_test COMMAND tokyobus_settings_test)
set_tests_properties(tokyobus_settings_test PROPERTIES TIMEOUT 60)
# Between the player's hands and the bus (dead zones, keys as feet, tilting, what each control does), and the run before.
add_executable(tokyobus_hands_test ${qilin_src}/tokyobus/tests/hands_test.cpp ${qilin_src}/tokyobus/src/settings.cpp)
target_include_directories(tokyobus_hands_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include ${qilin_src}/runtime/include)
target_link_libraries(tokyobus_hands_test PRIVATE qilin_report qilin_paths qilin_file_store qilin_warnings Threads::Threads tokyobus_wheel_core)
add_test(NAME tokyobus_hands_test COMMAND tokyobus_hands_test)
set_tests_properties(tokyobus_hands_test PROPERTIES TIMEOUT 60)
# The controls on a phone's screen and the menu under a finger: no window needed.
add_executable(tokyobus_touch_test ${qilin_src}/tokyobus/tests/touch_test.cpp)
target_include_directories(tokyobus_touch_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include ${qilin_src}/runtime/include)
target_link_libraries(tokyobus_touch_test PRIVATE qilin_warnings tokyobus_wheel_core)
add_test(NAME tokyobus_touch_test COMMAND tokyobus_touch_test)
set_tests_properties(tokyobus_touch_test PROPERTIES TIMEOUT 60)
# A condition variable whose timed waits sleep on Windows too (fine_condition.hpp).
add_executable(tokyobus_fine_condition_test ${qilin_src}/tokyobus/tests/fine_condition_test.cpp ${qilin_src}/tokyobus/src/fine_condition.cpp)
target_include_directories(tokyobus_fine_condition_test PRIVATE ${qilin_src}/tokyobus/src)
target_link_libraries(tokyobus_fine_condition_test PRIVATE qilin_warnings Threads::Threads)
add_test(NAME tokyobus_fine_condition_test COMMAND tokyobus_fine_condition_test)
set_tests_properties(tokyobus_fine_condition_test PROPERTIES TIMEOUT 60)
# The texture packs' worker: a replacement asked for while another is being read, and dumps finished at shutdown
# (each test stands in its own PNG reader and writer).
add_executable(tokyobus_texture_queue_test ${qilin_src}/tokyobus/tests/texture_queue_test.cpp ${qilin_src}/tokyobus/src/texture_packs.cpp)
target_include_directories(tokyobus_texture_queue_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_texture_queue_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads)
add_test(NAME tokyobus_texture_queue_test COMMAND tokyobus_texture_queue_test "${CMAKE_CURRENT_BINARY_DIR}/packs-queue-tbg-$<CONFIG>")
set_tests_properties(tokyobus_texture_queue_test PROPERTIES TIMEOUT 60)
add_executable(tokyobus_texture_shutdown_test ${qilin_src}/tokyobus/tests/texture_shutdown_test.cpp ${qilin_src}/tokyobus/src/texture_packs.cpp)
target_include_directories(tokyobus_texture_shutdown_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_texture_shutdown_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads)
add_test(NAME tokyobus_texture_shutdown_test COMMAND tokyobus_texture_shutdown_test "${CMAKE_CURRENT_BINARY_DIR}/packs-shutdown-tbg-$<CONFIG>")
set_tests_properties(tokyobus_texture_shutdown_test PROPERTIES TIMEOUT 60)
# Their bounds: three reads at once, the replacements kept within a budget (the least recently drawn let go first), the
# device's largest side handed to the PNG reader.
add_executable(tokyobus_texture_cache_test ${qilin_src}/tokyobus/tests/texture_cache_test.cpp ${qilin_src}/tokyobus/src/texture_packs.cpp)
target_include_directories(tokyobus_texture_cache_test PRIVATE ${qilin_src}/tokyobus/src ${qilin_src}/host/include)
target_link_libraries(tokyobus_texture_cache_test PRIVATE qilin_report qilin_paths qilin_warnings Threads::Threads)
add_test(NAME tokyobus_texture_cache_test COMMAND tokyobus_texture_cache_test "${CMAKE_CURRENT_BINARY_DIR}/packs-cache-tbg-$<CONFIG>")
set_tests_properties(tokyobus_texture_cache_test PROPERTIES TIMEOUT 60)
# The saves' history (a copy of the memory card's folder before it changes, five kept, a restore at the next start) and
# the run's scripting by picture (TOKYOBUS_PRESS's events, TOKYOBUS_SHOT_AT).
# The settings menu in its languages: every text has its phrase (menu_text.hpp), and every page fits a
# computer's window and, drawn as a phone or tablet has it, theirs. No window and no graphics card.
if(TARGET tokyobus_window AND NOT QILIN_IOS AND NOT ANDROID)
    add_executable(tokyobus_menu_text_test ${qilin_src}/tokyobus/tests/menu_text_test.cpp)
    target_include_directories(tokyobus_menu_text_test PRIVATE ${qilin_src}/tokyobus/src)
    target_link_libraries(tokyobus_menu_text_test PRIVATE qilin_imgui qilin_warnings)
    qilin_tool(tokyobus_menu_text_test)
    add_test(NAME tokyobus_menu_text_test COMMAND tokyobus_menu_text_test ${qilin_src}/tokyobus/src ${qilin_src}/host ${qilin_src}/runtime)
    set_tests_properties(tokyobus_menu_text_test PROPERTIES TIMEOUT 60)
    foreach(test tokyobus_menu_layout_test tokyobus_menu_layout_phone_test)
        add_executable(${test} ${qilin_src}/tokyobus/tests/menu_layout_test.cpp)
        target_link_libraries(${test} PRIVATE tokyobus_settings tokyobus_wheel qilin_host_tokyobus qilin_file_store qilin_imgui SDL3::SDL3-static qilin_warnings)
        qilin_tool(${test})
        add_test(NAME ${test} COMMAND ${test})
        set_tests_properties(${test} PROPERTIES TIMEOUT 60)
        if(NOT QILIN_REAL_MSVC)  # menu.cpp's Vulkan structures, {sType} with the rest zeroed
            target_compile_options(${test} PRIVATE -Wno-missing-field-initializers)
        endif()
    endforeach()
    target_compile_definitions(tokyobus_menu_layout_phone_test PRIVATE QILIN_MENU_HANDHELD=1)
    # A phone's words to the app (out of the front, short of memory), from SDL's own calls to main.cpp's and the menu's
    # handlers. With a window and Vulkan 1.3; skips (77) without, as qilin_vktest.
    add_executable(tokyobus_app_events_test ${qilin_src}/tokyobus/tests/app_events_test.cpp)
    target_link_libraries(tokyobus_app_events_test PRIVATE qilin_host_tokyobus SDL3::SDL3-static qilin_warnings)
    qilin_tool(tokyobus_app_events_test)
    add_test(NAME tokyobus_app_events_test COMMAND tokyobus_app_events_test)
    set_tests_properties(tokyobus_app_events_test PROPERTIES TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()

add_executable(tokyobus_save_history_test ${qilin_src}/tokyobus/tests/save_history_test.cpp ${qilin_src}/tokyobus/src/save_history.cpp)
target_include_directories(tokyobus_save_history_test PRIVATE ${qilin_src}/tokyobus/src)
target_link_libraries(tokyobus_save_history_test PRIVATE qilin_report qilin_paths qilin_file_store qilin_warnings)
add_test(NAME tokyobus_save_history_test COMMAND tokyobus_save_history_test "${CMAKE_CURRENT_BINARY_DIR}/save-history-tbg-$<CONFIG>")
set_tests_properties(tokyobus_save_history_test PROPERTIES TIMEOUT 60)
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
