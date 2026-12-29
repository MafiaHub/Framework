# Read by ctest when it starts (TEST_INCLUDE_FILES), not by CMake: asks a test binary for its modules and
# makes each one a test of its own process, so ctest can run them side by side, time them and stop one
# that hangs. The modules are the binary's to name; there is no list to keep here.
#
# Variables, set by the file fw_discover_unit_tests() generates:
#   FW_TEST_BINARY      the binary
#   FW_TEST_SUITE       prefix of the test names: <suite>.<module>
#   FW_TEST_SCRATCH     directory for the tests' temporary files, emptied here
#   FW_TEST_LONG        regex of the modules that take longest, started first so none is left running alone
#
# FW_TEST_FILTER selects modules here as it does for the binary itself.
set(ENV{FW_TEST_LIST} 1)
execute_process(COMMAND "${FW_TEST_BINARY}" OUTPUT_VARIABLE _modules ERROR_VARIABLE _errors RESULT_VARIABLE _result)
unset(ENV{FW_TEST_LIST})

if(NOT _result EQUAL 0)
    # A filter may well name modules of one binary only: ctest_require_modules.cmake looks at all of them.
    if(_modules MATCHES "matches no module")
        return()
    endif()
    # An error raised here would leave ctest running nothing, and succeeding. The whole binary as one test instead: it
    # fails with what went wrong, or does run every module.
    message("${FW_TEST_BINARY} could not list its modules (${_result}):\n${_modules}${_errors}")
    set(FW_TEST_MODULES_FOUND TRUE)
    add_test("${FW_TEST_SUITE}" "${FW_TEST_BINARY}")
    set_tests_properties("${FW_TEST_SUITE}" PROPERTIES RUN_SERIAL TRUE TIMEOUT 1500)
    return()
endif()
set(FW_TEST_MODULES_FOUND TRUE)

file(REMOVE_RECURSE "${FW_TEST_SCRATCH}")
string(REGEX MATCHALL "[^\r\n]+" _modules "${_modules}")
foreach(_module IN LISTS _modules)
    set(_test "${FW_TEST_SUITE}.${_module}")
    # Several modules use fixed names under the temporary directory: each gets its own.
    set(_scratch "${FW_TEST_SCRATCH}/${_module}")
    file(MAKE_DIRECTORY "${_scratch}")
    add_test("${_test}" "${FW_TEST_BINARY}")
    set_tests_properties("${_test}" PROPERTIES
        WORKING_DIRECTORY "${_scratch}"
        ENVIRONMENT "FW_TEST_MODULE=${_module};TMPDIR=${_scratch};TMP=${_scratch};TEMP=${_scratch}"
        TIMEOUT 300)
    if(FW_TEST_LONG AND _module MATCHES "${FW_TEST_LONG}")
        set_tests_properties("${_test}" PROPERTIES COST 100)
    endif()
    # Judged on a real clock, by what was heard when or by how much was done in a window: a busy neighbour shows.
    if(_module MATCHES "^(voice_client|voice_capture|voice_classroom|voice_crowd|run_until)$")
        set_tests_properties("${_test}" PROPERTIES RUN_SERIAL TRUE)
    endif()
    # They share the desktop's one keyboard, cursor and foreground window.
    if(_module MATCHES "^(physical_keys|polling_input|window_input)$")
        set_tests_properties("${_test}" PROPERTIES RESOURCE_LOCK desktop)
    endif()
endforeach()
