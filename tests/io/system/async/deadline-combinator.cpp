/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/async/deadline-combinator.cpp
 * @brief `with_deadline(task, deadline[, token])` — race an operation against a wall-clock deadline.
 *
 * `with_deadline` (qb/io/async/coroutine/cancellation.h) runs an inner task in a `when_any` race
 * against a single self-stopping deadline timer, optionally cancellable by a `cancellation_token`:
 *   - the operation finishes first  → its value is returned verbatim (the race result is
 *     authoritative — never reclassified as a timeout);
 *   - the deadline fires first       → `timeout_error`;
 *   - the token is cancelled first   → `cancelled_error`;
 *   - the deadline is already past on entry → `timeout_error` thrown synchronously.
 * Crucially the *losing* branch is reclaimed immediately (the detached timer when the op wins; the
 * still-running op when the deadline/token wins) instead of leaking its frame + watcher until the
 * far-off deadline — these tests assert that with the per-thread `live_frames` allocator counter.
 *
 * Tier: SYSTEM (drives `coro_scheduler().spawn()` + the event loop + real timers). Every wait uses
 * the shared bounded pump `qb::io::test::pump_until` (loud bounded timeout, never a silent hang).
 *
 * Merged here from coroutine/test-coroutine-cancellation.cpp (the `WithDeadline*` cluster) and the
 * deadline regressions from coroutine/test-coroutine-regression.cpp
 * (`WithDeadlineInThePastThrowsTimeoutImmediately` — the stronger twin of the old
 * `WithDeadlineAlreadyPassed`). New: an operation that throws a *non-timeout* exception must
 * propagate it, not mask it as a timeout.
 */

#include <atomic>
#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <type_traits>

#include <gtest/gtest.h>
#include <qb/io/async/coroutine.h>

#include "../../shared/coroutine_test_support.h"
#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below counts them

// The allocations the program makes while `deadline_alloc_probe::counting` is set (QB-1283's case below). Where a
// sanitizer's runtime defines every form (clang's Thread-, Memory- or DataFlowSanitizer off Apple), none is replaced:
// that case skips.
namespace deadline_alloc_probe {
std::atomic<bool>        counting{false};
std::atomic<std::size_t> allocations{0};
} // namespace deadline_alloc_probe

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    if (deadline_alloc_probe::counting.load(std::memory_order_relaxed))
        deadline_alloc_probe::allocations.fetch_add(1, std::memory_order_relaxed);
    return true;
}

using namespace qb::io::async;
using namespace std::chrono_literals;

namespace {

class DeadlineCombinator : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }
    void
    TearDown() override {
        qb::io::async::listener::current.reset_coro_scheduler();
        qb::io::async::listener::current.clear();
    }
};

// Free-function canceller: keeps the captured token alive across the suspend point.
task<void>
cancel_token_after(cancellation_token tok, qb::duration d) {
    co_await sleep(d);
    tok.cancel();
}

} // namespace

// ---------------------------------------------------------------------------
// Happy path + boundary conditions
// ---------------------------------------------------------------------------

namespace deadline_lifetime_test {

task<int>
value_operation() {
    co_return 42;
}

task<int>
probe_operation(bool *entered) {
    *entered = true;
    co_return 1;
}

task<void>
slow_operation(bool *entered = nullptr) {
    if (entered)
        *entered = true;
    co_await sleep(1h);
}

task<int>
throwing_operation() {
    throw std::runtime_error("stored operation failed");
    co_return 0;
}

task<int>
make_deferred_value(std::chrono::steady_clock::time_point deadline) {
    // The temporary is gone when this ordinary function returns. The wrapper
    // must already own its frame, even though its coroutine has not started.
    return with_deadline(value_operation(), deadline);
}

} // namespace deadline_lifetime_test

using deadline_int_signature = task<int> (*)(task<int> &&, std::chrono::steady_clock::time_point, cancellation_token);
static_assert(std::is_same_v<decltype(&with_deadline<int>), deadline_int_signature>);

TEST_F(DeadlineCombinator, StoredWrapperOwnsTemporaryBeforeFirstResume) {
    const long baseline = detail::CoroutineFrameAllocator::live_frames;
    auto       wrapped  = deadline_lifetime_test::make_deferred_value(std::chrono::steady_clock::now() + 1h);

    ASSERT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 2)
        << "the lazy wrapper and its temporary operation must both be alive before co_await";
    EXPECT_EQ(run_sync(wrapped), 42);
}

