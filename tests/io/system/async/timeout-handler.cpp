/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/async/timeout-handler.cpp
 * @brief What `with_timeout` does around its handler: an activity whose timeout a fire found elapsed is spent, and the
 *        `catch` of a server's timer reads nothing of a server its handler ended (Huly QB-1284).
 *
 * A fire reads the loop's clock only to measure the time left since the activity recorded. Once a fire has found that
 * activity's timeout behind it, every later fire is behind it too -- the clock only grows, and the timeout changes only
 * with a new activity --, so the activity is cleared before the handler runs: a timer its handler arms again by hand
 * read the clock at every fire for an activity recorded once. Cleared before the handler, never after: the handler may
 * record an activity, which must stand, or end the object.
 *
 * The timer of an object that serves every peer -- an acceptor, a datagram object -- is armed again when its handler
 * throws (Huly QB-1283), which reads the object after its handler. 3.3.0 let any object end in this handler when it
 * returned; one that ended and then threw was read after its end. The listener says whether the object lives: its
 * timer's registration leaves the listener with it. A registration at the same address made for another object -- the
 * handler ended its server, built another and threw -- is not this object's.
 *
 * @ingroup Tests
 */

#include <chrono>
#include <functional>
#include <new>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include "../../shared/coroutine_test_support.h"

using namespace std::chrono_literals;
using qb::io::test::pump_until;

namespace timeout_handler_test {

using steady = std::chrono::steady_clock;

/// A timeout whose handler notes when it ran, then does what the case asks.
struct Timed : qb::io::async::with_timeout<Timed> {
    std::vector<steady::time_point>                             calls;
    std::function<void(Timed &, qb::io::async::event::timer &)> then;

    explicit Timed(qb::duration timeout)
        : with_timeout(timeout) {}

    void
    on(qb::io::async::event::timer &event) {
        calls.push_back(steady::now());
        if (then)
            then(*this, event);
    }

    /// Arms the timer by hand, as a derived class does.
    void
    by_hand(double after) {
        this->_async_event.start(after);
    }
};

/// The same on the heap, counted, for a handler that ends it.
struct Counted : qb::io::async::with_timeout<Counted> {
    static inline int fires     = 0;
    static inline int destroyed = 0;

    Counted()
        : with_timeout(20ms) {}
    ~Counted() {
        ++destroyed;
    }

    void
    on(qb::io::async::event::timer &) {
        ++fires;
        delete this;
    }
};

/// An acceptor with a timer of its own, on the heap: an object that serves every peer, and that did NOT opt in to
/// being destroyed in its handlers (`destructible_in_handlers`) -- the type of 3.3.0.
struct Acceptor
    : qb::io::use<Acceptor>::tcp::acceptor
    , qb::io::use<Acceptor>::timeout {
    struct base_io_t {};

    static inline int ticks     = 0;
    static inline int destroyed = 0;
    static inline int ended     = 0; ///< on(event::disconnected&&) calls, of any of them
    /// What the next fire does: bit 1 ends this, 2 builds another on the heap, 4 clears the listener, 8 throws; 16
    /// ends this and builds another IN ITS STORAGE, listening, with the timeout `in_place`.
    static inline int                mode     = 0;
    static inline qb::duration       in_place = 20ms;
    static inline Acceptor          *next     = nullptr;
    static inline steady::time_point built{}, last_tick{}; ///< when the one in place was built; when a timer last fired

    explicit Acceptor(qb::duration timeout = 20ms)
        : with_timeout(timeout) {}
    ~Acceptor() {
        ++destroyed;
    }

    void
    on(qb::io::tcp::socket &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        ++ended;
    }
    void
    on(qb::io::async::event::timer &) {
        ++ticks;
        last_tick      = steady::now();
        const int what = mode;
        mode           = 0; // the fires that follow do nothing
        if (what & 4)
            qb::io::async::listener::current.clear();
        if (what & 1)
            delete this;
        if (what & 2)
            next = new Acceptor;
        if (what & 16) {
            void *const storage = this;
            built               = steady::now();
            this->~Acceptor();
            next = ::new (storage) Acceptor(in_place);
            if (next->transport().listen_v4(0, "127.0.0.1") == qb::io::SocketStatus::Done)
                next->start();
        }
        if (what & 8)
            throw std::runtime_error("the acceptor's timer threw");
    }
};

class TimeoutHandler : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::async::init();
        Counted::fires = Counted::destroyed = 0;
        Acceptor::ticks = Acceptor::destroyed = Acceptor::ended = Acceptor::mode = 0;
        Acceptor::next                                                           = nullptr;
        Acceptor::in_place                                                       = 20ms;
    }
};

} // namespace timeout_handler_test

using namespace timeout_handler_test;

/**
 * @test A timer its handler arms again by hand, one activity recorded once: each fire calls the handler at its delay
 */
