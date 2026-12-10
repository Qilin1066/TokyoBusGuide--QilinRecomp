# Part D: the runtime library lifted code links against (qilin_rt) and the EE helpers' differential test.
# The EE helpers themselves are header-only (runtime/include/qilin/rt/ee_*.hpp, vu_float.hpp); docs/ee-ops.md.
add_library(qilin_rt STATIC ${CMAKE_SOURCE_DIR}/runtime/src/ee.cpp)
target_include_directories(qilin_rt PUBLIC ${CMAKE_SOURCE_DIR}/runtime/include)
target_compile_features(qilin_rt PUBLIC cxx_std_23)
if(TARGET qilin_report)
    target_link_libraries(qilin_rt PUBLIC qilin_report)  # rt::log / rt::fatal (00-base builds report.cpp once)
else()
    target_sources(qilin_rt PRIVATE ${CMAKE_SOURCE_DIR}/runtime/src/report.cpp)
endif()
if(TARGET qilin_warnings)
    target_link_libraries(qilin_rt PRIVATE qilin_warnings)
endif()
# No contraction into fma anywhere float arithmetic is done (the helpers are integer-only; lifted code and the
# reference interpreter use host doubles). PUBLIC so everything linking qilin_rt gets it too.
if(NOT MSVC)
    target_compile_options(qilin_rt PUBLIC -ffp-contract=off)
endif()

# Every EE helper against a separately written reference interpreter, on random edge-biased inputs.
add_executable(qilin_ee_difftest
    ${CMAKE_SOURCE_DIR}/recomp/tests/ee_difftest/ref.cpp
    ${CMAKE_SOURCE_DIR}/recomp/tests/ee_difftest/run.cpp
)
target_link_libraries(qilin_ee_difftest PRIVATE qilin_rt)
if(TARGET qilin_warnings)
    target_link_libraries(qilin_ee_difftest PRIVATE qilin_warnings)
endif()
add_test(NAME ee_difftest COMMAND qilin_ee_difftest 2000)
