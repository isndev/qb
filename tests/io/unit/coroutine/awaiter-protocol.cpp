/**
 * @file unit/coroutine/awaiter-protocol.cpp
 * @brief The C++20 awaiter protocol over the qb-io scheduler — the canonical conformance file.
 *
 * This file proves that `qb::io::async`'s scheduler honors the full C++20 awaiter contract for
 * user-defined awaiters: the await_ready → await_suspend → await_resume ordering, every legal
 * await_suspend return form (void, bool, coroutine_handle for symmetric transfer), value-returning and
 * move-only awaiters, awaiter lifetime/destruction, exception propagation out of await_ready /
 * await_suspend / await_resume, and the built-in `sleep()` timer awaiter. Everything runs in-process on
 * the event loop (`qb::io::async::init()` via `reset_async_context()`, `spawn`, `run_ready`, the de-flake
 * pump `pump_until`/`wait_until`) — NO sockets, NO daemon, NO TLS — so this is a pure `unit` test.
 *
 * Hardened over the original test-coroutine-awaiters.cpp:
 *   - the file-local fixed-`run_for` `wait_until` helper is removed in favour of the shared
 *     qb::io::test::pump_until / wait_until (one source of truth; loud bounded timeouts);
 *   - CustomSymmetricTransfer now ACTUALLY drives `symmetric_transfer_awaiter` (await_suspend returns the
 *     target handle) and asserts the resulting execution order, instead of leaving the awaiter
 *     defined-but-unused and testing plain task composition under a misleading name;
 *   - the four immediate-awaiter smoke tests are consolidated into one ordered contract;
 *   - SleepAwaiterIntegration drops the spurious `EXPECT_LT(elapsed, 150ms)` upper bound (the single most
 *     flaky assertion under load / sanitizers) — only the lower bound is a real contract;
 *   - added the missing protocol corners: await_ready() that THROWS, and await_suspend() returning
 *     `false` (the bool overload meaning "resume immediately, do not suspend").
 * No file-local main(): shared gtest_main.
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
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>
#include <qb/io/async/coroutine.h>

#include "../../shared/coroutine_test_support.h"

using namespace qb::io::async;
using namespace std::chrono_literals;
using qb::io::test::pump_until;
using qb::io::test::reset_async_context;
using qb::io::test::wait_until;

// =============================================================================
// TEST FIXTURE
// =============================================================================

class CoroutineAwaiterTests : public ::testing::Test {
protected:
    void
    SetUp() override {
        reset_async_context();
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

// =============================================================================
// CUSTOM AWAITER IMPLEMENTATIONS
// =============================================================================

/** @brief Awaiter that completes immediately (await_ready == true). */
struct immediate_awaiter {
    bool
    await_ready() const noexcept {
        return true;
    }
    void
    await_suspend(std::coroutine_handle<>) noexcept {}
    void
    await_resume() const noexcept {}
};

/** @brief Awaiter that always suspends and re-schedules itself for immediate resumption. */
struct always_suspend_awaiter {
    bool
    await_ready() const noexcept {
        return false;
    }
    void
    await_suspend(std::coroutine_handle<> h) noexcept {
        coro_scheduler().schedule_resume(h);
    }
    void
    await_resume() const noexcept {}
};

/** @brief Awaiter that returns a value from await_resume. */
template <typename T>
struct value_awaiter {
    T value_;
    explicit value_awaiter(T val)
        : value_(std::move(val)) {}
    bool
    await_ready() const noexcept {
        return true;
    }
    void
    await_suspend(std::coroutine_handle<>) noexcept {}
    T
    await_resume() noexcept {
        return std::move(value_);
    }
};

/** @brief Awaiter that throws from await_resume. */
struct throwing_awaiter {
    bool
    await_ready() const noexcept {
        return true;
    }
    void
    await_suspend(std::coroutine_handle<>) noexcept {}
    void
    await_resume() const {
        throw std::runtime_error("awaiter threw");
    }
};

/** @brief Awaiter that throws from await_ready (before any suspension decision). */
struct ready_throwing_awaiter {
    bool
    await_ready() const {
        throw std::runtime_error("ready threw");
    }
    void
    await_suspend(std::coroutine_handle<>) noexcept {}
    void
    await_resume() const noexcept {}
};

/**
 * @brief Awaiter whose await_suspend returns the bool `false` — "do not suspend, resume immediately".
 *
 * The bool overload of await_suspend lets an awaiter back out of suspension after await_ready has already
 * returned false: returning false resumes the current coroutine without parking it.
 */
struct bool_no_suspend_awaiter {
    bool *suspend_called;
    explicit bool_no_suspend_awaiter(bool *flag)
        : suspend_called(flag) {}
    bool
    await_ready() const noexcept {
        return false;
    }
    bool
    await_suspend(std::coroutine_handle<>) noexcept {
        *suspend_called = true;
        return false; // resume immediately, do not suspend
    }
    void
    await_resume() const noexcept {}
};

/**
 * @brief Symmetric-transfer awaiter: await_suspend returns a target handle so the coroutine machinery
 *        tail-resumes the target without growing the stack.
 */
struct symmetric_transfer_awaiter {
    std::coroutine_handle<> target_;
    explicit symmetric_transfer_awaiter(std::coroutine_handle<> target)
        : target_(target) {}
    bool
    await_ready() const noexcept {
        return false;
    }
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<>) noexcept {
        return target_; // symmetric transfer to the target
    }
    void
    await_resume() const noexcept {}
};

// =============================================================================
// IMMEDIATE-AWAITER PROTOCOL (consolidated)
// =============================================================================

/**
 * @test Immediate awaiter never suspends, in sequence and in a loop
 * @brief await_ready() == true keeps execution synchronous: an immediate awaiter, a chain of them, the
 *        same in a loop, and a value-returning immediate awaiter all run without yielding to the loop.
 *
 * Consolidates the dissolved ImmediateAwaiterDoesntSuspend / MultipleImmediateAwaiters / AwaiterInLoop /
 * ValueAwaiterReturnsValue into one ordered contract driven by a single run_ready() drain.
 */
TEST_F(CoroutineAwaiterTests, ImmediateAwaiterNeverSuspends) {
    std::atomic<int> counter{0};
    std::atomic<int> value_seen{-1};

    auto                                        counter_ptr = &counter;
    auto                                        value_ptr   = &value_seen;
    const qb::io::test::coroutine_scope_cleanup cleanup1;
    coro_scheduler().spawn([counter_ptr, value_ptr]() -> task<void> {
        // Single immediate awaiter.
        co_await immediate_awaiter{};
        counter_ptr->fetch_add(1);

        // Chain of immediate awaiters.
        co_await immediate_awaiter{};
        co_await immediate_awaiter{};
        counter_ptr->fetch_add(1);

        // Immediate awaiters in a loop.
        for (int i = 0; i < 5; ++i) {
            co_await immediate_awaiter{};
            counter_ptr->fetch_add(1);
        }

        // Value-returning immediate awaiter.
        int v = co_await value_awaiter<int>{42};
        value_ptr->store(v);
        co_return;
    });

    // No real suspension anywhere: a single drain completes the whole body.
    coro_scheduler().run_ready();

    EXPECT_EQ(counter.load(), 7);     // 1 + 1 + 5
    EXPECT_EQ(value_seen.load(), 42); // value awaiter
    EXPECT_EQ(coro_scheduler().active_count(), 0u);
}

// =============================================================================
// SUSPENDING-AWAITER PROTOCOL
// =============================================================================

/**
 * @test await_ready() == false suspends, then the scheduler resumes
 * @brief Stepping run_ready(1) leaves the coroutine parked after the co_await; a further drive resumes it.
 */
TEST_F(CoroutineAwaiterTests, AlwaysSuspendAwaiterSuspendsThenResumes) {
    std::atomic<int> stage{0};

    auto                                        stage_ptr = &stage;
    const qb::io::test::coroutine_scope_cleanup cleanup2;
    coro_scheduler().spawn([stage_ptr]() -> task<void> {
        stage_ptr->store(1);
        co_await always_suspend_awaiter{};
        stage_ptr->store(2);
        co_return;
    });

    // One step: body runs to the co_await, suspends, re-enqueues itself.
    coro_scheduler().run_ready(1);
    EXPECT_EQ(stage.load(), 1);

    // Drive to completion.
    EXPECT_TRUE(pump_until([&] { return stage.load() == 2; })) << "suspended coroutine never resumed";
}

