# Keep the driver loader out of the on-device game link and out of the x86 emulator kit.
FetchContent_Declare(adrenotools
    GIT_REPOSITORY https://github.com/bylaws/libadrenotools.git
    GIT_TAG 8fae8ce254dfc1344527e05301e43f37dea2df80)
FetchContent_MakeAvailable(adrenotools)
set_target_properties(adrenotools linkernsbypass PROPERTIES POSITION_INDEPENDENT_CODE ON)

set(turnip_source ${CMAKE_CURRENT_LIST_DIR}/turnip.cpp)
add_library(qilin_turnip SHARED ${turnip_source})
add_executable(qilin_turnip_probe ${turnip_source})
set_target_properties(qilin_turnip_probe PROPERTIES OUTPUT_NAME libqilin_turnip_probe.so)
target_compile_definitions(qilin_turnip_probe PRIVATE QILIN_TURNIP_PROBE)
foreach(target qilin_turnip qilin_turnip_probe)
    target_link_libraries(${target} PRIVATE adrenotools Vulkan::Headers ${CMAKE_DL_LIBS})
    set_target_properties(${target} PROPERTIES CXX_VISIBILITY_PRESET hidden)
endforeach()
foreach(target qilin_turnip qilin_turnip_probe main_hook hook_impl)
    set_target_properties(${target} PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/turnip
                                               RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/turnip)
endforeach()
add_dependencies(qilin_turnip main_hook)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/turnip)
configure_file(${adrenotools_SOURCE_DIR}/LICENSE ${CMAKE_BINARY_DIR}/turnip/AdrenoTools.txt COPYONLY)
configure_file(${adrenotools_SOURCE_DIR}/lib/linkernsbypass/LICENSE
               ${CMAKE_BINARY_DIR}/turnip/LinkerNamespaceBypass.txt COPYONLY)
