# Read by ctest after ctest_discover.cmake has run for every binary: when FW_TEST_FILTER names no module of any, a test
# that fails and prints the modules there are.
#
#   FW_TEST_BINARY      any of the binaries, as the last ctest_discover.cmake left it
if(NOT FW_TEST_MODULES_FOUND)
    add_test(no_module_matches "${FW_TEST_BINARY}")
endif()