/**
 * @test await_suspend returning bool false resumes immediately without parking
 * @brief The bool overload that returns false means "don't suspend": await_suspend runs, but the
 *        coroutine continues straight into await_resume on the same drain.
 */
TEST_F(CoroutineAwaiterTests, AwaitSuspendReturningFalseResumesImmediately) {
    bool             suspend_called = false;
    std::atomic<int> stage{0};

    auto                                        stage_ptr = &stage;
    const qb::io::test::coroutine_scope_cleanup cleanup3;
    coro_scheduler().spawn([stage_ptr, &suspend_called]() -> task<void> {
        stage_ptr->store(1);
        co_await bool_no_suspend_awaiter{&suspend_called};
        stage_ptr->store(2);
        co_return;
    });

    // A single drain must take it all the way to stage 2 — it never actually parked.
    coro_scheduler().run_ready();
    EXPECT_TRUE(suspend_called) << "await_suspend was not invoked";
    EXPECT_EQ(stage.load(), 2) << "false-returning await_suspend wrongly parked the coroutine";
    EXPECT_EQ(coro_scheduler().active_count(), 0u);
}

/**
 * @test Awaiter protocol order: ready → suspend → resume
 * @brief await_ready() is called first, then (on suspension) await_suspend(), then await_resume().
 */
TEST_F(CoroutineAwaiterTests, AwaiterProtocolOrder) {
    struct ProtocolTracker {
        std::vector<std::string> *log;
        explicit ProtocolTracker(std::vector<std::string> *l)
            : log(l) {}
        bool
        await_ready() const noexcept {
            log->push_back("ready");
            return false;
        }
        void
        await_suspend(std::coroutine_handle<> h) noexcept {
            log->push_back("suspend");
            coro_scheduler().schedule_resume(h);
        }
        void
        await_resume() const noexcept {
            log->push_back("resume");
        }
    };

    std::vector<std::string> log;
    std::atomic<bool>        done{false};

    auto                                        log_ptr  = &log;
    auto                                        done_ptr = &done;
    const qb::io::test::coroutine_scope_cleanup cleanup4;
    coro_scheduler().spawn([log_ptr, done_ptr]() -> task<void> {
        co_await ProtocolTracker{log_ptr};
        done_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "coroutine never completed";
    ASSERT_EQ(log.size(), 3u);
    EXPECT_EQ(log[0], "ready");
    EXPECT_EQ(log[1], "suspend");
    EXPECT_EQ(log[2], "resume");
}

/**
 * @test await_suspend receives a valid, not-done handle
 * @brief The handle passed into await_suspend identifies the live, suspended coroutine.
 */
TEST_F(CoroutineAwaiterTests, AwaitSuspendReceivesValidHandle) {
    struct HandleChecker {
        bool *ok;
        explicit HandleChecker(bool *o)
            : ok(o) {}
        bool
        await_ready() const noexcept {
            return false;
        }
        void
        await_suspend(std::coroutine_handle<> h) noexcept {
            if (h && !h.done())
                *ok = true;
            coro_scheduler().schedule_resume(h);
        }
        void
        await_resume() const noexcept {}
    };

    bool              handle_ok = false;
    std::atomic<bool> done{false};

    auto                                        done_ptr = &done;
    const qb::io::test::coroutine_scope_cleanup cleanup5;
    coro_scheduler().spawn([done_ptr, &handle_ok]() -> task<void> {
        co_await HandleChecker{&handle_ok};
        done_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "coroutine never completed";
    EXPECT_TRUE(handle_ok) << "await_suspend received an invalid handle";
}

// =============================================================================
// AWAITER STATE & LIFETIME
// =============================================================================

/**
 * @test Awaiter keeps state across suspend/resume
 * @brief State written in await_suspend is observed in await_resume.
 */
TEST_F(CoroutineAwaiterTests, AwaiterKeepsStateAcrossSuspend) {
    struct StatefulAwaiter {
        int value = 0;
        bool
        await_ready() const noexcept {
            return false;
        }
        void
        await_suspend(std::coroutine_handle<> h) noexcept {
            value = 42; // set during suspension
            coro_scheduler().schedule_resume(h);
        }
        int
        await_resume() noexcept {
            return value; // read after resumption
        }
    };

    std::atomic<int> result{-1};

    auto                                        result_ptr = &result;
    const qb::io::test::coroutine_scope_cleanup cleanup6;
    coro_scheduler().spawn([result_ptr]() -> task<void> {
        int val = co_await StatefulAwaiter{};
        result_ptr->store(val);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return result.load() != -1; })) << "stateful awaiter never resumed";
    EXPECT_EQ(result.load(), 42);
}

/**
 * @test Awaiter is destroyed before the statement after the co_await runs
 * @brief The temporary awaiter's lifetime ends at the end of the full co_await expression.
 */
TEST_F(CoroutineAwaiterTests, AwaiterDestroyedAfterAwait) {
    struct TrackedAwaiter {
        std::atomic<bool> *destroyed;
        explicit TrackedAwaiter(std::atomic<bool> *d)
            : destroyed(d) {}
        ~TrackedAwaiter() {
            if (destroyed)
                destroyed->store(true);
        }
        bool
        await_ready() const noexcept {
            return false;
        }
        void
        await_suspend(std::coroutine_handle<> h) noexcept {
            coro_scheduler().schedule_resume(h);
        }
        void
        await_resume() const noexcept {}
    };

    std::atomic<bool> awaiter_destroyed{false};
    std::atomic<bool> after_await{false};

    auto                                        destroyed_ptr = &awaiter_destroyed;
    auto                                        after_ptr     = &after_await;
    const qb::io::test::coroutine_scope_cleanup cleanup7;
    coro_scheduler().spawn([destroyed_ptr, after_ptr]() -> task<void> {
        co_await TrackedAwaiter{destroyed_ptr};
        // The awaiter must already be destroyed by the time control reaches here.
        EXPECT_TRUE(destroyed_ptr->load());
        after_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return after_await.load(); })) << "coroutine never completed";
    EXPECT_TRUE(awaiter_destroyed.load());
}

/**
 * @test Move-only awaiter
 * @brief An awaiter holding a move-only member works as a temporary and returns its payload.
 */
TEST_F(CoroutineAwaiterTests, MoveOnlyAwaiter) {
    struct MoveOnlyAwaiter {
        std::unique_ptr<int> data;
        explicit MoveOnlyAwaiter(int val)
            : data(std::make_unique<int>(val)) {}
        MoveOnlyAwaiter(const MoveOnlyAwaiter &) = delete;
        MoveOnlyAwaiter(MoveOnlyAwaiter &&)      = default;
        bool
        await_ready() const noexcept {
            return true;
        }
        void
        await_suspend(std::coroutine_handle<>) noexcept {}
        int
        await_resume() noexcept {
            return *data;
        }
    };

    std::atomic<int> result{-1};

    auto                                        result_ptr = &result;
    const qb::io::test::coroutine_scope_cleanup cleanup8;
    coro_scheduler().spawn([result_ptr]() -> task<void> {
        int val = co_await MoveOnlyAwaiter{42};
        result_ptr->store(val);
        co_return;
    });

    coro_scheduler().run_ready();
    EXPECT_EQ(result.load(), 42);
}

// =============================================================================
// SYMMETRIC TRANSFER (drives symmetric_transfer_awaiter)
// =============================================================================

/**
 * @test Custom symmetric-transfer awaiter tail-resumes a target coroutine
 * @brief await_suspend returns a target handle; the machinery transfers control to the target without
 *        recursion. The target then re-schedules the caller, so the full ready → target → caller order is
 *        observable.
 *
 * Replaces the dissolved CustomSymmetricTransfer, which defined `symmetric_transfer_awaiter` but never
 * used it (it co_awaited a plain task and tested ordinary task composition under a misleading name). Here
 * the awaiter is the unit under test: the caller hands its own handle to the target via shared state, the
 * awaiter symmetric-transfers into the target, and the target schedules the caller's resumption.
 */
TEST_F(CoroutineAwaiterTests, CustomSymmetricTransfer) {
    std::vector<int>  order;
    std::atomic<bool> done{false};

    // Shared box so the target coroutine can reach the suspended caller's handle.
    auto caller_handle = std::make_shared<std::coroutine_handle<>>();

    auto order_ptr = &order;
    auto done_ptr  = &done;

    // Target coroutine: records its marker, then re-schedules the caller it transferred from.
    auto make_target = [order_ptr, caller_handle]() -> task<void> {
        order_ptr->push_back(2);
        // Re-schedule the caller that symmetric-transferred into us.
        if (*caller_handle)
            coro_scheduler().schedule_resume(*caller_handle);
        co_return;
    };
    auto target        = make_target();
    auto target_handle = target.handle();

    const qb::io::test::coroutine_scope_cleanup cleanup9;
    coro_scheduler().spawn([order_ptr, done_ptr, target_handle, caller_handle]() -> task<void> {
        order_ptr->push_back(1);

        // Custom awaiter whose await_suspend returns the target handle (symmetric transfer).
        struct transfer {
            std::coroutine_handle<>                  target;
            std::shared_ptr<std::coroutine_handle<>> caller_box;
            bool
            await_ready() const noexcept {
                return false;
            }
            std::coroutine_handle<>
            await_suspend(std::coroutine_handle<> caller) noexcept {
                *caller_box = caller; // publish our handle for the target to resume
                return target;        // tail-transfer into the target
            }
            void
            await_resume() const noexcept {}
        };

        co_await transfer{target_handle, caller_handle};

        order_ptr->push_back(3);
        done_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "symmetric-transfer chain never completed";
    ASSERT_EQ(order.size(), 3u);
    EXPECT_EQ(order[0], 1); // caller before the transfer
    EXPECT_EQ(order[1], 2); // target, reached via symmetric transfer
    EXPECT_EQ(order[2], 3); // caller resumed after the target re-scheduled it
}

// =============================================================================
// EXCEPTIONS OUT OF EACH AWAITER ENTRY POINT
// =============================================================================

/**
 * @test Exception thrown from await_resume propagates to the awaiting coroutine
 */
TEST_F(CoroutineAwaiterTests, AwaitResumeExceptionPropagates) {
    std::atomic<bool> caught{false};

    auto                                        caught_ptr = &caught;
    const qb::io::test::coroutine_scope_cleanup cleanup10;
    coro_scheduler().spawn([caught_ptr]() -> task<void> {
        try {
            co_await throwing_awaiter{};
        } catch (const std::runtime_error &e) {
            if (std::string(e.what()) == "awaiter threw")
                caught_ptr->store(true);
        }
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return caught.load(); })) << "await_resume exception did not propagate";
}

/**
 * @test Exception thrown from await_ready propagates to the awaiting coroutine
 * @brief await_ready runs in the awaiting coroutine's context; a throw there surfaces at the co_await.
 */
TEST_F(CoroutineAwaiterTests, AwaitReadyExceptionPropagates) {
    std::atomic<bool> caught{false};

    auto                                        caught_ptr = &caught;
    const qb::io::test::coroutine_scope_cleanup cleanup11;
    coro_scheduler().spawn([caught_ptr]() -> task<void> {
        try {
            co_await ready_throwing_awaiter{};
        } catch (const std::runtime_error &e) {
            if (std::string(e.what()) == "ready threw")
                caught_ptr->store(true);
        }
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return caught.load(); })) << "await_ready exception did not propagate";
}

/**
 * @test Exception thrown from await_suspend propagates to the awaiting coroutine
 */
TEST_F(CoroutineAwaiterTests, AwaitSuspendExceptionPropagates) {
    struct ThrowInSuspend {
        bool
        await_ready() const noexcept {
            return false;
        }
        void
        await_suspend(std::coroutine_handle<>) {
            throw std::runtime_error("suspend failed");
        }
        void
        await_resume() const noexcept {}
    };

    std::atomic<bool> caught{false};

    auto                                        caught_ptr = &caught;
    const qb::io::test::coroutine_scope_cleanup cleanup12;
    coro_scheduler().spawn([caught_ptr]() -> task<void> {
        try {
            co_await ThrowInSuspend{};
        } catch (const std::runtime_error &e) {
            if (std::string(e.what()) == "suspend failed")
                caught_ptr->store(true);
        }
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return caught.load(); })) << "await_suspend exception did not propagate";
}

// =============================================================================
// BUILT-IN sleep() AWAITER
//
// The two elapsed assertions below sit at EXACTLY the nominal duration, with no slack. That is
// deliberate and correct, not an oversight: they are one-sided floors resting on invariant I2 in
// shared/coroutine_test_support.h (fresh `ev_now_update` before every `ev_timer_start`, plus a
// strictly-past fire condition), so a `sleep(D)` cannot return in under D of monotonic time. Load
// only lengthens the measured span — verified over 125 release runs: the 50ms floor's headroom was
// 1.2ms at its worst and ranged 1.8-71.0ms under 40ms SIGSTOP stalls, the 60ms floor's 2.0ms at its
// worst and 98.7-125.6ms under the same stalls. Neither ever went negative. Widening either to
// silence a failure would delete the suite's regression detector for that invariant.
// =============================================================================

/**
 * @test sleep() integrates with libev and waits at least the requested duration
 * @brief Lower-bound only: the coroutine completes and at least 50ms elapsed. No upper bound — a fixed
 *        ceiling is the single most flaky assertion under CI load / sanitizers.
 */
TEST_F(CoroutineAwaiterTests, SleepAwaiterWaitsAtLeastDuration) {
    auto              start = std::chrono::steady_clock::now();
    std::atomic<bool> completed{false};

    auto                                        completed_ptr = &completed;
    const qb::io::test::coroutine_scope_cleanup cleanup13;
    coro_scheduler().spawn([completed_ptr]() -> task<void> {
        co_await sleep(50ms);
        completed_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return completed.load(); })) << "sleep coroutine never completed";
    auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_GE(elapsed, 50ms);
}

