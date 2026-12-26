/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/coroutine/channel-sync-ops.cpp
 * @brief Channel operations and the lifetime of a wake on the coroutine ready queue.
 *
 * The unit half of the former monolithic test-coroutine-channel.cpp split (the async half
 * lives in system/coroutine/channel-async.cpp; the UAF/lifetime regressions in
 * system/coroutine/channel-lifetime.cpp). The first group exercises the channel's
 * *spawn-free synchronous methods* — the paths that complete entirely on the calling
 * thread without ever suspending a coroutine: `try_send` (copy + move overloads),
 * `try_recv`, `size`/`capacity`/`empty`, `close`/`is_closed`, the non-blocking
 * `channel_range` drain iterator, the `make_channel` factory, and `register_select_waiter`
 * (the synchronous select-registration path that resolves a buffered-or-closed channel
 * immediately). These never touch a timer or park on the scheduler, so they are
 * deterministic pure logic: no `pump_until`, no `run_for`, no sleeps. We still call
 * `reset_async_context()` in SetUp because `try_send`/`try_recv` route a freed buffer slot
 * through `schedule_via_current` when a (here always-absent) receiver is queued — the TLS
 * scheduler must exist for that call to resolve.
 *
 * Assertion bar: every capacity/close/select contract is pinned to exact values
 * (the resolved winner index, the `std::any_cast` value, `closed`, `empty()`), not a
 * size-only smoke check.
 */

#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async/coroutine.h>

#include "../../shared/coroutine_test_support.h"

using namespace qb::io::async;

namespace {

class ChannelSyncOps : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }
};

} // namespace

// ---------------------------------------------------------------------------
// try_send — capacity, full, closed, copy + move overloads
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, TrySendBufferedRespectsCapacity) {
    channel<int> ch(2);

    EXPECT_TRUE(ch.try_send(1));
    EXPECT_TRUE(ch.try_send(2));
    EXPECT_FALSE(ch.try_send(3)) << "buffer full -> try_send must fail";

    EXPECT_EQ(ch.size(), 2u);
}

TEST_F(ChannelSyncOps, TrySendReportsClosedAndFullForCopyAndMove) {
    channel<std::string> ch(1);
    const std::string    first  = "first";
    const std::string    second = "second";

    // Copy overload: first fits, second overflows the cap-1 buffer.
    EXPECT_TRUE(ch.try_send(first));
    EXPECT_FALSE(ch.try_send(second));
    // Move overload: also rejected while full.
    EXPECT_FALSE(ch.try_send(std::string{"third"}));

    ch.close();

    // Both overloads reject on a closed channel.
    EXPECT_FALSE(ch.try_send(second));
    EXPECT_FALSE(ch.try_send(std::string{"closed-move"}));
}

// ---------------------------------------------------------------------------
// try_recv — value then empty
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, TryReceiveReturnsValueThenEmpty) {
    channel<int> ch(2);

    ASSERT_TRUE(ch.try_send(42));

    auto val = ch.try_recv();
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, 42);

    auto empty = ch.try_recv();
    EXPECT_FALSE(empty.has_value());
}

// ---------------------------------------------------------------------------
// capacity / size / empty bookkeeping
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, CapacitySizeEmptyBookkeeping) {
    channel<int> ch(3);

    EXPECT_EQ(ch.capacity(), 3u);
    EXPECT_EQ(ch.size(), 0u);
    EXPECT_TRUE(ch.empty());

    ASSERT_TRUE(ch.try_send(1));
    ASSERT_TRUE(ch.try_send(2));
    ASSERT_TRUE(ch.try_send(3));

    EXPECT_EQ(ch.size(), 3u);
    EXPECT_FALSE(ch.empty());
}

// ---------------------------------------------------------------------------
// close — idempotent flag flip; receive/send on closed
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, CloseFlipsIsClosedAndIsIdempotent) {
    channel<int> ch(5);

    EXPECT_FALSE(ch.is_closed());
    ch.close();
    EXPECT_TRUE(ch.is_closed());
    ch.close(); // idempotent — must not assert/throw
    EXPECT_TRUE(ch.is_closed());
}

TEST_F(ChannelSyncOps, ReceiveFromClosedEmptyReturnsNullopt) {
    channel<int> ch(5);
    ch.close();

    auto result = ch.try_recv();
    EXPECT_FALSE(result.has_value());
}

TEST_F(ChannelSyncOps, TrySendToClosedReturnsFalse) {
    channel<int> ch(5);
    ASSERT_TRUE(ch.try_send(1));
    ch.close();

    EXPECT_FALSE(ch.try_send(2));
    // The value buffered before close stays drainable.
    EXPECT_EQ(ch.size(), 1u);
}

// ---------------------------------------------------------------------------
// channel_range — non-blocking drain of buffered items only
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, ChannelRangeIteratesBufferedItemsInOrder) {
    channel<int> ch(10);
    ASSERT_TRUE(ch.try_send(1));
    ASSERT_TRUE(ch.try_send(2));
    ASSERT_TRUE(ch.try_send(3));

    std::vector<int> collected;
    for (auto val : channel_range(ch))
        collected.push_back(val);

    EXPECT_EQ(collected, (std::vector<int>{1, 2, 3}));
    EXPECT_TRUE(ch.empty()) << "channel_range must drain every buffered item";
}

TEST_F(ChannelSyncOps, ChannelRangeOverEmptyChannelYieldsNothing) {
    channel<int>     ch(10);
    std::vector<int> collected;
    for (auto val : channel_range(ch))
        collected.push_back(val);

    EXPECT_TRUE(collected.empty());
}

// ---------------------------------------------------------------------------
// make_channel factory
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, MakeChannelFactoryProducesUsableChannel) {
    auto ch = make_channel<std::string>(5);
    ASSERT_NE(ch, nullptr);
    EXPECT_EQ(ch->capacity(), 5u);

    ASSERT_TRUE(ch->try_send("hello"));
    auto val = ch->try_recv();
    ASSERT_TRUE(val.has_value());
    EXPECT_EQ(*val, "hello");
}

// ---------------------------------------------------------------------------
// register_select_waiter — synchronous resolution of buffered / closed channels
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, RegisterSelectWaiterResolvesBufferedChannelImmediately) {
    channel_select_state       state; // Huly QB-273: the caller's, by value, declared before the channel
    channel<int>::select_entry node;  // and the caller's node, linked into the channel's list while parked
    channel<int>               buffered(2);

    ASSERT_TRUE(buffered.try_send(42));
    buffered.register_select_waiter(node, state, /*idx=*/3);

    EXPECT_TRUE(state.resolved);
    EXPECT_FALSE(state.closed);
    EXPECT_EQ(state.winner, 3u);
    ASSERT_TRUE(state.value.has_value());
    EXPECT_EQ(std::any_cast<int>(state.value), 42);
    EXPECT_TRUE(buffered.empty()) << "the buffered value must be consumed into the select state";
}

TEST_F(ChannelSyncOps, RegisterSelectWaiterResolvesClosedChannelAsClosed) {
    channel_select_state       state; // Huly QB-273: the caller's, by value, declared before the channel
    channel<int>::select_entry node;  // and the caller's node, linked into the channel's list while parked
    channel<int>               closed(1);

    closed.close();
    closed.register_select_waiter(node, state, /*idx=*/1);

    EXPECT_TRUE(state.resolved);
    EXPECT_TRUE(state.closed);
    EXPECT_EQ(state.winner, 1u);
    EXPECT_FALSE(state.value.has_value());
}

// The select awaiters are neither copyable nor movable (Huly QB-302): the destructor resolves the state a copy
// shared, so a copy -- or a "move", which was one -- destroyed first made every channel skip the live select,
// and its coroutine never resumed. A compile-time oracle: select() returns a prvalue.
TEST_F(ChannelSyncOps, SelectAwaitersAreNeitherCopyableNorMovable) {
    using select_t        = decltype(qb::io::async::select(std::declval<channel<int> &>(), std::declval<channel<std::string> &>()));
    using select_vector_t = decltype(qb::io::async::select(std::declval<std::vector<channel<int> *>>()));
    static_assert(!std::is_copy_constructible_v<select_t> && !std::is_move_constructible_v<select_t>);
    static_assert(!std::is_copy_assignable_v<select_t> && !std::is_move_assignable_v<select_t>);
    static_assert(!std::is_copy_constructible_v<select_vector_t> && !std::is_move_constructible_v<select_vector_t>);
    static_assert(!std::is_copy_assignable_v<select_vector_t> && !std::is_move_assignable_v<select_vector_t>);
}

// The send and receive awaiters are neither copyable nor movable (Huly QB-1000): each queues its own address -- the
// value, the result slot, the completion flag -- and its destructor retracts its handle or hands an abandoned payload
// back, so a copy destroyed first retracted the live operation. A compile-time oracle; `int` exposes the implicit
// copy a move-only payload hides. send() and recv() return prvalues.
TEST_F(ChannelSyncOps, SendAndRecvAwaitersAreNeitherCopyableNorMovable) {
    using send_t = decltype(std::declval<channel<int> &>().send(1));
    using recv_t = decltype(std::declval<channel<int> &>().recv());
    static_assert(!std::is_copy_constructible_v<send_t> && !std::is_move_constructible_v<send_t>);
    static_assert(!std::is_copy_assignable_v<send_t> && !std::is_move_assignable_v<send_t>);
    static_assert(!std::is_copy_constructible_v<recv_t> && !std::is_move_constructible_v<recv_t>);
    static_assert(!std::is_copy_assignable_v<recv_t> && !std::is_move_assignable_v<recv_t>);
}

