/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

#include <any>
#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/stream.h>
#include <qb/system/cpu.h>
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
    EXPECT_EQ(first->text, Value(3).text);
    EXPECT_EQ(second->text, Value(2).text);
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
        EXPECT_EQ(value->text, Value((i + 17) % 25).text);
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

template <typename Writer>
void
check_line() {
    const std::string text(4096, 'z');
    sweep([&](int nth) {
        if constexpr (std::is_same_v<Writer, qb::io::cout>)
            testing::internal::CaptureStdout();
        else
            testing::internal::CaptureStderr();
        {
            Writer line;
            line << "line " << text << '\n';
            denied    = 0;
            countdown = nth;
        }
        countdown      = 0;
        const bool hit = denied != 0;
        Writer() << "again " << text << '\n';
        const auto output =
            std::is_same_v<Writer, qb::io::cout> ? testing::internal::GetCapturedStdout() : testing::internal::GetCapturedStderr();
        EXPECT_EQ(output, (hit ? "[cut]\n" : "line " + text + "\n") + "again " + text + "\n");
        return hit;
    });
}

TEST_F(ChannelRefusal, FinalLineCopyLeavesAMarkerOnRefusal) {
    check_line<qb::io::cout>();
    check_line<qb::io::cerr>();
}

namespace fs = std::filesystem;
struct Tree {
    fs::path root = fs::temp_directory_path() / ("qb-refusal-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Tree() {
        fs::create_directory(root);
    }
    ~Tree() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

template <typename F>
void
read_complete(F read) {
    sweep([&](int nth) {
        int  answer = -1;
        bool threw  = false;
        try {
            arm fail(nth);
            answer = static_cast<int>(read());
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        bool hit = denied != 0;
        EXPECT_EQ(threw, hit);
        if (threw)
            answer = static_cast<int>(read());
        EXPECT_EQ(answer, 2);
        return hit;
    });
}

#ifdef _WIN32
TEST_F(ChannelRefusal, DirectoryEntryAllocationFailureReachesTheCaller) {
    Tree       tree;
    const auto root  = tree.root.string();
    auto       count = [&] {
        unsigned failures = 0;
        sweep([&](int nth) {
            bool threw = false;
            try {
                arm fail(nth);
                (void) qb::detail::linux_physical_cores(root);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            EXPECT_EQ(threw, denied != 0);
            failures += threw;
            return threw;
        });
        return failures;
    };
    const auto empty = count();
    // An entry that is no CPU: its name is read all the same.
    fs::create_directory(tree.root / std::string(120, 'x'));
    EXPECT_GT(count(), empty);
}
#endif

TEST_F(ChannelRefusal, TopologyAndMembershipNeverReadAPrefix) {
    Tree       tree;
    const auto root = tree.root.string();
    for (int cpu : {0, 1}) {
        auto dir = tree.root / ("cpu" + std::to_string(cpu)) / "topology";
        fs::create_directories(dir);
        std::ofstream(dir / "core_cpus_list") << std::string(200, '1') << cpu;
    }
    read_complete([&] { return qb::detail::linux_physical_cores(root); });
    std::ofstream(tree.root / "online") << std::string(180, ' ') << "0-1";
    read_complete([&] { return qb::detail::linux_physical_cores(root); });
    auto group = std::string(90, 'q');
    fs::create_directory(tree.root / group);
    std::ofstream(tree.root / group / "cpu.max") << "150000 100000" << std::string(150, ' ');
    std::ofstream(tree.root / "membership") << "0::/" << group;
    const auto membership = (tree.root / "membership").string();
    read_complete([&] { return qb::detail::cgroup_cpu_limit(membership, root); });
}
} // namespace channel_refusal_test