/**
 * @test Zero-duration sleep yields then resumes immediately
 * @brief sleep(0ms) is a cooperative yield: it re-enqueues at the back of the ready queue rather than
 *        arming a kernel timer, and resumes promptly.
 */
TEST_F(CoroutineAwaiterTests, ZeroDurationSleepYields) {
    std::atomic<int> stage{0};

    auto                                        stage_ptr = &stage;
    const qb::io::test::coroutine_scope_cleanup cleanup14;
    coro_scheduler().spawn([stage_ptr]() -> task<void> {
        stage_ptr->store(1);
        co_await sleep(0ms);
        stage_ptr->store(2);
        co_return;
    });

    EXPECT_TRUE(wait_until([&] { return stage.load() == 2; }, 200ms, 1ms)) << "zero-sleep never resumed";
    EXPECT_EQ(stage.load(), 2);
}

/**
 * @test Sequential sleeps accumulate their durations
 * @brief Three back-to-back 20ms sleeps complete and at least ~60ms elapsed.
 */
TEST_F(CoroutineAwaiterTests, MultipleSleepsAccumulate) {
    auto              start = std::chrono::steady_clock::now();
    std::atomic<bool> completed{false};

    auto                                        completed_ptr = &completed;
    const qb::io::test::coroutine_scope_cleanup cleanup15;
    coro_scheduler().spawn([completed_ptr]() -> task<void> {
        co_await sleep(20ms);
        co_await sleep(20ms);
        co_await sleep(20ms);
        completed_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return completed.load(); })) << "sequential sleeps never completed";
    auto elapsed = std::chrono::steady_clock::now() - start;
    EXPECT_GE(elapsed, 60ms);
}

/**
 * @test A coroutine can await heterogeneous awaiter kinds in one body
 * @brief Immediate, value-returning, and the built-in sleep awaiter compose; the additive result is exact.
 */
TEST_F(CoroutineAwaiterTests, MixedAwaiterTypes) {
    std::atomic<int> result{0};

    auto                                        result_ptr = &result;
    const qb::io::test::coroutine_scope_cleanup cleanup16;
    coro_scheduler().spawn([result_ptr]() -> task<void> {
        co_await immediate_awaiter{};
        result_ptr->fetch_add(1);

        int v = co_await value_awaiter<int>{10};
        result_ptr->fetch_add(v);

        co_await sleep(10ms);
        result_ptr->fetch_add(100);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return result.load() == 111; })) << "mixed awaiters never completed";
    EXPECT_EQ(result.load(), 111); // 1 + 10 + 100
}