// try_send must hand its value to a PARKED select waiter, mirroring the coroutine send() path.
// Regression for the cap-0 rendezvous gap: try_send only checked the receivers' list + the buffer, so
// with a parked select()/recv_for() waiter and no usable buffer (cap 0) it returned false and the
// rendezvous deadlocked, even though a partner was ready.
TEST_F(ChannelSyncOps, TrySendSatisfiesParkedSelectWaiterOnRendezvousChannel) {
    channel_select_state       state; // Huly QB-273: the caller's, by value, declared before the channel
    channel<int>::select_entry node;  // and the caller's node, linked into the channel's list while parked
    channel<int>               ch(0); // cap-0 rendezvous: no buffer — a sender must hand off directly

    ch.register_select_waiter(node, state, /*idx=*/7); // empty channel, no recv waiter -> parks
    ASSERT_FALSE(state.resolved) << "select waiter must park on an empty rendezvous channel";

    EXPECT_TRUE(ch.try_send(99)) << "try_send must satisfy a parked select waiter on a cap-0 channel (pre-fix returned false)";
    EXPECT_TRUE(state.resolved);
    EXPECT_FALSE(state.closed);
    EXPECT_EQ(state.winner, 7u);
    ASSERT_TRUE(state.value.has_value());
    EXPECT_EQ(std::any_cast<int>(state.value), 99);
    EXPECT_TRUE(ch.empty()) << "the value went to the select waiter, not the buffer";
}

// The move overload of try_send must satisfy a parked select waiter too.
TEST_F(ChannelSyncOps, TrySendMoveSatisfiesParkedSelectWaiter) {
    channel_select_state               state; // Huly QB-273: the caller's, by value, declared before the channel
    channel<std::string>::select_entry node;  // and the caller's node, linked into the channel's list while parked
    channel<std::string>               ch(0);

    ch.register_select_waiter(node, state, /*idx=*/2);
    ASSERT_FALSE(state.resolved);

    std::string v = "handoff";
    EXPECT_TRUE(ch.try_send(std::move(v)));
    EXPECT_TRUE(state.resolved);
    EXPECT_EQ(state.winner, 2u);
    ASSERT_TRUE(state.value.has_value());
    EXPECT_EQ(std::any_cast<std::string>(state.value), "handoff");
}

// ---------------------------------------------------------------------------
// Huly QB-273: a registration points at the caller's state, the caller retracts it, and the census
// reads the live population of the rings -- never a history.
// ---------------------------------------------------------------------------

TEST_F(ChannelSyncOps, WaiterCensusCountsAParkedRegistrationUntilItIsRetracted) {
    channel_select_state       state; // declared first: outlives the channel it registers on
    channel<int>::select_entry node;  // the caller's node, linked into the channel's list while parked
    channel<int>               ch(0);

    EXPECT_EQ(ch.waiter_census().selects, 0u);
    EXPECT_EQ(ch.waiter_census().senders, 0u);
    EXPECT_EQ(ch.waiter_census().receivers, 0u);

    EXPECT_TRUE(*ch.liveness()) << "the liveness token of a live channel reads true";
    ch.register_select_waiter(node, state, 0); // empty rendezvous channel: parks
    EXPECT_FALSE(state.resolved);
    EXPECT_TRUE(node.linked);
    EXPECT_EQ(ch.waiter_census().selects, 1u);

    ch.unregister_select_waiter(node);
    EXPECT_FALSE(node.linked);
    EXPECT_EQ(ch.waiter_census().selects, 0u);
    ch.unregister_select_waiter(node); // idempotent: nothing left to unlink
    EXPECT_EQ(ch.waiter_census().selects, 0u);

    EXPECT_FALSE(ch.try_send(1)) << "no receiver, no buffer: the retracted registration must not take the value";
    EXPECT_FALSE(state.resolved);
}

TEST_F(ChannelSyncOps, RegisterSelectWaiterSkipsAStateAlreadyResolved) {
    channel_select_state       state;
    channel<int>::select_entry node;
    channel<int>               ch(0);

    state.resolve(4, std::any(1)); // an earlier channel of the same select delivered during the registration
    ch.register_select_waiter(node, state, 0);
    EXPECT_FALSE(node.linked) << "a node for a resolved state is dead on arrival: not linked";
    EXPECT_EQ(ch.waiter_census().selects, 0u);
    EXPECT_EQ(state.winner, 4u);
}

TEST_F(ChannelSyncOps, CloseDropsEveryRegistrationAndResolvesItClosed) {
    channel_select_state       state;
    channel<int>::select_entry node;
    channel<int>               ch(0);

    ch.register_select_waiter(node, state, 2);
    ASSERT_EQ(ch.waiter_census().selects, 1u);
    ch.close();
    EXPECT_FALSE(node.linked) << "close() unlinks every node, so no destructor has anything left to retract";
    EXPECT_EQ(ch.waiter_census().selects, 0u);
    EXPECT_TRUE(state.resolved);
    EXPECT_TRUE(state.closed);
    EXPECT_EQ(state.winner, 2u);
}

namespace channel_sync_ops_test {

// A copyable payload whose copy throws while `armed`: try_send(const T&) copies it into the select waiter's std::any.
struct copy_throws {
    int                v     = 0;
    static inline bool armed = false;

    explicit copy_throws(int x)
        : v(x) {}
    copy_throws(copy_throws const &o)
        : v(o.v) {
        if (armed)
            throw std::runtime_error("copy_throws: armed");
    }
    copy_throws(copy_throws &&) noexcept            = default;
    copy_throws &operator=(copy_throws const &)     = default;
    copy_throws &operator=(copy_throws &&) noexcept = default;
};

struct arm_guard {
    arm_guard() {
        copy_throws::armed = true;
    }
    ~arm_guard() {
        copy_throws::armed = false;
    }
    arm_guard(arm_guard const &)            = delete;
    arm_guard &operator=(arm_guard const &) = delete;
};

} // namespace channel_sync_ops_test

// The select hand-off builds the waiter's std::any BEFORE it unlinks the node (Huly QB-273): a copy that throws
// leaves the select parked and linked, and the exception to the sender. Unlinked first, the node was gone and its
// state never resolved -- a single-channel select parked for good, for a send that had failed.
TEST_F(ChannelSyncOps, ASelectHandOffWhoseCopyThrowsLeavesTheWaiterParkedAndLinked) {
    using channel_sync_ops_test::copy_throws;
    channel_select_state               state;
    channel<copy_throws>::select_entry node;
    channel<copy_throws>               ch(0);

    ch.register_select_waiter(node, state, 3); // empty rendezvous channel: parks
    ASSERT_TRUE(node.linked);
    copy_throws const value{7};
    {
        channel_sync_ops_test::arm_guard armed;
        EXPECT_THROW((void) ch.try_send(value), std::runtime_error) << "the sender sees its payload's exception";
    }
    EXPECT_TRUE(node.linked) << "a hand-off that threw must leave the waiter linked";
    EXPECT_FALSE(state.resolved) << "and unresolved";
    EXPECT_EQ(ch.waiter_census().selects, 1u);

    EXPECT_TRUE(ch.try_send(value)) << "the waiter is still there for the next send";
    EXPECT_TRUE(state.resolved);
    EXPECT_EQ(state.winner, 3u);
    ASSERT_TRUE(state.value.has_value());
    EXPECT_EQ(std::any_cast<copy_throws>(state.value).v, 7);
    EXPECT_FALSE(node.linked);
}

#ifndef NDEBUG
// The select registration's caller errors are asserted in a debug build (Huly QB-273): a node registered while still
// linked, or retracted from a channel it is not linked into, would rewrite that channel's list and counter in
// silence. The child is re-executed ("threadsafe"); the patterns are substrings of the assertions' own text.
TEST(ChannelSelectRegistrationDeathTest, RegisteringANodeStillLinkedIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(
        {
            qb::io::async::init();
            channel_select_state       state;
            channel<int>::select_entry node;
            channel<int>               a(0); // one declarator each: a comma would split the macro's argument
            channel<int>               b(0);
            a.register_select_waiter(node, state, 0);
            b.register_select_waiter(node, state, 1);
        },
        "the node is already linked");
}

TEST(ChannelSelectRegistrationDeathTest, RetractingANodeFromAChannelThatDoesNotHoldItIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(
        {
            qb::io::async::init();
            channel_select_state       state;
            channel<int>::select_entry node;
            channel<int>               a(0); // one declarator each: a comma would split the macro's argument
            channel<int>               b(0);
            a.register_select_waiter(node, state, 0);
            b.unregister_select_waiter(node);
        },
        "the node is linked into another channel");
}
#endif

// ===========================================================================
// Event-loop-driven channel paths
//
// The cases above exercise the channel's purely-synchronous surface. The few
// remaining channel.h branches require a coroutine to actually *park* on the
// scheduler (a recv/send/select that suspends) and then be woken by a second
// actor: the `try_send(const T&)` lvalue recv-handoff, the `send_for`
// resume-on-close / resume-into-pending-receiver paths, the variadic `select()`
// suspend-then-resolve path, and the awaiter frame-destruction de-registration
// guards (reached via a `when_any` loser whose parked awaiter frame is torn down
// when the race resolves). Every case gates on a real completion flag through
// `qb::io::test::pump_until` — never a blind `run_for`/sleep — so a wedged
// coroutine fails LOUD instead of hanging the runner.
//
// These tests use a dedicated fixture whose TearDown drains and resets the coro
// scheduler: some of them intentionally leave a coroutine parked (a never-served
// recv, a when_any loser), and those suspended frames must be destroyed between
// tests rather than leaking into the next one.
// ===========================================================================

