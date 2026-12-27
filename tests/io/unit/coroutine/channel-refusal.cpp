/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

#include <any>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <future>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/stream.h>
#include "qb_test_global_allocation.h"

namespace channel_refusal_test {

thread_local int countdown;
thread_local int denied;

struct arm {
    explicit arm(int nth) {
        countdown = nth;
        denied    = 0;
    }
    ~arm() {
        countdown = 0;
    }
};
} // namespace channel_refusal_test

bool
qb::test::global_allocation::admit([[maybe_unused]] std::size_t size) noexcept {
    using namespace channel_refusal_test;
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    if (size <= sizeof(std::_Container_proxy))
        return true;
#endif
    if (!countdown || (countdown > 0 && --countdown))
        return true;
    ++denied;
    return false;
}

namespace channel_refusal_test {
using namespace std::chrono_literals;
using namespace qb::io::async;

class ChannelRefusal : public ::testing::Test {
    std::promise<void> finished;
    std::thread        watchdog{[this] {
        if (finished.get_future().wait_for(60s) != std::future_status::ready)
            std::_Exit(EXIT_FAILURE);
    }};

protected:
    ~ChannelRefusal() override {
        finished.set_value();
        watchdog.join();
    }
};

template <typename Run>
void
sweep(Run run) {
    for (int nth = 1; nth <= 256; ++nth) {
        SCOPED_TRACE(nth);
        if (!run(nth)) {
            EXPECT_GT(nth, 1) << "nothing was refused: nothing was tested";
            return;
        }
    }
    FAIL() << "no successful control";
}

struct Value {
    std::string text;
    explicit Value(int i)
        : text(200, static_cast<char>('a' + i)) {}
    Value(Value &&) noexcept        = default;
    Value(Value const &)            = default;
    Value &operator=(Value const &) = default;
};

task<std::optional<Value>>
receive(channel<Value> &ch) {
    co_return co_await ch.recv();
}

template <bool timed>
void
return_delivery() {
    sweep([](int nth) {
        bool hit = false;
        std::thread([&] {
            auto &scheduler = coro_scheduler();
            (void) listener::current.loop();
            channel<Value>                            ch;
            typename channel<Value>::recv_awaiter     holder(ch, Value(9)); // it has the channel's first slot
            std::optional<task<std::optional<Value>>> wait;
            const auto                                create = [&] {
                wait.emplace(timed ? ch.recv_for(1h) : receive(ch));
            };
            create();
            {
                arm fail(nth);
                wait->handle().resume();
            }
            hit = denied != 0;
            if (wait->done()) {
                EXPECT_TRUE(hit);
                EXPECT_THROW((void) wait->await_resume(), std::bad_alloc);
                EXPECT_FALSE(ch.try_send(Value(7)));
                EXPECT_EQ(ch.waiter_census().receivers, 0u);
                EXPECT_EQ(ch.waiter_census().selects, 0u);
                create();
                wait->handle().resume();
            }
            ASSERT_FALSE(wait->done());
            ASSERT_TRUE(ch.try_send(Value(2)));
            {
                arm all(-1);
                wait.reset();
            }
            // Forgetting a queued frame may build the scheduler's index, which it does without when refused.
            EXPECT_EQ(scheduler.run_ready(), 0u);
            auto value = ch.try_recv();
            ASSERT_TRUE(value);
            EXPECT_EQ(value->text, Value(2).text);
            EXPECT_FALSE(ch.try_recv());
        }).join();
        return hit;
    });
}

TEST_F(ChannelRefusal, UnreadDeliveryReturnsWithoutAllocating) {
    return_delivery<false>();
}
TEST_F(ChannelRefusal, TimedDeliveryReturnsWithoutAllocating) {
    return_delivery<true>();
}

template <typename T, typename Make>
void
first_exchange(Make make) {
    (void) coro_scheduler();
    channel<T> ch(1);
    auto const receive = [](channel<T> &from) -> task<std::optional<T>> {
        co_return co_await from.recv();
    };
    auto wait = std::make_optional(receive(ch));
    {
        arm all(-1);
        wait->handle().resume();
        EXPECT_EQ(denied, 0) << "the first receive to park asked for memory";
    }
    ASSERT_FALSE(wait->done());
    {
        arm all(-1);
        EXPECT_TRUE(ch.try_send(make(2)));
        wait.reset(); // unread: the value goes back to the slot
    }
    coro_scheduler().run_ready();
    auto value = ch.try_recv();
    ASSERT_TRUE(value);
    EXPECT_EQ(*value, make(2));
    // From one slot to eight and more, in order, and what is left goes with the channel.
    channel<T> burst(40);
    for (int i = 0; i < 40; ++i)
        ASSERT_TRUE(burst.try_send(make(i)));
    for (int i = 0; i < 30; ++i) {
        auto next = burst.try_recv();
        ASSERT_TRUE(next);
        EXPECT_EQ(*next, make(i));
    }
}

struct alignas(64) Aligned {
    int number;
    explicit Aligned(int i)
        : number(i) {
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(this) % alignof(Aligned), 0u);
    }
    Aligned(Aligned &&other) noexcept
        : number(other.number) {
        EXPECT_EQ(reinterpret_cast<std::uintptr_t>(this) % alignof(Aligned), 0u);
    }
    bool operator==(Aligned const &) const = default;
};

