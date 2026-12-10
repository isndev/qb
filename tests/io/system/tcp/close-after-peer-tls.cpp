/**
 * @file qb/tests/io/system/tcp/close-after-peer-tls.cpp
 * @brief A TLS socket that gives its descriptor away detaches its `SSL` object from it (Huly QB-1270).
 *
 * An io object that ends its own connection gives its descriptor to its thread's loop, which closes it after the
 * peer -- reading the socket raw: nothing decrypts what is dropped. From then on the NUMBER is the loop's, then
 * nobody's, then whatever socket the system hands it to next. The `SSL` object of the ended connection stays in the
 * `ssl::socket` until its next `init()` or its destruction, and it is a healthy object: handshake finished, keys in
 * place. Left bound to the number -- what the inherited `tcp::socket::release_handle()` did -- a `write()` on that
 * transport "completes" the handshake it already had and writes a TLS record of the ended connection into the
 * unrelated connection that now owns the number (measured on Linux and Windows: 27 octets, an application-data
 * record). `ssl::socket::release_handle()` frees the socket BIO first: the `SSL` object names no descriptor, and a
 * `read()` or `write()` after it fails.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <chrono>
#include <cstddef>
#include <future>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <openssl/ssl.h>

#include <qb/io/async.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_pump.h"

using namespace std::chrono_literals;

namespace close_after_peer_tls_test {

using namespace qb::io::test::close_after_peer;

/// A standalone TLS client.
class TlsClient : public qb::io::use<TlsClient>::tcp::ssl::client<> {
public:
    using Protocol = qb::protocol::text::command<TlsClient>;

    std::size_t disconnected_events = 0;

    void
    on(Protocol::message &&) {}

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }

    /// The teardown that completes in the call, as the modules' (close_after_peer_support.h's Client::drop_now()).
    void
    drop_now() {
        this->disconnect_now();
    }
};

/// An unrelated plain TCP connection made to take a descriptor number another connection gave up.
struct Bystander {
    qb::io::tcp::listener            listener;
    qb::io::tcp::socket              connected;
    qb::io::tcp::socket              accepted;
    std::vector<qb::io::tcp::socket> spare;
    bool                             got = false; ///< Whether `connected` has the wanted number.

    /// Before the number is released: the listener must not be the one that takes it.
    void
    listen() {
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    }

    /// Connections until one gets `wanted` (POSIX hands out the lowest free number; Windows reuses a handle often).
    void
    take(::socket_type wanted) {
        const auto port = listener.local_endpoint().port();
        for (int i = 0; i < 64 && !got; ++i) {
            qb::io::tcp::socket s;
            ASSERT_EQ(s.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
            qb::io::tcp::socket a;
            ASSERT_EQ(listener.accept(a), qb::io::SocketStatus::Done);
            if (s.native_handle() == wanted) {
                connected = std::move(s);
                accepted  = std::move(a);
                got       = true;
            } else {
                spare.push_back(std::move(s));
                spare.push_back(std::move(a));
            }
        }
    }

    /// What the bystander's peer received within 200 ms, no loop pass run.
    [[nodiscard]] std::string
    received() {
        return got ? read_all(accepted, 200ms, false).received : std::string{};
    }
};

class CloseAfterPeerTls : public CleanLoop {
protected:
    qb::io::tcp::ssl::listener listener;
    std::uint16_t              port = 0;
    qb::io::test::tls_pair     pair;

    /// A TLS connection over loopback, handshake complete, in `pair`.
    void
    connect_tls() {
        ASSERT_TRUE(qb::io::test::require_ssl_files());
        listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                         qb::io::test::ssl_resource_path("key.pem")));
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        port = listener.local_endpoint().port();
        pair.client.set_insecure();
        ASSERT_TRUE(qb::io::test::open_tls_connection(listener, port, pair));
        ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    }

    void
    TearDown() override {
        // The fixture's own sockets are closed before the census: its members outlive TearDown().
        pair.client.close();
        pair.server.close();
        listener.close();
        CleanLoop::TearDown();
    }
};

} // namespace close_after_peer_tls_test

using namespace close_after_peer_tls_test;

// The mechanism, at the socket: the hand-over sequence of detail::end_transport -- release_handle(), disconnect(),
// close() -- then what the loop does at the end. Once the number names an unrelated socket, one stray write() on the
// TLS socket must reach nothing.
TEST_F(CloseAfterPeerTls, ASocketThatGaveItsDescriptorAwayWritesNothingOnTheNumber) {
    ASSERT_NO_FATAL_FAILURE(connect_tls());
    ASSERT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
    Bystander bystander;
    ASSERT_NO_FATAL_FAILURE(bystander.listen());

    const auto released = pair.client.release_handle();
    ASSERT_NE(released, qb::io::invalid_socket);
    EXPECT_EQ(SSL_get_rfd(pair.client.ssl_handle()), -1) << "the SSL object still reads the descriptor the socket gave away";
    EXPECT_EQ(SSL_get_wfd(pair.client.ssl_handle()), -1) << "the SSL object still writes the descriptor the socket gave away";
    EXPECT_FALSE(pair.client.is_open());
    EXPECT_FALSE(pair.client.handshake_complete()) << "a socket that holds no descriptor still says its handshake is complete";
    static_cast<void>(pair.client.disconnect());
    pair.client.close();
    // ...and the loop's end of it: the half-close, the peer closes, the descriptor is closed.
    static_cast<void>(::shutdown(released, QB_SD_SEND));
    pair.server.close();
    static_cast<void>(::QB_CLOSESOCKET(released));

    ASSERT_NO_FATAL_FAILURE(bystander.take(released));
#if !defined(_WIN32)
    ASSERT_TRUE(bystander.got) << "the system did not hand the released number out again: the case proves nothing";
#endif
    EXPECT_LE(pair.client.write("STRAY", 5), 0) << "a write on a socket that owns no descriptor reached a descriptor";
    EXPECT_EQ(bystander.received().size(), 0u) << "a TLS record of the ended connection was written into an unrelated connection";
    // Freeing the detached SSL object (the next transport's move-assignment, the destructor) closes nothing either.
    pair.client = qb::io::tcp::ssl::socket{};
    EXPECT_TRUE(!bystander.got || descriptor_open(released)) << "SSL_free closed a descriptor it does not own";
}

// The same through the io object: a TLS client ends its own connection, its peer closes, the loop closes the number, an
// unrelated connection takes it, and the application writes once on the transport it still holds.
TEST_F(CloseAfterPeerTls, AWriteOnTheTransportAfterAnOwnEndedDisposeReachesNothing) {
    ASSERT_NO_FATAL_FAILURE(connect_tls());
    Bystander bystander;
    ASSERT_NO_FATAL_FAILURE(bystander.listen());

    TlsClient client;
    client.transport() = std::move(pair.client);
    const auto handle  = client.transport().native_handle();
    client.start();
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_FALSE(client.transport().is_open());
    EXPECT_EQ(closing(), 1u) << "the peer is still open: the loop is closing the descriptor after it";
    pair.server.close();
    ASSERT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the loop must close the number";

    ASSERT_NO_FATAL_FAILURE(bystander.take(handle));
#if !defined(_WIN32)
    ASSERT_TRUE(bystander.got) << "the system did not hand the closed number out again: the case proves nothing";
#endif
    EXPECT_LE(client.transport().write("STRAY", 5), 0);
    EXPECT_EQ(bystander.received().size(), 0u) << "a TLS record of the ended connection was written into an unrelated connection";
}

// The control: the same stray write after a PEER-ended dispose, which closes the transport outright, reached nothing
// before and reaches nothing now.
TEST_F(CloseAfterPeerTls, AWriteOnTheTransportAfterAPeerEndedDisposeReachesNothing) {
    ASSERT_NO_FATAL_FAILURE(connect_tls());
    Bystander bystander;
    ASSERT_NO_FATAL_FAILURE(bystander.listen());

    TlsClient client;
    client.transport() = std::move(pair.client);
    const auto handle  = client.transport().native_handle();
    client.start();
    pair.server.close(); // the peer ends it
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    EXPECT_FALSE(descriptor_open(handle));
    EXPECT_EQ(closing(), 0u);

    ASSERT_NO_FATAL_FAILURE(bystander.take(handle));
    EXPECT_LE(client.transport().write("STRAY", 5), 0);
    EXPECT_EQ(bystander.received().size(), 0u) << "a TLS record of the ended connection was written into an unrelated connection";
}

// A TLS client's own-ended close goes through the loop like a plain one: the peer reads what was sent, the client's
// close_notify (tls/tls-close-notify.cpp), then EOF, and the descriptor closes when the peer closes.
TEST_F(CloseAfterPeerTls, ATlsClientThatEndsItsConnectionIsClosedAfterItsPeer) {
    ASSERT_NO_FATAL_FAILURE(connect_tls());
    TlsClient client;
    client.transport() = std::move(pair.client);
    const auto handle  = client.transport().native_handle();
    client.set_linger(20s);
    client.start();
    client.disconnect();
    ASSERT_TRUE(pump_while_not([&] { return client.disconnected_events == 1u; }));
    ASSERT_EQ(closing(), 1u);
    EXPECT_TRUE(descriptor_open(handle));
    // The peer writes raw octets into the closing connection: the loop drops them undecrypted and resets nothing.
    const std::string noise(4096, 'n');
    EXPECT_EQ(::send(pair.server.native_handle(), noise.data(), static_cast<int>(noise.size()), 0), static_cast<int>(noise.size()));
    pump(100ms);
    EXPECT_TRUE(descriptor_open(handle)) << "what the peer sent ended the close: only its EOF, an error or the bound may";
    pair.server.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
    EXPECT_EQ(closing(), 0u);
}

// The TLS end of a connection its object STARTED: the alert is written on the descriptor the start made non-blocking,
// and neither the alert nor the loop's closer sets the mode again (Huly QB-1284, the pilot's decision 3a, fourteenth
// pass). Counted by the mode itself: the application made the socket blocking again after the start, which the object
// cannot know -- the descriptor the loop holds stays blocking when no call is made. The peer reads the close_notify, and
// a peer that never ends holds no pass of the loop.
TEST_F(CloseAfterPeerTls, AStartedTlsObjectsEndSetsNoModeAgain) {
#if defined(_WIN32)
    GTEST_SKIP() << "Winsock cannot read a descriptor's mode, and its closer sets it: its reads take no MSG_DONTWAIT";
#else
    ASSERT_NO_FATAL_FAILURE(connect_tls());
    TlsClient client;
    client.transport() = std::move(pair.client);
    const auto handle  = client.transport().native_handle();
    client.set_linger(20s);
    client.start();
    ASSERT_EQ(qb::io::socket::test_nonblocking(handle), 1) << "the start made it non-blocking";
    ASSERT_EQ(client.transport().set_nonblocking(false), 0); // the application's, after the start
    // The peer never ends; were the closer's read to block, only this thread's shutdown at 3 s would release it.
    std::promise<void> passed;
    std::thread        watchdog([peer = pair.server.native_handle(), waited = passed.get_future()] {
        if (waited.wait_for(3s) == std::future_status::timeout)
            static_cast<void>(::shutdown(peer, QB_SD_BOTH));
    });
    const auto         start = steady::now();
    client.disconnect();
    const bool ended = pump_while_not([&] { return client.disconnected_events == 1u; }, 2000ms);
    pump(100ms);
    const double held_ms = ms_since(start);
    const int    mode    = qb::io::socket::test_nonblocking(handle);
    passed.set_value();
    watchdog.join();
    EXPECT_TRUE(ended);
    EXPECT_LT(held_ms, 2000.) << "a pass waited for the peer: the closer read a blocking descriptor";
    EXPECT_EQ(closing(), 1u);
    EXPECT_EQ(mode, 0) << "the end set the mode of a descriptor its object made non-blocking at its start";
    char       octet    = 0;
    const auto deadline = steady::now() + 2s;
    while (pair.server.read(&octet, 1) >= 0 && steady::now() < deadline) // 0: nothing yet; -1: the end
        std::this_thread::sleep_for(1ms);
    EXPECT_TRUE(SSL_get_shutdown(pair.server.ssl_handle()) & SSL_RECEIVED_SHUTDOWN) << "the peer did not read the close_notify";
    pair.server.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
#endif
}

// A TLS transport its object never started: the object cannot know its mode, and the alert's write sets it first --
// the call stays where the object cannot know (Huly QB-1284). Its handshake completed outside the object, and the
// application left it blocking; the teardown completes in the call, the alert is read by the peer.
TEST_F(CloseAfterPeerTls, ATlsTransportNeverStartedIsMadeNonBlockingByItsEnd) {
#if defined(_WIN32)
    GTEST_SKIP() << "Winsock cannot read a raw descriptor's mode";
#else
    ASSERT_NO_FATAL_FAILURE(connect_tls());
    TlsClient client;
    client.transport() = std::move(pair.client);
    const auto handle  = client.transport().native_handle();
    client.set_linger(20s);
    ASSERT_EQ(client.transport().set_nonblocking(false), 0); // never started: the application's mode
    client.drop_now();
    const int mode = qb::io::socket::test_nonblocking(handle);
    EXPECT_EQ(closing(), 1u);
    EXPECT_EQ(mode, 1) << "the loop holds a descriptor the object never made non-blocking, and nothing set it";
    char       octet    = 0;
    const auto deadline = steady::now() + 2s;
    while (pair.server.read(&octet, 1) >= 0 && steady::now() < deadline) // 0: nothing yet; -1: the end
        std::this_thread::sleep_for(1ms);
    EXPECT_TRUE(SSL_get_shutdown(pair.server.ssl_handle()) & SSL_RECEIVED_SHUTDOWN) << "the peer did not read the close_notify";
    pair.server.close();
    EXPECT_TRUE(pump_while_not([&] { return !descriptor_open(handle); })) << "the peer closed: the descriptor must close";
#endif
}
