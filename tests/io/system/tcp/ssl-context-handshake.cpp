/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/ssl-context-handshake.cpp
 * @brief End-to-end loopback TLS handshakes driven entirely by the value-semantic `ssl::Context` API.
 *
 * The capstone for the `qb::io::ssl::Context` abstraction: a real OpenSSL handshake where BOTH sides
 * are built from a `Context` — server = `listener{Context::server(cert,key).alpn(...)}`, client =
 * `socket{Context::client()...}`. It proves, at the socket level:
 *   - the Context client path: secure-by-default verification, the per-connection `insecure()` override,
 *     and ALPN offered from the context;
 *   - the Context server path: accept + ALPN selection driven by the context's ex-data wire buffer;
 *   - that a VERIFYING client Context REJECTS the self-signed test server — the context's verify mode is
 *     respected, never force-overridden by the socket.
 *
 * POSIX-only busy-poll harness (WINDOWS_EXCLUDE), mirroring system/tcp/ssl-socket-loopback.cpp: both
 * sides drive a blocking/near-blocking handshake, so on Windows the client can complete + close before
 * the server's poll observes it. The event-loop SSL path is covered on Windows by qbm-http.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Tests
 */

#include <atomic>
#include <chrono>
#include <cerrno>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#if !defined(_WIN32)
#include <poll.h>
#endif

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/ssl_fixtures.h"
#include "../../shared/loopback_fixture.h"
#include "../../shared/tls_pump.h"

using namespace std::chrono_literals;
using qb::io::ssl::Context;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

namespace {

// Drive the server-side TLS handshake to completion (or a bounded failure) under a wall-clock deadline.
void
drive_server_handshake(qb::io::tcp::ssl::socket &socket, std::chrono::milliseconds timeout = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!socket.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
        const int status = socket.handshake_status();
        if (status < 0) {
            socket.disconnect();
            return; // fatal (expected in the reject case) — release the peer
        }
        if (status == 1)
            return;
        std::this_thread::sleep_for(1ms);
    }
    if (!socket.handshake_complete())
        socket.disconnect();
}

} // namespace

// ===========================================================================
// Both sides from a Context: full handshake + ALPN negotiated on both ends.
// ===========================================================================
TEST(SslContextHandshake, ContextClientAndServerNegotiateAlpn) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")).alpn({"h2", "http/1.1"})};
    ASSERT_TRUE(listener.context().ok()) << listener.context().error();
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    std::string                       server_alpn;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        if (!qb::io::test::accept_within(listener, server_socket))
            return;
        drive_server_handshake(server_socket);
        if (server_socket.handshake_complete())
            server_alpn = server_socket.get_alpn_selected_protocol();
    });
    const qb::io::test::thread_joiner server_joiner{server_thread};

    while (!server_ready.load())
        std::this_thread::sleep_for(1ms);

    // Client built from a Context; self-signed test cert -> opt this connection out of verification.
    qb::io::tcp::ssl::socket client{Context::client().alpn({"h2", "http/1.1"})};
    client.insecure().sni("localhost");
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    EXPECT_TRUE(client.handshake_complete());
    EXPECT_EQ(client.get_alpn_selected_protocol(), "h2");
    EXPECT_FALSE(client.get_negotiated_tls_version().empty());
    EXPECT_TRUE(client.context().ok());

    listener.disconnect();
    server_thread.join();
    EXPECT_EQ(server_alpn, "h2") << "server must select h2 via the context's ex-data ALPN callback";
}

// ===========================================================================
// A verifying client Context must REJECT the self-signed server (mode respected).
// ===========================================================================
TEST(SslContextHandshake, VerifyingContextRejectsSelfSignedServer) {
    ASSERT_TRUE(require_ssl_files());

    // Exercise the init(Context) path (what the qbm HTTP servers use), distinct from the ctor above.
    qb::io::tcp::ssl::listener listener;
    listener.init(Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
    ASSERT_TRUE(listener.context().ok()) << listener.context().error();
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        if (!qb::io::test::accept_within(listener, server_socket))
            return;
        drive_server_handshake(server_socket, 3s); // will fault on the client's verify abort — bounded
    });
    const qb::io::test::thread_joiner server_joiner{server_thread};

    while (!server_ready.load())
        std::this_thread::sleep_for(1ms);

    // Secure-by-default Context (verify = peer, system trust store) with NO insecure() override: the
    // self-signed test cert is untrusted, so the handshake must abort.
    qb::io::tcp::ssl::socket client{Context::client()};
    client.sni("localhost");
    const int rc = client.connect_v4("127.0.0.1", port);
    EXPECT_NE(rc, 0) << "a verifying Context must not report a successful connect to a self-signed server";
    EXPECT_FALSE(client.handshake_complete()) << "a verifying Context must reject the self-signed server";
    EXPECT_EQ(qb::io::test::verify_result(client.ssl_handle()), X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT) << "refused for another reason";

    listener.disconnect();
    server_thread.join();
}

