#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
#
# The constants of uri.cpp hold no pointer (Huly QB-1284). A constant that holds one is written before main by the loader
# of a shared library or of a position-independent program, and its pages are the process's own from then on; a table of
# the default ports made of views would hold one for each scheme and each port. Read in the unit's object:
#
#   readelf (ELF)   no relocation section for `.data.rel.ro` or `.data.rel.ro.local`, where a compiler puts a constant that
#                   holds a pointer -- the unit's own, or, with a section for each name, one of qb::io. The ones of an
#                   inline variable or of a virtual table (a name of its own after the section's) are not uri.cpp's.
#   dumpbin (COFF)  no pointer (ADDR64) to a string literal.
#
# CONTROL is the object of control.cpp, a unit with such a table: the same reading must find it there, or it reads nothing.
#
#   cmake -DOBJECT=<uri.cpp's object> -DCONTROL=<control.cpp's object> -DTOOL=<readelf|dumpbin path>
#         -DTOOL_KIND=<readelf|dumpbin> -P check.cmake
#
# Registered in tests/io/unit/CMakeLists.txt.

cmake_minimum_required(VERSION 3.24)
foreach(_var OBJECT CONTROL TOOL TOOL_KIND)
    if("${${_var}}" STREQUAL "")
        message(FATAL_ERROR "uri-tables: ${_var} is required")
    endif()
endforeach()

# What `object` holds of the kind this check refuses, in `out`.
function(uri_tables_pointers object out)
    if(TOOL_KIND STREQUAL "readelf")
        set(_args -S -W "${object}")
        set(_pattern "\\.rela?\\.data\\.rel\\.ro(\\.local)?(\\._ZN2qb2io[^ \n]*)? ")
    elseif(TOOL_KIND STREQUAL "dumpbin")
        set(_args /NOLOGO /RELOCATIONS "${object}")
        set(_pattern "ADDR64 [^\n]*\\?\\?_C@[^ \n]*")
    else()
        message(FATAL_ERROR "uri-tables: TOOL_KIND must be readelf or dumpbin, not ${TOOL_KIND}")
    endif()
    execute_process(COMMAND "${TOOL}" ${_args} OUTPUT_VARIABLE _out ERROR_VARIABLE _err RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
        message(FATAL_ERROR "uri-tables: ${TOOL} failed on ${object} (${_rc}): ${_err}")
    endif()
    string(REGEX MATCHALL "${_pattern}" _found "${_out}")
    set(${out} "${_found}" PARENT_SCOPE)
endfunction()

uri_tables_pointers("${CONTROL}" _control)
if(NOT _control)
    message(FATAL_ERROR "uri-tables: no pointer found in ${CONTROL}, which holds a table of them: the check reads nothing")
endif()
uri_tables_pointers("${OBJECT}" _tables)
if(_tables)
    list(LENGTH _tables _count)
    list(SUBLIST _tables 0 4 _tables)
    list(JOIN _tables "\n  " _tables)
    message(FATAL_ERROR "uri-tables: a constant of uri.cpp holds pointers, ${_count} found in ${OBJECT}:\n  ${_tables}\n"
                        "Hold offsets into an array of characters, as default_port_text is read.")
endif()
message(STATUS "uri-tables: no pointer in the constants of ${OBJECT}")
