# The shared files' check as a test (docs/shared-code.md): every file of the
# groups this repository carries matches tools/shared/<group>.sha256, so a
# shared file changed here and not in the master copy (or changed in the
# master without its record) fails CI. The same file in every port that shares
# files (the host group's members).
find_package(Python3 COMPONENTS Interpreter QUIET)
find_package(Git QUIET)
if(Python3_Interpreter_FOUND AND GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    add_test(NAME shared_files_check COMMAND Python3::Interpreter "${CMAKE_SOURCE_DIR}/tools/shared/sync.py" --check
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    add_test(NAME shared_sync_test COMMAND Python3::Interpreter -B "${CMAKE_SOURCE_DIR}/tools/shared/sync_test.py"
             WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    # The pinned files' downloads, against a server of the test's own: refused, wrong, gone.
    add_test(NAME shared_fetch_file_test COMMAND Python3::Interpreter -B "${CMAKE_SOURCE_DIR}/tools/shared/fetch_file_test.py"
             --cmake "${CMAKE_COMMAND}")
    set_tests_properties(shared_fetch_file_test PROPERTIES TIMEOUT 300)
    # The other shared tools' own tests (offline: zig and CMake mocked), which CI didn't run.
    foreach(tool preflight shader_build)
        add_test(NAME shared_${tool}_test COMMAND Python3::Interpreter -B "${CMAKE_SOURCE_DIR}/tools/shared/${tool}_test.py"
                 WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}")
    endforeach()
endif()
