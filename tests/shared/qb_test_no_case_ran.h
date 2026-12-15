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
 * ctest counts an entry Passed when its binary exits 0, and a GoogleTest binary of which no case ran exits 0: such an
 * entry read green and proved nothing. qb-test-main's main() (cmake/qbTestMain.cmake), and a test's own main() that
 * wants the same, returns no_case_ran_or(RUN_ALL_TESTS()): @ref k_no_case_ran_exit_code when no case ran and none
 * failed, which the entry's SKIP_RETURN_CODE reports Skipped, by name. No case ran when:
 *  - every case the binary was asked to run skipped itself -- a premise its host does not meet;
 *  - asked for every case -- no filter, no shard, as ctest runs an entry --, it had none to run: none registered (every
 *    case compiled out by a condition its build made false) or every one DISABLED_.
 *
 * A part asked for that holds no case -- a filter that matches none (--gtest_filter, GTEST_FILTER), an empty shard
 * (GTEST_TOTAL_SHARDS, GTEST_SHARD_INDEX) --, --gtest_list_tests and --help return what RUN_ALL_TESTS() returned, 0:
 * a caller that selects cases or asks for a list reads GoogleTest's own answer. A binary of which one case ran --
 * passed or failed -- returns it too. The verdict rides on the exit code: a process that fails AFTER its cases -- a
 * static destructor that ends it, a sanitizer that reports at exit and sets its own code, a crash -- does not exit with
 * that code and stays Failed. A line on stdout says which it was to a reader. One printed line decides too: the
 * summary GoogleTest prints of a run of which no case passed, each entry's FAIL_REGULAR_EXPRESSION (qbTestMain.cmake),
 * matched on any line the binary prints -- under the code an entry reads Skipped (the skip code ranks before it, as a
 * matched skip expression does: measured under CTest 4.5.1 and 3.22.1; qb's entries carry none), under exit 0 (a
 * main() that returns RUN_ALL_TESTS() as it is, a filter that matches no case) Failed.
 *
 * A threadsafe death test's child is the binary run again for its case, through the same main(): a child that skips
 * before its statement exits with this code, which EXPECT_DEATH takes for a death. A death test whose child may skip
 * gives the message its statement prints, never an empty one: a skip does not print it.
 *
 * GoogleTest's side of the verdict -- RUN_ALL_TESTS() returns at a help and at a list before the program's start,
 * the filter flag's default, the sharding protocol -- was read in 1.15.2 (the tag qb fetches) and 1.16.0. The system
 * packages qb's CI rows build with (Ubuntu 24.04's 1.14 series, Homebrew's 1.17 series) were not read:
 * tests/io/unit/build-contracts/no-case-ran.cmake holds every shape on each of them.
 *
 * The code comes from cmake/qbTestMain.cmake (QB_TEST_NO_CASE_RAN_EXIT_CODE, the one place it is written), with the
 * entries' SKIP_RETURN_CODE; this header has no default.
 */

#ifndef QB_TESTS_SHARED_QB_TEST_NO_CASE_RAN_H
#define QB_TESTS_SHARED_QB_TEST_NO_CASE_RAN_H

#include <cstdio>
#include <cstdlib>

#include <gtest/gtest.h>

#ifndef QB_TEST_NO_CASE_RAN_EXIT_CODE
#error "QB_TEST_NO_CASE_RAN_EXIT_CODE comes from cmake/qbTestMain.cmake, with the entries' SKIP_RETURN_CODE: one value, one place"
#endif

namespace qb::test {

/// The exit code of a binary of which no case ran: the entries' SKIP_RETURN_CODE (cmake/qbTestMain.cmake).
inline constexpr int k_no_case_ran_exit_code = QB_TEST_NO_CASE_RAN_EXIT_CODE;

/// Whether the run was asked for a part of the binary, which may hold no case: a filter -- GoogleTest folds
/// --gtest_filter, GTEST_FILTER and Bazel's TESTBRIDGE_TEST_ONLY into its flag, "*" when none was given -- or a shard,
/// GTEST_TOTAL_SHARDS above 1 (GoogleTest's sharding protocol: RUN_ALL_TESTS() ended the process on a malformed one).
[[nodiscard]] inline bool
a_part_was_asked() {
    if (GTEST_FLAG_GET(filter) != "*")
        return true;
    char const *const shards = std::getenv("GTEST_TOTAL_SHARDS");
    return shards != nullptr && std::strtol(shards, nullptr, 10) > 1;
}

/// @p result -- what RUN_ALL_TESTS() returned --, or @ref k_no_case_ran_exit_code when no case ran and none failed:
/// every case the binary was asked to run skipped itself, or, asked for every case, it had none to run.
[[nodiscard]] inline int
no_case_ran_or(int const result) {
    auto const &unit = *::testing::UnitTest::GetInstance();
    // A failure, or a run that never started its cases: --help and --gtest_list_tests return before the program's
    // start, whose time stays 0.
    if (result != 0 || unit.start_timestamp() == 0)
        return result;
    if (unit.test_to_run_count() == 0) {
        if (a_part_was_asked())
            return result;
        std::printf("this binary had no case to run (%d registered, %d disabled): exit code %d, reported Skipped\n", unit.total_test_count(),
                    unit.disabled_test_count(), k_no_case_ran_exit_code);
        std::fflush(stdout);
        return k_no_case_ran_exit_code;
    }
    if (unit.skipped_test_count() != unit.test_to_run_count())
        return result;
    std::printf("every case of this binary skipped itself (%d): exit code %d, reported Skipped\n", unit.skipped_test_count(),
                k_no_case_ran_exit_code);
    std::fflush(stdout);
    return k_no_case_ran_exit_code;
}

} // namespace qb::test

#endif // QB_TESTS_SHARED_QB_TEST_NO_CASE_RAN_H