// =============================================================================
// BUILT-IN socket_awaiter (ev_io path: await_suspend → io_callback → await_resume)
// =============================================================================
//
// These exercise awaiter.h's socket_awaiter (await_suspend starts ev_io, io_callback fires
// on_event_ready, await_resume stops the watcher) and its destructor scrub. They use a POSIX pipe so
// the fd readiness is fully under test control — no real sockets, still hermetic. Skipped on Windows
// where the fd model differs (the socket_awaiter there takes a uintptr_t handle).
#if !defined(_WIN32)

/**
 * @test wait_readable resumes once the fd has data (socket_awaiter ev_io path)
 * @brief Drives socket_awaiter::await_suspend (ev_io_start), io_callback → on_event_ready (schedule), and
 *        await_resume (ev_io_stop + unregister). The coroutine parks on a pipe read end, stays suspended
 *        until a byte is written, then resumes and reads it — proving the watcher actually fired.
 */
TEST_F(CoroutineAwaiterTests, WaitReadableResumesWhenDataArrives) {
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0) << "pipe() failed";
    const int read_fd  = fds[0];
    const int write_fd = fds[1];

    std::atomic<int>  stage{0};
    std::atomic<char> byte_seen{0};

    auto                                        stage_ptr = &stage;
    auto                                        byte_ptr  = &byte_seen;
    const qb::io::test::coroutine_scope_cleanup cleanup17;
    coro_scheduler().spawn([stage_ptr, byte_ptr, read_fd]() -> task<void> {
        stage_ptr->store(1);             // running, about to park on the read end
        co_await wait_readable(read_fd); // suspends in socket_awaiter::await_suspend (ev_io armed)
        char    c = 0;
        ssize_t n = ::read(read_fd, &c, 1);
        byte_ptr->store(n == 1 ? c : 0);
        stage_ptr->store(2); // resumed only after the fd became readable
        co_return;
    });

    // Step: the coroutine reaches wait_readable and suspends (no data yet → stays at stage 1).
    coro_scheduler().run_ready();
    ASSERT_EQ(stage.load(), 1);
    EXPECT_EQ(coro_scheduler().active_count(), 1u) << "coroutine should be parked on the fd";

    // Make the fd readable; the ev_io watcher fires, schedules the resume, await_resume stops the watcher.
    const char payload = 'Z';
    ASSERT_EQ(::write(write_fd, &payload, 1), 1);

    EXPECT_TRUE(pump_until([&] { return stage.load() == 2; })) << "wait_readable never resumed on data";
    EXPECT_EQ(byte_seen.load(), 'Z') << "resumed coroutine did not read the byte that woke it";
    EXPECT_EQ(coro_scheduler().active_count(), 0u);

    ::close(read_fd);
    ::close(write_fd);
}

/**
 * @test socket_awaiter: a wait resumed by its handle, its watcher silent, is no longer counted as suspended
 * @brief The same as a sleep's: the watcher takes the frame out of the suspended set, and the resumption does when the
 *        watcher did not.
 */
TEST_F(CoroutineAwaiterTests, ASocketWaitResumedByItsHandleLeavesTheSuspendedSet) {
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0) << "pipe() failed";
    const int       read_fd = fds[0];
    socket_awaiter *parked  = nullptr;
    std::size_t     left    = 99;

    auto                                        parked_ptr = &parked;
    auto                                        left_ptr   = &left;
    const qb::io::test::coroutine_scope_cleanup cleanup_handle2;
    coro_scheduler().spawn([parked_ptr, left_ptr, read_fd]() -> task<void> {
        auto wait   = wait_readable(read_fd); // nothing is ever written
        *parked_ptr = &wait;
        co_await wait;
        *left_ptr = coro_scheduler().active_count(); // the frame runs: neither queued nor suspended
        co_return;
    });
    coro_scheduler().run_ready();
    ASSERT_NE(parked, nullptr);
    ASSERT_TRUE(parked->started_) << "the wait is not parked on its watcher: the case tests nothing";
    ASSERT_EQ(coro_scheduler().active_count(), 1u);
    coro_scheduler().schedule_resume(parked->handle_);
    coro_scheduler().run_ready();
    EXPECT_EQ(left, 0u) << "the wait that has gone on is still in the suspended set";

    ::close(fds[0]);
    ::close(fds[1]);
}

/**
 * @test socket_awaiter: the wait tells what ended it (Huly QB-1326)
 * @brief One end of a socket pair, waited for both ways: writable alone, then readable too. A descriptor the loop gives up
 *        ends the wait with EV_ERROR, and a coroutine resumed by its handle reads no event. The loop is not given a closed
 *        descriptor for that: its backends stop a build with assertions there. The case does what the loop does next, it
 *        stops the watcher and feeds it the error.
 */
TEST_F(CoroutineAwaiterTests, ASocketWaitTellsWhatEndedIt) {
    int fds[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);

    std::vector<int>                            events;
    socket_awaiter                             *parked  = nullptr;
    auto                                        told    = &events;
    auto                                        waiting = &parked;
    const qb::io::test::coroutine_scope_cleanup cleanup_events;
    coro_scheduler().spawn([told, waiting, own = fds[0], peer = fds[1]]() -> task<void> {
        auto either = wait_for_io(own, EV_READ | EV_WRITE);
        co_await either;
        told->push_back(either.revents_);
        const auto written = ::write(peer, "Z", 1);
        (void) written;
        auto both = wait_for_io(own, EV_READ | EV_WRITE);
        co_await both;
        told->push_back(both.revents_);
        auto given_up = wait_readable(peer); // nothing comes
        *waiting      = &given_up;
        co_await given_up;
        told->push_back(given_up.revents_);
        auto silent = wait_readable(peer);
        *waiting    = &silent;
        co_await silent;
        told->push_back(silent.revents_);
    });

    ASSERT_TRUE(pump_until([&] { return parked != nullptr; }));
    ev_io_stop(parked->loop_, &parked->watcher_);
    ev_feed_event(parked->loop_, &parked->watcher_, EV_ERROR | EV_READ | EV_WRITE);
    ASSERT_TRUE(pump_until([&] { return events.size() == 3; }));
    coro_scheduler().schedule_resume(parked->handle_);
    ASSERT_TRUE(pump_until([&] { return events.size() == 4; }));
    EXPECT_EQ(events[0], EV_WRITE);
    EXPECT_EQ(events[1], EV_READ | EV_WRITE);
    EXPECT_TRUE(events[2] & EV_ERROR);
    EXPECT_EQ(events[3], 0);

    ::close(fds[0]);
    ::close(fds[1]);
}

/**
 * @test wait_writable resumes immediately on an already-writable fd
 * @brief A fresh pipe's write end is immediately writable, so socket_awaiter's ev_io fires on the next
 *        loop tick — exercising the EV_WRITE branch of the io watcher through to await_resume.
 */
TEST_F(CoroutineAwaiterTests, WaitWritableResumesOnWritableFd) {
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0) << "pipe() failed";
    const int read_fd  = fds[0];
    const int write_fd = fds[1];

    std::atomic<bool>                           wrote{false};
    auto                                        wrote_ptr = &wrote;
    const qb::io::test::coroutine_scope_cleanup cleanup18;
    coro_scheduler().spawn([wrote_ptr, write_fd]() -> task<void> {
        co_await wait_writable(write_fd); // pipe write end is writable → resumes promptly
        const char c = 'Q';
        // Bind the result: glibc marks write() __wur under _FORTIFY_SOURCE (on by default in
        // Ubuntu's GCC, off in Debian's), and GCC does NOT accept a `(void)` cast as consuming a
        // warn_unused_result value. The byte either goes into a 64 KiB-capacity pipe or the test's
        // own assertions catch the missing wakeup, so the value is genuinely not actionable here --
        // but it must be bound to compile.
        const auto written = ::write(write_fd, &c, 1);
        (void) written;
        wrote_ptr->store(true);
        co_return;
    });

    EXPECT_TRUE(pump_until([&] { return wrote.load(); })) << "wait_writable never resumed on a writable fd";
    EXPECT_EQ(coro_scheduler().active_count(), 0u);

    ::close(read_fd);
    ::close(write_fd);
}

