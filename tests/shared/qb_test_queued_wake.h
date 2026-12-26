/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file qb_test_queued_wake.h
 * @brief A wait, whoever queues its wake, and a coroutine of the program's own type that ends at any step of it (Huly QB-1292).
 *
 * qb wakes a coroutine by queuing its handle; the loop resumes it later. A `task` that is destroyed meanwhile takes its own
 * frame out of the queue. A coroutine whose promise type is the program's cannot: the wait does it, whatever else holds the
 * wait's shared state.
 *
 * A wait is started, left to go on one step at a time, and its coroutine destroyed after 0, 1, 2... steps, until the
 * coroutine runs again before its turn to be destroyed comes. A step is one coroutine resumed, or what the loop has to
 * tell -- told without resuming anyone, so that a wake is seen queued. The coroutine is destroyed twice over: by plain
 * code between two steps, and by another coroutine of the same pass, which finds alive the frames that a pass ends with.
 * qb_test_own_coroutine.h sees a frame resumed after its end, with or without a sanitizer.
 *
 * The other half: a coroutine that runs again after a wait it kept in a local may queue itself. That wake is its own, and
 * the wait must not take it as it ends.
 *
 * `QB_EVERY_STEP_OF(suite, name, make)` runs both on the waits that `make()` returns. qb-io's own waits, and those of the
 * qbm modules, are driven by it.
 */

#ifndef QB_TESTS_SHARED_QB_TEST_QUEUED_WAKE_H
#define QB_TESTS_SHARED_QB_TEST_QUEUED_WAKE_H

#include <chrono>
#include <coroutine>
#include <exception>
#include <functional>
#include <memory>
#include <utility>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>

#include "qb_test_own_coroutine.h"

