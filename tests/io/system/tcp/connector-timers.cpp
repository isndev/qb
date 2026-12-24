/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/connector-timers.cpp
 * @brief A connect that has ended leaves nothing on the loop: neither its deadline's timer nor an attempt's.
 *
 * The connector armed its deadline through `async::callback`, which nothing cancels: a connect that succeeded at once
 * left a timer on the loop until its deadline, one a connect, and a loop asked to run until it has no more work ran that
 * long. What is held here, by the number of handlers the loop has (`listener::size()`):
 *  - after a connect that succeeded, that every address refused, or that its deadline ended, the loop has what it had
 *    before -- in the completion already, the timer that is running aside -- and no more work;
 *  - a program that keeps the connector and lets it go inside the completion, or tears its loop down there or before it,
 *    leaves nothing that is read after (AddressSanitizer);
 *  - a connector that has ended and is run again completes no second time and arms nothing; a program that connects again
 *    from the completion of a connect its deadline ended is served.
 */

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include "../../shared/coroutine_test_support.h"

namespace connector_timers_test {

using namespace std::chrono_literals;
using qb::io::async::listener;
using qb::io::test::pump_until;

/// A deadline no case reaches: a timer still there was left there.
inline constexpr qb::duration kFar = 60s;

/// A loopback listener: the system completes the TCP handshake into its backlog, no accept needed.
struct loopback_server {
    qb::io::tcp::listener socket;
    std::uint16_t         port = 0;
    loopback_server() {
        if (socket.listen_v4(0, "127.0.0.1") == 0)
            port = socket.local_endpoint().port();
    }
};

[[nodiscard]] inline qb::io::endpoint
at(std::uint16_t port) {
    return qb::io::endpoint().as_in("127.0.0.1", port);
}

/// A connect that stays under way on a descriptor the loop watches: a listening socket, never writable. Only a deadline
/// ends it.
class silent_socket {
    std::shared_ptr<qb::io::tcp::listener> _listener;

public:
    static inline int attempts     = 0; ///< the connects begun on sockets of this type
    static inline int refuse_after = 0; ///< those after this many are refused at once; 0: none is

    [[nodiscard]] bool
    is_open() const noexcept {
        return _listener && _listener->is_open();
    }
    [[nodiscard]] auto
    native_handle() const noexcept {
        return _listener->native_handle();
    }
    int
    n_connect(qb::io::uri const &) {
        return n_connect(qb::io::endpoint{});
    }
    int
    n_connect(qb::io::endpoint const &) {
        if (++attempts > refuse_after && refuse_after != 0) {
            qb::io::socket::set_last_errno(ECONNREFUSED);
            return -1;
        }
        _listener = std::make_shared<qb::io::tcp::listener>();
        EXPECT_EQ(_listener->listen_v4(0, "127.0.0.1"), 0);
        qb::io::socket::set_last_errno(EINPROGRESS);
        return -1;
    }
    [[nodiscard]] int
    handshake_status() const noexcept {
        return 0;
    }
    template <typename T>
    int
    get_optval(int, int, T &out) const noexcept {
        out = T{};
        return 0;
    }
    void
    disconnect() noexcept {
        _listener.reset();
    }
};

using completion = std::function<void(bool open)>;

/// A connector the program keeps, its completion told whether the socket is open.
template <typename Socket>
struct told {
    completion on;
    void
    operator()(Socket &&socket) const {
        on(socket.is_open());
    }
};
template <typename Socket>
using connector = qb::io::async::tcp::connector<Socket, told<Socket>>;

class ConnectorTimers : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
        before                      = listener::current.size();
        silent_socket::attempts     = 0;
        silent_socket::refuse_after = 0;
    }
    void
    TearDown() override {
        listener::current.clear();
    }
    /// How many handlers the loop has that it had not before the case.
    [[nodiscard]] std::size_t
    added() const {
        return listener::current.size() - before;
    }
    std::size_t before = 0;
};

} // namespace connector_timers_test

using namespace connector_timers_test;

TEST_F(ConnectorTimers, ConnectsThatSucceededLeaveNoneOnTheLoop) {
    loopback_server server;
    ASSERT_NE(server.port, 0);
    std::vector<qb::io::tcp::socket> connected;
    std::size_t                      ended = 0;
    std::vector<std::size_t>         in_completion;
    for (int i = 0; i < 20; ++i) {
        qb::io::async::tcp::connect<qb::io::tcp::socket>(
            qb::io::uri{"tcp://127.0.0.1:" + std::to_string(server.port)},
            [&](qb::io::tcp::socket &&socket) {
                ++ended;
                in_completion.push_back(added());
                connected.push_back(std::move(socket));
            },
            kFar);
        const std::size_t wanted = static_cast<std::size_t>(i) + 1;
        ASSERT_TRUE(pump_until([&] { return ended == wanted; }, 10s)) << "connect " << i;
        ASSERT_TRUE(connected.back().is_open()) << "connect " << i;
    }
    EXPECT_EQ(added(), 0u) << "timers left by 20 connects that ended";
    for (std::size_t const n : in_completion)
        EXPECT_LE(n, 1u) << "in a completion the loop holds at most the watcher that runs it";
    EXPECT_FALSE(listener::current.has_work()) << "a loop run until its work is done would wait for a deadline of no connect";
}