TEST_F(ChannelRefusal, TheFirstExchangeOfAChannelAsksForNoMemory) {
    first_exchange<int>([](int i) { return i; });
    first_exchange<Aligned>([](int i) { return Aligned(i); });
}

TEST_F(ChannelRefusal, AReceiveOutlivesTheChannelThatLentItsSlot) {
    (void) coro_scheduler();
    auto ch   = std::make_unique<channel<Value>>(1);
    auto wait = std::make_optional(receive(*ch));
    wait->handle().resume();
    ASSERT_TRUE(ch->try_send(Value(2)));
    ASSERT_TRUE(ch->try_send(Value(3))); // in the ring, which grew: the receive holds the first slot
    ch.reset();
    coro_scheduler().run_ready();
    ASSERT_TRUE(wait->done());
    auto value = wait->await_resume();
    ASSERT_TRUE(value);
    EXPECT_EQ(value->text, Value(2).text);

    ch = std::make_unique<channel<Value>>(1);
    ASSERT_TRUE(ch->try_send(Value(4))); // in the first slot when the channel ends
    auto token = ch->liveness();
    ch.reset();
    EXPECT_FALSE(*token);
}

TEST_F(ChannelRefusal, BufferedReturnNeedsNoStorage) {
    channel<Value> ch(1);
    {
        channel<Value>::recv_awaiter handed(ch, Value(2));
        ASSERT_TRUE(ch.try_send(Value(3)));
        countdown = -1;
        denied    = 0;
    }
    countdown = 0;
    EXPECT_EQ(denied, 0);
    auto first  = ch.try_recv();
    auto second = ch.try_recv();
    ASSERT_TRUE(first && second);
    EXPECT_EQ(first->text, Value(2).text);
    EXPECT_EQ(second->text, Value(3).text);
    EXPECT_FALSE(ch.try_recv());
}

TEST_F(ChannelRefusal, AValueNobodyReadStaysFirstInLine) {
    channel<Value> ch(2);
    ASSERT_TRUE(ch.try_send(Value(2)));
    ASSERT_TRUE(ch.try_send(Value(3)));
    {
        auto receiver = ch.recv();
        ASSERT_TRUE(receiver.await_ready());
        EXPECT_FALSE(ch.try_send(Value(4))); // it takes the value when it reads it, not before
    }
    EXPECT_EQ(ch.try_recv()->text, Value(2).text);
    EXPECT_EQ(ch.try_recv()->text, Value(3).text);
    EXPECT_FALSE(ch.try_recv());
}

TEST_F(ChannelRefusal, ReturnsKeepTheirSlotsWhenOtherSendsFillTheBuffer) {
    (void) coro_scheduler();
    channel<Value>                                            ch(8);
    std::array<std::optional<task<std::optional<Value>>>, 17> waits;
    for (auto &wait : waits) {
        wait.emplace(receive(ch));
        wait->handle().resume();
    }
    for (int i = 0; i < 25; ++i)
        ASSERT_TRUE(ch.try_send(Value(i)));
    {
        arm all(-1);
        for (auto &wait : waits)
            wait.reset();
    }
    for (int i = 0; i < 25; ++i) {
        auto value = ch.try_recv();
        ASSERT_TRUE(value);
        EXPECT_EQ(value->text, Value(i).text);
    }
    EXPECT_FALSE(ch.try_recv());
}

