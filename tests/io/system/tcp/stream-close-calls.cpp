/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/stream-close-calls.cpp
 * @brief What the end of a stream asks of the system, and what it tells its peer (Huly QB-1270, QB-1284). POSIX.
 *
 * A stream disconnects its socket, then closes it. The peer reads this side's end, whatever it did first, and while a
 * duplicate of the descriptor is held elsewhere: macOS refuses a shutdown of both directions once the peer's FIN has
 * arrived, so that qb then shuts the sending side alone. That is one shutdown() on every system and two on macOS after the
 * peer: 3.3.0 made two everywhere. This binary's own shutdown() records them, beside the TLS alert and what a transport of
 * the application's own is asked, in the order they come. Its recv() records what the reads of one descriptor answer: the
 * loop, which closes a connection after its peer, reads it to the peer's end and no further.
 */

#include <cerrno>
#include <chrono>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/tcp.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>
#ifdef QB_HAS_SSL
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/transport/stcp.h>
#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_pump.h"
#endif
#include "../../shared/close_after_peer_support.h"

#include <dlfcn.h>
#include <sys/socket.h>
#include <unistd.h>

using namespace std::chrono_literals;

namespace stream_close_calls_test {

thread_local int         shutdowns = 0;
thread_local std::string asked;          ///< What was asked, in order: "alert ", "shutdown ", "disconnect ", "close ".
thread_local int         read_from = -1; ///< The descriptor whose reads are recorded.
thread_local std::string answered;       ///< What they answered, in order: "octets ", "nothing ", "end ".

} // namespace stream_close_calls_test

extern "C" int
shutdown(int fd, int how)
#ifdef __linux__
    noexcept
#endif
{
    static const auto native = reinterpret_cast<int (*)(int, int)>(::dlsym(RTLD_NEXT, "shutdown"));
    if (native == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    ++stream_close_calls_test::shutdowns;
    stream_close_calls_test::asked += "shutdown ";
    return native(fd, how);
}

extern "C" ssize_t
recv(int fd, void *into, size_t room, int flags) {
    static const auto native = reinterpret_cast<ssize_t (*)(int, void *, size_t, int)>(::dlsym(RTLD_NEXT, "recv"));
    if (native == nullptr) {
        errno = ENOSYS;
        return -1;
    }
    ssize_t const n = native(fd, into, room, flags);
    if (fd == stream_close_calls_test::read_from) {
        int const error = errno;
        stream_close_calls_test::answered += n > 0 ? "octets " : n == 0 ? "end " : "nothing ";
        errno = error;
    }
    return n;
}

namespace stream_close_calls_test {

/// The calls the end of a stream makes: on macOS, once the peer's FIN has arrived, the first is refused.
constexpr int
calls_expected([[maybe_unused]] bool peer_first) {
#if defined(__APPLE__)
    return peer_first ? 2 : 1;
#else
    return 1;
#endif
}

/// A connection over the loopback: `ours`, a stream, and its peer; the peer's FIN there already when `peer_first`.
template <typename Stream>
void
connect(Stream &ours, qb::io::tcp::socket &peer, bool peer_first) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket client;
    ASSERT_EQ(client.connect(listener.local_endpoint(), 5s), 0);
    auto taken = client.release_handle();
    ASSERT_NE(taken, qb::io::invalid_socket);
    static_cast<qb::io::tcp::socket &>(ours.transport()) = qb::io::tcp::socket(qb::io::socket(taken));
    ASSERT_EQ(listener.accept(peer), 0);
    if (peer_first) {
        ASSERT_EQ(::shutdown(peer.native_handle(), SHUT_WR), 0);
        ASSERT_GT(qb::io::socket::handle_read_ready(ours.transport().native_handle(), 5s), 0) << "the peer's FIN never arrived";
    }
}

/// Whether the peer reads this side's end of stream.
[[nodiscard]] bool
reads_the_end(qb::io::tcp::socket const &peer) {
    char octet = 0;
    return qb::io::socket::handle_read_ready(peer.native_handle(), 5s) > 0 && ::recv(peer.native_handle(), &octet, 1, 0) == 0;
}

template <typename Stream>
void
ends_once(char const *what) {
    SCOPED_TRACE(what);
    for (bool const peer_first : {false, true}) {
        SCOPED_TRACE(peer_first ? "the peer ended first" : "the peer still sends");
        Stream              ours;
        qb::io::tcp::socket peer;
        ASSERT_NO_FATAL_FAILURE(connect(ours, peer, peer_first));
        int const held = ::dup(ours.transport().native_handle()); // as a process that inherited it holds it
        ASSERT_GE(held, 0);
        shutdowns = 0;
        ours.close();
        EXPECT_EQ(shutdowns, calls_expected(peer_first));
        EXPECT_FALSE(ours.transport().is_open());
        EXPECT_TRUE(reads_the_end(peer)) << "no FIN while a duplicate of the descriptor is held";
        ::close(held);
    }
}

/// A socket of the application's own, whose disconnect() is not a shutdown.
class Announced : public qb::io::tcp::socket {
public:
    int
    disconnect() noexcept {
        asked += "disconnect ";
        return 0;
    }
};

/// One whose close() is its own.
class Closing : public qb::io::tcp::socket {
public:
    void
    close(int how = QB_SD_BOTH) {
        asked += how == QB_SD_BOTH ? "close " : "close-without-shutdown ";
        qb::io::tcp::socket::close(how);
    }
};

/// One that derives from a socket and replaces nothing.
class Plain : public qb::io::tcp::socket {};

class TcpClient : public qb::io::use<TcpClient>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<TcpClient>;
    int ended      = 0;

    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        ++ended;
    }
};