// ===========================================================================
// Typed client callbacks (on_keylog + on_verify) fire during the handshake.
// Proves Correction B: the std::functions on the SSL_CTX ex-data are reachable
// from the minted SSL and drive real handshake behavior.
// ===========================================================================
TEST(SslContextHandshake, TypedClientCallbacksFireDuringHandshake) {
    ASSERT_TRUE(require_ssl_files());

    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")).alpn({"h2"})};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        if (!qb::io::test::accept_within(listener, server_socket))
            return;
        drive_server_handshake(server_socket);
    });
    const qb::io::test::thread_joiner server_joiner{server_thread};
    while (!server_ready.load())
        std::this_thread::sleep_for(1ms);

    std::atomic<int> keylog_lines{0};
    std::atomic<int> verify_calls{0};
    // NOT insecure(): the context verifies, so on_verify runs. It accepts everything (returns true), so the
    // self-signed server is accepted THROUGH the callback — proving on_verify both fires and governs.
    auto                     ctx = Context::client()
                                       .alpn({"h2"})
                                       .on_keylog([&](std::string_view line) {
                       if (!line.empty())
                           keylog_lines.fetch_add(1);
                                       })
                                       .on_verify([&](bool /*preverified*/, qb::io::ssl::VerifyContext &vc) {
                       verify_calls.fetch_add(1);
                       (void) vc.depth();
                       (void) vc.error();
                       (void) vc.error_string();
                       (void) vc.current_certificate();
                       return true; // accept despite the self-signed chain
                                       });
    qb::io::tcp::ssl::socket client{std::move(ctx)};
    client.sni("localhost");
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    EXPECT_TRUE(client.handshake_complete()) << "on_verify returning true must let the handshake complete";
    EXPECT_GT(verify_calls.load(), 0) << "on_verify must fire during chain verification";
    EXPECT_GT(keylog_lines.load(), 0) << "on_keylog must fire with TLS key material";

    listener.disconnect();
    server_thread.join();
}

// ===========================================================================
// Server on_sni callback fires with the client's SNI hostname.
// ===========================================================================
TEST(SslContextHandshake, ServerSniCallbackFiresWithClientHostname) {
    ASSERT_TRUE(require_ssl_files());

    std::atomic<int> sni_calls{0};
    std::string      seen_host; // written on the server thread, read after join (happens-before)
    auto server_ctx = Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")).on_sni([&](std::string_view host) {
        sni_calls.fetch_add(1);
        seen_host = std::string(host);
        return Context{}; // empty -> keep the current context
    });
    qb::io::tcp::ssl::listener listener{std::move(server_ctx)};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        if (!qb::io::test::accept_within(listener, server_socket))
            return;
        drive_server_handshake(server_socket);
    });
    const qb::io::test::thread_joiner server_joiner{server_thread};
    while (!server_ready.load())
        std::this_thread::sleep_for(1ms);

    // connect_v4 sends its host argument as the client's SNI (it overrides any earlier sni()), so the
    // server's on_sni must observe exactly that.
    qb::io::tcp::ssl::socket client{Context::client()};
    client.insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    EXPECT_TRUE(client.handshake_complete());

    listener.disconnect();
    server_thread.join();
    EXPECT_GT(sni_calls.load(), 0) << "the server on_sni callback must fire";
    EXPECT_EQ(seen_host, "127.0.0.1") << "on_sni must receive the SNI the client sent (the connect host)";
}

// ===========================================================================
// A per-connection socket.alpn() override wins over the context's ALPN list.
// ===========================================================================
TEST(SslContextHandshake, PerConnectionAlpnOverridesContext) {
    ASSERT_TRUE(require_ssl_files());

    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")).alpn({"h2", "http/1.1"})};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    std::string                       server_alpn;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        if (!qb::io::test::accept_within(listener, server_socket))
            return;
        drive_server_handshake(server_socket);
        if (server_socket.handshake_complete())
            server_alpn = server_socket.get_alpn_selected_protocol();
    });
    const qb::io::test::thread_joiner server_joiner{server_thread};
    while (!server_ready.load())
        std::this_thread::sleep_for(1ms);

    // The context offers only http/1.1; the per-connection override offers h2 -> h2 must be negotiated.
    qb::io::tcp::ssl::socket client{Context::client().alpn({"http/1.1"})};
    client.insecure().alpn({"h2"});
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    EXPECT_TRUE(client.handshake_complete());
    EXPECT_EQ(client.get_alpn_selected_protocol(), "h2") << "the per-connection alpn() override must win over the context's";

    listener.disconnect();
    server_thread.join();
    EXPECT_EQ(server_alpn, "h2");
}

// ===========================================================================
// A2 fix: on a Context socket the SSL is minted lazily at connect, so
// set_session()/resume() BEFORE connect must DEFER the session (accept it) and
// apply it after SSL_new — not silently drop it (pre-A2, set_session returned
// false when _ssl_handle was null, so the saved session vanished and the
// handshake was a full one). Full server-side resumption (SSL_session_reused)
// is not asserted: it is unreliable in a minimal loopback, which is why the
// sibling ssl-socket-loopback resumption test also only checks the session is
// accepted, not reused.
// ===========================================================================
TEST(SslContextHandshake, SessionResumeBeforeConnectIsDeferredNotDropped) {
    ASSERT_TRUE(require_ssl_files());

    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<int> accepted{0};
    // Accept exactly the two connections this test makes, then self-exit. A `while(!stop)` loop
    // would re-enter a BLOCKING accept() after the 2nd connection; on macOS/BSD a cross-thread
    // listener.disconnect()/shutdown() does NOT wake a blocked accept() (ENOTCONN on a listening
    // socket), so join() would hang — a race the fast dev build won and ASan/TSan timing lost.
    // Bounding the loop keeps teardown portable and race-free, mirroring the single-accept
    // sibling tests above (the server thread self-exits; no cross-thread accept cancellation).
    std::thread                       server_thread([&] {
        for (int i = 0; i < 2; ++i) {
            qb::io::tcp::ssl::socket server_socket;
            if (!qb::io::test::accept_within(listener, server_socket))
                return; // real error — stop driving
            accepted.fetch_add(1);
            drive_server_handshake(server_socket);
        }
    });
    const qb::io::test::thread_joiner server_joiner{server_thread};

    // First connection captures a session.
    qb::io::ssl::Session session{};
    {
        qb::io::tcp::ssl::socket c1{Context::client()};
        c1.insecure();
        ASSERT_EQ(c1.connect_v4("127.0.0.1", port), 0);
        ASSERT_TRUE(c1.handshake_complete());
        session = c1.get_session();
    }
    ASSERT_TRUE(session.is_valid()) << "the first handshake must yield a session";

    // Second connection: set_session()/resume() BEFORE connect on a Context socket (SSL not minted yet).
    {
        qb::io::tcp::ssl::socket c2{Context::client()};
        ASSERT_TRUE(c2.set_session(session)) << "set_session/resume before connect must be DEFERRED (true), not dropped (false)";
        auto *expected_session = session._session_handle;
        qb::io::ssl::free_session(session); // only the pending socket reference keeps it alive
        c2.insecure();
        const int result = c2.n_connect(qb::io::endpoint("127.0.0.1", port), "localhost");
        const int error  = qb::io::socket::get_last_errno();
        ASSERT_TRUE(result == 0 || error == EINPROGRESS || qb::io::socket::not_send_error(error));
        ASSERT_NE(c2.ssl_handle(), nullptr);
        EXPECT_EQ(SSL_get_session(c2.ssl_handle()), expected_session) << "the retained session must be installed when SSL is minted";
        drive_server_handshake(c2);
        EXPECT_TRUE(c2.handshake_complete()) << "the deferred session must be applied without breaking the handshake";
    }

    server_thread.join(); // exits after exactly two accepts — no cross-thread accept cancellation
    qb::io::ssl::free_session(session);
    listener.disconnect();
    EXPECT_GE(accepted.load(), 2);
}

