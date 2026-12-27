#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
#
# What a client's dispatch does after each read stays in the dispatch (Huly QB-1284, QB-1415). `[[likely]]` on a test of
# two conditions weighs the edge of each as never taken: when both lead to the code after the read, a compiler that splits
# the cold code of a function moves that code out too, and every read calls it (io.h, the tests of ok() and of EV_READ).
#
#   OBJECT   client.cpp's object: qb_contract_after_a_read(), which its handlers call after a read, is reached from the
#            dispatch, itself or by a function it calls, and from none of the `.cold` parts the compiler splits.
#   CONTROL  control.cpp's object, two dispatches with that hint, one that makes the call and one that makes it by a function
#            of its own: the same reading must find both in a `.cold` part, or the compiler splits nothing here and this
#            check says nothing.
#
# Both compiled at -O2 with -ffunction-sections, so that a relocation section names its function, and a relocation the
# function it calls -- or that function's section, for one the file keeps to itself.
#
#   cmake -DOBJECT=<client.cpp's object> -DCONTROL=<control.cpp's object> -DREADELF=<path> -P check.cmake
#
# Registered in tests/io/unit/CMakeLists.txt.

cmake_minimum_required(VERSION 3.24)
foreach(_var OBJECT CONTROL READELF)
    if("${${_var}}" STREQUAL "")
        message(FATAL_ERROR "read-path: ${_var} is required")
    endif()
endforeach()

# The functions of `object` that reach qb_contract_after_a_read(), by a call of their own or by one of a function they
# call: the `.cold` parts in `cold`, the others in `hot`.
function(read_path_callers object hot cold)
    execute_process(COMMAND "${READELF}" -r -W "${object}" OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "read-path: ${READELF} failed on ${object} (${_rc}): ${_err}")
    endif()
    # _by_<function>: the functions whose code names it.
    string(REGEX MATCHALL "Relocation section '[^']*'|R_X86_64_[A-Z0-9_]+ +[0-9a-f]+ +[^ \n]+" _lines "${_out}")
    set(_function "")
    set(_prefix "\\.text\\.(unlikely\\.|hot\\.|split\\.)?")
    foreach(_line IN LISTS _lines)
        if(_line MATCHES "^Relocation section '(\\.rela${_prefix})?([^']*)'")
            set(_function "")
            if(CMAKE_MATCH_1)
                set(_function "${CMAKE_MATCH_3}")
            endif()
        elseif(_function)
            string(REGEX REPLACE "^.* " "" _named "${_line}")
            string(REGEX REPLACE "^${_prefix}" "" _named "${_named}")
            list(APPEND _by_${_named} "${_function}")
        endif()
    endforeach()
    set(_reach "")
    set(_left qb_contract_after_a_read)
    while(_left)
        list(POP_FRONT _left _named)
        foreach(_function IN LISTS _by_${_named})
            if(NOT _function IN_LIST _reach)
                list(APPEND _reach "${_function}")
                list(APPEND _left "${_function}")
            endif()
        endforeach()
    endwhile()
    set(_cold "${_reach}")
    list(FILTER _cold INCLUDE REGEX "\\.cold")
    list(FILTER _reach EXCLUDE REGEX "\\.cold")
    set(${hot} "${_reach}" PARENT_SCOPE)
    set(${cold} "${_cold}" PARENT_SCOPE)
endfunction()

read_path_callers("${CONTROL}" _hot _cold)
foreach(_dispatch IN ITEMS qb_contract_dispatch qb_contract_dispatch_by_a_function)
    if(NOT _cold MATCHES "[0-9]${_dispatch}i[^;]*\\.cold")
        message(FATAL_ERROR "read-path: the control's call is in no .cold part of ${_dispatch}(), in ${CONTROL}: this compiler splits nothing here, and the check says nothing")
    endif()
endforeach()
read_path_callers("${OBJECT}" _hot _cold)
if(_cold)
    list(JOIN _cold "\n  " _cold)
    message(FATAL_ERROR "read-path: what a client does after each read is split out of its dispatch, in ${OBJECT}:\n  ${_cold}\n"
                        "Test ok() and EV_READ apart, as qb::io::async::io<T>::on(event::io const &) does.")
endif()
if(NOT _hot MATCHES "RegisteredKernelEvent[^;]*6invokeEv")
    message(FATAL_ERROR "read-path: the dispatch of ${OBJECT} does not reach qb_contract_after_a_read(): the check reads nothing")
endif()
message(STATUS "read-path: what a client does after a read stays in its dispatch, in ${OBJECT}")
