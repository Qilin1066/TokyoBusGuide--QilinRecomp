# Part E: VU0/VU1 microcode (docs/vu.md).
#   qilin_recomp += recomp/src/vu*.cpp (the decoder, the finder with `qilin vu`, the translator)
#   qilin_vu_test       decoder, float core, finder and lifter unit tests (ctest)
#   qilin_vu_difftest   random programs, translated, against a separately written reference interpreter (ctest)
# The runtime side is header-only (runtime/include/qilin/rt/vu.hpp, vu_ops.hpp); tokyobus/src/vu_programs.* is the
# machine's glue (30-machine adds it to tokyobus_machine; vu_programs_test here checks it alone).
if(NOT TARGET qilin_recomp)
    message(FATAL_ERROR "12-vu.cmake needs qilin_recomp (10-tools.cmake)")
endif()
target_sources(qilin_recomp PRIVATE
    recomp/src/vu.cpp
    recomp/src/vu_find.cpp
    recomp/src/vu_lift.cpp)

add_executable(qilin_vu_test recomp/tests/vu_test.cpp)
target_link_libraries(qilin_vu_test PRIVATE qilin_recomp qilin_report qilin_warnings)
qilin_tool(qilin_vu_test)
add_test(NAME qilin_vu_test COMMAND qilin_vu_test)

# The fast float path (vu_fast.hpp) against the exact model, bit for bit (random and edge operands, every dest mask).
add_executable(qilin_vu_fast_test recomp/tests/vu_fast_test.cpp)
target_include_directories(qilin_vu_fast_test PRIVATE runtime/include)
target_link_libraries(qilin_vu_fast_test PRIVATE qilin_report qilin_warnings)
qilin_tool(qilin_vu_fast_test)
add_test(NAME qilin_vu_fast_test COMMAND qilin_vu_fast_test)

# Random programs: the generator runs the lifter at build time, the test compiles its output.
set(QILIN_VU_DIFFTEST_PROGRAMS 200 CACHE STRING "Random programs in the VU difftest")
add_executable(qilin_vu_difftest_gen recomp/tests/vu_difftest/gen.cpp)
target_link_libraries(qilin_vu_difftest_gen PRIVATE qilin_recomp qilin_warnings)
qilin_tool(qilin_vu_difftest_gen)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/vu_difftest_cases.cpp
    COMMAND qilin_vu_difftest_gen ${CMAKE_CURRENT_BINARY_DIR}/vu_difftest_cases.cpp ${QILIN_VU_DIFFTEST_PROGRAMS}
    DEPENDS qilin_vu_difftest_gen
    COMMENT "Translating the VU difftest's random programs")
add_executable(qilin_vu_difftest
    recomp/tests/vu_difftest/run.cpp
    recomp/tests/vu_difftest/ref.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/vu_difftest_cases.cpp)
target_include_directories(qilin_vu_difftest PRIVATE recomp/tests/vu_difftest recomp/src runtime/include)
target_link_libraries(qilin_vu_difftest PRIVATE qilin_recomp qilin_report qilin_warnings)
if(NOT MSVC)
    target_compile_options(qilin_vu_difftest PRIVATE -ffp-contract=off)
endif()
qilin_tool(qilin_vu_difftest)
add_test(NAME qilin_vu_difftest COMMAND qilin_vu_difftest 8)

# The run-time glue (upload matching, MSCAL/MSCNT) with a made-up program table.
add_executable(qilin_vu_programs_test tokyobus/src/vu_programs.cpp recomp/tests/vu_programs_test.cpp)
target_include_directories(qilin_vu_programs_test PRIVATE tokyobus/src runtime/include)
target_link_libraries(qilin_vu_programs_test PRIVATE qilin_report qilin_warnings)
add_test(NAME qilin_vu_programs_test COMMAND qilin_vu_programs_test)
