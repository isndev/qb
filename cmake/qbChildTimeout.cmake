#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
#
# The bound a script gives a child it starts (Huly QB-1284): `execute_process(TIMEOUT)`, where the timeout ends the
# child WITH what the child started -- off Windows, up to CMake 3.28 and from 4.2 on. From 3.29 to 4.1 the timeout ends
# the wait and nothing else: no call of those releases stops the child (read in their source; seen with 3.31.6, where
# the child of a contract said to be stopped went on). On Windows it ends the child, not all that is below: with two
# cmakes between the timeout and Ninja, as when the child is a script that builds, what Ninja started goes on (measured
# with 4.3.1). A script that said DID NOT END there left the build or the compiler it had started running, where its
# entry's CTest TIMEOUT no longer reaches them. With such a CMake, and on Windows, a script gives no bound of its own
# and says so, once: the bound is its entry's CTest TIMEOUT, as before, and a run by hand has none. CTest ends a whole
# process tree in every release off Windows; there it ends the entry, and leaves what execute_process would (measured
# the same way).
#
#   include("<this file>")
#   qb_child_timeout(<variable> <seconds> <who>)
#   execute_process(COMMAND ... ${<variable>} RESULT_VARIABLE _rc)   # _rc MATCHES "timeout": DID NOT END
#
# <variable> holds `TIMEOUT;<seconds>`, or nothing. -DQB_CHILD_TIMEOUT_AS_OF=<version>, or Windows, is judged before the
# CMake and the host that run, and one that does not end what a child started is enough for no bound: the control of
# that answer where the other is given (qb-io-test-unit-build-contract-verdict). The environment variable of that name
# does it for a whole run, every script of it and what they start: `QB_CHILD_TIMEOUT_AS_OF=3.31.6 ctest ...` is the
# suite as such a CMake runs it.
function(qb_child_timeout _variable _seconds _who)
    set(_judged ${QB_CHILD_TIMEOUT_AS_OF} $ENV{QB_CHILD_TIMEOUT_AS_OF} "${CMAKE_VERSION}")
    if(CMAKE_HOST_WIN32)
        list(APPEND _judged Windows)
    endif()
    foreach(_as_of IN LISTS _judged)
        if(_as_of STREQUAL "Windows" OR (NOT _as_of VERSION_LESS 3.29 AND _as_of VERSION_LESS 4.2))
            set(${_variable} "" PARENT_SCOPE)
            get_property(_said GLOBAL PROPERTY QB_CHILD_TIMEOUT_SAID)
            if(NOT _said)
                set_property(GLOBAL PROPERTY QB_CHILD_TIMEOUT_SAID TRUE)
                string(REPLACE "Windows" "on Windows" _as_of "${_as_of}")
                message(STATUS "${_who}: no bound of its own -- CMake ${_as_of} does not end what a child stopped at a "
                               "timeout started; its entry's CTest TIMEOUT is the bound")
            endif()
            return()
        endif()
    endforeach()
    set(${_variable} TIMEOUT "${_seconds}" PARENT_SCOPE)
endfunction()