namespace {

using namespace std::chrono_literals;
using qb::io::test::pump_until;

class ChannelLoopOps : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }
    void
    TearDown() override {
        // Drain ready coroutines, then destroy any still-suspended frames so a
        // parked recv / when_any loser does not leak into the next test.
        if (qb::io::async::listener::current.has_coro_scheduler()) {
            qb::io::async::run_for(5ms);
            qb::io::async::listener::current.reset_coro_scheduler();
        }
        qb::io::async::listener::current.clear();
    }
};

} // namespace

// ---------------------------------------------------------------------------
// try_send(const T&) — lvalue copy overload hands a value to a parked receiver
// (deliver()'s direct hand-off to the first parked receiver, reached through the *copy*
// overload; the existing sync tests only drive the buffer-full / closed paths).
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, TrySendCopyOverloadHandsValueToParkedReceiver) {
    channel<std::string> ch(0); // unbuffered: a recv with no value MUST park
    std::atomic<bool>    parked{false};
    std::atomic<bool>    received{false};
    std::string          got;

    const qb::io::test::coroutine_scope_cleanup cleanup1;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);            // set just before the suspend point
        auto val = co_await ch.recv(); // parks: buffer empty, not closed
        if (val)
            got = std::move(*val);
        received.store(true);
    });

    // Pump until the receiver has run up to (and parked at) co_await recv().
    EXPECT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "receiver never reached recv()";
    EXPECT_FALSE(received.load()) << "the receiver must still be parked (no value sent yet)";

    // lvalue (copy) overload: must take the direct hand-off to the parked receiver.
    const std::string payload = "handoff";
    EXPECT_TRUE(ch.try_send(payload)) << "try_send(const T&) to a parked receiver must succeed";

    EXPECT_TRUE(pump_until([&] { return received.load(); })) << "parked receiver was never woken by try_send(const T&)";
    EXPECT_EQ(got, "handoff");
    EXPECT_TRUE(ch.empty()) << "the value went straight to the receiver, not the buffer";
}

// ---------------------------------------------------------------------------
// send_for — a parked sender woken by close() reports failure: close() resumes
// it without a hand-off, and timed_send_awaiter::await_resume reports whether
// a wake handed its value over.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, SendForParkedThenClosedReportsFailure) {
    channel<int>      ch(1);
    std::atomic<bool> parked{false};
    std::atomic<bool> done{false};
    std::atomic<bool> result{true};

    ASSERT_TRUE(ch.try_send(1)); // fill the cap-1 buffer so send_for must park

    const qb::io::test::coroutine_scope_cleanup cleanup2;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);
        bool ok = co_await ch.send_for(2, 1h); // a timeout no run reaches: only close() can wake us
        result.store(ok);
        done.store(true);
    });

    // Pump until the sender has entered send_for and parked on the full buffer.
    EXPECT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "sender never reached send_for()";
    EXPECT_FALSE(done.load()) << "send_for must still be parked before close()";

    ch.close(); // wakes the parked sender -> await_resume sees _closed
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "close() never woke the parked send_for";
    EXPECT_FALSE(result.load()) << "send_for on a channel closed while parked must return false";
}

// ---------------------------------------------------------------------------
// send_for — a parked sender woken by a newly-arrived receiver hands the value
// directly: an unbuffered channel, so the sender parks first and a later
// receiver parks behind it; recv()'s wake_one_sender() hands the sender's value
// straight to that receiver (deliver()'s parked-receiver branch), then resumes it.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, SendForParkedDeliversDirectlyToLaterReceiver) {
    channel<int>      ch(0); // unbuffered rendezvous
    std::atomic<bool> sender_parked{false};
    std::atomic<bool> sent{false};
    std::atomic<bool> got_value{false};
    std::atomic<int>  received{-1};
    std::atomic<bool> sender_result{false};

    // Sender parks first: no receiver yet, capacity 0 -> slow path, parks.
    const qb::io::test::coroutine_scope_cleanup cleanup3;
    coro_scheduler().spawn([&]() -> task<void> {
        sender_parked.store(true);
        bool ok = co_await ch.send_for(77, 1h);
        sender_result.store(ok);
        sent.store(true);
    });
    EXPECT_TRUE(pump_until([&] { return sender_parked.load(); }, 200ms)) << "sender never reached send_for()";
    EXPECT_FALSE(sent.load()) << "the sender must park before any receiver arrives";

    // Receiver parks behind it and immediately wakes one sender, whose value the
    // wake hands to this receiver before resuming it.
    const qb::io::test::coroutine_scope_cleanup cleanup4;
    coro_scheduler().spawn([&]() -> task<void> {
        auto val = co_await ch.recv();
        if (val) {
            received.store(*val);
            got_value.store(true);
        }
    });

    EXPECT_TRUE(pump_until([&] { return sent.load() && got_value.load(); })) << "the parked send_for never delivered to the later receiver";
    EXPECT_TRUE(sender_result.load()) << "the direct hand-off must report success";
    EXPECT_EQ(received.load(), 77);
    EXPECT_TRUE(ch.empty()) << "a direct hand-off must not touch the buffer";
}

// ---------------------------------------------------------------------------
// select() (variadic) — suspends when no channel has data nor is closed, then
// resolves when a sender delivers (the try_data/try_closed fall-through,
// await_suspend's register_all, await_resume on a real win).
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, SelectSuspendsOnEmptyOpenChannelsThenResolvesOnSend) {
    channel<int>         ch_a(1);
    channel<std::string> ch_b(1);
    std::atomic<bool>    parked{false};
    std::atomic<bool>    done{false};
    std::atomic<size_t>  winner{99};
    std::atomic<bool>    closed{true};
    std::string          value;

    // Both channels empty + open -> try_data and try_closed both fall through to
    // `return false` -> await_ready false -> select suspends and registers.
    const qb::io::test::coroutine_scope_cleanup cleanup5;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);
        auto res = co_await select(ch_a, ch_b);
        winner.store(res.index);
        closed.store(res.closed);
        if (res.index == 1 && !res.closed)
            value = res.template get<std::string>();
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "select coroutine never started";
    EXPECT_FALSE(done.load()) << "select must park while both channels are empty and open";

    // Deliver on the second channel via co_await send(): its await_ready hands the
    // value through deliver(), which serves a parked select node -- as try_send
    // does (TrySendSatisfiesParkedSelectWaiterOnRendezvousChannel). This resolves
    // the select with ch_b as the winner.
    const qb::io::test::coroutine_scope_cleanup cleanup6;
    coro_scheduler().spawn([&]() -> task<void> { co_await ch_b.send(std::string{"picked"}); });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "select never resolved after a send";
    EXPECT_EQ(winner.load(), 1u) << "the channel that received the value must win";
    EXPECT_FALSE(closed.load());
    EXPECT_EQ(value, "picked");
}

// ---------------------------------------------------------------------------
// recv_awaiter de-registration on frame destruction (~recv_awaiter): a recv
// parked in the receivers' list whose coroutine frame is torn down must unlink its
// queue entry so a later send cannot write through the dangling &_result. Driven
// deterministically as a `when_any` loser: the recv branch parks, the other
// branch wins, and resolving the race destroys the still-parked recv frame.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, ParkedRecvDeregistersWhenFrameDestroyedAsWhenAnyLoser) {
    channel<int>        ch(0); // unbuffered: recv parks
    cancellation_token  token;
    std::atomic<bool>   parked{false};
    std::atomic<bool>   done{false};
    std::atomic<size_t> winner{99};

    const qb::io::test::coroutine_scope_cleanup cleanup7;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);
        // recv() parks forever (nobody sends); check_cancelled wins on cancel,
        // and the race teardown destroys the parked recv frame -> dtor de-registers.
        // The lambdas are named locals of THIS coroutine frame, not temporaries of the
        // when_any(...) full-expression: `task`'s initial_suspend is suspend_always, so each body
        // starts on a LATER run_ready() — by which point an immediately-invoked temporary closure
        // is gone and every capture read is a dangling access.
        auto recv_op = [&ch]() -> task<void> {
            (void) co_await ch.recv();
        };
        auto cancel_op = [token]() -> task<void> {
            co_await check_cancelled(token);
        };
        auto res = co_await when_any(recv_op(), cancel_op());
        winner.store(res.index);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "when_any coroutine never started";
    EXPECT_FALSE(done.load()) << "the recv branch must keep the race parked until cancellation";

    token.cancel(); // check_cancelled branch wins; recv loser frame is destroyed
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "cancel never resolved the when_any over a parked recv";
    EXPECT_EQ(winner.load(), 1u) << "the cancellation branch must win the race";

    // The de-registration is proven safe: a post-teardown send must NOT crash
    // (no dangling receiver node survived) and simply buffers.
    EXPECT_FALSE(ch.try_send(5)) << "unbuffered channel with no live receiver must reject try_send";
}

// ---------------------------------------------------------------------------
// send_awaiter de-registration on frame destruction (~send_awaiter): a
// parked sender (buffer full) whose frame is torn down must erase its
// node in the channel's sender list. Driven as a `when_any` loser: the send branch parks on a
// full buffer, the cancellation branch wins, and the teardown destroys the
// parked send frame -> dtor de-registers.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, ParkedSendDeregistersWhenFrameDestroyedAsWhenAnyLoser) {
    channel<int>        ch(1);
    cancellation_token  token;
    std::atomic<bool>   parked{false};
    std::atomic<bool>   done{false};
    std::atomic<size_t> winner{99};

    ASSERT_TRUE(ch.try_send(1)); // fill cap-1 buffer so the send parks

    const qb::io::test::coroutine_scope_cleanup cleanup8;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);
        // Named locals of this frame — see the note in the recv-side case above.
        auto send_op = [&ch]() -> task<void> {
            try {
                co_await ch.send(2); // parks on the full buffer
            } catch (const channel_closed &) {
            }
        };
        auto cancel_op = [token]() -> task<void> {
            co_await check_cancelled(token);
        };
        auto res = co_await when_any(send_op(), cancel_op());
        winner.store(res.index);
        done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "when_any coroutine never started";
    EXPECT_FALSE(done.load()) << "the send branch must keep the race parked on the full buffer";

    token.cancel(); // cancellation wins; the parked send loser frame is destroyed
    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "cancel never resolved the when_any over a parked send";
    EXPECT_EQ(winner.load(), 1u);

    // The sender de-registered: draining the buffered value must wake NO ghost
    // sender (the queue is empty), and the channel stays usable.
    auto drained = ch.try_recv();
    ASSERT_TRUE(drained.has_value());
    EXPECT_EQ(*drained, 1);
    EXPECT_TRUE(ch.empty());
}

