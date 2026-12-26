/**
 * @file qb/tests/io/unit/async/listener-blocking-turn.cpp
 * @brief A loop that may sleep first runs what is ready, and resumes the coroutines it wakes.
 *
 * `ev_run` computes its wait from the watchers' deadlines alone: a deferred callback, a coroutine ready to resume and an
 * event fed to the loop shorten none of it.
 *  - An `EVRUN_ONCE` turn, `run_once()`, waited for the next timer -- or for libev's longest wait, days in a build with
 *    timerfd -- before it resumed a coroutine that was ready when it was called (Huly QB-1349).
 *  - `run()` with no flag resumed the coroutines once it had ended: under a loop that serves until a break, never
 *    (Huly QB-1350).
 */

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>

#include <algorithm>
#include <chrono>
#include <coroutine>
#include <exception>
#include <stdexcept>
#include <utility>

using namespace std::chrono_literals;

namespace listener_blocking_turn_test {

namespace async = qb::io::async;
using async::listener;

struct ev_loop *
raw_loop() {
    return static_cast<struct ev_loop *>(listener::current.loop());
}

/// A timer the listener knows nothing of, as a coroutine's is. Stopped on every way out.
class RawTimer {
public:
    explicit RawTimer(std::chrono::duration<double> const delay, void (*then)() = nullptr)
        : _then(then) {
        ev_timer_init(&_timer, &RawTimer::on_timeout, delay.count(), 0.);
        _timer.data = this;
        ev_now_update(raw_loop());
        ev_timer_start(raw_loop(), &_timer);
    }
    ~RawTimer() {
        ev_timer_stop(raw_loop(), &_timer);
    }
    RawTimer(RawTimer const &)            = delete;
    RawTimer &operator=(RawTimer const &) = delete;

    [[nodiscard]] bool
    fired() const noexcept {
        return _fired;
    }

private:
    static void
    on_timeout(struct ev_loop *, ev_timer *timer, int) {
        auto &self  = *static_cast<RawTimer *>(timer->data);
        self._fired = true;
        if (self._then != nullptr)
            self._then();
    }
    ev_timer _timer{};
    void (*_then)();
    bool _fired = false;
};

/// Ends a `run()` that would not end by itself: the case then reads `fired()`.
class Watchdog : public RawTimer {
public:
    Watchdog()
        : RawTimer(5s, [] { async::break_parent(); }) {}
};

/// Passes of the thread's loop, one of which dispatches: each makes the loop forget a break asked before it.
void
pass_until_a_timer() {
    RawTimer const soon(1ms);
    while (!soon.fired())
        listener::current.run(EVRUN_NOWAIT);
}

/// Queued behind what is ready already, as any waker's coroutine is.
struct yield_now {
    [[nodiscard]] bool
    await_ready() const noexcept {
        return false;
    }
    void
    await_suspend(std::coroutine_handle<> const h) const {
        async::schedule_via_current(h);
    }
    void
    await_resume() const noexcept {}
};

class ListenerBlockingTurn : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
        listener::current.clear();
        (void) listener::current.coro_scheduler();
    }
    void
    TearDown() override {
        listener::current.reset_coro_scheduler();
        listener::current.clear();
    }
};

// ---- An EVRUN_ONCE turn with something to run does not wait (Huly QB-1349) ------------------------------------------
// The timer is what the turn waited for: under libev's shortest longest wait (0.743 s), so that the turn ends by it.

TEST_F(ListenerBlockingTurn, AReadyCoroutineIsResumedWithoutWaiting) {
    RawTimer const later(600ms);
    bool           resumed = false;
    auto           body    = [&]() -> async::task<void> {
        resumed = true;
        co_return;
    };
    async::coro_scheduler().spawn(body());
    listener::current.run(EVRUN_ONCE);
    EXPECT_TRUE(resumed);
    EXPECT_FALSE(later.fired()) << "the turn waited for the timer before it resumed what was ready";
}

TEST_F(ListenerBlockingTurn, ADeferredCallbackIsRunWithoutWaiting) {
    RawTimer const later(600ms);
    bool           ran = false;
    listener::current.defer([&] { ran = true; });
    listener::current.run(EVRUN_ONCE);
    EXPECT_TRUE(ran);
    EXPECT_FALSE(later.fired()) << "the turn ran the callback, then waited for the timer";
}

TEST_F(ListenerBlockingTurn, AnEventFedToTheLoopIsInvokedWithoutWaiting) {
    RawTimer const later(600ms);
    bool           invoked = false;
    ev_timer       fed;
    ev_timer_init(&fed, [](struct ev_loop *, ev_timer *timer, int) { *static_cast<bool *>(timer->data) = true; }, 0., 0.);
    fed.data = &invoked;
    ev_feed_event(raw_loop(), &fed, EV_CUSTOM);
    listener::current.run(EVRUN_ONCE);
    EXPECT_TRUE(invoked);
    EXPECT_FALSE(later.fired()) << "the turn invoked the event, then waited for the timer";
}