TEST_F(ChannelRefusal, FailedHandoffLeavesTheFirstWaiterAndReturnCanReachASelect) {
    (void) coro_scheduler();
    sweep([](int nth) {
        channel<Value> ch;
        auto           wait = std::make_optional(receive(ch));
        wait->handle().resume();
        Value payload(4);
        bool  sent = false;
        try {
            arm fail(nth);
            sent = ch.try_send(payload);
        } catch (std::bad_alloc const &) {
        }
        const bool hit = denied != 0;
        EXPECT_EQ(sent, !hit);
        EXPECT_EQ(ch.waiter_census().receivers, hit ? 1u : 0u);
        if (!sent) {
            EXPECT_TRUE(ch.try_send(payload));
        }
        auto answer = select(ch);
        EXPECT_FALSE(answer.await_ready());
        answer.await_suspend(std::noop_coroutine());
        {
            arm all(-1);
            wait.reset();
        }
        EXPECT_EQ(ch.waiter_census().selects, 0u);
        EXPECT_EQ(answer.await_resume().get<Value>().text, payload.text);
        EXPECT_FALSE(ch.try_recv());
        return hit;
    });
}

struct Block {
    std::array<int, 16> words;
    explicit Block(int n = 0) {
        words.fill(n);
    }
};

TEST_F(ChannelRefusal, PlainDeliveryKeepsThePayloadInPlace) {
    // The scheduler woken once already: what is counted is the value's passage alone.
    auto &scheduler = coro_scheduler();
    scheduler.schedule_resume(std::noop_coroutine());
    scheduler.run_ready();
    channel<Block> ch(1);
    ASSERT_TRUE(ch.try_send(Block{0}));
    ASSERT_TRUE(ch.try_recv());
    bool buffered;
    {
        arm all(-1);
        buffered = ch.try_send(Block{1}) && ch.try_recv()->words[0] == 1;
    }
    EXPECT_TRUE(buffered);
    EXPECT_EQ(denied, 0);
    auto receiver = ch.recv();
    ASSERT_FALSE(receiver.await_ready());
    receiver.await_suspend(std::noop_coroutine());
    bool sent;
    {
        arm all(-1);
        sent = ch.try_send(Block{2});
    }
    ASSERT_TRUE(sent);
    EXPECT_EQ(receiver.await_resume()->words[0], 2);
    EXPECT_EQ(denied, 0);
}

TEST_F(ChannelRefusal, RefusedSelectLeavesSenderAndWaiterIntact) {
    channel<Block> ch;
    auto           first = select(ch);
    ASSERT_FALSE(first.await_ready());
    first.await_suspend(std::noop_coroutine());
    Block message{8};
    bool  refused = false;
    try {
        arm all(-1);
        (void) ch.try_send(std::move(message));
    } catch (std::bad_alloc const &) {
        refused = true;
    }
    EXPECT_TRUE(refused);
    EXPECT_EQ(ch.waiter_census().selects, 1u);
    EXPECT_TRUE(ch.try_send(std::move(message)));
    EXPECT_EQ(first.await_resume().get<Block>().words[0], 8);
}

TEST_F(ChannelRefusal, FailedImmediateSelectDoesNotPopTheBuffer) {
    channel<Block> ch(1);
    ASSERT_TRUE(ch.try_send(Block{9}));
    auto choice  = select(ch);
    bool refused = false;
    try {
        arm all(-1);
        (void) choice.await_ready();
    } catch (std::bad_alloc const &) {
        refused = true;
    }
    ASSERT_TRUE(refused);
    ASSERT_EQ(ch.size(), 1u);
    EXPECT_EQ(ch.try_recv()->words[0], 9);
}

TEST_F(ChannelRefusal, AFailedParkedSendResumesWithTheException) {
    channel<Block> ch;
    auto           sender = ch.send(Block{5});
    ASSERT_FALSE(sender.await_ready());
    sender.await_suspend(std::noop_coroutine());
    channel<Block>::select_entry entry{};
    channel_select_state         state{};
    {
        arm all(-1);
        ch.register_select_waiter(entry, state, 0);
    }
    EXPECT_THROW(sender.await_resume(), std::bad_alloc);
    EXPECT_FALSE(state.resolved);
    EXPECT_EQ(ch.waiter_census().selects, 1u);
    EXPECT_TRUE(ch.try_send(std::move(sender.value)));
    ch.unregister_select_waiter(entry);
    ASSERT_TRUE(state.resolved);
    EXPECT_EQ(std::any_cast<Block>(state.value).words[0], 5);
}

