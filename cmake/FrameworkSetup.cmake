set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_DEBUG ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_MINSIZEREL ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE ${CMAKE_BINARY_DIR}/bin)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")

if(MSVC)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
    add_compile_options(/MP /nologo /wd4275 /wd4146 /wd4251 /wd4005 /wd4305 /wd4100)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/bigobj> $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>)
    # /Zi unless the build chose where debug information goes (FrameworkCompilerCache.cmake does), which CMake heeds
    # only with CMP0141 set to NEW. A project that includes this file may not have it, nor CMake 3.25, which brought it.
    set(_fw_debug_format_policy "")
    if(POLICY CMP0141)
        cmake_policy(GET CMP0141 _fw_debug_format_policy)
    endif()
    set(CMAKE_CXX_FLAGS_DEBUG "/external:W0")
    if(NOT CMAKE_MSVC_DEBUG_INFORMATION_FORMAT OR NOT _fw_debug_format_policy STREQUAL "NEW")
        set(CMAKE_CXX_FLAGS_DEBUG "/Zi ${CMAKE_CXX_FLAGS_DEBUG}")
    endif()
    set(CMAKE_SHARED_LINKER_FLAGS "/SAFESEH:NO")
    set(CMAKE_EXE_LINKER_FLAGS "/SAFESEH:NO")

    set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -DFW_DEBUG")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
endif()

if(UNIX OR APPLE)
    set(DISABLED_WARNS 
        -Wno-pedantic 
        -Wno-unused-parameter 
        -Wno-unused-result
        -Wno-deprecated-declarations 
        -Wno-invalid-offsetof
    )
    add_compile_options(${DISABLED_WARNS})
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()