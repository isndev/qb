/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/ssl-socket-loopback.cpp
 * @brief Real loopback TLS handshakes over `qb::io::tcp::ssl::{socket,listener}`.
 *
 * The system-tier half of the former test-ssl-socket.cpp: every case here opens real loopback
 * sockets and performs a genuine OpenSSL handshake (TLS 1.2/1.3) over IPv4 / IPv6 / AF_UNIX. It
 * proves the negotiated state a completed handshake exposes (cipher suite, TLS version, ALPN, the
 * full peer-certificate chain + fields, session resumption), the blocking + timeout connect-variant
 * matrix, the no-context accept failure path, and the non-blocking `n_connect*` family. The pure
 * SSL_CTX / SSL-object configuration logic that needs no socket lives in the sibling unit test
 * unit/ssl/ssl-context-config.cpp.
 *
 * Hardening over the original:
 *   - cert presence is a HARD prerequisite (`ASSERT_TRUE(require_ssl_files())`), not a `GTEST_SKIP`
 *     — the harness ships the cert, so its absence is an environment bug, not a reason to vanish the
 *     positive matrix. The cert locator is the shared `tests/shared/ssl_fixtures.h`.
 *   - `drive_server_handshake` is de-flaked: instead of a fixed 200×1ms busy-loop that silently gives
 *     up, it is a single deadline-bounded poll that fails LOUDLY (`ADD_FAILURE`) on timeout and never
 *     hangs the runner; the bare `sleep_for(50ms)` keep-alive is gone (the server thread is held open
 *     by the join guard until the client is done).
 *   - `DriveNonBlockingConnectToCompletion` drives one non-blocking variant all the way to a
 *     completed handshake (poll `handshake_status()` to 1) — the non-blocking *success* leg is now
 *     positively verified, not just its in-progress leg.
 *   - `SecureByDefaultHandshakeRejectsSelfSignedServer` adds the missing negative path: a client that
 *     leaves `verify_peer()` ON must FAIL the handshake against the self-signed test cert, while a
 *     `set_insecure()` client succeeds — the secure-by-default rejection, proven at the socket level.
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

#include <algorithm>
#include <atomic>
#include <cerrno> // errno — distinguishes a clean close_notify from a real read error
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include <openssl/asn1.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <gtest/gtest.h>

#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>

#include "../../shared/loopback_fixture.h"
#include "../../shared/ssl_fixtures.h"
#include "../../shared/unix_socket_path.h"
#include "../../shared/x509_name_check.h"

using namespace std::chrono_literals;

using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

namespace {

// IPv6-loopback availability: bind `::1` once (the v6 leg skips cleanly on hosts
// without IPv6 loopback rather than failing on listen).
bool
ipv6_loopback_available() {
    qb::io::tcp::ssl::listener probe;
    return probe.listen_v6(0, "::1") == 0;
}

// Drive the server-side TLS handshake to completion under a wall-clock deadline.
// De-flaked: a timeout is a LOUD failure naming the stall, never a silent give-up
// (the original 200×1ms loop simply stopped trying and left the client hanging).
void
drive_server_handshake(qb::io::tcp::ssl::socket &socket, std::chrono::milliseconds timeout = 30s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!socket.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
        const int status = socket.handshake_status();
        if (status < 0) {
            ADD_FAILURE() << "server handshake_status reported a fatal error: " << status;
            return;
        }
        if (status == 1) {
            break;
        }
        std::this_thread::sleep_for(1ms);
    }
    if (!socket.handshake_complete()) {
        ADD_FAILURE() << "server handshake did not complete within the deadline";
        socket.disconnect();
    }
}

// RAII: ensure the server thread is always joined; `before_join` (typically a
// listener.disconnect()) unwedges a server still blocked in accept().
class thread_join_guard {
    std::thread          &_thread;
    std::function<void()> _before_join;

public:
    template <typename Fn>
    thread_join_guard(std::thread &thread, Fn &&before_join)
        : _thread(thread)
        , _before_join(std::forward<Fn>(before_join)) {}

    thread_join_guard(const thread_join_guard &)            = delete;
    thread_join_guard &operator=(const thread_join_guard &) = delete;

    // Join EARLY, on purpose, when a test needs to observe something the thread
    // publishes as its last act. Idempotent -- the destructor below finds the thread
    // already joined and does nothing -- and it keeps the disconnect-then-join order,
    // so calling it can never turn a stuck accept() into a hang.
    void
    join_now() {
        if (_thread.joinable()) {
            if (_before_join) {
                _before_join();
            }
            _thread.join();
        }
    }

    ~thread_join_guard() {
        join_now();
    }
};

// Deadline-bounded exact read/write over a TLS socket. Returns a gtest
// AssertionResult so a stall fails with a precise byte-count message.
//
// The socket is flipped NON-BLOCKING first, and that is what makes `deadline` a
// deadline. Both helpers were written for a non-blocking socket — the `ret == 0`
// arm below is `ssl::socket::read()` mapping SSL_ERROR_WANT_READ/WANT_WRITE to 0
// ("no data ready; not an error", ssl::socket::read), and NonBlockingReadWithNoDataReportsWouldBlock
// pins exactly that return. On a blocking socket that arm is unreachable, so the
// loop parked inside SSL_read and re-checked `deadline` only between reads it
// could never return from: a peer that stopped writing without sending
// close_notify hung the binary, and the 2s was decoration. Four sibling tests
// already called set_nonblocking(true) by hand before reading, which is the
// asymmetry that gives this away as an oversight rather than a design.
::testing::AssertionResult
read_exactly(qb::io::tcp::ssl::socket &socket, void *data, std::size_t size, std::chrono::milliseconds timeout = 30s) {
    socket.set_nonblocking(true);
    auto       *out      = static_cast<char *>(data);
    std::size_t received = 0;
    const auto  deadline = std::chrono::steady_clock::now() + timeout;
    int         last     = 0;

    for (bool late = false; received < size && !late;) {
        late          = std::chrono::steady_clock::now() >= deadline; // read before the try: the last one is made past it
        const int ret = socket.read(out + received, size - received);
        last          = ret;
        if (ret > 0) {
            received += static_cast<std::size_t>(ret);
            continue;
        }
        if (ret < 0) {
            // socket::read() collapses two very different outcomes into -1: a real SSL error, and
            // SSL_ERROR_ZERO_RETURN (the peer sent close_notify — a CLEAN shutdown, which for this
            // helper means the peer went away before writing what we were waiting for). Report the
            // queued OpenSSL error and errno so a CI log can tell them apart: an empty error string
            // with errno 0 is the clean-close case, and points at a lifetime race in the test rather
            // than at the TLS stack.
            const auto ssl_err = socket.get_last_ssl_error_string();
            return ::testing::AssertionFailure() << "SSL read failed after " << received << "/" << size << " bytes"
                                                 << "; openssl=\"" << (ssl_err.empty() ? "<none: clean close_notify or EOF>" : ssl_err) << "\""
                                                 << ", errno=" << errno;
        }
        std::this_thread::sleep_for(1ms);
    }

    if (received == size) {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << "timed out waiting for " << size << " SSL bytes; received " << received
                                         << ", last read result=" << last;
}

// Same contract, same reason for the flip: `ssl::socket::write()` maps WANT_WRITE /
// WANT_READ to 0 (ssl::socket::write), so the `ret == 0` arm below is the
// would-block retry — dead on a blocking socket, which is where this loop's deadline
// went. Read and write agree on the mode, so neither has to restore it.
::testing::AssertionResult
write_exactly(qb::io::tcp::ssl::socket &socket, const void *data, std::size_t size, std::chrono::milliseconds timeout = 30s) {
    socket.set_nonblocking(true);
    const auto *in       = static_cast<const char *>(data);
    std::size_t written  = 0;
    const auto  deadline = std::chrono::steady_clock::now() + timeout;
    int         last     = 0;

    for (bool late = false; written < size && !late;) {
        late          = std::chrono::steady_clock::now() >= deadline; // read before the try: the last one is made past it
        const int ret = socket.write(in + written, size - written);
        last          = ret;
        if (ret > 0) {
            written += static_cast<std::size_t>(ret);
            continue;
        }
        if (ret < 0) {
            return ::testing::AssertionFailure() << "SSL write failed after " << written << "/" << size << " bytes";
        }
        std::this_thread::sleep_for(1ms);
    }

    if (written == size) {
        return ::testing::AssertionSuccess();
    }
    return ::testing::AssertionFailure() << "timed out writing " << size << " SSL bytes; wrote " << written << ", last write result=" << last;
}

bool
record_thread_failure(::testing::AssertionResult result) {
    if (result) {
        return true;
    }
    ADD_FAILURE() << result.message();
    return false;
}

// A configured self-signed server context built from the shipped test cert.
SSL_CTX *
make_server_context() {
    return qb::io::ssl::create_server_context(TLS_server_method(), ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"));
}

// The localhost fixture, resolved from THIS file rather than through `ssl_resource_path()`.
// That helper probes several candidate directories, so which of the two shipped certificates it
// finds depends on the working directory — and they are not interchangeable: this one names
// localhost (its CN, and the subjectAltName OpenSSL 4.1 reads alone), the other (qb/resources/ssl)
// no host at all. Hostname verification can only be exercised against the former, so it is
// addressed directly.
std::filesystem::path
localhost_fixture(const char *name) {
    return std::filesystem::path(__FILE__).parent_path().parent_path() / "resources" / "ssl" / name;
}

} // namespace

// ===========================================================================
// No-context accept fails cleanly after a real TCP accept
// ===========================================================================

TEST(SSLSocketLoopback, AcceptWithoutContextFailsCleanlyAfterTcpAccept) {
    {
        qb::io::tcp::ssl::listener listener;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        const auto port = listener.local_endpoint().port();
        ASSERT_NE(port, 0);

        std::thread client_thread([port] {
            qb::io::tcp::socket client;
            ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
            client.disconnect();
        });

        // Gate on readiness, do NOT flip the listener non-blocking: this case asserts
        // that a real, connected client is still REFUSED (no SSL context), so a listener
        // that could answer "nothing queued" would let it pass without a client at all.
        // Joined on every exit path: the ASSERT below is fatal, and without this a
        // timeout would return from the body leaving the thread joinable — std::terminate,
        // which swallows the message it just printed.
        const qb::io::test::thread_joiner joiner{client_thread};
        ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle())) << "client never connected within the accept budget";
        auto accepted = listener.accept();
        EXPECT_FALSE(accepted.is_open());
        EXPECT_EQ(accepted.ssl_handle(), nullptr);
        client_thread.join();
    }

    {
        qb::io::tcp::ssl::listener listener;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        const auto port = listener.local_endpoint().port();
        ASSERT_NE(port, 0);

        std::thread client_thread([port] {
            qb::io::tcp::socket client;
            ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
            client.disconnect();
        });

        qb::io::tcp::ssl::socket          accepted;
        const qb::io::test::thread_joiner joiner{client_thread};
        ASSERT_TRUE(qb::io::test::wait_acceptable_within(listener.native_handle())) << "client never connected within the accept budget";
        EXPECT_EQ(listener.accept(accepted), -1);
        EXPECT_FALSE(accepted.is_open());
        EXPECT_EQ(accepted.ssl_handle(), nullptr);
        client_thread.join();
    }
}

// ===========================================================================
// Flagship: a completed handshake exposes full negotiated state
// ===========================================================================

TEST(SSLSocketLoopback, LoopbackHandshakeExposesNegotiatedState) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_TRUE(listener.set_supported_alpn_protocols({"h2", "http/1.1"}));
    ASSERT_EQ(listener.listen_v4(0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_ok{false};
    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        EXPECT_FALSE(server_socket.get_negotiated_cipher_suite().empty());
        EXPECT_FALSE(server_socket.get_negotiated_tls_version().empty());
        EXPECT_EQ(server_socket.get_alpn_selected_protocol(), "h2");
        EXPECT_TRUE(server_socket.get_peer_certificate_details().subject.empty());

        char buffer[64] = {};
        if (!record_thread_failure(read_exactly(server_socket, buffer, 4))) {
            return;
        }
        EXPECT_EQ(std::string_view(buffer, 4), "ping");
        if (!record_thread_failure(write_exactly(server_socket, "pong", 4))) {
            return;
        }
        server_ok = true;
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_TRUE(client.set_sni_hostname("localhost"));
    ASSERT_TRUE(client.set_alpn_protocols({"h2", "http/1.1"}));
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());
    EXPECT_FALSE(client.get_negotiated_cipher_suite().empty());
    EXPECT_FALSE(client.get_negotiated_tls_version().empty());
    EXPECT_EQ(client.get_alpn_selected_protocol(), "h2");

    const auto certificate = client.get_peer_certificate_details();
    EXPECT_FALSE(certificate.subject.empty());
    EXPECT_FALSE(certificate.issuer.empty());
    EXPECT_FALSE(certificate.serial_number.empty());
    EXPECT_GT(certificate.not_after, certificate.not_before);
    EXPECT_FALSE(certificate.signature_algorithm.empty());

    const auto chain = client.get_peer_certificate_chain();
    EXPECT_FALSE(chain.empty());

    auto session = client.get_session();
    EXPECT_TRUE(session.is_valid());
    {
        qb::io::tcp::ssl::socket resumption_socket;
        auto                    *ctx = qb::io::ssl::create_client_context(TLS_client_method());
        ASSERT_NE(ctx, nullptr);
        resumption_socket.init(SSL_new(ctx));
        SSL_CTX_free(ctx); // caller owns the SSL_CTX (create_client_context); the socket's SSL keeps its own ref
        EXPECT_TRUE(resumption_socket.set_session(session));
    }
    qb::io::ssl::free_session(session);
    EXPECT_FALSE(session.is_valid());

    ASSERT_TRUE(write_exactly(client, "ping", 4));
    char reply[64] = {};
    ASSERT_TRUE(read_exactly(client, reply, 4));
    EXPECT_EQ(std::string_view(reply, 4), "pong");
    EXPECT_FALSE(client.request_client_post_handshake_auth());

    // JOIN BEFORE READING THE FLAG. `server_ok` is the server thread's LAST statement,
    // after its final write -- so the client having read "pong" proves the write reached
    // the wire, NOT that the thread got as far as the store. Reading it here while the
    // guard still holds the join for end-of-scope is a plain race, and it was losing:
    // `qb-io-test-system-ssl-socket-loopback` failed on ubuntu-clang-cxx23-release in 2
    // of the last 4 cmake runs, always here, always `Actual: false`, always within 5 ms
    // -- the shape of a thread preempted between two adjacent statements on a runner
    // with fewer cores than the test has threads. Nothing about the SSL path is wrong.
    server_join.join_now();
    EXPECT_TRUE(server_ok.load());
}

// ===========================================================================
// Secure-by-default: a verifying client REJECTS the self-signed test cert
// ===========================================================================

