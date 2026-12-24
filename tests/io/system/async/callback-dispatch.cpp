/**
 * @file system/async/callback-dispatch.cpp
 * @brief `qb::io::async::callback()` — immediate vs deferred dispatch on the event loop.
 *
 * `async::callback(func[, timeout])` (qb/io/async/io.h) is the everyday way to defer a callable onto
 * the qb-io loop. It has exactly two behaviours, both proven here against a real (socket-free) libev
 * loop, so this is a SYSTEM test (it needs `qb::io::async::init()` and pumps the loop, but opens no
 * descriptor):
 *
 *   - a non-positive timeout (`<= 0`) runs the callable SYNCHRONOUSLY, in-call, before `callback()`
 *     returns — no loop iteration is required;
 *   - a positive timeout schedules a self-deleting `Timeout<F>` that fires exactly once when the loop
 *     reaches the deadline, and not before — owning its own copy of a named callable (Huly QB-972), of a
 *     polymorphic class too (Huly QB-1284).
 *
 * Restructured from the dissolved system/test-async-io.cpp (CallbackImmediateExecution,
 * CallbackScheduledExecution). The hand-rolled `for(i){run(EVRUN_ONCE);sleep_for()}` poll is replaced
 * by the shared deadline-bounded `qb::io::test::pump_until`, the deferred case additionally asserts the
 * callback does NOT fire before the loop runs (the inline/deferred distinction is the whole contract),
 * and a fires-exactly-once guard is added. No file-local main() (shared gtest_main).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Tests
 */

#include <atomic>
#include <chrono>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>

#include "../../shared/coroutine_test_support.h"

using namespace qb::io;
using namespace std::chrono_literals;
using qb::io::test::pump_until;
using qb::io::test::reset_async_context;