TEST_F(ChannelRefusal, ASendToldOfARefusalMayWaitAgain) {
    channel<Block> ch;
    auto           sender = ch.send(Block{5});
    for (int round = 0; round < 2; ++round) { // told once each time, the send in no list then
        ASSERT_FALSE(sender.await_ready());
        sender.await_suspend(std::noop_coroutine());
        ASSERT_EQ(ch.waiter_census().senders, 1u);
        channel<Block>::select_entry entry{};
        channel_select_state         state{};
        {
            arm all(-1);
            ch.register_select_waiter(entry, state, 0);
        }
        ch.unregister_select_waiter(entry);
        ASSERT_EQ(ch.waiter_census().senders, 0u);
        EXPECT_THROW(sender.await_resume(), std::bad_alloc);
    }
    ASSERT_FALSE(sender.await_ready());
    sender.await_suspend(std::noop_coroutine());
    auto receiver = ch.recv();
    ASSERT_FALSE(receiver.await_ready());
    receiver.await_suspend(std::noop_coroutine());
    EXPECT_NO_THROW(sender.await_resume());
    EXPECT_EQ(receiver.await_resume()->words[0], 5);
    EXPECT_EQ(ch.waiter_census().senders, 0u);
}

TEST_F(ChannelRefusal, ASendToldOfARefusalIsThenToldOfTheClose) {
    channel<Block> ch;
    auto           sender = ch.send(Block{5});
    ASSERT_FALSE(sender.await_ready());
    sender.await_suspend(std::noop_coroutine());
    channel<Block>::select_entry entry{};
    channel_select_state         state{};
    {
        arm all(-1);
        ch.register_select_waiter(entry, state, 0);
    }
    ch.unregister_select_waiter(entry);
    EXPECT_THROW(sender.await_resume(), std::bad_alloc);
    ASSERT_FALSE(sender.await_ready());
    sender.await_suspend(std::noop_coroutine());
    ch.close();
    EXPECT_THROW(sender.await_resume(), qb::io::async::channel_closed); // of this wait: the refusal was told once
}

task<select_result>
choose(channel<Block> &ch) {
    co_return co_await select(ch);
}

TEST_F(ChannelRefusal, ReturningWakesBothKindsOfSelectWithoutAllocating) {
    // A scheduler that has queued nothing yet: its ring and its set are still to be made.
    std::thread([] {
        auto          &scheduler = coro_scheduler();
        channel<Block> ch;
        auto           first  = choose(ch);
        auto           second = ch.recv_for(1h);
        first.handle().resume();
        second.handle().resume();
        ASSERT_EQ(ch.waiter_census().selects, 2u);
        {
            channel<Block>::recv_awaiter b(ch, Block{2});
            channel<Block>::recv_awaiter a(ch, Block{1});
            denied    = 0;
            countdown = -1;
        }
        countdown = 0;
        EXPECT_EQ(denied, 0);
        EXPECT_EQ(ch.waiter_census().selects, 0u);
        EXPECT_FALSE(ch.try_recv());
        scheduler.run_ready();
        ASSERT_TRUE(first.done() && second.done());
        EXPECT_EQ(first.await_resume().get<Block>().words[0], 1);
        EXPECT_EQ(second.await_resume()->words[0], 2);
        EXPECT_TRUE(ch.empty());
    }).join();
}

TEST_F(ChannelRefusal, FirstReturnToAParkedReceiverUsesItsWakeReservation) {
    std::thread([] {
        auto          &scheduler = coro_scheduler();
        channel<Value> ch;
        auto           waiter = receive(ch);
        waiter.handle().resume();
        {
            channel<Value>::recv_awaiter unread(ch, Value(3));
            denied    = 0;
            countdown = -1;
        }
        countdown = 0;
        EXPECT_EQ(denied, 0);
        ASSERT_EQ(scheduler.run_ready(), 1u);
        ASSERT_TRUE(waiter.done());
        EXPECT_EQ(waiter.await_resume()->text, Value(3).text);
        EXPECT_TRUE(ch.empty());
    }).join();
}

