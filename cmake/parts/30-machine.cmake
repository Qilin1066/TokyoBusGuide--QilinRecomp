# Part I: the machine (memory, the Bus, the hardware register map, the EE kernel and its threads, DMAC, VIF, INTC,
# timers). docs/machine.md. The other parts are reached through machine.hpp's Ports, set by the game's executable
# (40-game.cmake), so this library and its tests build without them.
add_library(tokyobus_machine STATIC
    ${CMAKE_SOURCE_DIR}/tokyobus/src/machine.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/bus.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/kernel.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/kernel_syscalls.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/thread.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/thread_host.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/intc.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/fine_condition.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/game_waits.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/timer.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/dmac.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/vif.cpp
    ${CMAKE_SOURCE_DIR}/tokyobus/src/vu_programs.cpp)  # part E's run-time glue (12-vu.cmake)
target_include_directories(tokyobus_machine PUBLIC ${CMAKE_SOURCE_DIR}/tokyobus/src ${CMAKE_SOURCE_DIR}/runtime/include)
target_compile_features(tokyobus_machine PUBLIC cxx_std_23)
find_package(Threads REQUIRED)
if(TARGET qilin_rt)
    target_link_libraries(tokyobus_machine PUBLIC qilin_rt)
endif()
target_link_libraries(tokyobus_machine PUBLIC qilin_report Threads::Threads PRIVATE qilin_file_store qilin_warnings)
target_link_libraries(tokyobus_machine PUBLIC tokyobus_settings)  # host_profile (TOKYOBUS_PROFILE samples the guest threads)

if(COMMAND qilin_game_target)
    qilin_game_target(tokyobus_machine)
endif()

add_executable(tokyobus_machine_test ${CMAKE_SOURCE_DIR}/tokyobus/tests/machine_test.cpp)
target_link_libraries(tokyobus_machine_test PRIVATE tokyobus_machine qilin_warnings)
add_test(NAME tokyobus_machine_test COMMAND tokyobus_machine_test)