TEST(SSLSocketLoopback, SecureByDefaultHandshakeRejectsSelfSignedServer) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    // Accept up to two connections (verifying client, then insecure client) and
    // best-effort drive each handshake; the verifying client's handshake is
    // expected to be torn down by the client's verification failure.
    std::atomic<bool> stop{false};
    std::thread       acceptor([&] {
        for (int i = 0; i < 2 && !stop.load(); ++i) {
            qb::io::tcp::ssl::socket server_socket;
            if (!qb::io::test::accept_within(listener, server_socket)) {
                continue;
            }
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!server_socket.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
                if (server_socket.handshake_status() < 0) {
                    break; // peer aborted (the verifying client rejecting our cert)
                }
                std::this_thread::sleep_for(1ms);
            }
        }
    });
    thread_join_guard acceptor_join(acceptor, [&] {
        stop = true;
        listener.disconnect();
    });

    // 1) A verifying (secure-by-default) client MUST fail against the self-signed cert.
    {
        qb::io::tcp::ssl::socket verifying_client;
        ASSERT_TRUE(verifying_client.verify_peer()) << "client must be verifying by default";
        ASSERT_TRUE(verifying_client.set_sni_hostname("localhost"));
        const int ret = verifying_client.connect_v4("localhost", port);
        EXPECT_NE(ret, 0) << "secure-by-default client accepted a self-signed certificate (MITM hole)";
        EXPECT_FALSE(verifying_client.handshake_complete());
        EXPECT_EQ(qb::io::test::verify_result(verifying_client.ssl_handle()), X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT)
            << "refused for another reason";
    }

    // 2) A set_insecure() client MUST connect to the very same server.
    {
        qb::io::tcp::ssl::socket insecure_client;
        insecure_client.set_insecure();
        const int ret = insecure_client.connect_v4("127.0.0.1", port);
        EXPECT_EQ(ret, 0) << "set_insecure() failed to opt out of verification";
        EXPECT_TRUE(insecure_client.handshake_complete());
        insecure_client.disconnect();
    }
}

// ===========================================================================
// Blocking + timeout connect-variant matrix
// ===========================================================================

TEST(SSLSocketLoopback, BlockingUriAndEndpointTimeoutConnectVariantsReachLoopbackServer) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    constexpr int expected_connections = 3;

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::atomic<int>  server_count{0};
    std::thread       server_thread([&] {
        server_ready = true;
        for (int i = 0; i < expected_connections; ++i) {
            qb::io::tcp::ssl::socket server_socket;
            ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
            drive_server_handshake(server_socket);

            char marker = 0;
            if (!record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)))) {
                return;
            }
            const char reply = static_cast<char>(marker + 1);
            if (!record_thread_failure(write_exactly(server_socket, &reply, sizeof(reply)))) {
                return;
            }
            ++server_count;
        }
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    auto exchange_marker = [](qb::io::tcp::ssl::socket &client, char marker) {
        ASSERT_TRUE(client.handshake_complete());
        ASSERT_TRUE(write_exactly(client, &marker, sizeof(marker)));
        char reply = 0;
        ASSERT_TRUE(read_exactly(client, &reply, sizeof(reply)));
        EXPECT_EQ(reply, static_cast<char>(marker + 1));
        client.disconnect();
    };

    qb::io::tcp::ssl::socket uri_client;
    uri_client.set_insecure();
    ASSERT_EQ(uri_client.connect(qb::io::uri("tcp://127.0.0.1:" + std::to_string(port))), 0);
    exchange_marker(uri_client, 'a');

    qb::io::tcp::ssl::socket timed_uri_client;
    timed_uri_client.set_insecure();
    ASSERT_EQ(timed_uri_client.connect(qb::io::uri("tcp://127.0.0.1:" + std::to_string(port)), 30s), 0);
    exchange_marker(timed_uri_client, 'b');

    qb::io::tcp::ssl::socket endpoint_timeout_client;
    endpoint_timeout_client.set_insecure();
    ASSERT_EQ(endpoint_timeout_client.connect(qb::io::endpoint("127.0.0.1", port), "localhost", 30s), 0);
    exchange_marker(endpoint_timeout_client, 'c');

    // Wait for the count rather than sampling it. `exchange_marker` proves each session handled
    // data, but `server_count` is incremented on the SERVER thread, and nothing orders that
    // increment before this line -- reading it immediately assumes a scheduling outcome. On a
    // loaded runner the last increment had not landed yet (observed on CI: 2 instead of 3). The
    // assertion means "three connections reached the server", not "…before this instruction".
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (server_count.load() < expected_connections && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(server_count.load(), expected_connections);
}

// ===========================================================================
// IPv6 + Unix connect variants complete a handshake
// ===========================================================================

TEST(SSLSocketLoopback, IPv6AndUnixConnectVariantsCompleteHandshake) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    if (ipv6_loopback_available()) {
        qb::io::tcp::ssl::listener listener;
        listener.init(make_server_context());
        ASSERT_NE(listener.ssl_handle(), nullptr);
        ASSERT_EQ(listener.listen_v6(0, "::1"), 0);
        const auto port = listener.local_endpoint().port();
        ASSERT_NE(port, 0);

        std::thread       server_thread([&] {
            qb::io::tcp::ssl::socket server_socket;
            ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
            drive_server_handshake(server_socket);
            char marker = 0;
            if (!record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)))) {
                return;
            }
            EXPECT_EQ(marker, 'v');
            if (!record_thread_failure(write_exactly(server_socket, "6", 1))) {
                return;
            }
        });
        thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        ASSERT_EQ(client.connect_v6("::1", port), 0);
        ASSERT_TRUE(client.handshake_complete());
        ASSERT_TRUE(write_exactly(client, "v", 1));
        char reply = 0;
        ASSERT_TRUE(read_exactly(client, &reply, sizeof(reply)));
        EXPECT_EQ(reply, '6');
        client.disconnect();
    } else {
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    }

    {
        const qb::io::test::unix_socket_path at("ssl-socket-uri");
        const auto                           uri = qb::io::uri(at.uri());

        qb::io::tcp::ssl::listener listener;
        listener.init(make_server_context());
        ASSERT_NE(listener.ssl_handle(), nullptr);
        ASSERT_EQ(listener.listen(uri), 0);

        std::thread       server_thread([&] {
            qb::io::tcp::ssl::socket server_socket;
            ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
            drive_server_handshake(server_socket);
            char marker = 0;
            if (!record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)))) {
                return;
            }
            EXPECT_EQ(marker, 'u');
            if (!record_thread_failure(write_exactly(server_socket, "s", 1))) {
                return;
            }
        });
        thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        ASSERT_EQ(client.connect(uri, 30s), 0);
        ASSERT_TRUE(client.handshake_complete());
        ASSERT_TRUE(write_exactly(client, "u", 1));
        char reply = 0;
        ASSERT_TRUE(read_exactly(client, &reply, sizeof(reply)));
        EXPECT_EQ(reply, 's');
        client.disconnect();
        listener.disconnect();
    }
}

// ===========================================================================
// Non-blocking connect: prepares SSL state, AND completes to a handshake
// ===========================================================================

TEST(SSLSocketLoopback, NonBlockingConnectVariantsPrepareSslState) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    auto expect_progress = [](int ret, int err) {
        EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
            << "unexpected n_connect result=" << ret << " errno=" << err;
    };

    qb::io::tcp::ssl::socket endpoint_client;
    endpoint_client.set_insecure();
    ASSERT_TRUE(endpoint_client.set_sni_hostname("localhost"));
    ASSERT_TRUE(endpoint_client.set_alpn_protocols({"h2"}));
    const int endpoint_ret = endpoint_client.n_connect(qb::io::endpoint("127.0.0.1", port), "localhost");
    expect_progress(endpoint_ret, qb::io::socket::get_last_errno());
    EXPECT_NE(endpoint_client.ssl_handle(), nullptr);
    EXPECT_FALSE(endpoint_client.handshake_complete());
    endpoint_client.close();

    qb::io::tcp::ssl::socket uri_client;
    uri_client.set_insecure();
    const int uri_ret = uri_client.n_connect(qb::io::uri("tcp://127.0.0.1:" + std::to_string(port)));
    expect_progress(uri_ret, qb::io::socket::get_last_errno());
    EXPECT_NE(uri_client.ssl_handle(), nullptr);
    uri_client.close();

    qb::io::tcp::ssl::socket v4_client;
    v4_client.set_insecure();
    const int v4_ret = v4_client.n_connect_v4("127.0.0.1", port);
    expect_progress(v4_ret, qb::io::socket::get_last_errno());
    EXPECT_NE(v4_client.ssl_handle(), nullptr);
    v4_client.close();

    if (ipv6_loopback_available()) {
        qb::io::tcp::listener ipv6_listener;
        ASSERT_EQ(ipv6_listener.listen_v6(0, "::1"), qb::io::SocketStatus::Done);
        const auto ipv6_port = ipv6_listener.local_endpoint().port();
        ASSERT_NE(ipv6_port, 0);

        qb::io::tcp::ssl::socket v6_client;
        v6_client.set_insecure();
        const int v6_ret = v6_client.n_connect_v6("::1", ipv6_port);
        expect_progress(v6_ret, qb::io::socket::get_last_errno());
        EXPECT_NE(v6_client.ssl_handle(), nullptr);
        v6_client.close();
    }

    const qb::io::test::unix_socket_path at("ssl-socket-nconnect");
    const auto                           uri = qb::io::uri(at.uri());

    qb::io::tcp::listener unix_listener;
    ASSERT_EQ(unix_listener.listen_un(at.path), qb::io::SocketStatus::Done);

    qb::io::tcp::ssl::socket unix_uri_client;
    unix_uri_client.set_insecure();
    const int unix_uri_ret = unix_uri_client.n_connect(uri);
    expect_progress(unix_uri_ret, qb::io::socket::get_last_errno());
    EXPECT_NE(unix_uri_client.ssl_handle(), nullptr);
    unix_uri_client.close();

    qb::io::tcp::ssl::socket unix_direct_client;
    unix_direct_client.set_insecure();
    const int unix_direct_ret = unix_direct_client.n_connect_un(at.path);
    expect_progress(unix_direct_ret, qb::io::socket::get_last_errno());
    EXPECT_NE(unix_direct_client.ssl_handle(), nullptr);
    unix_direct_client.close();

    unix_listener.disconnect();
}

// Positively verify the non-blocking SUCCESS leg: drive one n_connect variant all
// the way to a completed handshake against a real TLS server (the matrix above
// only checks the in-progress leg / SSL-state preparation).
TEST(SSLSocketLoopback, DriveNonBlockingConnectToCompletion) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        rv.server_done(); // handshake complete — only now may the client tear down
        // Hold the accepted socket open until the client has closed ITS end: on Windows
        // the client's disconnect() lands as WSAECONNRESET on a server still inside the
        // handshake poll, which the de-flaked drive_server_handshake reports LOUDLY.
        // (void): a client that died on a fatal ASSERT never signals; the join guard
        // releases the rendezvous instead, and this thread must end either way.
        (void) rv.wait_client();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    const int ret = client.n_connect_v4("127.0.0.1", port);
    const int err = qb::io::socket::get_last_errno();
    ASSERT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected n_connect_v4 result=" << ret << " errno=" << err;
    EXPECT_NE(client.ssl_handle(), nullptr);

    // Pump the client-side handshake to completion under a deadline. The first poll attaches the descriptor to the
    // SSL object; every later one finds it attached and leaves the BIO alone -- it used to call SSL_set_fd again,
    // allocating a new socket BIO and freeing the last one, once per poll (Huly QB-1004).
    const auto deadline  = std::chrono::steady_clock::now() + 30s;
    int        status    = client.handshake_status();
    BIO *const first_bio = SSL_get_rbio(client.ssl_handle());
    int        bio_swaps = 0;
    int        polls     = 1;
    ASSERT_NE(first_bio, nullptr) << "the first handshake_status() attaches the descriptor";
    while (status == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        status = client.handshake_status();
        ++polls;
        bio_swaps += SSL_get_rbio(client.ssl_handle()) != first_bio;
    }
    EXPECT_EQ(status, 1) << "non-blocking TLS handshake never completed; last status=" << status;
    EXPECT_TRUE(client.handshake_complete());
    EXPECT_EQ(client.handshake_status(), 1) << "a completed handshake polls as complete";
    bio_swaps += SSL_get_rbio(client.ssl_handle()) != first_bio;
    EXPECT_EQ(bio_swaps, 0) << "handshake_status() replaced the socket BIO on " << bio_swaps << " of " << polls << " later polls";
    EXPECT_EQ(SSL_get_fd(client.ssl_handle()), static_cast<int>(client.native_handle()));
    EXPECT_FALSE(client.get_negotiated_tls_version().empty());
    // TLS 1.3 completes asymmetrically: the client finishes on SENDING Finished, the
    // server only after READING it — so tearing down here can land inside the server's
    // handshake poll as an EOF/reset, which drive_server_handshake reports as fatal.
    EXPECT_TRUE(rv.wait_server()) << "server handshake never completed";
    rv.client_done(); // the server may now let its socket go
    client.disconnect();
}

// A socket BIO belongs to ONE connection: it carries that connection's state -- the end-of-file it read, the kernel TLS
// it was handed. A client reconnecting with the same socket object keeps its SSL object (ensure_client_ssl_ mints one
// only when it has none), and POSIX gives the new connection the lowest free descriptor, often the number just closed:
// handshake_status() attaches a descriptor once (Huly QB-1004), so the client setup lets the last connection's BIO go
// and the first poll of the new one attaches a fresh BIO, whatever number it gets.
TEST(SSLSocketLoopback, AReconnectAttachesAFreshSocketBio) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        {
            // The first connection: shaken hands, then closed by the server at the TCP level alone -- no close_notify
            // (Huly QB-1270), so the client's BIO reads the end of the stream itself.
            qb::io::tcp::ssl::socket first;
            ASSERT_TRUE(qb::io::test::accept_within(listener, first));
            drive_server_handshake(first);
            first.quiet_shutdown();
            first.disconnect();
        }
        qb::io::tcp::ssl::socket second;
        ASSERT_TRUE(qb::io::test::accept_within(listener, second));
        drive_server_handshake(second);
        rv.server_done();
        (void) rv.wait_client();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    const auto drive_client = [](qb::io::tcp::ssl::socket &client) {
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        int        status   = client.handshake_status();
        while (status == 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
            status = client.handshake_status();
        }
        return status;
    };

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    int ret = client.n_connect_v4("127.0.0.1", port);
    ASSERT_TRUE(ret == 0 || qb::io::socket::get_last_errno() == EINPROGRESS
                || qb::io::socket::not_send_error(qb::io::socket::get_last_errno()));
    ASSERT_EQ(drive_client(client), 1) << "the first handshake never completed";

    // Read to the server's close: the first connection's BIO records the end of its stream.
    char       byte     = 0;
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (client.read(&byte, 1) >= 0 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(1ms);
    BIO *const first_bio = SSL_get_rbio(client.ssl_handle());
    ASSERT_NE(first_bio, nullptr);
    ASSERT_NE(BIO_test_flags(first_bio, BIO_FLAGS_IN_EOF), 0) << "the first connection never read the server's close";
    const auto first_fd = client.native_handle();
    client.disconnect(); // the TLS session ends ...
    client.close();      // ... and the descriptor with it: the next connect opens its own

    ret = client.n_connect_v4("127.0.0.1", port);
    ASSERT_TRUE(ret == 0 || qb::io::socket::get_last_errno() == EINPROGRESS
                || qb::io::socket::not_send_error(qb::io::socket::get_last_errno()));
    const bool same_number = client.native_handle() == first_fd; // the case the attach-once could get wrong
    RecordProperty("descriptor_reused", same_number ? "yes" : "no");
    const int  status = client.handshake_status();
    BIO *const bio    = SSL_get_rbio(client.ssl_handle());
    ASSERT_NE(bio, nullptr) << "the first poll of the new connection attaches its descriptor";
    EXPECT_EQ(BIO_test_flags(bio, BIO_FLAGS_IN_EOF), 0)
        << "the new connection reads through the last one's BIO (descriptor " << (same_number ? "reused" : "new") << ")";
    EXPECT_EQ(SSL_get_fd(client.ssl_handle()), static_cast<int>(client.native_handle()));
    EXPECT_EQ(status == 1 ? 1 : drive_client(client), 1) << "the handshake of the reconnect never completed";
    EXPECT_TRUE(rv.wait_server()) << "server handshake never completed";
    rv.client_done();
    client.disconnect();
}

