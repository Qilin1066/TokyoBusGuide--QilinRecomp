# Part F: the GS (GIF packets, registers, local memory, drawing, display). docs/gs.md.
# tokyobus_gs is a library of its own: the machine (30-machine.cmake) links it.
get_filename_component(QILIN_GS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
add_library(tokyobus_gs STATIC
    ${QILIN_GS_ROOT}/tokyobus/src/gif.cpp
    ${QILIN_GS_ROOT}/tokyobus/src/gs.cpp
    ${QILIN_GS_ROOT}/tokyobus/src/gs_draw.cpp
    ${QILIN_GS_ROOT}/tokyobus/src/gs_mem.cpp)
target_include_directories(tokyobus_gs PUBLIC
    "${QILIN_GS_ROOT}/tokyobus/src"
    "${QILIN_GS_ROOT}/runtime/include")
target_compile_features(tokyobus_gs PUBLIC cxx_std_23)
if(TARGET qilin_rt)
    target_link_libraries(tokyobus_gs PUBLIC qilin_rt)
else()
    # rt::fatal lives in qilin_rt (20-runtime.cmake); without it, its one file comes in directly.
    target_sources(tokyobus_gs PRIVATE ${QILIN_GS_ROOT}/runtime/src/report.cpp)
endif()
if(TARGET qilin_warnings)
    target_link_libraries(tokyobus_gs PRIVATE qilin_warnings)
endif()

foreach(test gs_swizzle_test gs_gif_test gs_draw_test)
    add_executable(${test} ${QILIN_GS_ROOT}/tokyobus/tests/${test}.cpp)
    target_link_libraries(${test} PRIVATE tokyobus_gs)
    if(TARGET qilin_warnings)
        target_link_libraries(${test} PRIVATE qilin_warnings)
    endif()
    add_test(NAME ${test} COMMAND ${test})
endforeach()

# Part F2: the GS's Vulkan renderer (gs_vk.cpp, docs/gs.md "Vulkan renderer"), over the host layer's Vulkan. Its
# shaders are SPIR-V compiled ahead into tokyobus/src/gs_shaders.inc (tools/build_gs_shaders.py).
if(TARGET qilin_host)
    add_library(tokyobus_gs_vk STATIC ${QILIN_GS_ROOT}/tokyobus/src/gs_vk.cpp)
    target_link_libraries(tokyobus_gs_vk PUBLIC tokyobus_gs qilin_host)
    if(TARGET qilin_warnings)
        target_link_libraries(tokyobus_gs_vk PRIVATE qilin_warnings)
    endif()
    # Draws gs_draw_test's scenes and more on the GPU and in software, and compares. Skips (77) with no Vulkan 1.3.
    add_executable(gs_vk_test ${QILIN_GS_ROOT}/tokyobus/tests/gs_vk_test.cpp)
    target_link_libraries(gs_vk_test PRIVATE tokyobus_gs_vk)
    if(TARGET qilin_warnings)
        target_link_libraries(gs_vk_test PRIVATE qilin_warnings)
    endif()
    add_test(NAME gs_vk_test COMMAND gs_vk_test)
    set_tests_properties(gs_vk_test PROPERTIES SKIP_RETURN_CODE 77)
    # The host layer's pipeline cache file (host/src/pipeline_cache.cpp), which this renderer keeps in the data folder:
    # its header checks, then on a device the saver thread, a failed write kept pending, the end's write. Skips (77)
    # with no Vulkan 1.3 after the header checks.
    add_executable(qilin_pipeline_cache_test ${QILIN_GS_ROOT}/host/tests/pipeline_cache_test.cpp)
    target_link_libraries(qilin_pipeline_cache_test PRIVATE qilin_host)
    if(TARGET qilin_warnings)
        target_link_libraries(qilin_pipeline_cache_test PRIVATE qilin_warnings)
    endif()
    add_test(NAME qilin_pipeline_cache_test COMMAND qilin_pipeline_cache_test)
    set_tests_properties(qilin_pipeline_cache_test PROPERTIES SKIP_RETURN_CODE 77)
    # Vulkan structures are written {sType} with the rest zeroed (as host/'s are).
    if(NOT QILIN_REAL_MSVC)
        set_source_files_properties(${QILIN_GS_ROOT}/tokyobus/src/gs_vk.cpp ${QILIN_GS_ROOT}/tokyobus/tests/gs_vk_test.cpp
                                    ${QILIN_GS_ROOT}/host/tests/pipeline_cache_test.cpp
                                    PROPERTIES COMPILE_OPTIONS -Wno-missing-field-initializers)
    endif()
endif()
