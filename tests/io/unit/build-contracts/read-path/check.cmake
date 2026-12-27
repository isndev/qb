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
#   OBJECT   client.cpp's object: qb_contract_after_a_read(), which its handlers call after a read, is called from a
#            function, and from none of the `.cold` parts the compiler splits.
#   CONTROL  control.cpp's object, a dispatch with that hint: the same reading must find the call in a `.cold` part, or the
#            compiler splits nothing here and this check says nothing.
#
# Both compiled at -O2 with -ffunction-sections, so that a relocation section names its function.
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

# The functions of `object` that call qb_contract_after_a_read(): the `.cold` parts in `cold`, the others in `hot`.
function(read_path_callers object hot cold)
    execute_process(COMMAND "${READELF}" -r -W "${object}" OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "read-path: ${READELF} failed on ${object} (${_rc}): ${_err}")
    endif()
    set(_hot "")
    set(_cold "")
    string(REGEX MATCHALL "\\.rela?\\.text[^\n']*|qb_contract_after_a_read" _lines "${_out}")
    foreach(_line IN LISTS _lines)
        if(NOT _line STREQUAL "qb_contract_after_a_read")
            set(_section "${_line}")
        elseif(_section MATCHES "\\.cold")
            list(APPEND _cold "${_section}")
        else()
            list(APPEND _hot "${_section}")
        endif()
    endforeach()
    set(${hot} "${_hot}" PARENT_SCOPE)
    set(${cold} "${_cold}" PARENT_SCOPE)
endfunction()

read_path_callers("${CONTROL}" _hot _cold)
if(NOT _cold)
    message(FATAL_ERROR "read-path: the control's call is in no .cold part of ${CONTROL}: this compiler splits nothing here, and the check says nothing")
endif()
read_path_callers("${OBJECT}" _hot _cold)
if(_cold)
    list(JOIN _cold "\n  " _cold)
    message(FATAL_ERROR "read-path: what a client does after each read is split out of its dispatch, in ${OBJECT}:\n  ${_cold}\n"
                        "Test ok() and EV_READ apart, as qb::io::async::io<T>::on(event::io const &) does.")
endif()
if(NOT _hot)
    message(FATAL_ERROR "read-path: nothing of ${OBJECT} calls qb_contract_after_a_read(): the check reads nothing")
endif()
message(STATUS "read-path: what a client does after a read stays in its dispatch, in ${OBJECT}")