// ---------------------------------------------------------------------------
// A parked sender's wake IS its delivery (Huly QB-272). The sender parked on a full buffer (or on a rendezvous with
// no receiver) is handed the room the moment it appears -- its value moves into the slot just freed, or straight to
// the receiver that just parked -- before anything else runs, and it resumes already done. Until 3.3 it was only
// WOKEN: it delivered on resume, so anything that ran in between saw the room as free and took it -- the sender then
// buffered past the capacity (and behind the newcomer), or buffered on a capacity-0 channel.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, WokenSenderOwnsTheSlotItsWakeFreedSoANewcomerCannotTakeIt) {
    channel<int>      ch(1);
    std::atomic<bool> parked{false};
    std::atomic<bool> sent{false};
    ASSERT_TRUE(ch.try_send(1)); // the buffer is full: the next send parks

    const qb::io::test::coroutine_scope_cleanup cleanup9;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);
        co_await ch.send(2); // parks on the full buffer
        sent.store(true);
    });
    ASSERT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "sender never reached send()";
    ASSERT_FALSE(sent.load()) << "the sender must be parked on the full buffer";

    // One synchronous block, no drain in between: the receive frees the slot, a newcomer tries to take it.
    auto first = ch.try_recv();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(*first, 1);
    EXPECT_FALSE(ch.try_send(3)) << "the slot try_recv freed belongs to the parked sender, not to a newcomer";
    EXPECT_EQ(ch.size(), 1u) << "the parked sender's value is in the buffer at its wake, not at its resume";
    EXPECT_LE(ch.size(), ch.capacity());

    ASSERT_TRUE(pump_until([&] { return sent.load(); })) << "the woken sender never completed";
    EXPECT_LE(ch.size(), ch.capacity()) << "the buffer outgrew its capacity";
    auto second = ch.try_recv();
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(*second, 2) << "the parked sender's value comes next, in FIFO order";
    EXPECT_FALSE(ch.try_recv().has_value()) << "nothing else was buffered";
}

TEST_F(ChannelLoopOps, TimedSenderWokenByAFreedSlotOwnsItToo) {
    channel<int>      ch(1);
    std::atomic<bool> parked{false};
    std::atomic<bool> done{false};
    std::atomic<bool> ok{false};
    ASSERT_TRUE(ch.try_send(1));

    const qb::io::test::coroutine_scope_cleanup cleanup10;
    coro_scheduler().spawn([&]() -> task<void> {
        parked.store(true);
        ok.store(co_await ch.send_for(2, 1h)); // parks: buffer full, a timeout no run reaches
        done.store(true);
    });
    ASSERT_TRUE(pump_until([&] { return parked.load(); }, 200ms)) << "sender never reached send_for()";
    ASSERT_FALSE(done.load());

    ASSERT_EQ(ch.try_recv(), std::optional<int>{1});
    EXPECT_FALSE(ch.try_send(3)) << "the freed slot belongs to the parked send_for";
    ASSERT_TRUE(pump_until([&] { return done.load(); })) << "the woken send_for never completed";
    EXPECT_TRUE(ok.load()) << "a send_for handed its slot reports success";
    EXPECT_EQ(ch.try_recv(), std::optional<int>{2});
    EXPECT_TRUE(ch.empty());
}

TEST_F(ChannelLoopOps, RendezvousSenderWokenByAReceiverHandsItsValueToThatReceiver) {
    // Capacity 0: a parked receiver wakes the parked sender. A try_send running between that wake and the sender's
    // resume used to take the receiver, and the sender then buffered on a capacity-0 channel.
    channel<int>      ch(0);
    std::atomic<bool> sender_parked{false};
    std::atomic<bool> sent{false};
    std::atomic<int>  received{-1};
    std::atomic<int>  interposer_sent{-1}; // 1 = try_send accepted, 0 = refused

    const qb::io::test::coroutine_scope_cleanup cleanup11;
    coro_scheduler().spawn([&]() -> task<void> {
        sender_parked.store(true);
        co_await ch.send(7); // no receiver yet: parks
        sent.store(true);
    });
    ASSERT_TRUE(pump_until([&] { return sender_parked.load(); }, 200ms));
    ASSERT_FALSE(sent.load());

    // Queued back to back: the receiver parks (waking the sender), then the interposer runs BEFORE the sender resumes.
    const qb::io::test::coroutine_scope_cleanup cleanup12;
    coro_scheduler().spawn([&]() -> task<void> {
        auto v = co_await ch.recv();
        received.store(v ? *v : -2);
    });
    const qb::io::test::coroutine_scope_cleanup cleanup13;
    coro_scheduler().spawn([&]() -> task<void> {
        interposer_sent.store(ch.try_send(8) ? 1 : 0);
        co_return;
    });
    ASSERT_TRUE(pump_until([&] { return sent.load() && received.load() != -1 && interposer_sent.load() != -1; }));
    EXPECT_EQ(received.load(), 7) << "the receiver that woke the sender gets the sender's value";
    EXPECT_EQ(interposer_sent.load(), 0) << "no receiver is left for the newcomer on a rendezvous channel";
    EXPECT_EQ(ch.size(), 0u) << "a capacity-0 channel buffered a value";
}

TEST_F(ChannelLoopOps, WokenSenderReclaimedBeforeItResumesHasDeliveredExactlyOnce) {
    // The wake hands the value over, so a sender whose branch is then reclaimed (a when_any it lost in the same
    // drain) has still sent: the value is in the channel once -- neither lost with its frame nor duplicated.
    channel<int>      ch(1);
    std::atomic<bool> done{false};
    ASSERT_TRUE(ch.try_send(1)); // full: the send below parks

    const qb::io::test::coroutine_scope_cleanup cleanup14;
    coro_scheduler().spawn([&]() -> task<void> {
        auto sender = [&ch]() -> task<int> {
            co_await ch.send(2); // parks on the full buffer
            co_return 1;
        };
        auto frees_the_slot_then_wins = [&ch]() -> task<int> {
            co_await sleep(0ms);                             // a yield: the sender parks first
            EXPECT_EQ(ch.try_recv(), std::optional<int>{1}); // frees the slot: the parked sender is handed it
            co_return 2;                                     // wins in the same resume: the sender's branch is reclaimed, queued
        };
        auto r = co_await when_any(sender(), frees_the_slot_then_wins());
        EXPECT_EQ(r.index, 1u);
        done.store(true);
    });
    ASSERT_TRUE(pump_until([&] { return done.load(); })) << "the race never resolved";
    EXPECT_EQ(ch.try_recv(), std::optional<int>{2}) << "the value handed over at the wake was lost with the sender";
    EXPECT_FALSE(ch.try_recv().has_value()) << "the value was delivered twice";
}

namespace channel_sync_ops_test {
/// Parks on `ch`, records what it received in `*got`.
inline task<void>
receive_into(channel<int> *ch, int *got) {
    if (auto v = co_await ch->recv())
        *got = *v;
}

/// The same inside a race against `token`: cancelled, the race reclaims the parked receive.
inline task<void>
receive_or_cancel(channel<int> *ch, int *got, cancellation_token token) {
    auto recv_op = [ch, got]() -> task<void> {
        if (auto v = co_await ch->recv())
            *got = *v;
    };
    auto cancel_op = [token]() -> task<void> {
        co_await check_cancelled(token);
    };
    (void) co_await when_any(recv_op(), cancel_op());
}
} // namespace channel_sync_ops_test

// ---------------------------------------------------------------------------
// The parked receivers are served in the order they parked, and a receiver retracted from the middle (its frame
// reclaimed while parked) leaves the others' order and the census exact (QB-1284: the receivers are an intrusive list,
// each receive's end touching its own node).
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, ParkedReceiversAreServedInTheOrderTheyParkedAroundARetraction) {
    channel<int>       ch(0);
    cancellation_token token;
    int                got[4] = {0, 0, 0, 0};
    coro_scheduler().spawn(channel_sync_ops_test::receive_into(&ch, &got[0]));
    coro_scheduler().spawn(channel_sync_ops_test::receive_or_cancel(&ch, &got[1], token));
    coro_scheduler().spawn(channel_sync_ops_test::receive_into(&ch, &got[2]));
    coro_scheduler().spawn(channel_sync_ops_test::receive_into(&ch, &got[3]));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().receivers == 4u; })) << "the four receivers never parked";
    token.cancel(); // the second receiver's race is reclaimed: it retracts itself from the middle
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().receivers == 3u; })) << "the reclaimed receiver is still counted";
    ASSERT_TRUE(ch.try_send(10));
    ASSERT_TRUE(ch.try_send(20));
    ASSERT_TRUE(ch.try_send(30));
    EXPECT_FALSE(ch.try_send(40)) << "a rendezvous channel with no receiver left took a value";
    ASSERT_TRUE(pump_until([&] { return got[3] != 0; })) << "the last receiver never resumed";
    EXPECT_EQ(got[0], 10);
    EXPECT_EQ(got[1], 0) << "the retracted receiver was served";
    EXPECT_EQ(got[2], 20);
    EXPECT_EQ(got[3], 30);
    EXPECT_EQ(ch.waiter_census().receivers, 0u);
}

