/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/coroutine/scope-structured-concurrency.cpp
 * @brief `qb::io::async::coroutine_scope` structured concurrency — spawn/join/cancel + parallel helpers.
 *
 * Covers the scope family (`coroutine_scope`, `joining_scope`, `cancelling_scope`,
 * `detaching_scope`) and the structured-concurrency helpers built on it: `spawn`, `join_all`,
 * `join_any`, `join_all_for(timeout)`, `active_count`/`total_count`/`empty`/`prune_completed`,
 * `cancel_all`/`cancel_token`, plus `capture_result`, `parallel(...)`, `parallel_map(...)`,
 * `with_scope`, and `repeat_while`.
 *
 * Restructured over the original test-coroutine-scope.cpp:
 *   - the file-scope `QB_DEBUG_SCOPE 1` define and the per-test `TLOG`/`fprintf` stderr
 *     instrumentation (shipped in a passing test, now that the dangling-frame bug it
 *     diagnosed is fixed) are stripped entirely;
 *   - a real progress guard (a `done` flag asserted AFTER the pump) is added to every test
 *     that puts `EXPECT_*` inside the coroutine body — `JoinAny`, `JoinAllTimeout`, `RAIIJoin`,
 *     `PruneCompleted` could previously pass vacuously if the body never ran;
 *   - the four boilerplate fixtures are collapsed into one `ScopeStructuredConcurrency` base;
 *   - every test gates on a real flag through `qb::io::test::pump_until` instead of a blind
 *     `run_for(Nms)`; the file-local `main()` is removed (shared gtest_main).
 */

#include <atomic>
#include <numeric>
#include <optional>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async/coroutine.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/coroutine_reclaim_support.h"

using namespace qb::io::async;
using namespace std::chrono_literals;
using qb::io::test::pump_until;
using qb::io::test::reclaim_fast_winner;
using qb::io::test::run_reclaim_driver;

namespace {

class ScopeStructuredConcurrency : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }
    void
    TearDown() override {
        if (qb::io::async::listener::current.has_coro_scheduler()) {
            qb::io::async::run_for(5ms);
            qb::io::async::listener::current.reset_coro_scheduler();
        }
        qb::io::async::listener::current.clear();
    }
};

// Free-function workers (parameters live in the coroutine frame by value — no dangling).
task<void>
sleep_worker(std::chrono::milliseconds ms) {
    co_await sleep(ms);
}

task<void>
join_all_waiter(coroutine_scope *scope, int *counter, std::atomic<int> *parked) {
    parked->fetch_add(1);
    co_await scope->join_all();
    ++(*counter);
}

// Throws cancelled_error from a token UNRELATED to the scope (never the scope's own token).
// run_wrapped must surface this as a genuine task failure (scope.cancel_token() stays clean),
// exercising the "external cancelled_error" branch in run_wrapped().
task<void>
foreign_cancel_worker(cancellation_token foreign) {
    foreign.cancel();
    foreign.throw_if_cancelled(); // throws cancelled_error from a token the scope does not own
    co_return;                    // unreached
}

// Free-function inner ops for make_cancellable<void> tests. Parameters (the flag pointer) live
// BY VALUE in the coroutine frame — never a captured reference in an immediately-invoked lambda,
// which would dangle across the suspension point (task.h note #2).
task<void>
long_sleep_then_set(std::chrono::milliseconds ms, std::atomic<bool> *completed) {
    co_await sleep(ms);
    completed->store(true);
}

task<void>
short_sleep_then_throw(std::chrono::milliseconds ms) {
    co_await sleep(ms);
    throw std::runtime_error("inner void boom");
}

// A gate a worker waits on until the case opens it (`try_send`): a fact the case makes, never a duration, decides when
// that worker ends -- two sleeps armed in one drain end in either order when the loop stalls between their arms.
using gate = std::shared_ptr<channel<int>>;

gate
make_gate() {
    return std::make_shared<channel<int>>(1);
}

// Counts itself in `parked`, then waits on `wait` and ends. Parameters by value in the frame.
task<void>
gated_worker(gate wait, std::atomic<int> *parked) {
    parked->fetch_add(1);
    co_await wait->recv();
}

// As gated_worker, then records `tag` in `order` as it ends.
task<void>
gated_ordered_worker(gate wait, std::atomic<int> *parked, std::vector<int> *order, int tag) {
    parked->fetch_add(1);
    co_await wait->recv();
    order->push_back(tag);
}

// Tells `parked` it is about to wait, then waits for `ms` -- longer than any run of the case lasts: only a cancellation
// ends it --, then sets `completed`.
task<void>
told_long_sleep_then_set(gate parked, std::chrono::milliseconds ms, std::atomic<bool> *completed) {
    (void) parked->try_send(1);
    co_await sleep(ms);
    completed->store(true);
}

// Cancels `token` once `parked` says the operation it controls waits: a cancellation known to land mid-flight.
task<void>
cancel_once_parked(gate parked, cancellation_token token) {
    co_await parked->recv();
    token.cancel();
}

// A timeout no run of the case reaches: what ends the wait is a fact the case makes.
constexpr std::chrono::milliseconds never_within_the_case = std::chrono::hours{1};

} // namespace

// =============================================================================
// spawn / join_all
// =============================================================================

TEST_F(ScopeStructuredConcurrency, SpawnAndJoinAll) {
    std::atomic<int>  counter{0};
    std::atomic<bool> done{false};

    auto worker = [&counter]() -> task<void> {
        co_await sleep(20ms);
        counter.fetch_add(1);
    };

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(worker());
        scope.spawn(worker());
        scope.spawn(worker());

        co_await sleep(1ms); // let workers schedule
        EXPECT_EQ(scope.total_count(), 3u);

        co_await scope.join_all();
        EXPECT_EQ(scope.active_count(), 0u);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_all coordinator never finished";
    EXPECT_EQ(counter.load(), 3);
}

