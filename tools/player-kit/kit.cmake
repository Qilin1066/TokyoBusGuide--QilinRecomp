# The player kit (-DQILIN_PLAYER_KIT=ON): everything the games need but the code lifted and translated from the
# player's own disc, for the downloads (tools/player-kit, the launcher's ADOPTING.md), as Toy Commander's and Ridge
# Racer 7's. One kit serves both games: the program finds which game it is from the lifted code (the ELF's SHA-256,
# docs/architecture.md), so the launcher links the same archives into tokyobus_tbg1 and tokyobus_tbg2.
#   kit/lib/libtokyobus_kit.a   the games' program (part I's tokyobus_main: main.cpp), linked whole
#   kit/lib/libtokyobus_libs.a  what it links: the machine, the settings and the menu, the host layer, the runtime,
#                               volk, Dear ImGui, SDL3, FreeType
#   kit/lib/icon.o              (Windows) the game's icon
#   kit/include/                the runtime's headers, which the lifted code includes
#   kit/qilin                   the recompiler (identify, lift, vu)
#   kit/build-flags.txt         how the launcher compiles and links the lifted code (tools/player-kit/launcher/build.cpp)
# Windows: cross-compiled on Linux with llvm-mingw (package.sh). Linux: with the zig the download bundles
# (package-linux.sh). macOS: universal, with Apple's clang (package-macos.sh, macos.cmake). iOS: ios.cmake.
#
# Included last (cmake/parts/90-tests-host.cmake). Needs from part I (40-game): tokyobus_main (main.cpp as a static
# library) and tokyobus_machine; from part D: qilin_rt.

# The launcher with a changed CPU target (build-flags.txt's native or ldflags line, as an ARM64 kit fix makes): the old
# program is rebuilt or relinked and objects compiled for the old target aren't reused (18 Wheeler's test; the stub
# stands in for the compiler and qilin, no game data). In every build that has the launcher's stub, not only the kit's.
if(TARGET qilin_launcher_stub)
    add_executable(tokyobus_arm64_upgrade_test ${CMAKE_SOURCE_DIR}/tools/player-kit/arm64_upgrade_test.cpp)
    target_link_libraries(tokyobus_arm64_upgrade_test PRIVATE qilin_launcher_core qilin_warnings)
    qilin_tool(tokyobus_arm64_upgrade_test)
    add_test(NAME tokyobus_arm64_upgrade_test COMMAND tokyobus_arm64_upgrade_test "$<TARGET_FILE:qilin_launcher_stub>")
    # About a second on an idle computer; 80 s measured in 18 Wheeler while other builds loaded every core (it starts a
    # few dozen processes), so the limit is 18 Wheeler's generous 600 s rather than 120.
    set_tests_properties(tokyobus_arm64_upgrade_test PROPERTIES TIMEOUT 600)
endif()

# The Android app's plain-Java decisions (compile jobs, messages, progress: Work.java) on a desktop JDK, where one is
# found (Toy Commander's android_logic_test): the app itself is built only by build-android-apk.sh.
if(NOT CMAKE_CROSSCOMPILING)
    # GitHub's runners put an older Java first and name a 17 in JAVA_HOME_17_X64 (or _ARM64): FindJava looks at JAVA_HOME first.
    foreach(home "$ENV{JAVA_HOME_17_X64}" "$ENV{JAVA_HOME_17_ARM64}")
        if(home AND NOT DEFINED Java_JAVAC_EXECUTABLE)
            set(ENV{JAVA_HOME} "${home}")
            break()
        endif()
    endforeach()
    find_package(Java 17 COMPONENTS Development QUIET)
    # Java_FOUND, not only the programs: an older JDK on the path (a runner's Java 8) sets them too.
    if(Java_FOUND AND Java_JAVAC_EXECUTABLE AND Java_JAVA_EXECUTABLE AND NOT Java_VERSION VERSION_LESS 17)
        add_test(NAME android_logic_test COMMAND ${CMAKE_COMMAND} -DJAVAC=${Java_JAVAC_EXECUTABLE} -DJAVA=${Java_JAVA_EXECUTABLE}
                 -DSOURCE=${CMAKE_SOURCE_DIR} -DOUT=${CMAKE_BINARY_DIR}/android-logic-test
                 -P ${CMAKE_SOURCE_DIR}/tools/player-kit/android/test/run.cmake)
    endif()
