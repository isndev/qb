# no-case-ran.cmake -- the verdict of qb's test main() (cmake/qbTestMain.cmake, Huly QB-1284), run with `cmake -P`:
#   cmake -DFIXTURE=<fixture> -DOWN_MAIN=<own-main> -DNONE_REGISTERED=<none-registered> -DALL_DISABLED=<all-disabled>
#         -DCODE=<QB_TEST_NO_CASE_RAN_EXIT_CODE> -DENTRY_CODES=<the SKIP_RETURN_CODE of each entry named> -P <this file>
# The fixtures' exits under each condition their code must tell apart, the own-main binary's, and the entries' property:
#   every case skipped                          -> CODE, and its line;
#   one case ran, passed                        -> 0;            one case ran, failed -> 1;
#   every case skipped, then 23 at exit         -> 23 (Failed);  every case skipped, then an abort -> neither 0 nor CODE;
#   a filter that matches no case, a list       -> 0;
#   an empty shard                              -> 0;            the shard of a case that skips -> CODE;
#   no case registered                          -> CODE, and its line; its list, its help (--help, --gtest_help), a
#                                                  filter (--gtest_filter, Bazel's TESTBRIDGE_TEST_ONLY) -> 0;
#                                                  one shard of one -> CODE, and its line;
#   every case disabled                         -> CODE, and its line; run anyway -> 1 (its case fails);
#                                                  a filter from the environment, its list -> 0;
#   a binary with its own main()                -> its own (42), the archive's never run;
#   the entries named                           -> SKIP_RETURN_CODE == CODE.
# Each condition is a plant of its own: a device that returned CODE for every exit, or 0 for every exit, that took a
# part asked for, a list or a help for a binary with no case to run, or a link that lost the binary's own main(), fails
# a line here. GoogleTest's environment that selects, lists or repeats is cleared for every run: each sets its own.
foreach(_v FIXTURE OWN_MAIN NONE_REGISTERED ALL_DISABLED CODE ENTRY_CODES)
    if(NOT DEFINED ${_v} OR "${${_v}}" STREQUAL "")
        message(FATAL_ERROR "no-case-ran: ${_v} is required")
    endif()