TEST_F(ChannelRefusal, SelectReturnsKeepTheirOrderAcrossGrowthAndOtherReaders) {
    channel<Block> ch(16), other;
    auto           a      = std::make_optional<channel<Block>::recv_awaiter>(ch, Block{1});
    auto           b      = std::make_optional<channel<Block>::recv_awaiter>(ch, Block{2});
    auto           first  = select(other, ch);
    auto           second = select(std::vector<channel<Block> *>{&ch, &other});
    first.await_suspend(std::noop_coroutine());
    second.await_suspend(std::noop_coroutine());
    {
        arm all(-1);
        a.reset();
        b.reset();
    }
    EXPECT_EQ(denied, 0);
    EXPECT_EQ(ch.waiter_census().selects, 0u);
    EXPECT_FALSE(ch.try_recv());
    for (int i = 3; i <= 18; ++i)
        ASSERT_TRUE(ch.try_send(Block{i}));
    EXPECT_EQ(ch.try_recv()->words[0], 3);
    EXPECT_EQ(second.await_resume().get<Block>().words[0], 2);
    auto result = first.await_resume();
    EXPECT_EQ(result.index, 1u);
    EXPECT_EQ(result.get<Block>().words[0], 1);
    for (int i = 4; i <= 18; ++i)
        EXPECT_EQ(ch.try_recv()->words[0], i);
    EXPECT_TRUE(ch.empty());
}

TEST_F(ChannelRefusal, CancellingAClaimAcrossAWrapWakesTheParkedReceiver) {
    channel<Block> ch(1);
    for (int i = 0; i != 7; ++i) {
        ASSERT_TRUE(ch.try_send(Block{i}));
        ASSERT_TRUE(ch.try_recv());
    }
    channel<Block>::select_entry first;
    channel_select_state         state;
    auto                         second = select(ch);
    {
        channel<Block>::recv_awaiter b(ch, Block{2});
        channel<Block>::recv_awaiter a(ch, Block{1});
        ch.register_select_waiter(first, state, 0);
        second.await_suspend(std::noop_coroutine());
    }
    auto receiver = ch.recv();
    ASSERT_FALSE(receiver.await_ready());
    receiver.await_suspend(std::noop_coroutine());
    {
        arm all(-1);
        ch.unregister_select_waiter(first);
    }
    EXPECT_EQ(denied, 0);
    ASSERT_EQ(ch.waiter_census().receivers, 0u);
    EXPECT_EQ(second.await_resume().get<Block>().words[0], 1);
    EXPECT_EQ(receiver.await_resume()->words[0], 2);
    EXPECT_TRUE(ch.empty());
}

TEST_F(ChannelRefusal, RefusedExtractionPassesTheReturnToTheNextSelect) {
    channel<Block> ch;
    auto           first = select(ch);
    auto           next  = select(ch);
    {
        channel<Block>::recv_awaiter unread(ch, Block{7});
        first.await_suspend(std::noop_coroutine());
        next.await_suspend(std::noop_coroutine());
    }
    bool refused = false;
    try {
        arm all(-1);
        (void) first.await_resume();
    } catch (std::bad_alloc const &) {
        refused = true;
    }
    EXPECT_TRUE(refused);
    ASSERT_EQ(ch.waiter_census().selects, 0u);
    EXPECT_EQ(next.await_resume().get<Block>().words[0], 7);
    EXPECT_TRUE(ch.empty());
}

/// A select refused the value it was woken for leaves every channel; awaited again, it waits on all of them anew.
template <typename Select>
void
select_again(Select make) {
    channel<Block> a, b;
    auto           choice = make(a, b);
    const auto     wait   = [&](channel<Block> &winner, int n) {
        ASSERT_FALSE(choice.await_ready());
        choice.await_suspend(std::noop_coroutine());
        ASSERT_EQ(a.waiter_census().selects, 1u);
        ASSERT_EQ(b.waiter_census().selects, 1u);
        channel<Block>::recv_awaiter unread(winner, Block{n});
    };
    for (int round = 0; round < 2; ++round) {
        ASSERT_NO_FATAL_FAILURE(wait(b, 7));
        bool refused = false;
        try {
            arm all(-1);
            (void) choice.await_resume();
        } catch (std::bad_alloc const &) {
            refused = true;
        }
        ASSERT_TRUE(refused);
        ASSERT_EQ(a.waiter_census().selects, 0u);
        ASSERT_EQ(b.waiter_census().selects, 0u);
        auto left = b.try_recv();
        ASSERT_TRUE(left);
        EXPECT_EQ(left->words[0], 7);
    }
    // The first channel this time, by a value that came back as well: found by its own node.
    ASSERT_NO_FATAL_FAILURE(wait(a, 8));
    const auto answer = choice.await_resume();
    EXPECT_FALSE(answer.closed);
    EXPECT_EQ(answer.index, 0u);
    ASSERT_TRUE(answer.value.has_value());
    EXPECT_EQ(answer.template get<Block>().words[0], 8);
    EXPECT_TRUE(a.empty() && b.empty());
}