// OpenSSL clears its session object for another connection, all but a renegotiation the last one left unfinished: it
// refuses that object's next handshake then, and each after it. A client that connects again with the same socket is served
// whatever its last connection left: a renegotiation asked for and not begun -- a peer's request read behind a record not yet
// written --, or begun and cut before it completed. The TLS session is resumed, as after any other connection.
TEST(SSLSocketLoopback, AReconnectAfterAnUnfinishedRenegotiationIsServed) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    for (const bool begun : {false, true}) {
        SCOPED_TRACE(begun ? "a renegotiation begun" : "a renegotiation asked for");
        qb::io::tcp::ssl::listener listener;
        listener.init(make_server_context());
        ASSERT_NE(listener.ssl_handle(), nullptr);
        ASSERT_EQ(SSL_CTX_set_max_proto_version(listener.ssl_handle(), TLS1_2_VERSION), 1); // TLS 1.3 has no renegotiation
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        const auto port = listener.local_endpoint().port();
        ASSERT_NE(port, 0);

        // Both ends on this thread, neither blocking.
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        const auto connect = [&](qb::io::tcp::ssl::socket &server) {
            const int ret = client.n_connect_v4("127.0.0.1", port);
            ASSERT_TRUE(ret == 0 || qb::io::socket::get_last_errno() == EINPROGRESS
                        || qb::io::socket::not_send_error(qb::io::socket::get_last_errno()));
            ASSERT_TRUE(qb::io::test::accept_within(listener, server));
            ASSERT_EQ(server.set_nonblocking(true), 0);
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            int        ours = 0, theirs = 0;
            while ((ours != 1 || theirs != 1) && std::chrono::steady_clock::now() < deadline) {
                ours = client.handshake_status();
                ASSERT_GE(ours, 0) << "the client's handshake failed: " << client.get_last_ssl_error_string();
                theirs = server.handshake_status();
                ASSERT_GE(theirs, 0) << "the server's handshake failed: " << server.get_last_ssl_error_string();
                std::this_thread::sleep_for(1ms);
            }
            ASSERT_EQ(ours, 1) << "the client's handshake never completed";
            ASSERT_EQ(theirs, 1) << "the server's handshake never completed";
        };
        {
            qb::io::tcp::ssl::socket server;
            ASSERT_NO_FATAL_FAILURE(connect(server));
            ASSERT_EQ(SSL_version(client.ssl_handle()), TLS1_2_VERSION);
            ASSERT_EQ(SSL_renegotiate(client.ssl_handle()), 1);
            if (begun) {
                EXPECT_LE(SSL_do_handshake(client.ssl_handle()), 0); // its ClientHello leaves, the answer never comes
                ASSERT_EQ(SSL_in_init(client.ssl_handle()), 1);
                ERR_clear_error();
            }
            ASSERT_EQ(SSL_renegotiate_pending(client.ssl_handle()), 1) << "the case proves nothing";
            client.disconnect();
            client.close();
            server.disconnect();
        }
        for (int again = 0; again < 2; ++again) {
            SCOPED_TRACE(again);
            SSL *const last = client.ssl_handle(); // held: another object cannot have its address
            ASSERT_EQ(SSL_up_ref(last), 1);
            const std::unique_ptr<SSL, decltype(&SSL_free)> held(last, &SSL_free);
            qb::io::tcp::ssl::socket                        server;
            ASSERT_NO_FATAL_FAILURE(connect(server));
            EXPECT_EQ(client.ssl_handle() == last, again == 1) << "a copy where one is needed, and only there";
            EXPECT_EQ(SSL_renegotiate_pending(client.ssl_handle()), 0);
            EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1) << "the session was not resumed";
            char byte = 0;
            ASSERT_EQ(client.write("x", 1), 1);
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            int        got      = 0;
            while ((got = server.read(&byte, 1)) == 0 && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(1ms);
            EXPECT_EQ(got, 1);
            EXPECT_EQ(byte, 'x');
            client.disconnect();
            client.close();
            server.disconnect();
        }
    }
}

// The copy such a reconnect takes carries what the program set, by the socket's own calls or on the session itself: one
// row a setting. What OpenSSL cannot read back is told at `ssl_handle()`, a check among it refused rather than dropped.
TEST(SSLSocketLoopback, AReconnectAfterAnUnfinishedRenegotiationCarriesWhatTheProgramSet) {
    const auto                 cert = localhost_fixture("cert.pem").string(), key = localhost_fixture("key.pem").string();
    qb::io::tcp::ssl::listener listener;
    listener.init(qb::io::ssl::create_server_context(TLS_server_method(), cert, key));
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(SSL_CTX_set_max_proto_version(listener.ssl_handle(), TLS1_2_VERSION), 1); // TLS 1.3 has no renegotiation
    ASSERT_TRUE(listener.set_supported_alpn_protocols({"h2", "http/1.1"}));
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const qb::io::endpoint at("127.0.0.1", listener.local_endpoint().port());

    // Both ends on this thread, neither blocking: 1 once both have shaken hands, -1 when the connect is refused.
    const auto connect = [&](qb::io::tcp::ssl::socket &client, qb::io::tcp::ssl::socket &server, std::string const &host) {
        const int ret = client.n_connect(at, host);
        if (ret != 0 && !qb::io::socket_no_error(qb::io::socket::get_last_errno()))
            return -1;
        if (!qb::io::test::accept_within(listener, server) || server.set_nonblocking(true) != 0 || client.set_nonblocking(true) != 0)
            return -2;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        int        ours = 0, theirs = 0;
        while ((ours != 1 || theirs != 1) && std::chrono::steady_clock::now() < deadline) {
            ours   = client.handshake_status();
            theirs = server.handshake_status();
            if (ours < 0 || theirs < 0)
                return -3;
            std::this_thread::sleep_for(1ms);
        }
        return ours == 1 && theirs == 1 ? 1 : -4;
    };
    const auto leave_a_renegotiation_unfinished = [](qb::io::tcp::ssl::socket &client, qb::io::tcp::ssl::socket &server) {
        ASSERT_EQ(SSL_renegotiate(client.ssl_handle()), 1);
        ASSERT_EQ(SSL_renegotiate_pending(client.ssl_handle()), 1) << "the case proves nothing";
        client.disconnect();
        client.close();
        server.disconnect();
    };

    static int the_programs_datum = 0;
    const auto accepts            = [](int, X509_STORE_CTX *) {
        return 1;
    };
    const auto its_name = [](SSL *const session) {
        return std::string_view(SSL_CIPHER_get_name(SSL_get_current_cipher(session)));
    };
    std::string cipher; // the one the first connection settled on
    struct row {
        const char                *name;
        std::function<bool(SSL *)> set;  ///< on the session itself, the connection made; null: by the socket's call, before it
        std::function<bool(SSL *)> kept; ///< the next session carries it
    };
    const row rows[] = {
        {"the name sent", nullptr, [](SSL *s) { return SSL_get_servername(s, TLSEXT_NAMETYPE_host_name) == std::string_view("localhost"); }},
        {"the name expected of the peer", nullptr,
         [](SSL *s) { return X509_VERIFY_PARAM_get0_host(SSL_get0_param(s), 0) == std::string_view("localhost"); }},
        {"the peer is verified, by the program's callback",
         [&](SSL *s) { return SSL_set_verify(s, SSL_VERIFY_PEER | SSL_VERIFY_CLIENT_ONCE, accepts), true; },
         [&](SSL *s) {
             return SSL_get_verify_mode(s) == (SSL_VERIFY_PEER | SSL_VERIFY_CLIENT_ONCE)
                    && SSL_get_verify_callback(s) == static_cast<SSL_verify_cb>(accepts);
         }},
        {"the depth of a chain", [](SSL *s) { return SSL_set_verify_depth(s, 7), true; }, [](SSL *s) { return SSL_get_verify_depth(s) == 7; }},
        {"a check of the chain", [](SSL *s) { return X509_VERIFY_PARAM_set_flags(SSL_get0_param(s), X509_V_FLAG_X509_STRICT) == 1; },
         [](SSL *s) { return (X509_VERIFY_PARAM_get_flags(SSL_get0_param(s)) & X509_V_FLAG_X509_STRICT) != 0; }},
        {"the lowest version", [](SSL *s) { return SSL_set_min_proto_version(s, TLS1_2_VERSION) == 1; },
         [](SSL *s) { return SSL_get_min_proto_version(s) == TLS1_2_VERSION; }},
        {"the highest version", [](SSL *s) { return SSL_set_max_proto_version(s, TLS1_2_VERSION) == 1; },
         [](SSL *s) { return SSL_get_max_proto_version(s) == TLS1_2_VERSION; }},
        {"the ciphers", [&](SSL *s) { return SSL_set_cipher_list(s, cipher.c_str()) == 1; },
         [&](SSL *s) {
             int of_tls_1_2 = 0;
             for (int i = 0; const char *const one = SSL_get_cipher_list(s, i); ++i)
                 of_tls_1_2 += std::string_view(one).starts_with("TLS_") ? 0 : (one == cipher ? 1 : 100);
             return of_tls_1_2 == 1;
         }},
        {"the security level", [](SSL *s) { return SSL_set_security_level(s, 1), true; },
         [](SSL *s) { return SSL_get_security_level(s) == 1; }},
        {"an option", [](SSL *s) { return SSL_set_options(s, SSL_OP_NO_ENCRYPT_THEN_MAC), true; },
         [](SSL *s) { return (SSL_get_options(s) & SSL_OP_NO_ENCRYPT_THEN_MAC) != 0; }},
        {"a mode", [](SSL *s) { return SSL_set_mode(s, SSL_MODE_RELEASE_BUFFERS), true; },
         [](SSL *s) { return (SSL_get_mode(s) & SSL_MODE_RELEASE_BUFFERS) != 0; }},
        {"the client's certificate and its key",
         [&](SSL *s) {
             return SSL_use_certificate_file(s, cert.c_str(), SSL_FILETYPE_PEM) == 1
                    && SSL_use_PrivateKey_file(s, key.c_str(), SSL_FILETYPE_PEM) == 1;
         },
         [](SSL *s) { return SSL_get_certificate(s) != nullptr && SSL_check_private_key(s) == 1; }},
        {"the staple asked for", [](SSL *s) { return SSL_set_tlsext_status_type(s, TLSEXT_STATUSTYPE_ocsp) == 1; },
         [](SSL *s) { return SSL_get_tlsext_status_type(s) == TLSEXT_STATUSTYPE_ocsp; }},
        {"the program's data", [](SSL *s) { return SSL_set_app_data(s, &the_programs_datum) == 1; },
         [](SSL *s) { return SSL_get_app_data(s) == &the_programs_datum; }},
    };
    {
        qb::io::tcp::ssl::socket client(qb::io::ssl::Context::client().trust(cert)), server;
        ASSERT_TRUE(client.set_alpn_protocols({"h2"}));
        ASSERT_EQ(connect(client, server, "localhost"), 1) << client.get_last_ssl_error_string();
        SSL *const last = client.ssl_handle();
        cipher          = its_name(last);
        for (auto const &r : rows)
            ASSERT_TRUE(!r.set || r.set(last)) << r.name;
        for (auto const &r : rows)
            ASSERT_TRUE(r.kept(last)) << r.name << ": the case proves nothing";
        SSL_SESSION *const negotiated = SSL_get1_session(last); // held: the one to resume
        ASSERT_NE(negotiated, nullptr);
        const std::unique_ptr<SSL_SESSION, decltype(&SSL_SESSION_free)> to_resume(negotiated, &SSL_SESSION_free);
        ASSERT_NO_FATAL_FAILURE(leave_a_renegotiation_unfinished(client, server));

        qb::io::tcp::ssl::socket next;
        const int                ret = client.n_connect(at, "localhost"); // the set-up, no step made of the handshake yet
        ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        for (auto const &r : rows)
            EXPECT_TRUE(r.kept(client.ssl_handle())) << r.name << ": lost";
        EXPECT_EQ(SSL_get_session(client.ssl_handle()), negotiated) << "the session to resume: lost";
        ASSERT_TRUE(qb::io::test::accept_within(listener, next)); // before the close: macOS drops a connect closed under way
        client.disconnect();
        client.close();
        next.disconnect();

        ASSERT_EQ(connect(client, server, "localhost"), 1) << client.get_last_ssl_error_string();
        EXPECT_EQ(client.get_alpn_selected_protocol(), "h2") << "the ALPN list: lost";
        EXPECT_EQ(SSL_session_reused(client.ssl_handle()), 1);
        for (auto const &r : rows)
            EXPECT_TRUE(r.kept(client.ssl_handle())) << r.name << ": lost by the connection";
        client.disconnect();
        server.disconnect();
    }
    {
        SCOPED_TRACE("a name the program gave the session itself");
        qb::io::tcp::ssl::socket client, server;
        client.set_insecure();
        ASSERT_EQ(client.init_client(), 0);
        ASSERT_EQ(SSL_set_tlsext_host_name(client.ssl_handle(), "of.the.program"), 1);
        ASSERT_EQ(connect(client, server, ""), 1) << client.get_last_ssl_error_string();
        ASSERT_NO_FATAL_FAILURE(leave_a_renegotiation_unfinished(client, server));
        ASSERT_EQ(connect(client, server, ""), 1) << client.get_last_ssl_error_string();
        EXPECT_STREQ(SSL_get_servername(client.ssl_handle(), TLSEXT_NAMETYPE_host_name), "of.the.program");
        client.disconnect();
        server.disconnect();
    }
#ifndef OPENSSL_NO_CT
    {
        SCOPED_TRACE("Certificate Transparency, whose callback cannot be read");
        qb::io::tcp::ssl::socket client, server;
        client.set_insecure();
        ASSERT_EQ(client.init_client(), 0);
        ASSERT_EQ(SSL_enable_ct(client.ssl_handle(), SSL_CT_VALIDATION_PERMISSIVE), 1);
        // OpenSSL copies the check from 4.1 on: the library that runs says so. Served with it then, refused before.
        const std::unique_ptr<SSL, decltype(&SSL_free)> copy(SSL_dup(client.ssl_handle()), &SSL_free);
        ASSERT_TRUE(copy);
        ASSERT_NE(copy.get(), client.ssl_handle()) << "shared, not copied: it tells nothing";
        const bool copied = SSL_ct_is_enabled(copy.get()) == 1;
        ASSERT_EQ(connect(client, server, ""), 1) << client.get_last_ssl_error_string();
        for (int again = 0; again < 2; ++again) {
            if (again == 0 || copied) {
                ASSERT_NO_FATAL_FAILURE(leave_a_renegotiation_unfinished(client, server));
            }
            EXPECT_EQ(connect(client, server, ""), copied ? 1 : -1) << "served without the check the program asked for, or refused with it";
            EXPECT_EQ(static_cast<bool>(client.tls_failure()), !copied);
            ASSERT_NE(client.ssl_handle(), nullptr);
            EXPECT_EQ(SSL_ct_is_enabled(client.ssl_handle()), 1);
            if (!copied)
                client.close();
        }
        client.disconnect();
        server.disconnect();
    }
#endif
}

// ===========================================================================
// Helpers for the SAN / accessor coverage additions below.
// ===========================================================================