TEST_F(ListenerBlockingTurn, ATurnWithNothingToRunStillWaits) {
    RawTimer const soon(20ms);
    listener::current.run(EVRUN_ONCE);
    EXPECT_TRUE(soon.fired());
}

// A turn nested in a drain of the scheduler resumes no coroutine (Huly QB-253): one that is ready is no reason not to
// wait, or the pump that runs the turn spins until what it waits for arrives.
TEST_F(ListenerBlockingTurn, ATurnInsideACoroutineWaitsWhateverIsReady) {
    unsigned once_turns = 0, capped_turns = 0;
    auto     pumps = [&]() -> async::task<void> {
        {
            RawTimer const soon(20ms);
            while (!soon.fired()) {
                listener::current.run(EVRUN_ONCE);
                ++once_turns;
            }
        }
        RawTimer const soon(20ms);
        while (!soon.fired()) {
            listener::current.run_once_for(1s);
            ++capped_turns;
        }
        co_return;
    };
    bool resumed = false;
    auto waits   = [&]() -> async::task<void> {
        resumed = true;
        co_return;
    };
    async::coro_scheduler().spawn(pumps());
    async::coro_scheduler().spawn(waits());
    listener::current.run(EVRUN_NOWAIT);
    EXPECT_TRUE(resumed);
    // One turn each, a second one when a timer's clock and the wait's differ by a tick.
    EXPECT_LE(once_turns, 4u);
    EXPECT_LE(capped_turns, 4u);
}

// ---- run() resumes the coroutines it wakes (Huly QB-1350) -----------------------------------------------------------

TEST_F(ListenerBlockingTurn, ACoroutineWokenUnderRunGoesOn) {
    Watchdog const watchdog;
    int            stage = 0;
    auto           body  = [&]() -> async::task<void> {
        for (; stage < 3; ++stage)
            co_await async::sleep(1ms);
        async::break_parent();
    };
    async::coro_scheduler().spawn(body());
    async::run();
    EXPECT_EQ(stage, 3);
    EXPECT_EQ(listener::current.nb_invoked_event(), 4u) << "each resume is one of the run's events";
    EXPECT_FALSE(watchdog.fired()) << "run() resumed nothing until it was broken";
}

TEST_F(ListenerBlockingTurn, RunWaitsForWhatAReadyCoroutineStarts) {
    int  stage = 0;
    auto body  = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        ++stage;
        co_await async::sleep(1ms);
        ++stage;
    };
    async::coro_scheduler().spawn(body());
    async::run(); // nothing is watched yet: the coroutine has not begun
    EXPECT_EQ(stage, 2);
    EXPECT_FALSE(listener::current.has_work());
}

TEST_F(ListenerBlockingTurn, RunWaitsForWhatADeferredCallbackStarts) {
    bool fired = false;
    listener::current.defer([&] { async::callback([&] { fired = true; }, 1ms); });
    async::run();
    EXPECT_TRUE(fired);
    EXPECT_FALSE(listener::current.has_work());
}

TEST_F(ListenerBlockingTurn, WhatACoroutineDefersRunsBeforeTheLoopWaits) {
    RawTimer const later(600ms, [] { async::break_parent(); });
    int            hops = 0;
    auto           last = [&]() -> async::task<void> {
        ++hops;
        async::break_parent();
        co_return;
    };
    auto body = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        ++hops;
        async::defer([&] { // and the coroutine this one starts, in its turn
            ++hops;
            async::coro_scheduler().spawn(last());
        });
    };
    async::coro_scheduler().spawn(body());
    async::run();
    EXPECT_EQ(hops, 3);
    EXPECT_FALSE(later.fired()) << "the loop waited over what the coroutine had deferred";
}

// The turn's bound is 65536 resumes: the next one is the next iteration's, which has nothing to wait for.
TEST_F(ListenerBlockingTurn, MoreResumesThanATurnHoldsGoOnWithoutWaiting) {
    using clock = std::chrono::steady_clock;
    Watchdog const  watchdog;
    int             laps    = 0;
    clock::duration longest = {};
    auto            body    = [&]() -> async::task<void> {
        for (auto last = clock::now(); laps < 70000; ++laps) {
            co_await yield_now{};
            auto const now = clock::now();
            longest        = std::max(longest, now - std::exchange(last, now));
        }
        async::break_parent();
    };
    async::coro_scheduler().spawn(body());
    async::run();
    EXPECT_EQ(laps, 70000);
    EXPECT_LT(longest, 500ms) << "the loop waited over a coroutine still ready";
    EXPECT_FALSE(watchdog.fired());
}

TEST_F(ListenerBlockingTurn, ABreakOutlivesThePassesOfTheCoroutineThatAsksIt) {
    Watchdog const watchdog;
    auto           body = []() -> async::task<void> {
        co_await async::sleep(1ms);
        async::break_parent();
        pass_until_a_timer();
    };
    async::coro_scheduler().spawn(body());
    async::run();
    EXPECT_FALSE(watchdog.fired());
}