TEST_F(TimeoutHandler, ATimerArmedAgainByHandFiresAtItsOwnDelayAfterOneActivity) {
    Timed timer(20ms);
    timer.updateTimeout();
    timer.then = [](Timed &, qb::io::async::event::timer &event) {
        event.start(0.005);
    };
    EXPECT_TRUE(pump_until([&] { return timer.calls.size() >= 5u; }, 3s)) << "the handler ran " << timer.calls.size() << " time(s)";
}

/**
 * @test An activity the handler records stands: the timer it then arms by hand, early, does not call the handler early
 * @brief The fire cleared the activity it found elapsed BEFORE the handler: cleared after, the handler's own would be lost.
 */
TEST_F(TimeoutHandler, AnActivityRecordedInTheHandlerStands) {
    Timed timer(60ms);
    timer.updateTimeout();
    timer.then = [](Timed &self, qb::io::async::event::timer &event) {
        if (self.calls.size() == 1u) {
            self.updateTimeout(); // an activity, now: the timeout runs from here
            event.start(0.005);   // and a fire far before it
        }
    };
    ASSERT_TRUE(pump_until([&] { return timer.calls.size() >= 2u; }, 5s)) << "the handler ran " << timer.calls.size() << " time(s)";
    EXPECT_GE(timer.calls[1] - timer.calls[0], 50ms) << "the early fire called the handler: the activity its handler recorded was lost";
}

/**
 * @test setTimeout() in the handler arms the timeout from there
 */
TEST_F(TimeoutHandler, SetTimeoutInTheHandlerArmsTheTimeoutFromThere) {
    Timed timer(20ms);
    timer.updateTimeout();
    timer.then = [](Timed &self, qb::io::async::event::timer &) {
        if (self.calls.size() == 1u)
            self.setTimeout(60ms);
    };
    ASSERT_TRUE(pump_until([&] { return timer.calls.size() >= 2u; }, 5s)) << "the handler ran " << timer.calls.size() << " time(s)";
    EXPECT_GE(timer.calls[1] - timer.calls[0], 50ms);
}

/**
 * @test A handler that throws leaves a timer the next arming by hand fires as the timeout
 */
TEST_F(TimeoutHandler, AfterAHandlerThatThrowsAnArmingByHandFiresTheHandler) {
    Timed timer(20ms);
    timer.updateTimeout();
    timer.then = [](Timed &self, qb::io::async::event::timer &) {
        if (self.calls.size() == 1u)
            throw std::runtime_error("the handler threw");
    };
    ASSERT_TRUE(pump_until([&] { return timer.calls.size() >= 1u; }, 3s));
    timer.by_hand(0.005);
    EXPECT_TRUE(pump_until([&] { return timer.calls.size() >= 2u; }, 3s)) << "the timer armed by hand after the throw did not call the handler";
}

/**
 * @test An object its handler ends, an activity recorded: nothing of it is written after the handler
 */
TEST_F(TimeoutHandler, AnObjectItsHandlerEndsIsNotWrittenAfterIt) {
    auto *timer = new Counted;
    timer->updateTimeout();
    ASSERT_TRUE(pump_until([&] { return Counted::fires == 1; }, 3s));
    EXPECT_EQ(Counted::destroyed, 1);
    (void) pump_until([] { return false; }, 60ms);
    EXPECT_EQ(Counted::fires, 1);
}

/**
 * @test A server that ends in its timer handler and then throws is not read after its end
 * @brief 3.3.0 let it end there when the handler returned; the `catch` that arms a server's timer again read it.
 */
