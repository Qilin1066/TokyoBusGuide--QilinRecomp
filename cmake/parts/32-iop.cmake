# 32-iop (part G): the IOP's services, provided natively (docs/iop.md).
#
#   tokyobus_iop   STATIC: the SIF and its command/RPC protocol, loadfile, the IOP heap, cdvd, fileio, padman,
#                  mcserv/mcxserv, lgdev. The machine (30-machine) links it and the sound part (33-sound) registers
#                  its modules and servers into it.
#   iop_test       the protocol against a fake EE, cdvd on a synthetic ISO, the memory card folder, lgdev, the
#                  sound modules' hooks, the wheel as the pad.
#   tokyobus_wheel_core STATIC: the wheel's maths and the [wheel] settings (pad_wheel, settings_wheel).
#   tokyobus_wheel STATIC (QILIN_HOST): the host's steering wheel through SDL (input, force feedback, MOZA's
#                  physical angle) and the F1 menu's Wheel page (docs/wheels.md).
#   wheel_test     the wheel's maths and settings, WheelInput on SDL virtual joysticks, MOZA through a mock DLL.

add_library(tokyobus_iop STATIC
    ${CMAKE_SOURCE_DIR}/tokyobus/src/iop.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/iop_lgdev.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/cdvd.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/disc_wait.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/fileio.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/pad.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/memcard.cpp)
target_include_directories(tokyobus_iop PUBLIC
    ${CMAKE_SOURCE_DIR}/tokyobus/src
    ${CMAKE_SOURCE_DIR}/host/include)
target_link_libraries(tokyobus_iop PUBLIC qilin_report tokyobus_wheel_core PRIVATE qilin_file_store qilin_warnings)

# The wheel's maths and its [wheel] settings: no SDL, no IOP (part A's tokyobus_settings links it for the section).
add_library(tokyobus_wheel_core STATIC
    ${CMAKE_SOURCE_DIR}/tokyobus/src/pad_wheel.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/settings_wheel.cpp)
target_include_directories(tokyobus_wheel_core PUBLIC
    ${CMAKE_SOURCE_DIR}/tokyobus/src
    ${CMAKE_SOURCE_DIR}/host/include)
target_compile_features(tokyobus_wheel_core PUBLIC cxx_std_23)
target_link_libraries(tokyobus_wheel_core PRIVATE qilin_warnings)

if(BUILD_TESTING OR NOT DEFINED BUILD_TESTING)
    add_executable(iop_test ${CMAKE_SOURCE_DIR}/tokyobus/tests/iop_test.cpp)
    target_link_libraries(iop_test PRIVATE tokyobus_iop qilin_file_store qilin_warnings)
    add_test(NAME iop_test COMMAND iop_test "${CMAKE_CURRENT_BINARY_DIR}/iop_test_work")
    # A disc the game can't read stops it with a clear message (rt::fatal), never a drive left "not ready".
    foreach(fatal_case IN ITEMS
            "no-image|no disc image was given"
            "missing-image|can't be opened as an ISO 9660 disc image"
            "invalid-image|can't be opened as an ISO 9660 disc image"
            "raw-read|sceCdRead with data pattern 1"
            "raw-chain|sceCdReadChain with data pattern 1"
            "read-past-end|past the image's 30 sectors"
            "chain-past-end|past the image's 30 sectors"
            "fileio-cut-short|the disc image can't be read at sector 22"
            "lgdev-short-receive|lgdev function 0x6 with 576 bytes sent and 32 to receive"
            "lgdev-short-effect|lgdev function 0x7 with 116 bytes sent"
            "rpc-huge-receive|answers into EE 0x00120000")
        string(REPLACE "|" ";" fatal_parts "${fatal_case}")
        list(GET fatal_parts 0 fatal_name)
        list(GET fatal_parts 1 fatal_message)
        add_test(NAME iop_test_fatal_${fatal_name}
                 COMMAND iop_test "${CMAKE_CURRENT_BINARY_DIR}/iop_test_fatal_${fatal_name}" --fatal ${fatal_name})
        set_tests_properties(iop_test_fatal_${fatal_name} PROPERTIES PASS_REGULAR_EXPRESSION "stopped: IOP: .*${fatal_message}")
    endforeach()
endif()

if(QILIN_HOST)
    add_library(tokyobus_wheel STATIC
        ${CMAKE_SOURCE_DIR}/tokyobus/src/pad_wheel_sdl.cpp
        ${CMAKE_SOURCE_DIR}/tokyobus/src/pad_wheel_moza.cpp
        ${CMAKE_SOURCE_DIR}/tokyobus/src/menu_wheel.cpp)
    target_link_libraries(tokyobus_wheel PUBLIC tokyobus_iop SDL3::SDL3-static PRIVATE qilin_imgui qilin_warnings)
    if(BUILD_TESTING OR NOT DEFINED BUILD_TESTING)
        add_executable(wheel_test ${CMAKE_SOURCE_DIR}/tokyobus/tests/wheel_test.cpp)
        target_link_libraries(wheel_test PRIVATE tokyobus_wheel qilin_warnings)
        if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
            add_library(tokyobus_mock_moza SHARED
                ${CMAKE_SOURCE_DIR}/tokyobus/tests/mock_moza.cpp
                ${CMAKE_SOURCE_DIR}/tokyobus/tests/mock_moza.def)
            add_dependencies(wheel_test tokyobus_mock_moza)
            add_test(NAME wheel_test COMMAND wheel_test $<TARGET_FILE:tokyobus_mock_moza>)
        else()
            add_test(NAME wheel_test COMMAND wheel_test)
        endif()
    endif()
endif()
