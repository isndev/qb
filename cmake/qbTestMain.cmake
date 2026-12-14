# qbTestMain.cmake -- the main() of qb's test binaries: an entry of which no case ran reads Skipped, never Passed
# (Huly QB-1284).
#
# Included from qbFunctions.cmake, last, beside qbRuntimeDlls.cmake, qbSymbolPrefix.cmake, qbBuildContract.cmake and
# qbAbiLayout.cmake: appending keeps every line of qbFunctions.cmake that the docs cite where it was.
#
# ctest counts an entry Passed when its binary exits 0, and a GoogleTest binary whose every case skipped itself exits 0:
# such an entry read green and proved nothing -- a fact of the host it ran on (a module the loader keeps mapped, a
# single core, a missing daemon), so no list of binaries can hold it. Every binary qb_add_test() builds -- qb's own, and
# a module's through qb_register_module_test() -- links qb-test-main, an ARCHIVE whose main() runs the cases and returns
# qb::test::no_case_ran_or(RUN_ALL_TESTS()) (tests/shared/qb_test_no_case_ran.h): the no-case-ran code when every case
# the binary was asked to run skipped itself and none failed, RUN_ALL_TESTS()'s result otherwise. Every entry
# qb_add_test() registers sets that code as its SKIP_RETURN_CODE: the entry is reported Skipped, by name. The verdict
# rides on the exit code, never on a line: a process that fails AFTER its cases -- a static destructor that ends it, a
# sanitizer that reports at exit and sets its own code, a crash -- does not exit with that code and stays Failed.
#
# An archive, as gtest_main is: a test whose own unit defines main() keeps it -- the archive's member is never pulled
# -- and may return qb::test::no_case_ran_or() itself (the header is on its include path through qb-test-main). The same
# directory holds the tests' doors to a private member of qb (qb_test_private_member.h, qb_test_registered_event_access.h):
# a module's test reaches one as qb's own tests do, with nothing in a shipped header.
#
# The code is written here, ONCE: QB_TEST_NO_CASE_RAN_EXIT_CODE, a cache variable a module reads as well, given to the
# entries' property and, as a compile definition the header requires (no default), to qb-test-main and to whatever
# links it. 75: no sanitizer's default exit code (compiler-rt: ASan, UBSan, MSan 1, LeakSanitizer 23, ThreadSanitizer
# 66, HWASan 99), not GoogleTest's failure (1), not a shell's or a signal's (126 and above), not Windows' abort (3).
set(QB_TEST_NO_CASE_RAN_EXIT_CODE 75 CACHE INTERNAL "The exit code of a qb test binary of which no case ran (SKIP_RETURN_CODE)")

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