TEST_F(DeadlineCombinator, StoredWrapperPropagatesOperationException) {
    const long baseline = detail::CoroutineFrameAllocator::live_frames;
    auto       wrapped  = with_deadline(deadline_lifetime_test::throwing_operation(), std::chrono::steady_clock::now() + 1h);

    ASSERT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 2);
    try {
        (void) run_sync(wrapped);
        FAIL() << "the operation exception must propagate";
    } catch (const std::runtime_error &e) {
        EXPECT_STREQ(e.what(), "stored operation failed");
    }
}

TEST_F(DeadlineCombinator, StoredWrapperChecksAbsoluteDeadlineOnResume) {
    const long baseline = detail::CoroutineFrameAllocator::live_frames;
    bool       entered  = false;
    auto       wrapped  = with_deadline(deadline_lifetime_test::probe_operation(&entered), std::chrono::steady_clock::now() - 1ms);

    ASSERT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 2);
    EXPECT_THROW(run_sync(wrapped), timeout_error);
    EXPECT_FALSE(entered) << "an expired wrapper must not start its operation";
}

TEST_F(DeadlineCombinator, StoredVoidWrapperTimesOutAndReclaimsOperation) {
    // An operation the host kept from starting before its deadline, this thread stopped, is the case above: the wrapper
    // refuses to start it. That attempt is replayed.
    bool entered = false;
    for (int attempt = 0; attempt < 10 && !entered; ++attempt) {
        const long baseline = detail::CoroutineFrameAllocator::live_frames;
        auto       wrapped  = with_deadline(deadline_lifetime_test::slow_operation(&entered), std::chrono::steady_clock::now() + 20ms);

        ASSERT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 2);
        EXPECT_THROW(run_sync(wrapped), timeout_error);
        coro_scheduler().run_ready();
        if (entered) {
            EXPECT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 1)
                << "the timed-out operation must be reclaimed while the wrapper remains stored";
        }
    }
    EXPECT_TRUE(entered) << "no attempt started its operation before the deadline";
}

TEST_F(DeadlineCombinator, StoredVoidWrapperCancelsThroughOriginalToken) {
    const long         baseline = detail::CoroutineFrameAllocator::live_frames;
    cancellation_token token;
    auto               wrapped = with_deadline(deadline_lifetime_test::slow_operation(), std::chrono::steady_clock::now() + 1h, token);

    ASSERT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 2);
    coro_scheduler().spawn(cancel_token_after(token, 10ms));
    EXPECT_THROW(run_sync(wrapped), cancelled_error);
    coro_scheduler().run_ready();
    EXPECT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 1) << "cancellation must reclaim the stored operation's frame";
}

TEST_F(DeadlineCombinator, NamedOperationMovesIntoStoredWrapperImmediately) {
    const long baseline  = detail::CoroutineFrameAllocator::live_frames;
    auto       operation = deadline_lifetime_test::value_operation();
    auto       wrapped   = with_deadline(std::move(operation), std::chrono::steady_clock::now() + 1h);

    ASSERT_FALSE(operation.handle()) << "the wrapper must take ownership before its first resume";
    ASSERT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline + 2);
    EXPECT_EQ(run_sync(wrapped), 42);
}

