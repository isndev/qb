/**
 * @file qb/tests/io/system/tcp/connector-kill.cpp
 * @brief The event loop's kill of the connector's watcher, at every moment of a connect (Huly QB-1284).
 *
 * The loop kills a watcher whose descriptor its backend cannot watch -- epoll's watch limit or ENOMEM, kqueue's
 * registration error, select or poll out of memory -- with three bits, EV_ERROR, EV_READ and EV_WRITE, its watcher
 * stopped (`fd_kill()`). 3.3.0's connector tested a kill as "EV_ERROR alone", never true: a kill was read as readiness,
 * SO_ERROR of a connect still under way read 0, and the connect was delivered connected; past the TCP connect, the
 * handshake waited on a watcher nobody would start again -- with no deadline, for ever. The kill is planted on the
 * connector's own watcher through the test's door to its private members (qb_test_private_member.h), both steps
 * of the loop's act (`qb::io::test::plant_the_loops_kill()`); a build without the loop's assertions also kills a
 * descriptor closed behind the loop for real, the loop's own `fd_kill()`.
 *
 * Every case forces its precondition: the connect IS under way when the kill lands -- SO_ERROR reads 0 and the
 * descriptor is not writable -- to an address that does not answer: a full accept queue drops the SYN on Linux, a port
 * bound and never listened on drops it on macOS (where a full queue answers); the case says by name if neither does.
 *
 * Platforms: compiled on Linux, macOS and Windows (registered `REQUIRES ssl network`; the POSIX headers under
 * `#if !defined(_WIN32)`, qb/io/config.h giving socket_type, socklen_t, pollfd and poll -- WSAPoll -- on Windows). The
 * kill's error is what `set_killed_error()` answers there: ENOMEM and EBADF, WSAENOBUFS and WSAENOTSOCK on Windows.
 * Run on macOS (kqueue, poll, select) and CI's Linux rows (epoll); Windows (wepoll) is read from its gate.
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

#include <chrono>
#include <cstdint>
#include <ctime>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

#if !defined(_WIN32) // on Windows qb/io/config.h gives socket_type, socklen_t, pollfd and poll (WSAPoll)
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/loop_kill.h"
#include "qb_test_private_member.h"
#include "qb_test_registered_event_access.h"

using namespace std::chrono_literals;

namespace connector_kill_test {

using qb::io::endpoint;

endpoint
loopback(std::uint16_t port) {
    return endpoint().as_in("127.0.0.1", port);
}

/// An address that does not answer, so a connect to it stays under way: a full accept queue (Linux drops the SYN), else
/// a port bound and never listened on (macOS drops it there). Port 0: this system answers both.
struct Silent {
    qb::io::tcp::listener queue;
    qb::io::tcp::socket   filler, bound;
    std::uint16_t         port = 0;

    Silent() {
        if (queue.listen_v4(0, "127.0.0.1") == 0 && ::listen(queue.native_handle(), 0) == 0
            && filler.connect(loopback(queue.local_endpoint().port())) == 0 && answers_not(queue.local_endpoint().port())) {
            port = queue.local_endpoint().port();
            return;
        }
        if (bound.init(AF_INET) == 0 && bound.bind(loopback(0)) == 0 && answers_not(bound.local_endpoint().port()))
            port = bound.local_endpoint().port();
    }

    static bool
    answers_not(std::uint16_t p) {
        qb::io::tcp::socket probe;
        const int           r = probe.connect(loopback(p), 300ms);
        probe.disconnect();
        return r != 0;
    }
};

/// What the completion was handed, and how often.
struct Outcome {
    int             calls = 0;
    bool            open  = true;
    std::error_code code;
    std::uint16_t   peer_port = 0; ///< the port a connected socket reached
};

template <typename Socket>
auto
completion(std::shared_ptr<Outcome> const &o) {
    return [o](Socket &&s, std::error_code const &code) {
        ++o->calls;
        o->open = s.is_open();
        o->code = code;
        if (s.is_open())
            o->peer_port = s.peer_endpoint().port();
        if (s.is_open())
            s.close();
    };
}

template <typename Socket, typename Negotiator = qb::io::async::tcp::no_negotiation>
using connector_of = qb::io::async::tcp::connector<Socket, decltype(completion<Socket>(nullptr)), Negotiator>;

/// The tests' door to a connector's state -- its watcher while one is registered (through the registered event's door,
/// qb_test_registered_event_access.h), its descriptor, its phase --: private members read through qb_test_private_member.h's doors,
/// opened below for each connector type the cases use; nothing in a shipped header names it (Huly QB-1284).
template <typename C>
struct connector_io_iface {
    using type = qb::io::async::IRegisteredKernelEvent *C::*;
};
template <typename C, typename S>
struct connector_socket {
    using type = S C::*;
};
template <typename C>
struct connector_tcp_up {
    using type = bool C::*;
};
template <typename>
struct door;
template <typename S, typename F, typename N>
struct door<qb::io::async::tcp::connector<S, F, N>> {
    using C = qb::io::async::tcp::connector<S, F, N>;
    static qb::io::async::IRegisteredKernelEvent *
    interface(C &c) noexcept {
        return c.*qb::io::test::private_member<connector_io_iface<C>>::pointer;
    }
    static qb::io::async::event::io *
    watcher(C &c) noexcept {
        return qb::io::test::registered_watcher<qb::io::async::event::io, C>(interface(c));
    }
    static socket_type
    descriptor(C &c) noexcept {
        return (c.*qb::io::test::private_member<connector_socket<C, S>>::pointer).native_handle();
    }
    static bool
    tcp_up(C &c) noexcept {
        return c.*qb::io::test::private_member<connector_tcp_up<C>>::pointer;
    }
};

/// The connect under way: SO_ERROR reads 0 and its descriptor is not writable.
::testing::AssertionResult
under_way(socket_type fd) {
    int       error = -1;
    socklen_t len   = sizeof error;
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &len) != 0) // Winsock takes a char *
        return ::testing::AssertionFailure() << "SO_ERROR unreadable";
    pollfd    p{fd, POLLOUT, 0};
    const int ready = ::poll(&p, 1, 0);
    if (error != 0 || ready != 0)
        return ::testing::AssertionFailure() << "the connect is not under way: SO_ERROR " << error << ", writable " << ready;
    return ::testing::AssertionSuccess();
}

/// A silent peer that accepts and says nothing: a TCP connect to it is up, a TLS handshake over it waits.
struct Mute {
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   accepted;
    std::uint16_t         port = 0;
    Mute() {
        if (listener.listen_v4(0, "127.0.0.1") == 0)
            port = listener.local_endpoint().port();
    }
};

/// A negotiation that waits for the peer's line for ever: the STARTTLS connect sits in its negotiation.
struct waiting_negotiator {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        return qb::io::async::tcp::starttls_action::want_read;
    }
};

/// A negotiation that upgrades at once: the STARTTLS connect sits in its handshake with a silent peer.
struct upgrading_at_once {
    static constexpr bool enabled = true;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        return qb::io::async::tcp::starttls_action::upgrade;
    }
};

/// What the loop's kill of a descriptor still valid tells: ENOMEM, WSAENOBUFS on Windows (`detail::set_killed_error()`).
#if defined(_WIN32)
constexpr int unwatchable = WSAENOBUFS;
#else
constexpr int unwatchable = ENOMEM;
#endif

/// One outcome, the watcher released once (the listener's count back), the socket handed never open, no completion after.
template <typename C>
void
expect_one_failure(std::shared_ptr<Outcome> const &o, std::size_t registered_before, char const *what) {
    ASSERT_TRUE(qb::io::test::pump_until([&] { return o->calls > 0; }, 1s)) << what << ": no completion -- a wait with no end";
    EXPECT_FALSE(qb::io::test::pump_until([&] { return o->calls > 1; }, 50ms)) << what << ": a second completion";
    EXPECT_EQ(o->calls, 1) << what;
    EXPECT_FALSE(o->open) << what << ": the kill was delivered as a connected socket";
    EXPECT_EQ(o->code, std::error_code(unwatchable, std::system_category()))
        << what << ": not what asking the descriptor answers (" << o->code.message() << ")";
    EXPECT_EQ(qb::io::async::listener::current.size(), registered_before) << what << ": the watcher was not released, once";
}

} // namespace connector_kill_test

// The registered event's door, once per connector type the cases plant the kill on (qb_test_registered_event_access.h).
QB_TEST_REGISTERED_EVENT_DOOR(qb::io::async::event::io, connector_kill_test::connector_of<qb::io::tcp::socket>);
QB_TEST_REGISTERED_EVENT_DOOR(qb::io::async::event::io, connector_kill_test::connector_of<qb::io::tcp::ssl::socket>);
QB_TEST_REGISTERED_EVENT_DOOR(qb::io::async::event::io,
                              connector_kill_test::connector_of<qb::io::tcp::ssl::socket, connector_kill_test::waiting_negotiator>);
QB_TEST_REGISTERED_EVENT_DOOR(qb::io::async::event::io,
                              connector_kill_test::connector_of<qb::io::tcp::ssl::socket, connector_kill_test::upgrading_at_once>);

// The connector's own doors, once per connector type (qb_test_private_member.h).
namespace connector_kill_test {
using tcp_connector       = connector_of<qb::io::tcp::socket>;
using tls_connector       = connector_of<qb::io::tcp::ssl::socket>;
using waiting_connector   = connector_of<qb::io::tcp::ssl::socket, waiting_negotiator>;
using upgrading_connector = connector_of<qb::io::tcp::ssl::socket, upgrading_at_once>;
} // namespace connector_kill_test
template struct qb::io::test::private_member_door<connector_kill_test::connector_io_iface<connector_kill_test::tcp_connector>,
                                                  &connector_kill_test::tcp_connector::io_iface_>;
template struct qb::io::test::private_member_door<
    connector_kill_test::connector_socket<connector_kill_test::tcp_connector, qb::io::tcp::socket>,
    &connector_kill_test::tcp_connector::socket_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_tcp_up<connector_kill_test::tcp_connector>,
                                                  &connector_kill_test::tcp_connector::tcp_up_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_io_iface<connector_kill_test::tls_connector>,
                                                  &connector_kill_test::tls_connector::io_iface_>;
template struct qb::io::test::private_member_door<
    connector_kill_test::connector_socket<connector_kill_test::tls_connector, qb::io::tcp::ssl::socket>,
    &connector_kill_test::tls_connector::socket_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_tcp_up<connector_kill_test::tls_connector>,
                                                  &connector_kill_test::tls_connector::tcp_up_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_io_iface<connector_kill_test::waiting_connector>,
                                                  &connector_kill_test::waiting_connector::io_iface_>;
template struct qb::io::test::private_member_door<
    connector_kill_test::connector_socket<connector_kill_test::waiting_connector, qb::io::tcp::ssl::socket>,
    &connector_kill_test::waiting_connector::socket_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_tcp_up<connector_kill_test::waiting_connector>,
                                                  &connector_kill_test::waiting_connector::tcp_up_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_io_iface<connector_kill_test::upgrading_connector>,
                                                  &connector_kill_test::upgrading_connector::io_iface_>;
template struct qb::io::test::private_member_door<
    connector_kill_test::connector_socket<connector_kill_test::upgrading_connector, qb::io::tcp::ssl::socket>,
    &connector_kill_test::upgrading_connector::socket_>;
template struct qb::io::test::private_member_door<connector_kill_test::connector_tcp_up<connector_kill_test::upgrading_connector>,
                                                  &connector_kill_test::upgrading_connector::tcp_up_>;

using namespace connector_kill_test;

class ConnectorKill : public ::testing::Test {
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

// (a) plain TCP, the connect under way: one failure, the error a kill tells -- not a connected socket.
TEST_F(ConnectorKill, APlainConnectUnderWayIsAFailureNotAConnection) {
    Silent silent;
    if (silent.port == 0)
        GTEST_SKIP() << "neither a full accept queue nor a bound port leaves a connect under way here";
    using C               = connector_of<qb::io::tcp::socket>;
    auto       o          = std::make_shared<Outcome>();
    const auto registered = qb::io::async::listener::current.size();
    auto       op         = std::make_shared<C>(completion<qb::io::tcp::socket>(o), std::vector<endpoint>{loopback(silent.port)}, "", 0.0);
    op->run();
    auto *w = door<C>::watcher(*op);
    ASSERT_NE(w, nullptr) << "the connect is not watched";
    ASSERT_TRUE(under_way(door<C>::descriptor(*op)));
    qb::io::test::plant_the_loops_kill(*w);
    op.reset();
    expect_one_failure<C>(o, registered, "plain TCP, under way");
}

// The door reads only the registered event it was written for: asked for another owner's event behind the connector's
// interface, it fails the case loudly and reads nothing -- the cast is checked, never assumed.
TEST_F(ConnectorKill, TheDoorReadsOnlyTheRegisteredEventItWasWrittenFor) {
    Silent silent;
    if (silent.port == 0)
        GTEST_SKIP() << "neither a full accept queue nor a bound port leaves a connect under way here";
    using C = connector_of<qb::io::tcp::socket>;
    auto o  = std::make_shared<Outcome>();
    auto op = std::make_shared<C>(completion<qb::io::tcp::socket>(o), std::vector<endpoint>{loopback(silent.port)}, "", 0.0);
    op->run();
    auto *const iface = door<C>::interface(*op);
    ASSERT_NE(iface, nullptr) << "the connect is not watched";
    EXPECT_NE(door<C>::watcher(*op), nullptr) << "the door written for the connector's io event read nothing";
    using Other                                = connector_of<qb::io::tcp::ssl::socket>; // another owner's registered io event
    qb::io::async::event::io *other            = nullptr;
    const auto                as_another_owner = [iface] {
        return qb::io::test::registered_watcher<qb::io::async::event::io, Other>(iface);
    };
    EXPECT_NONFATAL_FAILURE(other = as_another_owner(), "not the registered event the door was written for");
    EXPECT_EQ(other, nullptr) << "the door read a stranger's bytes";
    op.reset();
}

// (a') the same with a second address that answers: the kill fails that attempt, the next address is tried.
TEST_F(ConnectorKill, APlainConnectKilledUnderWayTriesTheNextAddress) {
    Silent silent;
    if (silent.port == 0)
        GTEST_SKIP() << "neither a full accept queue nor a bound port leaves a connect under way here";
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    using C = connector_of<qb::io::tcp::socket>;
    auto o  = std::make_shared<Outcome>();
    auto op = std::make_shared<C>(completion<qb::io::tcp::socket>(o),
                                  std::vector<endpoint>{loopback(silent.port), loopback(server.local_endpoint().port())}, "", 0.0);
    op->run();
    auto *w = door<C>::watcher(*op);
    ASSERT_NE(w, nullptr);
    ASSERT_TRUE(under_way(door<C>::descriptor(*op)));
    qb::io::test::plant_the_loops_kill(*w);
    op.reset();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return o->calls > 0; }, 2s)) << "no completion";
    EXPECT_EQ(o->calls, 1);
    EXPECT_TRUE(o->open) << "the next address was not tried: " << o->code.message();
    EXPECT_FALSE(o->code);
    EXPECT_EQ(o->peer_port, server.local_endpoint().port()) << "connected, but not to the next address: the kill was taken for a connect";
}

// (b) TLS, before the TCP connect is up: the same failure.
TEST_F(ConnectorKill, ATlsConnectKilledBeforeItsTcpConnectIsAFailure) {
    Silent silent;
    if (silent.port == 0)
        GTEST_SKIP() << "neither a full accept queue nor a bound port leaves a connect under way here";
    using C               = connector_of<qb::io::tcp::ssl::socket>;
    auto       o          = std::make_shared<Outcome>();
    const auto registered = qb::io::async::listener::current.size();
    auto       op =
        std::make_shared<C>(completion<qb::io::tcp::ssl::socket>(o), std::vector<endpoint>{loopback(silent.port)}, "localhost", 0.0, false);
    op->run();
    auto *w = door<C>::watcher(*op);
    ASSERT_NE(w, nullptr);
    ASSERT_FALSE(door<C>::tcp_up(*op));
    ASSERT_TRUE(under_way(door<C>::descriptor(*op)));
    qb::io::test::plant_the_loops_kill(*w);
    op.reset();
    expect_one_failure<C>(o, registered, "TLS, before the TCP connect");
}

// (c) TLS, past the TCP connect, its handshake waiting on a silent peer, NO deadline: one final failure at once --
// 3.3.0 set the handshake's events on the watcher the loop had stopped, and waited for ever.
TEST_F(ConnectorKill, ATlsHandshakeKilledWithNoDeadlineEndsAtOnce) {
    Mute mute;
    ASSERT_NE(mute.port, 0);
    using C               = connector_of<qb::io::tcp::ssl::socket>;
    auto       o          = std::make_shared<Outcome>();
    const auto registered = qb::io::async::listener::current.size();
    auto op = std::make_shared<C>(completion<qb::io::tcp::ssl::socket>(o), std::vector<endpoint>{loopback(mute.port)}, "localhost", 0.0, false);
    op->run();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return door<C>::tcp_up(*op); }, 2s)) << "the TCP connect never came up";
    ASSERT_EQ(mute.listener.accept(mute.accepted), qb::io::SocketStatus::Done);
    qb::io::async::run_for(20ms);
    ASSERT_EQ(o->calls, 0) << "the handshake ended before the kill: nothing to witness";
    auto *w = door<C>::watcher(*op);
    ASSERT_NE(w, nullptr) << "the handshake is not watched";
    qb::io::test::plant_the_loops_kill(*w);
    op.reset();
    expect_one_failure<C>(o, registered, "TLS, the handshake under way, no deadline");
}

// (c') The same with a deadline: the kill is the one outcome -- the deadline that comes after it delivers nothing.
TEST_F(ConnectorKill, ATlsHandshakeKilledBeforeItsDeadlineIsToldOnce) {
    Mute mute;
    ASSERT_NE(mute.port, 0);
    using C = connector_of<qb::io::tcp::ssl::socket>;
    auto o  = std::make_shared<Outcome>();
    auto op = std::make_shared<C>(completion<qb::io::tcp::ssl::socket>(o), std::vector<endpoint>{loopback(mute.port)}, "localhost", 0.3, false);
    op->run();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return door<C>::tcp_up(*op); }, 2s)) << "the TCP connect never came up";
    ASSERT_EQ(mute.listener.accept(mute.accepted), qb::io::SocketStatus::Done);
    ASSERT_EQ(o->calls, 0) << "the handshake ended before the kill: nothing to witness";
    auto *w = door<C>::watcher(*op);
    ASSERT_NE(w, nullptr);
    qb::io::test::plant_the_loops_kill(*w);
    op.reset();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return o->calls > 0; }, 1s));
    qb::io::async::run_for(500ms); // past the deadline
    EXPECT_EQ(o->calls, 1) << "the deadline delivered after the kill had";
    EXPECT_EQ(o->code, std::error_code(unwatchable, std::system_category())) << o->code.message();
}

// (d) STARTTLS: the TCP connect under way, then the negotiation waiting for its peer, then the handshake: in each
// phase the kill is a failure -- the next address while connecting, final past it.
TEST_F(ConnectorKill, AStarttlsConnectKilledInEachPhaseIsAFailure) {
    {
        Silent silent;
        if (silent.port == 0)
            GTEST_SKIP() << "neither a full accept queue nor a bound port leaves a connect under way here";
        using C               = connector_of<qb::io::tcp::ssl::socket, waiting_negotiator>;
        auto       o          = std::make_shared<Outcome>();
        const auto registered = qb::io::async::listener::current.size();
        auto op = std::make_shared<C>(completion<qb::io::tcp::ssl::socket>(o), qb::io::uri{"tcp://127.0.0.1:" + std::to_string(silent.port)},
                                      0.0, false);
        op->run();
        auto *w = door<C>::watcher(*op);
        ASSERT_NE(w, nullptr);
        ASSERT_TRUE(under_way(door<C>::descriptor(*op)));
        qb::io::test::plant_the_loops_kill(*w);
        op.reset();
        expect_one_failure<C>(o, registered, "STARTTLS, connecting");
    }
    for (int const phase : {1, 2}) { // 1: the negotiation waits; 2: the handshake waits
        Mute mute;
        ASSERT_NE(mute.port, 0);
        auto       o            = std::make_shared<Outcome>();
        const auto registered   = qb::io::async::listener::current.size();
        auto const kill_when_up = [&](auto op) {
            using C = typename decltype(op)::element_type;
            op->run();
            ASSERT_TRUE(qb::io::test::pump_until([&] { return mute.listener.accept(mute.accepted) == qb::io::SocketStatus::Done; }, 2s));
            qb::io::async::run_for(20ms);
            ASSERT_EQ(o->calls, 0) << "the STARTTLS connect ended before the kill";
            auto *w = door<C>::watcher(*op);
            ASSERT_NE(w, nullptr);
            qb::io::test::plant_the_loops_kill(*w);
        };
        if (phase == 1) {
            using C = connector_of<qb::io::tcp::ssl::socket, waiting_negotiator>;
            ASSERT_NO_FATAL_FAILURE(kill_when_up(std::make_shared<C>(completion<qb::io::tcp::ssl::socket>(o),
                                                                     qb::io::uri{"tcp://127.0.0.1:" + std::to_string(mute.port)}, 0.0, false)));
            expect_one_failure<C>(o, registered, "STARTTLS, negotiating");
        } else {
            using C = connector_of<qb::io::tcp::ssl::socket, upgrading_at_once>;
            ASSERT_NO_FATAL_FAILURE(kill_when_up(std::make_shared<C>(completion<qb::io::tcp::ssl::socket>(o),
                                                                     qb::io::uri{"tcp://127.0.0.1:" + std::to_string(mute.port)}, 0.0, false)));
            expect_one_failure<C>(o, registered, "STARTTLS, handshaking");
        }
    }
}

// (e) The controls: an ordinary completion is the loop's EV_WRITE, and a connect to a peer that listens is connected;
// EV_UNDEF -- every bit, what a fed `disconnect()` carries to an io object, which the connector never feeds itself --
// is no kill (`killed_by_its_loop()` excludes it): the connector reads it as readiness, as before.
TEST_F(ConnectorKill, AnOrdinaryCompletionAndEvUndefAreNoKill) {
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    {
        using C               = connector_of<qb::io::tcp::socket>;
        auto       o          = std::make_shared<Outcome>();
        const auto registered = qb::io::async::listener::current.size();
        auto       op =
            std::make_shared<C>(completion<qb::io::tcp::socket>(o), std::vector<endpoint>{loopback(server.local_endpoint().port())}, "", 0.0);
        op->run();
        op.reset();
        ASSERT_TRUE(qb::io::test::pump_until([&] { return o->calls > 0; }, 2s));
        EXPECT_EQ(o->calls, 1);
        EXPECT_TRUE(o->open) << "an ordinary completion was not a connection: " << o->code.message();
        EXPECT_EQ(qb::io::async::listener::current.size(), registered);
    }
    {
        // A peer that listens: once its connect completed, EV_UNDEF fed reads SO_ERROR 0, connected. The control holds
        // only where EV_UNDEF was fed -- a connect under way when run() returned; one that completed at once registers no
        // watcher and feeds nothing. A loopback connect is usually under way: connects are made until one is, and the
        // case fails if none of 20 was (the line says how many were made).
        Mute mute;
        ASSERT_NE(mute.port, 0);
        using C   = connector_of<qb::io::tcp::socket>;
        int  made = 0;
        bool fed  = false;
        for (; made < 20 && !fed; ++made) {
            auto o  = std::make_shared<Outcome>();
            auto op = std::make_shared<C>(completion<qb::io::tcp::socket>(o), std::vector<endpoint>{loopback(mute.port)}, "", 0.0);
            op->run();
            if (auto *w = door<C>::watcher(*op)) {
                w->feed_event(EV_UNDEF); // under way: the fed EV_UNDEF is its readiness
                fed = true;
            }
            op.reset();
            ASSERT_TRUE(qb::io::test::pump_until([&] { return o->calls > 0; }, 2s));
            EXPECT_EQ(o->calls, 1);
            EXPECT_TRUE(o->open) << (fed ? "EV_UNDEF was taken for a kill: " : "a connect that completed at once failed: ")
                                 << o->code.message();
        }
        std::cout << "[  UNDEF   ] EV_UNDEF " << (fed ? "fed" : "never fed") << ", " << made << " connect(s) made\n";
        EXPECT_TRUE(fed) << "no connect of " << made << " was under way when run() returned: EV_UNDEF was never fed, the control "
                         << "holds nothing";
    }
}

// The loop's own kill, in a build without its assertions: a descriptor closed behind the loop while the connect is
// under way -- the backend reports it, `fd_kill()` stops the watcher and feeds the three bits. The planted kill above
// is that act; here the loop makes it. The error is what asking a closed descriptor answers, EBADF (WSAENOTSOCK on
// Windows, `refused_descriptor_error()`). Run: kqueue, poll and select on macOS, epoll on CI's Linux rows -- each told
// it, at the first loop pass after the close (measured: kqueue, poll and select). The loop is stepped a bounded number
// of passes, each a poll of the backend -- not a span of wall time a loaded host shortens --; with no completion the
// door says which it was, a failure either way: the watcher still active -- the case's premise, the backend's report
// of the closed descriptor, not met --, or stopped by the loop -- the kill made and the connector told nothing.
//
// The number closed here is still the connector's: it shuts that number down and closes it when it fails. Nothing
// else of this process may take the number in between -- a descriptor another thread opened there would be asked and
// closed in its place. The one other thread that opens a file here is the logger's writer, which has the C library
// read the local time zone at its first line (as CleanLoop's census found): the case asks for that read first (tzset()), so no lazy open
// is left to land on the number. Were one to land there, the connector would ask a file, not a closed number: it would
// tell ENOTSOCK, not EBADF -- the error asserted below says it.
TEST_F(ConnectorKill, TheLoopsOwnKillOfAClosedDescriptorIsAFailure) {
#ifndef NDEBUG
    GTEST_SKIP() << "a build with the loop's assertions stops at a descriptor closed behind it: the loop's own kill runs "
                    "where they are compiled out (NDEBUG)";
#else
    Silent silent;
    if (silent.port == 0)
        GTEST_SKIP() << "neither a full accept queue nor a bound port leaves a connect under way here";
    using C               = connector_of<qb::io::tcp::socket>;
    auto       o          = std::make_shared<Outcome>();
    const auto registered = qb::io::async::listener::current.size();
    auto       op         = std::make_shared<C>(completion<qb::io::tcp::socket>(o), std::vector<endpoint>{loopback(silent.port)}, "", 0.0);
    op->run();
    const socket_type fd = door<C>::descriptor(*op);
    ASSERT_TRUE(under_way(fd));
#if !defined(_WIN32)
    ::tzset(); // the C library's lazy read of the local time zone, done now: no other thread's open lands on `fd`
#endif
    const std::weak_ptr<C> connector = op;
    QB_CLOSESOCKET(fd); // behind the connector and its loop
    op.reset();
    constexpr int passes = 1000; // each a poll of the backend; every backend measured tells it at the first
    for (int pass = 0; pass < passes && o->calls == 0; ++pass)
        qb::io::async::run(EVRUN_NOWAIT);
    if (o->calls == 0) {
        const auto alive = connector.lock();
        ASSERT_NE(alive, nullptr) << "the connector is gone and told nothing";
        auto *const w = door<C>::watcher(*alive);
        ASSERT_NE(w, nullptr) << "the connector unregistered its watcher and told nothing";
        if (w->is_active())
            FAIL() << "the backend told nothing of the descriptor closed behind it in " << passes << " loop passes: its watcher is "
                   << "still active -- the case's premise, the backend's report of a closed descriptor, is not met";
        FAIL() << "the loop stopped the watcher of the descriptor closed behind it (its kill) and the connector told nothing in " << passes
               << " loop passes";
    }
    EXPECT_FALSE(qb::io::test::pump_until([&] { return o->calls > 1; }, 50ms));
    EXPECT_EQ(o->calls, 1);
    EXPECT_FALSE(o->open);
#if defined(_WIN32)
    constexpr int closed = ENOTSOCK; // WSAENOTSOCK (qb/io/config.h)
#else
    constexpr int closed = EBADF;
#endif
    EXPECT_EQ(o->code, std::error_code(closed, std::system_category())) << o->code.message();
    EXPECT_EQ(qb::io::async::listener::current.size(), registered);
#endif
}