// Regression: a worker that throws an UNCAUGHT exception must (1) not wedge join_all (every
// sibling still drains, active_count reaches 0), and (2) surface the failure to the awaiting
// join_all() as a rethrow — never a silent swallow nor a hang. Pins the coroutine_scope
// failure-propagation contract under structured concurrency.
TEST_F(ScopeStructuredConcurrency, JoinAllRethrowsWorkerExceptionWithoutHanging) {
    std::atomic<bool> done{false};
    std::atomic<bool> rethrew{false};
    std::atomic<int>  sibling_ran{0};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([]() -> task<void> {
            co_await sleep(5ms);
            throw std::runtime_error("worker boom");
        });
        scope.spawn([&sibling_ran]() -> task<void> {
            co_await sleep(10ms);
            sibling_ran.fetch_add(1); // must still complete despite the sibling throwing
        });
        try {
            co_await scope.join_all();
        } catch (const std::runtime_error &) {
            rethrew.store(true);
        }
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_all hung on a throwing worker (coroutine_scope failure-propagation deadlock)";
    EXPECT_EQ(sibling_ran.load(), 1) << "a sibling worker must still drain when another throws";
    EXPECT_TRUE(rethrew.load()) << "join_all must rethrow the worker's uncaught exception";
}

// Index 0 ends first because its gate alone is opened; index 1's is opened once join_any() answered.
TEST_F(ScopeStructuredConcurrency, JoinAnyReturnsFirstCompletedIndex) {
    const gate          first = make_gate(), second = make_gate();
    std::atomic<int>    parked{0};
    std::atomic<bool>   done{false};
    std::atomic<size_t> index{99};

    coro_scheduler().spawn([&, first, second]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(first, &parked));  // index 0
        scope.spawn(gated_worker(second, &parked)); // index 1

        index.store(co_await scope.join_any());
        (void) second->try_send(1);
        co_await scope.join_all();
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 2; })) << "the two workers never parked on their gates";
    ASSERT_TRUE(first->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_any coordinator never finished";
    EXPECT_EQ(index.load(), 0u) << "index 0 completed first";
}

// The worker cannot end before join_all_for() answers: its gate is opened after.
TEST_F(ScopeStructuredConcurrency, JoinAllForReturnsFalseOnTimeout) {
    const gate        held = make_gate();
    std::atomic<int>  parked{0};
    std::atomic<bool> done{false};
    std::atomic<bool> completed{true};

    coro_scheduler().spawn([&, held]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(held, &parked));
        completed.store(co_await scope.join_all_for(50ms));
        (void) held->try_send(1);
        co_await scope.join_all();
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_all_for timeout coordinator never finished";
    EXPECT_FALSE(completed.load()) << "join_all_for must return false when the worker outlives the timeout";
}

// Both workers end on gates the case opens once they wait; the timeout is one no run of the case reaches.
TEST_F(ScopeStructuredConcurrency, JoinAllForReturnsTrueOnCompletion) {
    const gate        open = make_gate(), also_open = make_gate();
    std::atomic<int>  parked{0};
    std::atomic<bool> done{false};
    std::atomic<bool> completed{false};

    coro_scheduler().spawn([&, open, also_open]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(open, &parked));
        scope.spawn(gated_worker(also_open, &parked));
        completed.store(co_await scope.join_all_for(never_within_the_case));
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 2; })) << "the two workers never parked on their gates";
    ASSERT_TRUE(open->try_send(1));
    ASSERT_TRUE(also_open->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_all_for success coordinator never finished";
    EXPECT_TRUE(completed.load());
}

// The count is read once one task is KNOWN to have ended -- join_any() answers it, woken by that task's completion -- and
// the other KNOWN not to: its gate is opened after the read. A 10 ms sleep raced a 50 ms one here: the Windows gate
// read 2, as a stall planted between the two arms of one drain makes it read here.
TEST_F(ScopeStructuredConcurrency, ActiveCountDecrementsMidFlight) {
    const gate          slow = make_gate(), fast = make_gate();
    std::atomic<int>    parked{0};
    std::atomic<size_t> active_at_start{0};
    std::atomic<size_t> ended_first{99};
    std::atomic<size_t> active_after_one{0};
    std::atomic<bool>   done{false};

    coro_scheduler().spawn([&, slow, fast]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(slow, &parked)); // index 0
        scope.spawn(gated_worker(fast, &parked)); // index 1
        active_at_start.store(scope.active_count());

        ended_first.store(co_await scope.join_any()); // index 1: its gate alone is open
        active_after_one.store(scope.active_count());

        (void) slow->try_send(1);
        co_await scope.join_all();
        EXPECT_EQ(scope.active_count(), 0u);
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 2; })) << "the two workers never parked on their gates";
    ASSERT_TRUE(fast->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "active-count coordinator never finished";
    EXPECT_EQ(active_at_start.load(), 2u);
    EXPECT_EQ(ended_first.load(), 1u) << "the task whose gate was opened ended first";
    EXPECT_EQ(active_after_one.load(), 1u) << "active_count must drop as a task completes";
}

TEST_F(ScopeStructuredConcurrency, RethrowIfErrorPropagatesFirstException) {
    std::atomic<bool> caught{false};
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([]() -> task<void> {
            throw std::runtime_error("task failed");
            co_return;
        });
        (void) co_await scope.join_any(); // the task ended: its failure is recorded, whatever the loop's pace
        try {
            scope.rethrow_if_error();
        } catch (const std::runtime_error &e) {
            EXPECT_STREQ(e.what(), "task failed");
            caught.store(true);
        }
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "rethrow_if_error coordinator never finished";
    EXPECT_TRUE(caught.load());
}