namespace channel_sync_ops_test {
/// A value whose copy throws while `copies_left` is zero (a copy that allocates, failing): the hand-off's assignment.
struct copy_may_throw {
    static inline int copies_left = -1; ///< negative: never throws
    int               v           = 0;
    copy_may_throw()              = default;
    explicit copy_may_throw(int x)
        : v(x) {}
    copy_may_throw(const copy_may_throw &o)
        : v(o.v) {
        if (copies_left == 0)
            throw std::runtime_error("copy_may_throw: copy refused");
        if (copies_left > 0)
            --copies_left;
    }
    copy_may_throw &
    operator=(const copy_may_throw &o) {
        if (copies_left == 0)
            throw std::runtime_error("copy_may_throw: copy refused");
        if (copies_left > 0)
            --copies_left;
        v = o.v;
        return *this;
    }
};

/// Parks on `ch`, records what it received in `*got`.
inline task<void>
receive_copy_may_throw(channel<copy_may_throw> *ch, int *got) {
    if (auto v = co_await ch->recv())
        *got = v->v;
}
} // namespace channel_sync_ops_test

// ---------------------------------------------------------------------------
// A hand-off to a parked receiver whose copy throws leaves the channel as it was (QB-1284): the receiver is still
// parked, first, and the next value sent reaches it. Before, it was unlinked first, then handed the value: a throw left
// it out of the list and never woken.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, AHandOffWhoseCopyThrowsLeavesTheReceiverParkedForTheNextValue) {
    using channel_sync_ops_test::copy_may_throw;
    channel<copy_may_throw> ch(0);
    int                     first = 0, second = 0;
    coro_scheduler().spawn(channel_sync_ops_test::receive_copy_may_throw(&ch, &first));
    coro_scheduler().spawn(channel_sync_ops_test::receive_copy_may_throw(&ch, &second));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().receivers == 2u; })) << "the receivers never parked";
    const copy_may_throw refused{7};
    copy_may_throw::copies_left = 0;
    EXPECT_THROW((void) ch.try_send(refused), std::runtime_error);
    copy_may_throw::copies_left = -1;
    EXPECT_EQ(ch.waiter_census().receivers, 2u) << "the receiver left the list when its hand-off threw";
    const copy_may_throw taken{8}, next{9};
    ASSERT_TRUE(ch.try_send(taken)) << "the next value found no receiver";
    ASSERT_TRUE(ch.try_send(next));
    ASSERT_TRUE(pump_until([&] { return first != 0 && second != 0; })) << "a receiver never resumed";
    EXPECT_EQ(first, 8) << "the receiver whose hand-off threw lost its place, first";
    EXPECT_EQ(second, 9);
    EXPECT_EQ(ch.waiter_census().receivers, 0u);
}

namespace channel_sync_ops_test {
/// What a refused copy or move throws: a type of the cases' own, caught exactly (channel_closed, a runtime_error, is not).
struct move_refused {
    int value;
};

/// A value whose copy or move throws `move_refused` when it holds `throw_on`, or at the `refuse_move_number`-th move
/// counted from 1 after arming (a hand-off that allocates, failing).
struct move_may_throw {
    static inline int throw_on           = -1;
    static inline int moves              = 0;
    static inline int refuse_move_number = 0; ///< 0: no move refused by number
    int               v                  = 0;
    move_may_throw()                     = default;
    move_may_throw(int x)
        : v(x) {}
    move_may_throw(const move_may_throw &o)
        : v(o.v) {
        if (o.v == throw_on)
            throw move_refused{o.v};
    }
    move_may_throw(move_may_throw &&o)
        : v(o.v) {
        if (o.v == throw_on || (refuse_move_number != 0 && ++moves == refuse_move_number))
            throw move_refused{o.v};
    }
    move_may_throw &
    operator=(const move_may_throw &o) {
        if (o.v == throw_on)
            throw move_refused{o.v};
        v = o.v;
        return *this;
    }
    move_may_throw &
    operator=(move_may_throw &&o) {
        if (o.v == throw_on)
            throw move_refused{o.v};
        v = o.v;
        return *this;
    }
    static void
    disarm() noexcept {
        throw_on           = -1;
        moves              = 0;
        refuse_move_number = 0;
    }
};
static_assert(!std::is_nothrow_move_constructible_v<move_may_throw>); // the hand-off of its value can throw

/// Sends `v` once; records `v` when the send completed, `-v` when it was told its hand-off was refused.
inline task<void>
send_recording(channel<move_may_throw> *ch, int v, std::vector<int> *sent) {
    try {
        co_await ch->send(move_may_throw{v});
        sent->push_back(v);
    } catch (move_refused const &) {
        sent->push_back(-v);
    }
}

/// send_for(v, timeout) once; records `v` when sent, 0 on a timeout, `-v` when told; counts its resumptions.
inline task<void>
send_for_recording(channel<move_may_throw> *ch, int v, qb::duration timeout, std::vector<int> *sent, int *ended) {
    try {
        const bool done = co_await ch->send_for(move_may_throw{v}, timeout);
        sent->push_back(done ? v : 0);
    } catch (move_refused const &) {
        sent->push_back(-v);
    }
    ++*ended;
}

/// Receives once; records the value, -1 at the end of the channel, -2 when its own take of the value was refused.
inline task<void>
receive_recording(channel<move_may_throw> *ch, std::vector<int> *got) {
    try {
        auto r = co_await ch->recv();
        got->push_back(r ? r->v : -1);
    } catch (move_refused const &) {
        got->push_back(-2);
    }
}

/// Every value the channel still holds, read through try_recv() (a parked sender's value included).
inline std::vector<int>
drain_values(channel<move_may_throw> &ch) {
    std::vector<int> out;
    for (;;) {
        coro_scheduler().run_ready();
        auto r = ch.try_recv();
        if (!r)
            break;
        out.push_back(r->v);
    }
    coro_scheduler().run_ready();
    return out;
}

// A parked sender needs its wait, value, two links and completion flags.
struct plain_send_waiter_entry {
    void *wait;
    int  *value;
    void *prev;
    void *next;
    bool  linked;
};

/// A value that only moves, that may throw as it does, and that nothing makes by default.
struct only_moves {
    explicit only_moves(int x)
        : v(x) {}
    only_moves(only_moves &&o) noexcept(false)
        : v(o.v) {}
    only_moves &
    operator=(only_moves &&o) noexcept(false) {
        v = o.v;
        return *this;
    }
    int v;
};

template <typename Channel, typename Value>
concept sends_a_copy = requires(Channel ch, Value const &v) { ch.try_send(v); };
} // namespace channel_sync_ops_test

// Even for int an allocating select can fail. The exception shares space
// with links that are dead once the sender has been taken off the queue.
static_assert(sizeof(qb::io::async::channel<int>::send_waiter_entry) == sizeof(channel_sync_ops_test::plain_send_waiter_entry));
static_assert(sizeof(qb::io::async::channel<channel_sync_ops_test::move_may_throw>::send_waiter_entry)
              == sizeof(channel_sync_ops_test::plain_send_waiter_entry));
template class qb::io::async::channel<int>;
template class qb::io::async::channel<channel_sync_ops_test::move_may_throw>;
template class qb::io::async::channel<channel_sync_ops_test::only_moves>;
template class qb::io::async::channel<std::unique_ptr<int>>;
static_assert(channel_sync_ops_test::sends_a_copy<qb::io::async::channel<int>, int>);
static_assert(!channel_sync_ops_test::sends_a_copy<qb::io::async::channel<std::unique_ptr<int>>, std::unique_ptr<int>>);
template class qb::io::async::cancellable_operation<int>;

// ---------------------------------------------------------------------------
// A receive makes room, and the hand-off of the parked sender's value into it throws (QB-1284): the receive keeps the
// value it took, the throw is told to that sender alone (its send throws its own exception), and the room goes to the
// sender parked behind it. The state the parked coroutines touch is declared before the cleanup that reclaims them, so
// a failing assertion ends the case, not the binary.
// ---------------------------------------------------------------------------

TEST_F(ChannelLoopOps, AParkedSendersThrowingHandOffIsToldToThatSenderAndTheReceiveKeepsItsValue) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw>                  ch(2);
    std::vector<int>                            sent, got;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    ASSERT_TRUE(ch.try_send(t::move_may_throw{1}));
    ASSERT_TRUE(ch.try_send(t::move_may_throw{2}));
    coro_scheduler().spawn(t::send_recording(&ch, 3, &sent));
    coro_scheduler().spawn(t::send_recording(&ch, 4, &sent));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().senders == 2u; })) << "the two senders never parked";
    t::move_may_throw::throw_on = 3; // the wake's hand-off of 3 into the room the receive makes throws
    coro_scheduler().spawn(t::receive_recording(&ch, &got));
    coro_scheduler().run_ready();
    t::move_may_throw::disarm();
    ASSERT_TRUE(pump_until([&] { return sent.size() == 2u; })) << "a sender never resumed";
    EXPECT_EQ(got, (std::vector<int>{1})) << "the receive was failed for another's value, or lost its own";
    EXPECT_EQ(sent, (std::vector<int>{-3, 4})) << "the sender of 3 was not told its own failure, or 4 not served";
    EXPECT_EQ(t::drain_values(ch), (std::vector<int>{2, 4})) << "a value was lost or reordered";
}