namespace {

// PEM written through a memory BIO then plain CRT fwrite: handing an application
// FILE* to OpenSSL requires applink.c compiled into the EXE on Windows, and without
// it OPENSSL_Uplink KILLS the process — no gtest verdict, just a dead run. No test
// should depend on that link-time artefact, so no FILE* crosses the DLL boundary.
bool
pem_bio_to_file(BIO *bio, const std::string &path) {
    char      *data = nullptr;
    const long n    = BIO_get_mem_data(bio, &data);
    if (n <= 0)
        return false;
    FILE *f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    const bool ok = std::fwrite(data, 1, static_cast<std::size_t>(n), f) == static_cast<std::size_t>(n);
    std::fclose(f);
    return ok;
}

// Generate a self-signed EC certificate carrying DNS + IPv4 + IPv6 Subject
// Alternative Names entirely in memory, write the cert+key to temp PEM files,
// and return a server SSL_CTX built from them. The SANs let the loopback peer
// drive the SAN-extraction loops in get_certificate()/get_peer_certificate_chain().
// Returns nullptr (and clears *out_cert_path/out_key_path) on any OpenSSL failure
// so the caller can ASSERT and skip rather than fake-cover.
SSL_CTX *
make_san_server_context(std::string &out_cert_path, std::string &out_key_path) {
    out_cert_path.clear();
    out_key_path.clear();

    EVP_PKEY *pkey = EVP_EC_gen("P-256");
    if (!pkey)
        return nullptr;

    X509 *x509 = X509_new();
    if (!x509) {
        EVP_PKEY_free(pkey);
        return nullptr;
    }

    bool ok = true;
    // Three serial bytes, 01 ab 09: a leading zero nibble at both ends and a letter between, so the
    // hex rendering of every byte -- two lowercase digits, zero-padded -- is what the test pins.
    ASN1_INTEGER_set(X509_get_serialNumber(x509), 0x01ab09);
    X509_gmtime_adj(X509_getm_notBefore(x509), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x509), 3600);
    ok = ok && X509_set_pubkey(x509, pkey) == 1;

    // A name of our own, set as subject and issuer: X509_get_subject_name() returns const from OpenSSL 4.0.
    X509_NAME *name = X509_NAME_new();
    ok = ok && name
         && X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("qb-san-test"), -1, -1, 0) == 1;
    ok = ok && X509_set_subject_name(x509, name) == 1;
    ok = ok && X509_set_issuer_name(x509, name) == 1;
    X509_NAME_free(name);

    // DNS + IPv4 + IPv6 SANs, each exercising a different branch of the extractor.
    if (ok) {
        GENERAL_NAMES *gens = sk_GENERAL_NAME_new_null();
        if (gens) {
            // The library fills the IA5String from the text: ASN1_STRING_set() is deprecated from OpenSSL 4.1,
            // and the setter that replaces it does not exist before 4.1.
            auto add_dns = [&](const char *dns) {
                if (GENERAL_NAME *gen = a2i_GENERAL_NAME(nullptr, nullptr, nullptr, GEN_DNS, dns, 0))
                    sk_GENERAL_NAME_push(gens, gen);
            };
            auto add_ip = [&](const unsigned char *raw, int len) {
                GENERAL_NAME      *gen = GENERAL_NAME_new();
                ASN1_OCTET_STRING *oct = ASN1_OCTET_STRING_new();
                if (gen && oct && ASN1_OCTET_STRING_set(oct, raw, len) == 1) {
                    GENERAL_NAME_set0_value(gen, GEN_IPADD, oct);
                    sk_GENERAL_NAME_push(gens, gen);
                } else {
                    if (oct)
                        ASN1_OCTET_STRING_free(oct);
                    if (gen)
                        GENERAL_NAME_free(gen);
                }
            };

            add_dns("san.example.test");
            const unsigned char ipv4[4] = {127, 0, 0, 1};
            add_ip(ipv4, 4);
            const unsigned char ipv6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}; // ::1
            add_ip(ipv6, 16);
            const unsigned char odd[5] = {10, 0, 0, 1, 7}; // neither IPv4 nor IPv6: rendered as a bare "IP:"
            add_ip(odd, 5);

            if (X509_add1_ext_i2d(x509, NID_subject_alt_name, gens, 0, 0) != 1)
                ok = false;
            GENERAL_NAMES_free(gens);
        } else {
            ok = false;
        }
    }

    ok = ok && X509_sign(x509, pkey, EVP_sha256()) != 0;

    if (ok) {
        // temp_directory_path(), not a literal /tmp: the MSVC CRT maps "/tmp" onto
        // <current drive>:\tmp, which nothing guarantees exists.
        const std::string base = (std::filesystem::temp_directory_path() / ("qb-ssl-san-" + std::to_string(::getpid()))).string();
        out_cert_path          = base + "-cert.pem";
        out_key_path           = base + "-key.pem";

        BIO *cb = BIO_new(BIO_s_mem());
        BIO *kb = BIO_new(BIO_s_mem());
        ok = cb && kb && PEM_write_bio_X509(cb, x509) == 1 && PEM_write_bio_PrivateKey(kb, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1
             && pem_bio_to_file(cb, out_cert_path) && pem_bio_to_file(kb, out_key_path);
        BIO_free(cb);
        BIO_free(kb);
    }

    SSL_CTX *ctx = nullptr;
    if (ok) {
        ctx = qb::io::ssl::create_server_context(TLS_server_method(), out_cert_path, out_key_path);
    }

    X509_free(x509);
    EVP_PKEY_free(pkey);

    if (!ctx) {
        if (!out_cert_path.empty())
            std::remove(out_cert_path.c_str());
        if (!out_key_path.empty())
            std::remove(out_key_path.c_str());
        out_cert_path.clear();
        out_key_path.clear();
    }
    return ctx;
}

} // namespace

// ===========================================================================
// SAN extraction: a peer cert carrying DNS + IPv4 + IPv6 SANs drives the
// subject-alternative-name loops in get_certificate()/get_peer_certificate_chain().
// ===========================================================================

TEST(SSLSocketLoopback, PeerCertificateSubjectAlternativeNamesAreExtracted) {
    std::string cert_path;
    std::string key_path;
    SSL_CTX    *san_ctx = make_san_server_context(cert_path, key_path);
    ASSERT_NE(san_ctx, nullptr) << "failed to synthesize a SAN-bearing self-signed certificate";

    struct PemCleanup {
        std::string c, k;
        ~PemCleanup() {
            if (!c.empty())
                std::remove(c.c_str());
            if (!k.empty())
                std::remove(k.c_str());
        }
    } pem_cleanup{cert_path, key_path};

    qb::io::tcp::ssl::listener listener;
    listener.init(san_ctx);
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        // Keep the connection alive until the client has inspected the cert.
        char marker = 0;
        record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)));
        rv.server_done(); // see PostHandshakeAccessors: ordered teardown, Windows-safe
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());

    const auto details = client.get_peer_certificate_details();
    ASSERT_FALSE(details.subject_alternative_names.empty()) << "SAN extraction produced no entries from a SAN-bearing certificate";

    // The exact strings, in the certificate's order, and the exact serial: the rendering is the contract. Both
    // extractors read the certificate's ASN1 strings through OpenSSL's accessors (the struct is opaque from
    // OpenSSL 4.0), and what they print must not depend on how the bytes are reached.
    const std::vector<std::string> expected_sans{"DNS:san.example.test", "IP:127.0.0.1", "IP:0000:0000:0000:0000:0000:0000:0000:0001", "IP:"};
    EXPECT_EQ(details.subject_alternative_names, expected_sans);
    EXPECT_EQ(details.serial_number, "01ab09");

    // The leaf cert also appears (with its SANs) in the verified chain accessor, rendered the same way.
    const auto chain = client.get_peer_certificate_chain();
    ASSERT_FALSE(chain.empty());
    const auto leaf = std::find_if(chain.begin(), chain.end(), [](const auto &c) { return !c.subject_alternative_names.empty(); });
    ASSERT_NE(leaf, chain.end()) << "chain accessor did not extract SANs";
    EXPECT_EQ(leaf->subject_alternative_names, expected_sans);
    EXPECT_EQ(leaf->serial_number, "01ab09");

    // Unblock the server's read so the thread exits cleanly.
    EXPECT_TRUE(write_exactly(client, "x", 1));
    ASSERT_TRUE(rv.wait_server()) << "server never finished with the shared connection";
    client.disconnect();
}

// ===========================================================================
// Post-handshake accessors over a live connection: channel binding, error
// string, OCSP request flag, session-resumption disable, verify depth/callback.
// ===========================================================================

TEST(SSLSocketLoopback, PostHandshakeAccessorsAndChannelBinding) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        char marker = 0;
        record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)));
        // Signal BEFORE this socket destructs: a Windows RST from a server that closes
        // first would discard bytes the client has not drained; here it also tells the
        // client its unblocking "x" really landed, so its disconnect() cannot arrive
        // while this thread still sits in read_exactly reporting the reset LOUDLY.
        rv.server_done();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    // Bring our own client SSL so a handle exists BEFORE the handshake: that lets
    // request_ocsp_stapling(true) actually set the status-request extension
    // (SSL_set_tlsext_status_type), which requires a live SSL object.
    qb::io::tcp::ssl::socket client;
    auto                    *client_ctx = qb::io::ssl::create_client_context(TLS_client_method());
    ASSERT_NE(client_ctx, nullptr);
    client.init(SSL_new(client_ctx)); // socket owns the SSL; the caller owns the SSL_CTX
    SSL_CTX_free(client_ctx);         // drop the creator ref — the SSL keeps its own (create_client_context contract)
    ASSERT_NE(client.ssl_handle(), nullptr);
    client.set_insecure();
    ASSERT_TRUE(client.request_ocsp_stapling(true));
    // Before the handshake, where SSL_set_session(ssl, nullptr) is the documented usage and the
    // live-handle branch is still the one taken (init() already minted the SSL).
    EXPECT_TRUE(client.disable_session_resumption());
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());

    // RFC 5929 tls-server-end-point: a non-empty digest of the peer (server) cert.
    const auto binding = client.tls_server_end_point();
    EXPECT_FALSE(binding.empty()) << "tls-server-end-point channel binding is empty";
    // The shipped self-signed cert is SHA-256-signed, so the binding hash is 32 bytes.
    EXPECT_EQ(binding.size(), 32u);

    // No ALPN was offered, so a CONNECTED socket reports an empty selected
    // protocol (the data==nullptr / len==0 branch, distinct from the no-handle guard).
    EXPECT_TRUE(client.get_alpn_selected_protocol().empty());

    // get_last_ssl_error_string: with a live handle and (typically) an empty error
    // queue, returns the no-error sentinel rather than the no-handle one.
    const auto err_str = client.get_last_ssl_error_string();
    EXPECT_NE(err_str, "No SSL handle");
    EXPECT_FALSE(err_str.empty());

    // NOTE: `disable_session_resumption()` is NOT exercised here. It calls
    // `SSL_set_session(ssl, nullptr)`, which is a *configure-before-handshake* operation: on an
    // ESTABLISHED TLS 1.3 link the current session carries the key-schedule context, so dropping it
    // mid-connection desynchronises the peers and the next SSL_write produces records the server
    // cannot authenticate -- it fails with "decryption failed or bad record mac". Whether it breaks
    // depends on whether a NewSessionTicket has already been processed and installed as the current
    // session, which is pure timing: green on a quiet machine, red on a loaded CI runner. It is
    // covered before connect instead, where it is the documented usage.

    // verify depth / callback setters operate on the live SSL object.
    EXPECT_TRUE(client.set_verify_depth(4));
    // SSL_VERIFY_NONE, deliberately: this asserts that the SETTER works, not that verification
    // does. Arming SSL_VERIFY_PEER here would re-arm verification on a LIVE connection that
    // set_insecure() opened against the self-signed fixture, and TLS 1.3 processes pending
    // post-handshake messages (NewSessionTicket) on the next SSL_write — so the re-verification
    // fires there, fails on the self-signed chain and tears the connection down under the peer.
    // Whether a ticket is already pending is pure timing, which is why that shape passed locally
    // and failed on a loaded CI runner with the server's read returning a bare -1.
    EXPECT_TRUE(client.set_verify_callback([](int ok, X509_STORE_CTX *) -> int { return ok; }, SSL_VERIFY_NONE));

    // request_ocsp_stapling(false) on a live handle withdraws this connection's request and reports success
    // (the whole contract, the context's request kept included, is SSLSocketConfig's in ssl-context-config.cpp).
    EXPECT_TRUE(client.request_ocsp_stapling(false));

    EXPECT_TRUE(write_exactly(client, "x", 1));
    ASSERT_TRUE(rv.wait_server()) << "server never finished with the shared connection";
    client.disconnect();
}

// ===========================================================================
// tls-server-end-point (RFC 5929 section 4.1): the certificate hashed with the digest of ITS signature (Huly QB-1283)
// ===========================================================================

namespace {

// How the certificate of an end-point hash case is signed -- or, for the `names_` forms, what its signature algorithm
// is rewritten to name.
enum class signed_with { rsa_sha256, rsa_pss_sha384, ecdsa_sha384, ed25519, names_md5, names_sha1, names_md2, names_none };

// A self-signed certificate made in memory, and the server context that presents it. The `names_` forms are the RSA /
// SHA-256 certificate with its two signatureAlgorithm OIDs -- the certificate's and its TBS's, sha256WithRSAEncryption
// (1.2.840.113549.1.1.11) -- rewritten in the DER to md5, sha1 or md2 WithRSAEncryption (...1.1.4, ...1.1.5, ...1.1.2),
// or to an arc that names no algorithm (...1.1.127).
// Such a certificate still parses and its signature no longer verifies, which a client that does not verify never asks:
// its signature algorithm NAMES that digest, what the end-point hash reads. No MD5 or SHA-1 signature has to be made
// for it, which a host's crypto policy may refuse.
class end_point_identity {
    EVP_PKEY                  *_key{nullptr};
    X509                      *_certificate{nullptr};
    std::vector<unsigned char> _der; // the octets the server presents
    // names_none alone: the server context that presents it is at security level 0 (see server_context()).
    bool _level_0{false};

    [[nodiscard]] static EVP_PKEY *
    make_key(signed_with how) {
        switch (how) {
            case signed_with::ecdsa_sha384:
                return EVP_EC_gen("P-384");
            case signed_with::ed25519:
                return EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
            default:
                return EVP_RSA_gen(2048);
        }
    }

    [[nodiscard]] bool
    sign(signed_with how) {
        if (how == signed_with::ecdsa_sha384)
            return X509_sign(_certificate, _key, EVP_sha384()) > 0;
        if (how == signed_with::ed25519)
            return X509_sign(_certificate, _key, nullptr) > 0; // the signature has no digest
        if (how != signed_with::rsa_pss_sha384)
            return X509_sign(_certificate, _key, EVP_sha256()) > 0;
        EVP_MD_CTX   *md   = EVP_MD_CTX_new();
        EVP_PKEY_CTX *pkey = nullptr;
        const bool    ok   = md && EVP_DigestSignInit(md, &pkey, EVP_sha384(), nullptr, _key) == 1
                             && EVP_PKEY_CTX_set_rsa_padding(pkey, RSA_PKCS1_PSS_PADDING) == 1
                             && EVP_PKEY_CTX_set_rsa_pss_saltlen(pkey, RSA_PSS_SALTLEN_DIGEST) == 1 && X509_sign_ctx(_certificate, md) > 0;
        EVP_MD_CTX_free(md);
        return ok;
    }