TEST_F(ScopeStructuredConcurrency, CancelAllStopsCooperativeWorker) {
    // A scope worker loops on cancellable_sleep against the scope's own token. cancel_all()
    // signals that token; the next cancellable_sleep throws cancelled_error, the worker
    // unwinds early (never reaching its completion line), and the scope drains.
    // The cancellation is made once the worker is KNOWN to wait at its stop point (it says so first), and its wait is one
    // no run of the case outlasts: 50 ms raced a hundred 10 ms sleeps here.
    auto              worker_completed = std::make_shared<std::atomic<bool>>(false);
    auto              worker_cancelled = std::make_shared<std::atomic<bool>>(false);
    const gate        parked           = make_gate();
    std::atomic<bool> done{false};

    coro_scheduler().spawn([worker_completed, worker_cancelled, parked, &done]() -> task<void> {
        coroutine_scope scope; // default policy: cancel_all
        auto            tok = scope.cancel_token();

        scope.spawn([worker_completed, worker_cancelled, parked, tok]() -> task<void> {
            try {
                (void) parked->try_send(1);
                co_await cancellable_sleep(never_within_the_case, tok);
                worker_completed->store(true); // only reached if never cancelled
            } catch (const cancelled_error &) {
                worker_cancelled->store(true); // the cooperative stop point
            }
        });

        co_await parked->recv();
        scope.cancel_all();
        co_await scope.join_all(); // the worker has unwound; the scope drains
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "cancel_all coordinator never finished";
    EXPECT_FALSE(worker_completed->load()) << "the cancelled worker must not reach completion";
    EXPECT_TRUE(worker_cancelled->load()) << "the worker must stop cooperatively via cancelled_error";
}

TEST_F(ScopeStructuredConcurrency, CancelAllJoinAllAbsorbsUncaughtWorkerCancellation) {
    // Robustness: a worker that lets cancelled_error PROPAGATE (no try/catch) after the
    // scope's own cancel_all() must not make join_all() rethrow that cancellation. The
    // cancellation was the coordinator's own request; surfacing it as a join_all error
    // would force every cancel_all()+join_all() site to wrap join_all in a try/catch
    // just to swallow its own signal — and an unwrapped coordinator would die on the
    // rethrow before its post-join line, which from the outside reads as a hung join_all
    // (the original symptom this guards against). The CancelAllStopsCooperativeWorker
    // test above only avoided it by having the worker swallow cancelled_error itself.
    // As above: cancelled once the worker is known to wait, a wait no run of the case outlasts.
    auto              worker_completed = std::make_shared<std::atomic<bool>>(false);
    const gate        parked           = make_gate();
    std::atomic<bool> joined_cleanly{false};
    std::atomic<bool> join_threw{false};
    std::atomic<bool> done{false};

    coro_scheduler().spawn([worker_completed, parked, &joined_cleanly, &join_threw, &done]() -> task<void> {
        coroutine_scope scope; // default policy: cancel_all
        auto            tok = scope.cancel_token();

        // No try/catch: cancelled_error escapes the worker body entirely.
        scope.spawn([worker_completed, parked, tok]() -> task<void> {
            (void) parked->try_send(1);
            co_await cancellable_sleep(never_within_the_case, tok);
            worker_completed->store(true); // only reached if never cancelled
        });

        co_await parked->recv();
        scope.cancel_all();
        try {
            co_await scope.join_all(); // must drain cleanly, NOT rethrow our own cancellation
            joined_cleanly.store(true);
        } catch (...) {
            join_threw.store(true);
        }
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "uncaught-cancellation coordinator never finished";
    EXPECT_TRUE(joined_cleanly.load()) << "join_all must drain cleanly after the scope's own cancellation";
    EXPECT_FALSE(join_threw.load()) << "join_all must not rethrow the scope's own cancelled_error";
    EXPECT_FALSE(worker_completed->load()) << "the cancelled worker must not reach completion";
}

// =============================================================================
// joining_scope / edge cases
// =============================================================================

TEST_F(ScopeStructuredConcurrency, JoiningScopeJoinsOnDestruction) {
    std::atomic<int> counter{0};

    auto worker = [&counter]() -> task<void> {
        co_await sleep(30ms);
        counter.fetch_add(1);
    };

    coro_scheduler().spawn([&]() -> task<void> {
        {
            joining_scope scope;
            scope.spawn(worker());
            scope.spawn(worker());
            co_await scope.join_all(); // joining_scope is best-effort; join explicitly so the
                                       // destruction-join is exercised with no live tasks left
        }
    });

    EXPECT_TRUE(pump_until([&] { return counter.load() == 2; })) << "joining_scope workers never completed";
}

TEST_F(ScopeStructuredConcurrency, EmptyScopeJoinsImmediately) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        EXPECT_TRUE(scope.empty());
        co_await scope.join_all(); // nothing spawned -> immediate
        EXPECT_TRUE(scope.empty());
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "empty-scope join_all never returned";
}

TEST_F(ScopeStructuredConcurrency, PruneCompletedRemovesFinishedEntries) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([]() -> task<void> { co_await sleep(10ms); });
        scope.spawn([]() -> task<void> { co_await sleep(10ms); });

        co_await scope.join_all();
        EXPECT_EQ(scope.active_count(), 0u);
        EXPECT_EQ(scope.total_count(), 2u);

        scope.prune_completed();
        EXPECT_EQ(scope.total_count(), 0u);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "prune_completed coordinator never finished";
}

// =============================================================================
// parallel_map
// =============================================================================

TEST_F(ScopeStructuredConcurrency, ParallelMapTransformsAllItems) {
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        std::vector<int> items   = {1, 2, 3, 4, 5};
        auto             results = co_await parallel_map(items, [](int v) -> task<int> {
            co_await sleep(10ms);
            co_return v *v;
        });
        EXPECT_EQ(results.size(), 5u);
        int sum = 0;
        for (int r : results)
            sum += r;
        EXPECT_EQ(sum, 1 + 4 + 9 + 16 + 25);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "parallel_map coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, ParallelMapHonorsConcurrencyLimit) {
    std::atomic<int>  violations{0};
    std::atomic<int>  active{0};
    std::atomic<bool> done{false};
    constexpr int     N   = 12;
    constexpr int     MAX = 3;

    coro_scheduler().spawn([&]() -> task<void> {
        std::vector<int> items(N);
        std::iota(items.begin(), items.end(), 0);

        auto results = co_await parallel_map(
            items,
            [&](int v) -> task<int> {
                int cur = ++active;
                if (cur > MAX)
                    ++violations;
                co_await sleep(30ms); // hold the slot long enough
                --active;
                co_return v;
            },
            MAX);

        EXPECT_EQ(static_cast<int>(results.size()), N);
        EXPECT_EQ(violations.load(), 0) << "the semaphore must cap concurrency at " << MAX;
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); }, 4000ms)) << "parallel_map concurrency-limit coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, ParallelMapLargeInput) {
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        constexpr int    N = 50;
        std::vector<int> items(N);
        std::iota(items.begin(), items.end(), 0);

        auto results = co_await parallel_map(items, [](int v) -> task<int> { co_return v * 2; }, 10);
        EXPECT_EQ(static_cast<int>(results.size()), N);
        int sum = 0;
        for (int r : results)
            sum += r;
        EXPECT_EQ(sum, N * (N - 1)); // 2 * (0+..+49)
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "parallel_map large-input coordinator never finished";
}

