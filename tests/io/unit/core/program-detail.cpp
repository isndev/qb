/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/program-detail.cpp
 * @brief A program that names a namespace of its own `detail` and writes `using namespace qb::io;` compiles, as with 3.3.0
 *        (Huly QB-1284). What it holds is that this file compiles: a `detail` in `qb::io` makes each name below ambiguous.
 */

#include <gtest/gtest.h>
#include <qb/io.h>
#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/protocol/text.h>
#include <qb/io/system/file.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/transport/file.h>
#include <qb/io/transport/tcp.h>
#include <qb/io/transport/udp.h>
#ifdef QB_HAS_SSL
#include <qb/io/transport/stcp.h>
#endif

namespace detail { // the program's

struct ends {
    int closed = 0;
};
constexpr int ports = 3;

} // namespace detail

using namespace qb::io;

/// @test The program's `detail` is the one it reaches, beside the names of qb::io.
TEST(ProgramDetail, AProgramsOwnDetailStandsBesideTheNamesOfQbIo) {
    detail::ends mine;
    mine.closed = detail::ports;
    EXPECT_EQ(mine.closed, 3);
    EXPECT_FALSE(tcp::socket{}.is_open());
}
