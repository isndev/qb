/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file tests/core/system/coroutine/unpooled-frames.cpp
 * @brief The control of `QB_TEST_UNPOOLED_FRAMES=1` (`tests/core/shared/UnpooledFrames.cpp`, Huly QB-1284): on a core's
 *        thread, a read of a coroutine frame that died is a heap-use-after-free the sanitizer reports. Registered in an
 *        AddressSanitizer build only, run with the variable set; a death test, re-executed.
 *
 * Without the variable the same read finds the frame's bytes on the pool's free list and nothing is reported -- which
 * is what this test refuses, and what makes a suite run with the variable mean something.
 */

#include <coroutine>
#include <cstdlib>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>

namespace unpooled_frames_control_test {

/// Not inlined: clang, optimising, puts the frame of a task it sees end inside its caller's, and none is allocated.
QB_NOINLINE auto
answer(int const value) -> qb::io::async::task<int> {
    co_return value;
}

/// Makes a frame, destroys it, reads the word it began with, then ends the engine if nothing reported the read.
class Reader final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        void *frame = nullptr;
        {
            auto task = answer(42);
            frame     = task.handle().address();
        }
        [[maybe_unused]] int const first = *static_cast<int volatile *>(frame);
        kill();
        co_return true;
    }
};

void
read_a_dead_frame() {
    qb::Main main;
    main.addActor<Reader>(0);
    main.start();
    main.join();
}

} // namespace unpooled_frames_control_test

TEST(UnpooledFrames, AReadOfADeadFrameOnACoreThreadIsReported) {
    char const *const asked = std::getenv("QB_TEST_UNPOOLED_FRAMES");
    ASSERT_TRUE(asked != nullptr && asked[0] == '1') << "run through CTest, which sets the variable, or set it";
    ::testing::FLAGS_gtest_death_test_style = "threadsafe"; // the statement starts an engine: re-exec, not a fork
    EXPECT_DEATH(unpooled_frames_control_test::read_a_dead_frame(), "heap-use-after-free")
        << "the frame went back to the pool: a use of a dead coroutine frame goes unreported in this run";
}
