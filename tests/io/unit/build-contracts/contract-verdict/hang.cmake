# What does not end, for the controls of a bound (check.cmake beside this file): it starts a child that writes ALIVE
# after three seconds, and waits for it, then for a minute more. With CONTRACT, it is a contract with a bound of its own
# (tests/shared/bounded.cmake); with ENDS, pass or fail, one that ends so, SAYS printed.
#   cmake -DALIVE=<file> [-DCONTRACT=<seconds>] [-DSAYS=<text>] [-DENDS=<pass|fail>] -P hang.cmake
cmake_minimum_required(VERSION 3.24)
if(CONTRACT)
    include("${CMAKE_CURRENT_LIST_DIR}/../../../../shared/bounded.cmake")
    qb_bounded_contract(${CONTRACT})
endif()
if(CHILD)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 3)
    file(TOUCH "${ALIVE}")
    return()
endif()
message("said: ${SAYS}")
if(ENDS STREQUAL "fail")
    message(FATAL_ERROR "planted: this contract fails")
elseif(ENDS STREQUAL "pass")
    return()
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" "-DALIVE=${ALIVE}" -DCHILD=ON -P "${CMAKE_CURRENT_LIST_FILE}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 60)