// ===========================================================================
// The first step of the handshake of a connection n_connect() opened, made by a read() or a write(): it begins the
// handshake, as handshake_status() does. OpenSSL held no descriptor until handshake_status() or connected() gave it
// one, and a first read() or write() failed for it (3.3.0 too).
// ===========================================================================
namespace ssl_context_handshake_test {

enum class first_call { read, write };

/// The first call made on a socket: what it answers, and the error it leaves.
struct Answer {
    int value;
    int error;
};

Answer
make(first_call call, qb::io::tcp::ssl::socket &socket) {
    char       octet = 'x';
    const auto value = call == first_call::read ? socket.read(&octet, 1) : socket.write(&octet, 1);
    return {value, qb::io::socket::get_last_errno()};
}

/// Whether the call began the handshake, or keeps it to begin later: nothing taken, no failure.
bool
goes_on(const Answer &answer) {
    return answer.value == 0 || (answer.value == -1 && qb::io::socket::not_send_error(answer.error));
}

/// Whether the socket can take a write now: a TCP connect under way is over.
bool
takes_a_write(const qb::io::tcp::ssl::socket &socket) {
#if defined(_WIN32)
    WSAPOLLFD p{};
    p.fd     = socket.native_handle();
    p.events = POLLWRNORM;
    return ::WSAPoll(&p, 1, 0) == 1;
#else
    pollfd p{};
    p.fd     = socket.native_handle();
    p.events = POLLOUT;
    return ::poll(&p, 1, 0) == 1;
#endif
}

} // namespace ssl_context_handshake_test

TEST(SslFirstStep, AFirstReadOrWriteOnAConnectionNConnectOpenedBeginsTheHandshake) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    for (const auto call : {first_call::read, first_call::write}) {
        SCOPED_TRACE(call == first_call::read ? "read()" : "write()");
        qb::io::test::tls_pair pair;
        pair.client.set_insecure();
        ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair)); // accepted: it is up
        ASSERT_EQ(SSL_get_wbio(pair.client.ssl_handle()), nullptr) << "the case proves nothing: OpenSSL has the descriptor";
        ERR_raise(ERR_LIB_USER, 1); // what an earlier call of this thread left in OpenSSL's queue
        const auto answer = make(call, pair.client);
        ASSERT_TRUE(goes_on(answer)) << "the first call failed: " << answer.value << ", error " << answer.error;
        EXPECT_EQ(ERR_peek_error(), 0u);
        // The peer received the ClientHello that call sent: its answer needs no other step of the client's.
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        char       octet    = 0;
        while (::recv(pair.server.native_handle(), &octet, 1, MSG_PEEK) != 1 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        EXPECT_EQ(octet, '\x16') << "no TLS handshake record reached the peer";
        ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
        EXPECT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
        static_cast<void>(pair.client.disconnect());
    }
}