class TcpServer;
class TcpSession : public qb::io::use<TcpSession>::tcp::client<TcpServer> {
public:
    using Protocol = qb::protocol::text::command<TcpSession>;

    explicit TcpSession(TcpServer &server)
        : client(server) {}
    void
         on(Protocol::message &&) {}
    void on(qb::io::async::event::disconnected &&);
};

class TcpServer : public qb::io::use<TcpServer>::tcp::server<TcpSession> {
public:
    int ended = 0;

    void
    on(TcpSession &) {}
};

void
TcpSession::on(qb::io::async::event::disconnected &&) {
    ++server().ended;
}

#ifdef QB_HAS_SSL
class TlsClient : public qb::io::use<TlsClient>::tcp::ssl::client<> {
public:
    using Protocol = qb::protocol::text::command<TlsClient>;
    int ended      = 0;

    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        ++ended;
    }
};

class TlsServer;
class TlsSession : public qb::io::use<TlsSession>::tcp::ssl::client<TlsServer> {
public:
    using Protocol = qb::protocol::text::command<TlsSession>;

    explicit TlsSession(TlsServer &server)
        : client(server) {}
    void
         on(Protocol::message &&) {}
    void on(qb::io::async::event::disconnected &&);
};

class TlsServer : public qb::io::use<TlsServer>::tcp::ssl::server<TlsSession> {
public:
    int ended = 0;

    void
    on(TlsSession &) {}
};

void
TlsSession::on(qb::io::async::event::disconnected &&) {
    ++server().ended;
}

/// A TLS socket of the application's own, whose disconnect() says more and then does what qb's does.
class AnnouncedTls : public qb::io::tcp::ssl::socket {
public:
    int
    disconnect() noexcept {
        asked += "disconnect ";
        return qb::io::tcp::ssl::socket::disconnect();
    }
};

/// A TLS connection over the loopback, its session established both ways, in `pair`.
void
connect(qb::io::test::tls_pair &pair) {
    ASSERT_TRUE(qb::io::test::require_ssl_files());
    qb::io::tcp::ssl::listener listener;
    listener.init(qb::io::ssl::create_server_context(TLS_server_method(), qb::io::test::ssl_resource_path("cert.pem"),
                                                     qb::io::test::ssl_resource_path("key.pem")));
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    ASSERT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
}