    // The last arc of the PKCS #1 signature OID the `names_` forms are rewritten to; 0: not rewritten.
    [[nodiscard]] static unsigned char
    renamed_to(signed_with how) {
        switch (how) {
            case signed_with::names_md2:
                return 0x02;
            case signed_with::names_md5:
                return 0x04;
            case signed_with::names_sha1:
                return 0x05;
            case signed_with::names_none:
                return 0x7f;
            default:
                return 0;
        }
    }

public:
    explicit end_point_identity(signed_with how) {
        _level_0        = how == signed_with::names_none;
        _key            = make_key(how);
        _certificate    = X509_new();
        X509_NAME *name = X509_NAME_new();
        bool ok = _key && _certificate && name && ASN1_INTEGER_set(X509_get_serialNumber(_certificate), 1) == 1
                  && X509_gmtime_adj(X509_getm_notBefore(_certificate), -3600) != nullptr
                  && X509_gmtime_adj(X509_getm_notAfter(_certificate), 3600) != nullptr && X509_set_pubkey(_certificate, _key) == 1
                  && X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char *>("localhost"), -1, -1, 0) == 1
                  && X509_set_subject_name(_certificate, name) == 1 && X509_set_issuer_name(_certificate, name) == 1 && sign(how);
        X509_NAME_free(name);
        unsigned char *der  = nullptr;
        const int      size = ok ? i2d_X509(_certificate, &der) : 0;
        if (size > 0)
            _der.assign(der, der + size);
        OPENSSL_free(der);
        if (const unsigned char arc = renamed_to(how); arc != 0 && !_der.empty()) {
            static const unsigned char sha256_with_rsa[] = {0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x0b};
            int                        rewritten         = 0;
            for (std::size_t i = 0; i + sizeof sha256_with_rsa <= _der.size(); ++i) {
                if (std::memcmp(_der.data() + i, sha256_with_rsa, sizeof sha256_with_rsa) == 0) {
                    _der[i + sizeof sha256_with_rsa - 1] = arc;
                    ++rewritten;
                }
            }
            X509_free(_certificate);
            const unsigned char *from = _der.data();
            _certificate              = rewritten == 2 ? d2i_X509(nullptr, &from, static_cast<long>(_der.size())) : nullptr;
        }
        if (_certificate == nullptr)
            _der.clear();
    }

    end_point_identity(const end_point_identity &)            = delete;
    end_point_identity &operator=(const end_point_identity &) = delete;

    ~end_point_identity() {
        X509_free(_certificate);
        EVP_PKEY_free(_key);
    }

    // Whether this OpenSSL made the key at all: one that cannot (a build without the algorithm) has no case to run.
    [[nodiscard]] bool
    has_key() const noexcept {
        return _key != nullptr;
    }

    [[nodiscard]] bool
    ok() const noexcept {
        return !_der.empty();
    }

    // The digest OpenSSL reads in the certificate's signature (X509_get_signature_info): NID_undef for a signature
    // that has none; -1 when OpenSSL cannot give the signature's information.
    [[nodiscard]] int
    signature_digest() const {
        int digest = NID_undef;
        return X509_get_signature_info(_certificate, &digest, nullptr, nullptr, nullptr) == 1 ? digest : -1;
    }

    // The presented certificate hashed with `md`: what the end-point hash is expected to be.
    [[nodiscard]] std::vector<unsigned char>
    hashed_with(const EVP_MD *md) const {
        unsigned char out[EVP_MAX_MD_SIZE];
        unsigned int  size = 0;
        if (EVP_Digest(_der.data(), _der.size(), out, &size, md, nullptr) != 1)
            return {};
        return {out, out + size};
    }

    // A server context presenting it; falsy when this OpenSSL does not take it. The certificate of an algorithm OpenSSL
    // does not know is the one fixture OpenSSL neither flags self-signed nor has signature information for, and OpenSSL
    // 3.0 refuses to load such a certificate at security levels 1 and 2 ("ca md too weak"; 3.5 and 4.1 take it): that
    // fixture's SERVER context alone is at level 0. The client keeps its default level and reads the certificate.
    [[nodiscard]] qb::io::ssl::Context
    server_context() const {
        SSL_CTX *ctx = SSL_CTX_new(TLS_server_method());
        if (ctx && _level_0)
            SSL_CTX_set_security_level(ctx, 0);
        if (ctx && SSL_CTX_use_certificate(ctx, _certificate) == 1 && SSL_CTX_use_PrivateKey(ctx, _key) == 1)
            return qb::io::ssl::Context::adopt(ctx);
        SSL_CTX_free(ctx);
        return {};
    }
};

// What a client that does not verify reads over a loopback TLS link whose server presents `identity`.
struct end_point_reading {
    bool                       connected{false};
    bool                       peer_certificate{false};
    std::vector<unsigned char> hash;
};

end_point_reading
read_end_point_over_loopback(const end_point_identity &identity) {
    end_point_reading          out;
    auto                       server_context = identity.server_context();
    qb::io::tcp::ssl::listener listener;
    if (!server_context.ok()) {
        ADD_FAILURE() << "this OpenSSL did not take the certificate the test made";
        return out;
    }
    listener.init(std::move(server_context));
    if (listener.listen_v4(0, "127.0.0.1") != 0) {
        ADD_FAILURE() << "no loopback listener";
        return out;
    }
    const auto                        port = listener.local_endpoint().port();
    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        if (!qb::io::test::accept_within(listener, server_socket)) {
            ADD_FAILURE() << "the server accepted no connection";
            return;
        }
        drive_server_handshake(server_socket);
        char marker = 0;
        record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)));
        rv.server_done(); // before this socket destructs: see PostHandshakeAccessorsAndChannelBinding
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    qb::io::tcp::ssl::socket client;
    client.set_insecure(); // the certificate is self-signed, and for the `names_` forms its signature does not verify
    if (client.connect_v4("127.0.0.1", port) != 0 || !client.handshake_complete()) {
        ADD_FAILURE() << "the TLS handshake over the test's certificate failed: " << client.get_last_ssl_error_string();
        return out;
    }
    out.connected        = true;
    out.peer_certificate = SSL_get0_peer_certificate(client.ssl_handle()) != nullptr;
    out.hash             = client.tls_server_end_point();
    EXPECT_TRUE(write_exactly(client, "x", 1));
    EXPECT_TRUE(rv.wait_server()) << "server never finished with the shared connection";
    client.disconnect();
    return out;
}

} // namespace

// The defect: an RSA-PSS signature names its digest in its parameters, not in its OID, and the OID table the hash was
// read from gives none for it -- an RSA-PSS / SHA-384 certificate was hashed with SHA-256, where the signature's digest
// is SHA-384: what RFC 5929 names, and what a PostgreSQL server computes for the same certificate (the "p" binding of
// SCRAM-SHA-256-PLUS then failed there).
TEST(SSLSocketLoopback, TheEndPointHashOfAnRsaPssCertificateIsItsSignaturesDigest) {
    const end_point_identity identity(signed_with::rsa_pss_sha384);
    ASSERT_TRUE(identity.ok()) << "this OpenSSL did not make the RSA-PSS / SHA-384 certificate";
    ASSERT_EQ(identity.signature_digest(), NID_sha384) << "the certificate's signature does not name SHA-384: the case tests nothing";
    const auto reading = read_end_point_over_loopback(identity);
    ASSERT_TRUE(reading.connected);
    EXPECT_EQ(reading.hash.size(), 48u) << "not a SHA-384 hash";
    EXPECT_EQ(reading.hash, identity.hashed_with(EVP_sha384()));
}

// Unchanged: a signature whose OID names its digest is hashed with that digest.
TEST(SSLSocketLoopback, TheEndPointHashFollowsTheDigestOfTheCertificatesSignature) {
    {
        SCOPED_TRACE("RSA / SHA-256");
        const end_point_identity identity(signed_with::rsa_sha256);
        ASSERT_TRUE(identity.ok());
        ASSERT_EQ(identity.signature_digest(), NID_sha256);
        const auto reading = read_end_point_over_loopback(identity);
        ASSERT_TRUE(reading.connected);
        EXPECT_EQ(reading.hash.size(), 32u);
        EXPECT_EQ(reading.hash, identity.hashed_with(EVP_sha256()));
    }
    {
        SCOPED_TRACE("ECDSA / SHA-384");
        const end_point_identity identity(signed_with::ecdsa_sha384);
        ASSERT_TRUE(identity.ok());
        ASSERT_EQ(identity.signature_digest(), NID_sha384);
        const auto reading = read_end_point_over_loopback(identity);
        ASSERT_TRUE(reading.connected);
        EXPECT_EQ(reading.hash.size(), 48u);
        EXPECT_EQ(reading.hash, identity.hashed_with(EVP_sha384()));
    }
}

// Unchanged: MD5 and SHA-1 are upgraded to SHA-256 (RFC 5929 section 4.1).
TEST(SSLSocketLoopback, TheEndPointHashOfACertificateNamingMd5OrSha1IsSha256) {
    for (const auto how : {signed_with::names_md5, signed_with::names_sha1}) {
        SCOPED_TRACE(how == signed_with::names_md5 ? "md5WithRSAEncryption" : "sha1WithRSAEncryption");
        const end_point_identity identity(how);
        ASSERT_TRUE(identity.ok()) << "this OpenSSL did not parse the rewritten certificate";
        ASSERT_EQ(identity.signature_digest(), how == signed_with::names_md5 ? NID_md5 : NID_sha1);
        const auto reading = read_end_point_over_loopback(identity);
        ASSERT_TRUE(reading.connected);
        EXPECT_EQ(reading.hash.size(), 32u);
        EXPECT_EQ(reading.hash, identity.hashed_with(EVP_sha256()));
    }
}

// A signature that has no digest of its own (Ed25519) gives NO hash, with a peer certificate present: RFC 5929 section
// 4.1 leaves the binding undefined there, and PostgreSQL and libpq refuse to compute it. It was hashed with SHA-256 -- a
// value no peer shares, with which a "p=" binding could only end in the server's error.
TEST(SSLSocketLoopback, ACertificateWhoseSignatureHasNoDigestOfItsOwnGivesNoEndPointHash) {
    const end_point_identity identity(signed_with::ed25519);
    if (!identity.has_key())
        GTEST_SKIP() << "this OpenSSL makes no Ed25519 key: there is no such certificate to present";
    ASSERT_TRUE(identity.ok()) << "this OpenSSL did not make the Ed25519 certificate";
    ASSERT_EQ(identity.signature_digest(), NID_undef) << "the signature names a digest: the case tests nothing";
    const auto reading = read_end_point_over_loopback(identity);
    ASSERT_TRUE(reading.connected);
    ASSERT_TRUE(reading.peer_certificate) << "the link has no peer certificate: the case tests another cause";
    EXPECT_TRUE(reading.hash.empty()) << "a hash of " << reading.hash.size() << " octets";
}

// The same for a signature algorithm OpenSSL does not know -- neither its reading of the signature nor the OID table
// says a digest: no hash, where it was SHA-256 too.
TEST(SSLSocketLoopback, ACertificateWhoseSignatureAlgorithmIsUnknownGivesNoEndPointHash) {
    const end_point_identity identity(signed_with::names_none);
    ASSERT_TRUE(identity.ok()) << "this OpenSSL did not parse the rewritten certificate";
    ASSERT_EQ(identity.signature_digest(), -1) << "OpenSSL reads a digest in the signature: the case tests nothing";
    const auto reading = read_end_point_over_loopback(identity);
    ASSERT_TRUE(reading.connected);
    ASSERT_TRUE(reading.peer_certificate) << "the link has no peer certificate: the case tests another cause";
    EXPECT_TRUE(reading.hash.empty()) << "a hash of " << reading.hash.size() << " octets";
}

// Unchanged: a signature algorithm naming a digest OpenSSL has no method for gives NO hash, with a peer certificate
// present -- what a peer that answers the handshake of a client that does not verify can present, and what a client of
// SCRAM-SHA-256-PLUS must then refuse (qbm-pgsql does: Huly QB-1283).
TEST(SSLSocketLoopback, ACertificateWhoseSignatureDigestCannotBeComputedGivesNoEndPointHash) {
    if (EVP_get_digestbynid(NID_md2) != nullptr)
        GTEST_SKIP() << "this OpenSSL has a method for MD2: there is no digest it cannot compute to present";
    const end_point_identity identity(signed_with::names_md2);
    ASSERT_TRUE(identity.ok()) << "this OpenSSL did not parse the rewritten certificate";
    const auto reading = read_end_point_over_loopback(identity);
    ASSERT_TRUE(reading.connected);
    ASSERT_TRUE(reading.peer_certificate) << "the link has no peer certificate: the case tests another cause";
    EXPECT_TRUE(reading.hash.empty()) << "a hash of " << reading.hash.size() << " octets";
}

// The other cause of an empty hash on a session: no peer certificate (here a session before its handshake).
TEST(SSLSocketLoopback, ASessionWithNoPeerCertificateGivesNoEndPointHash) {
    qb::io::tcp::ssl::socket session;
    auto                    *ctx = qb::io::ssl::create_client_context(TLS_client_method());
    ASSERT_NE(ctx, nullptr);
    session.init(SSL_new(ctx)); // the socket owns the SSL; the caller owns the SSL_CTX
    SSL_CTX_free(ctx);
    ASSERT_NE(session.ssl_handle(), nullptr);
    ASSERT_EQ(SSL_get0_peer_certificate(session.ssl_handle()), nullptr);
    EXPECT_TRUE(session.tls_server_end_point().empty());
}

// ===========================================================================
// No-handle guards: every accessor returns its documented empty/false form
// when called on a default-constructed (no SSL handle) socket.
// ===========================================================================

TEST(SSLSocketLoopback, AccessorsOnSocketWithoutHandleReturnEmpty) {
    qb::io::tcp::ssl::socket bare;

    EXPECT_EQ(bare.ssl_handle(), nullptr);
    EXPECT_FALSE(bare.handshake_complete());
    EXPECT_EQ(bare.handshake_status(), -1);

    EXPECT_TRUE(bare.tls_server_end_point().empty());
    EXPECT_TRUE(bare.get_peer_certificate_details().subject.empty());
    EXPECT_TRUE(bare.get_peer_certificate_chain().empty());
    EXPECT_TRUE(bare.get_negotiated_cipher_suite().empty());
    EXPECT_TRUE(bare.get_negotiated_tls_version().empty());
    EXPECT_TRUE(bare.get_alpn_selected_protocol().empty());
    EXPECT_EQ(bare.get_last_ssl_error_string(), "No SSL handle");
    EXPECT_FALSE(bare.get_session().is_valid());

    // Per-connection client toggles with no ssl::Context equivalent DEFER on a handle-less socket (applied
    // when the SSL is minted at connect), like sni()/alpn()/resume() — so they return true here, not fail.
    EXPECT_TRUE(bare.disable_session_resumption());
    EXPECT_TRUE(bare.request_ocsp_stapling(true));
    // Verification is an ssl::Context concern (verify()/on_verify()); these raw socket-level overrides
    // still require an existing SSL handle, and request_client_post_handshake_auth needs a live TLS 1.3
    // connection — all fail closed here.
    EXPECT_FALSE(bare.set_verify_depth(2));
    EXPECT_FALSE(bare.set_verify_callback(nullptr, SSL_VERIFY_NONE));
    EXPECT_FALSE(bare.request_client_post_handshake_auth());

    qb::io::ssl::Session empty_session{};
    EXPECT_FALSE(bare.set_session(empty_session));

    // read/write without a handle return -1.
    char buf[4] = {};
    EXPECT_EQ(bare.read(buf, sizeof(buf)), -1);
    EXPECT_EQ(bare.write("ab", 2), -1);

    // connected() without a handle is a -1 fast-path (no fd attach).
    EXPECT_EQ(bare.connected(), -1);
}

