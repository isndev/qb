/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/qb_test_no_case_ran_main.cpp
 * @brief qb-test-main's main(): GoogleTest's, returning the no-case-ran code when no case ran (Huly QB-1284;
 *        cmake/qbTestMain.cmake, qb_test_no_case_ran.h). An archive member: a test whose own unit defines main() keeps
 *        its own.
 */

#include <gtest/gtest.h>

#include "qb_test_no_case_ran.h"

int
main(int argc, char **argv) {
    ::testing::InitGoogleTest(&argc, argv);
    return qb::test::no_case_ran_or(RUN_ALL_TESTS());
}