TEST_F(ChannelRefusal, ASelectToldOfARefusalMayWaitAgain) {
    select_again([](auto &a, auto &b) { return select(a, b); });
}
TEST_F(ChannelRefusal, ASelectOfAVectorToldOfARefusalMayWaitAgain) {
    select_again([](auto &a, auto &b) { return select(std::vector<channel<Block> *>{&a, &b}); });
}

// Its value gone with the first answer, a select that found one at once has nothing more to say, and says that no channel closed.
TEST_F(ChannelRefusal, ASelectAnsweredAtOnceHasNoSecondAnswer) {
    const auto twice = [](auto make) {
        channel<Block> a(1), b(1);
        ASSERT_TRUE(b.try_send(Block{3}));
        auto choice = make(a, b);
        ASSERT_TRUE(choice.await_ready());
        const auto first = choice.await_resume();
        EXPECT_EQ(first.index, 1u);
        EXPECT_EQ(first.template get<Block>().words[0], 3);
        const auto second = choice.await_resume();
        EXPECT_FALSE(second.closed);
        EXPECT_FALSE(second.value.has_value());
    };
    twice([](auto &a, auto &b) { return select(a, b); });
    twice([](auto &a, auto &b) { return select(std::vector<channel<Block> *>{&a, &b}); });
}

// The two forms of a select, for a test of both.
constexpr auto of_channels = [](auto &...ch) {
    return select(ch...);
};
constexpr auto of_a_vector = [](auto &first, auto &...ch) {
    return select(std::vector<std::remove_reference_t<decltype(first)> *>{&first, &ch...});
};

template <typename Select, typename... Channels>
task<select_result>
choose(Select make, Channels &...ch) {
    co_return co_await make(ch...);
}

/// Destroyed between the hand-off and its resume, a select gives its value back as a receive does (Huly QB-1343): to the
/// receive or the select that parked since, or to the channel, and with no memory to ask for.
template <typename Select>
void
unread_choice_returns(Select make) {
    auto &scheduler = coro_scheduler();
    for (std::string const next : {"nobody", "a receive", "a select"})
        for (bool const last : {false, true}) {
            SCOPED_TRACE((last ? "the second channel, then " : "the first channel, then ") + next);
            channel<Value> a, b;
            auto          &ch     = last ? b : a;
            auto           choice = std::make_optional(choose(make, a, b));
            choice->handle().resume();
            ASSERT_TRUE(ch.try_send(Value(2)));
            auto received = receive(ch);
            auto chosen   = choose(make, ch);
            if (next == "a receive")
                received.handle().resume();
            if (next == "a select")
                chosen.handle().resume();
            {
                arm all(-1);
                choice.reset();
            }
            while (scheduler.has_ready())
                scheduler.run_ready();
            if (next == "a receive") {
                ASSERT_TRUE(received.done());
                EXPECT_EQ(received.await_resume()->text, Value(2).text);
            } else if (next == "a select") {
                ASSERT_TRUE(chosen.done());
                EXPECT_EQ(chosen.await_resume().template get<Value>().text, Value(2).text);
            } else {
                auto const left = ch.try_recv();
                ASSERT_TRUE(left) << "the value was lost";
                EXPECT_EQ(left->text, Value(2).text);
            }
            EXPECT_TRUE(a.empty() && b.empty()) << "the value came back twice";
            EXPECT_EQ(a.waiter_census().selects + b.waiter_census().selects, 0u);
        }
}

TEST_F(ChannelRefusal, UnreadChoiceReturnsWithoutAllocating) {
    unread_choice_returns(of_channels);
}
TEST_F(ChannelRefusal, UnreadChoiceOfAVectorReturnsWithoutAllocating) {
    unread_choice_returns(of_a_vector);
}

/// What receives gave back is read in the order it was sent, before what was sent after it (Huly QB-1343).
template <typename Wait>
void
comes_back_in_order(Wait make) {
    auto &scheduler = coro_scheduler();
    for (int used = 0; used <= 16; ++used) // wherever the channel's first slot stands
        for (int const receives : {1, 2, 5})
            for (int const later : {0, 1, 3, 6}) {
                SCOPED_TRACE("slot " + std::to_string(used) + ", " + std::to_string(receives) + " receives, " + std::to_string(later)
                             + " values after theirs");
                channel<Value> ch(8);
                for (int i = 0; i < used; ++i)
                    ASSERT_TRUE(ch.try_send(Value(i)) && ch.try_recv());
                std::vector<decltype(make(ch))> waits;
                for (int i = 0; i < receives; ++i)
                    waits.push_back(make(ch)), waits.back().handle().resume();
                for (int i = 1; i <= receives + later; ++i)
                    ASSERT_TRUE(ch.try_send(Value(i)));
                {
                    arm all(-1);
                    for (auto &wait : waits)
                        auto const gone = std::move(wait);
                }
                while (scheduler.has_ready())
                    scheduler.run_ready();
                for (int i = 1; i <= receives + later; ++i) {
                    auto const next = ch.try_recv();
                    ASSERT_TRUE(next);
                    EXPECT_EQ(next->text, Value(i).text);
                }
                EXPECT_TRUE(ch.empty());
            }
}