// ===========================================================================
// connected(): the async-style finalizer attaches the fd to the SSL object and
// drives the handshake on an n_connect'd socket (distinct from handshake_status).
// ===========================================================================

TEST(SSLSocketLoopback, ConnectedFinalizerDrivesNonBlockingHandshake) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        rv.server_done(); // handshake complete — only now may the client tear down
        // Hold the accepted socket open until the client has closed ITS end: on Windows
        // the client's disconnect() lands as WSAECONNRESET on a server still inside the
        // handshake poll, which the de-flaked drive_server_handshake reports LOUDLY.
        // (void): a client that died on a fatal ASSERT never signals; the join guard
        // releases the rendezvous instead, and this thread must end either way.
        (void) rv.wait_client();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    const int ret = client.n_connect_v4("127.0.0.1", port);
    const int err = qb::io::socket::get_last_errno();
    ASSERT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected n_connect_v4 result=" << ret << " errno=" << err;
    ASSERT_NE(client.ssl_handle(), nullptr);

    // Drive the handshake exclusively through connected() (it re-attaches the fd
    // and calls handCheck), under a deadline.
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    int        rc       = client.connected();
    while (rc == 0 && !client.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        rc = client.connected();
    }
    EXPECT_EQ(rc, 0) << "connected() reported a fatal handshake error";
    EXPECT_TRUE(client.handshake_complete());
    EXPECT_FALSE(client.get_negotiated_cipher_suite().empty());
    // TLS 1.3 completes asymmetrically: the client finishes on SENDING Finished, the
    // server only after READING it — so tearing down here can land inside the server's
    // handshake poll as an EOF/reset, which drive_server_handshake reports as fatal.
    EXPECT_TRUE(rv.wait_server()) << "server handshake never completed";
    rv.client_done(); // the server may now let its socket go
    client.disconnect();
}

// ===========================================================================
// n_connect(uri) AF_UNIX leg: the URI dispatch routes a unix:// URI through
// n_connect_un(), preparing SSL state on the unix-domain transport.
// ===========================================================================

TEST(SSLSocketLoopback, NonBlockingUriUnixLegPreparesSslState) {
    const qb::io::test::unix_socket_path at("ssl-nconnect-uri-unix");
    const auto                           uri = qb::io::uri(at.uri());

    qb::io::tcp::listener unix_listener;
    ASSERT_EQ(unix_listener.listen_un(at.path), qb::io::SocketStatus::Done);

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    const int ret = client.n_connect(uri); // AF_UNIX dispatch -> n_connect_un
    const int err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected n_connect(unix uri) result=" << ret << " errno=" << err;
    EXPECT_NE(client.ssl_handle(), nullptr);
    client.close();

    unix_listener.disconnect();
}

// ===========================================================================
// connect(uri, timeout) AF_UNIX leg: the timed blocking URI dispatch routes a
// unix:// URI through the endpoint().as_un() + timeout connect path and
// completes a real handshake over the unix-domain transport.
// ===========================================================================

TEST(SSLSocketLoopback, BlockingTimedUriUnixLegCompletesHandshake) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    const qb::io::test::unix_socket_path at("ssl-connect-uri-unix-timed");
    const auto                           uri = qb::io::uri(at.uri());

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen(uri), 0);

    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        char marker = 0;
        if (!record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)))) {
            return;
        }
        EXPECT_EQ(marker, 'q');
        record_thread_failure(write_exactly(server_socket, "r", 1));
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect(uri, 30s), 0); // unix:// + timeout dispatch leg
    ASSERT_TRUE(client.handshake_complete());
    ASSERT_TRUE(write_exactly(client, "q", 1));
    char reply = 0;
    ASSERT_TRUE(read_exactly(client, &reply, sizeof(reply)));
    EXPECT_EQ(reply, 'r');
    client.disconnect();
    listener.disconnect();
}

// ===========================================================================
// init_client(): STARTTLS-style upgrade on an already-connected plaintext fd.
// Prepares client SSL state without a TCP connect, then drives the handshake to
// completion against a TLS server that accepts immediately.
// ===========================================================================

TEST(SSLSocketLoopback, InitClientUpgradesAlreadyConnectedSocket) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        rv.server_done(); // handshake complete — only now may the client tear down
        // Hold the accepted socket open until the client has closed ITS end: on Windows
        // the client's disconnect() lands as WSAECONNRESET on a server still inside the
        // handshake poll, which the de-flaked drive_server_handshake reports LOUDLY.
        // (void): a client that died on a fatal ASSERT never signals; the join guard
        // releases the rendezvous instead, and this thread must end either way.
        (void) rv.wait_client();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    // Establish the plaintext TCP connection first, then move it into an ssl::socket.
    qb::io::tcp::socket plain;
    ASSERT_EQ(plain.connect_v4("127.0.0.1", port), 0);

    qb::io::tcp::ssl::socket upgraded(nullptr, plain);
    upgraded.set_insecure();
    ASSERT_EQ(upgraded.init_client("localhost"), 0); // no TCP connect; SSL state only
    ASSERT_NE(upgraded.ssl_handle(), nullptr);
    EXPECT_FALSE(upgraded.handshake_complete());

    const auto deadline = std::chrono::steady_clock::now() + 30s;
    int        status   = upgraded.handshake_status();
    while (status == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
        status = upgraded.handshake_status();
    }
    EXPECT_EQ(status, 1) << "init_client() handshake never completed; last status=" << status;
    EXPECT_TRUE(upgraded.handshake_complete());
    EXPECT_FALSE(upgraded.get_negotiated_tls_version().empty());
    // TLS 1.3 completes asymmetrically: the client finishes on SENDING Finished, the
    // server only after READING it — so tearing down here can land inside the server's
    // handshake poll as an EOF/reset, which drive_server_handshake reports as fatal.
    EXPECT_TRUE(rv.wait_server()) << "server handshake never completed";
    rv.client_done(); // the server may now let its socket go
    upgraded.disconnect();
}

// ===========================================================================
// Post-handshake authentication success leg.
//
// FRAMEWORK CONTRACT (qb::io::tcp::ssl::socket wrapper): the
// misleadingly-named socket::request_client_post_handshake_auth() wraps OpenSSL's
// SSL_verify_client_post_handshake(), which is a SERVER-ONLY operation — it makes the
// *server* send a post-handshake CertificateRequest to the client. It must therefore be
// called on the SERVER socket, NOT the client. Empirically (see scratch experiment):
//   - on the CLIENT socket it ALWAYS returns false (SSL_verify_client_post_handshake errors
//     on a client SSL object), and
//   - on the SERVER socket it returns true iff ALL of: the server context enabled PHA
//     (enable_post_handshake_auth_server), the client advertised PHA
//     (SSL_CTX_set_post_handshake_auth) before the handshake, TLS 1.3 was negotiated, AND
//     the server context requests the client certificate (SSL_VERIFY_PEER) — without
//     SSL_VERIFY_PEER the call returns false even on the server.
// The flagship negative case (server never enabled PHA -> false) lives elsewhere; this proves
// the SUCCESS return on the only socket/role that can produce it.
// ===========================================================================

TEST(SSLSocketLoopback, PostHandshakeAuthRequestSucceedsWhenServerEnablesIt) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    SSL_CTX *server_ctx = make_server_context();
    ASSERT_NE(server_ctx, nullptr);
    // Server advertises post-handshake auth capability...
    ASSERT_TRUE(qb::io::ssl::enable_post_handshake_auth_server(server_ctx));
    // ...and requests the client certificate. SSL_verify_client_post_handshake() returns 0
    // unless the server is configured to verify the peer; SSL_VERIFY_PEER (without
    // FAIL_IF_NO_PEER_CERT) still lets the initial handshake complete with no client cert.
    SSL_CTX_set_verify(server_ctx, SSL_VERIFY_PEER, nullptr);

    qb::io::tcp::ssl::listener listener;
    listener.init(server_ctx);
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_done{false};
    std::atomic<int>  server_is_tls13{-1};
    std::atomic<int>  server_pha_result{-1};
    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        server_is_tls13 = (server_socket.get_negotiated_tls_version() == "TLSv1.3") ? 1 : 0;
        // PHA is driven from the SERVER side: the server requests the client to authenticate.
        // The call is server-local — it stages a post-handshake CertificateRequest and reports
        // whether OpenSSL accepted the request — so we record the result right after the
        // handshake without exchanging any further application data (pushing app bytes through a
        // connection mid-PHA is fragile and not what this test verifies). The client side is held
        // open until we publish the result so the connection is still alive during the call.
        server_pha_result = server_socket.request_client_post_handshake_auth() ? 1 : 0;
        server_done       = true;
        server_socket.disconnect();
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    // Client must advertise PHA support (SSL_CTX_set_post_handshake_auth) BEFORE
    // the handshake, hence a caller-owned client context + init().
    qb::io::tcp::ssl::socket client;
    auto                    *client_ctx = qb::io::ssl::create_client_context(TLS_client_method());
    ASSERT_NE(client_ctx, nullptr);
#if OPENSSL_VERSION_NUMBER >= 0x10101000L
    SSL_CTX_set_post_handshake_auth(client_ctx, 1);
#endif
    client.init(SSL_new(client_ctx));
    SSL_CTX_free(client_ctx); // caller owns the SSL_CTX; the socket's SSL keeps its own ref
    ASSERT_NE(client.ssl_handle(), nullptr);
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());

    // Calling it on the CLIENT socket is the wrong role and must always fail — the operation
    // is server-only. This pins the asymmetry, not just the happy path.
    EXPECT_FALSE(client.request_client_post_handshake_auth())
        << "request_client_post_handshake_auth() is a server-side operation; it must fail on the client";

    // Hold the connection open until the server has recorded its PHA result (bounded wait — no
    // unbounded block; the server records immediately after the handshake).
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (!server_done.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    client.disconnect();
    // join_now(), not a direct join(): a direct join leaves the guard's before_join
    // (the listener unwedge) dead code, measured by the teardown map.
    server_join.join_now();

    ASSERT_TRUE(server_done.load()) << "server never recorded a PHA result within the deadline";
    ASSERT_EQ(server_is_tls13.load(), 1) << "PHA requires a TLS 1.3 negotiation";
    EXPECT_EQ(server_pha_result.load(), 1) << "server-side PHA request failed despite PHA enabled on the server, advertised by the "
                                              "client, TLS 1.3 negotiated, and SSL_VERIFY_PEER set";
}

// ===========================================================================
// Literal-IP SNI target: connect_v4 with an IP host string drives the
// inet_pton / IP-SAN verification branch of apply_client_peer_verification.
// The verifying client trusts only the default store, which holds no test
// certificate, so its handshake must FAIL whichever pair the server loaded --
// even the committed localhost pair, which names IP:127.0.0.1 in its SAN --
// while the IP-targeted insecure handshake succeeds (same server).
// ===========================================================================

TEST(SSLSocketLoopback, LiteralIpVerificationBranchRejectsCertWithoutIpSan) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> stop{false};
    std::thread       acceptor([&] {
        for (int i = 0; i < 2 && !stop.load(); ++i) {
            qb::io::tcp::ssl::socket server_socket;
            if (!qb::io::test::accept_within(listener, server_socket)) {
                continue;
            }
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!server_socket.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
                if (server_socket.handshake_status() < 0) {
                    break;
                }
                std::this_thread::sleep_for(1ms);
            }
        }
    });
    thread_join_guard acceptor_join(acceptor, [&] {
        stop = true;
        listener.disconnect();
    });

    // Verifying client targeting a LITERAL IP: hits the inet_pton IP branch and
    // installs IP-SAN matching. The self-signed test cert is in no store the
    // client trusts, so the handshake MUST be rejected, IP SAN or not.
    {
        qb::io::tcp::ssl::socket verifying_client;
        ASSERT_TRUE(verifying_client.verify_peer());
        const int ret = verifying_client.connect_v4("127.0.0.1", port);
        EXPECT_NE(ret, 0) << "verifying client accepted a self-signed cert its trust store does not hold";
        EXPECT_FALSE(verifying_client.handshake_complete());
        EXPECT_EQ(qb::io::test::verify_result(verifying_client.ssl_handle()), X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT)
            << "refused for another reason";
    }

    // The same literal-IP target succeeds once verification is opted out.
    {
        qb::io::tcp::ssl::socket insecure_client;
        insecure_client.set_insecure();
        const int ret = insecure_client.connect_v4("127.0.0.1", port);
        EXPECT_EQ(ret, 0);
        EXPECT_TRUE(insecure_client.handshake_complete());
        insecure_client.disconnect();
    }
}

// ===========================================================================
// SSL read() must map a clean close_notify (SSL_read() == 0 /
// SSL_ERROR_ZERO_RETURN) to -1, NOT to 0. After a completed handshake the server
// performs a graceful TLS shutdown; the client's next read must report
// termination (-1) so the io layer can dispose the connection rather than spin on
// EV_READ forever. (Drives the SSL_read()==0 -> return -1 branch.)
// ===========================================================================

TEST(SSLSocketLoopback, ReadReportsCleanCloseNotifyAsTermination) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        // Send a single byte the client first consumes, then perform a clean TLS
        // shutdown so the client observes close_notify on its following read.
        record_thread_failure(write_exactly(server_socket, "z", 1));
        server_socket.disconnect();
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());

    char first = 0;
    ASSERT_TRUE(read_exactly(client, &first, 1));
    EXPECT_EQ(first, 'z');

    // After the server's graceful close, the client's read must converge to -1
    // (clean close_notify -> termination), never lingering at 0.
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    int        ret      = 0;
    char       buffer[16];
    while (std::chrono::steady_clock::now() < deadline) {
        ret = client.read(buffer, sizeof(buffer));
        if (ret < 0) {
            break; // termination signalled
        }
        EXPECT_EQ(ret, 0) << "read returned " << ret << " bytes after the peer closed cleanly";
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(ret, -1) << "clean close_notify must be reported as -1, not " << ret;
    client.disconnect();
}

// ===========================================================================
// TLS 1.2 negotiation: capping BOTH peers at TLS 1.2 drives the version branch of
// request_client_post_handshake_auth() (PHA is a TLS 1.3-only feature, so the
// server-side request must return false when 1.2 is negotiated — distinct from
// the TLS 1.3 success leg proven elsewhere). The server context is additionally
// configured via set_tls_protocol_versions() and configure_ecdh_curves_server(),
// exercising the socket-driven CTX configuration on a real handshake.
// ===========================================================================