TEST_F(TimeoutHandler, AServerItsTimerHandlerEndsBeforeItThrowsIsNotRead) {
    auto *acceptor = new Acceptor;
    ASSERT_EQ(acceptor->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    acceptor->start();
    Acceptor::mode = 1 | 8;
    ASSERT_TRUE(pump_until([] { return Acceptor::ticks == 1; }, 3s));
    EXPECT_EQ(Acceptor::destroyed, 1);
    (void) pump_until([] { return false; }, 80ms);
    EXPECT_EQ(Acceptor::ticks, 1) << "a timer fired for a server that had ended";
}

/**
 * @test A server that ends, builds another and throws: the other's registration is not taken for the ended one's
 * @brief The registrations of one type are recycled: the new server's is at the address of the ended one's.
 */
TEST_F(TimeoutHandler, AServerThatEndsBuildsAnotherAndThrowsIsNotReadThroughTheOthersRegistration) {
    auto *acceptor = new Acceptor;
    ASSERT_EQ(acceptor->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    acceptor->start();
    Acceptor::mode = 1 | 2 | 8;
    ASSERT_TRUE(pump_until([] { return Acceptor::ticks == 1; }, 3s));
    EXPECT_EQ(Acceptor::destroyed, 1);
    ASSERT_NE(Acceptor::next, nullptr);
    // the other server's own timer, armed by its constructor, goes on firing
    EXPECT_TRUE(pump_until([] { return Acceptor::ticks >= 2; }, 3s)) << "the timer of the server built in the handler never fired";
    delete Acceptor::next;
    EXPECT_EQ(Acceptor::destroyed, 2);
}

/**
 * @test A server whose handler throws and that lives goes on, its timer armed again
 */
TEST_F(TimeoutHandler, AServerThatLivesHasItsTimerArmedAgainAfterAThrow) {
    Acceptor acceptor;
    ASSERT_EQ(acceptor.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    acceptor.start();
    Acceptor::mode = 8;
    ASSERT_TRUE(pump_until([] { return Acceptor::ticks == 1; }, 3s));
    // armed again by the catch: its second fire, whose handler returns without arming it, is the proof
    EXPECT_TRUE(pump_until([] { return Acceptor::ticks >= 2; }, 3s)) << "the timer of a server that goes on stopped after its handler threw";
    EXPECT_TRUE(acceptor.is_connected());
}

/**
 * @test A server whose handler clears the listener and throws: its registration is detached, its timer is not armed
 */
TEST_F(TimeoutHandler, AServerWhoseHandlerClearsTheListenerAndThrowsIsNotArmedAgain) {
    {
        Acceptor acceptor;
        ASSERT_EQ(acceptor.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        acceptor.start();
        Acceptor::mode = 4 | 8;
        ASSERT_TRUE(pump_until([] { return Acceptor::ticks == 1; }, 3s));
        (void) pump_until([] { return false; }, 80ms);
        EXPECT_EQ(Acceptor::ticks, 1) << "a timer was armed on a registration the listener no longer holds";
    }
    EXPECT_EQ(Acceptor::destroyed, 1);
}

/**
 * @test A server that ends and builds another IN ITS OWN STORAGE before it throws: the other is alive, and left alone
 * @brief Both addresses are the ended one's -- the object's, and its registration's, recycled last in first out --, so
 *        the listener answers "alive", and what is read is the server built there. What happens to THAT server, whose
 *        handler threw nothing: the line logged for the throw is written for it ("on(event::timer) threw ... the object
 *        goes on, its timer armed again: it serves every peer"); its timer, armed by its constructor, is left as it
 *        is -- the catch arms a timer only when it is not armed -- and fires once, at its own timeout; it is not ended.
 */
TEST_F(TimeoutHandler, AServerBuiltInTheStorageOfTheOneThatEndedAndThrewKeepsItsOwnTimer) {
    alignas(Acceptor) static unsigned char storage[sizeof(Acceptor)];
    auto                                  *acceptor = ::new (storage) Acceptor;
    ASSERT_EQ(acceptor->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    acceptor->start();
    Acceptor::mode = 16 | 8;
    ASSERT_TRUE(pump_until([] { return Acceptor::ticks == 1; }, 3s));
    ASSERT_EQ(static_cast<void *>(Acceptor::next), static_cast<void *>(storage));
    EXPECT_EQ(Acceptor::destroyed, 1);
    EXPECT_TRUE(Acceptor::next->is_connected());
    EXPECT_TRUE(pump_until([] { return Acceptor::ticks >= 2; }, 3s)) << "the timer of the server built in place never fired";
    EXPECT_GE(Acceptor::last_tick - Acceptor::built, 15ms) << "its timer fired before its own timeout: the catch armed it";
    (void) pump_until([] { return false; }, 80ms);
    EXPECT_EQ(Acceptor::ticks, 2) << "a second timer was armed for the server built in place";
    EXPECT_EQ(Acceptor::ended, 0) << "the server built in place was ended for what the one before it threw";
    EXPECT_TRUE(Acceptor::next->is_connected());
    Acceptor::next->~Acceptor();
}

/**
 * @test The same, the server built in place having NO timeout: it does not end up with a timer armed
 */
TEST_F(TimeoutHandler, AServerWithNoTimeoutBuiltInTheStorageOfTheOneThatThrewGetsNoTimer) {
    alignas(Acceptor) static unsigned char storage[sizeof(Acceptor)];
    auto                                  *acceptor = ::new (storage) Acceptor;
    ASSERT_EQ(acceptor->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    acceptor->start();
    Acceptor::in_place = qb::duration::zero();
    Acceptor::mode     = 16 | 8;
    ASSERT_TRUE(pump_until([] { return Acceptor::ticks == 1; }, 3s));
    ASSERT_EQ(static_cast<void *>(Acceptor::next), static_cast<void *>(storage));
    EXPECT_TRUE(Acceptor::next->is_connected());
    (void) pump_until([] { return false; }, 100ms);
    EXPECT_EQ(Acceptor::ticks, 1) << "a timer was armed for a server that has no timeout";
    EXPECT_EQ(Acceptor::ended, 0);
    EXPECT_TRUE(Acceptor::next->is_connected());
    Acceptor::next->~Acceptor();
}