/**
 * @test A coroutine parked in socket_awaiter is torn down cleanly when the scheduler is reset
 * @brief Exercises socket_awaiter's destructor scrub path (unschedule + ev_io_stop on a still-armed
 *        watcher): the coroutine parks on a pipe with nothing to read, then destroy_all_suspended() unwinds it,
 *        and only then a byte is written: a watcher left armed is one more on the loop's count, and would fire.
 *        The watcher is stopped by the awaiter destructor — the body after the await never runs and no
 *        frame leaks.
 */
TEST_F(CoroutineAwaiterTests, SocketAwaiterDestructorStopsArmedWatcher) {
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0) << "pipe() failed";
    const int read_fd  = fds[0];
    const int write_fd = fds[1];

    auto *const       loop     = static_cast<struct ev_loop *>(qb::io::async::listener::current.loop());
    const unsigned    watchers = ev_active_count(loop);
    const long        baseline = detail::CoroutineFrameAllocator::live_frames;
    std::atomic<bool> resumed{false};

    auto                                        resumed_ptr = &resumed;
    const qb::io::test::coroutine_scope_cleanup cleanup19;
    coro_scheduler().spawn([resumed_ptr, read_fd]() -> task<void> {
        co_await wait_readable(read_fd); // nothing to read until this frame is destroyed
        resumed_ptr->store(true);        // must NOT run
        co_return;
    });

    // Park it on the fd.
    coro_scheduler().run_ready();
    ASSERT_EQ(coro_scheduler().active_count(), 1u);
    ASSERT_EQ(ev_active_count(loop), watchers + 1) << "the awaiter armed no watcher";

    // Tear it down while the ev_io watcher is still armed: destructor must stop the watcher and the
    // frame must be reclaimed.
    coro_scheduler().destroy_all_suspended();
    EXPECT_EQ(coro_scheduler().active_count(), 0u) << "parked socket awaiter was not torn down";

    EXPECT_EQ(ev_active_count(loop), watchers) << "the destroyed awaiter's watcher is still armed";
    EXPECT_EQ(::write(write_fd, "x", 1), 1);
    qb::io::async::run_for(10ms);
    EXPECT_FALSE(resumed.load()) << "a destroyed socket awaiter coroutine wrongly resumed";

    const long after = detail::CoroutineFrameAllocator::live_frames;
    EXPECT_EQ(after, baseline) << "socket awaiter teardown leaked " << (after - baseline) << " frame(s)";

    ::close(read_fd);
    ::close(write_fd);
}

#endif // !_WIN32

// =============================================================================
// BUILT-IN timer_awaiter teardown (destructor scrub while still armed)
// =============================================================================

/**
 * @test A coroutine parked on sleep() is torn down cleanly, stopping the armed ev_timer
 * @brief Exercises timer_awaiter's destructor (unschedule + ev_timer_stop on a still-active watcher):
 *        the coroutine parks on a sleep, then destroy_all_suspended() unwinds it before any turn of the
 *        loop. The timer is off the loop's count of active watchers, the body after the sleep never runs
 *        past the deadline and the frame is reclaimed.
 */
TEST_F(CoroutineAwaiterTests, TimerAwaiterDestructorStopsArmedTimer) {
    auto *const       loop     = static_cast<struct ev_loop *>(qb::io::async::listener::current.loop());
    const unsigned    watchers = ev_active_count(loop);
    const long        baseline = detail::CoroutineFrameAllocator::live_frames;
    std::atomic<bool> resumed{false};

    auto                                        resumed_ptr = &resumed;
    const qb::io::test::coroutine_scope_cleanup cleanup20;
    coro_scheduler().spawn([resumed_ptr]() -> task<void> {
        co_await sleep(1ms); // destroyed before the loop turns: it never fires
        resumed_ptr->store(true);
        co_return;
    });

    // Park on the timer.
    coro_scheduler().run_ready();
    ASSERT_EQ(coro_scheduler().active_count(), 1u);
    ASSERT_EQ(ev_active_count(loop), watchers + 1) << "the sleep armed no timer";

    // Destroy while the ev_timer is armed: destructor stops the watcher.
    coro_scheduler().destroy_all_suspended();
    EXPECT_EQ(coro_scheduler().active_count(), 0u) << "parked timer awaiter was not torn down";

    EXPECT_EQ(ev_active_count(loop), watchers) << "the destroyed awaiter's timer is still armed";
    qb::io::async::run_for(10ms); // past its deadline
    EXPECT_FALSE(resumed.load()) << "a destroyed timer awaiter coroutine wrongly resumed";

    const long after = detail::CoroutineFrameAllocator::live_frames;
    EXPECT_EQ(after, baseline) << "timer awaiter teardown leaked " << (after - baseline) << " frame(s)";
}

/**
 * @test timer_awaiter::wake(): a sleep ended by its owner before its timer is resumed once, from the scheduler
 * @brief The coroutine parks on a long sleep whose awaiter it keeps as a local; its owner wakes it. Nothing runs
 *        inline; the next drain resumes it; the timer is stopped; a second wake() does nothing.
 */
TEST_F(CoroutineAwaiterTests, ASleepWokenByItsOwnerBeforeItsTimerIsResumedOnce) {
    timer_awaiter *parked  = nullptr;
    int            resumed = 0;

    auto                                        parked_ptr  = &parked;
    auto                                        resumed_ptr = &resumed;
    const qb::io::test::coroutine_scope_cleanup cleanup_wake1;
    coro_scheduler().spawn([parked_ptr, resumed_ptr]() -> task<void> {
        auto nap    = sleep(1h); // a timer no run reaches
        *parked_ptr = &nap;
        co_await nap;
        ++*resumed_ptr;
        co_return;
    });
    coro_scheduler().run_ready(); // park on the timer
    ASSERT_NE(parked, nullptr);
    ASSERT_TRUE(parked->started_) << "the sleep is not parked on its timer: the case tests nothing";

    // No turn of the loop from here to the resumption: the timer has no part in it.
    parked->wake();
    EXPECT_EQ(resumed, 0) << "wake() resumed the coroutine inline";
    EXPECT_FALSE(parked->started_) << "wake() left the timer armed";
    EXPECT_FALSE(ev_is_active(&parked->watcher_)) << "wake() left the timer armed";
    parked->wake(); // a second time: nothing
    coro_scheduler().run_ready();
    EXPECT_EQ(resumed, 1) << "the woken sleep was not resumed at the next drain, or more than once";
    qb::io::async::run_for(20ms);
    EXPECT_EQ(resumed, 1) << "the woken sleep was resumed again";
}

/**
 * @test timer_awaiter::wake(): the timer and the owner's wake in either order resume the coroutine once
 * @brief The timer is due when the owner wakes the sleep (the thread slept past it without running the loop), and in
 *        a second coroutine the timer has already fired -- its frame queued -- when the owner wakes it.
 */
TEST_F(CoroutineAwaiterTests, ASleepWhoseTimerFallsAsItsOwnerWakesItIsResumedOnce) {
    timer_awaiter *due = nullptr, *fired = nullptr;
    int            due_resumed = 0, fired_resumed = 0;

    auto                                        due_ptr           = &due;
    auto                                        fired_ptr         = &fired;
    auto                                        due_resumed_ptr   = &due_resumed;
    auto                                        fired_resumed_ptr = &fired_resumed;
    const qb::io::test::coroutine_scope_cleanup cleanup_wake2;
    coro_scheduler().spawn([due_ptr, due_resumed_ptr]() -> task<void> {
        auto nap = sleep(20ms);
        *due_ptr = &nap;
        co_await nap;
        ++*due_resumed_ptr;
        co_return;
    });
    coro_scheduler().run_ready();
    ASSERT_NE(due, nullptr);
    std::this_thread::sleep_for(40ms); // the timer is due; the loop has not run
    due->wake();                       // the timer is stopped before it can fall
    EXPECT_FALSE(ev_is_active(&due->watcher_));
    qb::io::async::run_for(30ms);
    EXPECT_EQ(due_resumed, 1) << "a sleep whose timer was due when its owner woke it";

    coro_scheduler().spawn([fired_ptr, fired_resumed_ptr]() -> task<void> {
        auto nap   = sleep(10ms);
        *fired_ptr = &nap;
        co_await nap;
        ++*fired_resumed_ptr;
        co_return;
    });
    coro_scheduler().run_ready();
    ASSERT_NE(fired, nullptr);
    std::this_thread::sleep_for(30ms);
    ev_run(static_cast<struct ev_loop *>(listener::current.loop()), EVRUN_NOWAIT); // libev alone: the timer fires, the frame is queued
    ASSERT_EQ(fired_resumed, 0) << "the coroutine ran with libev alone: the case tests nothing";
    fired->wake(); // after the timer: nothing more
    coro_scheduler().run_ready();
    qb::io::async::run_for(20ms);
    EXPECT_EQ(fired_resumed, 1) << "a sleep whose timer had fired when its owner woke it";
}