TEST_F(ChannelRefusal, ValuesGivenBackAreReadInOrderBeforeThoseSentAfterThem) {
    comes_back_in_order([](auto &ch) { return receive(ch); });
    comes_back_in_order([](auto &ch) { return ch.recv_for(1h); });
    comes_back_in_order([](auto &ch) { return choose(of_channels, ch); });
    comes_back_in_order([](auto &ch) { return choose(of_a_vector, ch); });
}

// A value that came back waits in the channel for the select it woke. Another reader builds that select's result on its way
// to the next value: the select destroyed then, the value still goes back.
TEST_F(ChannelRefusal, AReturnGivenBackAgainIsNotLostToTheReaderInBetween) {
    for (bool const read_between : {false, true}) {
        SCOPED_TRACE(read_between);
        channel<Value> ch(1);
        auto           unread = std::make_optional(receive(ch));
        unread->handle().resume();
        ASSERT_TRUE(ch.try_send(Value(1)));
        auto choice = std::make_optional(choose(of_channels, ch));
        choice->handle().resume();
        unread.reset();
        ASSERT_TRUE(ch.try_send(Value(2)));
        if (read_between) {
            EXPECT_EQ(ch.try_recv()->text, Value(2).text);
        }
        choice.reset();
        auto const back = ch.try_recv();
        ASSERT_TRUE(back) << "the value was lost";
        EXPECT_EQ(back->text, Value(1).text);
        EXPECT_EQ(ch.size(), read_between ? 0u : 1u);
    }
}

// The place a select's value would come back to is asked for as the value is handed over: the sender is told of a refusal, and
// the select waits on. The first place is the channel's own slot; the next one asks for memory.
TEST_F(ChannelRefusal, ASendRefusedAnyOfWhatASelectNeedsLosesNothing) {
    for (bool const slot_taken : {false, true}) {
        SCOPED_TRACE(slot_taken);
        int refusals = 0;
        sweep([&refusals, slot_taken](int nth) {
            channel<Block>                              ch;
            std::optional<channel<Block>::recv_awaiter> holder;
            if (slot_taken)
                holder.emplace(ch, Block{9});
            auto choice = select(ch);
            choice.await_suspend(std::noop_coroutine());
            Block message{8};
            bool  sent = false;
            try {
                arm fail(nth);
                sent = ch.try_send(std::move(message));
            } catch (std::bad_alloc const &) {
            }
            bool const refused = denied != 0;
            refusals += refused;
            EXPECT_EQ(sent, !refused);
            if (!sent) {
                EXPECT_EQ(ch.waiter_census().selects, 1u);
                EXPECT_TRUE(ch.try_send(std::move(message)));
            }
            EXPECT_EQ(choice.await_resume().get<Block>().words[0], 8);
            EXPECT_TRUE(ch.empty());
            return refused;
        });
        EXPECT_GE(refusals, slot_taken ? 2 : 1) << "the place, where the slot is taken, and the value's";
    }
}

// What a select was handed by a channel that is gone ends with it.
TEST_F(ChannelRefusal, AnUnreadChoiceOutlivesItsChannel) {
    auto           gone = std::make_unique<channel<Value>>();
    channel<Value> other;
    auto           choice = std::make_optional(choose(of_channels, other, *gone));
    choice->handle().resume();
    ASSERT_TRUE(gone->try_send(Value(2)));
    gone.reset();
    choice.reset();
    EXPECT_TRUE(other.empty());
    EXPECT_EQ(other.waiter_census().selects, 0u);
}

/// Its move may throw, its copy does not: what comes back to the channel is copied.
struct Copied {
    int                number;
    static inline bool fail = false;
    explicit Copied(int n)
        : number(n) {}
    Copied(Copied const &other) noexcept
        : number(other.number) {}
    Copied(Copied &&other) noexcept(false)
        : number(other.number) {
        if (fail)
            throw 42;
        other.number = 0;
    }
};