TEST_F(ChannelLoopOps, ATryRecvBeforeAThrowingHandOffReturnsItsValue) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw>                  ch(2);
    std::vector<int>                            sent;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    ASSERT_TRUE(ch.try_send(t::move_may_throw{1}));
    ASSERT_TRUE(ch.try_send(t::move_may_throw{2}));
    coro_scheduler().spawn(t::send_recording(&ch, 3, &sent));
    coro_scheduler().spawn(t::send_recording(&ch, 4, &sent));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().senders == 2u; })) << "the two senders never parked";
    t::move_may_throw::throw_on = 3;
    std::optional<t::move_may_throw> first;
    EXPECT_NO_THROW(first = ch.try_recv()) << "try_recv() was failed for a parked sender's value";
    t::move_may_throw::disarm();
    ASSERT_TRUE(first.has_value()) << "try_recv() lost the value it took";
    EXPECT_EQ(first->v, 1);
    ASSERT_TRUE(pump_until([&] { return sent.size() == 2u; })) << "a sender never resumed";
    EXPECT_EQ(sent, (std::vector<int>{-3, 4}));
    EXPECT_EQ(t::drain_values(ch), (std::vector<int>{2, 4}));
}

TEST_F(ChannelLoopOps, TwoThrowingHandOffsInARowAreToldInOrderAndTheThirdSenderIsServed) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw>                  ch(1);
    std::vector<int>                            sent;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    ASSERT_TRUE(ch.try_send(t::move_may_throw{1}));
    coro_scheduler().spawn(t::send_recording(&ch, 3, &sent));
    coro_scheduler().spawn(t::send_recording(&ch, 4, &sent));
    coro_scheduler().spawn(t::send_recording(&ch, 5, &sent));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().senders == 3u; })) << "the three senders never parked";
    t::move_may_throw::throw_on = 3;
    std::optional<t::move_may_throw> first;
    t::move_may_throw::moves              = 0; // 3's hand-off refused by value, 4's by number: move 1 takes the
    t::move_may_throw::refuse_move_number = 2; // buffered 1 into try_recv's result, move 2 is 4's hand-off
    first                                 = ch.try_recv();
    t::move_may_throw::disarm();
    ASSERT_TRUE(first.has_value());
    EXPECT_EQ(first->v, 1);
    ASSERT_TRUE(pump_until([&] { return sent.size() == 3u; })) << "a sender never resumed";
    EXPECT_EQ(sent, (std::vector<int>{-3, -4, 5})) << "the failures were not told in order, or 5 not served";
    EXPECT_EQ(ch.waiter_census().senders, 0u);
    EXPECT_EQ(t::drain_values(ch), (std::vector<int>{5}));
}

TEST_F(ChannelLoopOps, ASendForToldByAWakeThrowsOnceAndItsWatchdogStaysSilent) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw>                  ch(1);
    std::vector<int>                            sent;
    int                                         ended = 0;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    ASSERT_TRUE(ch.try_send(t::move_may_throw{1}));
    auto *const    loop     = static_cast<struct ev_loop *>(qb::io::async::listener::current.loop());
    const unsigned watchers = ev_active_count(loop);
    coro_scheduler().spawn(t::send_for_recording(&ch, 3, 20ms, &sent, &ended));
    coro_scheduler().run_ready(); // parks it: no turn of the loop, so its watchdog cannot come due before the wake below
    ASSERT_EQ(ch.waiter_census().senders, 1u) << "the send_for never parked";
    t::move_may_throw::throw_on = 3;
    auto first                  = ch.try_recv();
    t::move_may_throw::disarm();
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(pump_until([&] { return ended == 1; })) << "the send_for was not told";
    EXPECT_EQ(sent, (std::vector<int>{-3})) << "the send_for returned instead of throwing its own failure";
    EXPECT_EQ(ev_active_count(loop), watchers) << "the told send_for left its watchdog armed";
    // Past the watchdog's deadline, on the loop's own heap: a watchdog left armed is served before this later sleep.
    bool past = false;
    coro_scheduler().spawn([&past]() -> task<void> {
        co_await sleep(40ms);
        past = true;
    });
    ASSERT_TRUE(pump_until([&] { return past; }));
    EXPECT_EQ(ended, 1) << "the watchdog resumed the told send_for a second time";
    EXPECT_EQ(coro_scheduler().active_count(), 0u);
}

TEST_F(ChannelLoopOps, AReceiverThatParksAndWakesAThrowingSenderStaysParkedForTheNextValue) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw>                  ch(0);
    std::vector<int>                            sent, got;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    coro_scheduler().spawn(t::send_recording(&ch, 5, &sent));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().senders == 1u; })) << "the sender never parked";
    t::move_may_throw::throw_on = 5; // the receiver parks and wakes the sender: that hand-off throws
    coro_scheduler().spawn(t::receive_recording(&ch, &got));
    coro_scheduler().run_ready();
    t::move_may_throw::disarm();
    ASSERT_TRUE(pump_until([&] { return sent.size() == 1u; })) << "the sender was never told";
    EXPECT_EQ(sent, (std::vector<int>{-5}));
    EXPECT_TRUE(got.empty()) << "the receiver was failed for the sender's value";
    EXPECT_EQ(ch.waiter_census().receivers, 1u) << "the receiver left the list";
    ASSERT_TRUE(ch.try_send(t::move_may_throw{6}));
    ASSERT_TRUE(pump_until([&] { return !got.empty(); })) << "the receiver never got the next value";
    EXPECT_EQ(got, (std::vector<int>{6}));
}

// try_recv() moves the value out of the buffer before it pops (QB-1284 states it): a refused first move leaves the
// value first in line, in order.
TEST_F(ChannelLoopOps, ATryRecvWhoseFirstMoveIsRefusedLeavesTheValueFirstInLine) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw> ch(4);
    ASSERT_TRUE(ch.try_send(t::move_may_throw{1}));
    ASSERT_TRUE(ch.try_send(t::move_may_throw{2}));
    t::move_may_throw::moves              = 0;
    t::move_may_throw::refuse_move_number = 1; // the take itself is refused
    EXPECT_THROW((void) ch.try_recv(), t::move_refused);
    t::move_may_throw::disarm();
    EXPECT_EQ(t::drain_values(ch), (std::vector<int>{1, 2})) << "the refused value left its place";
}

// The stated limit (QB-1284): once a value has been handed to a parked receive it is that receive's; a move that
// throws while the receive takes it (its result moved out) is told to that receive, and the value ends with it.
TEST_F(ChannelLoopOps, AParkedReceiveWhoseOwnTakeThrowsIsToldAndTheValueEndsWithIt) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw>                  ch(0);
    std::vector<int>                            got;
    const qb::io::test::coroutine_scope_cleanup cleanup;
    coro_scheduler().spawn(t::receive_recording(&ch, &got));
    ASSERT_TRUE(pump_until([&] { return ch.waiter_census().receivers == 1u; })) << "the receiver never parked";
    t::move_may_throw::moves              = 0;
    t::move_may_throw::refuse_move_number = 2; // move 1: try_send's hand-off into the receiver; move 2: its own take
    ASSERT_TRUE(ch.try_send(t::move_may_throw{7}));
    ASSERT_TRUE(pump_until([&] { return !got.empty(); })) << "the receive never resumed";
    t::move_may_throw::disarm();
    EXPECT_EQ(got, (std::vector<int>{-2})) << "the receive was not told its own take failed";
    EXPECT_EQ(ch.waiter_census().receivers, 0u);
    EXPECT_FALSE(ch.try_recv().has_value()) << "the value came back to the channel";
}

// A receive kept in a local gives one more value each time it is awaited, whether the one before was handed to it as it
// waited, read from the buffer, or refused as it was taken (Huly QB-1306).
namespace channel_sync_ops_test {

inline int
number(std::string const &value) {
    return value.empty() ? -100 : std::stoi(value);
}
inline int
number(move_may_throw const &value) {
    return value.v;
}
inline int
number(int value) {
    return value;
}

template <typename T>
task<void>
receive_five_times(channel<T> &ch, std::vector<int> &got) {
    auto next = ch.recv();
    for (int i = 0; i < 5; ++i) {
        try {
            std::optional<T> const value = co_await next;
            got.push_back(value ? number(*value) : 0);
        } catch (move_refused const &) {
            got.push_back(-1);
        }
    }
}

} // namespace channel_sync_ops_test

TEST_F(ChannelLoopOps, ANamedReceiveAwaitedAgainTakesTheNextValue) {
    const auto in_order = []<typename T>(T first, T second, T third, T fourth) {
        channel<T>       ch(4);
        std::vector<int> got;
        auto             receiver = channel_sync_ops_test::receive_five_times(ch, got);
        receiver.handle().resume();
        EXPECT_EQ(ch.waiter_census().receivers, 1u);
        EXPECT_TRUE(ch.try_send(std::move(first)));  // handed to it
        EXPECT_TRUE(ch.try_send(std::move(second))); // buffered
        coro_scheduler().run_ready();
        EXPECT_EQ(got, (std::vector{1, 2}));
        EXPECT_EQ(ch.waiter_census().receivers, 1u) << "it does not wait for the third value";
        EXPECT_TRUE(ch.try_send(std::move(third)));
        coro_scheduler().run_ready();
        EXPECT_TRUE(ch.try_send(std::move(fourth)));
        coro_scheduler().run_ready();
        EXPECT_EQ(got, (std::vector{1, 2, 3, 4}));
        ch.close();
        coro_scheduler().run_ready();
        EXPECT_EQ(got, (std::vector{1, 2, 3, 4, 0}));
        EXPECT_TRUE(receiver.done());
    };
    in_order(1, 2, 3, 4);
    in_order(std::string("1"), std::string("2"), std::string("3"), std::string("4"));
}