namespace qb::test::queued_wake {

using namespace qb::io::async;
using namespace std::chrono_literals;

/// One wait: a coroutine that makes it, and what ends it if nothing else does. `kept` is what they refer to.
struct wait {
    std::shared_ptr<void>               kept;
    std::function<own_coroutine(int &)> once;          ///< counts 1 as the wait ends
    std::function<own_coroutine(int &)> queues_itself; ///< the same, the wait in a local; then queues itself, and counts 2
    std::function<void()>               fire;
};

template <typename Awaitable>
decltype(auto)
awaiter_of(Awaitable &awaitable) {
    if constexpr (requires { awaitable.operator co_await(); })
        return awaitable.operator co_await();
    else
        return (awaitable);
}

template <typename Make>
own_coroutine
waits_once(Make make, int &counted) {
    try {
        static_cast<void>(co_await make());
    } catch (std::exception const &) { // a timeout, a cancellation: ends of the wait like the others
    }
    ++counted;
}

template <typename Make>
own_coroutine
waits_then_queues_itself(Make make, int &counted) {
    {
        auto &&operation = make();
        auto &&awaiter   = awaiter_of(operation);
        try {
            static_cast<void>(co_await awaiter);
        } catch (std::exception const &) {
        }
        ++counted;
        schedule_via_current(co_await own_handle{});
    }
    co_await std::suspend_always{};
    ++counted;
}

/// The wait that `make(state)` begins, over a state of its own, ended by `fire(state)`.
template <typename State, typename Make, typename Fire>
wait
wait_on(std::shared_ptr<State> state, Make make, Fire fire) {
    auto begin = [state, make] {
        return make(*state);
    };
    return {
        state, [begin](int &counted) { return waits_once(begin, counted); },
        [begin](int &counted) { return waits_then_queues_itself(begin, counted); }, [state, fire] { fire(*state); }
    };
}

/// The same for a wait that ends by itself.
template <typename Make>
wait
wait_on(Make make) {
    return {
        {},
        [make](int &counted) { return waits_once(make, counted); },
        [make](int &counted) { return waits_then_queues_itself(make, counted); },
        {}
    };
}

/// One coroutine resumed; or the wait's end; or what qb put off to the end of a pass; or what the loop has to tell,
/// nobody resumed.
inline void
step(wait &w) {
    auto &scheduler = coro_scheduler();
    if (scheduler.has_ready())
        static_cast<void>(scheduler.run_ready(1));
    else if (w.fire)
        std::exchange(w.fire, {})();
    else if (listener::current.has_deferred())
        listener::current.run(EVRUN_NOWAIT);
    else
        ev_run(listener::current.loop(), EVRUN_ONCE);
}

inline task<void>
destroys(own_coroutine &coroutine, int const &counted) {
    if (counted == 0)
        coroutine.end();
    co_return;
}

/// What is left runs to its end: the wait's cause, the coroutines qb made for it, a connect or a call nobody waits for any
/// more. `idle` is what the loop watched before the wait: the next one begins on the same.
inline void
settle(wait &w, unsigned idle) {
    auto      &scheduler = coro_scheduler();
    auto      *loop      = static_cast<struct ev_loop *>(listener::current.loop());
    auto const give_up   = std::chrono::steady_clock::now() + 10s;
    for (int quiet = 0; quiet < 3;) {
        while (scheduler.has_ready())
            static_cast<void>(scheduler.run_ready());
        if (w.fire)
            std::exchange(w.fire, {})();
        bool const more = ev_active_count(loop) > idle;
        ASSERT_LT(std::chrono::steady_clock::now(), give_up) << "the loop still watches something of the wait";
        listener::current.run(more ? EVRUN_ONCE : EVRUN_NOWAIT);
        quiet = more ? 0 : quiet + 1;
    }
}

/// Each case has a loop of its own.
struct Teardown : ::testing::Test {
    void
    SetUp() override {
        listener::current.clear();
    }
    void
    TearDown() override {
        listener::current.clear();
        own_coroutine::forget_frames();
    }
};

/// Destroys the coroutine of `make()`'s wait after each number of steps, in both ways.
inline void
destroyed_at_each_step(std::function<wait()> const &make) {
    auto          &scheduler = coro_scheduler();
    unsigned const idle      = ev_active_count(listener::current.loop());
    for (bool const in_the_pass : {false, true}) {
        SCOPED_TRACE(in_the_pass ? "destroyed by a coroutine of the same pass" : "destroyed between two steps");
        int steps = 0;
        for (bool ended = false; !ended; ++steps) {
            ASSERT_LT(steps, 200) << "the wait does not end";
            SCOPED_TRACE(::testing::Message() << "after " << steps << " step(s)");
            wait w       = make();
            int  counted = 0;
            auto waiting = w.once(counted);
            waiting.handle.resume();
            for (int i = 0; i < steps && counted == 0; ++i)
                step(w);
            ended = counted != 0;
            if (ended || !in_the_pass || !scheduler.has_ready()) {
                waiting.end();
            } else {
                auto other = destroys(waiting, counted);
                scheduler.schedule_resume(other.handle());
                static_cast<void>(scheduler.run_ready()); // to its end: what is queued on the way too, before a frame is given back
                ASSERT_TRUE(other.done()) << "the pass ended before the coroutine that destroys: the case proves nothing";
                if (waiting.handle) // it ran again earlier in that pass
                    waiting.end();
            }
            int const before = counted;
            settle(w, idle);
            if (::testing::Test::HasFatalFailure())
                return;
            ASSERT_EQ(own_coroutine::resumed_after_end, 0) << "a handle was left in the queue: the loop resumed a frame that is gone";
            ASSERT_EQ(counted, before);
            ASSERT_EQ(scheduler.pending_count(), 0u);
        }
        EXPECT_GE(steps, 2) << "the wait ended at once: the case proves nothing";
    }
}

/// The coroutine of `make()`'s wait goes on after it and queues itself, the wait's awaiter still there.
inline void
its_own_wake_stays(std::function<wait()> const &make) {
    unsigned const idle    = ev_active_count(listener::current.loop());
    wait           w       = make();
    int            counted = 0;
    auto           waiting = w.queues_itself(counted);
    waiting.handle.resume();
    for (int i = 0; i < 200 && counted == 0; ++i)
        step(w);
    ASSERT_GE(counted, 1) << "the wait does not end";
    settle(w, idle);
    EXPECT_EQ(counted, 2) << "the wait took a wake that was not its own as it ended";
    waiting.end();
}

} // namespace qb::test::queued_wake

#define QB_EVERY_STEP_OF(suite, name, ...)                                     \
    TEST_F(suite, name) {                                                      \
        std::function<qb::test::queued_wake::wait()> const make = __VA_ARGS__; \
        qb::test::queued_wake::destroyed_at_each_step(make);                   \
        qb::test::queued_wake::its_own_wake_stays(make);                       \
    }

#endif // QB_TESTS_SHARED_QB_TEST_QUEUED_WAKE_H