TEST_F(ConnectorTimers, AConnectOverAddressesLeavesNoneOfItsAttempts) {
    loopback_server server;
    ASSERT_NE(server.port, 0);
    std::uint16_t refusing = 0;
    {
        loopback_server closed;
        refusing = closed.port;
        closed.socket.disconnect();
    }
    for (bool const answered : {true, false}) {
        SCOPED_TRACE(answered ? "the third address answers" : "every address refuses");
        int                           ended = 0;
        bool                          open  = !answered;
        std::vector<qb::io::endpoint> addresses{at(refusing), at(refusing), answered ? at(server.port) : at(refusing), at(refusing)};
        auto const                    op = std::make_shared<connector<qb::io::tcp::socket>>(told<qb::io::tcp::socket>{[&](bool o) {
                                                                             ++ended;
                                                                             open = o;
                                                                                            }},
                                                                                            addresses, "", 60.);
        op->run();
        // Windows takes about two seconds to refuse a loopback address.
        ASSERT_TRUE(pump_until([&] { return ended != 0; }, 30s));
        EXPECT_EQ(ended, 1);
        EXPECT_EQ(open, answered);
        EXPECT_EQ(added(), 0u) << "left by a connect that ended, its connector still kept";
        EXPECT_FALSE(listener::current.has_work());
    }
}

TEST_F(ConnectorTimers, AConnectItsDeadlineEndsLeavesNoneOfItsAttempts) {
    for (std::size_t const addresses : {1u, 3u}) {
        SCOPED_TRACE(std::to_string(addresses) + " address(es)");
        int        ended = 0;
        auto const op    = std::make_shared<connector<silent_socket>>(told<silent_socket>{[&](bool) { ++ended; }},
                                                                      std::vector<qb::io::endpoint>(addresses, at(9)), "", 0.05);
        op->run();
        EXPECT_EQ(added(), 2u) << "its watcher and its deadline: a share under the attempt's floor arms none";
        ASSERT_TRUE(pump_until([&] { return ended != 0; }, 10s));
        EXPECT_EQ(ended, 1);
        EXPECT_EQ(added(), 0u);
        EXPECT_FALSE(listener::current.has_work());
    }
}

TEST_F(ConnectorTimers, TheTimerOfAnAttemptGoesWithTheConnect) {
    // Three addresses that never answer and a deadline of a minute: the first attempt has its share on a timer.
    int  ended = 0;
    auto op = std::make_shared<connector<silent_socket>>(told<silent_socket>{[&](bool) { ++ended; }}, std::vector<qb::io::endpoint>(3, at(9)),
                                                         "", 60.);
    op->run();
    EXPECT_EQ(added(), 3u) << "its watcher, its deadline, its attempt's share";
    listener::current.clear(); // the loop is torn down under it: the connector lives on with the program's owner
    EXPECT_EQ(added(), 0u);
    op.reset();
    EXPECT_EQ(ended, 0) << "a connect its loop's end took is not told";
    EXPECT_FALSE(listener::current.has_work());
}

TEST_F(ConnectorTimers, AnAttemptsTimerArmsTheNextOnesInItsPlace) {
    // Three addresses that never answer, about two seconds each: the first attempt's timer begins the second attempt,
    // whose timer takes its place while it runs, and the second's begins the last, which has the deadline alone.
    int        ended = 0;
    auto const op    = std::make_shared<connector<silent_socket>>(told<silent_socket>{[&](bool) { ++ended; }},
                                                                  std::vector<qb::io::endpoint>(3, at(9)), "", 6.3);
    op->run();
    for (int const attempt : {2, 3}) {
        ASSERT_TRUE(pump_until([&] { return silent_socket::attempts != attempt - 1 || ended != 0; }, 30s));
        ASSERT_EQ(ended, 0);
        EXPECT_EQ(silent_socket::attempts, attempt);
        EXPECT_LE(added(), 3u) << "its watcher, its deadline, and at most one attempt's share";
    }
    ASSERT_TRUE(pump_until([&] { return ended != 0; }, 30s));
    EXPECT_EQ(silent_socket::attempts, 3);
    EXPECT_EQ(added(), 0u);
}

