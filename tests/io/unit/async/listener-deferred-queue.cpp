/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/async/listener-deferred-queue.cpp
 * @brief What `listener::defer()` holds its callables in: their order, where they live, and what a turn asks of the
 *        allocator (Huly QB-1284).
 *
 * A callable runs and dies in the place it was put, out of the queue already. So what it does while it runs, and what
 * the destructor of what it captured does, may defer, run the loop, drop the queue: each case below does one of these
 * from the first, the last and a middle place of a block, and past a block's end, under AddressSanitizer as anywhere.
 * The program counts the allocations of each thread: turns that defer a few callables make none once the first have.
 */

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async.h>

#include "qb_test_global_allocation.h"

namespace listener_deferred_queue_test {
constinit thread_local std::size_t g_allocations = 0;
}

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    ++listener_deferred_queue_test::g_allocations;
    return true;
}

namespace listener_deferred_queue_test {
namespace async = qb::io::async;
using Queue     = async::detail::deferred_queue;

/// The marks alive.
int g_alive = 0;

/// A captured value: counts itself, and calls `at_end` when the callable that holds it dies.
struct Mark {
    int                   id;
    std::function<void()> at_end;
    Mark(int const i, std::function<void()> f)
        : id(i)
        , at_end(std::move(f)) {
        ++g_alive;
    }
    Mark(Mark const &) = delete;
    ~Mark() {
        --g_alive;
        if (at_end)
            at_end();
    }
};

std::function<void()>
marked(std::vector<int> &ran, int const id, std::function<void()> at_end = {}) {
    return [&ran, m = std::make_shared<Mark>(id, std::move(at_end))] {
        ran.push_back(m->id);
    };
}

/// Runs the first callable of `queue` as a drain does.
void
run_one(Queue &queue) {
    const auto taken = queue.take();
    (*taken.fn)();
    if (Queue::finish(taken))
        queue.recycle(taken.in);
}

struct Seeded {
    std::uint64_t state;
    std::uint64_t
    next() noexcept {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
};

// Pushes and takes in bursts of 1 to 100, a seeded sequence, beside a model: the same callables in the same order, the
// same size at each step, and none alive but those queued.
TEST(DeferredQueue, KeepsTheOrderAndTheCountWhateverTheBursts) {
    for (const std::uint64_t seed : {1u, 2u, 3u, 4u}) {
        SCOPED_TRACE(testing::Message() << "seed " << seed);
        Seeded           random{seed * 0x9E3779B97F4A7C15ull};
        std::vector<int> ran;
        std::deque<int>  model;
        int              id = 0;
        g_alive             = 0;
        {
            Queue queue;
            for (int burst = 0; burst < 200; ++burst) {
                for (auto n = random.next() % 100; n != 0; --n) {
                    queue.push(marked(ran, id));
                    model.push_back(id++);
                    ASSERT_EQ(queue.size(), model.size());
                }
                for (auto n = random.next() % 100; n != 0 && !model.empty(); --n) {
                    ASSERT_FALSE(queue.empty());
                    run_one(queue);
                    ASSERT_EQ(ran.back(), model.front());
                    model.pop_front();
                    ASSERT_EQ(queue.size(), model.size());
                }
                ASSERT_EQ(queue.empty(), model.empty());
                ASSERT_EQ(g_alive, static_cast<int>(model.size()));
                if (burst % 50 == 49) {
                    queue.clear();
                    model.clear();
                    ASSERT_TRUE(queue.empty());
                    ASSERT_EQ(g_alive, 0);
                }
            }
            queue.push(marked(ran, id));
            ASSERT_EQ(g_alive, 1 + static_cast<int>(model.size()));
        }
        EXPECT_EQ(g_alive, 0) << "a queue that dies drops what it holds";
    }
}

class Turns : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
        async::listener::current.clear();
        g_alive = 0;
    }
    void
    TearDown() override {
        async::listener::current.clear();
        EXPECT_EQ(g_alive, 0) << "a deferred callable outlived the listener's clear()";
    }
    static void
    turn() {
        async::listener::current.run(EVRUN_NOWAIT);
    }
};