TEST_F(ChannelLoopOps, ANamedReceiveWhoseTakeThrewTakesTheNextValue) {
    namespace t = channel_sync_ops_test;
    channel<t::move_may_throw> ch(4);
    std::vector<int>           got;
    auto                       receiver = t::receive_five_times(ch, got);
    receiver.handle().resume();
    t::move_may_throw::moves              = 0;
    t::move_may_throw::refuse_move_number = 2; // move 1 hands the value over, move 2 is the receive's own
    ASSERT_TRUE(ch.try_send(t::move_may_throw{1}));
    coro_scheduler().run_ready();
    t::move_may_throw::disarm();
    EXPECT_EQ(got, (std::vector{-1}));
    ASSERT_TRUE(ch.try_send(t::move_may_throw{2}));
    coro_scheduler().run_ready();
    EXPECT_EQ(got, (std::vector{-1, 2})) << "the value refused ended with its receive";
}

// A wait that queued its coroutine, resumed by its handle before the drain (Huly QB-1284).
namespace channel_sync_ops_test {

struct two_waits {
    int                     result    = -100;
    int                     went_on   = 0;
    int                     came_back = 0;
    std::coroutine_handle<> leaf{}; // recv_for and send_for park their own frame

    template <typename T>
    task<T>
    keep_handle(task<T> t) {
        leaf = t.handle();
        return t;
    }

    void
    record(int value) {
        result = value;
    }
    void
    record(std::optional<int> value) {
        result = value.value_or(0);
    }
    void
    record(select_result value) {
        result = value.closed ? 0 : value.get<int>() + 10 * static_cast<int>(value.index);
    }

    // The local stays alive across the second suspension, even when the first wait threw.
    template <typename Start>
    task<void>
    wait_then_park(Start start, bool named) {
        constexpr bool no_result = std::is_void_v<decltype(start().await_resume())>;
        if (named) {
            auto first = start();
            try {
                if constexpr (no_result) {
                    co_await first;
                    result = 1;
                } else {
                    record(co_await first);
                }
            } catch (cancelled_error const &) {
                result = -1;
            } catch (channel_closed const &) {
                result = -2;
            } catch (move_refused const &) {
                result = -3;
            }
            ++went_on;
            co_await std::suspend_always{};
        } else {
            try {
                if constexpr (no_result) {
                    co_await start();
                    result = 1;
                } else {
                    record(co_await start());
                }
            } catch (cancelled_error const &) {
                result = -1;
            } catch (channel_closed const &) {
                result = -2;
            } catch (move_refused const &) {
                result = -3;
            }
            ++went_on;
            co_await std::suspend_always{};
        }
        ++came_back;
    }
};

TEST_F(ChannelLoopOps, AGrantedPermitGoesToTheNextWaiterOnlyOnce) {
    semaphore sem;
    ASSERT_TRUE(sem.try_acquire());
    two_waits first, second;
    auto      a = first.wait_then_park([&] { return sem.acquire(); }, true);
    auto      b = second.wait_then_park([&] { return sem.acquire(); }, false);
    a.handle().resume();
    b.handle().resume();
    sem.release();
    ASSERT_EQ(coro_scheduler().pending_count(), 1u);
    a = {}; // destroyed with the grant, before the drain
    EXPECT_EQ(coro_scheduler().run_ready(), 1u);
    EXPECT_EQ(first.went_on, 0);
    EXPECT_EQ(second.went_on, 1);
    EXPECT_FALSE(sem.try_acquire());
    sem.release();
    EXPECT_EQ(sem.available_permits(), 1u);
}

TEST_F(ChannelLoopOps, AReceiverDestroyedAfterDeliveryHandsItsValueToTheNextOne) {
    channel<int> ch;
    two_waits    first, second;
    auto         a = first.wait_then_park([&] { return ch.recv(); }, false);
    auto         b = second.wait_then_park([&] { return ch.recv(); }, true);
    a.handle().resume();
    b.handle().resume();
    ASSERT_TRUE(ch.try_send(7));
    ASSERT_EQ(coro_scheduler().pending_count(), 1u);
    a = {};
    EXPECT_EQ(coro_scheduler().run_ready(), 1u);
    EXPECT_EQ(second.result, 7);
    EXPECT_FALSE(ch.try_recv());
}

TEST_F(ChannelLoopOps, AWaitOutlivesTheSchedulerOfItsWake) {
    async_event event;
    two_waits   w;
    auto        held = w.wait_then_park([&] { return event.wait(); }, true);
    held.handle().resume();
    auto &own = coro_scheduler();
    {
        CoroutineScheduler other;
        CoroutineScheduler::set_current(&other);
        event.set();
        CoroutineScheduler::set_current(&own);
        ASSERT_EQ(other.pending_count(), 1u);
    }
    held.handle().resume();
    EXPECT_EQ(w.went_on, 1);
    EXPECT_EQ(own.run_ready(), 0u);
    EXPECT_EQ(w.came_back, 0);
}

TEST_F(ChannelLoopOps, AQueuedLockReturnedByADestroyedWaiterIsGrantedInOrder) {
    async_mutex m;
    ASSERT_TRUE(m.try_lock());
    two_waits first, second, third;
    auto      lock = [&] {
        return m.lock();
    };
    auto a = first.wait_then_park(lock, false);
    auto b = second.wait_then_park(lock, true);
    auto c = third.wait_then_park(lock, false);
    a.handle().resume();
    b.handle().resume();
    c.handle().resume();
    m.unlock();
    a = {};
    EXPECT_EQ(coro_scheduler().run_ready(), 1u);
    EXPECT_EQ(second.went_on, 1);
    EXPECT_EQ(third.went_on, 0);
    m.unlock();
    EXPECT_EQ(coro_scheduler().run_ready(), 1u);
    EXPECT_EQ(third.went_on, 1);
    m.unlock();
    EXPECT_FALSE(m.is_locked());
}

class AServedWait : public ::testing::TestWithParam<bool> {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }

    void
    TearDown() override {
        listener::current.clear();
    }

    template <typename Start, typename Serve>
    void
    check(Start start, Serve serve, int expected = 1, bool other_scheduler = false) {
        CoroutineScheduler &own = coro_scheduler();
        CoroutineScheduler  other;
        auto               &queue = other_scheduler ? other : own;
        two_waits           w;
        auto                held = w.wait_then_park(
            [&] {
                if constexpr (detail::is_task_v<decltype(start())>)
                    return w.keep_handle(start());
                else
                    return start();
            },
            GetParam());
        held.handle().resume();
        ASSERT_EQ(w.went_on, 0);
        // A timed operation registers with own. Its destructor already forgets it there. Wake it on
        // another scheduler, so that forgetting the registration alone cannot make this case pass.
        CoroutineScheduler::set_current(&queue);
        serve();
        CoroutineScheduler::set_current(&own);
        ASSERT_EQ(w.went_on, 0);
        ASSERT_EQ(queue.pending_count(), 1u);
        std::coroutine_handle<> const h = w.leaf ? w.leaf : held.handle();
        h.resume();
        EXPECT_EQ(w.went_on, 1);
        EXPECT_EQ(w.result, expected);
        EXPECT_EQ(queue.pending_count(), 0u);
        EXPECT_EQ(own.pending_count(), 0u);
        if (w.leaf && (queue.has_ready() || own.has_ready())) {
            // A regression: the temporary task may already have freed this frame.
            queue.forget(h);
            own.forget(h);
        }
        EXPECT_EQ(queue.run_ready(), 0u);
        EXPECT_EQ(own.run_ready(), 0u);
        EXPECT_EQ(w.came_back, 0);
    }
};

TEST_P(AServedWait, Receive) {
    channel<int> ch;
    check([&] { return ch.recv(); }, [&] { EXPECT_TRUE(ch.try_send(7)); }, 7);
    EXPECT_FALSE(ch.try_recv());
}

TEST_P(AServedWait, Send) {
    channel<int> ch(1);
    ASSERT_TRUE(ch.try_send(3));
    check([&] { return ch.send(7); }, [&] { EXPECT_EQ(ch.try_recv(), 3); });
    EXPECT_EQ(ch.try_recv(), 7);
    EXPECT_FALSE(ch.try_recv());
}

TEST_P(AServedWait, Select) {
    channel<int> a, b;
    check([&] { return select(a, b); }, [&] { EXPECT_TRUE(b.try_send(7)); }, 17);
    EXPECT_FALSE(a.try_send(3));
    EXPECT_FALSE(b.try_recv());
}

TEST_P(AServedWait, SelectVector) {
    channel<int> a, b;
    check([&] { return select(std::vector<channel<int> *>{&a, &b}); }, [&] { EXPECT_TRUE(b.try_send(7)); }, 17);
    EXPECT_FALSE(a.try_send(3));
    EXPECT_FALSE(b.try_recv());
}

TEST_P(AServedWait, Acquire) {
    semaphore sem;
    ASSERT_TRUE(sem.try_acquire());
    check([&] { return sem.acquire(); }, [&] { sem.release(); });
    EXPECT_FALSE(sem.try_acquire());
    sem.release();
    EXPECT_EQ(sem.available_permits(), 1u);
}

TEST_P(AServedWait, AcquireThenCancelled) {
    semaphore          sem;
    cancellation_token token;
    ASSERT_TRUE(sem.try_acquire());
    check([&] { return sem.acquire(token); },
          [&] {
              sem.release();
              token.cancel();
          });
    EXPECT_FALSE(sem.try_acquire());
    sem.release();
    EXPECT_EQ(sem.available_permits(), 1u);
}