TEST_F(ConnectorTimers, TheProgramMayLetItsConnectorGoInTheCompletion) {
    loopback_server server;
    ASSERT_NE(server.port, 0);
    enum class then { let_go, let_go_and_clear };
    for (then const what : {then::let_go, then::let_go_and_clear}) {
        SCOPED_TRACE(what == then::let_go ? "lets it go" : "lets it go and tears the loop down");
        auto const in_completion = [&](auto &op, int &ended) {
            return [&, what](bool) {
                ++ended;
                op.reset();
                if (what == then::let_go_and_clear)
                    listener::current.clear();
            };
        };
        { // ended by its watcher
            int                                             ended = 0;
            std::shared_ptr<connector<qb::io::tcp::socket>> op;
            op = std::make_shared<connector<qb::io::tcp::socket>>(told<qb::io::tcp::socket>{in_completion(op, ended)},
                                                                  std::vector<qb::io::endpoint>{at(server.port)}, "", 60.);
            std::weak_ptr const gone = op;
            std::shared_ptr{op}->run();
            ASSERT_TRUE(pump_until([&] { return ended != 0; }, 10s));
            EXPECT_EQ(ended, 1);
            EXPECT_TRUE(gone.expired());
            EXPECT_EQ(added(), 0u);
        }
        { // ended by its deadline: by the timer that is let go with it
            int                                       ended = 0;
            std::shared_ptr<connector<silent_socket>> op;
            op                       = std::make_shared<connector<silent_socket>>(told<silent_socket>{in_completion(op, ended)},
                                                                                  std::vector<qb::io::endpoint>(3, at(9)), "", 0.05);
            std::weak_ptr const gone = op;
            op->run();
            ASSERT_TRUE(pump_until([&] { return ended != 0; }, 10s));
            EXPECT_EQ(ended, 1);
            EXPECT_TRUE(gone.expired());
            EXPECT_EQ(added(), 0u);
        }
    }
}

TEST_F(ConnectorTimers, TheDeadlineMayEndAConnectWhoseRefusalWaitsForTheLoop) {
    // The loop is away until both timers have elapsed: in one pass the attempt's begins the next one, refused at once,
    // whose failure waits for the end of the pass and holds the connector alone; then the deadline's completes the
    // connect, and the completion runs the loop, which lets that failure go.
    silent_socket::refuse_after = 1;
    int  ended                  = 0;
    bool pumped                 = false;
    std::make_shared<connector<silent_socket>>(told<silent_socket>{[&, kept = std::string(64, 'k')](bool open) {
                                                   ++ended;
                                                   qb::io::async::run(EVRUN_NOWAIT);
                                                   pumped = !open && kept == std::string(64, 'k');
                                               }},
                                               std::vector<qb::io::endpoint>(2, at(9)), "", 2.1)
        ->run();
    EXPECT_EQ(added(), 3u);
    std::this_thread::sleep_for(2200ms);
    ASSERT_TRUE(pump_until([&] { return ended != 0; }, 10s));
    EXPECT_EQ(silent_socket::attempts, 2);
    EXPECT_FALSE(pump_until([&] { return ended != 1; }, 50ms));
    EXPECT_TRUE(pumped) << "the completion's own state is whole after the loop it ran";
    EXPECT_EQ(added(), 0u);
}

TEST_F(ConnectorTimers, AConnectorThatEndedAndIsRunAgainArmsNothing) {
    int        ended = 0;
    auto const op    = std::make_shared<connector<silent_socket>>(told<silent_socket>{[&](bool) { ++ended; }},
                                                                  std::vector<qb::io::endpoint>(3, at(9)), "", 0.05);
    op->run();
    ASSERT_TRUE(pump_until([&] { return ended != 0; }, 10s));
    op->run(); // one connector, one completion
    EXPECT_EQ(added(), 0u);
    EXPECT_FALSE(pump_until([&] { return ended != 1; }, 150ms));
    EXPECT_EQ(op.use_count(), 1) << "nothing holds a connector that has ended";
}

TEST_F(ConnectorTimers, AProgramConnectsAgainFromTheCompletionOfAConnectItsDeadlineEnded) {
    loopback_server server;
    ASSERT_NE(server.port, 0);
    int  failed    = 0;
    bool connected = false;
    auto again     = [&](bool open) {
        EXPECT_FALSE(open);
        if (++failed == 3) // the server answers now
            qb::io::async::tcp::connect<qb::io::tcp::socket>(
                qb::io::uri{"tcp://127.0.0.1:" + std::to_string(server.port)},
                [&](qb::io::tcp::socket &&socket) { connected = socket.is_open(); }, kFar);
    };
    std::function<void()> ask = [&] {
        std::make_shared<connector<silent_socket>>(told<silent_socket>{[&](bool open) {
                                                       again(open);
                                                       if (failed < 3)
                                                           ask();
                                                   }},
                                                   std::vector<qb::io::endpoint>(3, at(9)), "", 0.03)
            ->run();
    };
    ask();
    ASSERT_TRUE(pump_until([&] { return connected; }, 10s));
    EXPECT_EQ(failed, 3);
    EXPECT_EQ(added(), 0u);
    EXPECT_FALSE(listener::current.has_work());
}