TEST_F(ListenerBlockingTurn, CoroutinesThatKeepEachOtherReadyStarveNothing) {
    bool           over = false;
    std::size_t    laps = 0;
    RawTimer const soon(5ms, [] { async::break_parent(); });
    auto           body = [&]() -> async::task<void> {
        while (!over) {
            ++laps;
            co_await yield_now{};
        }
    };
    async::coro_scheduler().spawn(body());
    async::coro_scheduler().spawn(body());
    async::run();
    EXPECT_TRUE(soon.fired());
    EXPECT_GT(laps, 0u);
    over = true;
    while (listener::current.has_work())
        listener::current.run(EVRUN_NOWAIT);
}

TEST_F(ListenerBlockingTurn, ARunOpenedUnderAnotherLeavesTheOuterOneResuming) {
    Watchdog const watchdog;
    int            inner = 0, outer = 0;
    auto           in_the_inner = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        ++inner;
        async::break_parent();
    };
    auto in_the_outer = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        ++outer;
        async::break_parent();
    };
    async::callback(
        [&] {
            async::coro_scheduler().spawn(in_the_inner());
            async::run();
            async::coro_scheduler().spawn(in_the_outer());
        },
        1ms);
    async::run();
    EXPECT_EQ(inner, 1);
    EXPECT_EQ(outer, 1);
    EXPECT_FALSE(watchdog.fired());
}

TEST_F(ListenerBlockingTurn, ACoroutineWokenInAPumpUnderTheRunIsResumedAtThePumpsTail) {
    // The pump's pass only dispatches: a coroutine it wakes goes on once that pass has ended, at the depth of the handler
    // that pumps, as under a run that a core drives.
    Watchdog const watchdog;
    bool           waiting = true;
    unsigned int   depth   = 0;
    auto           body    = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        depth   = listener::current.loop().depth();
        waiting = false;
    };
    async::callback(
        [&] {
            async::coro_scheduler().spawn(body());
            async::run_until(waiting);
            async::break_parent();
        },
        1ms);
    async::run();
    EXPECT_EQ(depth, 1u);
    EXPECT_FALSE(waiting);
    EXPECT_FALSE(watchdog.fired());
}

TEST_F(ListenerBlockingTurn, ARunOfAnotherListenerLeavesThisOneResuming) {
    Watchdog const watchdog;
    bool           other_ran = false;
    int            stage     = 0;
    auto           body      = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        ++stage;
        async::break_parent();
    };
    async::callback(
        [&] {
            {
                listener other;
                other.set_dispatch_timing(true); // the other's alone
                other.defer([&] {
                    other_ran = true;
                    pass_until_a_timer(); // of the thread's loop, under the other's run
                });
                other.run();
            }
            async::coro_scheduler().spawn(body());
        },
        1ms);
    async::run();
    EXPECT_TRUE(other_ran);
    EXPECT_EQ(stage, 1);
    EXPECT_FALSE(watchdog.fired());
}

TEST_F(ListenerBlockingTurn, TheDispatchIsTimedUnderRunToo) {
    Watchdog const watchdog;
    int            stage = 0;
    auto           body  = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        listener::current.set_dispatch_timing(true); // asked for under the run
        ++stage;
        co_await async::sleep(1ms);
        ++stage;
        co_await async::sleep(1ms);
        async::break_parent();
    };
    async::coro_scheduler().spawn(body());
    async::run();
    EXPECT_EQ(stage, 2) << "the coroutines are resumed with the timing on";
    auto const under_the_run = listener::current.dispatch_timing().count;
    EXPECT_GE(under_the_run, 2u);
    {
        RawTimer const soon(1ms);
        while (!soon.fired())
            listener::current.run(EVRUN_ONCE);
    }
    EXPECT_GT(listener::current.dispatch_timing().count, under_the_run) << "still on once the run has ended";
    listener::current.set_dispatch_timing(false);
    EXPECT_FALSE(watchdog.fired());
}

/// A coroutine type of a program's own, whose promise lets the body's exception out of `resume()`.
struct rethrowing {
    struct promise_type {
        rethrowing
        get_return_object() {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always
        initial_suspend() noexcept {
            return {};
        }
        std::suspend_always
        final_suspend() noexcept {
            return {};
        }
        void
        return_void() {}
        void
        unhandled_exception() {
            throw;
        }
    };
    std::coroutine_handle<promise_type> handle;
};

TEST_F(ListenerBlockingTurn, WhatACoroutineLetsEscapeEndsNoRun) {
    Watchdog const watchdog;
    auto           throws = []() -> rethrowing {
        throw std::runtime_error("out of a coroutine");
        co_return;
    };
    rethrowing const thrown = throws();
    int              stage  = 0;
    auto             body   = [&]() -> async::task<void> {
        co_await async::sleep(1ms);
        ++stage;
        async::break_parent();
    };
    async::callback(
        [&] {
            async::schedule_via_current(thrown.handle);
            async::coro_scheduler().spawn(body());
        },
        1ms);
    EXPECT_NO_THROW(async::run());
    EXPECT_EQ(stage, 1) << "the coroutine queued behind it goes on";
    EXPECT_FALSE(watchdog.fired());
    thrown.handle.destroy();
}

} // namespace listener_blocking_turn_test