TEST_F(ChannelRefusal, AReturnIsCopiedWhereAMoveMayThrow) {
    channel<Copied> ch(1);
    // To the buffer, then to a parked receiver, then to a select.
    {
        channel<Copied>::recv_awaiter unread(ch, Copied{1});
        Copied::fail = true;
    }
    Copied::fail = false;
    ASSERT_EQ(ch.size(), 1u);
    EXPECT_EQ(ch.try_recv()->number, 1);
    auto receiver = ch.recv();
    ASSERT_FALSE(receiver.await_ready());
    receiver.await_suspend(std::noop_coroutine());
    {
        channel<Copied>::recv_awaiter unread(ch, Copied{2});
        Copied::fail = true;
    }
    Copied::fail = false;
    EXPECT_EQ(receiver.await_resume()->number, 2);
    auto choice = select(ch);
    choice.await_suspend(std::noop_coroutine());
    {
        channel<Copied>::recv_awaiter unread(ch, Copied{3});
        Copied::fail = true;
    }
    auto chosen  = choice.await_resume();
    Copied::fail = false;
    EXPECT_EQ(chosen.get<Copied>().number, 3);
    EXPECT_TRUE(ch.empty());
}

// The value that came back is the select's: a receive that comes first builds what the select will find, and is told what
// that is refused. Nothing moves then.
TEST_F(ChannelRefusal, AReceiveAheadOfAWokenSelectIsToldAndLosesNothing) {
    channel<Block> ch(1);
    auto           choice = select(ch);
    choice.await_suspend(std::noop_coroutine());
    {
        channel<Block>::recv_awaiter unread(ch, Block{1});
    }
    ASSERT_TRUE(ch.try_send(Block{2}));
    bool refused = false;
    try {
        arm all(-1);
        (void) ch.try_recv();
    } catch (std::bad_alloc const &) {
        refused = true;
    }
    EXPECT_TRUE(refused);
    EXPECT_EQ(ch.try_recv()->words[0], 2);
    EXPECT_EQ(choice.await_resume().get<Block>().words[0], 1);
    EXPECT_TRUE(ch.empty());
}

struct Fragile {
    static inline bool fail = false;
    Fragile()               = default;
    Fragile(Fragile &&) {
        if (fail)
            throw 42;
    }
};

TEST_F(ChannelRefusal, AThrowingReturnDoesNotEndTheChannel) {
    channel<Fragile> ch(1);
    {
        channel<Fragile>::recv_awaiter handed(ch, Fragile{});
        Fragile::fail = true;
    }
    Fragile::fail = false;
    EXPECT_TRUE(ch.empty());
    EXPECT_TRUE(ch.try_send(Fragile{}));
    EXPECT_TRUE(ch.try_recv());
}

TEST_F(ChannelRefusal, ProducerConstructionCanUnwindBeforeItHasABuffer) {
    sweep([](int nth) {
        async_stream<int>                source([]() -> task<std::optional<int>> { co_return std::nullopt; });
        std::optional<async_stream<int>> stream;
        try {
            arm fail(nth);
            stream.emplace(source.debounce(1ms));
        } catch (std::bad_alloc const &) {
        }
        const bool hit = denied != 0;
        EXPECT_EQ(stream.has_value(), !hit);
        if (!stream)
            stream.emplace(source.debounce(1ms));
        EXPECT_TRUE(stream.has_value());
        return hit;
    });
}

TEST_F(ChannelRefusal, AbandonedStreamReturnsPermitsWithoutTakingAValue) {
    auto               &scheduler = coro_scheduler();
    auto                permits   = std::make_shared<semaphore>(3);
    int                 pulled    = 0;
    async_stream<Value> source([&]() -> task<std::optional<Value>> {
        if (pulled == 3)
            co_return std::nullopt;
        co_return Value(pulled++);
    });
    auto                stream = std::make_optional(source.backpressure(3, permits));
    for (int i = 0; i < 20 && pulled != 3; ++i)
        scheduler.run_ready();
    ASSERT_EQ(pulled, 3);
    ASSERT_FALSE(permits->try_acquire());
    {
        arm all(-1);
        stream.reset();
    }
    EXPECT_EQ(denied, 0);
    for (int i = 0; i < 3; ++i)
        EXPECT_TRUE(permits->try_acquire());
    EXPECT_FALSE(permits->try_acquire());
}
} // namespace channel_refusal_test