// =============================================================================
// Event-driven join (no polling)
// =============================================================================

TEST_F(ScopeStructuredConcurrency, JoinAllWakesImmediatelyWhenEmpty) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        co_await scope.join_all(); // nothing spawned -> immediate
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "empty join_all never woke";
}

// The completion order is the case's: the second worker's gate opened first, the first's once the second has ended --
// not two sleeps, whose order is the loop's deadline heap's (invariant I1, shared/coroutine_test_support.h, held by the
// timer cases). join_all() resumes once both have ended, in the order they ended.
TEST_F(ScopeStructuredConcurrency, JoinAllResumesInCompletionOrder) {
    const gate        one = make_gate(), two = make_gate();
    std::atomic<int>  parked{0};
    std::atomic<bool> done{false};
    std::vector<int>  order;

    coro_scheduler().spawn([&, one, two]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_ordered_worker(one, &parked, &order, 1));
        scope.spawn(gated_ordered_worker(two, &parked, &order, 2));
        co_await scope.join_all();
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 2; })) << "the two workers never parked on their gates";
    ASSERT_TRUE(two->try_send(1));
    ASSERT_TRUE(pump_until([&] { return order.size() == 1; })) << "the second worker never ended";
    EXPECT_FALSE(done.load()) << "join_all resumed with a task still running";
    ASSERT_TRUE(one->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "ordered join_all coordinator never finished";
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], 2) << "the task whose gate opened first ends first";
    EXPECT_EQ(order[1], 1);
}

// Index 1 wins because its gate alone is opened while join_any() waits; index 0's is opened after the answer.
TEST_F(ScopeStructuredConcurrency, JoinAnyEventDrivenReturnsFasterIndex) {
    const gate          later = make_gate(), sooner = make_gate();
    std::atomic<int>    parked{0};
    std::atomic<bool>   done{false};
    std::atomic<size_t> winner_idx{99};

    coro_scheduler().spawn([&, later, sooner]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(later, &parked));  // index 0
        scope.spawn(gated_worker(sooner, &parked)); // index 1
        winner_idx.store(co_await scope.join_any());
        (void) later->try_send(1);
        co_await scope.join_all();
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 2; })) << "the two workers never parked on their gates";
    ASSERT_TRUE(sooner->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_any event-driven coordinator never finished";
    EXPECT_EQ(winner_idx.load(), 1u) << "the task whose gate opened (index 1) wins";
}

// join_any() answers the task that completed FIRST, not the lowest index among the completed ones.
// Its caller is woken through the ready queue, so a task that finishes between that wake and the
// caller's resume is completed too by the time it looks: a loaded loop runs two expired timers in
// one pass, and the test above answered its 50 ms worker -- the Windows gate's debug suite, and 4
// runs in 48 under injected stalls (Huly QB-1217). Two gates opened 1 then 0 land both completions
// before the resume, with no timer.
TEST_F(ScopeStructuredConcurrency, JoinAnyAnswersTheFirstCompletionWhenSeveralPrecedeTheResume) {
    auto                gate0 = std::make_shared<channel<int>>(1);
    auto                gate1 = std::make_shared<channel<int>>(1);
    std::atomic<int>    parked{0};
    std::atomic<bool>   done{false};
    std::atomic<size_t> winner_idx{99};

    coro_scheduler().spawn([&, gate0, gate1]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([&parked, gate0]() -> task<void> {
            parked.fetch_add(1);
            co_await gate0->recv();
        }); // index 0
        scope.spawn([&parked, gate1]() -> task<void> {
            parked.fetch_add(1);
            co_await gate1->recv();
        }); // index 1
        winner_idx.store(co_await scope.join_any());
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 2; })) << "the two workers never parked on their gates";
    ASSERT_FALSE(done.load()) << "join_any answered before any worker completed";
    ASSERT_TRUE(gate1->try_send(1));
    ASSERT_TRUE(gate0->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_any coordinator never finished";
    EXPECT_EQ(winner_idx.load(), 1u) << "index 1 completed first; index 0 completed before the caller resumed";
}