/// Records what the TLS session of `socket` writes on its connection from here on.
void
record_writes(qb::io::tcp::ssl::socket &socket) {
    BIO_set_callback_ex(SSL_get_wbio(socket.ssl_handle()),
                        [](BIO *, int what, char const *, std::size_t, int, long, int ret, std::size_t *) -> long {
                            if (what == BIO_CB_WRITE)
                                asked += "alert ";
                            return ret;
                        });
}

/// The peer ends its side: its alert, then its FIN; or its FIN alone, the stream cut.
void
end(qb::io::tcp::ssl::socket &peer, bool alert) {
    if (alert) {
        ASSERT_TRUE(peer.close_notify());
    }
    ASSERT_EQ(::shutdown(peer.native_handle(), SHUT_WR), 0);
}

/// Whether the peer reads this side's end: its `close_notify` first when `notified`, a fatal alert otherwise, then its FIN.
[[nodiscard]] bool
reads_the_end(qb::io::tcp::ssl::socket &peer, bool notified) {
    char       octet    = 0;
    auto const deadline = std::chrono::steady_clock::now() + 5s;
    int        end      = SSL_ERROR_WANT_READ;
    while (end == SSL_ERROR_WANT_READ && std::chrono::steady_clock::now() < deadline) {
        static_cast<void>(qb::io::socket::handle_read_ready(peer.native_handle(), 1ms));
        ERR_clear_error();
        end = SSL_get_error(peer.ssl_handle(), SSL_read(peer.ssl_handle(), &octet, 1));
    }
    ERR_clear_error();
    return end == (notified ? SSL_ERROR_ZERO_RETURN : SSL_ERROR_SSL) && reads_the_end(static_cast<qb::io::tcp::socket const &>(peer));
}
#endif

/// "shutdown " as many times as a system's calls.
[[nodiscard]] std::string
shutdowns_expected(bool peer_first) {
    std::string out;
    for (int i = calls_expected(peer_first); i > 0; --i)
        out += "shutdown ";
    return out;
}

class StreamCloseCalls : public qb::io::test::close_after_peer::CleanLoop {};

/// Runs the loop until `ended` is one, a duplicate of `handle` held, and tells what was asked meanwhile.
template <typename Ended>
void
run_to_the_end(int handle, Ended const &ended, std::string const &expected) {
    using qb::io::test::close_after_peer::pump_while_not;
    ASSERT_TRUE(pump_while_not([&] { return ended() > 0; }));
    EXPECT_EQ(asked, expected);
    EXPECT_FALSE(qb::io::test::close_after_peer::descriptor_open(handle)) << "the end left the descriptor open";
}

} // namespace stream_close_calls_test

using namespace stream_close_calls_test;

/**
 * @test The end of a stream shuts its socket down once, and its peer reads the end, a duplicate of the descriptor held
 */
