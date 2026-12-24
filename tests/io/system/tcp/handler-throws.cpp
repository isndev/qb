/**
 * @file qb/tests/io/system/tcp/handler-throws.cpp
 * @brief Over TCP, end to end: a session handler that throws -- its message handler, its inactivity timeout's -- ends
 *        its session with `handler_error` and its server goes on; a server's `on(Session&)` hook that throws ends that
 *        session, through the io's own `disconnect(int)`; an acceptor whose handler throws, or does not take the
 *        connection, closes that connection and goes on accepting (Huly QB-1283).
 *
 * A session's `on(message)` ran under the text protocol's `noexcept onMessage()`, itself under the io's `noexcept`
 * read loop, an acceptor's `on(socket)` under the accept protocol's, and a session's timeout handler under
 * `with_timeout::on`'s: a throw terminated the process -- every connection with it. Now the read loop contains a
 * handler's exception (logged, the session ended with `disconnect_reason::handler_error`, its server told as for any
 * end), the timeout of an io object does the same, and the accept protocol contains its handler's (logged, the acceptor
 * still listening) and closes a connection its handler did not take, which leaked before. The bases' own cases,
 * handler by handler, are in async-bases/async-bases-framing.cpp; the protocols', in
 * unit/protocol/protocol-handler-throws.cpp; a datagram server's, in session/text-session-loopback.cpp; QUIC stream
 * sessions', in unit/quic/quic-adapter.cpp.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/loopback_fixture.h"
#include "../../shared/own_log.h"

using namespace std::chrono_literals;

namespace handler_throws_test {

/// What a handler throws here: a type of its own.
struct handler_threw : std::runtime_error {
    using std::runtime_error::runtime_error;
};

constexpr int kHandlerError = static_cast<int>(qb::io::async::event::disconnect_reason::handler_error);

class EchoServer;

/// Echoes each line; a line "boom" makes its handler throw. It declares a `disconnect()` of its own, which hides the
/// io's `disconnect(int)`: what qb-io ends it with must be the base's (Huly QB-1283).
class EchoSession : public qb::io::use<EchoSession>::tcp::client<EchoServer> {
public:
    using Protocol = qb::protocol::text::command<EchoSession>;

    explicit EchoSession(IOServer &server)
        : client(server) {}

    void on(Protocol::message &&message);
    void on(qb::io::async::event::disconnected &&event);
    void disconnect() noexcept;
};

class EchoServer : public qb::io::use<EchoServer>::tcp::server<EchoSession> {
public:
    std::vector<int> reasons;                 ///< the reason each session ended with
    std::size_t      hooks           = 0;     ///< on(Session&) calls
    std::size_t      own_disconnects = 0;     ///< calls of a session's own disconnect()
    bool             throw_in_hook   = false; ///< the first on(Session&) throws
    bool             end_in_hook     = false; ///< ... after ending its session with a code of its own (9)

    void
    on(IOSession &session) {
        if (++hooks == 1 && throw_in_hook) {
            if (end_in_hook)
                static_cast<IOSession::base_io_t &>(session).disconnect(9);
            throw handler_threw("the server's on(Session&) hook threw");
        }
    }
};

void
EchoSession::on(Protocol::message &&message) {
    if (message.text == "boom")
        throw handler_threw("the session's on(message) threw");
    if (message.text == "quit") { // ends with a code of its own, then throws: that end stands
        static_cast<base_io_t &>(*this).disconnect(7);
        throw handler_threw("the session's on(message) threw after it ended its connection");
    }
    *this << message.text << '\n';
}

void
EchoSession::on(qb::io::async::event::disconnected &&event) {
    server().reasons.push_back(event.reason);
}

void
EchoSession::disconnect() noexcept {
    ++server().own_disconnects;
}

/// An acceptor whose first `on(socket)` throws before taking the socket -- or, `ignore_first`, returns without taking
/// it; it keeps the ones after.
class FlakyAcceptor : public qb::io::use<FlakyAcceptor>::tcp::acceptor {
public:
    std::size_t                      handled      = 0;
    bool                             ignore_first = false;
    std::vector<qb::io::tcp::socket> kept;

    void
    on(qb::io::tcp::socket &&socket) {
        if (++handled == 1) {
            if (ignore_first)
                return;
            throw handler_threw("the acceptor's on(socket) threw");
        }
        kept.push_back(std::move(socket));
    }

    void
    on(qb::io::async::event::disconnected &&) {}
};

class TimedServer;

/// A session whose inactivity timeout fires after 50 ms of silence, and whose timeout handler throws.
class TimedSession
    : public qb::io::use<TimedSession>::tcp::client<TimedServer>
    , public qb::io::use<TimedSession>::timeout {
public:
    using Protocol = qb::protocol::text::command<TimedSession>;

    // Neither this name nor the reason the program reports can divert the timer's
    // exception from the io base. Its connection must end with handler_error.
    using base_io_t = TimedSession;
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return 73;
    }

    explicit TimedSession(IOServer &server)
        : client(server)
        , with_timeout(std::chrono::milliseconds(50)) {}

    void on(Protocol::message &&message);
    void on(qb::io::async::event::timer &);
    void on(qb::io::async::event::disconnected &&event);
    void disconnect(int = 0) noexcept; ///< of its own, hiding the io's: what its timer's containment ends it with is the io's
};

class TimedServer : public qb::io::use<TimedServer>::tcp::server<TimedSession> {
public:
    std::vector<int> reasons; ///< the reason each session ended with
    std::size_t      fires           = 0;
    std::size_t      own_disconnects = 0;
};

void
TimedSession::on(Protocol::message &&) {}

void
TimedSession::on(qb::io::async::event::timer &) {
    ++server().fires;
    throw handler_threw("the session's on(event::timer) threw");
}

void
TimedSession::on(qb::io::async::event::disconnected &&event) {
    server().reasons.push_back(event.reason);
}

void
TimedSession::disconnect(int) noexcept {
    ++server().own_disconnects;
}

/// A client kept after its connection, whose timer's handler throws.
class TimedClient
    : public qb::io::use<TimedClient>::tcp::client<>
    , public qb::io::use<TimedClient>::timeout {
public:
    using Protocol = qb::protocol::text::command<TimedClient>;

    std::vector<int> reasons; ///< the reason of each end it was told
    std::size_t      fires = 0;

    TimedClient()
        : with_timeout(qb::duration::zero()) {}

    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::timer &) {
        ++fires;
        throw handler_threw("the client's on(event::timer) threw");
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        reasons.push_back(event.reason);
    }
};

/// A component of the program's own: it ends as it is asked to, and says no more of it.
struct Bare {
    std::vector<int> asked; ///< the reason of each `disconnect()`
    void
    disconnect(int reason) noexcept {
        asked.push_back(reason);
    }
};
/// One that tells its reason, and has an `is_connected()` that means another thing.
struct WithAReason : Bare {
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return asked.empty() ? 0 : asked.back();
    }
    [[nodiscard]] bool
    is_connected() const noexcept {
        return false;
    }
};

/// An object on such a component, whose timer's handler throws -- after it ended it, or not.
template <typename Component>
class OwnSession
    : public Component
    , public qb::io::async::with_timeout<OwnSession<Component>> {
public:
    using base_io_t        = Component;
    std::size_t fires      = 0;
    bool        ends_first = false;

    OwnSession()
        : qb::io::async::with_timeout<OwnSession>(qb::duration::zero()) {}

    void
    on(qb::io::async::event::timer &) {
        ++fires;
        if (ends_first)
            this->disconnect(9);
        throw handler_threw("the object's on(event::timer) threw");
    }
};

/// An acceptor with a housekeeping timer of its own that throws: an acceptor serves every peer, so the throw is logged
/// and it goes on accepting -- ended, the server was deaf to every connection after it (Huly QB-1283).
class TickingAcceptor
    : public qb::io::use<TickingAcceptor>::tcp::acceptor
    , public qb::io::use<TickingAcceptor>::timeout {
    struct base_io_t {};

public:
    static constexpr bool            accepts_connections = false;
    std::size_t                      ticks               = 0;
    std::vector<qb::io::tcp::socket> kept;
    std::vector<int>                 reasons;

    TickingAcceptor()
        : with_timeout(std::chrono::milliseconds(20)) {}

    void
    on(qb::io::tcp::socket &&socket) {
        kept.push_back(std::move(socket));
    }
    void
    on(qb::io::async::event::timer &) {
        ++ticks;
        throw handler_threw("the acceptor's timer threw");
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        reasons.push_back(event.reason);
    }
};

class OwnReasonServer;

/// A session that declares a `disconnection_reason()` of its own, which says something else than its io's: what a hook
/// that throws is read and ended by must be its io base's.
class OwnReasonSession : public qb::io::use<OwnReasonSession>::tcp::client<OwnReasonServer> {
public:
    using Protocol = qb::protocol::text::command<OwnReasonSession>;

    explicit OwnReasonSession(IOServer &server)
        : client(server) {}

    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return 42;
    }
    void on(Protocol::message &&message);
    void on(qb::io::async::event::disconnected &&event);
};

class OwnReasonServer : public qb::io::use<OwnReasonServer>::tcp::server<OwnReasonSession> {
public:
    std::vector<int> reasons; ///< the reason each session ended with

    void
    on(IOSession &) {
        throw handler_threw("the server's on(Session&) hook threw");
    }
};

void
OwnReasonSession::on(Protocol::message &&) {}

void
OwnReasonSession::on(qb::io::async::event::disconnected &&event) {
    server().reasons.push_back(event.reason);
}

/// A type with a member named as an acceptor's, which serves ONE peer: never taken for an object that serves every
/// peer -- only a transport that declares `accepts_connections` makes one.
// The timer and the disconnection path must both see a connection, whatever the
// program calls its own acceptor or server. A standalone client alone can opt in.
class Independent
    : public qb::io::use<Independent>::tcp::client<>
    , public qb::io::async::destructible_in_handlers<Independent> {
    struct transport {};

public:
    static constexpr bool has_server          = true;
    static constexpr bool accepts_connections = true;
    using client::disconnect_now;
    Independent() = default;
};

static_assert(!qb::io::async::detail::serves_every_peer<Independent>);
static_assert(qb::io::async::detail::has_socket_transport<Independent>);
static_assert(qb::io::async::detail::opt_in_of<Independent>() == qb::io::async::detail::opt_in::honoured);

#ifdef QB_HAS_SSL
struct Encrypted : qb::io::use<Encrypted>::tcp::ssl::client<> {
    int transport = 0;
};
static_assert(qb::io::async::detail::tls_io<Encrypted>);
static_assert(qb::io::async::detail::says_handshaking<Encrypted>);
#endif

class Registry;
struct NamedSession : qb::io::use<NamedSession>::tcp::client<Registry> {
    using client::client;
    using client::dispose;
    static constexpr bool has_server = false;
    int                   server     = 0;
    int                   id         = 0;
};

class Registry : public qb::io::use<Registry>::tcp::io_handler<NamedSession> {
public:
    std::vector<qb::uuid> ended;
    void
    disconnected(qb::uuid ident) {
        ended.push_back(ident);
    }
};

struct HasAnAcceptorsMember {
    qb::io::tcp::socket &getAccepted();
};

/// The loop pumped while `peer` waits: true once the peer reads the end of its connection (a clean close).
bool
peer_reads_its_end(qb::io::tcp::socket &peer, std::chrono::milliseconds budget = qb::io::test::kLoopbackWaitBudget) {
    peer.set_nonblocking(true);
    const auto deadline = std::chrono::steady_clock::now() + budget;
    char       byte     = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        const int n = peer.read(&byte, 1);
        if (n <= 0 && qb::io::socket::get_last_errno() == 0)
            return true; // read() clears the error on the peer's clean close
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

/// The loop pumped while `peer` reads `want` bytes.
std::string
echo_of(qb::io::tcp::socket &peer, std::size_t want, std::chrono::milliseconds budget = qb::io::test::kLoopbackWaitBudget) {
    peer.set_nonblocking(true);
    std::string got;
    const auto  deadline = std::chrono::steady_clock::now() + budget;
    char        buffer[64];
    while (got.size() < want && std::chrono::steady_clock::now() < deadline) {
        qb::io::async::run(EVRUN_NOWAIT);
        if (const int n = peer.read(buffer, sizeof(buffer)); n > 0)
            got.append(buffer, static_cast<std::size_t>(n));
        else
            std::this_thread::sleep_for(1ms);
    }
    return got;
}

class HandlerThrows : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::async::init();
    }
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }
};

} // namespace handler_throws_test

using namespace handler_throws_test;

// An acceptor serves every peer by its transport's declaration,
// never by a member's name.
static_assert(qb::io::transport::accept::accepts_connections, "an acceptor's transport declares that it serves every peer");
#ifdef QB_HAS_SSL
static_assert(qb::io::transport::saccept::accepts_connections, "a TLS acceptor's transport declares that it serves every peer");
#endif
static_assert(qb::io::async::detail::serves_every_peer<FlakyAcceptor>, "an acceptor serves every peer");
static_assert(!qb::io::async::detail::serves_every_peer<HasAnAcceptorsMember>, "a member's name does not make an acceptor");
static_assert(!qb::io::async::detail::serves_every_peer<EchoSession>, "a connection serves one peer");

TEST_F(HandlerThrows, DisposalUsesTheServerAndIdOfTheTcpClient) {
    Registry     registry;
    NamedSession session{registry};
    const auto   ident = session.client::id();
    session.dispose();
    EXPECT_EQ(registry.ended, (std::vector<qb::uuid>{ident}));
}

TEST_F(HandlerThrows, AStandaloneClientCanOptInAndDisconnectEvenWithItsOwnServerFlag) {
    Independent client;
    client.disconnect_now();
    EXPECT_FALSE(client.is_connected());
}

TEST_F(HandlerThrows, ASessionWhoseMessageHandlerThrowsEndsWithHandlerErrorAndItsServerGoesOn) {
    EchoServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = server.transport().local_endpoint().port();
    server.start();

    qb::io::tcp::socket thrower;
    ASSERT_EQ(thrower.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 1u; })) << "the session never registered";
    ASSERT_EQ(thrower.write("boom\n", 5), 5);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "the session whose handler threw never ended";
    EXPECT_EQ(server.reasons, (std::vector<int>{kHandlerError}));
    EXPECT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 0u; })) << "the server still holds the session";
    EXPECT_TRUE(peer_reads_its_end(thrower)) << "the connection of the session that ended was not closed";

    qb::io::tcp::socket next;
    ASSERT_EQ(next.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_EQ(next.write("ping\n", 5), 5);
    EXPECT_EQ(echo_of(next, 5), "ping\n") << "the server stopped serving after a session's handler threw";
}

TEST_F(HandlerThrows, AServerWhoseSessionHookThrowsEndsThatSessionAndGoesOn) {
    EchoServer server;
    server.throw_in_hook = true;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = server.transport().local_endpoint().port();
    server.start();

    qb::io::tcp::socket first;
    ASSERT_EQ(first.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "the session whose hook threw never ended";
    EXPECT_EQ(server.reasons, (std::vector<int>{kHandlerError}));
    EXPECT_EQ(server.hooks, 1u);
    EXPECT_EQ(server.own_disconnects, 0u) << "the session was ended through its own disconnect(), not the io's";
    EXPECT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 0u; })) << "the server still holds the session";
    EXPECT_TRUE(peer_reads_its_end(first));

    qb::io::tcp::socket next;
    ASSERT_EQ(next.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_EQ(next.write("ping\n", 5), 5);
    EXPECT_EQ(echo_of(next, 5), "ping\n") << "the server stopped accepting after a hook threw";
    EXPECT_EQ(server.hooks, 2u);
}

TEST_F(HandlerThrows, AnAcceptorWhoseHandlerThrowsClosesThatConnectionAndGoesOnAccepting) {
    FlakyAcceptor acceptor;
    ASSERT_EQ(acceptor.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = acceptor.transport().local_endpoint().port();
    acceptor.start();

    qb::io::tcp::socket first;
    ASSERT_EQ(first.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return acceptor.handled == 1u; })) << "the first connection was never handed over";
    EXPECT_TRUE(peer_reads_its_end(first)) << "the connection its handler did not take was left open";
    EXPECT_EQ(acceptor.handled, 1u) << "the connection was handed over again";

    qb::io::tcp::socket next;
    ASSERT_EQ(next.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return acceptor.kept.size() == 1u; })) << "the acceptor stopped accepting";
    EXPECT_EQ(acceptor.handled, 2u);
    EXPECT_TRUE(acceptor.is_connected()) << "the acceptor ended";
}

TEST_F(HandlerThrows, AnAcceptorWhoseHandlerDoesNotTakeTheConnectionClosesItAndGoesOnAccepting) {
    // Not a throw: a handler that turns a connection away by returning. The read loop's flush() only forgot the
    // accepted descriptor, which leaked open for the life of the process, its peer never told (Huly QB-1283).
    FlakyAcceptor acceptor;
    acceptor.ignore_first = true;
    ASSERT_EQ(acceptor.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = acceptor.transport().local_endpoint().port();
    acceptor.start();

    qb::io::tcp::socket first;
    ASSERT_EQ(first.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return acceptor.handled == 1u; })) << "the first connection was never handed over";
    EXPECT_TRUE(peer_reads_its_end(first)) << "the connection its handler did not take was left open";

    qb::io::tcp::socket next;
    ASSERT_EQ(next.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return acceptor.kept.size() == 1u; })) << "the acceptor stopped accepting";
    EXPECT_EQ(acceptor.handled, 2u);
    EXPECT_TRUE(acceptor.kept.front().is_open()) << "a connection the handler took was closed";
}

TEST_F(HandlerThrows, ASessionWhoseTimeoutHandlerThrowsEndsWithHandlerError) {
    // A session's inactivity timeout is one of its handlers: contained by the listener, the throw left the session
    // open with no inactivity bound at all -- the timer is not re-armed by a fire. It ends the session now, as its
    // data path's handlers do (Huly QB-1283).
    TimedServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = server.transport().local_endpoint().port();
    server.start();

    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return server.fires == 1u; })) << "the session's timeout never fired";
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "a session whose timeout handler threw stayed open";
    EXPECT_EQ(server.reasons, (std::vector<int>{kHandlerError}));
    EXPECT_EQ(server.own_disconnects, 0u) << "the session was ended through its own disconnect(), not the io's";
    EXPECT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 0u; })) << "the server still holds the session";
    EXPECT_TRUE(peer_reads_its_end(peer));
}

TEST_F(HandlerThrows, AClientWhoseTimerThrowsAfterItEndedKeepsThatEnd) {
    // The connection HAD ended before the timer's handler threw: by its peer, whose clean end leaves the reason 0
    // (`peer_closed`), by the program, or by an earlier throw. An owner that reads the reason of its client later must
    // read that end, and is told no other.
    const auto ended_by = [](auto &&end) {
        qb::io::tcp::listener listener;
        EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        TimedClient client;
        EXPECT_EQ(client.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
        qb::io::tcp::socket peer;
        EXPECT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
        client.start();
        end(client, peer);
        EXPECT_TRUE(qb::io::test::pump_until([&] { return !client.reasons.empty(); })) << "the client never ended";
#ifdef QB_WITH_LOGGING
        qb::io::test::own_log log;
#endif
        const auto fires = client.fires;
        client.setTimeout(std::chrono::milliseconds(10));
        EXPECT_TRUE(qb::io::test::pump_until([&] { return client.fires == fires + 1u; })) << "the client's timer never fired";
        for (int pass = 0; pass < 20; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
#ifdef QB_WITH_LOGGING
        const auto logged = log.drained();
        EXPECT_NE(logged.find("contained, the object ends: it had ended before its handler threw"), std::string::npos) << logged;
#endif
        return std::pair{client.reasons, client.disconnection_reason()};
    };
    EXPECT_EQ(ended_by([](auto &, auto &peer) { peer.close(); }), (std::pair{std::vector<int>{0}, 0})) << "by its peer";
    EXPECT_EQ(ended_by([](auto &client, auto &) { client.disconnect(7); }), (std::pair{std::vector<int>{7}, 7})) << "by the program";
    EXPECT_EQ(ended_by([](auto &client, auto &) { client.setTimeout(std::chrono::milliseconds(10)); }),
              (std::pair{std::vector<int>{kHandlerError}, kHandlerError}))
        << "by an earlier throw";
}

TEST_F(HandlerThrows, AComponentOfTheProgramsIsAskedForItsReasonAlone) {
    // An object on no io base of qb's names its own component `base_io_t`. What its timer's handler throws ends it
    // through `disconnect(int)`, unless it says with `disconnection_reason()` that it had ended. An `is_connected()` is
    // the component's own word: one not connected yet has not ended.
    const auto run = [](auto &object) {
        object.setTimeout(std::chrono::milliseconds(10));
        EXPECT_TRUE(qb::io::test::pump_until([&] { return object.fires == 1u; })) << "its timer never fired";
        return object.asked;
    };
    OwnSession<WithAReason> open, ended;
    ended.ends_first = true;
    EXPECT_EQ(run(open), (std::vector<int>{kHandlerError}));
    EXPECT_EQ(run(ended), (std::vector<int>{9})) << "the end the handler made before it threw was overwritten";
    OwnSession<Bare> bare;
    EXPECT_EQ(run(bare), (std::vector<int>{kHandlerError}));
}

TEST_F(HandlerThrows, AnAcceptorWhoseOwnTimerThrowsGoesOnAccepting) {
    TickingAcceptor acceptor;
    ASSERT_EQ(acceptor.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = acceptor.transport().local_endpoint().port();
    acceptor.start();

    ASSERT_TRUE(qb::io::test::pump_until([&] { return acceptor.ticks == 1u; })) << "the acceptor's timer never fired";
    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    EXPECT_TRUE(qb::io::test::pump_until([&] { return acceptor.kept.size() == 1u; })) << "the acceptor whose timer threw stopped accepting";
    EXPECT_TRUE(acceptor.reasons.empty()) << "the acceptor whose timer threw was ended";
    EXPECT_TRUE(acceptor.is_connected());
    // It goes on, and its timer with it: the handler that threw had not armed it again -- a periodic
    // sweep stopped for good after one throw.
    EXPECT_TRUE(qb::io::test::pump_until([&] { return acceptor.ticks >= 2u; })) << "the timer of the acceptor that goes on stopped";
}

TEST_F(HandlerThrows, RegisterSessionEndsTheSessionWhoseHookThrewAndReturnsNull) {
    // registerSession() called directly, as a custom acceptor or an actor that hands sockets over does: the hook's
    // exception is contained there -- rethrown, it reached that actor's handler and qb-core's fail-stop stopped its
    // whole core -- the session it left registered and started is ended, and registration reports no session, as when
    // the cap refuses (Huly QB-1283).
    EchoServer server;
    server.throw_in_hook = true;

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    qb::io::tcp::socket accepted;
    ASSERT_EQ(listener.accept(accepted), qb::io::SocketStatus::Done);

    EchoSession *registered = nullptr;
    EXPECT_NO_THROW(registered = server.registerSession(std::move(accepted))) << "the hook's exception reached the caller";
    EXPECT_EQ(registered, nullptr) << "a session whose hook threw was reported registered";
    EXPECT_EQ(server.hooks, 1u);
    EXPECT_EQ(server.own_disconnects, 0u) << "the session was ended through its own disconnect(), not the io's";
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "the session whose hook threw never ended";
    EXPECT_EQ(server.reasons, (std::vector<int>{kHandlerError}));
    EXPECT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 0u; })) << "the server still holds the session";
    EXPECT_TRUE(peer_reads_its_end(peer));
}

TEST_F(HandlerThrows, AnEndTheHandlerMadeBeforeItThrewKeepsItsReason) {
    // The handler ended its connection with a code of its own, then threw. A datagram object kept that
    // reason; a connection's was overwritten with handler_error -- on(event::disconnected) read -4 for an end the
    // handler had chosen. It stands now, for every object.
    EchoServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const std::uint16_t port = server.transport().local_endpoint().port();
    server.start();

    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 1u; })) << "the session never registered";
    ASSERT_EQ(peer.write("quit\n", 5), 5);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "the session never ended";
    EXPECT_EQ(server.reasons, (std::vector<int>{7})) << "the end the handler made before it threw was overwritten";
}

TEST_F(HandlerThrows, RegisterSessionKeepsTheReasonAHookEndedItsSessionWithBeforeItThrew) {
    // The same in the hook's form: it ended the session with a code of its own, then threw.
    EchoServer server;
    server.throw_in_hook = true;
    server.end_in_hook   = true;

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    qb::io::tcp::socket accepted;
    ASSERT_EQ(listener.accept(accepted), qb::io::SocketStatus::Done);

    EXPECT_EQ(server.registerSession(std::move(accepted)), nullptr) << "a session whose hook threw was reported registered";
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "the session whose hook threw never ended";
    EXPECT_EQ(server.reasons, (std::vector<int>{9})) << "the end the hook made before it threw was overwritten";
}

TEST_F(HandlerThrows, RegisterSessionReadsAndEndsASessionWithItsOwnReasonAccessorThroughItsIoBase) {
    // The hook's containment read the reason on the session -- whose own disconnection_reason() said 42
    // --, took it for an end the hook had made, and left the session registered, started and serving.
    OwnReasonServer server;

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    qb::io::tcp::socket accepted;
    ASSERT_EQ(listener.accept(accepted), qb::io::SocketStatus::Done);

    EXPECT_EQ(server.registerSession(std::move(accepted)), nullptr) << "a session whose hook threw was reported registered";
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server.reasons.empty(); })) << "the session whose hook threw was not ended";
    EXPECT_EQ(server.reasons, (std::vector<int>{kHandlerError}));
    EXPECT_TRUE(qb::io::test::pump_until([&] { return server.session_count() == 0u; })) << "the server still holds the session";
}
