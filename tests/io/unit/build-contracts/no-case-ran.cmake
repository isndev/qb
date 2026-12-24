# no-case-ran.cmake -- the verdict of qb's test main() (cmake/qbTestMain.cmake, Huly QB-1284), run with `cmake -P`:
#   cmake -DFIXTURE=<fixture> -DOWN_MAIN=<own-main> -DNONE_REGISTERED=<none-registered> -DALL_DISABLED=<all-disabled>
#         -DOWN_MAIN_GTEST=<own-main-gtest>
#         -DCODE=<QB_TEST_NO_CASE_RAN_EXIT_CODE> -DENTRY_CODES=<the SKIP_RETURN_CODE of each entry named in the list>
#         -DLIVE=<the live-registration binary> -DLIVE_SKIP_CODE=<its entry's SKIP_RETURN_CODE>
#         -DLIVE_SKIP_REGEX=<its entry's SKIP_REGULAR_EXPRESSION, NOTFOUND when none>
#         -DLIVE_FAIL_REGEX=<its entry's FAIL_REGULAR_EXPRESSION, NOTFOUND when none> -DCTEST=<ctest> -DWORK_DIR=<dir>
#         -P <this file>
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
#   a GoogleTest binary with its own main()     -> every case skipped, RUN_ALL_TESTS() returned as it is: 0, under
#                                                  GoogleTest's summary of no case passed; through no_case_ran_or():
#                                                  CODE, and its line; ten cases passed: 0;
#   the entries named                           -> SKIP_RETURN_CODE == CODE;
# and, run by CTest with the properties qb_add_test() gave the `REQUIRES live` entry -- its SKIP_RETURN_CODE, its
# FAIL_REGULAR_EXPRESSION on GoogleTest's summary of no case passed, its SKIP_REGULAR_EXPRESSION if it has one --, the
# live binary planted to print the modules' daemon phrase in a case that skips (the suite's own run of that entry plants
# nothing: two cases pass, none skipped)
#   its other case passed                       -> Passed;       its other case failed -> Failed;
#   its other case skipped too (no case ran)    -> Skipped, by the exit code, which CTest reads before the expression;
# and the GoogleTest binary with its own main()
#   every case skipped, RUN_ALL_TESTS() as is   -> Failed, the expression named on its line, in plain words and in
#                                                  colour (GTEST_COLOR=yes puts its reset between the bracket and 0),
#                                                  the colour row's own output holding GoogleTest's escape -- where
#                                                  the binary writes none into a pipe (GoogleTest's Windows build
#                                                  colours the console instead), the row is not run and one line says
#                                                  so;
#   the same through no_case_ran_or()           -> Skipped, by the exit code;   ten cases passed -> Passed.
# One printed line decides a verdict: GoogleTest's summary of no case passed, on any line. A skip expression on the
# entry reads a failure as Skipped (Huly QB-1284).
# Each condition is a plant of its own: a device that returned CODE for every exit, or 0 for every exit, that took a
# part asked for, a list or a help for a binary with no case to run, a link that lost the binary's own main(), or an
# expression that a colour code defeats, fails a line here. Every GTEST_ variable and Bazel's TESTBRIDGE_TEST_ONLY of
# whoever runs this file is cleared first, for its own runs and for the CTest it runs: a row sets what it needs.
include("${CMAKE_CURRENT_LIST_DIR}/../../../shared/bounded.cmake")
qb_bounded_contract(50)

cmake_minimum_required(VERSION 3.24)

foreach(_v FIXTURE OWN_MAIN NONE_REGISTERED ALL_DISABLED OWN_MAIN_GTEST CODE ENTRY_CODES LIVE LIVE_SKIP_CODE CTEST WORK_DIR)
    if(NOT DEFINED ${_v} OR "${${_v}}" STREQUAL "")
        message(FATAL_ERROR "no-case-ran: ${_v} is required")
    endif()
