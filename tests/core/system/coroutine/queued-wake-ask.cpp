/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/coroutine/queued-wake-ask.cpp
 * @brief A coroutine of a program's own type may be destroyed once its `ask`, or its stream, has woken it (Huly QB-1292).
 *
 * The end of a wait on a reply -- its scope cancelled, its time over -- queues the coroutine, and the core resumes it
 * later. A `task` destroyed meanwhile takes its frame out of the queue; a coroutine of another type leaves it to the wait,
 * which in 3.3.0 did not, and the core resumed a frame that was gone. qb-io's waits are in queued-wake-teardown.
 *
 * For each form -- `ask` of a value, `ask` built in place, `stream::next()` -- :
 *  - cancelled, then destroyed by the handler that cancelled it;
 *  - two whose time ends in the same pass: the first one resumed destroys the other, queued behind it;
 *  - kept in a local after it ended, while its coroutine queues itself: that wake is the coroutine's own, and stays.
 */

#include <chrono>
#include <exception>
#include <optional>

#include <gtest/gtest.h>

#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>

#include "qb_test_own_coroutine.h"

namespace queued_wake_ask_test {

using namespace std::chrono_literals;
using qb::test::own_coroutine;
using qb::test::own_handle;

struct Question : qb::Request<int> {};
struct Pages : qb::StreamRequest<int> {};
struct Begin : qb::Event {};
struct Look : qb::Event {
    int passes = 0;
};

/// Hears the questions and answers none.
class Mute : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Question>(*this);
        registerEvent<Pages>(*this);
        co_return true;
    }
    void
    on(Question &) {}
    void
    on(Pages &) {}
};

struct by_value {
    qb::ScopedCoroContext ctx;
    qb::ActorId           mute;
    auto
    operator()(qb::duration timeout) {
        return qb::ask(ctx, mute, Question{}, timeout);
    }
};
struct in_place {
    qb::ScopedCoroContext ctx;
    qb::ActorId           mute;
    auto
    operator()(qb::duration timeout) {
        return qb::ask<Question>(ctx, mute, timeout);
    }
};
struct by_stream {
    qb::ScopedCoroContext            ctx;
    qb::ActorId                      mute;
    std::optional<qb::stream<Pages>> pages{}; ///< outlives the wait: it holds the state that queues the wake
    auto
    operator()(qb::duration timeout) {
        return pages.emplace(qb::ask_stream(ctx, mute, Pages{}, timeout)).next();
    }
};

template <typename Asks>
own_coroutine
waits(Asks &asks, qb::duration timeout, int &ended, own_coroutine *other = nullptr) {
    try {
        static_cast<void>(co_await asks(timeout));
    } catch (std::exception const &) {
    }
    ++ended;
    if (other && other->handle)
        other->end();
}

template <typename Asks>
own_coroutine
waits_then_queues_itself(Asks &asks, int &ended) {
    {
        auto operation = asks(1ms);
        try {
            static_cast<void>(co_await operation);
        } catch (std::exception const &) {
        }
        ++ended;
        qb::io::async::schedule_via_current(co_await own_handle{});
    }
    co_await std::suspend_always{};
    ++ended;
}

struct seen {
    int cancelled   = -1;
    int first       = -1;
    int second      = -1;
    int queued_self = -1;
    int stale       = -1;
};
seen g_seen;

template <typename Asks>
class Asker : public qb::Actor {
    qb::ActorId                       _mute;
    qb::io::async::cancellation_token _token;
    Asks                              _asks[4];
    int                               _ended[4]{};
    own_coroutine                     _coroutines[4];

public:
    explicit Asker(qb::ActorId mute)
        : _mute(mute)
        , _asks{Asks{{this, _token}, mute}, Asks{context(), mute}, Asks{context(), mute}, Asks{context(), mute}} {}

    ~Asker() override {
        for (auto &coroutine : _coroutines)
            if (coroutine.handle)
                coroutine.end();
    }

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Begin>(*this);
        registerEvent<Look>(*this);
        push<Begin>(id());
        co_return true;
    }

    void
    on(Begin &) {
        _coroutines[0] = waits(_asks[0], 1h, _ended[0]);
        _coroutines[1] = waits(_asks[1], 5ms, _ended[1], &_coroutines[2]);
        _coroutines[2] = waits(_asks[2], 5ms, _ended[2], &_coroutines[1]);
        _coroutines[3] = waits_then_queues_itself(_asks[3], _ended[3]);
        for (auto &coroutine : _coroutines)
            coroutine.handle.resume();
        _token.cancel();
        _coroutines[0].end();
        push<Look>(id());
    }

    void
    on(Look &look) {
        bool const all = _ended[1] + _ended[2] > 0 && _ended[3] > 0;
        if (!all || look.passes < 1000) { // the passes after the last end, too
            push<Look>(id()).passes = all ? look.passes + 1 : 0;
            return;
        }
        g_seen = {_ended[0], _ended[1], _ended[2], _ended[3], own_coroutine::resumed_after_end};
        broadcast<qb::KillEvent>();
    }
};

template <typename Asks>
class QueuedWakeAsk : public ::testing::Test {
protected:
    void
    SetUp() override {
        g_seen = {};
        own_coroutine::forget_frames();
    }
    void
    TearDown() override {
        own_coroutine::forget_frames();
    }
};
using forms = ::testing::Types<by_value, in_place, by_stream>;
TYPED_TEST_SUITE(QueuedWakeAsk, forms);

TYPED_TEST(QueuedWakeAsk, ACoroutineOfTheProgramMayEndWithItsWakeQueued) {
    qb::Main   main;
    auto const mute = main.addActor<Mute>(0);
    main.addActor<Asker<TypeParam>>(0, mute);
    main.start(false);
    ASSERT_FALSE(main.hasError());

    EXPECT_EQ(g_seen.stale, 0) << "the core resumed a coroutine that was gone";
    EXPECT_EQ(g_seen.cancelled, 0) << "destroyed as it was queued, it does not run";
    EXPECT_EQ(g_seen.first + g_seen.second, 1) << "one of the two ran, and destroyed the other";
    EXPECT_EQ(g_seen.queued_self, 2) << "the wait took a wake that was not its own as it ended";
}

} // namespace queued_wake_ask_test
