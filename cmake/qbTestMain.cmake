# qbTestMain.cmake -- the main() of qb's test binaries: an entry of which no case ran reads Skipped, never Passed
# (Huly QB-1284).
#
# Included from qbFunctions.cmake, last, beside qbRuntimeDlls.cmake, qbSymbolPrefix.cmake, qbBuildContract.cmake and
# qbAbiLayout.cmake: appending keeps every line of qbFunctions.cmake that the docs cite where it was.
#
# ctest counts an entry Passed when its binary exits 0, and a GoogleTest binary of which no case ran exits 0: every case
# skipped itself (a fact of its host: a module the loader keeps mapped, a single core, a missing daemon), or it had none
# to run (every case compiled out by a condition, or DISABLED_). Such an entry read green and proved nothing. Every
# binary qb_add_test() builds -- qb's own, and a module's through qb_register_module_test() -- links qb-test-main, an
# ARCHIVE whose main() returns qb::test::no_case_ran_or(RUN_ALL_TESTS()) (tests/shared/qb_test_no_case_ran.h): the
# no-case-ran code when no case ran and none failed, RUN_ALL_TESTS()'s result otherwise -- 0 for a part asked for that
# holds no case (a filter, a shard), a list or a help. Every entry qb_add_test() registers sets that code as its
# SKIP_RETURN_CODE: the entry is reported Skipped, by name. The verdict rides on the exit code: a process that fails
# AFTER its cases -- a static destructor that ends it, a sanitizer's report at exit, a crash -- stays Failed.
#
# An archive, as gtest_main is: a test whose own unit defines main() keeps it -- the archive's member is never pulled
# -- and returns qb::test::no_case_ran_or(RUN_ALL_TESTS()) itself (the header is on its include path through
# qb-test-main). One that returns RUN_ALL_TESTS() as it is exits 0 when every case skipped, under GoogleTest's own
# summary that no case passed: every entry qb_add_test() registers appends that line to its FAIL_REGULAR_EXPRESSION
# (QB_TEST_NO_CASE_PASSED_EXPRESSION, below), so such an entry reads Failed, the expression named on its line, never
# Passed. Through the device the binary exits with the code: Skipped -- CTest ranks a skip code, and a matched
# SKIP_REGULAR_EXPRESSION as well, before the fail expression (measured under CTest 4.5.1 and 3.22.1; qb_add_test()
# gives its entries no skip expression). The expression matches any line the entry prints, its own as well as
# GoogleTest's: a binary that passes and prints the line -- a test of a log reader, a child's output relayed -- reads
# Failed (no test of qb or of its modules prints it). WILL_FAIL turns a match into Passed (measured the same); no entry
# of qb sets it. The same
# directory holds the tests' doors to a private member of qb (qb_test_private_member.h, qb_test_registered_event_access.h):
# a module's test reaches one as qb's own tests do, with nothing in a shipped header.
#
# The code is written here, ONCE: QB_TEST_NO_CASE_RAN_EXIT_CODE, a cache variable a module reads as well, given to the
# entries' property and, as a compile definition the header requires (no default), to qb-test-main and to whatever
# links it. 75: no sanitizer's default exit code (compiler-rt: ASan, UBSan, MSan 1, LeakSanitizer 23, ThreadSanitizer
# 66, HWASan 99), not GoogleTest's failure (1), not a shell's or a signal's (126 and above), not Windows' abort (3).
set(QB_TEST_NO_CASE_RAN_EXIT_CODE 75 CACHE INTERNAL "The exit code of a qb test binary of which no case ran (SKIP_RETURN_CODE)")

# GoogleTest's summary line when no case of a run passed -- `[  PASSED  ] 0 tests.` --, the entries'
# FAIL_REGULAR_EXPRESSION: the colour codes GTEST_COLOR=yes puts after the bracket are no digits (`[^0-9]*`; the
# no-case-ran contract runs that binary in colour too), and a run that passed ten does not match. A filter that matches
# no case prints it too, exit 0: an entry registered with one would read Failed -- qb_add_test() registers none.
# Measured under CTest 4.5.1 and 3.22.1 (the CTest of a CMake below qb's floor: the two bracket it): the skip code and a
# matched SKIP_REGULAR_EXPRESSION both rank before the expression, and qb_add_test() gives its entries no skip
# expression -- exit 75 under the line reads Skipped, exit 0 under it Failed, which is the point.
set(QB_TEST_NO_CASE_PASSED_EXPRESSION "\\[  PASSED  \\] [^0-9]*0 tests\\."
    CACHE INTERNAL "GoogleTest's summary of a run of which no case passed (FAIL_REGULAR_EXPRESSION)")

# _qb_test_verdict(<entry>): the verdict properties of an entry that runs a binary qb_add_test() built, set here only --
# the no-case-ran code as its SKIP_RETURN_CODE, and the summary of no case passed APPENDED to its
# FAIL_REGULAR_EXPRESSION. qb_add_test() calls it for its entry, and the per-backend loop of qb-io's system suite for
# each entry it adds on the same binary (tests/io/system/CMakeLists.txt); the no-case-ran contract runs the entry it
# served for `REQUIRES live` under CTest with what it set.
function(_qb_test_verdict entry)
    set_tests_properties(${entry} PROPERTIES SKIP_RETURN_CODE "${QB_TEST_NO_CASE_RAN_EXIT_CODE}")
    set_property(TEST ${entry} APPEND PROPERTY FAIL_REGULAR_EXPRESSION "${QB_TEST_NO_CASE_PASSED_EXPRESSION}")
endfunction()

# _qb_link_test_main(<target>): GoogleTest and qb-test-main for a test target -- in place of gtest_main.
function(_qb_link_test_main target)
    if(TARGET GTest::gtest)
        set(_tm_gtest GTest::gtest)
    elseif(TARGET gtest)
        set(_tm_gtest gtest)
    else()
        qb_error_message("qb_add_test: no GTest target (enable QB_BUILD_TESTS and FetchContent/system GTest)")
    endif()
    if(NOT TARGET qb-test-main)
        set(_tm_dir "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tests/shared")
        cmake_path(NORMAL_PATH _tm_dir)
        add_library(qb-test-main STATIC "${_tm_dir}/qb_test_no_case_ran_main.cpp")
        _qb_apply_target_properties(qb-test-main)
        target_include_directories(qb-test-main PUBLIC "${_tm_dir}")
        target_compile_definitions(qb-test-main PUBLIC QB_TEST_NO_CASE_RAN_EXIT_CODE=${QB_TEST_NO_CASE_RAN_EXIT_CODE})
        target_link_libraries(qb-test-main PUBLIC ${_tm_gtest})
        qb_apply_test_werror(qb-test-main)
    endif()
    target_link_libraries(${target} PRIVATE qb-test-main)
endfunction()