TEST_F(DeadlineCombinator, OperationCompletesBeforeDeadlineReturnsValue) {
    std::atomic<int>  result{0};
    std::atomic<bool> done{false};
    const auto        deadline = std::chrono::steady_clock::now() + 1h;

    coro_scheduler().spawn([deadline, &result, &done]() -> task<void> {
        result = co_await with_deadline(
            []() -> task<int> {
                co_await sleep(10ms);
                co_return 42;
            }(),
            deadline);
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "with_deadline never completed";
    EXPECT_EQ(result.load(), 42);
}

TEST_F(DeadlineCombinator, DeadlineAlreadyInThePastThrowsTimeoutSynchronously) {
    std::atomic<bool> caught{false};
    std::atomic<bool> done{false};
    std::atomic<bool> op_ran{false};
    const auto        deadline = std::chrono::steady_clock::now() - 1ms;

    coro_scheduler().spawn([deadline, &caught, &done, &op_ran]() -> task<void> {
        auto op = [&op_ran]() -> task<int> {
            op_ran = true; // must not even be entered — the pre-check throws first
            co_await sleep(50ms);
            co_return 7;
        };
        try {
            (void) co_await with_deadline(op(), deadline);
            ADD_FAILURE() << "an already-past deadline must throw timeout_error";
        } catch (const timeout_error &) {
            caught = true;
        }
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "with_deadline never resolved";
    EXPECT_TRUE(caught.load());
}

TEST_F(DeadlineCombinator, DeadlineFiresBeforeOperationThrowsTimeout) {
    std::atomic<bool> caught{false};
    std::atomic<bool> done{false};
    const auto        deadline = std::chrono::steady_clock::now() + 30ms;

    coro_scheduler().spawn([deadline, &caught, &done]() -> task<void> {
        try {
            (void) co_await with_deadline(
                []() -> task<int> {
                    co_await sleep(1h); // far longer than the deadline
                    co_return 1;
                }(),
                deadline);
            ADD_FAILURE() << "Expected timeout_error";
        } catch (const timeout_error &) {
            caught = true;
        }
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "with_deadline never timed out";
    EXPECT_TRUE(caught.load());
}

TEST_F(DeadlineCombinator, AlreadyCancelledTokenThrowsCancelled) {
    std::atomic<bool> caught{false};
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        cancellation_token token;
        token.cancel();
        const auto deadline = std::chrono::steady_clock::now() + 1h;
        try {
            co_await with_deadline(
                []() -> task<int> {
                    co_await sleep(100ms);
                    co_return 42;
                }(),
                deadline, token);
            ADD_FAILURE() << "an already-cancelled token must throw cancelled_error";
        } catch (const cancelled_error &) {
            caught = true;
        }
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "with_deadline never resolved";
    EXPECT_TRUE(caught.load());
}

TEST_F(DeadlineCombinator, OperationExceptionPropagatesNotMaskedAsTimeout) {
    std::atomic<bool> caught_runtime{false};
    std::atomic<bool> caught_timeout{false};
    std::atomic<bool> done{false};
    const auto        deadline = std::chrono::steady_clock::now() + 1h; // generous: op wins the race

    coro_scheduler().spawn([deadline, &caught_runtime, &caught_timeout, &done]() -> task<void> {
        try {
            (void) co_await with_deadline(
                []() -> task<int> {
                    co_await sleep(10ms);
                    throw std::runtime_error("op-exploded");
                    co_return 0;
                }(),
                deadline);
            ADD_FAILURE() << "the operation threw — with_deadline must surface it";
        } catch (const timeout_error &) {
            caught_timeout = true; // wrong: the op won the race, this is NOT a timeout
        } catch (const std::runtime_error &e) {
            caught_runtime = std::string(e.what()) == "op-exploded";
        }
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "with_deadline never resolved";
    EXPECT_TRUE(caught_runtime.load()) << "the inner exception must propagate";
    EXPECT_FALSE(caught_timeout.load()) << "a winning operation's exception must not be reclassified as a timeout";
}

// ---------------------------------------------------------------------------
// Repeated back-to-back invocations — frame-lifetime fix holds across calls
// ---------------------------------------------------------------------------

TEST_F(DeadlineCombinator, RepeatedSuccessAndTimeoutInterleave) {
    std::atomic<int>  successes{0};
    std::atomic<int>  timeouts{0};
    std::atomic<bool> done{false};

    coro_scheduler().spawn([&]() -> task<void> {
        for (int i = 0; i < 6; ++i) {
            const bool should_timeout = (i % 2 != 0);
            const auto dl             = std::chrono::steady_clock::now() + (should_timeout ? 10ms : std::chrono::milliseconds(1h));
            auto       op             = [should_timeout]() -> task<int> {
                if (should_timeout)
                    co_await sleep(1h);
                co_return 1;
            };
            try {
                (void) co_await with_deadline(op(), dl);
                ++successes;
            } catch (const timeout_error &) {
                ++timeouts;
            }
        }
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "repeated with_deadline stalled";
    EXPECT_EQ(successes.load(), 3);
    EXPECT_EQ(timeouts.load(), 3);
}

// ---------------------------------------------------------------------------
// Loser-branch reclamation — live_frames oracle (no leaked frame/watcher)
// ---------------------------------------------------------------------------

TEST_F(DeadlineCombinator, OperationWinsReclaimsDetachedTimerNoLeak) {
    const long        baseline = detail::CoroutineFrameAllocator::live_frames;
    std::atomic<bool> done{false};
    const auto        deadline = std::chrono::steady_clock::now() + 1h; // far off

    coro_scheduler().spawn([deadline, &done]() -> task<void> {
        int result = co_await with_deadline(
            []() -> task<int> {
                co_await sleep(10ms);
                co_return 7;
            }(),
            deadline);
        EXPECT_EQ(result, 7);
        done = true;
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return done.load(); })) << "with_deadline never completed";
    coro_scheduler().run_ready(); // drain any deferred-destroy frames
    const long after = detail::CoroutineFrameAllocator::live_frames;
    EXPECT_EQ(after, baseline) << "with_deadline leaked " << (after - baseline)
                               << " frame(s) — the detached deadline timer must be reclaimed when the operation wins";
}

TEST_F(DeadlineCombinator, DeadlineWinsReclaimsRunningOperationNoLeak) {
    const long        baseline = detail::CoroutineFrameAllocator::live_frames;
    std::atomic<bool> caught{false};
    const auto        deadline = std::chrono::steady_clock::now() + 20ms;

    coro_scheduler().spawn([deadline, &caught]() -> task<void> {
        try {
            (void) co_await with_deadline(
                []() -> task<int> {
                    co_await sleep(1h); // must be torn down well before this elapses
                    co_return 1;
                }(),
                deadline);
            ADD_FAILURE() << "Expected timeout_error";
        } catch (const timeout_error &) {
            caught = true;
        }
    });

    EXPECT_TRUE(qb::io::test::pump_until([&] { return caught.load(); })) << "with_deadline never timed out";
    coro_scheduler().run_ready();
    const long after = detail::CoroutineFrameAllocator::live_frames;
    EXPECT_EQ(after, baseline) << "with_deadline leaked " << (after - baseline)
                               << " frame(s) — the losing operation must be reclaimed when the deadline fires";
}

TEST_F(DeadlineCombinator, TokenCancelReclaimsTimerAndOperationNoLeak) {
    const long         baseline = detail::CoroutineFrameAllocator::live_frames;
    std::atomic<bool>  cancelled{false};
    cancellation_token token;
    const auto         deadline = std::chrono::steady_clock::now() + 1h; // far off

    coro_scheduler().spawn([deadline, token, &cancelled]() -> task<void> {
        try {
            (void) co_await with_deadline(
                []() -> task<int> {
                    co_await sleep(1h);
                    co_return 1;
                }(),
                deadline, token);
            ADD_FAILURE() << "Expected cancelled_error";
        } catch (const cancelled_error &) {
            cancelled = true;
        }
    });
    coro_scheduler().spawn(cancel_token_after(token, 20ms));

    EXPECT_TRUE(qb::io::test::pump_until([&] { return cancelled.load(); })) << "with_deadline never cancelled";
    coro_scheduler().run_ready();
    const long after = detail::CoroutineFrameAllocator::live_frames;
    EXPECT_EQ(after, baseline) << "with_deadline leaked " << (after - baseline)
                               << " frame(s) — token cancel must reclaim the deadline timer + operation";
}

// ---------------------------------------------------------------------------
// The default token (Huly QB-1283)
// ---------------------------------------------------------------------------

namespace deadline_alloc_probe {
task<int>
ready_value() {
    co_return 1;
}
task<void>
ready_round() {
    co_return;
}

// The allocations of one `make()`: the task it returns is made and destroyed, never awaited. A first call is made
// before, so a pool its frames fill is not counted.
template <typename Make>
std::size_t
allocations_of(Make make) {
    (void) make();
    allocations = 0;
    counting    = true;
    (void) make();
    counting = false;
    return allocations;
}
} // namespace deadline_alloc_probe

// Called without a token, with_deadline() and repeat_while() take the empty one: the call allocates what it allocates
// given `cancellation_token{null_token}`, one allocation less than given a new `cancellation_token{}` -- the state that
// was the default until QB-1283, which nothing could cancel.
TEST_F(DeadlineCombinator, WithDeadlineAndRepeatWhileWithoutATokenAllocateNoToken) {
    using deadline_alloc_probe::allocations_of;
    using deadline_alloc_probe::ready_round;
    using deadline_alloc_probe::ready_value;
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "the sanitizer's runtime defines every allocation function: none is counted";
    const auto deadline = std::chrono::steady_clock::now() + 1h;

    const auto deadline_without = allocations_of([deadline] { return with_deadline(ready_value(), deadline); });
    const auto deadline_empty   = allocations_of([deadline] { return with_deadline(ready_value(), deadline, cancellation_token{null_token}); });
    const auto deadline_new     = allocations_of([deadline] { return with_deadline(ready_value(), deadline, cancellation_token{}); });
    EXPECT_EQ(deadline_without, deadline_empty) << "with_deadline() without a token allocated a token";
    EXPECT_EQ(deadline_new, deadline_empty + 1) << "a new token is one allocation";

    auto round = [] {
        return ready_round();
    };
    auto never = [] {
        return false;
    };
    const auto repeat_without = allocations_of([&] { return repeat_while(round, never); });
    const auto repeat_empty   = allocations_of([&] { return repeat_while(round, never, cancellation_token{null_token}); });
    const auto repeat_new     = allocations_of([&] { return repeat_while(round, never, cancellation_token{}); });
    EXPECT_EQ(repeat_without, repeat_empty) << "repeat_while() without a token allocated a token";
    EXPECT_EQ(repeat_new, repeat_empty + 1) << "a new token is one allocation";
}
