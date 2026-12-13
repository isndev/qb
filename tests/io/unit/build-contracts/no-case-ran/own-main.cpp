/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/build-contracts/no-case-ran/own-main.cpp
 * @brief A test binary with its own main(), linked as every qb test binary is (qb-test-main, an archive): its own
 *        main() runs, not the archive's -- no duplicate symbol, no other main (Huly QB-1284). It returns 42 and says so.
 */

#include <cstdio>

#include <gtest/gtest.h>

TEST(OwnMain, IsNeverRun) {
    ADD_FAILURE() << "the archive's main() ran the cases: the binary's own main() lost";
}

int
main() {
    std::printf("the binary's own main()\n");
    return 42;
}
