# Fails the build when a shader source declares one of the checked set = 1 slots outside the
# place tools/set1_bindings.txt allows it.
#
#   cmake -DSOURCE_DIR=<velk-ui> -DLIST=<tools/set1_bindings.txt> -P check_set1_bindings.cmake
#
# Each arena slot belongs to one subsystem, and its binding is declared once, in that subsystem's
# include. The list's lines are `include <path> <slot>` for the include of a slot, and
# `legacy <path> <slot>` for a file that still declares a slot by hand until its subsystem moves
# to its include. A legacy line that is no longer needed fails too, so the list only shrinks.

cmake_minimum_required(VERSION 3.14)

if(NOT SOURCE_DIR OR NOT LIST)
    message(FATAL_ERROR "check_set1_bindings.cmake needs SOURCE_DIR and LIST")
endif()

# The slots checked: the culling arena and the arenas split from it.
set(checked_slots 16 17 18 19 20 21)

file(STRINGS "${LIST}" lines)
set(allowed "")
set(legacy_entries "")
foreach(line IN LISTS lines)
    if(line MATCHES "^[ \t]*(#|$)")
        continue()
    endif()
    if(NOT line MATCHES "^(include|legacy)[ \t]+([^ \t]+)[ \t]+([0-9]+)[ \t]*$")
        message(FATAL_ERROR "${LIST}: cannot read the line `${line}`")
    endif()
    list(APPEND allowed "${CMAKE_MATCH_2}:${CMAKE_MATCH_3}")
    if(CMAKE_MATCH_1 STREQUAL "legacy")
        list(APPEND legacy_entries "${CMAKE_MATCH_2}:${CMAKE_MATCH_3}")
    endif()
endforeach()

file(GLOB_RECURSE sources RELATIVE "${SOURCE_DIR}"
     "${SOURCE_DIR}/velk-render/*.glsl" "${SOURCE_DIR}/velk-render/*.h" "${SOURCE_DIR}/velk-render/*.cpp"
     "${SOURCE_DIR}/velk-scene/*.glsl" "${SOURCE_DIR}/velk-scene/*.h" "${SOURCE_DIR}/velk-scene/*.cpp"
     "${SOURCE_DIR}/plugins/*.glsl" "${SOURCE_DIR}/plugins/*.h" "${SOURCE_DIR}/plugins/*.cpp")

set(found "")
set(errors "")
foreach(source IN LISTS sources)
    # Every layout(...) group, over as many lines as it takes, its qualifiers in any order.
    file(READ "${SOURCE_DIR}/${source}" content)
    string(REGEX MATCHALL "layout[ \t\r\n]*\\([^)]*\\)" declarations "${content}")
    foreach(declaration IN LISTS declarations)
        if(NOT declaration MATCHES "[(, \t\r\n]set[ \t\r\n]*=[ \t\r\n]*1[ \t\r\n]*[,)]")
            continue()
        endif()
        if(NOT declaration MATCHES "[(, \t\r\n]binding[ \t\r\n]*=[ \t\r\n]*([0-9]+)")
            continue()
        endif()
        set(slot "${CMAKE_MATCH_1}")
        list(FIND checked_slots "${slot}" checked)
        if(checked EQUAL -1)
            continue()
        endif()
        list(APPEND found "${source}:${slot}")
        list(FIND allowed "${source}:${slot}" known)
        if(known EQUAL -1)
            list(APPEND errors "${source} declares set = 1, binding = ${slot} by hand: use that slot's include")
        endif()
    endforeach()
endforeach()

foreach(entry IN LISTS legacy_entries)
    list(FIND found "${entry}" used)
    if(used EQUAL -1)
        list(APPEND errors "${LIST}: `legacy ${entry}` no longer declares that slot; remove the line")
    endif()
endforeach()

if(errors)
    list(REMOVE_DUPLICATES errors)
    string(REPLACE ";" "\n  " text "${errors}")
    message(FATAL_ERROR "set = 1 bindings outside their includes:\n  ${text}")
endif()
