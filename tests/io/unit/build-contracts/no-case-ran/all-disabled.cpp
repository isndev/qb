/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/no-case-ran/all-disabled.cpp
 * @brief A binary built as every qb test binary is (qb-test-main's main(), cmake/qbTestMain.cmake) whose every case is
 *        DISABLED_ (Huly QB-1284). Its case fails when it runs: --gtest_also_run_disabled_tests runs it, and the binary
 *        exits 1. Run by no-case-ran.cmake; never a ctest entry of its own.
 */

#include <gtest/gtest.h>

TEST(NoCaseToRun, DISABLED_FailsWhenRun) {
    ADD_FAILURE() << "the disabled case ran: asked for with --gtest_also_run_disabled_tests";
}
