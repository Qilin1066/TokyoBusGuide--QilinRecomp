# Part B: the build-time tools (docs/tools.md, docs/disc-and-elf.md).
#   qilin_recomp  STATIC: recomp/src (disc, ELF, identify, IRX; parts C and E add their sources with target_sources)
#   qilin         the command-line tool (recomp/src/main.cpp)
#   qilin_disc_test  unit tests on synthetic discs and ELFs (ctest)
# No SDL or Vulkan here.

add_library(qilin_recomp STATIC
    recomp/src/iso.cpp
    recomp/src/cnf.cpp
    recomp/src/ps2elf.cpp
    recomp/src/identify.cpp
    recomp/src/irx.cpp
    recomp/src/sha256.cpp)
target_include_directories(qilin_recomp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/recomp/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime/include")
target_compile_features(qilin_recomp PUBLIC cxx_std_23)
target_link_libraries(qilin_recomp PRIVATE qilin_warnings)
qilin_tool(qilin_recomp)

add_executable(qilin recomp/src/main.cpp)
target_link_libraries(qilin PRIVATE qilin_recomp qilin_warnings)
target_compile_definitions(qilin PRIVATE QILIN_VERSION="${PROJECT_VERSION}")
qilin_tool(qilin)
if(WIN32)
    target_link_libraries(qilin PRIVATE shell32)  # CommandLineToArgvW (qilin/command_line.hpp)
endif()

add_executable(qilin_disc_test recomp/tests/disc_test.cpp)
target_link_libraries(qilin_disc_test PRIVATE qilin_recomp qilin_warnings)
qilin_tool(qilin_disc_test)
add_test(NAME qilin_disc_test COMMAND qilin_disc_test)