// The worker ends once both waiters wait (its gate opened then); the scope lives until the case saw both woken -- a
// 20 ms worker raced the coordinator's 100 ms here.
TEST_F(ScopeStructuredConcurrency, MultipleConcurrentJoinAllWaiters) {
    const gate        work = make_gate(), release = make_gate();
    std::atomic<int>  parked{0};
    int               woken = 0;
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&, work, release]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(work, &parked));
        coro_scheduler().spawn(join_all_waiter(&scope, &woken, &parked));
        coro_scheduler().spawn(join_all_waiter(&scope, &woken, &parked));
        co_await release->recv();
        done.store(true);
    });

    ASSERT_TRUE(pump_until([&] { return parked.load() == 3; })) << "the worker and the two waiters never parked";
    EXPECT_EQ(woken, 0) << "a join_all waiter woke with the worker still running";
    ASSERT_TRUE(work->try_send(1));
    EXPECT_TRUE(pump_until([&] { return woken == 2; })) << "both join_all waiters must wake when the scope drains";
    ASSERT_TRUE(release->try_send(1));
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "multi-waiter coordinator never finished";
}

// =============================================================================
// Scope policies + parallel / capture_result / with_scope / repeat_while
// =============================================================================

TEST_F(ScopeStructuredConcurrency, CancellingScopePolicyJoinsAfterCancel) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        cancelling_scope scope;
        scope.spawn(sleep_worker(10ms));
        scope.spawn(sleep_worker(10ms));
        EXPECT_EQ(scope.active_count(), 2u);
        scope.cancel_all();
        co_await scope.join_all();
        EXPECT_EQ(scope.active_count(), 0u);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "cancelling-scope coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, DetachingScopeDefaultConstructorIsEmpty) {
    detaching_scope scope;
    EXPECT_EQ(scope.active_count(), 0u);
    EXPECT_TRUE(scope.empty());
}

TEST_F(ScopeStructuredConcurrency, CancelTokenAccessorReflectsCancelAll) {
    coroutine_scope scope;
    auto            token = scope.cancel_token();
    EXPECT_FALSE(token.is_cancelled());
    scope.cancel_all();
    EXPECT_TRUE(token.is_cancelled());
}

TEST_F(ScopeStructuredConcurrency, CaptureResultStoresTaskResult) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        std::optional<int> result;
        coroutine_scope    scope;
        scope.spawn(capture_result(
            []() -> task<int> {
                co_await sleep(10ms);
                co_return 42;
            }(),
            result));
        co_await scope.join_all();
        EXPECT_TRUE(result.has_value());
        if (result.has_value()) {
            EXPECT_EQ(*result, 42);
        }
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "capture_result coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, ParallelVariadicReturnsTuple) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        auto [a, b, c] = co_await parallel(
            []() -> task<int> {
                co_await sleep(10ms);
                co_return 1;
            }(),
            []() -> task<int> {
                co_await sleep(10ms);
                co_return 2;
            }(),
            []() -> task<int> {
                co_await sleep(10ms);
                co_return 3;
            }());
        EXPECT_EQ(a, 1);
        EXPECT_EQ(b, 2);
        EXPECT_EQ(c, 3);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "parallel coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, WithScopeHelperReturnsValue) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        auto result = co_await with_scope([](coroutine_scope &) -> task<int> { co_return 42; });
        EXPECT_EQ(result, 42);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "with_scope coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, RepeatWhileStopsOnPredicate) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        int iterations = 0;
        co_await repeat_while(
            [&]() -> task<void> {
                ++iterations;
                co_await sleep(5ms);
            },
            [&]() { return iterations < 5; });
        EXPECT_EQ(iterations, 5);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "repeat_while (predicate) coordinator never finished";
}

TEST_F(ScopeStructuredConcurrency, RepeatWhileStopsOnCancelToken) {
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&]() -> task<void> {
        int                iterations = 0;
        cancellation_token token;
        token.cancel();
        co_await repeat_while(
            [&]() -> task<void> {
                ++iterations;
                co_return;
            },
            [&]() { return iterations < 10; }, token);
        EXPECT_EQ(iterations, 0);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "repeat_while (cancel) coordinator never finished";
}