TEST_F(StreamCloseCalls, AStreamEndsInOneShutdown) {
    {
        shutdowns = 0;
        qb::io::tcp::socket unopened;
        ASSERT_EQ(unopened.init(), 0);
        static_cast<void>(unopened.disconnect());
        ASSERT_GT(shutdowns, 0) << "qb's shutdown() is not this binary's: nothing below is counted";
    }
    ends_once<qb::io::transport::tcp>("transport::tcp");
    ends_once<qb::io::stream<Plain>>("a socket derived from qb's");
#ifdef QB_HAS_SSL
    ends_once<qb::io::transport::stcp>("transport::stcp, no session");
#endif
    {
        SCOPED_TRACE("ostream");
        qb::io::ostream<qb::io::tcp::socket> ours;
        qb::io::tcp::socket                  peer;
        ASSERT_NO_FATAL_FAILURE(connect(ours, peer, false));
        shutdowns = 0;
        ours.close();
        EXPECT_EQ(shutdowns, 1);
        EXPECT_TRUE(reads_the_end(peer));
    }
    {
        SCOPED_TRACE("transport::udp, connected");
        qb::io::transport::udp ours;
        ASSERT_EQ(ours.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(qb::io::socket::connect(ours.transport().native_handle(), ours.transport().local_endpoint()), 0);
        shutdowns = 0;
        ours.close();
        EXPECT_EQ(shutdowns, 1);
    }
}

/**
 * @test An io object ends a connection its peer ended in as many: a client that no server owns, a server's session
 */
TEST_F(StreamCloseCalls, AConnectionItsPeerEndedEndsInOneShutdown) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    for (bool const session : {false, true}) {
        SCOPED_TRACE(session ? "a server's session" : "a client");
        qb::io::tcp::socket ours, peer;
        ASSERT_EQ(ours.connect(listener.local_endpoint(), 5s), 0);
        ASSERT_EQ(listener.accept(peer), 0);
        int const handle = ours.native_handle();
        int const held   = ::dup(handle);
        ASSERT_GE(held, 0);
        ASSERT_EQ(::shutdown(peer.native_handle(), SHUT_WR), 0);
        TcpClient client;
        TcpServer server;
        if (session) {
            ASSERT_NE(server.registerSession(std::move(ours)), nullptr);
        } else {
            client.transport() = std::move(ours);
            client.start();
        }
        asked.clear();
        run_to_the_end(handle, [&] { return client.ended + server.ended; }, shutdowns_expected(true));
        EXPECT_TRUE(reads_the_end(peer)) << "no FIN while a duplicate of the descriptor is held";
        ::close(held);
    }
}

/**
 * @test A connection this side ends is read by the loop to its peer's end and no further: what the peer still sends is
 *       dropped, its end is read once, and the descriptor is closed then
 */
TEST_F(StreamCloseCalls, AConnectionThisSideEndsIsReadToItsPeersEndAndNoFurther) {
    using namespace qb::io::test::close_after_peer;
    for (int const family : {AF_INET, AF_UNIX}) {
        SCOPED_TRACE(family == AF_INET ? "TCP" : "a Unix socket");
        int ends[2] = {-1, -1};
        if (family == AF_UNIX) {
            ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, ends), 0);
        } else {
            qb::io::tcp::listener listener;
            qb::io::tcp::socket   ours, peer;
            ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
            ASSERT_EQ(ours.connect(listener.local_endpoint(), 5s), 0);
            ASSERT_EQ(listener.accept(peer), 0);
            ends[0] = ours.release_handle();
            ends[1] = peer.release_handle();
        }
        qb::io::tcp::socket peer{qb::io::socket(ends[1])};
        TcpClient           client;
        client.transport() = qb::io::tcp::socket(qb::io::socket(ends[0]));
        client.start();
        answered.clear();
        read_from = ends[0];
        client.disconnect();
        ASSERT_TRUE(pump_while_not([&] { return client.ended == 1; }));
        ASSERT_EQ(closing(), 1u) << "the loop is not closing the connection after its peer";
        EXPECT_EQ(answered, "nothing ");
        ASSERT_EQ(::send(ends[1], "late", 4, MSG_NOSIGNAL), 4);
        ASSERT_TRUE(pump_while_not([&] { return answered.find("octets") != std::string::npos; }));
        EXPECT_EQ(answered, "nothing octets nothing ");
        peer.close();
        ASSERT_TRUE(pump_while_not([&] { return closing() == 0; }));
        read_from = -1;
        EXPECT_EQ(answered, "nothing octets nothing end ") << "the connection was read past its peer's end";
        EXPECT_FALSE(descriptor_open(ends[0]));
    }
}

#ifdef QB_HAS_SSL
/**
 * @test A TLS connection its peer ended answers the peer's alert with its own, then ends in as many shutdowns. One the peer
 *       cut is told OpenSSL's own fatal alert at the read of the FIN, no `close_notify`, then the same. Both sides of the
 *       session, through the io objects and through the stream itself.
 */
