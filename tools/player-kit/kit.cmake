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

# What the lifted code is compiled with, in build-flags.txt: as the game's own build compiles it (cmake/toolchain.cmake:
# -O2, no contraction, SSSE3 on x86-64), with no warnings. The launcher adds -Igen and this computer's processor.
set(kit_lifted_options -ffp-contract=off)
if(QILIN_IOS)
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/ios.cmake)
elseif(APPLE)
    include(${CMAKE_SOURCE_DIR}/tools/player-kit/macos.cmake)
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
list(APPEND kit_libraries tokyobus_settings qilin_host qilin_rt qilin_report qilin_volk qilin_imgui SDL3-static freetype)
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
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # SDL3 loads X11, Wayland, the sound servers and Vulkan at run time: the game links only glibc's own libraries.
        set(kit_system_libraries -lm -ldl -lpthread -lrt)
        set(kit_ldflags "-O2")
        set(kit_icon "")
        if(QILIN_ARM64)
            set(kit_native "native = -mcpu=native\n")
        else()
            set(kit_native "native = -march=native\n")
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
    add_executable(tokyobus_kit_link_check ${CMAKE_SOURCE_DIR}/tools/player-kit/link_check.cpp)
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
# What the lifted code includes.
install(DIRECTORY ${CMAKE_SOURCE_DIR}/runtime/include/qilin DESTINATION kit/include COMPONENT tokyobus)