endforeach()
set(_failed "")
function(_run name expect)
    cmake_parse_arguments(R "" "MATCH;NOT" "ENV;ARGS" ${ARGN})
    # The binary run itself, its environment set here: a signal reads as one ("Subprocess aborted"), not as a wrapper's 1.
    foreach(_g GTEST_OUTPUT GTEST_FILTER GTEST_TOTAL_SHARDS GTEST_SHARD_INDEX GTEST_ALSO_RUN_DISABLED_TESTS
               GTEST_LIST_TESTS GTEST_REPEAT TESTBRIDGE_TEST_ONLY)
        unset(ENV{${_g}})
    endforeach()
    foreach(_kv IN LISTS R_ENV)
        string(REGEX MATCH "^([^=]+)=(.*)$" _ "${_kv}")
        set(ENV{${CMAKE_MATCH_1}} "${CMAKE_MATCH_2}")
    endforeach()
    execute_process(COMMAND "${FIXTURE_OR_OWN}" ${R_ARGS} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
    foreach(_kv IN LISTS R_ENV)
        string(REGEX MATCH "^([^=]+)=" _ "${_kv}")
        unset(ENV{${CMAKE_MATCH_1}})
    endforeach()
    set(_ok TRUE)
    if(R_NOT)
        if("${_rc}" STREQUAL "0" OR "${_rc}" STREQUAL "${R_NOT}")
            set(_ok FALSE)
        endif()
    elseif(NOT "${_rc}" STREQUAL "${expect}")
        set(_ok FALSE)
    endif()
    if(_ok AND R_MATCH AND NOT _out MATCHES "${R_MATCH}")
        set(_ok FALSE)
    endif()
    if(_ok)
        message(STATUS "no-case-ran: ${name}: exit ${_rc}")
    else()
        message(STATUS "no-case-ran: ${name}: FAILED -- exit ${_rc}, expected ${expect}${R_NOT}\n${_out}${_err}")
        set(_failed "${_failed};${name}" PARENT_SCOPE)
    endif()
endfunction()
set(FIXTURE_OR_OWN "${FIXTURE}")
_run("every case skipped" ${CODE} MATCH "every case of this binary skipped itself")
_run("one case ran and passed" 0 ENV QB_NO_CASE_RAN_RUN=1)
_run("one case ran and failed" 1 ENV QB_NO_CASE_RAN_RUN=1 QB_NO_CASE_RAN_FAIL=1)
_run("every case skipped, then 23 at exit" 23 ENV QB_NO_CASE_RAN_PLANT=exit23)
_run("every case skipped, then an abort" "" NOT ${CODE} ENV QB_NO_CASE_RAN_PLANT=abort)
_run("a filter that matches no case" 0 ARGS --gtest_filter=NoSuchCase.*)
_run("the list of the cases" 0 ARGS --gtest_list_tests MATCH "SkipsItself")
# The fixture's two cases, in their order, are the runnable cases 0 and 1: of three shards, the third holds none.
_run("an empty shard" 0 ENV GTEST_TOTAL_SHARDS=3 GTEST_SHARD_INDEX=2)
_run("the shard of a case that skips" ${CODE} ENV GTEST_TOTAL_SHARDS=3 GTEST_SHARD_INDEX=0
     MATCH "every case of this binary skipped itself \\(1\\)")
set(FIXTURE_OR_OWN "${NONE_REGISTERED}")
_run("no case registered" ${CODE} MATCH "this binary had no case to run \\(0 registered, 0 disabled\\)")
_run("no case registered, its list" 0 ARGS --gtest_list_tests)
_run("no case registered, its help" 0 ARGS --help MATCH "--gtest_list_tests")
_run("no case registered, a filter" 0 ARGS --gtest_filter=NoSuchCase.*)
_run("no case registered, Bazel's filter" 0 ENV TESTBRIDGE_TEST_ONLY=NoSuchCase.*)
_run("no case registered, its help as --gtest_help" 0 ARGS --gtest_help MATCH "--gtest_list_tests")
# How a sharding runner launches a binary it does not split: every case asked for, none to run -- CODE.
_run("no case registered, one shard of one" ${CODE} ENV GTEST_TOTAL_SHARDS=1 GTEST_SHARD_INDEX=0
     MATCH "this binary had no case to run \\(0 registered, 0 disabled\\)")
set(FIXTURE_OR_OWN "${ALL_DISABLED}")
_run("every case disabled" ${CODE} MATCH "this binary had no case to run \\(1 registered, 1 disabled\\)")
_run("every case disabled, run anyway" 1 ARGS --gtest_also_run_disabled_tests MATCH "DISABLED_FailsWhenRun")
_run("every case disabled, a filter from the environment" 0 ENV GTEST_FILTER=NoCaseToRun.*)
_run("every case disabled, its list" 0 ARGS --gtest_list_tests MATCH "DISABLED_FailsWhenRun")
set(FIXTURE_OR_OWN "${OWN_MAIN}")
_run("a binary with its own main()" 42 MATCH "the binary's own main")
foreach(_entry_code IN LISTS ENTRY_CODES)
    string(REPLACE "=" ";" _pair "${_entry_code}")
    list(GET _pair 0 _entry)
    list(GET _pair 1 _code)
    if(NOT "${_code}" STREQUAL "${CODE}")
        message(STATUS "no-case-ran: ${_entry}: FAILED -- SKIP_RETURN_CODE ${_code}, not ${CODE}")
        list(APPEND _failed "${_entry}")
    else()
        message(STATUS "no-case-ran: ${_entry}: SKIP_RETURN_CODE ${_code}")
    endif()
endforeach()
list(REMOVE_ITEM _failed "")
if(_failed)
    message(FATAL_ERROR "no-case-ran: FAILED: ${_failed}")
endif()
message(STATUS "no-case-ran: every condition told apart")