TEST_P(AServedWait, CancelledBeforeGrant) {
    semaphore          sem;
    cancellation_token token;
    ASSERT_TRUE(sem.try_acquire());
    check([&] { return sem.acquire(token); }, [&] { token.cancel(); }, -1);
    sem.release();
    EXPECT_EQ(sem.available_permits(), 1u);
}

TEST_P(AServedWait, Mutex) {
    async_mutex m;
    ASSERT_TRUE(m.try_lock());
    check([&] { return m.lock(); }, [&] { m.unlock(); });
    EXPECT_FALSE(m.try_lock());
    m.unlock();
}

TEST_P(AServedWait, ReadLock) {
    async_rw_lock rw;
    ASSERT_TRUE(rw.lock_write().await_ready());
    check([&] { return rw.lock_read(); }, [&] { rw.unlock_write(); });
    EXPECT_FALSE(rw.lock_write().await_ready());
    rw.unlock_read();
    EXPECT_TRUE(rw.lock_write().await_ready());
    rw.unlock_write();
}

TEST_P(AServedWait, WriteLock) {
    async_rw_lock rw;
    ASSERT_TRUE(rw.lock_read().await_ready());
    check([&] { return rw.lock_write(); }, [&] { rw.unlock_read(); });
    EXPECT_FALSE(rw.lock_read().await_ready());
    rw.unlock_write();
    EXPECT_TRUE(rw.lock_read().await_ready());
    rw.unlock_read();
}

TEST_P(AServedWait, LastArrival) {
    barrier b(1);
    check([&] { return b.arrive_and_wait(); }, [] {});
}

TEST_P(AServedWait, Latch) {
    async_latch latch(1);
    check([&] { return latch.wait(); }, [&] { latch.count_down(); });
}

TEST_P(AServedWait, ManualEvent) {
    async_event event;
    check([&] { return event.wait(); }, [&] { event.set(); });
    EXPECT_TRUE(event.is_set());
}

TEST_P(AServedWait, AutoEvent) {
    async_event event(true);
    check([&] { return event.wait(); }, [&] { event.set(); });
    EXPECT_FALSE(event.is_set());
}

TEST_P(AServedWait, Yield) {
    cancellation_token token;
    check([&] { return yield_or_cancel(token); }, [] {});
}

TEST_P(AServedWait, YieldThenCancelled) {
    cancellation_token token;
    check([&] { return yield_or_cancel(token); }, [&] { token.cancel(); }, -1);
}

TEST_P(AServedWait, CheckCancelled) {
    cancellation_token token;
    check([&] { return check_cancelled(token); }, [&] { token.cancel(); }, -1);
}

TEST_P(AServedWait, Closed) {
    channel<int> ch;
    check([&] { return ch.recv(); }, [&] { ch.close(); }, 0);
    channel<int> out;
    check([&] { return out.send(7); }, [&] { out.close(); }, -2);
    channel<int> a, b;
    check([&] { return select(a, b); }, [&] { b.close(); }, 0);
}

TEST_P(AServedWait, FailedHandOff) {
    channel<move_may_throw> ch(1);
    ASSERT_TRUE(ch.try_send(3));
    check([&] { return ch.send(7); },
          [&] {
              move_may_throw::throw_on = 7;
              EXPECT_TRUE(ch.try_recv());
              move_may_throw::disarm();
          },
          -3);
    EXPECT_FALSE(ch.try_recv());
}

TEST_P(AServedWait, ReceiveFor) {
    channel<int> ch;
    check([&] { return ch.recv_for(3600s); }, [&] { EXPECT_TRUE(ch.try_send(7)); }, 7, true);
    EXPECT_FALSE(ch.try_recv());
}

TEST_P(AServedWait, SendFor) {
    channel<int> ch(1);
    ASSERT_TRUE(ch.try_send(3));
    check([&] { return ch.send_for(7, 3600s); }, [&] { EXPECT_EQ(ch.try_recv(), 3); }, 1, true);
    EXPECT_EQ(ch.try_recv(), 7);
    EXPECT_FALSE(ch.try_recv());
}

TEST_P(AServedWait, ZeroTimeout) {
    channel<int> ch;
    check([&] { return ch.recv_for(0ms); }, [] {}, 0);
    check([&] { return ch.send_for(7, 0ms); }, [] {}, 0);
    check([&] { return ch.recv_for(0ms); }, [&] { EXPECT_TRUE(ch.try_send(7)); }, 7);
}

TEST_P(AServedWait, ZeroTimeoutServedOnAnotherScheduler) {
    channel<int> ch;
    check([&] { return ch.recv_for(0ms); }, [&] { EXPECT_TRUE(ch.try_send(7)); }, 7, true);
    channel<int> full(1);
    ASSERT_TRUE(full.try_send(3));
    check([&] { return full.send_for(7, 0ms); }, [&] { EXPECT_EQ(full.try_recv(), 3); }, 1, true);
    EXPECT_EQ(full.try_recv(), 7);
    EXPECT_FALSE(full.try_recv());
}

TEST_P(AServedWait, Watchdog) {
    channel<int> ch;
    auto const   expire = [] {
        ev_run(static_cast<struct ev_loop *>(listener::current.loop()), EVRUN_ONCE);
    };
    check([&] { return ch.recv_for(1ms); }, expire, 0, true);
    check([&] { return ch.send_for(7, 1ms); }, expire, 0, true);
    EXPECT_FALSE(ch.try_recv());
}

inline task<int>
seven() {
    co_return 7;
}

inline task<void>
nothing() {
    co_return;
}

TEST_P(AServedWait, CancellableResult) {
    cancellation_token token;
    check([&] { return make_cancellable(seven(), token).operator co_await(); }, [] { EXPECT_EQ(coro_scheduler().run_ready(1), 1u); }, 7);
}

TEST_P(AServedWait, CancellableVoid) {
    cancellation_token token;
    check([&] { return make_cancellable(nothing(), token).operator co_await(); }, [&] { token.cancel(); }, -1);
}

TEST_P(AServedWait, Deadline) {
    cancellation_token token;
    check(
        [&] {
            return detail::with_deadline_timeout_awaiter{
                std::make_shared<detail::with_deadline_timeout_state>(), std::chrono::steady_clock::now() + 1h, token
            };
        },
        [&] { token.cancel(); });
}

TEST_P(AServedWait, ServedBeforeTheWatchdog) {
    channel<int> ch;
    check([&] { return ch.recv_for(1ms); },
          [&] {
              EXPECT_TRUE(ch.try_send(7));
              ev_run(static_cast<struct ev_loop *>(listener::current.loop()), EVRUN_ONCE);
          },
          7, true);
}

TEST_P(AServedWait, AnotherScheduler) {
    async_event event;
    check([&] { return event.wait(); }, [&] { event.set(); }, 1, true);
}

TEST_F(ChannelLoopOps, AReceiverResumedByHandLeavesTheNextWakeBehindTheSecondReceiver) {
    channel<int> ch;
    auto        &queue = coro_scheduler();
    two_waits    first, second;
    auto         recv = [&] {
        return ch.recv();
    };
    auto a = first.wait_then_park(recv, true);
    auto b = second.wait_then_park(recv, false);
    a.handle().resume();
    b.handle().resume();
    ASSERT_TRUE(ch.try_send(7));
    queue.schedule_resume(a.handle()); // the only queued handle is already in flight
    ASSERT_EQ(queue.pending_count(), 1u);
    ASSERT_TRUE(ch.try_send(8));
    ASSERT_EQ(queue.pending_count(), 2u);
    a.handle().resume();
    EXPECT_EQ(first.result, 7);
    EXPECT_EQ(queue.pending_count(), 1u);
    queue.schedule_resume(b.handle()); // already queued, even after the first left
    EXPECT_EQ(queue.pending_count(), 1u);
    queue.schedule_resume(a.handle()); // the second suspension now has a wake of its own
    EXPECT_EQ(queue.run_ready(1), 1u);
    EXPECT_EQ(second.result, 8);
    EXPECT_EQ(first.came_back, 0);
    EXPECT_EQ(queue.run_ready(), 1u);
    EXPECT_EQ(first.came_back, 1);
    EXPECT_FALSE(ch.try_recv());
}

INSTANTIATE_TEST_SUITE_P(Each, AServedWait, ::testing::Bool(), [](auto const &info) { return info.param ? "Named" : "Temporary"; });

} // namespace channel_sync_ops_test

// A class may name the channel of a type it only declares, as in 3.3.0: the channel's class asks nothing of the type
// until one of its members is called.
namespace channel_of_a_later_type_test {

struct letter;
struct parcel;
struct office {
    channel<letter> letters; // moves without throwing
    channel<parcel> parcels; // its move may throw
    office();
    ~office();
};
struct letter {
    std::unique_ptr<int> stamp;
};
struct parcel {
    int weight = 0;
    explicit parcel(int kilos)
        : weight(kilos) {}
    parcel(parcel const &other)
        : weight(other.weight) {}
};
office::office()
    : letters(2)
    , parcels(1) {}
office::~office() = default;

TEST(ChannelOfALaterType, AClassNamesTheChannelOfATypeItOnlyDeclares) {
    qb::io::test::reset_async_context();
    office post;
    EXPECT_TRUE(post.letters.try_send(letter{std::make_unique<int>(3)}));
    EXPECT_TRUE(post.parcels.try_send(parcel{4}));
    EXPECT_FALSE(post.parcels.try_send(parcel{5}));
    auto read = post.letters.try_recv();
    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(*read->stamp, 3);
    auto held = post.parcels.try_recv();
    ASSERT_TRUE(held.has_value());
    EXPECT_EQ(held->weight, 4);
}

} // namespace channel_of_a_later_type_test