namespace {

class CallbackDispatchTest : public ::testing::Test {
protected:
    void
    SetUp() override {
        reset_async_context();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
};

/// A callback of a polymorphic class that is not `final`, the only owner of its state besides the scope that made it.
struct polymorphic_callback {
    std::shared_ptr<int> state;
    std::atomic<int>    *fired;
    polymorphic_callback(std::shared_ptr<int> held, std::atomic<int> &count)
        : state(std::move(held))
        , fired(&count) {}
    polymorphic_callback(polymorphic_callback const &) = default;
    virtual ~polymorphic_callback()                    = default;
    virtual void
    operator()() {
        fired->fetch_add(*state == 42 ? 1 : 100);
    }
};

} // namespace

// =============================================================================
// Immediate dispatch (non-positive timeout) — runs inline, no loop needed
// =============================================================================

TEST_F(CallbackDispatchTest, ZeroTimeoutRunsInline) {
    bool executed = false;
    // Zero timeout: the callable runs before callback() returns — observable
    // without ever calling async::run().
    async::callback([&executed]() { executed = true; }, qb::duration::zero());
    EXPECT_TRUE(executed) << "callback(zero) did not run inline";
}

TEST_F(CallbackDispatchTest, NoArgOverloadRunsInline) {
    bool executed = false;
    // The single-argument overload is unconditionally synchronous.
    async::callback([&executed]() { executed = true; });
    EXPECT_TRUE(executed) << "callback(func) did not run inline";
}

TEST_F(CallbackDispatchTest, NegativeTimeoutRunsInline) {
    bool executed = false;
    async::callback([&executed]() { executed = true; }, -5s);
    EXPECT_TRUE(executed) << "callback(negative) did not run inline";
}

// =============================================================================
// Deferred dispatch (positive timeout) — fires once via the loop, not before
// =============================================================================

TEST_F(CallbackDispatchTest, ScheduledCallbackFiresViaLoopAndNotBefore) {
    std::atomic<int> fired{0};
    async::callback([&fired]() { fired.fetch_add(1); }, 50ms);

    // The deferred callback must NOT have run synchronously inside callback().
    EXPECT_EQ(fired.load(), 0) << "a deferred callback fired before the loop ran";

    EXPECT_TRUE(pump_until([&] { return fired.load() == 1; })) << "deferred callback never fired";

    // And it must fire exactly once — pump further to prove no re-fire.
    EXPECT_FALSE(pump_until([&] { return fired.load() > 1; }, 100ms)) << "deferred callback fired more than once";
    EXPECT_EQ(fired.load(), 1);
}

// A NAMED callable handed to the timed overload is copied into the timer. `callback()` used to
// instantiate `Timeout<L&>` for an lvalue, whose member is a REFERENCE to the caller's object: the
// timer then fired through a dangling reference once the caller's callable was gone (Huly QB-972).
// Here the callable is the only owner of `state` besides the local, so a reference-holding timer is
// seen at once: both owners die with the scope and the weak pointer expires before anything fires.
TEST_F(CallbackDispatchTest, ScheduledCallbackOwnsACopyOfANamedCallable) {
    std::atomic<int>   fired{0};
    std::weak_ptr<int> state_alive;
    {
        auto state  = std::make_shared<int>(42);
        state_alive = state;
        auto named  = [state, &fired]() {
            fired.fetch_add(*state == 42 ? 1 : 100);
        };
        async::callback(named, 20ms); // an lvalue: the timer must take its own copy
    } // `named` and `state` are gone; only the timer's copy can keep `*state` alive
    ASSERT_FALSE(state_alive.expired()) << "the pending timer must own a copy of the callable and its captures";

    EXPECT_TRUE(pump_until([&] { return fired.load() != 0; })) << "the timed callback never fired";
    EXPECT_EQ(fired.load(), 1) << "the timer's copy saw the wrong captured state";
    EXPECT_TRUE(state_alive.expired()) << "the self-deleting timer must release its copy once it has fired";
}

// A NAMED callback of a polymorphic class that is not `final` is copied like any other. `callback(func, delay)` copied
// a name in 3.3.0 (`Timeout<std::decay_t<_Func>>`), and a door that copied keeps copying: `qb::detail::kept_callable_t`
// -- what a callback `connect()`, which kept a name by reference in 3.3.0, keeps its completion as -- would keep this
// name by reference, and the timer would fire through an object gone with its scope (Huly QB-1284). The object is of
// its own class here, not a name of its base: its copy is whole.
TEST_F(CallbackDispatchTest, ScheduledCallbackOwnsACopyOfANamedPolymorphicCallable) {
    std::atomic<int>   fired{0};
    std::weak_ptr<int> state_alive;
    {
        auto state  = std::make_shared<int>(42);
        state_alive = state;
        polymorphic_callback named{std::move(state), fired};
        async::callback(named, 20ms); // an lvalue of a polymorphic class: the timer must take its own copy
    } // `named` is gone, and its state with it unless the timer owns a copy
    ASSERT_FALSE(state_alive.expired()) << "the pending timer must own a copy of a polymorphic callable and its state";

    EXPECT_TRUE(pump_until([&] { return fired.load() != 0; })) << "the timed callback never fired";
    EXPECT_EQ(fired.load(), 1) << "the timer's copy saw the wrong state";
    EXPECT_TRUE(state_alive.expired()) << "the self-deleting timer must release its copy once it has fired";
}

// =============================================================================
// defer() — next loop turn (after the current dispatch unwinds), no timer
// =============================================================================

TEST_F(CallbackDispatchTest, DeferDoesNotRunInline) {
    bool executed = false;
    async::defer([&executed]() { executed = true; });
    // Unlike callback(fn) (inline), defer(fn) does NOT run before the call returns.
    EXPECT_FALSE(executed) << "defer(fn) ran inline — it must wait for the loop turn";
    EXPECT_TRUE(pump_until([&] { return executed; })) << "deferred callback never ran";
}

TEST_F(CallbackDispatchTest, DeferRunsInFifoOrder) {
    std::vector<int> order;
    async::defer([&] { order.push_back(1); });
    async::defer([&] { order.push_back(2); });
    async::defer([&] { order.push_back(3); });
    EXPECT_TRUE(order.empty()) << "no deferred callback may run before the loop turns";
    EXPECT_TRUE(pump_until([&] { return order.size() == 3; }));
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
}

TEST_F(CallbackDispatchTest, DeferRunsAfterTheDispatchingHandlerUnwinds) {
    // A defer() issued from inside a running handler must execute only AFTER that
    // handler returns — the re-entrancy-break contract. Drive a timer callback
    // (itself a loop dispatch) that records 1, then defers a record-2.
    std::vector<int> order;
    async::callback(
        [&] {
            order.push_back(1);
            async::defer([&] { order.push_back(2); });
            order.push_back(3); // enclosing handler is still executing
        },
        1ms);
    EXPECT_TRUE(pump_until([&] { return order.size() == 3; }));
    EXPECT_EQ(order, (std::vector<int>{1, 3, 2})) << "deferred work must run after the handler that queued it";
}

namespace {

/// A raw watcher that is only ever FED, the way `disconnect()` feeds an io watcher between two passes:
/// libev invokes it on entry to the next `ev_run`, before that call's iteration.
struct FedWatcher {
    ev_timer         w{};
    std::atomic<int> stage{0};
    FedWatcher() {
        ev_timer_init(&w, &FedWatcher::cb, 0., 0.);
        w.data = this;
    }
    // Out of the loop's pending queue on every way out, a failed assertion included: a watcher still pending when
    // its storage goes is read by the next pass, and written by the loop when it is destroyed (Huly QB-1246).
    ~FedWatcher() {
        ev_timer_stop(async::listener::current.loop(), &w);
    }
    FedWatcher(FedWatcher const &)            = delete;
    FedWatcher &operator=(FedWatcher const &) = delete;
    static void
    cb(struct ev_loop *, ev_timer *w, int) {
        auto *self = static_cast<FedWatcher *>(w->data);
        async::defer([self] {
            self->stage.store(1);
            async::defer([self] { self->stage.store(2); });
        });
    }
};

} // namespace

TEST_F(CallbackDispatchTest, DeferFromWithinDeferWaitsForTheNextTurn) {
    // One public `run()` call is one turn, and a defer queued by a deferred callback lands on the
    // NEXT one. Drive the PUBLIC `listener::run(EVRUN_NOWAIT)`, from the two places a watcher's
    // handler runs inside it: the loop's iteration (a timer), and the loop's ENTRY (a fed watcher,
    // invoked before the iteration). The nested defer ran in the call that ran its parent both ways
    // -- after the loop returned, in `run()`'s own drain, and in the iteration after an entry drain,
    // through the in-loop drain's zero-delay re-arm (Huly QB-448). This test drove the raw loop until
    // then, which skips `run()`'s drain, so it could not see either.
    {
        std::atomic<int> stage{0};
        async::callback(
            [&] {
                async::defer([&] {
                    stage.store(1);
                    async::defer([&] { stage.store(2); });
                });
            },
            1ms);
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (stage.load() == 0 && std::chrono::steady_clock::now() < deadline)
            async::listener::current.run(EVRUN_NOWAIT);
        ASSERT_EQ(stage.load(), 1) << "the run() call that ran the deferred callback also ran the defer it queued: one public call "
                                      "advanced two generations";
        while (stage.load() != 2 && std::chrono::steady_clock::now() < deadline)
            async::listener::current.run(EVRUN_NOWAIT);
        EXPECT_EQ(stage.load(), 2) << "the nested defer never ran on a later turn";
    }
    {
        FedWatcher fed;
        auto      *loop = static_cast<struct ev_loop *>(async::listener::current.loop());
        ev_feed_event(loop, &fed.w, EV_CUSTOM);
        async::listener::current.run(EVRUN_NOWAIT);
        ASSERT_EQ(fed.stage.load(), 1) << "a handler run on entry to the loop: the run() call that ran its deferred callback also ran "
                                          "the defer that callback queued";
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (fed.stage.load() != 2 && std::chrono::steady_clock::now() < deadline)
            async::listener::current.run(EVRUN_NOWAIT);
        EXPECT_EQ(fed.stage.load(), 2) << "the nested defer never ran on a later turn";
    }
}

// Regression: the deferred queue used to be drained ONLY after `_loop.run()` returned.
// A blocking `async::run()` -- the documented standalone main loop ("run forever") --
// never returns while any watcher is active, so a defer() posted from a handler was
// starved indefinitely. That is reachable from framework code on a public API path:
// tcp::connector::deliver_failure_deferred() (a synchronously-failing connect) and the
// qbm-http/1.1 reconnect both defer. The queue must now also be serviced from INSIDE the
// loop, at the tail of the current turn.
//
// Observable contract: with a long-lived watcher keeping the loop parked, the deferred
// callback must run BEFORE a later real timer -- not after run() finally returns. The
// watchdog timer always breaks the loop, so this test fails loudly instead of hanging.
TEST_F(CallbackDispatchTest, DeferIsDrainedFromInsideABlockingRun) {
    std::vector<int> order; // 1 = deferred callback, 2 = watchdog timer

    async::callback([] {}, 1h); // a never-firing watcher keeps ev_run parked
    async::callback(
        [&order] {
            order.push_back(2);
            async::break_parent(); // guarantees run() returns even if the defer starves
        },
        200ms);
    async::defer([&order] { order.push_back(1); });

    async::run(); // blocking run — the documented standalone loop

    EXPECT_EQ(order, (std::vector<int>{1, 2})) << "defer() must be drained inside the blocking run, not only after it returns";
}

// The other half of the blocking contract (Huly QB-448): under a blocking run the in-loop drain
// serves the queue, and a defer queued by a deferred callback is re-armed for the loop's next
// iteration. A blocking call that returns before that re-arm fires (EVRUN_ONCE) leaves it to the next
// call -- its own drain after the loop does not take it -- and a non-blocking call then runs it: the
// re-arm fires there, the hook stands down (a non-blocking turn drains at its tail), the tail drain
// takes it.
TEST_F(CallbackDispatchTest, ABlockingTurnLeavesANestedDeferToTheNextCall) {
    std::atomic<int> stage{0};
    async::callback(
        [&] {
            async::defer([&] {
                stage.store(1);
                async::defer([&] { stage.store(2); });
            });
        },
        1ms);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (stage.load() == 0 && std::chrono::steady_clock::now() < deadline)
        async::listener::current.run(EVRUN_ONCE); // blocks until the timer fires
    ASSERT_EQ(stage.load(), 1) << "the blocking run() call that ran the deferred callback also ran the defer it queued";
    EXPECT_TRUE(async::listener::current.has_deferred()) << "the nested defer was lost";
    while (stage.load() != 2 && std::chrono::steady_clock::now() < deadline)
        async::listener::current.run(EVRUN_NOWAIT);
    EXPECT_EQ(stage.load(), 2) << "the nested defer never ran on a later call";
}

TEST_F(CallbackDispatchTest, PendingDeferIsDroppedOnListenerClear) {
    // Teardown drops pending deferred callbacks WITHOUT running them; each captured
    // shared_ptr is released (the std::function destructor runs), so `ran` stays false
    // and the captured target frees — a strong capture keeps its target alive exactly
    // until fire-or-drop, leak-free.
    auto               alive = std::make_shared<int>(0);
    std::weak_ptr<int> weak  = alive;
    bool               ran   = false;
    async::defer([alive, &ran]() { ran = true; });
    alive.reset(); // the deferred callback now holds the only strong ref
    EXPECT_FALSE(weak.expired()) << "capture must keep the target alive until fire-or-drop";
    async::listener::current.clear(); // teardown drops the queue
    EXPECT_FALSE(ran) << "a dropped defer must NOT run at teardown";
    EXPECT_TRUE(weak.expired()) << "dropping the defer must release its captured state";
}