/**
 * @test timer_awaiter::wake(): a frame destroyed after the wake is never resumed
 * @brief The owner wakes the sleep, then the coroutine is destroyed before the scheduler runs it: the awaiter's
 *        destructor takes the queued resumption back.
 */
TEST_F(CoroutineAwaiterTests, ASleepWokenThenDestroyedIsNeverResumed) {
    const long     baseline = detail::CoroutineFrameAllocator::live_frames;
    timer_awaiter *parked   = nullptr;
    int            resumed  = 0;

    auto                                        parked_ptr  = &parked;
    auto                                        resumed_ptr = &resumed;
    const qb::io::test::coroutine_scope_cleanup cleanup_wake3;
    const auto                                  frame = coro_scheduler().spawn_tracked([](timer_awaiter **out, int *count) -> task<void> {
        auto nap = sleep(3000ms);
        *out     = &nap;
        co_await nap;
        ++*count;
        co_return;
    }(parked_ptr, resumed_ptr));
    coro_scheduler().run_ready();
    ASSERT_NE(parked, nullptr);
    parked->wake();
    coro_scheduler().cancel_spawned(frame); // destroyed while its resumption is queued
    coro_scheduler().run_ready();
    qb::io::async::run_for(10ms);
    EXPECT_EQ(resumed, 0) << "a destroyed coroutine was resumed";
    EXPECT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline) << "the woken, destroyed coroutine left a frame";
}

/**
 * @test timer_awaiter::wake(): a frame destroyed by its TASK after the wake is never resumed
 * @brief The sleep is awaited by an inner task of a spawned coroutine; the owner wakes it -- the INNER frame is queued
 *        -- and the spawned coroutine is reclaimed: `cancel_spawned()` scrubs the outer frame alone, and the inner one
 *        goes with the `task` that held it. Its queued resumption must go with it.
 */
TEST_F(CoroutineAwaiterTests, ASleepWokenThenDestroyedByItsTaskIsNeverResumed) {
    const long     baseline = detail::CoroutineFrameAllocator::live_frames;
    timer_awaiter *parked   = nullptr;
    int            resumed  = 0;

    auto                                        parked_ptr  = &parked;
    auto                                        resumed_ptr = &resumed;
    const qb::io::test::coroutine_scope_cleanup cleanup_wake4;
    const auto                                  frame = coro_scheduler().spawn_tracked([](timer_awaiter **out, int *count) -> task<void> {
        co_await [](timer_awaiter **inner_out, int *inner_count) -> task<void> {
            auto nap   = sleep(3000ms);
            *inner_out = &nap;
            co_await nap;
            ++*inner_count;
        }(out, count);
        ++*count;
    }(parked_ptr, resumed_ptr));
    coro_scheduler().run_ready();
    ASSERT_NE(parked, nullptr);
    ASSERT_TRUE(parked->started_) << "the sleep is not parked on its timer: the case tests nothing";
    parked->wake(); // the inner frame is queued
    ASSERT_EQ(coro_scheduler().pending_count(), 1u) << "the woken sleep is not what waits to run: the case tests nothing";
    coro_scheduler().cancel_spawned(frame); // the outer frame; the inner one goes with its task
    EXPECT_EQ(coro_scheduler().pending_count(), 0u) << "the resumption of the coroutine destroyed with its task is still queued";
    coro_scheduler().run_ready();
    qb::io::async::run_for(10ms);
    EXPECT_EQ(resumed, 0) << "a coroutine destroyed with its task was resumed";
    EXPECT_EQ(detail::CoroutineFrameAllocator::live_frames, baseline) << "the woken, destroyed coroutines left a frame";
}

/**
 * @test timer_awaiter::wake(): a sleep woken before its coroutine awaits it does not suspend
 * @brief The coroutine hands its sleep to its owner and yields first; the owner wakes the sleep; when the coroutine
 *        awaits it, it goes on in the same step -- no timer armed (the timer is armed only in await_suspend(), which runs
 *        only when await_ready() is false: the case reads await_ready() as the coroutine awaits), nothing queued.
 */
TEST_F(CoroutineAwaiterTests, ASleepWokenBeforeItIsAwaitedDoesNotSuspend) {
    timer_awaiter *exposed = nullptr;
    int            resumed = 0;
    bool           ready   = false; // await_ready() read in the frame as it awaits: true, so await_suspend() -- the
                                    // only place the timer is started -- never runs

    auto                                        exposed_ptr = &exposed;
    auto                                        resumed_ptr = &resumed;
    auto                                        ready_ptr   = &ready;
    const qb::io::test::coroutine_scope_cleanup cleanup_wake5;
    coro_scheduler().spawn([exposed_ptr, resumed_ptr, ready_ptr]() -> task<void> {
        auto nap     = sleep(3000ms);
        *exposed_ptr = &nap;
        co_await sleep(0ms); // a yield: its owner wakes the sleep before it is awaited
        *ready_ptr = nap.await_ready();
        co_await nap;
        ++*resumed_ptr;
        co_return;
    });
    coro_scheduler().run_ready(1); // up to the yield
    ASSERT_NE(exposed, nullptr);
    ASSERT_EQ(resumed, 0) << "the coroutine did not stop at its yield: the case tests nothing";
    exposed->wake();
    EXPECT_EQ(coro_scheduler().pending_count(), 1u) << "wake() queued something: only the yield waits to run";
    coro_scheduler().run_ready(1); // the yield's step: it awaits the woken sleep
    EXPECT_EQ(resumed, 1) << "the sleep woken before it was awaited suspended";
    EXPECT_TRUE(ready) << "the woken sleep was not ready when awaited: await_suspend() armed its timer";
}

/**
 * @test timer_awaiter: a sleep resumed by its handle, its timer not fallen, is no longer counted as suspended
 * @brief The timer takes the frame out of the suspended set as it falls. A frame its owner queues by handle has not been
 *        taken out: the resumption does it, or a later `destroy_all_suspended()` would destroy a frame that has gone on.
 */
TEST_F(CoroutineAwaiterTests, ASleepResumedByItsHandleLeavesTheSuspendedSet) {
    timer_awaiter *parked = nullptr;
    std::size_t    left   = 99;

    auto                                        parked_ptr = &parked;
    auto                                        left_ptr   = &left;
    const qb::io::test::coroutine_scope_cleanup cleanup_handle1;
    coro_scheduler().spawn([parked_ptr, left_ptr]() -> task<void> {
        auto nap    = sleep(3000ms); // a timer we will not let fire
        *parked_ptr = &nap;
        co_await nap;
        *left_ptr = coro_scheduler().active_count(); // the frame runs: neither queued nor suspended
        co_return;
    });
    coro_scheduler().run_ready();
    ASSERT_NE(parked, nullptr);
    ASSERT_TRUE(parked->started_) << "the sleep is not parked on its timer: the case tests nothing";
    ASSERT_EQ(coro_scheduler().active_count(), 1u);
    coro_scheduler().schedule_resume(parked->handle_);
    coro_scheduler().run_ready();
    EXPECT_EQ(left, 0u) << "the sleep that has gone on is still in the suspended set";
}

/**
 * @test timer_awaiter::wake(): a sleep(0) is a yield, not a timer -- wake() does nothing to it, and it still yields once
 * @brief The coroutine hands its sleep(0) to its owner and yields first; the owner wakes it; awaiting it still yields:
 *        the coroutine goes on at the next step, not in this one.
 */
