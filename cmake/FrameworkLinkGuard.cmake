# fw_assert_not_linked(<target> <forbidden>...)
#
# Fails the configure, naming the path, when <target> reaches one of the <forbidden> targets through what it links: a
# dedicated server must not carry a browser or a UI toolkit. A forbidden name that is no target on this platform is
# fine. Call it after the link lines it checks.
#
# It follows targets, aliases and $<LINK_ONLY:...>. Any other generator expression is skipped.
function(fw_assert_not_linked target)
    set(_forbidden "")
    foreach(_name IN LISTS ARGN)
        _fw_link_guard_resolve(_resolved "${_name}")
        list(APPEND _forbidden "${_name}" ${_resolved})
    endforeach()

    # Breadth first; _paths runs beside _queue and holds how each entry was reached.
    set(_queue "${target}")
    set(_paths "${target}")
    set(_seen "${target}")
    while(_queue)
        list(POP_FRONT _queue _current)
        list(POP_FRONT _paths _path)
        foreach(_property IN ITEMS LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(_libraries "${_current}" ${_property})
            if(NOT _libraries)
                continue()
            endif()
            foreach(_library IN LISTS _libraries)
                string(REGEX REPLACE "^\\$<LINK_ONLY:(.+)>$" "\\1" _library "${_library}")
                _fw_link_guard_resolve(_resolved "${_library}")
                if(_library IN_LIST _forbidden OR (_resolved AND _resolved IN_LIST _forbidden))
                    message(FATAL_ERROR "${target} must not link ${_library}, and reaches it through ${_path}")
                endif()
                if(_resolved AND NOT _resolved IN_LIST _seen)
                    list(APPEND _seen "${_resolved}")
                    list(APPEND _queue "${_resolved}")
                    list(APPEND _paths "${_path} -> ${_resolved}")
                endif()
            endforeach()
        endforeach()
    endwhile()
endfunction()

# The target a name stands for, through an alias; empty when it is none.
function(_fw_link_guard_resolve out name)
    set(_resolved "")
    if(TARGET "${name}")
        set(_resolved "${name}")
        get_target_property(_aliased "${name}" ALIASED_TARGET)
        if(_aliased)
            set(_resolved "${_aliased}")
        endif()
    endif()
    set(${out} "${_resolved}" PARENT_SCOPE)
endfunction()
