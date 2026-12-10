# Part C: the R5900 decoder, the control-flow pass and the lifter (docs/ee-lift.md).
#   qilin_recomp += recomp/src/ee*.cpp (the `qilin insns|cfg|lift` commands live in ee_lift.cpp)
#   qilin_ee_test  unit tests: decoder text, control flow and lifting on synthetic code (ctest)
target_sources(qilin_recomp PRIVATE
    recomp/src/ee.cpp
    recomp/src/ee_cfg.cpp
    recomp/src/ee_lift.cpp)

add_executable(qilin_ee_test recomp/tests/ee_test.cpp)
target_link_libraries(qilin_ee_test PRIVATE qilin_recomp qilin_warnings)
qilin_tool(qilin_ee_test)
add_test(NAME qilin_ee_test COMMAND qilin_ee_test)

# The executed differential test of lifted code (docs/ee-lift.md, "Verification"): qilin_ee_progtest_gen writes random
# R5900 programs and lifts them through the control-flow pass and the lifter; the lifted C++ is compiled into
# qilin_ee_progtest, which runs every program from random states against its own reference interpreter.
add_executable(qilin_ee_progtest_gen recomp/tests/ee_progtest/gen.cpp)
target_link_libraries(qilin_ee_progtest_gen PRIVATE qilin_recomp qilin_warnings)
qilin_tool(qilin_ee_progtest_gen)

set(QILIN_PROGTEST_PROGRAMS 160 CACHE STRING "Random programs in the EE program test")
set(QILIN_PROGTEST_SEED 0x9E3779B97F4A7C15 CACHE STRING "The EE program test generator's seed")
set(QILIN_PROGTEST_DIR ${CMAKE_CURRENT_BINARY_DIR}/ee_progtest)
set(QILIN_PROGTEST_LIFTED
    ${QILIN_PROGTEST_DIR}/progtest_lifted_0.cpp ${QILIN_PROGTEST_DIR}/progtest_lifted_1.cpp
    ${QILIN_PROGTEST_DIR}/progtest_lifted_2.cpp ${QILIN_PROGTEST_DIR}/progtest_lifted_3.cpp)
add_custom_command(
    OUTPUT ${QILIN_PROGTEST_LIFTED} ${QILIN_PROGTEST_DIR}/progtest_image.bin
    COMMAND qilin_ee_progtest_gen ${QILIN_PROGTEST_DIR} ${QILIN_PROGTEST_PROGRAMS} ${QILIN_PROGTEST_SEED}
    DEPENDS qilin_ee_progtest_gen
    COMMENT "Generating and lifting the EE test programs"
    VERBATIM)

# Generated code: no warnings policy (as the games' lifted code, cmake/parts/40-game.cmake).
add_library(qilin_ee_progtest_lifted STATIC ${QILIN_PROGTEST_LIFTED})
target_link_libraries(qilin_ee_progtest_lifted PUBLIC qilin_rt)
target_include_directories(qilin_ee_progtest_lifted PUBLIC ${QILIN_PROGTEST_DIR})
if(MSVC)
    target_compile_options(qilin_ee_progtest_lifted PRIVATE /bigobj /wd4100 /wd4189 /wd4702)
else()
    target_compile_options(qilin_ee_progtest_lifted PRIVATE -w)
endif()

add_executable(qilin_ee_progtest recomp/tests/ee_progtest/run.cpp recomp/tests/ee_difftest/ref.cpp)
target_include_directories(qilin_ee_progtest PRIVATE recomp/src recomp/tests/ee_difftest)
target_link_libraries(qilin_ee_progtest PRIVATE qilin_ee_progtest_lifted qilin_recomp qilin_rt qilin_warnings)
qilin_tool(qilin_ee_progtest)
add_test(NAME qilin_ee_progtest COMMAND qilin_ee_progtest ${QILIN_PROGTEST_DIR}/progtest_image.bin)