// The same while the TCP connect is still under way: Linux answers the send with a would-block, macOS and Windows with
// ENOTCONN, which OpenSSL takes for a would-block on macOS alone. None is a verdict: the step is made again when the
// socket can take a write, and the connection serves.
TEST(SslFirstStep, AFirstReadOrWriteOnAConnectStillUnderWayIsMadeAgainOnceItIsUp) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    SSL_CTX *const context =
        qb::io::ssl::create_server_context(TLS_server_method(), ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"));
    ASSERT_NE(context, nullptr);
    for (const auto call : {first_call::read, first_call::write}) {
        SCOPED_TRACE(call == first_call::read ? "read()" : "write()");
        qb::io::inet::socket listener;
        ASSERT_TRUE(listener.open());
        ASSERT_EQ(listener.bind("127.0.0.1", 0), 0);
        const qb::io::endpoint endpoint{"127.0.0.1", listener.local_endpoint().port()};
#if defined(__linux__)
        // Linux refuses a port nobody listens on at once, and drops the SYN a full queue has no place for.
        ASSERT_EQ(listener.listen(0), 0);
        qb::io::tcp::socket fill[3];
        for (auto &socket : fill)
            static_cast<void>(socket.n_connect(endpoint));
        std::this_thread::sleep_for(20ms);
        const auto let_in = [&] {
            for (auto &socket : fill)
                socket.close();
        };
#else
        // A port held, nobody listening on it yet: the SYN is sent again for two seconds on Windows, 7.8 on macOS, before
        // the system tells the failure. No queue does it on macOS: listen(0) takes every connect, a full one resets.
        const auto let_in = [&] {
            ASSERT_EQ(listener.listen(4), 0);
        };
#endif
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        static_cast<void>(client.n_connect(endpoint, "localhost"));
        ASSERT_NE(client.ssl_handle(), nullptr);
        const auto answer = make(call, client);
        if (takes_a_write(client))
            GTEST_SKIP() << "no connect stays under way on this system: it was over at the first call";
        std::cout << "[ MEASURED ] a first " << (call == first_call::read ? "read()" : "write()") << " on a connect under way: " << answer.value
                  << ", error " << answer.error << '\n';
        ASSERT_TRUE(goes_on(answer)) << "a connect under way was taken for a verdict: " << answer.value << ", error " << answer.error;
        EXPECT_TRUE(client.handshake_wants_write()) << "the step waits for the socket's writability";
        let_in();

        // The client's steps go on meanwhile, as a loop that watches writability makes them. The server's end is OpenSSL's.
        ASSERT_EQ(listener.set_nonblocking(true), 0);
        std::unique_ptr<SSL, decltype(&SSL_free)> server{nullptr, &SSL_free};
        qb::io::inet::socket                      accepted;
        const auto                                deadline = std::chrono::steady_clock::now() + 10s;
        int                                       ours = 0, theirs = 0;
        while ((ours != 1 || theirs != 1) && std::chrono::steady_clock::now() < deadline) {
            if (ours == 0)
                ours = client.handshake_status();
            ASSERT_GE(ours, 0) << client.get_last_ssl_error_string() << ", error " << qb::io::socket::get_last_errno();
            if (!server) {
                auto taken = listener.accept();
                if (taken.is_open() && taken.peer_endpoint().port() == client.local_endpoint().port()) {
                    accepted = std::move(taken);
                    accepted.set_nonblocking(true);
                    server.reset(SSL_new(context));
                    ASSERT_EQ(SSL_set_fd(server.get(), static_cast<int>(accepted.native_handle())), 1);
                    SSL_set_accept_state(server.get());
                }
            } else if (theirs == 0) {
                ERR_clear_error();
                const int ret = SSL_do_handshake(server.get());
                const int why = SSL_get_error(server.get(), ret);
                theirs        = ret == 1 ? 1 : why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE ? 0 : -1;
                ASSERT_GE(theirs, 0) << "the server's handshake failed";
            }
            std::this_thread::sleep_for(2ms);
        }
        ASSERT_EQ(ours, 1) << "the connect never came up";
        ASSERT_EQ(theirs, 1);
        ASSERT_EQ(client.write("ping", 4), 4);
        char octets[8] = {};
        int  got       = 0;
        while (got != 4 && std::chrono::steady_clock::now() < deadline) {
            const int n = SSL_read(server.get(), octets + got, 4 - got);
            got += n > 0 ? n : 0;
        }
        EXPECT_EQ(std::string(octets, 4), "ping");
        static_cast<void>(client.disconnect());
    }
    SSL_CTX_free(context);
}

// ...and once that connect has failed, the step tells the connect's own error -- the one a socket with no TLS on it reads
// for the same address --: it is not made again for ever, and macOS answers EPIPE to what is sent after it.
TEST(SslFirstStep, AFirstReadOrWriteOnAConnectThatFailedTellsTheConnectsError) {
    using namespace ssl_context_handshake_test;
    for (const auto call : {first_call::read, first_call::write}) {
        SCOPED_TRACE(call == first_call::read ? "read()" : "write()");
        qb::io::inet::socket nobody; // a port nobody listens on
        ASSERT_TRUE(nobody.open());
        ASSERT_EQ(nobody.bind("127.0.0.1", 0), 0);
        const qb::io::endpoint endpoint{"127.0.0.1", nobody.local_endpoint().port()};
#if defined(__APPLE__)
        nobody.close(); // held, macOS drops the SYN and the connect lasts 7.8 s; let go, it is refused at once
#endif
        qb::io::tcp::socket plain;
        static_cast<void>(plain.n_connect(endpoint));
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        static_cast<void>(client.n_connect(endpoint, "localhost"));
        const auto deadline = std::chrono::steady_clock::now() + 10s; // Windows tells the refusal after two seconds
        int        own      = 0;
        while (own == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
            ASSERT_EQ(plain.get_optval(SOL_SOCKET, SO_ERROR, own), 0);
        }
        ASSERT_NE(own, 0) << "the case proves nothing: the connect did not fail";
        auto answer = make(call, client);
        while (goes_on(answer) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
            answer = make(call, client);
        }
        EXPECT_EQ(answer.value, -1);
        EXPECT_EQ(answer.error, own);
        client.close();
    }
}

// ...and the step alone tells it. Reading SO_ERROR empties it, as the step's own send does on Linux (3.3.0's
// handshake_status() too): a program that asks the socket for its error after the refused step reads 0 -- that error on
// Windows, which keeps it. The call made again fails again: a connect that failed is never waited for.
TEST(SslFirstStep, AfterAFirstStepToldTheConnectsErrorTheSocketHoldsItNoMoreAndTheNextStepFailsToo) {
    using namespace ssl_context_handshake_test;
    qb::io::inet::socket nobody; // a port nobody listens on
    ASSERT_TRUE(nobody.open());
    ASSERT_EQ(nobody.bind("127.0.0.1", 0), 0);
    const qb::io::endpoint endpoint{"127.0.0.1", nobody.local_endpoint().port()};
#if defined(__APPLE__)
    nobody.close(); // held, macOS drops the SYN and the connect lasts 7.8 s; let go, it is refused at once
#endif
    qb::io::tcp::ssl::socket clients[2]; // connected together: Windows tells the refusal after two seconds
    for (auto &client : clients) {
        client.set_insecure();
        static_cast<void>(client.n_connect(endpoint, "localhost"));
    }
    const auto deadline = std::chrono::steady_clock::now() + 10s;
    for (const auto call : {first_call::read, first_call::write}) {
        SCOPED_TRACE(call == first_call::read ? "read()" : "write()");
        auto &client = clients[call == first_call::read ? 0 : 1];
        auto  told   = make(call, client);
        while (goes_on(told) && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(10ms);
            told = make(call, client);
        }
        ASSERT_FALSE(goes_on(told)) << "the case proves nothing: the connect did not fail";
        int left = -1;
        ASSERT_EQ(client.get_optval(SOL_SOCKET, SO_ERROR, left), 0);
#if defined(_WIN32)
        EXPECT_EQ(left, told.error);
#else
        EXPECT_EQ(left, 0);
#endif
        const auto again = make(call, client);
        EXPECT_EQ(again.value, -1);
        EXPECT_FALSE(goes_on(again)) << "a connect that failed is waited for, error " << again.error;
        client.close();
    }
}