TEST_F(CoroutineAwaiterTests, AWokenSleepZeroStillYields) {
    timer_awaiter *exposed = nullptr;
    int            step    = 0;

    auto                                        exposed_ptr = &exposed;
    auto                                        step_ptr    = &step;
    const qb::io::test::coroutine_scope_cleanup cleanup_wake6;
    coro_scheduler().spawn([exposed_ptr, step_ptr]() -> task<void> {
        auto yield   = sleep(0ms);
        *exposed_ptr = &yield;
        co_await sleep(0ms); // its owner wakes the sleep(0) before it is awaited
        *step_ptr = 1;
        co_await yield;
        *step_ptr = 2;
        co_return;
    });
    coro_scheduler().run_ready(1);
    ASSERT_NE(exposed, nullptr);
    ASSERT_EQ(step, 0) << "the coroutine did not stop at its first yield: the case tests nothing";
    exposed->wake();
    coro_scheduler().run_ready(1);
    EXPECT_EQ(step, 1) << "the woken sleep(0) did not yield";
    coro_scheduler().run_ready(1);
    EXPECT_EQ(step, 2);
}

// =============================================================================
// async_awaiter<T> — the callback → co_await bridge
// =============================================================================

/**
 * @test The documented async_awaiter<T> bridge compiles and delivers its result
 * @brief Regression: awaiter_base::await_resume() used to be `virtual void`, which made
 *        async_awaiter<T>'s `T await_resume()` an ill-formed override — every non-void
 *        instantiation was a HARD COMPILE ERROR ("virtual function 'await_resume' has a
 *        different return type"). The type is public, documented API (llm/qb.llm.api.md,
 *        qb/readme/3_qb_io/coroutines.md) but was instantiated nowhere in the tree, so
 *        nothing caught it. This test is the instantiation that keeps it buildable —
 *        for a trivially-copyable result AND a non-trivial one — and pins the contract
 *        that the value handed to the callback is what `co_await` yields.
 */
TEST_F(CoroutineAwaiterTests, AsyncAwaiterBridgesACallbackResult) {
    std::atomic<int>         got_int{0};
    std::atomic<bool>        done{false};
    std::string              got_string;
    std::function<void(int)> deferred_cb; // proves the deferred (not-inline) completion path

    auto *got_int_ptr     = &got_int;
    auto *done_ptr        = &done;
    auto *got_string_ptr  = &got_string;
    auto *deferred_cb_ptr = &deferred_cb;

    const qb::io::test::coroutine_scope_cleanup cleanup21;
    coro_scheduler().spawn([got_int_ptr, done_ptr, got_string_ptr, deferred_cb_ptr]() -> task<void> {
        // (a) callback invoked synchronously from inside await_suspend
        got_string_ptr->assign(co_await async_awaiter<std::string>([](auto cb) { cb(std::string("hello")); }));
        // (b) callback stashed and invoked later, from the loop
        got_int_ptr->store(co_await async_awaiter<int>([deferred_cb_ptr](auto cb) { *deferred_cb_ptr = std::move(cb); }));
        done_ptr->store(true);
        co_return;
    });

    // Drive (a); the coroutine then parks inside (b) waiting on the stashed callback.
    EXPECT_TRUE(pump_until([&] { return static_cast<bool>(deferred_cb); })) << "async_awaiter never reached the deferred stage";
    EXPECT_EQ(got_string, "hello") << "synchronously-completed async_awaiter lost its result";
    EXPECT_FALSE(done.load()) << "the coroutine resumed before its deferred callback fired";

    deferred_cb(42); // complete the deferred operation
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "deferred async_awaiter never resumed";
    EXPECT_EQ(got_int.load(), 42) << "deferred async_awaiter delivered the wrong result";
}

// =============================================================================
// A WAIT THAT ENDED, RESUMED BY ITS HANDLE BEFORE THE DRAIN REACHES IT
// =============================================================================

namespace awaiter_protocol_test {

/// What queued the coroutine: its timer, its descriptor's watcher, or `sleep(0)` itself, which is one turn of the queue.
enum class wait_kind { timer, socket, turn };
/// What the coroutine does once its first wait is over.
enum class next_step { sleeps, receives, waits_on_its_own, ends };

inline std::string
name_of(wait_kind const kind) {
    return kind == wait_kind::timer ? "ASleep" : kind == wait_kind::socket ? "ASocketWait" : "ATurn";
}
inline std::string
name_of(next_step const next) {
    return next == next_step::sleeps             ? "ThenSleeps"
           : next == next_step::receives         ? "ThenReceives"
           : next == next_step::waits_on_its_own ? "ThenWaitsOnItsOwn"
                                                 : "ThenEnds";
}

/// An awaitable of the program's own: nothing of qb wakes it.
struct own_wait {
    std::coroutine_handle<> &parked;
    [[nodiscard]] bool
    await_ready() const noexcept {
        return false;
    }
    void
    await_suspend(std::coroutine_handle<> h) noexcept {
        parked = h;
    }
    void
    await_resume() const noexcept {}
};

struct two_waits {
    awaiter_base           *first = nullptr; ///< the first wait's awaiter while the coroutine is parked on it
    channel<int>            open{0};         ///< nobody ever sends
    int                     read_fd   = -1;  ///< readable from the start
    int                     went_on   = 0;   ///< times the coroutine went past its first wait
    int                     came_back = 0;   ///< times it went past what it waits for next, which nothing ends
    char                   *held      = nullptr;
    std::coroutine_handle<> own{};
};

/// Its frame is larger than the frame pool's largest, so that it goes back to the allocator when it is destroyed: a read
/// of it after that is AddressSanitizer's to see.
inline task<void>
waits_then(two_waits &w, wait_kind const kind, next_step const next) {
    char room[8192];
    room[0] = 1;
    w.held  = room;
    switch (kind) {
        case wait_kind::socket: {
            auto wait = wait_readable(w.read_fd);
            w.first   = &wait;
            co_await wait;
            break;
        }
        case wait_kind::timer:
        case wait_kind::turn: {
            auto nap = sleep(kind == wait_kind::timer ? 1ms : 0ms);
            w.first  = &nap;
            co_await nap;
            break;
        }
    }
    w.first = nullptr;
    ++w.went_on;
    switch (next) {
        case next_step::sleeps:
            co_await sleep(3600s);
            ++w.came_back;
            break;
        case next_step::receives:
            (void) co_await w.open.recv();
            ++w.came_back;
            break;
        case next_step::waits_on_its_own:
            co_await own_wait{w.own};
            ++w.came_back;
            break;
        case next_step::ends:
            break;
    }
    w.held[1] = w.held[0];
}

/// The first wait's awaiter is a local that outlives the second wait.
inline task<void>
keeps_its_awaiter(two_waits &w, wait_kind const kind) {
    if (kind == wait_kind::socket) {
        auto wait = wait_readable(w.read_fd);
        w.first   = &wait;
        co_await wait;
        ++w.went_on;
        co_await own_wait{w.own};
        ++w.came_back;
    } else {
        auto nap = sleep(kind == wait_kind::timer ? 1ms : 0ms);
        w.first  = &nap;
        co_await nap;
        ++w.went_on;
        co_await own_wait{w.own};
        ++w.came_back;
    }
}

/// The loop alone, which drains nothing: the watcher of the first wait falls and queues the coroutine.
inline void
let_the_watcher_fall(two_waits const &w) {
    while (!w.first->ready_)
        ev_run(static_cast<struct ev_loop *>(listener::current.loop()), EVRUN_ONCE);
}

} // namespace awaiter_protocol_test

using awaiter_protocol_test::next_step;
using awaiter_protocol_test::two_waits;
using awaiter_protocol_test::wait_kind;

class AWaitThatEndedTests : public CoroutineAwaiterTests {
protected:
    two_waits   w;
    task<void>  held;
    std::size_t queued = 0; ///< the coroutines queued besides the one under test

    void
    SetUp() override {
        CoroutineAwaiterTests::SetUp();
#if !defined(_WIN32)
        ASSERT_EQ(::pipe(_fds), 0);
        ASSERT_EQ(::write(_fds[1], "x", 1), 1);
        w.read_fd = _fds[0];
#endif
    }

    void
    TearDown() override {
        held = {};
        CoroutineAwaiterTests::TearDown();
#if !defined(_WIN32)
        ::close(_fds[0]);
        ::close(_fds[1]);
#endif
    }