endforeach()
# Matched without regard to case: Windows' getenv() finds GTEST_FILTER under any spelling.
execute_process(COMMAND "${CMAKE_COMMAND}" -E environment OUTPUT_VARIABLE _env)
set(_names "[Gg][Tt][Ee][Ss][Tt]_[A-Za-z0-9_]*|")
string(APPEND _names "[Tt][Ee][Ss][Tt][Bb][Rr][Ii][Dd][Gg][Ee]_[Tt][Ee][Ss][Tt]_[Oo][Nn][Ll][Yy]")
string(REGEX MATCHALL "(^|\n)(${_names})=" _inherited "${_env}")
foreach(_g IN LISTS _inherited)
    string(REGEX REPLACE "^\n?(.*)=$" "\\1" _g "${_g}")
    unset(ENV{${_g}})
endforeach()
set(_failed "")
function(_run name expect)
    cmake_parse_arguments(R "" "MATCH;NOT" "ENV;ARGS" ${ARGN})
    # The binary run itself, its environment set here: a signal reads as one ("Subprocess aborted"), not as a wrapper's 1.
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
set(FIXTURE_OR_OWN "${OWN_MAIN_GTEST}")
_run("own main(), every case skipped, RUN_ALL_TESTS() as it is" 0 MATCH "\\[  PASSED  \\] 0 tests\\.")
_run("own main(), every case skipped, through no_case_ran_or()" ${CODE} ENV QB_OWN_MAIN_GTEST_DEVICE=1
     MATCH "every case of this binary skipped itself \\(10\\)")
_run("own main(), ten cases passed" 0 ENV QB_OWN_MAIN_GTEST=pass MATCH "\\[  PASSED  \\] 10 tests\\.")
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
# Under CTest: entries of a CTest directory written here, each with the properties the function gave the live entry,
# run by ctest, each verdict read from its line.
file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")
set(_live_props "") # each property the entry holds, none it does not
if(NOT "${LIVE_SKIP_CODE}" STREQUAL "NOTFOUND")
    string(APPEND _live_props " SKIP_RETURN_CODE [==[${LIVE_SKIP_CODE}]==]")
endif()
if(NOT "${LIVE_FAIL_REGEX}" STREQUAL "" AND NOT "${LIVE_FAIL_REGEX}" STREQUAL "NOTFOUND")
    string(APPEND _live_props " FAIL_REGULAR_EXPRESSION [==[${LIVE_FAIL_REGEX}]==]")
endif()
if(NOT "${LIVE_SKIP_REGEX}" STREQUAL "" AND NOT "${LIVE_SKIP_REGEX}" STREQUAL "NOTFOUND")
    string(APPEND _live_props " SKIP_REGULAR_EXPRESSION [==[${LIVE_SKIP_REGEX}]==]")
endif()
set(_live_file "")
foreach(_shape IN ITEMS phrase fail skip)
    set(_plant "${_shape}")
    string(APPEND _live_file "add_test(live-${_shape} [==[${LIVE}]==])\n"
           "set_tests_properties(live-${_shape} PROPERTIES ${_live_props} ENVIRONMENT [==[QB_LIVE_REGISTRATION_PLANT=${_plant}]==])\n")
endforeach()
# The colour row runs where GoogleTest writes its escape into a pipe: the binary is asked once, as the row will run it.
# Off Windows it always runs -- GoogleTest writes ANSI escapes there, and an output without one fails the row below.
string(ASCII 27 _esc)
set(ENV{QB_OWN_MAIN_GTEST} skip)
set(ENV{GTEST_COLOR} yes)
execute_process(COMMAND "${OWN_MAIN_GTEST}" OUTPUT_VARIABLE _probe ERROR_VARIABLE _probe_err)
unset(ENV{QB_OWN_MAIN_GTEST})
unset(ENV{GTEST_COLOR})
set(_owns "skip|skip|0|no" "colour|skip|0|yes" "device|skip|1|no" "pass|pass|0|no")
set(_colour_row TRUE)
if(CMAKE_HOST_WIN32 AND NOT _probe MATCHES "${_esc}\\[0;32m")
    list(REMOVE_ITEM _owns "colour|skip|0|yes")
    set(_colour_row FALSE)
    message(STATUS "no-case-ran: under CTest, own main(), every case skipped, in colour: not run -- this GoogleTest "
                   "colours the console, not its output: no escape reaches a pipe")