#if defined(_WIN32)
// A socket nobody connected has no connect to wait for, and a connection that has sent something is past its own: "not
// connected" is the end of both. Elsewhere OpenSSL takes ENOTCONN for a would-block before qb is told of it.
TEST(SslFirstStep, AStepOnASocketThatIsNotConnectingIsTheEnd) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context{SSL_CTX_new(TLS_client_method()), &SSL_CTX_free};
    ASSERT_NE(context, nullptr);
    for (const auto call : {first_call::read, first_call::write}) {
        SCOPED_TRACE(call == first_call::read ? "read()" : "write()");
        qb::io::tcp::socket plain;
        ASSERT_EQ(plain.init(AF_INET), 0);
        ASSERT_EQ(plain.set_nonblocking(true), 0);
        SSL *const ssl = SSL_new(context.get());
        ASSERT_NE(ssl, nullptr);
        SSL_set_connect_state(ssl);
        qb::io::tcp::ssl::socket never{ssl, plain};
        const auto               refused = make(call, never);
        EXPECT_EQ(refused.value, -1);
        EXPECT_FALSE(goes_on(refused)) << "error " << refused.error;
    }

    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    ASSERT_TRUE(goes_on(make(first_call::write, pair.client))); // the ClientHello left
    // The system's answer for a connection it holds no more, from a socket that never had one.
    qb::io::inet::socket gone;
    ASSERT_TRUE(gone.open());
    BIO_set_fd(SSL_get_rbio(pair.client.ssl_handle()), static_cast<int>(gone.native_handle()), BIO_NOCLOSE);
    const auto after = make(first_call::read, pair.client);
    EXPECT_EQ(after.value, -1);
    EXPECT_EQ(after.error, ENOTCONN) << "a connection that is over was taken for one that begins";
    static_cast<void>(pair.client.disconnect());
}
#endif

// A descriptor that cannot be given to OpenSSL -- the socket was closed --: the call says so, each time, the caller's
// OpenSSL queue is as it was, and the socket connects again.
TEST(SslFirstStep, ASocketWithNoDescriptorRefusesItsFirstReadAndWrite) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    for (const auto call : {first_call::read, first_call::write}) {
        SCOPED_TRACE(call == first_call::read ? "read()" : "write()");
        qb::io::test::tls_pair pair;
        pair.client.set_insecure();
        static_cast<void>(pair.client.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost"));
        ASSERT_NE(pair.client.ssl_handle(), nullptr);
        pair.client.close();
        ERR_clear_error();
        ERR_raise(ERR_LIB_USER, 1); // the caller's own
        const auto theirs = ERR_peek_error();
        for (int again = 0; again != 2; ++again) {
            const auto answer = make(call, pair.client);
            EXPECT_EQ(answer.value, -1);
            EXPECT_EQ(answer.error, qb::io::socket_error_not_a_socket);
            if (pair.client.ssl_handle()) {
                EXPECT_EQ(SSL_get_wbio(pair.client.ssl_handle()), nullptr);
            }
        }
        EXPECT_EQ(ERR_get_error(), theirs);
        EXPECT_EQ(ERR_peek_error(), 0u) << "an entry of qb's was left behind the caller's";

        // To another listener: whether the connection the close ended reached the first one's queue is not known.
        qb::io::tcp::ssl::listener next{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
        ASSERT_EQ(next.listen_v4(0, "127.0.0.1"), 0);
        ASSERT_TRUE(qb::io::test::open_tls_connection(next, next.local_endpoint().port(), pair));
        ASSERT_TRUE(goes_on(make(call, pair.client)));
        ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
        static_cast<void>(pair.client.disconnect());
    }
}

// connected() gives OpenSSL the descriptor; no later call gives it again.
TEST(SslFirstStep, ADescriptorConnectedGaveIsGivenOnce) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    ASSERT_EQ(pair.client.connected(), 0);
    BIO *const given = SSL_get_wbio(pair.client.ssl_handle());
    ASSERT_NE(given, nullptr);
    EXPECT_TRUE(goes_on(make(first_call::read, pair.client)));
    EXPECT_EQ(SSL_get_wbio(pair.client.ssl_handle()), given);
    EXPECT_TRUE(goes_on(make(first_call::write, pair.client)));
    EXPECT_EQ(SSL_get_wbio(pair.client.ssl_handle()), given);
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    EXPECT_EQ(SSL_get_wbio(pair.client.ssl_handle()), given);
    static_cast<void>(pair.client.disconnect());
}

// ===========================================================================
// read_wants_write() before the first handshake is over: this side opened the connection and has sent nothing, or the
// socket refused what its last step sends. What an io object asks when it is started.
// ===========================================================================
TEST(SslBeginsHandshake, OnlyAConnectionThisSideOpenedAndHasNotSteppedSaysSo) {
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    EXPECT_FALSE(pair.client.read_wants_write()) << "a socket with no TLS session";
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    EXPECT_TRUE(pair.client.read_wants_write());
    EXPECT_FALSE(pair.server.read_wants_write()) << "an accepted connection: its peer speaks first";
    ASSERT_EQ(pair.client.handshake_status(), 0);
    EXPECT_FALSE(pair.client.read_wants_write()) << "its ClientHello has left";
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    EXPECT_FALSE(pair.client.read_wants_write());
    EXPECT_FALSE(pair.server.read_wants_write());
    static_cast<void>(pair.client.disconnect());
    EXPECT_FALSE(pair.client.read_wants_write()) << "a connection that ended";
}