endif()

# What the lifted code is compiled with, in build-flags.txt: as the game's own build compiles it (cmake/toolchain.cmake:
# -O2, no contraction, SSSE3 on x86-64), with no warnings. The launcher adds -Igen and this computer's processor.
set(kit_lifted_options -ffp-contract=off)
if(QILIN_IOS)
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/ios.cmake)
elseif(APPLE)
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/macos.cmake)
endif()
# The Turnip driver check's list of Vulkan devices (android/turnip.cpp), which can change between its two calls: tested on a computer.
if(TARGET Vulkan::Headers AND NOT CMAKE_CROSSCOMPILING)
    add_executable(qilin_turnip_enumeration_test ${CMAKE_SOURCE_DIR}/tools/player-kit/android/test/vulkan_enumeration_test.cpp)
    target_link_libraries(qilin_turnip_enumeration_test PRIVATE Vulkan::Headers qilin_warnings)
    add_test(NAME qilin_turnip_enumeration_test COMMAND qilin_turnip_enumeration_test)
endif()
if(NOT QILIN_PLAYER_KIT)
    return()
endif()
if(NOT TARGET SDL3-static)
    message(FATAL_ERROR "the player kit needs SDL3 built statically (QILIN_HOST=ON)")
endif()
if(MSVC)
    message(FATAL_ERROR "the player kit is built with llvm-mingw, zig or Apple's clang (tools/player-kit), not ${CMAKE_CXX_COMPILER_ID} with MSVC's options")
endif()
foreach(needed tokyobus_main tokyobus_machine qilin_rt qilin)
    if(NOT TARGET ${needed})
        message(FATAL_ERROR "the player kit needs the target ${needed} (docs/architecture.md: parts B, D and I)")
    endif()
endforeach()
set(kit_whole tokyobus_main)
# Every static library tokyobus_main links (40-game.cmake), the optional ones where this build has them.
set(kit_libraries tokyobus_machine)
foreach(library tokyobus_gs tokyobus_gs_vk tokyobus_iop tokyobus_sound_iop tokyobus_sound_host tokyobus_sound tokyobus_window
                tokyobus_wheel tokyobus_wheel_core)
    if(TARGET ${library})
        list(APPEND kit_libraries ${library})
    endif()
endforeach()
list(APPEND kit_libraries tokyobus_settings qilin_host_tokyobus qilin_file_store qilin_rt qilin_report qilin_volk qilin_imgui SDL3-static freetype)
set(kit_runtime "${CMAKE_BINARY_DIR}/kit/libtokyobus_kit.a")
set(kit_archive "${CMAKE_BINARY_DIR}/kit/libtokyobus_libs.a")
if(QILIN_IOS)
    string(JOIN " " lifted_text ${kit_lifted_options})
    qilin_player_kit_ios()  # one archive with MoltenVK, linked by the kit's Xcode project
elseif(APPLE)
    string(JOIN " " lifted_text ${kit_lifted_options})
    qilin_player_kit_macos()
