/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/live-registration/fixture.cpp
 * @brief A binary registered as a `REQUIRES live` entry is (qb_add_test(), cmake/qbFunctions.cmake), whose verdict
 *        under CTest no-case-ran.cmake reads for each shape (Huly QB-1284). Unplanted, its two cases run and pass,
 *        nothing printed: the suite's own entry gains no skipped case on any row. Planted
 *        (QB_LIVE_REGISTRATION_PLANT, set by the contract alone), the first case prints the phrase the modules' live
 *        fixtures print when their daemon is unreachable, and skips; the second passes (=phrase: Passed), fails
 *        (=fail: Failed) or skips too (=skip: no case ran, Skipped by the exit code).
 */

#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

namespace live_registration_fixture {

std::string
plant() {
    char const *const value = std::getenv("QB_LIVE_REGISTRATION_PLANT");
    return value ? value : "";
}

} // namespace live_registration_fixture

TEST(LiveRegistration, ItsDaemonIsUnreachable) {
    if (!live_registration_fixture::plant().empty())
        GTEST_SKIP() << "QBM_INTEGRATION_SKIP_DAEMON_UNREACHABLE -- the phrase a module's live fixture prints: no verdict";
}

TEST(LiveRegistration, RunsWithoutTheDaemon) {
    if (live_registration_fixture::plant() == "skip")
        GTEST_SKIP() << "planted: this case skips too";
    EXPECT_NE(live_registration_fixture::plant(), "fail") << "the fixture's planted failure";
}
