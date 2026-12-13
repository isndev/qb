/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/qb_test_no_case_ran.h
 * @brief A test binary of which no case ran exits with a code of its own, and ctest reports its entry Skipped -- never
 *        Passed; a process that does not end cleanly stays Failed (Huly QB-1284).
 *
 * ctest counts an entry Passed when its binary exits 0, and a binary whose every case skipped itself exits 0: such an
 * entry read green and proved nothing. qb-test-main's main() (cmake/qbTestMain.cmake), and a test's own main() that
 * wants the same, returns no_case_ran_or(RUN_ALL_TESTS()): @ref k_no_case_ran_exit_code when every case the binary was
 * asked to run skipped itself and none failed, which the entry's SKIP_RETURN_CODE reports Skipped, by name. The verdict
 * rides on the exit code, not on a line: a process that fails AFTER its cases -- a static destructor that ends it, a
 * sanitizer that reports at exit and sets its own code, a crash -- does not exit with that code and stays Failed. A line
 * on stdout says it to a reader. A binary of which one case ran -- passed or failed --, or that was asked to run no case
 * (a filter matching none, --gtest_list_tests), returns what RUN_ALL_TESTS() returned.
 *
 * The code comes from cmake/qbTestMain.cmake (QB_TEST_NO_CASE_RAN_EXIT_CODE, the one place it is written), with the
 * entries' SKIP_RETURN_CODE; this header has no default.
 */

#ifndef QB_TESTS_SHARED_QB_TEST_NO_CASE_RAN_H
#define QB_TESTS_SHARED_QB_TEST_NO_CASE_RAN_H

#include <cstdio>

#include <gtest/gtest.h>

#ifndef QB_TEST_NO_CASE_RAN_EXIT_CODE
#error "QB_TEST_NO_CASE_RAN_EXIT_CODE comes from cmake/qbTestMain.cmake, with the entries' SKIP_RETURN_CODE: one value, one place"
#endif

namespace qb::test {

/// The exit code of a binary of which no case ran: the entries' SKIP_RETURN_CODE (cmake/qbTestMain.cmake).
inline constexpr int k_no_case_ran_exit_code = QB_TEST_NO_CASE_RAN_EXIT_CODE;

/// @p result -- what RUN_ALL_TESTS() returned --, or @ref k_no_case_ran_exit_code when every case the binary was asked
/// to run skipped itself and none failed.
[[nodiscard]] inline int
no_case_ran_or(int const result) {
    auto const &unit = *::testing::UnitTest::GetInstance();
    if (result != 0 || unit.test_to_run_count() == 0 || unit.skipped_test_count() != unit.test_to_run_count())
        return result;
    std::printf("every case of this binary skipped itself (%d): exit code %d, reported Skipped\n", unit.skipped_test_count(),
                k_no_case_ran_exit_code);
    std::fflush(stdout);
    return k_no_case_ran_exit_code;
}

} // namespace qb::test

#endif // QB_TESTS_SHARED_QB_TEST_NO_CASE_RAN_H
