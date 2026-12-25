#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
#
# A contract run by `cmake -P` ends within a bound, and what it started ends with it (Huly QB-1284): a compiler or a
# nested build that hangs is a verdict of the contract's own, DID NOT END, under a run by hand as under CTest.
#
#   include("<this file>")
#   qb_bounded_contract(<seconds>)   # the script's first command: under the entry's CTest TIMEOUT
#
# The script runs once more, itself, in a child cmake given the same command line, under execute_process(TIMEOUT), where
# that ends the child and its descendants (cmake/qbChildTimeout.cmake: not from CMake 3.29 to 4.1, nor on Windows, where
# the script runs as it is, once, and says that it has no bound of its own); the caller then returns with the child's
# verdict. What it prints is not captured: a SKIP_REGULAR_EXPRESSION reads it as before. -DLIMIT=<seconds> takes the
# place of the bound. A contract started by one that is bounded has that one's, and one started by a contract that has
# none of its own has none either: neither asks again, nor says it again. The question leaves nothing in the contract's
# scope, which a contract may judge. A descendant whose parent has ended is out of reach.
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/qbChildTimeout.cmake")
macro(qb_bounded_contract _seconds)
    if(NOT DEFINED ENV{QB_CONTRACT_UNDER_A_BOUND})
        _qb_run_bounded("${_seconds}" _qb_contract_ran)
        if(_qb_contract_ran)
            return()
        endif()
        unset(_qb_contract_ran) # no bound: the script goes on in this very scope, which some contracts take stock of
    endif()
endmacro()

function(_qb_run_bounded _seconds _ran)
    if(LIMIT)
        set(_seconds "${LIMIT}")
    endif()
    cmake_path(GET CMAKE_SCRIPT_MODE_FILE PARENT_PATH _name)
    cmake_path(GET CMAKE_SCRIPT_MODE_FILE FILENAME _file)
    cmake_path(GET _name FILENAME _name)
    qb_child_timeout(_bound "${_seconds}" "${_name}/${_file}")
    set(${_ran} "${_bound}" PARENT_SCOPE)
    if(NOT _bound)
        set(ENV{QB_CONTRACT_UNDER_A_BOUND} 0) # none of its own, said above: what this one starts does not ask again
        return()
    endif()
    set(ENV{QB_CONTRACT_UNDER_A_BOUND} 1)
    set(_words "[==[${CMAKE_COMMAND}]==]") # code, not a list: an argument may hold `;` and square brackets
    math(EXPR _last "${CMAKE_ARGC} - 1")
    foreach(_i RANGE 1 ${_last})
        string(APPEND _words " [==[${CMAKE_ARGV${_i}}]==]")
    endforeach()
    cmake_language(EVAL CODE "execute_process(COMMAND ${_words} TIMEOUT ${_seconds} RESULT_VARIABLE _rc)")
    if(_rc MATCHES "timeout")
        message(FATAL_ERROR "${_name}/${_file}: DID NOT END -- ${_seconds} s are over; stopped, its children with it")
    elseif(NOT _rc EQUAL 0)
        message(FATAL_ERROR "${_name}/${_file}: failed (${_rc}), for what is said above")
    endif()
endfunction()
