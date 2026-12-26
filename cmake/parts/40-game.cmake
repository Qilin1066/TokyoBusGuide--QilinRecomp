# Part I: the games' executables, tokyobus_tbg1 and tokyobus_tbg2, each built when QILIN_GEN_DIR_TBG1 / _TBG2 point at
# a folder with that game's translation in it:
#   qilin lift <disc.iso> --out <gen>   (ee_*.cpp, ee_functions.cpp, ee_lifted.hpp)
#   qilin vu   <disc.iso> --out <gen>   (vu*_<hash>.cpp, vu_programs_table.cpp)
# Each runs the game from its disc image: tokyobus_tbg1 <disc.iso>. docs/machine.md.
set(QILIN_GEN_DIR_TBG1 "" CACHE PATH "The lifted output (qilin lift, qilin vu) of Tokyo Bus Guide (SLPM-65032)")
set(QILIN_GEN_DIR_TBG2 "" CACHE PATH "The lifted output (qilin lift, qilin vu) of Tokyo Bus Guide 2 (SLPM-65982)")

# TOKYOBUS_HOST_SYMBOLS (MSVC): the executables with every function's symbols in a PDB, so TOKYOBUS_PROFILE and a
# fault's report name lifted functions (ee_00145098) and the runtime's own (host_profile.hpp).
option(TOKYOBUS_HOST_SYMBOLS "Build the games with symbols (a PDB) for TOKYOBUS_PROFILE and fault reports" OFF)

# The program (main.cpp) once for both games, as the player kit (tools/player-kit/kit.cmake) takes it: which game it
# runs is the translation it is linked with (kTokyobusGameKey, defined beside the lifted code below).
add_library(tokyobus_main STATIC ${CMAKE_SOURCE_DIR}/tokyobus/src/main.cpp ${CMAKE_SOURCE_DIR}/tokyobus/src/widescreen.cpp
                                  ${CMAKE_SOURCE_DIR}/tokyobus/src/frame_rate.cpp
                                  ${CMAKE_SOURCE_DIR}/tokyobus/src/fine_condition.cpp
                                  ${CMAKE_SOURCE_DIR}/recomp/src/cnf.cpp
                                  ${CMAKE_SOURCE_DIR}/recomp/src/iso.cpp
                                  ${CMAKE_SOURCE_DIR}/recomp/src/sha256.cpp)
target_include_directories(tokyobus_main PRIVATE ${CMAKE_SOURCE_DIR}/recomp/src)
target_link_libraries(tokyobus_main PUBLIC tokyobus_machine tokyobus_gs tokyobus_iop tokyobus_settings PRIVATE qilin_file_store qilin_warnings)
# (The version for the log's first line, main.cpp's set_build: in the kit's library too, built with the release.)
target_compile_definitions(tokyobus_main PRIVATE TOKYOBUS_VERSION="${PROJECT_VERSION}")
if(TARGET tokyobus_sound_iop)
    target_link_libraries(tokyobus_main PUBLIC tokyobus_sound_iop)
endif()
if(QILIN_HOST AND TARGET tokyobus_window)
    target_compile_definitions(tokyobus_main PRIVATE TOKYOBUS_WINDOW=1)
    target_link_libraries(tokyobus_main PUBLIC tokyobus_window tokyobus_gs_vk tokyobus_sound_host qilin_host_tokyobus)
endif()
qilin_game_target(tokyobus_main)

function(tokyobus_game key gen)
    if(NOT gen)
        return()
    endif()
    if(NOT EXISTS "${gen}/ee_functions.cpp")
        message(FATAL_ERROR "QILIN_GEN_DIR for ${key} (${gen}) has no ee_functions.cpp: run qilin lift <disc> --out ${gen}")
    endif()
    if(NOT EXISTS "${gen}/vu_programs_table.cpp")
        message(FATAL_ERROR "QILIN_GEN_DIR for ${key} (${gen}) has no vu_programs_table.cpp: run qilin vu <disc> --out ${gen}")
    endif()
    file(GLOB lifted CONFIGURE_DEPENDS "${gen}/ee_*.cpp" "${gen}/vu*.cpp")
    add_library(tokyobus_${key}_lifted STATIC ${lifted})
    target_include_directories(tokyobus_${key}_lifted PRIVATE "${gen}")
    target_link_libraries(tokyobus_${key}_lifted PUBLIC qilin_rt)
    target_compile_options(tokyobus_${key}_lifted PRIVATE ${QILIN_LIFTED_OPTIONS})
    if(MSVC)
        target_compile_options(tokyobus_${key}_lifted PRIVATE /bigobj /wd4100 /wd4189 /wd4702)
    else()
        target_compile_options(tokyobus_${key}_lifted PRIVATE -w)  # generated code: its warnings are the lifter's
    endif()
    # The VU programs (the hot loops of drawing): no stack-protector checks on their many small temporaries.
    file(GLOB vu_programs CONFIGURE_DEPENDS "${gen}/vu*.cpp")
    set_source_files_properties(${vu_programs} TARGET_DIRECTORY tokyobus_${key}_lifted
                                PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/GS-,-fno-stack-protector>")

    set(key_file "${CMAKE_CURRENT_BINARY_DIR}/tokyobus_${key}_key.cpp")
    set(QILIN_GAME_KEY "${key}")  # recomp/src/game_key.cpp.in, as `qilin lift` writes it
    configure_file("${CMAKE_SOURCE_DIR}/recomp/src/game_key.cpp.in" "${key_file}" @ONLY NEWLINE_STYLE LF)

    add_executable(tokyobus_${key} "${key_file}")
    target_link_libraries(tokyobus_${key} PRIVATE tokyobus_main tokyobus_${key}_lifted)
    qilin_game_target(tokyobus_${key}_lifted)
    qilin_game_target(tokyobus_${key})
    if(TARGET qilin_game_icon)
        target_link_libraries(tokyobus_${key} PRIVATE qilin_game_icon)
        if(MSVC)
            target_link_options(tokyobus_${key} PRIVATE /MANIFEST:NO)  # the manifest is game_icon.rc's
        endif()
    endif()
    if(MSVC AND TOKYOBUS_HOST_SYMBOLS)
        foreach(t tokyobus_${key}_lifted tokyobus_main tokyobus_machine)
            target_compile_options(${t} PRIVATE /Z7)
        endforeach()
        target_link_options(tokyobus_${key} PRIVATE /DEBUG:FULL /OPT:REF /OPT:ICF)
    endif()
    if(MSVC)
        target_link_options(tokyobus_${key} PRIVATE /STACK:8388608)
    elseif(MINGW)
        target_link_options(tokyobus_${key} PRIVATE -Wl,--stack,8388608)
    endif()
endfunction()

tokyobus_game(tbg1 "${QILIN_GEN_DIR_TBG1}")
tokyobus_game(tbg2 "${QILIN_GEN_DIR_TBG2}")