TEST(SSLSocketLoopback, Tls12NegotiationRejectsServerPostHandshakeAuth) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    SSL_CTX *server_ctx = make_server_context();
    ASSERT_NE(server_ctx, nullptr);
    // Cap the server at TLS 1.2 on both ends of the version window.
    ASSERT_TRUE(qb::io::ssl::set_tls_protocol_versions(server_ctx, TLS1_2_VERSION, TLS1_2_VERSION));
    // Configure the server's ECDH curve list (socket-driven CTX configuration).
    EXPECT_TRUE(qb::io::ssl::configure_ecdh_curves_server(server_ctx, "P-256:X25519"));
    // PHA capability + peer-cert request, mirroring the TLS 1.3 success test — but
    // 1.2 makes the post-handshake request impossible regardless.
    ASSERT_TRUE(qb::io::ssl::enable_post_handshake_auth_server(server_ctx));
    SSL_CTX_set_verify(server_ctx, SSL_VERIFY_PEER, nullptr);

    qb::io::tcp::ssl::listener listener;
    listener.init(server_ctx);
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_done{false};
    std::atomic<int>  server_version_is_12{-1};
    std::atomic<int>  server_pha_result{-1};
    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        server_version_is_12 = (server_socket.get_negotiated_tls_version() == "TLSv1.2") ? 1 : 0;
        // Server-side PHA over a TLS 1.2 connection must fail at the version guard.
        server_pha_result = server_socket.request_client_post_handshake_auth() ? 1 : 0;
        server_done       = true;
        server_socket.disconnect();
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    // Client also capped at TLS 1.2 so the negotiation lands on 1.2.
    qb::io::tcp::ssl::socket client;
    auto                    *client_ctx = qb::io::ssl::create_client_context(TLS_client_method());
    ASSERT_NE(client_ctx, nullptr);
    ASSERT_TRUE(qb::io::ssl::set_tls_protocol_versions(client_ctx, TLS1_2_VERSION, TLS1_2_VERSION));
    client.init(SSL_new(client_ctx));
    SSL_CTX_free(client_ctx); // caller owns the SSL_CTX; the socket's SSL keeps its own ref
    ASSERT_NE(client.ssl_handle(), nullptr);
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());
    EXPECT_EQ(client.get_negotiated_tls_version(), "TLSv1.2");

    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (!server_done.load() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(1ms);
    }
    client.disconnect();
    // join_now(), not a direct join(): a direct join leaves the guard's before_join
    // (the listener unwedge) dead code, measured by the teardown map.
    server_join.join_now();

    ASSERT_TRUE(server_done.load()) << "server never recorded a PHA result within the deadline";
    ASSERT_EQ(server_version_is_12.load(), 1) << "negotiation did not land on TLS 1.2";
    EXPECT_EQ(server_pha_result.load(), 0) << "server-side PHA must fail over a TLS 1.2 connection (PHA is TLS 1.3-only)";
}

// ===========================================================================
// Additional coverage for the separately-compiled TU source/io/src/tcp/ssl/socket.cpp:
// the SSL_get_error read/write switches that only fire on WANT_READ / peer-abort /
// backpressure, the connect-to-closed-port early return, the queued-error string
// path, the resume() chainable + deferred set_session, self-move, and the raw
// qb::io::ssl::* free-function edge branches. Every case is deterministic (busy-poll
// / bounded accept / explicit backpressure) — no sleep-as-synchronization.
// ===========================================================================

namespace {

// A loopback TCP port nothing listens on, so a connect to it is refused: a reserved one, which the system hands to no
// socket that asks for any — a port bound, read and released is another process's as soon as it asks.
constexpr unsigned short kClosedTcpPort = 1;

// Abortively close an ssl::socket's underlying fd: SO_LINGER{on,0} + close() WITHOUT
// a preceding shutdown() (close(-1) skips the QB_SD_BOTH shutdown) makes the kernel emit
// a RST, so the peer's next SSL_read/SSL_write observes ECONNRESET (SSL_ERROR_SYSCALL),
// driving the *default* arm of the read/write switches — distinct from a clean FIN.
void
abortive_close(qb::io::tcp::ssl::socket &sock) {
    struct linger lin;
    lin.l_onoff  = 1;
    lin.l_linger = 0;
    sock.set_optval(SOL_SOCKET, SO_LINGER, lin);
    sock.close(-1); // shut_how < 0 -> skip ::shutdown so SO_LINGER yields a RST, not a FIN
}

// Write a fresh, self-signed-cert-UNRELATED EC private key to a PEM file so
// configure_client_certificate() sees a valid cert paired with a NON-matching key.
bool
write_temp_ec_private_key(const std::string &path) {
    EVP_PKEY *pkey = EVP_EC_gen("P-256");
    if (!pkey) {
        return false;
    }
    BIO *b  = BIO_new(BIO_s_mem());
    bool ok = b && PEM_write_bio_PrivateKey(b, pkey, nullptr, nullptr, 0, nullptr, nullptr) == 1 && pem_bio_to_file(b, path);
    BIO_free(b);
    EVP_PKEY_free(pkey);
    return ok;
}

} // namespace

// Self-move assignment must be a no-op (the `this == &rhs` guard), leaving the socket
// intact — the aliasing pointer prevents clang's -Wself-move from firing.
TEST(SSLSocketLoopback, SelfMoveAssignmentIsANoOp) {
    qb::io::tcp::ssl::socket  sock;
    qb::io::tcp::ssl::socket *alias = &sock;
    *alias                          = std::move(sock); // this == &rhs -> early return
    EXPECT_EQ(sock.ssl_handle(), nullptr);
    EXPECT_FALSE(sock.handshake_complete());
    EXPECT_TRUE(sock.verify_peer());
}

/**
 * @test The BIOs a program gives a session are its own: the socket speaks through them whether it holds a descriptor, never held
 *       one or has closed the one it held.
 */
TEST(SSLSocketLoopback, ASocketSpeaksThroughTheProgramsOwnBiosWhateverItsDescriptor) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
    const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context{make_server_context(), &SSL_CTX_free};
    ASSERT_NE(context, nullptr);
    for (const bool opened : {false, true}) {
        SCOPED_TRACE(opened ? "opened, then closed" : "never opened");
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        ASSERT_EQ(client.init_client("localhost"), 0);
        const std::unique_ptr<SSL, decltype(&SSL_free)> server{SSL_new(context.get()), &SSL_free};
        BIO                                            *near_end = nullptr, *far_end = nullptr;
        ASSERT_EQ(BIO_new_bio_pair(&near_end, 0, &far_end, 0), 1);
        SSL_set_bio(client.ssl_handle(), near_end, near_end);
        SSL_set_bio(server.get(), far_end, far_end);
        SSL_set_accept_state(server.get());
        if (opened) {
            ASSERT_EQ(client.bind(qb::io::endpoint("127.0.0.1", 0)), 0);
        }
        ASSERT_EQ(client.is_open(), opened);

        char octets[16] = {};
        for (int i = 0; i < 16 && !(SSL_is_init_finished(client.ssl_handle()) && SSL_is_init_finished(server.get())); ++i) {
            ASSERT_EQ(client.read(octets, sizeof octets), 0);
            static_cast<void>(SSL_do_handshake(server.get()));
        }
        ERR_clear_error();
        ASSERT_TRUE(SSL_is_init_finished(client.ssl_handle()) && SSL_is_init_finished(server.get()));

        for (int i = 0; i < 2; ++i) {
            ASSERT_EQ(client.write("ping", 4), 4);
            ASSERT_EQ(SSL_read(server.get(), octets, sizeof octets), 4);
            EXPECT_EQ(std::string_view(octets, 4), "ping");
            ASSERT_EQ(SSL_write(server.get(), "answer", 6), 6);
            ASSERT_EQ(client.read(octets, sizeof octets), 6);
            EXPECT_EQ(std::string_view(octets, 6), "answer");
            client.close(); // then once more
            EXPECT_FALSE(client.is_open());
        }
    }
}

/**
 * @test A session that speaks through its socket's descriptor speaks through none once the socket is closed: the number is the
 *       system's to give again. So with a BIO of the program's on that descriptor, which does not close it a second time.
 */
TEST(SSLSocketLoopback, AClosedSocketLeavesItsSessionNoDescriptor) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    static int closes; // whether the BIO would close the descriptor it is taken off
    for (const bool programs : {false, true}) {
        SCOPED_TRACE(programs ? "a BIO of the program's" : "the socket's own");
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        const int began = client.n_connect_v4("127.0.0.1", listener.local_endpoint().port());
        ASSERT_TRUE(began == 0 || qb::io::socket::connect_in_progress(qb::io::socket::get_last_errno()));
        // Connected first: under way, the read asks to be made again once the descriptor is writable, and answers -1.
        ASSERT_GT(qb::io::socket::handle_write_ready(client.native_handle(), std::chrono::seconds{30}), 0)
            << "the loopback connect did not complete";
        if (programs) {
            BIO *const own = BIO_new_socket(static_cast<int>(client.native_handle()), BIO_CLOSE);
            SSL_set_bio(client.ssl_handle(), own, own);
        }
        char octet = 0;
        ASSERT_EQ(client.read(&octet, 1), 0) << "the first step of the handshake was refused";
        ASSERT_EQ(SSL_get_fd(client.ssl_handle()), static_cast<int>(client.native_handle()));
        closes = -1;
        BIO_set_callback_ex(SSL_get_rbio(client.ssl_handle()),
                            [](BIO *bio, int oper, const char *, std::size_t, int asked, long, int ret, std::size_t *) -> long {
                                if (oper == BIO_CB_CTRL && asked == BIO_C_SET_FD)
                                    closes = static_cast<int>(BIO_get_close(bio));
                                return ret;
                            });
        client.close();
        EXPECT_FALSE(client.is_open());
        ASSERT_NE(SSL_get_rbio(client.ssl_handle()), nullptr);
        EXPECT_EQ(BIO_get_fd(SSL_get_rbio(client.ssl_handle()), nullptr), -1);
        EXPECT_EQ(closes, BIO_NOCLOSE) << "the BIO closed the descriptor before its socket did";
        EXPECT_EQ(client.read(&octet, 1), -1);
        EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::socket_error_not_a_socket);
        EXPECT_EQ(client.write("x", 1), -1);
    }
}

// Raw qb::io::ssl::* free-function branches not covered by the null-guard sweep in
// unit/ssl/ssl-context-config.cpp: bogus min/max protocol versions, a VALID CApath
// directory, and a valid-cert / non-matching-key pair.
TEST(SSLSocketLoopback, FreeFunctionContextConfigurationEdgeBranches) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    SSL_CTX *ctx = qb::io::ssl::create_client_context(TLS_client_method());
    ASSERT_NE(ctx, nullptr);

    // Bogus protocol versions: SSL_CTX_set_min/max_proto_version reject an out-of-range
    // version number, so set_tls_protocol_versions reports failure for each branch.
    EXPECT_FALSE(qb::io::ssl::set_tls_protocol_versions(ctx, 0xFFFF, 0)) << "an out-of-range min version must be rejected";
    EXPECT_FALSE(qb::io::ssl::set_tls_protocol_versions(ctx, 0, 0xFFFF)) << "an out-of-range max version must be rejected";

    // A real, existing directory is accepted as a CApath (the success return of load_ca_directory).
    const std::filesystem::path cert_dir = std::filesystem::path(ssl_resource_path("cert.pem")).parent_path();
    EXPECT_TRUE(qb::io::ssl::load_ca_directory(ctx, cert_dir)) << "an existing CA directory must load as a CApath";

    // A valid cert paired with a freshly-generated, UNRELATED key must be rejected
    // (OpenSSL's cert/key consistency check fails).
    // temp_directory_path(), not a literal /tmp: the MSVC CRT maps "/tmp" onto
    // <current drive>:\tmp, which nothing guarantees exists.
    const std::string mismatched_key =
        (std::filesystem::temp_directory_path() / ("qb-ssl-mismatch-key-" + std::to_string(::getpid()) + ".pem")).string();
    std::remove(mismatched_key.c_str());
    ASSERT_TRUE(write_temp_ec_private_key(mismatched_key));
    EXPECT_FALSE(qb::io::ssl::configure_client_certificate(ctx, ssl_resource_path("cert.pem"), mismatched_key))
        << "a certificate paired with a non-matching private key must be rejected";
    std::remove(mismatched_key.c_str());

    SSL_CTX_free(ctx);
}

// A blocking connect and a non-blocking n_connect to a CLOSED loopback port must fail
// before any SSL state is set up (the connect-error gates in finish_client_connect_() /
// n_connect()).
TEST(SSLSocketLoopback, ConnectToClosedPortFailsBeforeSslSetup) {
    {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        EXPECT_NE(client.connect_v4("127.0.0.1", kClosedTcpPort), 0) << "blocking TLS connect to a refused port must fail";
        EXPECT_FALSE(client.handshake_complete());
    }
    {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        EXPECT_NE(client.n_connect_v4("127.0.0.1", kClosedTcpPort), 0) << "non-blocking TLS connect to a refused port must fail";
        EXPECT_FALSE(client.handshake_complete());
    }
}

// After a FAILED verifying handshake the SSL error queue is populated, so
// get_last_ssl_error_string() returns the formatted queued error — the branch distinct
// from the "No SSL handle" and "No SSL error in queue" sentinels.
TEST(SSLSocketLoopback, GetLastSslErrorStringReportsQueuedHandshakeError) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> stop{false};
    std::thread       acceptor([&] {
        qb::io::tcp::ssl::socket server_socket;
        if (qb::io::test::accept_within(listener, server_socket)) {
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!server_socket.handshake_complete() && !stop.load() && std::chrono::steady_clock::now() < deadline) {
                if (server_socket.handshake_status() < 0) {
                    break; // client rejected our self-signed cert
                }
                std::this_thread::sleep_for(1ms);
            }
        }
        // stop is READ now: the guard sets it so this thread can end even if the
        // client's aborting handshake never arrives.
    });
    thread_join_guard acceptor_join(acceptor, [&] {
        stop = true;
        listener.disconnect();
    });

    qb::io::tcp::ssl::socket verifying_client;
    ASSERT_TRUE(verifying_client.verify_peer());
    ASSERT_TRUE(verifying_client.set_sni_hostname("localhost"));
    const int         ret     = verifying_client.connect_v4("localhost", port);
    const std::string err_str = verifying_client.get_last_ssl_error_string();

    EXPECT_NE(ret, 0) << "the verifying handshake against a self-signed cert must fail";
    EXPECT_EQ(qb::io::test::verify_result(verifying_client.ssl_handle()), X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT)
        << "refused for another reason";
    EXPECT_NE(err_str, "No SSL handle") << "a socket that owns an SSL handle must not report the no-handle sentinel";
    EXPECT_FALSE(err_str.empty());
}

// resume() (the chainable set_session wrapper) accepts a captured session on a
// handle-less socket, deferring it until the SSL is minted at connect.
TEST(SSLSocketLoopback, ResumeChainableAcceptsCapturedSessionBeforeConnect) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        char marker = 0;
        record_thread_failure(read_exactly(server_socket, &marker, sizeof(marker)));
        // Signal BEFORE this socket destructs: a Windows RST from a server that closes
        // first would discard bytes the client has not drained; here it also tells the
        // client its unblocking "x" really landed, so its disconnect() cannot arrive
        // while this thread still sits in read_exactly reporting the reset LOUDLY.
        rv.server_done();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());

    auto session = client.get_session();
    ASSERT_TRUE(session.is_valid());

    {
        // resume() takes the Session by value (up-refs it) and, with no SSL handle yet,
        // defers it; the deferred reference is released when `resumer` is destroyed.
        qb::io::tcp::ssl::socket resumer;
        resumer.resume(session);
        EXPECT_EQ(resumer.ssl_handle(), nullptr);
    }
    qb::io::ssl::free_session(session);
    EXPECT_FALSE(session.is_valid());

    EXPECT_TRUE(write_exactly(client, "x", 1));
    ASSERT_TRUE(rv.wait_server()) << "server never finished with the shared connection";
    client.disconnect();
}

