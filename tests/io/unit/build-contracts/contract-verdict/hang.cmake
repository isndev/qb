# What does not end, for the controls of a bound (check.cmake beside this file): it starts a child, which writes ALIVE.on
# as it begins, waits a minute for ALIVE.go -- written once the run was stopped -- and writes ALIVE then: so a file ALIVE
# is a child that outlived the run, however late the bound came. With CONTRACT, it is a contract with a bound of its own
# (tests/shared/bounded.cmake); with ENDS, pass or fail, one that ends so, SAYS printed.
#   cmake -DALIVE=<file> [-DCONTRACT=<seconds>] [-DSAYS=<text>] [-DENDS=<pass|fail>] -P hang.cmake
cmake_minimum_required(VERSION 3.24)
if(CONTRACT)
    include("${CMAKE_CURRENT_LIST_DIR}/../../../../shared/bounded.cmake")
    get_cmake_property(_had VARIABLES)
    qb_bounded_contract(${CONTRACT})
    get_cmake_property(_left VARIABLES) # a contract with no bound goes on in the scope that asked for one
    list(REMOVE_ITEM _left _had ${_had})
    if(_left)
        message(FATAL_ERROR "the bound left variables in the contract: ${_left}")
    endif()
endif()
if(CHILD)
    file(TOUCH "${ALIVE}.on")
    foreach(_i RANGE 1 300)
        execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.2)
        if(EXISTS "${ALIVE}.go")
            file(TOUCH "${ALIVE}")
            return()
        endif()
    endforeach()
    return()
endif()
message("said: ${SAYS}")
if(ENDS MATCHES "^(starts-one|started)$")
    # A contract that starts a contract, and what the bound's question left in the scope of each.
    get_cmake_property(_left VARIABLES)
    list(FILTER _left INCLUDE REGEX "^_qb_")
    message("left: [${_left}]")
    if(ENDS STREQUAL "starts-one")
        set(_as_of "")
        if(QB_CHILD_TIMEOUT_AS_OF)
            set(_as_of "-DQB_CHILD_TIMEOUT_AS_OF=${QB_CHILD_TIMEOUT_AS_OF}")
        endif()
        execute_process(COMMAND "${CMAKE_COMMAND}" -DCONTRACT=${CONTRACT} ${_as_of} -DSAYS=second -DENDS=started -P
                                "${CMAKE_CURRENT_LIST_FILE}" RESULT_VARIABLE _rc)
        if(NOT _rc EQUAL 0)
            message(FATAL_ERROR "the contract this one started failed (${_rc})")
        endif()
    endif()
    return()
endif()
if(ENDS STREQUAL "fail")
    message(FATAL_ERROR "planted: this contract fails")
elseif(ENDS STREQUAL "pass")
    return()
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" "-DALIVE=${ALIVE}" -DCHILD=ON -P "${CMAKE_CURRENT_LIST_FILE}"
                OUTPUT_QUIET ERROR_QUIET) # it has no hold on the output of the run, whose reader would wait for it
execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 60)