TEST_F(StreamCloseCalls, ATlsConnectionItsPeerEndedAnswersThenEndsInOneShutdown) {
    enum class door { client, session, stream };
    for (door const through : {door::client, door::session, door::stream})
        for (bool const alert : {true, false}) {
            SCOPED_TRACE(std::string(through == door::client    ? "a client"
                                     : through == door::session ? "a server's session"
                                                                : "transport::stcp::close()")
                         + (alert ? ", the peer's alert and FIN" : ", the peer's FIN alone"));
            qb::io::test::tls_pair pair;
            ASSERT_NO_FATAL_FAILURE(connect(pair));
            bool const is_server = through == door::session;
            auto      &ours      = is_server ? pair.server : pair.client;
            auto      &peer      = is_server ? pair.client : pair.server;
            record_writes(ours);
            int const handle = ours.native_handle();
            int const held   = ::dup(handle);
            ASSERT_GE(held, 0);
            ASSERT_NO_FATAL_FAILURE(end(peer, alert));
            // The stream that is closed unread has not met the peer's bare FIN: its own stream is whole, and says so.
            bool const        answered = alert || through == door::stream;
            std::string const expected = "alert " + shutdowns_expected(true);
            if (through == door::stream) {
                ASSERT_GT(qb::io::socket::handle_read_ready(handle, 5s), 0);
                qb::io::transport::stcp stream;
                stream.transport() = std::move(ours);
                asked.clear();
                stream.close();
                EXPECT_EQ(asked, expected);
            } else {
                TlsClient client;
                TlsServer server;
                if (is_server) {
                    ASSERT_NE(server.registerSession(std::move(ours)), nullptr);
                } else {
                    client.transport() = std::move(ours);
                    client.start();
                }
                asked.clear();
                run_to_the_end(handle, [&] { return client.ended + server.ended; }, expected);
            }
            EXPECT_TRUE(reads_the_end(peer, answered)) << "the peer did not read this side's end, a duplicate of the descriptor held";
            ::close(held);
        }
}
#endif

/**
 * @test A transport of the application's own that replaces disconnect(), or close(), is asked both, in that order, as before
 */
TEST_F(StreamCloseCalls, ATransportOfTheApplicationsOwnIsAskedAsBefore) {
    for (bool const by_the_stream : {true, false}) {
        SCOPED_TRACE(by_the_stream ? "stream::close()" : "the end of a connection the peer ended");
        auto const finish = [&](auto &stream) {
            asked.clear();
            if (by_the_stream)
                stream.close();
            else
                qb::io::async::detail::end_transport(stream.transport(), true, true, qb::duration::zero());
        };
        {
            SCOPED_TRACE("its own disconnect()");
            qb::io::stream<Announced> ours;
            qb::io::tcp::socket       peer;
            ASSERT_NO_FATAL_FAILURE(connect(ours, peer, false));
            int const held = ::dup(ours.transport().native_handle());
            ASSERT_GE(held, 0);
            finish(ours);
            EXPECT_EQ(asked, "disconnect shutdown ") << "its disconnect() shuts nothing down: its close() does";
            EXPECT_TRUE(reads_the_end(peer)) << "no FIN while a duplicate of the descriptor is held";
            ::close(held);
        }
        {
            SCOPED_TRACE("its own close()");
            qb::io::stream<Closing> ours;
            qb::io::tcp::socket     peer;
            ASSERT_NO_FATAL_FAILURE(connect(ours, peer, false));
            finish(ours);
            EXPECT_EQ(asked, "shutdown close shutdown ");
        }
#ifdef QB_HAS_SSL
        {
            SCOPED_TRACE("its own disconnect(), over qb's TLS socket");
            qb::io::test::tls_pair pair;
            ASSERT_NO_FATAL_FAILURE(connect(pair));
            qb::io::stream<AnnouncedTls> ours;
            static_cast<qb::io::tcp::ssl::socket &>(ours.transport()) = std::move(pair.client);
            record_writes(ours.transport());
            finish(ours);
            EXPECT_EQ(asked, "disconnect alert shutdown shutdown ");
            EXPECT_TRUE(reads_the_end(pair.server, true));
        }
#endif
    }
}
