# -DBINARY=<program>: fails when the program contains the devtools. They run code in the process, a mod gets them only
# by naming a factory (docs/devtools.md), and the consumers here name none. Looks for the description of script.eval,
# too long a text for a compiler to turn into instructions.
file(READ "${CMAKE_CURRENT_LIST_DIR}/../../framework/src/devtools/script_commands.cpp" _source)
set(_text "RUNS CODE in this process: the JavaScript")
if(NOT _source MATCHES "${_text}")
    message(FATAL_ERROR "script.eval is no longer described as '${_text}': update what this looks for")
endif()
file(STRINGS "${BINARY}" _found REGEX "${_text}" LIMIT_COUNT 1)
if(_found)
    message(FATAL_ERROR "${BINARY} contains the devtools, and nothing in it asked for them")
endif()
