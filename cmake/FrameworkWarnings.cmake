# fw_apply_warnings(<target>)
#
# The warnings the Framework's own targets build with. Never applied to a vendor, whose headers are system headers here
# (vendors/ is added with SYSTEM), nor to a project linking the Framework.
#
# GCC and Clang only: the Windows sources have not been through MSVC's /W4 yet.
option(FW_WARNINGS_AS_ERRORS "Fail the build on a warning in the Framework's own sources (CI sets it)" OFF)

function(fw_apply_warnings target)
    if(MSVC)
        return()
    endif()
    # -Wno-unused-parameter again, after -Wextra: Clang lets the last of the two win, so FrameworkSetup's would not hold.
    # In one SHELL: string, or CMake drops the repeated option.
    target_compile_options(${target} PRIVATE -Wall "SHELL:-Wextra -Wno-unused-parameter")
    if(FW_WARNINGS_AS_ERRORS)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
endfunction()