TEST(SslBeginsHandshake, ASocketAConnectorHandsOverHasNoneToBegin) {
    ASSERT_TRUE(require_ssl_files());
    qb::io::async::init();
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::ssl::socket client, server, connected;
    client.set_insecure();
    int told = 0;
    qb::io::async::tcp::connect(
        std::move(client), std::vector<qb::io::endpoint>{qb::io::endpoint{"127.0.0.1", listener.local_endpoint().port()}}, "localhost",
        [&](qb::io::tcp::ssl::socket &&got, std::error_code const &) {
            ++told;
            connected = std::move(got);
        },
        5s, /*verify_peer*/ false);
    ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle()));
    ASSERT_EQ(listener.accept(server), 0);
    server.set_nonblocking(true);
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (told == 0 && std::chrono::steady_clock::now() < deadline) {
        ASSERT_GE(server.handshake_status(), 0);
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(told, 1);
    ASSERT_TRUE(connected.handshake_complete());
    EXPECT_FALSE(connected.read_wants_write());
    static_cast<void>(connected.disconnect());
    qb::io::async::listener::current.clear();
}

TEST(SslBeginsHandshake, AResumedSessionHasNoneToBeginOnceItsHandshakeIsOver) {
    ASSERT_TRUE(require_ssl_files());
    SSL_CTX *const context =
        qb::io::ssl::create_server_context(TLS_server_method(), ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"));
    ASSERT_NE(context, nullptr);
    ASSERT_EQ(SSL_CTX_set_max_proto_version(context, TLS1_2_VERSION), 1); // its session is the client's as the handshake ends
    qb::io::tcp::ssl::listener listener;
    listener.init(context);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto   port    = listener.local_endpoint().port();
    SSL_SESSION *session = nullptr;
    for (const bool resumed : {false, true}) {
        qb::io::test::tls_pair pair;
        pair.client.set_insecure();
        ASSERT_TRUE(qb::io::test::open_tls_connection(listener, port, pair));
        if (resumed) {
            ASSERT_EQ(SSL_set_session(pair.client.ssl_handle(), session), 1);
        }
        EXPECT_TRUE(pair.client.read_wants_write()) << "a resumption is a handshake this side begins";
        ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
        ASSERT_EQ(SSL_session_reused(pair.client.ssl_handle()), resumed ? 1 : 0) << "the case proves nothing";
        EXPECT_FALSE(pair.client.read_wants_write());
        if (!resumed)
            session = SSL_get1_session(pair.client.ssl_handle());
        ASSERT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
        static_cast<void>(pair.client.disconnect());
    }
    SSL_SESSION_free(session);
}

TEST(SslBeginsHandshake, ARefusedHandshakeLeavesNoneToBeginUntilTheNextConnect) {
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair; // the client verifies: the self-signed certificate is refused
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    ASSERT_TRUE(pair.client.read_wants_write());
    int        ours     = 0;
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (ours == 0 && std::chrono::steady_clock::now() < deadline) {
        ours = pair.client.handshake_status();
        static_cast<void>(pair.server.handshake_status());
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(ours, -1) << "the case proves nothing: the certificate was accepted";
    EXPECT_FALSE(pair.client.read_wants_write());
    pair.client.close();
    EXPECT_FALSE(pair.client.read_wants_write());
    pair.server.close();
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    EXPECT_TRUE(pair.client.read_wants_write()) << "a new connection";
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    static_cast<void>(pair.client.disconnect());
}

TEST(SslBeginsHandshake, AHandshakeTheProgramMakesOnTheSslObjectIsSeen) {
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    SSL *const ssl = pair.client.ssl_handle();
    ASSERT_EQ(SSL_set_fd(ssl, static_cast<int>(pair.client.native_handle())), 1); // the program's own descriptor BIO
    BIO *const given = SSL_get_wbio(ssl);
    EXPECT_TRUE(pair.client.read_wants_write()) << "a descriptor begins nothing";
    ERR_clear_error();
    int ours = SSL_do_handshake(ssl);
    ASSERT_EQ(SSL_get_error(ssl, ours), SSL_ERROR_WANT_READ);
    EXPECT_FALSE(pair.client.read_wants_write()) << "its ClientHello has left";
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (ours != 1 && std::chrono::steady_clock::now() < deadline) {
        ASSERT_GE(pair.server.handshake_status(), 0);
        ERR_clear_error();
        ours = SSL_do_handshake(ssl);
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_EQ(ours, 1);
    EXPECT_FALSE(pair.client.read_wants_write());
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    ASSERT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
    EXPECT_EQ(SSL_get_wbio(ssl), given);
    static_cast<void>(pair.client.disconnect());
}

TEST(SslBeginsHandshake, ASocketMovedBeforeItsFirstStepTakesItWithIt) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    qb::io::tcp::ssl::socket taken{std::move(pair.client)};
    EXPECT_TRUE(taken.read_wants_write());
    EXPECT_FALSE(pair.client.read_wants_write()) << "a socket that gave its session away";
    ASSERT_TRUE(goes_on(make(first_call::read, taken))) << "the descriptor was not given to OpenSSL";
    EXPECT_FALSE(taken.read_wants_write());
    pair.client = std::move(taken);
    EXPECT_FALSE(pair.client.read_wants_write()) << "begun before the move";
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    static_cast<void>(pair.client.disconnect());
}

// An SSL object of the program's own, with no descriptor: given at the construction, or in the place of another.
TEST(SslBeginsHandshake, AnSslObjectGivenToASocketBeginsOnTheClientsSideAlone) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ours{SSL_CTX_new(TLS_client_method()), &SSL_CTX_free};
    const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> theirs{
        qb::io::ssl::create_server_context(TLS_server_method(), ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")), &SSL_CTX_free
    };
    ASSERT_NE(ours, nullptr);
    ASSERT_NE(theirs, nullptr);
    const auto minted = [&](const bool client) {
        SSL *const ssl = SSL_new(client ? ours.get() : theirs.get());
        client ? SSL_set_connect_state(ssl) : SSL_set_accept_state(ssl);
        return ssl;
    };
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    for (const bool replaced : {false, true}) {
        SCOPED_TRACE(replaced ? "init()" : "the constructor");
        qb::io::tcp::socket caller, called;
        ASSERT_EQ(caller.connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
        ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle()));
        ASSERT_EQ(listener.accept(called), 0);
        ASSERT_EQ(caller.set_nonblocking(true), 0);
        ASSERT_EQ(called.set_nonblocking(true), 0);
        qb::io::test::tls_pair pair;
        pair.client = qb::io::tcp::ssl::socket{minted(!replaced), caller};
        pair.server = qb::io::tcp::ssl::socket{minted(replaced), called};
        if (replaced) { // each held the other side's
            EXPECT_FALSE(pair.client.read_wants_write());
            EXPECT_TRUE(pair.server.read_wants_write());
            pair.client.init(minted(true));
            pair.server.init(minted(false));
        }
        EXPECT_TRUE(pair.client.read_wants_write());
        EXPECT_FALSE(pair.server.read_wants_write()) << "its peer speaks first";
        ASSERT_TRUE(goes_on(make(first_call::read, pair.server))) << "the descriptor was not given to OpenSSL";
        ASSERT_TRUE(goes_on(make(first_call::read, pair.client))) << "the descriptor was not given to OpenSSL";
        EXPECT_FALSE(pair.client.read_wants_write());
        ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
        ASSERT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
        pair.client.init(nullptr);
        EXPECT_FALSE(pair.client.read_wants_write()) << "a socket with no TLS session";
    }
}

TEST(SslBeginsHandshake, AConnectionUpgradedToTlsBeginsIt) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    auto &plain = static_cast<qb::io::tcp::socket &>(pair.client);
    ASSERT_EQ(plain.connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle()));
    ASSERT_EQ(listener.accept(pair.server), 0);
    ASSERT_EQ(plain.set_nonblocking(true), 0);
    pair.server.set_nonblocking(true);
    EXPECT_FALSE(pair.client.read_wants_write()) << "a connection in the clear";
    ASSERT_EQ(pair.client.init_client("localhost"), 0);
    EXPECT_TRUE(pair.client.read_wants_write());
    ASSERT_TRUE(goes_on(make(first_call::read, pair.client)));
    EXPECT_FALSE(pair.client.read_wants_write());
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    static_cast<void>(pair.client.disconnect());
}

