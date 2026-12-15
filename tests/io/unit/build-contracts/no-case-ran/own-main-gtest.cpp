/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/no-case-ran/own-main-gtest.cpp
 * @brief A GoogleTest binary with its own main(), linked as every qb test binary is (qb-test-main, an archive whose
 *        main() it never pulls): its ten cases skip, or pass when QB_OWN_MAIN_GTEST=pass; its main() returns
 *        RUN_ALL_TESTS() as it is, or through qb::test::no_case_ran_or() when QB_OWN_MAIN_GTEST_DEVICE=1 (Huly QB-1284).
 *        Run by no-case-ran.cmake under CTest with the properties qb_add_test() gives an entry: every case skipped and
 *        RUN_ALL_TESTS() returned as it is -- exit 0, GoogleTest's summary of no case passed -- reads Failed; the same
 *        through the device -- its code -- Skipped; ten cases passed, Passed. Never a ctest entry of its own.
 */

#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

#include "qb_test_no_case_ran.h"

namespace own_main_gtest_fixture {

std::string
env(char const *name) {
    char const *const value = std::getenv(name);
    return value ? value : "";
}

class Ten : public ::testing::TestWithParam<int> {};

} // namespace own_main_gtest_fixture

using own_main_gtest_fixture::Ten;

TEST_P(Ten, SkipsUnlessAskedToPass) {
    if (own_main_gtest_fixture::env("QB_OWN_MAIN_GTEST") != "pass")
        GTEST_SKIP() << "not asked to pass";
}

INSTANTIATE_TEST_SUITE_P(OwnMainGtest, Ten, ::testing::Range(0, 10));

int
main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    int const result = RUN_ALL_TESTS();
    return own_main_gtest_fixture::env("QB_OWN_MAIN_GTEST_DEVICE") == "1" ? qb::test::no_case_ran_or(result) : result;
}