// The counts are read once one worker is KNOWN to have ended -- join_any() answers it -- and the other KNOWN not to:
// its gate is opened after the read.
TEST_F(ScopeStructuredConcurrency, TotalCountVsActiveCount) {
    const gate        ends = make_gate(), stays = make_gate();
    std::atomic<int>  parked{0};
    std::atomic<bool> done{false};
    coro_scheduler().spawn([&, ends, stays]() -> task<void> {
        coroutine_scope scope;
        scope.spawn(gated_worker(ends, &parked));
        scope.spawn(gated_worker(stays, &parked));
        EXPECT_EQ(scope.total_count(), 2u);
        EXPECT_EQ(scope.active_count(), 2u);
        (void) ends->try_send(1);
        (void) co_await scope.join_any();
        EXPECT_EQ(scope.total_count(), 2u) << "total_count counts every spawned task, completed or not";
        EXPECT_EQ(scope.active_count(), 1u) << "active_count counts the tasks that have not ended";
        scope.cancel_all();
        (void) stays->try_send(1);
        co_await scope.join_all();
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "total-vs-active coordinator never finished";
}

// =============================================================================
// run_wrapped: external (unrelated-token) cancelled_error is a real failure
// =============================================================================

// A worker that throws cancelled_error from a token the scope does NOT own must be recorded
// as a genuine failure: the scope's own token stays uncancelled, so run_wrapped() takes its
// `else` branch (records first_error) and join_all() rethrows. This is the complement of
// CancelAllJoinAllAbsorbsUncaughtWorkerCancellation (which proves the SELF-cancel absorb path).
TEST_F(ScopeStructuredConcurrency, ForeignCancelledErrorIsSurfacedAsFailure) {
    std::atomic<bool> done{false};
    std::atomic<bool> join_rethrew{false};
    std::atomic<bool> scope_token_clean{false};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope    scope; // default cancel_all; its own token is never cancelled here
        cancellation_token foreign;
        scope.spawn(foreign_cancel_worker(foreign));
        try {
            co_await scope.join_all();
        } catch (const cancelled_error &) {
            join_rethrew.store(true);
        }
        // The scope's own token must NOT have been touched by the foreign cancellation.
        scope_token_clean.store(!scope.cancel_token().is_cancelled());
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "foreign-cancel coordinator never finished";
    EXPECT_TRUE(join_rethrew.load()) << "an unrelated-token cancelled_error must surface as a join_all failure";
    EXPECT_TRUE(scope_token_clean.load()) << "the foreign cancellation must not have cancelled the scope's own token";
}

// =============================================================================
// make_cancellable<void>: cancel mid-flight + inner-exception propagation
// =============================================================================

// make_cancellable<void>(throw_on_cancel=true): cancel the controlling token while the inner
// op is parked in a sleep. The void awaiter's on_cancel hook must fire — tearing down the
// detached runner + inner task — and resume the waiter, whose await_resume() then throws
// cancelled_error. Drives the uncovered void-specialization cancel path (await_suspend hook
// body) and the await_resume cancelled-throw branch.
TEST_F(ScopeStructuredConcurrency, MakeCancellableVoidThrowsOnMidFlightCancel) {
    std::atomic<bool> done{false};
    std::atomic<bool> threw_cancelled{false};
    std::atomic<bool> inner_completed{false};

    const gate parked = make_gate();
    coro_scheduler().spawn([&, parked]() -> task<void> {
        cancellation_token token;

        // Cancel the token once the inner op says it parks on its sleep, one no run of the case outlasts (free-function
        // driver — gate and token copied by value into its frame, no dangling closure): 20 ms raced 500 ms here.
        coro_scheduler().spawn(cancel_once_parked(parked, token));

        try {
            // Inner op is a free function whose flag pointer lives by value in its frame.
            co_await make_cancellable(told_long_sleep_then_set(parked, never_within_the_case, &inner_completed), token,
                                      /*throw_on_cancel=*/true);
        } catch (const cancelled_error &) {
            threw_cancelled.store(true);
        }
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "make_cancellable<void> cancel coordinator never finished";
    EXPECT_TRUE(threw_cancelled.load()) << "make_cancellable<void> must throw cancelled_error on mid-flight cancel";
    EXPECT_FALSE(inner_completed.load()) << "the cancelled inner op must not reach completion";
}

// make_cancellable<void> with throw_on_cancel=false and NO cancellation: the inner op throws
// its own exception. task_runner must capture it into shared_state::error and await_resume must
// rethrow it (void overload). Drives task_runner's catch (552-553) and await_resume rethrow
// (542-543) for the void specialization.
TEST_F(ScopeStructuredConcurrency, MakeCancellableVoidPropagatesInnerException) {
    std::atomic<bool> done{false};
    std::atomic<bool> got_inner_error{false};

    coro_scheduler().spawn([&]() -> task<void> {
        cancellation_token token; // never cancelled
        try {
            co_await make_cancellable(short_sleep_then_throw(5ms), token,
                                      /*throw_on_cancel=*/false);
        } catch (const std::runtime_error &e) {
            EXPECT_STREQ(e.what(), "inner void boom");
            got_inner_error.store(true);
        }
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "make_cancellable<void> inner-exception coordinator never finished";
    EXPECT_TRUE(got_inner_error.load()) << "make_cancellable<void> must rethrow the inner task's exception";
}

// make_cancellable<void> normal completion (no cancel, no throw): the inner op completes, the
// awaiter resumes via task_runner's done path, and await_resume returns without error. Exercises
// the void task_runner success path and the await_resume clean exit.
TEST_F(ScopeStructuredConcurrency, MakeCancellableVoidCompletesNormally) {
    std::atomic<bool> done{false};
    std::atomic<bool> inner_ran{false};

    coro_scheduler().spawn([&]() -> task<void> {
        cancellation_token token;
        co_await make_cancellable(long_sleep_then_set(5ms, &inner_ran), token,
                                  /*throw_on_cancel=*/true);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "make_cancellable<void> normal coordinator never finished";
    EXPECT_TRUE(inner_ran.load()) << "the inner op must run to completion when never cancelled";
}

// =============================================================================
// Scope move-assignment + join_all policy destruction warning
// =============================================================================

// Move-assignment must transfer impl/token/policy so the moved-into scope drives the workers
// and the moved-from scope is inert. Drives coroutine_scope::operator=(coroutine_scope&&).
TEST_F(ScopeStructuredConcurrency, MoveAssignedScopeOwnsTheTasks) {
    std::atomic<int>  counter{0};
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope src;
        src.spawn([&counter]() -> task<void> {
            co_await sleep(10ms);
            counter.fetch_add(1);
        });
        EXPECT_EQ(src.active_count(), 1u);

        coroutine_scope dst;  // its own (different) impl
        dst = std::move(src); // move-assign: dst now owns src's task + token + policy
        EXPECT_EQ(dst.active_count(), 1u) << "the moved-into scope must own the spawned task";

        co_await dst.join_all(); // the moved-into scope drains the worker
        EXPECT_EQ(dst.active_count(), 0u);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "move-assign coordinator never finished";
    EXPECT_EQ(counter.load(), 1) << "the worker carried by move-assign must still run";
}

// A join_all-policy scope (joining_scope) destroyed while tasks are still active hits the
// best-effort destructor branch (and, in debug builds, emits the active-tasks warning to
// stderr). The tasks keep running via the shared scope_impl; we join them through the scope's
// own token afterwards to drain the loop cleanly. Drives ~coroutine_scope's join_all case.
//
// The warning is a synchronous write to stderr on the loop thread, and the coordinator emits it
// on its first resume, before its own sleep and the worker's are armed. So the warning goes out
// and both timers are armed in one unbudgeted pass (`run_for`'s initial `run_ready()` runs the
// coordinator to its sleep, then the worker to its own), and only then does `pump_until` start
// its clock. With that write inside the budget, a stderr consumer stalled for the budget's length
// read as a worker that never ran: feature-gates on Windows, 1 run in 10, `counter` still 0 after
// 2.5 s of pumping (Huly QB-1150) -- reproduced on macOS by handing the test a full stderr pipe
// drained 2.4 s later, and cleared by this ordering.
TEST_F(ScopeStructuredConcurrency, JoiningScopeDestroyedWithActiveTasksIsBestEffort) {
    std::atomic<int>  counter{0};
    std::atomic<bool> armed{false};
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        {
            joining_scope scope; // cleanup_policy::join_all
            scope.spawn([&counter]() -> task<void> {
                co_await sleep(15ms);
                counter.fetch_add(1);
            });
            EXPECT_EQ(scope.active_count(), 1u);
            // Intentionally do NOT co_await join_all() before the scope dies: exercise the
            // best-effort join_all destructor branch with an active task still in flight.
        }
        armed.store(true); // the warning is out; the worker is queued and this sleep is armed next
        // The task keeps running via the shared scope_impl; let it finish.
        co_await sleep(60ms);
        done.store(true);
    });

    // The pass that emits the warning and arms both sleeps, before the clock starts.
    run_for(1ms);
    ASSERT_TRUE(armed.load()) << "the coordinator must reach its sleep in run_for's initial drain";

    EXPECT_TRUE(pump_until([&] { return done.load() && counter.load() == 1; }))
        << "best-effort joining_scope task never completed after early scope destruction (done=" << done.load()
        << ", counter=" << counter.load() << ")";
    EXPECT_EQ(counter.load(), 1) << "the spawned task must still run after the join_all-policy scope is destroyed";
}

// =============================================================================
// join_any / join_all_for fast-path (already-resolved) branches
// =============================================================================

// join_any on a scope whose work has ALREADY completed before the await must take the
// await_ready()==true fast path (a completed task is found) and return that index without
// suspending. Drives join_any's await_ready true branch + await_resume index lookup.
TEST_F(ScopeStructuredConcurrency, JoinAnyFastPathWhenTaskAlreadyDone) {
    std::atomic<bool>   done{false};
    std::atomic<size_t> idx{99};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([]() -> task<void> { co_return; }); // completes on first drain, index 0
        co_await scope.join_all();                      // known completed -- a 20 ms sleep assumed it
        EXPECT_EQ(scope.active_count(), 0u);
        idx.store(co_await scope.join_any()); // await_ready() is already true
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_any fast-path coordinator never finished";
    EXPECT_EQ(idx.load(), 0u) << "join_any must return the already-completed task's index";
}

// join_any() answers "the index of the first completed task, or total_count() if empty" (scope.h). On a
// scope holding no task, its await_ready() found no completed task and its await_suspend() parked the
// caller where only a finishing task could wake it -- and there is none: the coordinator hung for good
// instead of receiving the sentinel (Huly QB-283). The sentinel of a never-used scope is 0 ==
// total_count(); the caller tells it apart from an index by comparing with total_count().
TEST_F(ScopeStructuredConcurrency, JoinAnyOnAnEmptyScopeReturnsTheTotalCountSentinel) {
    std::atomic<bool>   done{false};
    std::atomic<size_t> idx{99};
    std::atomic<size_t> total{99};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope; // nothing spawned
        idx.store(co_await scope.join_any());
        total.store(scope.total_count());
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_any on an empty scope never returned (QB-283)";
    EXPECT_EQ(idx.load(), total.load()) << "an empty scope's join_any must answer the total_count() sentinel";
    EXPECT_EQ(idx.load(), 0u);
}

// The same contract when the scope became empty: every task finished, prune_completed() removed the
// entries, and join_any() must answer the sentinel rather than wait for a completion that already
// happened and can never happen again.
TEST_F(ScopeStructuredConcurrency, JoinAnyAfterPruneEmptiedTheScopeReturnsTheSentinel) {
    std::atomic<bool>   done{false};
    std::atomic<size_t> idx{99};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([]() -> task<void> { co_return; });
        scope.spawn([]() -> task<void> { co_return; });
        co_await scope.join_all();
        scope.prune_completed();
        EXPECT_EQ(scope.total_count(), 0u) << "precondition: every completed entry was pruned";
        idx.store(co_await scope.join_any());
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_any on a pruned-empty scope never returned (QB-283)";
    EXPECT_EQ(idx.load(), 0u) << "a pruned-empty scope's join_any must answer total_count() == 0";
}

// join_all_for on a scope with NO active tasks must return true immediately (active_count==0
// short-circuit at entry) without arming a timer. Drives the join_all_for(active_count==0)
// co_return true path.
TEST_F(ScopeStructuredConcurrency, JoinAllForEmptyScopeReturnsTrueImmediately) {
    std::atomic<bool> done{false};
    std::atomic<bool> completed{false};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope; // nothing spawned
        EXPECT_TRUE(scope.empty());
        completed.store(co_await scope.join_all_for(50ms)); // active_count==0 → immediate true
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_all_for empty-scope coordinator never finished";
    EXPECT_TRUE(completed.load()) << "join_all_for on an empty scope must return true immediately";
}

// join_all_for after a spawned task has already drained: active_count is 0 by the time
// join_all_for runs, so the entry-level `co_return true` short-circuit fires (the timer is never
// armed). Complements the empty-scope test by reaching the same path through a task that ran and
// completed, rather than a scope that never had work. (The awaiter's own active_count==0
// await_ready guard is dead given this entry short-circuit — not targeted.)
TEST_F(ScopeStructuredConcurrency, JoinAllForFastPathWhenAllAlreadyDone) {
    std::atomic<bool> done{false};
    std::atomic<bool> completed{false};

    coro_scheduler().spawn([&]() -> task<void> {
        coroutine_scope scope;
        scope.spawn([]() -> task<void> { co_await sleep(5ms); });
        (void) co_await scope.join_any(); // the worker is known to have ended -- a 25 ms sleep raced its 5 ms
        EXPECT_EQ(scope.active_count(), 0u);
        completed.store(co_await scope.join_all_for(50ms)); // awaiter await_ready true
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "join_all_for already-done coordinator never finished";
    EXPECT_TRUE(completed.load()) << "join_all_for must return true when all tasks already completed";
}

// =============================================================================
// Destroy-while-parked reclamation (see shared/coroutine_reclaim_support.h)
//
// A consumer parked in scope.join_all() / join_all_for() stores its handle in a shared slot; when its
// frame is reclaimed (when_any loser) the awaiter dtor must null the slot so a later on_task_done() /
// wake_slots does not dereference the freed handle. join_all_for additionally spawns a tracked
// timeout timer that the dtor must cancel.
// =============================================================================

TEST_F(ScopeStructuredConcurrency, JoinAllReclaimedWhileParked) {
    run_reclaim_driver([]() -> task<void> {
        auto scope = std::make_shared<coroutine_scope>(coroutine_scope::cleanup_policy::detach);
        scope->spawn([]() -> task<void> { co_await sleep(40ms); });
        auto park = [](std::shared_ptr<coroutine_scope> s) -> task<int> {
            volatile char big[8192];
            big[0] = 7;
            co_await s->join_all();
            big[1] = big[0];
            qb::io::test::g_resumed_after_reclaim.store(true, std::memory_order_relaxed);
            co_return (int) big[1];
        };
        auto r = co_await when_any(park(scope), reclaim_fast_winner());
        EXPECT_EQ(r.index, 1u);
        co_await sleep(60ms); // the worker completes → on_task_done wakes the (reclaimed) slot
    });
}

TEST_F(ScopeStructuredConcurrency, JoinAllForReclaimedWhileParked) {
    run_reclaim_driver([]() -> task<void> {
        auto scope = std::make_shared<coroutine_scope>(coroutine_scope::cleanup_policy::detach);
        scope->spawn([]() -> task<void> { co_await sleep(40ms); });
        auto park = [](std::shared_ptr<coroutine_scope> s) -> task<int> {
            volatile char big[8192];
            big[0] = 7;
            co_await s->join_all_for(5000ms);
            big[1] = big[0];
            qb::io::test::g_resumed_after_reclaim.store(true, std::memory_order_relaxed);
            co_return (int) big[1];
        };
        auto r = co_await when_any(park(scope), reclaim_fast_winner());
        EXPECT_EQ(r.index, 1u);
        co_await sleep(60ms); // slot must be nulled AND the timeout timer cancelled on reclaim
    });
}

// A slow worker function so parallel()/parallel_map()'s detached workers are still parked when the
// coordinator frame is reclaimed by the fast when_any winner below.
task<int>
reclaim_slow_scale(int v) {
    co_await sleep(30ms);
    co_return v * 2;
}

// parallel_map() coordinator reclaimed (when_any loser) while parked at join_all(): its detached
// workers keep running and later write their result slot + release the semaphore. Pre-fix those
// lived as raw &sem / &results[i] into the reclaimed frame → heap-use-after-free (ASan) once the
// workers resume at 30ms, past the 5ms reclaim. shared_ptr co-ownership of sem + results keeps that
// storage alive for the workers' whole lifetime, so the reclaim degrades to harmless wasted work.
TEST_F(ScopeStructuredConcurrency, ParallelMapReclaimedWhileParked) {
    run_reclaim_driver([]() -> task<void> {
        std::vector<int> items(8);
        std::iota(items.begin(), items.end(), 1);
        auto pmap = [](std::vector<int> in) -> task<int> {
            auto results = co_await parallel_map(in, [](int v) -> task<int> { return reclaim_slow_scale(v); }, 10);
            co_return static_cast<int>(results.size());
        };
        auto r = co_await when_any(pmap(items), reclaim_fast_winner());
        EXPECT_EQ(r.index, 1u);
        co_await sleep(60ms); // the 30ms workers resume here → write result slot + release sem
    });
}

// Same reclaim scenario for the variadic parallel(): each result slot is a shared_ptr co-owned by
// its worker, so a parallel() frame reclaimed while parked at join_all() never leaves a detached
// worker writing through a freed slot (use-after-free).
TEST_F(ScopeStructuredConcurrency, ParallelReclaimedWhileParked) {
    run_reclaim_driver([]() -> task<void> {
        auto par = []() -> task<int> {
            auto [a, b] = co_await parallel(reclaim_slow_scale(1), reclaim_slow_scale(2));
            co_return a + b;
        };
        auto r = co_await when_any(par(), reclaim_fast_winner());
        EXPECT_EQ(r.index, 1u);
        co_await sleep(60ms); // both workers resume here → write their co-owned result slot
    });
}