TEST(SslBeginsHandshake, ASocketWhoseDescriptorWasGivenAwayRefusesItsRead) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::test::tls_pair pair;
    pair.client.set_insecure();
    ASSERT_TRUE(qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair));
    ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
    qb::io::inet::socket holder{pair.client.release_handle()};
    EXPECT_FALSE(pair.client.read_wants_write()) << "its handshake is over";
    for (const auto call : {first_call::read, first_call::write}) {
        const auto answer = make(call, pair.client);
        EXPECT_EQ(answer.value, -1);
        EXPECT_EQ(answer.error, qb::io::socket_error_not_a_socket);
    }
    EXPECT_FALSE(pair.client.handshake_complete());
}

// What an earlier call of the program left in OpenSSL's queue, which every session of the thread shares, is no part of
// what a read or a write answers: SSL_get_error() reads that queue, so each call starts with an empty one. Each case
// makes the same calls with nothing left there, with an entry before each, and with a slot taken and given no code,
// behind which ERR_peek_error() sees nothing: the answers are the same.
namespace ssl_context_handshake_test {
enum class left { nothing, an_entry, a_slot_with_no_code };
constexpr left        kLeft[]     = {left::nothing, left::an_entry, left::a_slot_with_no_code};
constexpr const char *kLeftName[] = {"an empty queue", "an entry", "a slot with no code"};

/// The queue as the program leaves it before a call.
inline void
leave(const left what) {
    ERR_clear_error();
    if (what == left::an_entry)
        ERR_raise(ERR_LIB_USER, 1);
    else if (what == left::a_slot_with_no_code)
        ERR_new();
}

/// Whether OpenSSL's queue is empty: a mark is refused on an empty one alone. Empties it.
inline bool
queue_was_empty() {
    const bool empty = ERR_set_mark() == 0;
    ERR_clear_error();
    return empty;
}

/// Whether the queue holds nothing of the program's: a call that failed leaves OpenSSL's own entries there. Empties it.
inline bool
none_of_the_programs() {
    bool none = true;
    while (const auto entry = ERR_get_error())
        none = none && ERR_GET_LIB(entry) != ERR_LIB_USER;
    return none;
}

/// A connection whose handshake is over, both sides non-blocking.
inline ::testing::AssertionResult
connect_a_pair(qb::io::tcp::ssl::listener &listener, qb::io::test::tls_pair &pair) {
    if (listener.listen_v4(0, "127.0.0.1") != 0)
        return ::testing::AssertionFailure() << "no port to listen on";
    pair.client.set_insecure();
    if (auto opened = qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair); !opened)
        return opened;
    if (auto completed = qb::io::test::complete_tls_handshake(pair); !completed)
        return completed;
    return qb::io::test::tls_round_trip(pair, "ping", "pong");
}
} // namespace ssl_context_handshake_test

