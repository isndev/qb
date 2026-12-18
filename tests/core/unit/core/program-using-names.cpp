/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

#include <gtest/gtest.h>

// A program can declare each name before including qb (Huly QB-1284).
using part_t = int;
template <typename T>
struct class_part {
    T number;
};
constexpr bool has_part = true;
constexpr int
part() noexcept {
    return 3;
}

using io_base_t = unsigned;
template <typename T>
struct session_io_base_t {
    T radix;
};
constexpr bool has_io_base = true;
constexpr unsigned
io_base() noexcept {
    return 16u;
}

#include <qb/actor.h>
#include <qb/io/async.h>

using namespace qb;
using namespace qb::io::async;

TEST(ProgramUsingNames, BothUsingDirectivesLeaveTheProgramsNamesUnambiguous) {
    const class_part<part_t>           piece{part()};
    const session_io_base_t<io_base_t> format{io_base()};
    EXPECT_TRUE(has_part);
    EXPECT_TRUE(has_io_base);
    EXPECT_EQ(piece.number, 3);
    EXPECT_EQ(format.radix, 16u);
}