// A non-blocking read with no application data pending returns 0 (SSL_read ->
// SSL_ERROR_WANT_READ), never a negative error.
TEST(SSLSocketLoopback, NonBlockingReadWithoutDataYieldsWouldBlockAsZero) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        // The handshake is DONE on this side: say so, then hold the connection open
        // until the client has observed the would-block result. Without the signal the
        // client's whole body (microseconds) can close while this thread is still inside
        // drive_server_handshake — the reset then reads as a LOUD handshake failure.
        rv.server_done();
        (void) rv.wait_client();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());
    ASSERT_TRUE(rv.wait_server()) << "server handshake never converged";

    ASSERT_EQ(client.set_nonblocking(true), 0);
    char      buffer[64] = {};
    const int ret        = client.read(buffer, sizeof(buffer));
    EXPECT_EQ(ret, 0) << "a non-blocking read with no data pending must report would-block as 0, not " << ret;

    rv.client_done();
    client.disconnect();
}

// After the peer aborts the connection with a RST, the client's read converges to -1
// via the *default* SSL_get_error arm (SSL_ERROR_SYSCALL / ECONNRESET), not the clean
// close_notify (SSL_ERROR_ZERO_RETURN) path.
TEST(SSLSocketLoopback, ReadAfterAbortiveCloseReportsTermination) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_aborted{false};
    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        abortive_close(server_socket);
        server_aborted = true;
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());
    ASSERT_EQ(client.set_nonblocking(true), 0);

    while (!server_aborted.load()) {
        std::this_thread::sleep_for(1ms);
    }

    const auto deadline = std::chrono::steady_clock::now() + 30s;
    int        ret      = 0;
    char       buffer[64];
    while (std::chrono::steady_clock::now() < deadline) {
        ret = client.read(buffer, sizeof(buffer));
        if (ret < 0) {
            break; // RST observed -> termination
        }
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(ret, -1) << "read after a peer RST must report termination (-1), last=" << ret;
    client.disconnect();
}

// After the peer aborts with a RST, the client's write converges to -1 via the
// *default* SSL_get_error arm of the write path (SSL_write <= 0, not WANT_WRITE).
TEST(SSLSocketLoopback, WriteAfterAbortiveCloseReportsTermination) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> server_ready{false};
    std::atomic<bool> server_aborted{false};
    std::thread       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        abortive_close(server_socket);
        server_aborted = true;
    });
    thread_join_guard server_join(server_thread, [&] { listener.disconnect(); });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());
    ASSERT_EQ(client.set_nonblocking(true), 0);

    while (!server_aborted.load()) {
        std::this_thread::sleep_for(1ms);
    }

    const auto deadline    = std::chrono::steady_clock::now() + 30s;
    int        ret         = 0;
    const char payload[64] = {};
    while (std::chrono::steady_clock::now() < deadline) {
        ret = client.write(payload, sizeof(payload));
        if (ret < 0) {
            break; // RST observed on write -> termination
        }
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(ret, -1) << "write after a peer RST must report termination (-1), last=" << ret;
    client.disconnect();
}

// A non-blocking write to a peer that never reads eventually fills the socket buffers,
// so SSL_write reports SSL_ERROR_WANT_WRITE and write() returns 0 (would-block), never
// a negative error.
TEST(SSLSocketLoopback, NonBlockingWriteToBackpressuredPeerYieldsWouldBlockAsZero) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    qb::io::tcp::ssl::listener listener;
    listener.init(make_server_context());
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool>                 server_ready{false};
    qb::io::test::teardown_rendezvous rv;
    std::thread                       server_thread([&] {
        qb::io::tcp::ssl::socket server_socket;
        server_ready = true;
        ASSERT_TRUE(qb::io::test::accept_within(listener, server_socket));
        drive_server_handshake(server_socket);
        // Same ordered teardown as NonBlockingReadWithoutData above: handshake done,
        // then hold until the client is done with the shared connection.
        rv.server_done();
        (void) rv.wait_client();
    });
    thread_join_guard                 server_join(server_thread, [&] {
        rv.release_all();
        listener.disconnect();
    });

    while (!server_ready.load()) {
        std::this_thread::sleep_for(1ms);
    }

    qb::io::tcp::ssl::socket client;
    client.set_insecure();
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
    ASSERT_TRUE(client.handshake_complete());
    ASSERT_TRUE(rv.wait_server()) << "server handshake never converged";

    // Small send buffer + non-blocking so backpressure appears quickly and deterministically.
    const int small_sndbuf = 4096;
    client.set_optval(SOL_SOCKET, SO_SNDBUF, small_sndbuf);
    ASSERT_EQ(client.set_nonblocking(true), 0);

    std::vector<char> chunk(8192, 'x');
    bool              saw_would_block = false;
    for (int i = 0; i < 100000 && !saw_would_block; ++i) {
        const int w = client.write(chunk.data(), chunk.size());
        if (w == 0) {
            saw_would_block = true; // SSL_ERROR_WANT_WRITE surfaced as 0
        } else if (w < 0) {
            ADD_FAILURE() << "unexpected write error " << w << " before backpressure was observed";
            break;
        }
    }
    EXPECT_TRUE(saw_would_block) << "a full non-blocking send buffer must surface WANT_WRITE as a 0-byte write";

    rv.client_done();
    client.disconnect();
}

// ===========================================================================
// Hostname verification, isolated from chain verification.
//
// `SecureByDefaultHandshakeRejectsSelfSignedServer` above proves the CHAIN half: an untrusted
// certificate is refused. It cannot say anything about the HOSTNAME half, because the shipped
// certificate fails the chain check first and the handshake never gets that far.
//
// Isolating the two needs no new PKI: make the client TRUST the shipped self-signed certificate as
// a CA. The chain then verifies (a self-signed root vindicates itself), so the hostname target is
// the only thing left that can reject — which is exactly what these cases exercise.
//
// This matters because `connect(endpoint, hostname)` / `n_connect(endpoint, hostname)` default that
// hostname to EMPTY, and an empty target makes `apply_hostname_target()` a no-op — leaving chain
// verification alone, which accepts a valid-chain certificate issued for ANY host. The framework's
// own paths never hit it (`async::tcp::connector` goes through `n_connect(uri)`, which supplies the
// URI host), but it is reachable from the public API, so the behaviour is pinned here rather than
// left to be rediscovered.
// ===========================================================================

TEST(SSLSocketLoopback, HostnameVerificationRejectsAValidChainIssuedForAnotherHost) {
    ASSERT_TRUE(require_ssl_files()) << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");

    // The name the positive control asks for: the one the localhost fixture names in its subjectAltName,
    // which is where the hostname check reads it (OpenSSL 4.1 no longer falls back to the CN). The server
    // and the client both use `localhost_fixture()`, not `ssl_resource_path()`, whose answer depends on
    // the working directory; SSLFixtures.TheLocalhostCertificateNamesItsHostInItsSubjectAltName pins the
    // name, so a fixture that stops carrying it fails there, not as a skip here.
    const std::string fixture_host = "localhost";

    qb::io::tcp::ssl::listener listener;
    // Serve the SAME certificate the client trusts, so the chain is guaranteed to verify and the
    // hostname target is the only variable left.
    listener.init(qb::io::ssl::create_server_context(TLS_server_method(), localhost_fixture("cert.pem"), localhost_fixture("key.pem")));
    ASSERT_NE(listener.ssl_handle(), nullptr);
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::atomic<bool> stop{false};
    std::thread       acceptor([&] {
        for (int i = 0; i < 3 && !stop.load(); ++i) {
            qb::io::tcp::ssl::socket server_socket;
            if (!qb::io::test::accept_within(listener, server_socket))
                continue;
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!server_socket.handshake_complete() && std::chrono::steady_clock::now() < deadline) {
                if (server_socket.handshake_status() < 0)
                    break; // the client rejected us
                std::this_thread::sleep_for(1ms);
            }
        }
    });
    thread_join_guard acceptor_join(acceptor, [&] {
        stop = true;
        listener.disconnect();
    });

    // A client context that trusts the shipped certificate as a CA, so the chain always verifies
    // and only the hostname target can decide the outcome.
    const auto trusting_context = [] {
        return qb::io::ssl::Context::client().trust(localhost_fixture("cert.pem"));
    };

    // 1) POSITIVE CONTROL. Without this the two rejections below would pass even if the trust setup
    //    were broken and everything failed for the wrong reason. It is exactly this assertion that
    //    caught both shipped certificates having silently expired.
    {
        qb::io::tcp::ssl::socket client(trusting_context());
        const int                ret = client.connect(qb::io::endpoint().as_in("127.0.0.1", port), fixture_host);
        EXPECT_EQ(ret, 0) << "the trusted-CA setup itself is broken: a certificate whose subjectAltName names the requested host ("
                          << fixture_host << ") was refused, so the rejections below would prove nothing";
        EXPECT_TRUE(client.handshake_complete());
        client.disconnect();
    }

    // 2) THE PROPERTY. Same certificate, same trusted chain, different requested host.
    {
        qb::io::tcp::ssl::socket client(trusting_context());
        const int                ret = client.connect(qb::io::endpoint().as_in("127.0.0.1", port), "wrong.example.com");
        EXPECT_NE(ret, 0) << "a certificate issued for 'localhost' was accepted for 'wrong.example.com': chain "
                             "verification passed and nothing checked WHO the certificate was issued to — that is "
                             "the MITM hole apply_hostname_target() exists to close";
        EXPECT_EQ(qb::io::test::verify_result(client.ssl_handle()), X509_V_ERR_HOSTNAME_MISMATCH)
            << "the connect failed for another reason than the host: "
            << X509_verify_cert_error_string(qb::io::test::verify_result(client.ssl_handle()));
        EXPECT_FALSE(client.handshake_complete());
    }

    // 3) THE DOCUMENTED HAZARD, pinned. An empty hostname installs no verification target, so the
    //    connection succeeds on chain verification alone. This is why the `hostname` parameter is
    //    documented as the verification target and not merely as SNI: omitting it is a silent
    //    security downgrade, and any future change to that had better be deliberate.
    {
        qb::io::tcp::ssl::socket client(trusting_context());
        const int                ret = client.connect(qb::io::endpoint().as_in("127.0.0.1", port));
        EXPECT_EQ(ret, 0) << "behaviour change: an empty hostname now also rejects. If that was intended, this "
                             "case and the @warning on connect(endpoint, hostname) must be updated together";
        client.disconnect();
    }
}

// ===========================================================================
// The fixtures themselves must stay valid.
//
// Both shipped certificates had silently expired — `system/resources/ssl/cert.pem` roughly three
// months before this was noticed, and `qb/resources/ssl/cert.pem` (the one QUIC and every qbm-http
// TLS test use) was three months from expiring.
//
// Nothing went red, and that is the problem: every TLS case here either asserts a REJECTION or
// opts out with `set_insecure()`, so an expired fixture keeps them all green. Worse, it makes them
// green for the wrong reason — `SecureByDefaultHandshakeRejectsSelfSignedServer` proves the client
// refuses an UNTRUSTED chain, but against an expired certificate it would pass just as well if the
// framework had regressed to accepting untrusted certificates outright.
//
// This case turns that silent decay into an early, loud failure, with enough margin to regenerate
// before anything else starts lying.
// ===========================================================================

TEST(SSLFixtures, ShippedCertificatesAreValidAndNotAboutToExpire) {
    const std::filesystem::path candidates[] = {
        ssl_resource_path("cert.pem"),
        std::filesystem::path(__FILE__).parent_path().parent_path().parent_path().parent_path().parent_path().parent_path() / "resources"
            / "ssl" / "cert.pem", // qb/resources/ssl — QUIC + qbm-http use this one
        // system/resources/ssl — the localhost pair, and until this line the ONE committed
        // certificate nothing here checked. `ssl_resource_path()` reaches it only as its
        // third candidate, and the first (the test's own working directory) always exists in
        // a built tree, so the entry above resolved to the staged pair and this fixture went
        // unexamined. It is `localhost_fixture()`'s pair — the only one naming a host, so the
        // only one hostname verification can be exercised against — and it is exactly the
        // file that was found expired once already.
        localhost_fixture("cert.pem"),
    };

    bool checked_any = false;
    for (auto const &path : candidates) {
        if (!std::filesystem::exists(path))
            continue;
        checked_any = true;

        std::unique_ptr<BIO, decltype(&BIO_free)> bio{BIO_new_file(path.string().c_str(), "r"), &BIO_free};
        ASSERT_NE(bio, nullptr) << "cannot open " << path;
        std::unique_ptr<X509, decltype(&X509_free)> cert{PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), &X509_free};
        ASSERT_NE(cert, nullptr) << "cannot parse " << path;

        // X509_cmp_time()'s answer -- -1 at or before `t`, 1 after it, 0 on error -- through ASN1_TIME_cmp_time_t()
        // (-1 / 0 / 1, -2 on error): X509_cmp_time() and X509_cmp_current_time() are deprecated from OpenSSL 4.0.
        const auto cmp_time = [](const ASN1_TIME *s, time_t t) {
            const int c = ASN1_TIME_cmp_time_t(s, t);
            return c == 1 ? 1 : (c == 0 || c == -1) ? -1 : 0;
        };
        const time_t now = std::time(nullptr);
        EXPECT_EQ(cmp_time(X509_get0_notBefore(cert.get()), now), -1) << path << " is not valid yet";
        EXPECT_EQ(cmp_time(X509_get0_notAfter(cert.get()), now), 1)
            << path
            << " has EXPIRED. Every TLS case in this suite asserts a rejection or opts out with "
               "set_insecure(), so they all stay green while proving nothing about chain "
               "verification. Regenerate the fixture.";

        // 30 days of warning, so this fails while there is still time to act.
        const time_t soon = now + 30 * 24 * 60 * 60;
        EXPECT_EQ(cmp_time(X509_get0_notAfter(cert.get()), soon), 1)
            << path << " expires within 30 days — regenerate it now, before the suite starts passing for the wrong reason.";
    }

    EXPECT_TRUE(checked_any) << "no shipped certificate was found to check";
}

// The localhost fixture names its host where a hostname check reads it (Huly QB-1178). OpenSSL 4.1 matches the
// subjectAltName alone and the fixture carried only a CN, so every positive hostname case failed there. Verified with
// the subject never consulted: a fixture regenerated without a SAN fails on every OpenSSL, not only on 4.1. The fixture
// is self-signed and CA:TRUE, so it is its own trust anchor: a refused name must be refused for the name (the chain
// built), and the accepted ones prove the signature and the dates.
TEST(SSLFixtures, TheLocalhostCertificateNamesItsHostInItsSubjectAltName) {
    using qb::io::test::name_check_error;
    using qb::io::test::name_check_text;
    using qb::io::test::name_kind;
    std::unique_ptr<BIO, decltype(&BIO_free)> bio{BIO_new_file(localhost_fixture("cert.pem").string().c_str(), "r"), &BIO_free};
    ASSERT_NE(bio, nullptr) << "cannot open " << localhost_fixture("cert.pem");
    std::unique_ptr<X509, decltype(&X509_free)> cert{PEM_read_bio_X509(bio.get(), nullptr, nullptr, nullptr), &X509_free};
    ASSERT_NE(cert, nullptr) << "cannot parse " << localhost_fixture("cert.pem");

    struct expectation {
        const char *name;
        name_kind   kind;
        int         error;
    };
    for (const auto &[name, kind, error] : {
             expectation{"localhost", name_kind::host, X509_V_OK},
             expectation{"127.0.0.1", name_kind::ip, X509_V_OK},
             expectation{"::1", name_kind::ip, X509_V_OK},
             expectation{"wrong.example.com", name_kind::host, X509_V_ERR_HOSTNAME_MISMATCH},
             expectation{"192.0.2.1", name_kind::ip, X509_V_ERR_IP_ADDRESS_MISMATCH},
         }) {
        const int verified = name_check_error(cert.get(), cert.get(), name, kind);
        EXPECT_EQ(verified, error) << name << ": " << name_check_text(verified);
    }
}