// Turns that defer n callables allocate nothing once the first have, up to what two blocks hold.
TEST_F(Turns, ThatDeferAFewCallablesAllocateNothing) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "the runtime of this sanitizer defines the global allocation functions";
    std::size_t ran = 0;
    for (const std::size_t n : {1u, 2u, 7u, 30u, 31u}) {
        SCOPED_TRACE(testing::Message() << n << " callables a turn");
        const auto turn_of = [&] {
            for (std::size_t i = 0; i < n; ++i)
                async::defer([&ran] { ++ran; });
            turn();
        };
        for (int warm = 0; warm < 70; ++warm)
            turn_of();
        ran                      = 0;
        const std::size_t before = g_allocations;
        for (int i = 0; i < 200; ++i)
            turn_of();
        EXPECT_EQ(g_allocations - before, 0u);
        EXPECT_EQ(ran, 200 * n);
    }
}

// The nth callable of a turn -- the first of a block, one in it, its last, the first of the next -- defers more than a
// block of callables while it runs, or while what it captured dies: each runs once, in order, on the next turn, and what
// it captured is read after it deferred.
TEST_F(Turns, ACallableThatFillsBlocksWhileItRunsOrDiesReadsItsOwnCapturesStill) {
    for (const bool dying : {false, true})
        for (const int at : {0, 15, 30, 31, 61}) {
            SCOPED_TRACE(testing::Message() << "callable " << at << (dying ? ", as it dies" : ", as it runs"));
            std::vector<int> ran, late;
            const auto       fill = [&late] {
                for (int i = 0; i < 100; ++i)
                    async::defer(marked(late, i));
            };
            for (int i = 0; i < 70; ++i) {
                if (i != at)
                    async::defer(marked(ran, i));
                else if (dying)
                    async::defer(marked(ran, i, fill));
                else
                    async::defer([&ran, fill, m = std::make_shared<int>(i)] {
                        fill();
                        ran.push_back(*m);
                    });
            }
            turn();
            ASSERT_EQ(ran.size(), 70u);
            for (int i = 0; i < 70; ++i)
                ASSERT_EQ(ran[static_cast<std::size_t>(i)], i);
            ASSERT_TRUE(late.empty()) << "what a callable defers is the next turn's";
            turn();
            ASSERT_EQ(late.size(), 100u);
            for (int i = 0; i < 100; ++i)
                ASSERT_EQ(late[static_cast<std::size_t>(i)], i);
        }
}

// The same callable runs the loop, which runs what is queued behind it and what it deferred, blocks of them, before it
// returns; or drops the queue, which destroys those behind it: its own captures are read after, and die once.
TEST_F(Turns, ACallableThatRunsTheLoopOrClearsItReadsItsOwnCapturesStill) {
    for (const bool dying : {false, true})
        for (const bool clears : {false, true})
            for (const int at : {0, 15, 30, 31, 61}) {
                SCOPED_TRACE(testing::Message() << "callable " << at << (clears ? " clears" : " runs the loop")
                                                << (dying ? ", as it dies" : ""));
                std::vector<int> ran, late;
                const auto       nest = [&late, clears] {
                    for (int i = 0; i < 100; ++i)
                        async::defer(marked(late, i));
                    for (int i = 0; i < 3; ++i)
                        clears ? async::listener::current.clear() : turn();
                };
                for (int i = 0; i < 70; ++i) {
                    if (i != at)
                        async::defer(marked(ran, i));
                    else if (dying)
                        async::defer(marked(ran, i, nest));
                    else
                        async::defer([&ran, nest, m = std::make_shared<int>(i)] {
                            nest();
                            ran.push_back(*m);
                        });
                }
                turn();
                if (clears) {
                    ASSERT_EQ(ran.size(), static_cast<std::size_t>(at) + 1) << "those behind it are dropped";
                    ASSERT_EQ(ran.back(), at);
                    ASSERT_TRUE(late.empty());
                } else {
                    ASSERT_EQ(ran.size(), 70u) << "each once";
                    ASSERT_EQ(late.size(), 100u);
                }
                ASSERT_EQ(g_alive, 0);
                turn();
                ASSERT_EQ(ran.size(), clears ? static_cast<std::size_t>(at) + 1 : 70u);
            }
}

// A thread that ends with callables queued drops them with its listener, blocks of them.
TEST(DeferredQueue, AThreadThatEndsDropsWhatItsListenerHolds) {
    std::vector<int> ran;
    g_alive = 0;
    std::thread([&ran] {
        for (int i = 0; i < 100; ++i)
            async::defer(marked(ran, i));
    }).join();
    EXPECT_TRUE(ran.empty());
    EXPECT_EQ(g_alive, 0);
}

} // namespace listener_deferred_queue_test
