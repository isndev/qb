/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/no-case-ran/none-registered.cpp
 * @brief A binary built as every qb test binary is (qb-test-main's main(), cmake/qbTestMain.cmake) in which no case is
 *        registered: its one case sits under a condition no build makes true, as a source whose every case a platform
 *        or a feature compiles out (Huly QB-1284). Run by no-case-ran.cmake; never a ctest entry of its own.
 */

#include <gtest/gtest.h>

#if defined(QB_NO_CASE_RAN_NO_BUILD_DEFINES_THIS)
TEST(NoCaseRegistered, IsCompiledOut) {
    ADD_FAILURE() << "compiled in: the condition no build makes true was true";
}
#endif
