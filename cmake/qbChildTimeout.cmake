#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
#
# The bound a script gives a child it starts (Huly QB-1284): `execute_process(TIMEOUT)`, where the timeout ends the
# child WITH what the child started -- up to CMake 3.28, and from 4.2 on. From 3.29 to 4.1 the timeout ends the wait and
# nothing else: no call of those releases stops the child (read in their source; seen with 3.31.6, where the child of a
# contract said to be stopped went on). A script that said DID NOT END there left the build or the compiler it had
# started running, where its entry's CTest TIMEOUT no longer reaches them. With such a CMake a script gives no bound of
# its own and says so, once: the bound is its entry's CTest TIMEOUT, as before -- CTest ends a whole process tree in
# every release -- and a run by hand has none.
#
#   include("<this file>")
#   qb_child_timeout(<variable> <seconds> <who>)
#   execute_process(COMMAND ... ${<variable>} RESULT_VARIABLE _rc)   # _rc MATCHES "timeout": DID NOT END
#
# <variable> holds `TIMEOUT;<seconds>`, or nothing. -DQB_CHILD_TIMEOUT_AS_OF=<version> is judged beside the CMake that
# runs, and one that does not end what a child started is enough for no bound: the control of that answer under a CMake
# that gives the other (qb-io-test-unit-build-contract-verdict). The environment variable of that name does it for a
# whole run, every script of it and what they start: `QB_CHILD_TIMEOUT_AS_OF=3.31.6 ctest ...` is the suite as such a
# CMake runs it.
function(qb_child_timeout _variable _seconds _who)
    foreach(_version IN ITEMS "${CMAKE_VERSION}" ${QB_CHILD_TIMEOUT_AS_OF} $ENV{QB_CHILD_TIMEOUT_AS_OF})
        if(NOT _version VERSION_LESS 3.29 AND _version VERSION_LESS 4.2)
            set(${_variable} "" PARENT_SCOPE)
            get_property(_said GLOBAL PROPERTY QB_CHILD_TIMEOUT_SAID)
            if(NOT _said)
                set_property(GLOBAL PROPERTY QB_CHILD_TIMEOUT_SAID TRUE)
                message(STATUS "${_who}: no bound of its own -- CMake ${_version} does not end what a child stopped at "
                               "a timeout started; its entry's CTest TIMEOUT is the bound")
            endif()
            return()
        endif()
    endforeach()
    set(${_variable} TIMEOUT "${_seconds}" PARENT_SCOPE)
endfunction()