else()
    if(QILIN_X86_64)
        list(APPEND kit_lifted_options -mssse3)
    endif()
    if(WIN32)
        list(APPEND kit_lifted_options -Wa,-mbig-obj)  # (lifted files hold more sections than a plain COFF object may)
    endif()
    string(JOIN " " lifted_text ${kit_lifted_options})
    set(mri "CREATE ${kit_archive}\n")
    foreach(library IN LISTS kit_libraries)
        string(APPEND mri "ADDLIB $<TARGET_FILE:${library}>\n")
    endforeach()
    string(APPEND mri "SAVE\nEND\n")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/kit/tokyobus_libs.mri" CONTENT "${mri}")
    add_custom_command(OUTPUT "${kit_archive}" "${kit_runtime}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/kit"
        COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DMRI=${CMAKE_BINARY_DIR}/kit/tokyobus_libs.mri" "-DOUT=${kit_archive}"
                -P "${CMAKE_SOURCE_DIR}/tools/player-kit/merge.cmake"
        COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:${kit_whole}>" "${kit_runtime}"
        DEPENDS ${kit_libraries} ${kit_whole} "${CMAKE_BINARY_DIR}/kit/tokyobus_libs.mri"
        COMMENT "Merging the player kit's libraries" VERBATIM)
    add_custom_target(tokyobus_kit ALL DEPENDS "${kit_archive}" "${kit_runtime}")
    if(WIN32)
        # The system libraries SDL3 and the runtime need (MinGW's names; dbghelp for TOKYOBUS_PROFILE). The game's threads
        # take the program's stack size (8 MB, as on Linux): lifted calls nest as deeply as the guest's.
        set(kit_system_libraries -lm -lkernel32 -luser32 -lgdi32 -lwinmm -limm32 -lole32 -loleaut32 -lversion -luuid -ladvapi32
            -lsetupapi -lshell32 -ldinput8 -lwinspool -lcomdlg32 -ldwmapi -lsynchronization -ldbghelp)
        set(kit_ldflags "-static -O2 -Wl,--stack,8388608")
        set(kit_icon " $kit/lib/icon.o")
        set(kit_native "")  # the launcher's default, -march=native
    elseif(ANDROID)
        set(kit_system_libraries android log OpenSLES dl m)
        set(kit_ldflags "")
        set(kit_icon "")
        set(kit_native "")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # SDL3 loads X11, Wayland, the sound servers and Vulkan at run time: the game links only glibc's own libraries.
        set(kit_system_libraries -lm -ldl -lpthread -lrt)
        set(kit_ldflags "-O2")
        # -g0: zig c++ writes debug information of its own accord. It took 27 to 35 % of a compile's
        # time and made its object 7 to 14 times as large (measured on lifted code, zig 0.17.1).
        string(PREPEND lifted_text "-g0 ")
        set(kit_icon "")
        if(QILIN_ARM64)
            # Portable, as the packaged runtime is (package-linux.sh: -mcpu=baseline): -mcpu=native can turn on SVE on
            # ARM cores (Snapdragon's) whose firmware or kernel doesn't expose it, and zig builds its C++ libraries at
            # link time, so the link gets the same target (18 Wheeler's fix; smoke-linux.sh checks it under QEMU's
            # Cortex-A53, and arm64_upgrade_test.cpp that the launcher rebuilds an older kit's program).
            set(kit_native "native = -mcpu=generic\n")
            string(APPEND kit_ldflags " -mcpu=generic")
        else()
            set(kit_native "native = -march=native\n")
        endif()
        # The system the game is compiled for, named: the C library this kit was built on, not the player's. Left
        # out, zig looks at the player's system (/usr/bin/env, its libc, /usr/include) at each call, and the game
        # asks for that C library's newest parts: it then stops starting where another one is in place (a Flatpak's
        # or Steam's container, Bazzite and Silverblue gone back to an earlier image).
        if(CMAKE_CXX_COMPILER MATCHES "zig")
            execute_process(COMMAND getconf GNU_LIBC_VERSION OUTPUT_VARIABLE kit_glibc ERROR_QUIET)
            if(NOT kit_glibc MATCHES "^glibc ([0-9]+\\.[0-9]+)")
                message(FATAL_ERROR "getconf names no glibc version (${kit_glibc}): the player kit's compiler needs it")
            endif()
            string(REPLACE arm64 aarch64 kit_target "-target ${CMAKE_SYSTEM_PROCESSOR}-linux-gnu.${CMAKE_MATCH_1}")
            string(PREPEND lifted_text "${kit_target} ")
            string(PREPEND kit_ldflags "${kit_target} ")
        endif()
    else()
        message(FATAL_ERROR "no player kit for ${CMAKE_SYSTEM_NAME}")
    endif()
    string(JOIN " " kit_system_text ${kit_system_libraries})
    set(kit_whole_flags "-Wl,--whole-archive $kit/lib/libtokyobus_kit.a -Wl,--no-whole-archive")
    file(WRITE "${CMAKE_BINARY_DIR}/kit/build-flags.txt"
        "# Written by CMake for the player kit (QILIN_PLAYER_KIT).\n"
        "cxxflags = -O2 -DNDEBUG -std=c++23 -w ${lifted_text} -I$kit/include\n"
        "${kit_native}"
        "ldflags = ${kit_ldflags}\n"
        "libs = ${kit_whole_flags} $kit/lib/libtokyobus_libs.a${kit_icon} ${kit_system_text}\n")
    # Linked with stand-ins for the lifted code: the kit is complete.
    # game_key.cpp as `qilin lift` writes it, from the same template (recomp/src/game_key.cpp.in): the stand-in
    # doesn't define kTokyobusGameKey, so a link without it fails, as the player's would.
    set(QILIN_GAME_KEY tbg1)
    configure_file(${CMAKE_SOURCE_DIR}/recomp/src/game_key.cpp.in ${CMAKE_BINARY_DIR}/link_check/game_key.cpp @ONLY NEWLINE_STYLE LF)
    if(ANDROID)
        add_library(tokyobus_kit_link_check SHARED ${CMAKE_SOURCE_DIR}/tools/player-kit/link_check.cpp
                    ${CMAKE_BINARY_DIR}/link_check/game_key.cpp)
        target_link_options(tokyobus_kit_link_check PRIVATE -Wl,--no-undefined -Wl,-z,max-page-size=16384)
    else()
        add_executable(tokyobus_kit_link_check ${CMAKE_SOURCE_DIR}/tools/player-kit/link_check.cpp
                       ${CMAKE_BINARY_DIR}/link_check/game_key.cpp)
    endif()
    target_include_directories(tokyobus_kit_link_check PRIVATE ${CMAKE_SOURCE_DIR}/runtime/include)
    target_link_libraries(tokyobus_kit_link_check PRIVATE -Wl,--whole-archive "${kit_runtime}" -Wl,--no-whole-archive
                          "${kit_archive}" ${kit_system_libraries})
    add_dependencies(tokyobus_kit_link_check tokyobus_kit)
    if(WIN32)
        target_link_options(tokyobus_kit_link_check PRIVATE -static)
        add_dependencies(tokyobus_kit qilin_game_icon)
        install(FILES $<TARGET_OBJECTS:qilin_game_icon> DESTINATION kit/lib RENAME icon.o COMPONENT tokyobus)
    endif()
    install(TARGETS qilin RUNTIME DESTINATION kit COMPONENT tokyobus)
    install(FILES "${kit_runtime}" "${kit_archive}" DESTINATION kit/lib COMPONENT tokyobus)
    install(FILES "${CMAKE_BINARY_DIR}/kit/build-flags.txt" DESTINATION kit COMPONENT tokyobus)
endif()
include(${CMAKE_SOURCE_DIR}/tools/player-kit/kit-headers.cmake)
qilin_install_kit_headers(tokyobus)

# Android: the loader of an optional Turnip driver and the program that checks one, both in the app beside the
# compiler (package-android.py), never in the library a phone links.
if(QILIN_PLAYER_KIT AND ANDROID AND CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/android/turnip.cmake)
endif()
