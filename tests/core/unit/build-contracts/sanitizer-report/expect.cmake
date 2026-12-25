# qb-core-test-unit-sanitizer-report-<rule> (Huly QB-1284), registered in a tree configured with QB_SANITIZE: PROGRAM,
# built from report.cpp with qb's own options, breaks the rule REPORT names, in the environment this entry is run in,
# and must be ended by the sanitizer's report. So an entry that passes says that this tree's units are instrumented for
# that rule, that the runtime reports it, and that the report ends the program and is not its ordinary exit: what a lane
# has to know before it reads anything into the other entries. The entry passes where the report came, and prints how the
# program ended: by a signal, which CTest counts as a failure whatever the properties of a test say (WILL_FAIL, a skip
# code, a skip or a pass expression: measured, CTest 3.28 and 4.5), or with an exit code, which each of them can turn
# into a pass or a skip. scripts/check-sanitizer-run.py asks for the signal.
# With no report the entry fails; for a rule the runtime holds only when it is told to (the order of initialisation, and
# leaks), it is skipped, and says so.
#
#   cmake -DPROGRAM=<executable> -DREPORT=<rule> [-DLIMIT=60] -P expect.cmake

cmake_minimum_required(VERSION 3.24)
include("${CMAKE_CURRENT_LIST_DIR}/../../../../../cmake/qbChildTimeout.cmake")
set(_said_address "AddressSanitizer: heap-use-after-free")
set(_said_undefined "runtime error: signed integer overflow")
set(_said_vptr "which does not point to an object of type")
set(_said_leak "LeakSanitizer: detected memory leaks")
set(_said_thread "ThreadSanitizer: data race")
set(_said_init-order "AddressSanitizer: initialization-order-fiasco")
set(_said_strict-init-order "AddressSanitizer: initialization-order-fiasco")
set(_when_told leak init-order strict-init-order)
if(NOT PROGRAM OR NOT DEFINED "_said_${REPORT}")
    message(FATAL_ERROR "sanitizer-report: PROGRAM and REPORT are required, and no such report: '${REPORT}'")
endif()
if(NOT LIMIT)
    set(LIMIT 60)
endif()

function(_run rule)
    set(ENV{QB_SANITIZER_REPORT} "${rule}")
    qb_child_timeout(_bound ${LIMIT} "sanitizer-report ${REPORT}")
    execute_process(COMMAND "${PROGRAM}" ${_bound} RESULT_VARIABLE _rc OUTPUT_VARIABLE _text ERROR_VARIABLE _text)
    if(_rc MATCHES "timeout")
        message(FATAL_ERROR "sanitizer-report ${REPORT}: DID NOT END -- the program ran for ${LIMIT} s")
    endif()
    set(_rc "${_rc}" PARENT_SCOPE)
    set(_text "${_text}" PARENT_SCOPE)
endfunction()

_run("none") # it breaks no rule: a report here is not the one below
if(NOT _rc STREQUAL "0" OR NOT _text MATCHES "no report ended the program")
    message(FATAL_ERROR "sanitizer-report ${REPORT}: the program that breaks no rule ends with '${_rc}':\n${_text}")
endif()
_run("${REPORT}")
string(FIND "${_text}" "${_said_${REPORT}}" _reported)
if(NOT _rc STREQUAL "0" AND NOT _reported EQUAL -1)
    set(_how "with exit code ${_rc}")
    if(NOT _rc MATCHES "^[0-9]+$")
        set(_how "by a signal (${_rc})")
    endif()
    message("sanitizer-report ${REPORT}: reported, and ended the program ${_how}")
elseif(REPORT IN_LIST _when_told AND _reported EQUAL -1 AND _rc STREQUAL "0")
    message("sanitizer-report ${REPORT}: SKIPPED -- the runtime was not told to look for it, or cannot here")
else()
    message(FATAL_ERROR "sanitizer-report ${REPORT}: wanted '${_said_${REPORT}}' and a program that fails; it ended "
                        "with '${_rc}':\n${_text}")
endif()
