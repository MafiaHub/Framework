# Compiles through sccache when it is installed, so a file whose inputs did not change is not compiled again, whichever
# branch or build tree compiled it last. Included after project() and before any target is created.
#
# A launcher given with -DCMAKE_CXX_COMPILER_LAUNCHER wins.
option(FW_COMPILER_CACHE "Compile through sccache when it is installed" ON)

if(FW_COMPILER_CACHE AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(FW_SCCACHE sccache)
    if(FW_SCCACHE)
        message(STATUS "sccache: ${FW_SCCACHE}")
        set(CMAKE_C_COMPILER_LAUNCHER "${FW_SCCACHE}")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${FW_SCCACHE}")
        # /Zi writes the debug information of many objects into one PDB, which cannot be cached; /Z7 keeps each object's in
        # itself. The final link writes a full PDB either way.
        if(MSVC AND NOT CMAKE_MSVC_DEBUG_INFORMATION_FORMAT)
            set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT "$<$<CONFIG:Debug,RelWithDebInfo>:Embedded>")
        endif()
    endif()
endif()