TEST(SslErrorQueue, AnEntryLeftBeforeAReadChangesNoneOfItsAnswers) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    std::error_code told[std::size(kLeft)];
    for (const auto what : kLeft) {
        const auto k = static_cast<std::size_t>(what);
        SCOPED_TRACE(kLeftName[k]);
        qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
        qb::io::test::tls_pair     pair;
        ASSERT_TRUE(connect_a_pair(listener, pair));
        char       octets[64];
        const auto arrived = [&] {
            return qb::io::socket::handle_read_ready(pair.client.native_handle(), qb::duration{5s}) > 0;
        };

        leave(what);
        EXPECT_EQ(pair.client.read(octets, sizeof octets), 0) << "nothing to read yet";
        EXPECT_TRUE(queue_was_empty());
        EXPECT_FALSE(pair.client.tls_failure());

        ASSERT_EQ(pair.server.write("data", 4), 4);
        ASSERT_TRUE(arrived());
        leave(what);
        EXPECT_EQ(pair.client.read(octets, sizeof octets), 4);
        EXPECT_TRUE(queue_was_empty());

        const std::string no_record(64, '\x7f'); // no TLS record starts so
        ASSERT_EQ(qb::io::socket::send(pair.server.native_handle(), no_record.data(), static_cast<int>(no_record.size())), 64);
        ASSERT_TRUE(arrived());
        leave(what);
        EXPECT_EQ(pair.client.read(octets, sizeof octets), -1);
        EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::ssl::failure_marker);
        told[k] = pair.client.tls_failure();
        EXPECT_EQ(&told[k].category(), &qb::io::ssl::openssl_category()) << pair.client.tls_failure_message();
        EXPECT_TRUE(none_of_the_programs());
    }
    EXPECT_EQ(told[1], told[0]) << "the record's own error was not the one told";
    EXPECT_EQ(told[2], told[0]) << "the record's own error was not the one told";
}

TEST(SslErrorQueue, AnEntryLeftBeforeAWriteChangesNoneOfItsAnswers) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    std::error_code told[std::size(kLeft)];
    for (const auto what : kLeft) {
        const auto k = static_cast<std::size_t>(what);
        SCOPED_TRACE(kLeftName[k]);
        qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
        qb::io::test::tls_pair     pair;
        ASSERT_TRUE(connect_a_pair(listener, pair));
        const std::string record(16384, 'r');
        std::string       taken(65536, '\0');
        const auto        fill = [&] { // until the socket has no room; its peer reads nothing
            for (int n = 0; n != 16384; ++n) {
                leave(what);
                const int wrote = pair.client.write(record.data(), record.size());
                EXPECT_TRUE(queue_was_empty());
                if (wrote <= 0)
                    return wrote;
            }
            return 1;
        };

        ASSERT_EQ(fill(), 0) << "no room: the write is made again later";
        EXPECT_FALSE(pair.client.write_wants_read());
        EXPECT_FALSE(pair.client.tls_failure());

        const auto deadline = std::chrono::steady_clock::now() + 10s;
        int        wrote    = 0;
        while (wrote == 0 && std::chrono::steady_clock::now() < deadline) {
            static_cast<void>(pair.server.read(taken.data(), taken.size()));
            leave(what);
            wrote = pair.client.write(record.data(), record.size());
            EXPECT_TRUE(queue_was_empty());
        }
        ASSERT_EQ(wrote, 16384);

        ASSERT_EQ(fill(), 0);
        leave(what);
        EXPECT_EQ(pair.client.write(record.data(), 1), -1) << "a record begun is made again whole: OpenSSL refuses another";
        EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::ssl::failure_marker);
        told[k] = pair.client.tls_failure();
        EXPECT_EQ(&told[k].category(), &qb::io::ssl::openssl_category()) << pair.client.tls_failure_message();
        EXPECT_TRUE(none_of_the_programs());
    }
    EXPECT_EQ(told[1], told[0]) << "the write's own error was not the one told";
    EXPECT_EQ(told[2], told[0]) << "the write's own error was not the one told";
}

// Nor does any call of a connection that is served leave one there: the client's connect, either accept(), whose session
// waits for its peer, and the first step of each side, a write() and a read() that begin the handshake and give OpenSSL
// the client's descriptor.
TEST(SslErrorQueue, AServedAcceptAndTheFirstStepOfEachSideLeaveTheQueueEmpty) {
    using namespace ssl_context_handshake_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::tcp::ssl::listener listener{Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"))};
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const qb::io::endpoint endpoint{"127.0.0.1", listener.local_endpoint().port()};
    for (const bool returned : {false, true}) {
        SCOPED_TRACE(returned ? "accept()" : "accept(socket &)");
        qb::io::test::tls_pair pair;
        pair.client.set_insecure();
        ERR_clear_error();
        const int ret = pair.client.n_connect(endpoint, "localhost");
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        EXPECT_TRUE(queue_was_empty()) << "after n_connect()";
        EXPECT_TRUE(pair.client.read_wants_write()) << "the client's side begins";
        EXPECT_TRUE(queue_was_empty()) << "after read_wants_write()";

        ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle()));
        if (returned)
            pair.server = listener.accept();
        else
            ASSERT_EQ(listener.accept(pair.server), 0);
        ASSERT_TRUE(pair.server.is_open());
        EXPECT_TRUE(queue_was_empty()) << "after the accept";
        EXPECT_FALSE(pair.server.read_wants_write()) << "an accepted session waits for its peer";
        ASSERT_EQ(pair.server.set_nonblocking(true), 0);

        const auto wrote = make(first_call::write, pair.client);
        EXPECT_TRUE(goes_on(wrote)) << wrote.value << ", error " << wrote.error;
        EXPECT_TRUE(queue_was_empty()) << "after the client's first write()";
        const auto read = make(first_call::read, pair.server);
        EXPECT_TRUE(goes_on(read)) << read.value << ", error " << read.error;
        EXPECT_TRUE(queue_was_empty()) << "after the server's first read()";

        ASSERT_TRUE(qb::io::test::complete_tls_handshake(pair));
        EXPECT_TRUE(queue_was_empty()) << "after the handshake";
        EXPECT_TRUE(qb::io::test::tls_round_trip(pair, "ping", "pong"));
        EXPECT_TRUE(queue_was_empty()) << "after a message each way";
        static_cast<void>(pair.client.disconnect());
    }
}

// No in-file main(): links the framework's shared gtest-main.
