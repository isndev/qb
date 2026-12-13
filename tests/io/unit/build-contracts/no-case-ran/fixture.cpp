/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/no-case-ran/fixture.cpp
 * @brief A binary built as every qb test binary is (qb-test-main's main(), cmake/qbTestMain.cmake), run by
 *        no-case-ran.cmake under each condition its exit code must tell apart (Huly QB-1284). Its cases skip; the
 *        environment plants the rest: QB_NO_CASE_RAN_RUN=1 lets one case run, QB_NO_CASE_RAN_FAIL=1 makes one fail,
 *        QB_NO_CASE_RAN_PLANT=exit23 ends the process with 23 after its cases (as LeakSanitizer does), =abort aborts it
 *        there. Never a ctest entry of its own.
 */

#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

namespace no_case_ran_fixture {

std::string
env(char const *name) {
    char const *const value = std::getenv(name);
    return value ? value : "";
}

[[noreturn]] void
exit_23() {
    std::_Exit(23);
}

[[noreturn]] void
abort_now() {
    std::abort();
}

// The plant after the cases: installed before main(), run at exit.
bool const planted = [] {
    if (env("QB_NO_CASE_RAN_PLANT") == "exit23")
        std::atexit(&exit_23);
    else if (env("QB_NO_CASE_RAN_PLANT") == "abort")
        std::atexit(&abort_now);
    return true;
}();

} // namespace no_case_ran_fixture

TEST(NoCaseRan, SkipsItself) {
    GTEST_SKIP() << "the fixture's case that always skips";
}

TEST(NoCaseRan, RunsWhenAsked) {
    if (no_case_ran_fixture::env("QB_NO_CASE_RAN_RUN") != "1")
        GTEST_SKIP() << "not asked to run";
    EXPECT_NE(no_case_ran_fixture::env("QB_NO_CASE_RAN_FAIL"), "1") << "the fixture's planted failure";
}
