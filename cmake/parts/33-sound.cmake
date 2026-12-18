# Part H: the SPU2 and the native IOP sound modules (docs/sound.md).
#   tokyobus_sound       STATIC: the SPU2, the sound system, tbg1's SSD, tbg2's LIBSND2/LIBPCM/LIBSTM with the HD/BD
#                        synth and the SQ player, and the mixer thread (sound_output: host/'s pacer, a null device)
#   tokyobus_sound_host  STATIC (QILIN_HOST): the mixer's way to the host's sound card (host/'s AudioOut)
#   tokyobus_sound_iop   STATIC (when part G's tokyobus_iop exists): the modules on the IOP (sound_iop.cpp)
#   tokyobus_sound_test  unit tests (no game data)

add_library(tokyobus_sound STATIC
    tokyobus/src/spu2.cpp
    tokyobus/src/sound_system.cpp
    tokyobus/src/sound_ssd.cpp
    tokyobus/src/sound_stm.cpp
    tokyobus/src/sound_pcm.cpp
    tokyobus/src/sound_snd2.cpp
    tokyobus/src/synth_hd.cpp
    tokyobus/src/synth_sq.cpp
    tokyobus/src/sound_output.cpp)
target_include_directories(tokyobus_sound PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/tokyobus/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/host/include")
target_compile_features(tokyobus_sound PUBLIC cxx_std_23)
target_link_libraries(tokyobus_sound PUBLIC qilin_report tokyobus_settings Threads::Threads PRIVATE qilin_warnings)
if(COMMAND qilin_game_target)
    qilin_game_target(tokyobus_sound)
endif()

if(QILIN_HOST)
    add_library(tokyobus_sound_host STATIC tokyobus/src/sound_output_host.cpp)
    target_link_libraries(tokyobus_sound_host PUBLIC tokyobus_sound qilin_host_tokyobus PRIVATE qilin_warnings)
endif()

if(TARGET tokyobus_iop)
    add_library(tokyobus_sound_iop STATIC tokyobus/src/sound_iop.cpp)
    target_link_libraries(tokyobus_sound_iop PUBLIC tokyobus_sound tokyobus_iop PRIVATE qilin_warnings)
endif()

add_executable(tokyobus_sound_test tokyobus/tests/sound_test.cpp)
target_link_libraries(tokyobus_sound_test PRIVATE tokyobus_sound qilin_warnings)
add_test(NAME tokyobus_sound_test COMMAND tokyobus_sound_test)
# Damaged sound data stops with a clear message (rt::fatal), not garbage or an out-of-memory end.
foreach(fatal_case IN ITEMS
        "hd-wrapped-offset|HD bank: Vagi entry 0 at 0x100000010 is past the end"
        "voice-24|SPU2: sceSdSetParam with voice 25"
        "huge-vac|is 0xf0000000 bytes, more than a VAC bank can be")
    string(REPLACE "|" ";" fatal_parts "${fatal_case}")
    list(GET fatal_parts 0 fatal_name)
    list(GET fatal_parts 1 fatal_message)
    add_test(NAME tokyobus_sound_test_fatal_${fatal_name} COMMAND tokyobus_sound_test --fatal ${fatal_name})
    set_tests_properties(tokyobus_sound_test_fatal_${fatal_name} PROPERTIES PASS_REGULAR_EXPRESSION "${fatal_message}")
endforeach()