endif()
foreach(_own IN LISTS _owns)
    string(REPLACE "|" ";" _o "${_own}")
    list(GET _o 0 _shape)
    list(GET _o 1 _plant)
    list(GET _o 2 _device)
    list(GET _o 3 _colour)
    string(APPEND _live_file "add_test(own-${_shape} [==[${OWN_MAIN_GTEST}]==])\n"
           "set_tests_properties(own-${_shape} PROPERTIES ${_live_props} ENVIRONMENT "
           "[==[QB_OWN_MAIN_GTEST=${_plant};QB_OWN_MAIN_GTEST_DEVICE=${_device};GTEST_COLOR=${_colour}]==])\n")
endforeach()
file(WRITE "${WORK_DIR}/CTestTestfile.cmake" "${_live_file}")
execute_process(COMMAND "${CTEST}" --output-on-failure WORKING_DIRECTORY "${WORK_DIR}" OUTPUT_VARIABLE _live_out
                ERROR_VARIABLE _live_err)
# The colour row's own output, which ctest prints after its line: GoogleTest's escape in it, or the row tested nothing.
if(_colour_row)
    string(REGEX MATCH "own-colour [ .]+[^\n]*\n" _line "${_live_out}")
    string(FIND "${_live_out}" "${_line}" _at)
    string(LENGTH "${_line}" _len)
    math(EXPR _at "${_at} + ${_len}")
    string(SUBSTRING "${_live_out}" ${_at} -1 _colour_out)
    string(FIND "${_colour_out}" "Start " _next)
    string(SUBSTRING "${_colour_out}" 0 ${_next} _colour_out)
    if(_line STREQUAL "" OR NOT _colour_out MATCHES "${_esc}\\[0;32m")
        message(STATUS "no-case-ran: under CTest, own main(), every case skipped, in colour: FAILED -- own-colour's "
                       "output holds no colour escape: GTEST_COLOR=yes did not reach the binary, and the row tested "
                       "nothing\n${_live_out}${_live_err}")
        list(APPEND _failed "under CTest: own-colour, its output in no colour")
    endif()
endif()
foreach(_pair IN ITEMS "live-phrase|Passed|live entry, the phrase printed, its other case passed"
                       "live-fail|\\*\\*\\*Failed|live entry, the phrase printed, its other case failed"
                       "live-skip|\\*\\*\\*Skipped|live entry, every case skipped, no case ran"
                       "own-skip|\\*\\*\\*Failed +Error regular expression found in output|own main(), every case skipped, RUN_ALL_TESTS() as it is"
                       "own-colour|\\*\\*\\*Failed +Error regular expression found in output|own main(), every case skipped, in colour"
                       "own-device|\\*\\*\\*Skipped|own main(), every case skipped, through no_case_ran_or()"
                       "own-pass|Passed|own main(), ten cases passed")
    string(REPLACE "|" ";" _p "${_pair}")
    list(GET _p 0 _entry)
    list(GET _p 1 _verdict)
    list(GET _p 2 _what)
    if(_entry STREQUAL "own-colour" AND NOT _colour_row)
        continue()
    endif()
    if(_live_out MATCHES "${_entry} [ .]+${_verdict}")
        message(STATUS "no-case-ran: under CTest, ${_what}: ${CMAKE_MATCH_0}")
    else()
        message(STATUS "no-case-ran: under CTest, ${_what}: FAILED -- not ${_verdict} (SKIP_RETURN_CODE \"${LIVE_SKIP_CODE}\" "
                       "FAIL_REGULAR_EXPRESSION \"${LIVE_FAIL_REGEX}\" SKIP_REGULAR_EXPRESSION \"${LIVE_SKIP_REGEX}\")\n${_live_out}${_live_err}")
        list(APPEND _failed "under CTest: ${_what}")
    endif()
endforeach()
list(REMOVE_ITEM _failed "")
if(_failed)
    message(FATAL_ERROR "no-case-ran: FAILED: ${_failed}")
endif()
message(STATUS "no-case-ran: every condition told apart")