    /// Parks the coroutine on its first wait and lets that wait end: the coroutine is queued, and nothing has resumed it.
    void
    park_and_queue(task<void> coroutine, wait_kind const kind) {
        held = std::move(coroutine);
        held.handle().resume();
        ASSERT_NE(w.first, nullptr);
        ASSERT_EQ(w.went_on, 0);
        if (kind != wait_kind::turn)
            awaiter_protocol_test::let_the_watcher_fall(w);
        ASSERT_EQ(coro_scheduler().pending_count(), queued + 1) << "the coroutine is not queued: the case tests nothing";
        ASSERT_EQ(w.went_on, 0) << "the coroutine was resumed already: the case tests nothing";
    }

    /// Whoever holds the coroutine resumes it by its handle, then the scheduler drains what it has.
    void
    resume_by_hand_then_drain() {
        held.handle().resume();
        EXPECT_EQ(w.went_on, 1);
        EXPECT_EQ(coro_scheduler().pending_count(), queued) << "a coroutine that went on is still queued for the wait it left";
        if (held.handle().done())
            held = {}; // it ended: its owner drops it
        for (int turn = 0; turn < 3; ++turn)
            coro_scheduler().run_ready();
        EXPECT_EQ(w.went_on, 1);
        EXPECT_EQ(w.came_back, 0) << "the drain resumed it a second time, in a wait nothing ended";
    }

private:
#if !defined(_WIN32)
    int _fds[2]{-1, -1};
#endif
};

class AWaitThatEndedThen
    : public AWaitThatEndedTests
    , public ::testing::WithParamInterface<std::tuple<wait_kind, next_step>> {};

/**
 * @test A wait that ended and queued its coroutine, which is resumed by its handle before the drain reaches it
 * @brief The coroutine has gone on: the drain does not resume it for that wait, whatever it does next. Resumed twice, a
 *        `sleep()` of an hour ends at once, a `recv()` on an open channel answers that it is closed, a wait of the
 *        program's own ends though nobody ended it, and a coroutine that has ended is read after its frame is freed.
 */
TEST_P(AWaitThatEndedThen, IsResumedOnce) {
    auto const [kind, next] = GetParam();
    ASSERT_NO_FATAL_FAILURE(park_and_queue(awaiter_protocol_test::waits_then(w, kind, next), kind));
    resume_by_hand_then_drain();
}

class AKeptAwaiterOf
    : public AWaitThatEndedTests
    , public ::testing::WithParamInterface<wait_kind> {};

/**
 * @test The same, the awaiter kept in a local that outlives the coroutine's next wait
 * @brief What the wait left in the queue is taken out when the coroutine goes on, not when the awaiter is destroyed.
 */
TEST_P(AKeptAwaiterOf, AWaitThatEndedIsResumedOnce) {
    ASSERT_NO_FATAL_FAILURE(park_and_queue(awaiter_protocol_test::keeps_its_awaiter(w, GetParam()), GetParam()));
    resume_by_hand_then_drain();
}

/**
 * @test The same, the coroutine queued by its owner and not by its timer or its descriptor
 * @brief `schedule_resume()` queues a coroutine whose wait has not ended; resumed by its handle first, it is not resumed
 *        for it again, and its watcher never falls.
 */
TEST_P(AKeptAwaiterOf, AWaitItsOwnerQueuedIsResumedOnce) {
    held = awaiter_protocol_test::keeps_its_awaiter(w, GetParam());
    held.handle().resume();
    ASSERT_FALSE(w.first->ready_);
    coro_scheduler().schedule_resume(held.handle());
    ASSERT_EQ(coro_scheduler().pending_count(), 1u);
    resume_by_hand_then_drain();
}

/**
 * @test The same, the owner having queued the coroutine before its watcher fell
 * @brief The watcher finds it queued and adds nothing: the one entry is the owner's, and it goes with the wait.
 */
TEST_P(AKeptAwaiterOf, AWaitItsOwnerQueuedThatThenEndedIsResumedOnce) {
    held = awaiter_protocol_test::keeps_its_awaiter(w, GetParam());
    held.handle().resume();
    coro_scheduler().schedule_resume(held.handle());
    if (GetParam() != wait_kind::turn)
        awaiter_protocol_test::let_the_watcher_fall(w);
    ASSERT_EQ(coro_scheduler().pending_count(), 1u);
    resume_by_hand_then_drain();
}

/**
 * @test The same, the ready queue having grown since the wait ended
 * @brief The queue has popped a thousand coroutines before, then doubles with this one in it: the place the wait kept is
 *        still its own.
 */
TEST_P(AKeptAwaiterOf, AWaitThatEndedBeforeTheQueueGrewIsResumedOnce) {
    auto const one_turn = []() -> task<void> {
        co_return;
    };
    for (int i = 0; i < 1000; ++i) {
        coro_scheduler().spawn(one_turn);
        ASSERT_EQ(coro_scheduler().run_ready(), 1u);
    }
    ASSERT_NO_FATAL_FAILURE(park_and_queue(awaiter_protocol_test::keeps_its_awaiter(w, GetParam()), GetParam()));
    for (queued = 0; queued < 200; ++queued)
        coro_scheduler().spawn(one_turn);
    held.handle().resume();
    EXPECT_EQ(coro_scheduler().pending_count(), queued) << "a coroutine that went on is still queued for the wait it left";
    EXPECT_EQ(coro_scheduler().run_ready(), queued);
    EXPECT_EQ(w.came_back, 0) << "the drain resumed it a second time, in a wait nothing ended";
}

#if defined(_WIN32) // no pipe there that a loop can watch
#define QB_TEST_WAIT_KINDS wait_kind::timer, wait_kind::turn
#else
#define QB_TEST_WAIT_KINDS wait_kind::timer, wait_kind::socket, wait_kind::turn
#endif
INSTANTIATE_TEST_SUITE_P(EachWaitAndWhatFollows, AWaitThatEndedThen,
                         ::testing::Combine(::testing::Values(QB_TEST_WAIT_KINDS),
                                            ::testing::Values(next_step::sleeps, next_step::receives, next_step::waits_on_its_own,
                                                              next_step::ends)),
                         [](auto const &info) {
                             return awaiter_protocol_test::name_of(std::get<0>(info.param))
                                    + awaiter_protocol_test::name_of(std::get<1>(info.param));
                         });
INSTANTIATE_TEST_SUITE_P(EachWait, AKeptAwaiterOf, ::testing::Values(QB_TEST_WAIT_KINDS),
                         [](auto const &info) { return awaiter_protocol_test::name_of(info.param); });

/**
 * @test The same, the wait having ended while another scheduler of the thread was the current one
 * @brief A watcher queues its coroutine on the scheduler current when it falls: that one forgets it, not the one the wait
 *        began on.
 */
TEST_F(AWaitThatEndedTests, AWaitThatEndedOnAnotherSchedulerIsResumedOnce) {
    CoroutineScheduler &own = coro_scheduler();
    CoroutineScheduler  other;
    held = awaiter_protocol_test::keeps_its_awaiter(w, wait_kind::timer);
    held.handle().resume();
    CoroutineScheduler::set_current(&other);
    awaiter_protocol_test::let_the_watcher_fall(w);
    CoroutineScheduler::set_current(&own);
    ASSERT_EQ(other.pending_count(), 1u) << "the coroutine is not queued there: the case tests nothing";
    held.handle().resume();
    EXPECT_EQ(other.pending_count(), 0u) << "a coroutine that went on is still queued for the wait it left";
    other.run_ready();
    own.run_ready();
    EXPECT_EQ(w.went_on, 1);
    EXPECT_EQ(w.came_back, 0) << "the drain resumed it a second time, in a wait nothing ended";
}

/**
 * @test The usual order is not touched: a coroutine the drain resumes waits again and is resumed for that wait too
 * @brief Each of a thousand sleeps in a row ends once, the queue turning and growing meanwhile.
 */
TEST_F(AWaitThatEndedTests, AWaitTheDrainResumesLeavesTheNextOneItsPlace) {
    int  turns     = 0;
    auto turns_ptr = &turns;
    coro_scheduler().spawn([turns_ptr]() -> task<void> {
        auto kept = sleep(0ms); // destroyed after every wait below
        co_await kept;
        for (int i = 0; i < 1000; ++i) {
            co_await sleep(0ms);
            ++*turns_ptr;
        }
    });
    coro_scheduler().run_ready();
    EXPECT_EQ(turns, 1000);
    EXPECT_EQ(coro_scheduler().pending_count(), 0u);
}
