/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/tcp-socket-loopback.cpp
 * @brief The canonical TCP loopback system test — every connect flavour over a real socket pair.
 *
 * This file drives the whole TCP socket surface against in-process loopback peers: the portable
 * low-level `qb::io::socket` wrapper (`pserve`/`pconnect*`/`xpconnect*`/`accept_n`/`recv_n`/`send_n`/
 * `resolve*`/`set_keepalive`/`tcp_rtt`/error classifiers), the typed `qb::io::tcp::socket`
 * (`init`/`bind`/`connect*`/`n_connect*`/`read`/`write`/move-from-base), and `qb::io::tcp::listener`
 * (`listen_v4`/`listen_v6`/`listen(uri)`/`accept`). IPv4, IPv6 and AF_UNIX endpoints are all
 * exercised, across blocking / timeout / non-blocking connect variants and URI-driven binds.
 *
 * It is the renamed, hardened successor of test-tcp-socket.cpp, and it ALSO absorbs the loopback
 * round-trips that were duplicated (worse) in test-io.cpp's `INET_TCP.*` / `UNIX_TCP.*` /
 * `SocketUtils.EndpointOnValidConnection` suites — those fixed-port, `sleep_for(3s)`, assert-the-
 * empty-non-result clones are folded here as proper ephemeral-port, deterministic round-trips
 * (`BlockingLoopbackTransfersExactPayload`, `EndpointAccessorsReflectLiveConnection`, and the unix
 * leg of `UnixUriBindListenAndConnectVariantsReachLocalSocket`).
 *
 * The loopback scaffolding (`with_tcp_pair`, `accept_tcp_connections`, `accept_low_level_connections`,
 * `reserve_free_tcp_port`) is the shared `tests/shared/loopback_fixture.h` — all ephemeral ports, no
 * fixed port anywhere, collision-free under `ctest -j`.
 *
 * Hardening over the original:
 *   - the IPv6 cases self-gate on a real `::1` bind probe (`ipv6_loopback_available()`) so a host
 *     without IPv6 loopback SKIPS cleanly instead of failing on bind;
 *   - `NonBlockingConnectForcesGenuineEinprogress` drives the actual `EINPROGRESS` path against a
 *     full backlog and then completes it via `handle_write_ready` — the non-blocking machinery is now
 *     *positively* exercised, not merely smoke-accepted as "0 || EINPROGRESS || would-block";
 *   - `set_keepalive` is verified to have taken effect via a follow-up `get_optval(SO_KEEPALIVE)`
 *     readback rather than only a `<= 0` smoke check.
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
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

#include "../../shared/loopback_fixture.h"
#include "../../shared/unix_socket_path.h"

using namespace std::chrono_literals;

using qb::io::test::accept_low_level_connections;
using qb::io::test::accept_tcp_connections;
using qb::io::test::read_some_within;
using qb::io::test::reserve_free_tcp_port;
using qb::io::test::thread_joiner;
using qb::io::test::wait_acceptable_within;
using qb::io::test::with_tcp_pair;

namespace {

// ---------------------------------------------------------------------------
// IPv6-loopback availability probe: actually bind `::1` once. Hosts/CI images
// without an IPv6 loopback should SKIP the v6 legs cleanly rather than fail on
// bind. A bind is the only honest signal — `getipsv()` reports general support,
// not whether `::1` is routable in this container.
// ---------------------------------------------------------------------------
bool
ipv6_loopback_available() {
    qb::io::tcp::listener probe;
    return probe.listen_v6(0, "::1") == qb::io::SocketStatus::Done;
}

struct local_connect_result {
    unsigned short port;
    int            result;
    int            error;
};

template <typename Connect>
local_connect_result
connect_on_available_port(qb::io::socket &socket, Connect connect) {
    for (int attempt = 0; attempt < 8; ++attempt) {
        const auto port = reserve_free_tcp_port();
        if (!port)
            return {0, -1, 0};
        const int result = connect(port);
        const int error  = qb::io::socket::get_last_errno();
#ifdef _WIN32
        constexpr int address_in_use = WSAEADDRINUSE;
#else
        constexpr int address_in_use = EADDRINUSE;
#endif
        if (result == 0 || error != address_in_use || attempt == 7)
            return {port, result, error};
        socket.close(); // only retry a candidate-port collision, never another connect failure
    }
    return {0, -1, 0};
}

} // namespace

// ===========================================================================
// Typed tcp::socket — init / bind / URI contracts
// ===========================================================================

TEST(TCPSocket, InitBindAndUriContracts) {
    qb::io::tcp::socket socket;
    EXPECT_EQ(socket.init(), 0);
    EXPECT_TRUE(socket.is_open());
    EXPECT_EQ(socket.init(), 0) << "init() must be idempotent on an already-open socket";

    // A default (v4) socket must reject binding a v6 endpoint family.
    const auto ipv6_loopback = qb::io::endpoint().as_in("::1", 0);
    EXPECT_EQ(socket.bind(ipv6_loopback), -1);

    qb::io::tcp::socket bound;
    EXPECT_EQ(bound.bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
    EXPECT_TRUE(bound.is_open());
    EXPECT_EQ(bound.local_endpoint().af(), AF_INET);

    qb::io::tcp::socket uri_bound;
    EXPECT_EQ(uri_bound.bind(qb::io::uri("tcp://127.0.0.1:0")), 0);
    EXPECT_TRUE(uri_bound.is_open());
    EXPECT_NE(uri_bound.local_endpoint().port(), 0);

    qb::io::tcp::socket invalid_uri_bound;
    EXPECT_EQ(invalid_uri_bound.bind(qb::io::uri("file:/tmp/qb.sock")), -1);
}

// ===========================================================================
// Blocking / timeout connect variants over loopback
// ===========================================================================

TEST(TCPSocket, UriAndTimeoutConnectVariantsReachLoopbackServer) {
    with_tcp_pair(
        [](qb::io::tcp::socket accepted) {
            char buffer[16] = {};
            // Bounded on both halves: each side runs on a thread the other joins, so
            // a peer that connects but stops writing (a regressed write(), a client
            // body that returned early holding the fd) would park a blocking read
            // past every deadline in this test and hang the join instead of letting
            // the EXPECTs below be reported.
            EXPECT_EQ(read_some_within(accepted, buffer, sizeof("ping")), static_cast<int>(sizeof("ping")));
            EXPECT_STREQ(buffer, "ping");
            EXPECT_GE(accepted.write("pong", sizeof("pong")), static_cast<int>(sizeof("pong")));
        },
        [](unsigned short port) {
            qb::io::tcp::socket client;
            const auto          uri = qb::io::uri("tcp://127.0.0.1:" + std::to_string(port));

            ASSERT_EQ(client.connect(uri, 30s), qb::io::SocketStatus::Done);
            EXPECT_TRUE(client.is_open());
            EXPECT_EQ(client.peer_endpoint().port(), port);
            EXPECT_GE(client.write("ping", sizeof("ping")), static_cast<int>(sizeof("ping")));

            char buffer[16] = {};
            // `connect(uri, 30s)` restores blocking mode on the way out, so this read
            // was blocking with no bound of any kind on the MAIN thread.
            EXPECT_EQ(read_some_within(client, buffer, sizeof("pong")), static_cast<int>(sizeof("pong")));
            EXPECT_STREQ(buffer, "pong");
            client.disconnect();
        });
}

// Absorbed from test-io.cpp INET_TCP.Blocking: a full payload transfer over a
// blocking loopback pair, now on an ephemeral port (was fixed-port + sleep).
TEST(TCPSocket, BlockingLoopbackTransfersExactPayload) {
    constexpr char message[] = "Hello Test !";
    with_tcp_pair(
        [&](qb::io::tcp::socket accepted) {
            char buffer[512] = {};
            // Still exactly ONE read of up to 512 bytes — `read_some_within` retries
            // only while the socket has nothing to give, so this keeps pinning "the
            // whole payload arrived in a single segment" while gaining a real bound.
            const int got = read_some_within(accepted, buffer, sizeof(buffer));
            ASSERT_EQ(got, static_cast<int>(sizeof(message)));
            EXPECT_STREQ(buffer, message);
        },
        [&](unsigned short port) {
            qb::io::tcp::socket sock;
            ASSERT_EQ(sock.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
            EXPECT_TRUE(sock.is_open());
            EXPECT_EQ(sock.peer_endpoint().port(), port);
            EXPECT_EQ(sock.write(message, sizeof(message)), static_cast<int>(sizeof(message)));
            sock.disconnect();
        });
}

// Absorbed from test-io.cpp SocketUtils.EndpointOnValidConnection (was fixed
// port 64329): a live connection exposes a real local and peer endpoint.
TEST(TCPSocket, EndpointAccessorsReflectLiveConnection) {
    with_tcp_pair(
        [](qb::io::tcp::socket accepted) {
            EXPECT_TRUE(accepted.local_endpoint());
            EXPECT_TRUE(accepted.peer_endpoint());
        },
        [](unsigned short port) {
            qb::io::tcp::socket sock;
            ASSERT_EQ(sock.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);

            const auto local = sock.local_endpoint();
            EXPECT_TRUE(local);
            EXPECT_NE(local.port(), 0);

            const auto peer = sock.peer_endpoint();
            EXPECT_TRUE(peer);
            EXPECT_EQ(peer.port(), port);
            sock.disconnect();
        });
}

TEST(TCPSocket, BlockingConnectVariantsReachLoopbackServer) {
    constexpr int expected_connections = 3;

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread         server_thread([&] { accept_tcp_connections(listener, expected_connections); });
    const thread_joiner server_joiner{server_thread};

    qb::io::tcp::socket endpoint_client;
    EXPECT_EQ(endpoint_client.connect(qb::io::endpoint().as_in("127.0.0.1", port)), 0);
    endpoint_client.disconnect();

    qb::io::tcp::socket uri_client;
    EXPECT_EQ(uri_client.connect(qb::io::uri("tcp://127.0.0.1:" + std::to_string(port))), 0);
    uri_client.disconnect();

    qb::io::tcp::socket v4_client;
    EXPECT_EQ(v4_client.connect_v4("127.0.0.1", port), 0);
    v4_client.disconnect();

    server_thread.join();
}

// An initialised but unbound socket takes bind() and connect() for its own family (Huly QB-310). On Windows
// getsockname() of an unbound socket fails and its family reads AF_UNSPEC: the synchronous bind/connect took that
// for a mismatch and refused (n_connect already knew better); POSIX reports the open family -- its control. The
// known mismatch is still refused: AlreadyOpenSocketRejectsMismatchedEndpointFamilies.
TEST(TCPSocket, InitialisedUnboundSocketBindsAndConnectsInItsOwnFamily) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto          server = qb::io::endpoint().as_in("127.0.0.1", listener.local_endpoint().port());
    std::thread         server_thread([&] { accept_tcp_connections(listener, 2); });
    const thread_joiner server_joiner{server_thread};

    qb::io::tcp::socket bound;
    ASSERT_EQ(bound.init(AF_INET), 0);
    EXPECT_EQ(bound.bind(qb::io::endpoint().as_in("127.0.0.1", 0)), 0);

    qb::io::tcp::socket blocking;
    ASSERT_EQ(blocking.init(AF_INET), 0);
    EXPECT_EQ(blocking.connect(server), 0);
    blocking.disconnect();

    qb::io::tcp::socket timed;
    ASSERT_EQ(timed.init(AF_INET), 0);
    EXPECT_EQ(timed.connect(server, 30s), 0);
    timed.disconnect();

    server_thread.join();
}

// ===========================================================================
// Non-blocking connect — smoke band AND a genuine EINPROGRESS completion
// ===========================================================================

TEST(TCPSocket, NonBlockingUriConnectReportsProgressOrImmediateSuccess) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);

    qb::io::tcp::socket client;
    const auto          uri = qb::io::uri("tcp://127.0.0.1:" + std::to_string(listener.local_endpoint().port()));

    const int ret = client.n_connect(uri);
    const int err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected n_connect result=" << ret << " errno=" << err;
    EXPECT_TRUE(client.is_open());
    client.close();
}

TEST(TCPSocket, NonBlockingEndpointAndV4ConnectReportProgressOrImmediateSuccess) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();

    qb::io::tcp::socket endpoint_client;
    const int           endpoint_ret = endpoint_client.n_connect(qb::io::endpoint("127.0.0.1", port));
    const int           endpoint_err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(endpoint_ret == 0 || endpoint_err == EINPROGRESS || qb::io::socket::not_send_error(endpoint_err))
        << "unexpected n_connect endpoint result=" << endpoint_ret << " errno=" << endpoint_err;
    endpoint_client.close();

    qb::io::tcp::socket v4_client;
    const int           v4_ret = v4_client.n_connect_v4("127.0.0.1", port);
    const int           v4_err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(v4_ret == 0 || v4_err == EINPROGRESS || qb::io::socket::not_send_error(v4_err))
        << "unexpected n_connect_v4 result=" << v4_ret << " errno=" << v4_err;
    v4_client.close();
}

// Positively drive the non-blocking machinery to the genuine EINPROGRESS state
// and then complete it. We connect to a listener whose backlog we deliberately
// saturate so the SYN cannot complete synchronously; the connect must report
// in-progress, and `handle_write_ready` must then resolve it to a writable
// (connected) socket. This is the only test that *forces* the deferred path
// rather than smoke-accepting an immediate loopback success.
TEST(TCPSocket, NonBlockingConnectForcesGenuineEinprogressThenCompletes) {
    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("127.0.0.1", 0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    // Saturate the accept backlog with non-blocking pending connects so the next
    // SYN cannot be accepted synchronously and the kernel reports EINPROGRESS.
    std::vector<qb::io::socket> backlog;
    backlog.reserve(64);
    bool saw_einprogress = false;
    for (int i = 0; i < 64 && !saw_einprogress; ++i) {
        qb::io::socket filler;
        ASSERT_TRUE(filler.open(AF_INET, SOCK_STREAM, 0));
        filler.set_nonblocking(true);
        const int ret  = filler.connect_n(qb::io::endpoint("127.0.0.1", port));
        const int cerr = qb::io::socket::get_last_errno();
        // A deferred (in-progress) non-blocking connect is EINPROGRESS on POSIX but
        // WSAEWOULDBLOCK on Windows (where every non-blocking connect defers) — accept
        // both so the deferred-completion path is exercised on every platform.
        if (ret != 0 && (cerr == EINPROGRESS || cerr == EWOULDBLOCK)) {
            saw_einprogress = true;
        }
        backlog.push_back(std::move(filler));
    }

    if (!saw_einprogress) {
        // Loopback completed every SYN synchronously (small/zero RTT). The
        // deferred path is not reachable here; the smoke-band tests above still
        // cover the immediate-success leg, so this is an honest skip, not a fail.
        GTEST_SKIP() << "loopback never produced EINPROGRESS even with a saturated backlog";
    }

    // The in-progress socket must finish connecting once it becomes writable.
    // handle_write_ready() returns select()'s value: > 0 (ready fd count) once the
    // socket is writable, 0 on timeout, -1 on error — it is NOT a 0-on-success call.
    // The definitive proof that the connect completed is the SO_ERROR readback below.
    qb::io::socket &pending = backlog.back();
    const int       ready   = pending.handle_write_ready(30s);
    EXPECT_GT(ready, 0) << "handle_write_ready did not report the in-progress connect writable; errno=" << qb::io::socket::get_last_errno();

    int so_error = -1;
    ASSERT_EQ(pending.get_optval(SOL_SOCKET, SO_ERROR, so_error), 0);
    EXPECT_EQ(so_error, 0) << "completed non-blocking connect left a pending SO_ERROR";
}

// ===========================================================================
// IPv6 connect variants (self-gated on a real ::1 bind)
// ===========================================================================

TEST(TCPSocket, IPv6ConnectVariantsReachLoopbackServer) {
    if (!ipv6_loopback_available()) {
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    }

    constexpr int expected_connections = 3;

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v6(0, "::1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread         server_thread([&] { accept_tcp_connections(listener, expected_connections); });
    const thread_joiner server_joiner{server_thread};

    qb::io::tcp::socket endpoint_client;
    EXPECT_EQ(endpoint_client.connect(qb::io::endpoint().as_in("::1", port)), 0);
    endpoint_client.disconnect();

    qb::io::tcp::socket uri_timeout_client;
    const auto          uri = qb::io::uri("tcp://[::1]:" + std::to_string(port));
    EXPECT_EQ(uri_timeout_client.connect(uri, 30s), qb::io::SocketStatus::Done);
    uri_timeout_client.disconnect();

    qb::io::tcp::socket v6_client;
    EXPECT_EQ(v6_client.connect_v6("::1", port), 0);
    v6_client.disconnect();

    server_thread.join();

    qb::io::tcp::socket n_v6_client;
    const int           ret = n_v6_client.n_connect_v6("::1", port);
    const int           err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected n_connect_v6 result=" << ret << " errno=" << err;
    n_v6_client.disconnect();
}

TEST(TCPSocket, AlreadyOpenSocketRejectsMismatchedEndpointFamilies) {
    const auto ipv6_loopback = qb::io::endpoint().as_in("::1", 1);

    qb::io::tcp::socket blocking_client;
    ASSERT_EQ(blocking_client.init(AF_INET), 0);
    EXPECT_EQ(blocking_client.connect(ipv6_loopback), -1);

    qb::io::tcp::socket timeout_client;
    ASSERT_EQ(timeout_client.init(AF_INET), 0);
    EXPECT_EQ(timeout_client.connect(ipv6_loopback, 1ms), -1);

    qb::io::tcp::socket nonblocking_client;
    ASSERT_EQ(nonblocking_client.init(AF_INET), 0);
    EXPECT_EQ(nonblocking_client.n_connect(ipv6_loopback), -1);
}

// ===========================================================================
// Unix-domain endpoints (POSIX only)
// ===========================================================================

TEST(TCPSocket, UnixUriBindListenAndConnectVariantsReachLocalSocket) {
    constexpr int                        expected_connections = 3;
    const qb::io::test::unix_socket_path at("tcp-socket-uri");
    const auto                          &path = at.path;
    const auto                           uri  = qb::io::uri(at.uri());

    qb::io::tcp::socket bound;
    ASSERT_EQ(bound.bind(uri), 0);
    bound.close();
    at.remove();

    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen(uri), qb::io::SocketStatus::Done);
    EXPECT_TRUE(listener.is_open());

    std::thread         server_thread([&] { accept_tcp_connections(listener, expected_connections); });
    const thread_joiner server_joiner{server_thread};

    qb::io::tcp::socket uri_client;
    EXPECT_EQ(uri_client.connect(uri), 0);
    uri_client.disconnect();

    qb::io::tcp::socket uri_timeout_client;
    EXPECT_EQ(uri_timeout_client.connect(uri, 30s), qb::io::SocketStatus::Done);
    uri_timeout_client.disconnect();

    qb::io::tcp::socket direct_client;
    EXPECT_EQ(direct_client.connect_un(path), 0);
    direct_client.disconnect();

    server_thread.join();

    qb::io::tcp::socket nonblocking_client;
    const int           ret = nonblocking_client.n_connect(uri);
    const int           err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected unix n_connect result=" << ret << " errno=" << err;
    nonblocking_client.disconnect();

    listener.disconnect();
}

/**
 * @test A Unix socket is asked for no option of a port nor of TCP
 * @brief Windows takes SO_EXCLUSIVEADDRUSE on one and then refuses its bind (WSAEOPNOTSUPP): every listen on a Unix path failed
 *        there. TCP_NODELAY is refused on every system, and left its error behind an init() that succeeded (Huly QB-1284).
 */
TEST(TCPSocket, AUnixSocketIsAskedForNoOptionOfAPort) {
    qb::io::tcp::socket client;
    qb::io::socket::set_last_errno(0);
    ASSERT_EQ(client.init(AF_UNIX), 0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), 0) << "an option was refused behind the init";
    const qb::io::test::unix_socket_path at("tcp-socket-options");
    qb::io::socket                       server;
    ASSERT_EQ(server.pserve(qb::io::endpoint().as_un(at.path.c_str())), 0) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(server.get_optval<int>(SOL_SOCKET, SO_REUSEADDR), 0) << "asked of a socket that has no port";
    EXPECT_EQ(client.connect_un(at.path), 0) << "error " << qb::io::socket::get_last_errno();
}

/**
 * @test An accepted TCP connection is asked for TCP_NODELAY, a Unix one for nothing: it refused, and its refusal stayed in the
 *       thread's error behind an accept that succeeded (Huly QB-1284)
 * @brief The listener's own option is taken off first: the system hands it down, and an accept that asked for nothing would pass
 *        for one that did.
 */
TEST(TCPSocket, AnAcceptAsksTcpAloneForTheOptionOfTcp) {
    const qb::io::test::unix_socket_path at("tcp-accept-option");
    auto const                           accepts = [&](char const *what, qb::io::tcp::listener const &listener, bool const is_unix) {
        SCOPED_TRACE(what);
        if (!is_unix) {
            ASSERT_EQ(listener.set_optval<int>(IPPROTO_TCP, TCP_NODELAY, 0), 0);
        }
        qb::io::tcp::socket client, accepted;
        ASSERT_EQ(is_unix ? client.connect_un(at.path) : client.connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
        qb::io::socket::set_last_errno(0);
        ASSERT_EQ(listener.accept(accepted), 0);
        EXPECT_EQ(qb::io::socket::get_last_errno(), 0) << "an option was refused behind the accept";
        if (!is_unix) {
            EXPECT_NE(accepted.get_optval<int>(IPPROTO_TCP, TCP_NODELAY), 0) << "accepted without it";
        }
    };
    qb::io::tcp::listener first, second;
    ASSERT_EQ(first.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(second.listen_un(at.path), 0);
    accepts("TCP", first, false);
    accepts("Unix", second, true);
    first = std::move(second);
    accepts("Unix, assigned to one that listens on TCP", first, true);
    accepts("TCP, the one it was exchanged for", second, false);
    qb::io::tcp::listener third(std::move(first));
    accepts("Unix, moved", third, true);
    ASSERT_EQ(third.listen_v4(0, "127.0.0.1"), 0);
    accepts("TCP, by one that listened on a Unix path", third, false);
}

#if defined(SO_NOSIGPIPE) && !defined(__linux__) && !defined(_WIN32)
/**
 * @test macOS and the BSDs: a write to a peer that closed raises no SIGPIPE, the write naming no flag, on a socket accepted by each
 *       of qb's accepts, connected by qb, or given to it (Huly QB-1284)
 * @brief Each has the guard of its own. The listener's is taken off first: the system hands it down, and an accept that asked for
 *        nothing would pass for one that did.
 */
TEST(TCPSocket, NoSocketOfQbRaisesSigpipe) {
    static volatile std::sig_atomic_t raised = 0;
    struct counted {
        struct sigaction before = {};
        counted() {
            struct sigaction counting = {};
            counting.sa_handler       = [](int) {
                raised = raised + 1;
            };
            ::sigaction(SIGPIPE, &counting, &before);
        }
        ~counted() {
            ::sigaction(SIGPIPE, &before, nullptr);
        }
    } const while_it_lives;

    // `ours` writes until the system says the peer is gone, then is closed.
    auto const write_to_the_end = [](int const ours) {
        int error = 0;
        for (int attempt = 0; attempt < 500 && error != EPIPE; ++attempt) {
            error = ::send(ours, "x", 1, 0) == -1 ? errno : 0;
            if (error != EPIPE)
                std::this_thread::sleep_for(10ms);
        }
        EXPECT_EQ(error, EPIPE);
        ::close(ours);
    };
    {
        int bare[2];
        ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, bare), 0);
        ::close(bare[1]);
        write_to_the_end(bare[0]);
        ASSERT_EQ(raised, 1) << "a socket without the guard raised none: nothing below would be seen";
    }
    for (bool const is_unix : {false, true}) {
        const qb::io::test::unix_socket_path path("tcp-sigpipe"), base_path("tcp-sigpipe-base");
        qb::io::tcp::listener                listener;
        qb::io::socket                       base;
        ASSERT_EQ(is_unix ? listener.listen_un(path.path) : listener.listen_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(base.pserve(is_unix ? qb::io::endpoint().as_un(base_path.path.c_str()) : qb::io::endpoint("127.0.0.1", 0)), 0);
        ASSERT_EQ(listener.set_optval<int>(SOL_SOCKET, SO_NOSIGPIPE, 0), 0);
        ASSERT_EQ(base.set_optval<int>(SOL_SOCKET, SO_NOSIGPIPE, 0), 0);
        auto const at = [&](auto const &listening, qb::io::test::unix_socket_path const &file) {
            return is_unix ? qb::io::endpoint().as_un(file.path.c_str()) : qb::io::endpoint("127.0.0.1", listening.local_endpoint().port());
        };
        // `make` opens the connection: `ours` by the way named, `peer` its other end.
        auto const check = [&](char const *way, auto const &make) {
            SCOPED_TRACE(std::string(is_unix ? "Unix, " : "TCP, ") + way);
            int                 ours = -1;
            qb::io::tcp::socket peer;
            make(ours, peer);
            ASSERT_NE(ours, -1);
            int       guard = 0;
            socklen_t size  = sizeof(guard);
            EXPECT_EQ(::getsockopt(ours, SOL_SOCKET, SO_NOSIGPIPE, &guard, &size), 0);
            EXPECT_NE(guard, 0) << "no guard of its own";
            raised = 0;
            peer.close();
            write_to_the_end(ours);
            EXPECT_EQ(raised, 0) << "a write raised SIGPIPE";
        };
        check("accepted by tcp::listener::accept(socket &)", [&](int &ours, qb::io::tcp::socket &peer) {
            qb::io::tcp::socket accepted;
            ASSERT_EQ(peer.connect(at(listener, path)), 0);
            ASSERT_EQ(listener.accept(accepted), 0);
            ours = accepted.release_handle();
        });
        check("accepted by tcp::listener::accept()", [&](int &ours, qb::io::tcp::socket &peer) {
            ASSERT_EQ(peer.connect(at(listener, path)), 0);
            ours = listener.accept().release_handle();
        });
        check("accepted by socket::accept()", [&](int &ours, qb::io::tcp::socket &peer) {
            ASSERT_EQ(peer.connect(at(base, base_path)), 0);
            ours = base.accept().release_handle();
        });
        check("accepted by socket::accept_n()", [&](int &ours, qb::io::tcp::socket &peer) {
            ASSERT_EQ(peer.connect(at(base, base_path)), 0);
            ASSERT_EQ(base.accept_n(ours), 0);
        });
        check("connected", [&](int &ours, qb::io::tcp::socket &peer) {
            qb::io::tcp::socket client;
            ASSERT_EQ(client.connect(at(listener, path)), 0);
            ASSERT_EQ(listener.accept(peer), 0);
            ours = client.release_handle();
        });
        for (bool const assigned : {false, true})
            check(assigned ? "assigned" : "given to the constructor", [&](int &ours, qb::io::tcp::socket &peer) {
                int const      raw = ::socket(is_unix ? AF_UNIX : AF_INET, SOCK_STREAM, 0);
                qb::io::socket client(assigned ? -1 : raw);
                if (assigned)
                    client = raw;
                ASSERT_EQ(client.connect(at(listener, path)), 0);
                ASSERT_EQ(listener.accept(peer), 0);
                ours = client.release_handle();
            });
    }
}
#endif

/**
 * @test A Unix server that closes leaves its file, as the system does: the next bind to the path finds it in use, a connect
 *       is refused, and the path serves again once the file is removed. The same on POSIX and on Windows (Huly QB-1284).
 */
TEST(TCPSocket, AUnixServersFileOutlivesItAndIsTheProgramsToRemove) {
    const qb::io::test::unix_socket_path at("tcp-socket-stale");
    const auto                           there = [&] {
        std::error_code ignored;
        return std::filesystem::symlink_status(at.path, ignored).type() != std::filesystem::file_type::not_found;
    };
    qb::io::tcp::listener first;
    ASSERT_EQ(first.listen_un(at.path), 0) << "error " << qb::io::socket::get_last_errno();
    qb::io::tcp::listener second;
    EXPECT_NE(second.listen_un(at.path), 0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), EADDRINUSE) << "beside a server that listens";
    first.close();
    EXPECT_TRUE(there()) << "the server's close removed the file";
    EXPECT_NE(second.listen_un(at.path), 0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), EADDRINUSE) << "over the file of a server that is gone";
    qb::io::tcp::socket client;
    EXPECT_NE(client.connect_un(at.path), 0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), ECONNREFUSED);
    at.remove();
    ASSERT_FALSE(there());
    EXPECT_EQ(second.listen_un(at.path), 0) << "error " << qb::io::socket::get_last_errno();
    qb::io::tcp::socket served;
    EXPECT_EQ(served.connect_un(at.path), 0) << "error " << qb::io::socket::get_last_errno();
}

// ===========================================================================
// Ownership transfer + EOF/errno contracts
// ===========================================================================

TEST(TCPSocket, BaseSocketMoveConstructionAndAssignmentTransferOwnership) {
    qb::io::socket base_constructed(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(base_constructed.is_open());
    const auto constructed_handle = base_constructed.native_handle();

    qb::io::tcp::socket constructed(std::move(base_constructed));
    EXPECT_TRUE(constructed.is_open());
    EXPECT_EQ(constructed.native_handle(), constructed_handle);
    EXPECT_EQ(base_constructed.native_handle(), qb::io::inet::invalid_socket);

    qb::io::socket base_assigned(AF_INET, SOCK_STREAM, 0);
    ASSERT_TRUE(base_assigned.is_open());
    const auto assigned_handle = base_assigned.native_handle();

    qb::io::tcp::socket assigned;
    assigned = std::move(base_assigned);
    EXPECT_TRUE(assigned.is_open());
    EXPECT_EQ(assigned.native_handle(), assigned_handle);
    EXPECT_EQ(base_assigned.native_handle(), qb::io::inet::invalid_socket);
}

TEST(TCPSocket, ReadReportsPeerCloseWithoutStaleErrno) {
    with_tcp_pair([](qb::io::tcp::socket accepted) { accepted.disconnect(); },
                  [](unsigned short port) {
                      qb::io::tcp::socket client;
                      ASSERT_EQ(client.connect_v4("127.0.0.1", port), 0);
                      qb::io::socket::set_last_errno(EINVAL);

                      char buffer[8] = {};
                      EXPECT_EQ(client.read(buffer, sizeof(buffer)), -1);
                      EXPECT_EQ(qb::io::socket::get_last_errno(), 0) << "EOF/peer-close must clear errno, not leak a stale value";
                      client.close();
                  });
}

// A shutdown of both directions sends this side's FIN whatever the peer did first. XNU shuts the receiving side first
// and refused SHUT_RDWR with ENOTCONN, shutting nothing, once the peer's FIN had arrived -- read or not: the peer then
// waited for a FIN until the descriptor was closed (measured on macOS 26, Huly QB-1270). disconnect() is that shutdown.
// The call it then makes for the sending side succeeds, and leaves the thread's error as it found it: XNU's refusal
// stayed there, the error a TLS handshake that failed was told for its own. POSIX: a Winsock
// call that succeeds may clear the last error.
TEST(TCPSocket, AShutdownOfBothDirectionsAfterThePeersFinSendsOurs) {
    for (const bool read_the_fin : {true, false}) {
        SCOPED_TRACE(read_the_fin ? "the peer's FIN read" : "the peer's FIN arrived, unread");
        qb::io::tcp::listener listener;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        qb::io::tcp::socket ours;
        ASSERT_EQ(ours.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
        qb::io::tcp::socket peer;
        ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
        ASSERT_EQ(ours.set_nonblocking(true), 0);
        ASSERT_EQ(peer.set_nonblocking(true), 0);
        ASSERT_EQ(::shutdown(peer.native_handle(), QB_SD_SEND), 0);
        ASSERT_GT(qb::io::socket::handle_read_ready(ours.native_handle(), 30s), 0) << "the peer's FIN never arrived";
        if (read_the_fin) {
            char octet = 0;
            ASSERT_EQ(ours.read(&octet, 1), -1);
            ASSERT_EQ(qb::io::socket::get_last_errno(), 0) << "the read met no EOF";
        }
        qb::io::socket::set_last_errno(EXDEV); // what an earlier call of the thread left
        EXPECT_EQ(ours.disconnect(), 0) << "error " << qb::io::socket::get_last_errno();
#if !defined(_WIN32)
        EXPECT_EQ(qb::io::socket::get_last_errno(), EXDEV) << "the shutdown that succeeded left an error of its own";
#endif
        char       octet    = 0;
        int        got      = -1;
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while ((got = qb::io::socket::recv(peer.native_handle(), &octet, 1)) < 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(1ms);
        EXPECT_EQ(got, 0) << "the peer read no FIN: this side's sending direction was not shut down";
        ours.close();
        peer.close();
    }
}

// ...and with nothing connected there is nothing to shut down: the call fails, on every system (on macOS XNU refuses
// SHUT_RDWR and then the sending side alone).
TEST(TCPSocket, AShutdownOfBothDirectionsWithNothingConnectedFails) {
    qb::io::tcp::socket unconnected;
    ASSERT_EQ(unconnected.init(), 0);
    EXPECT_EQ(unconnected.disconnect(), -1) << "a socket connected to nothing was shut down";
    unconnected.close();
}

// ...and, the peer having sent no FIN but bytes this side never read, a shutdown of both directions ends the
// connection as the system's own does -- on macOS the call is XNU's SHUT_RDWR there, which it takes: with a FIN on
// Linux and macOS, with a reset on Windows, which resets a connection shut down with input left unread.
TEST(TCPSocket, AShutdownOfBothDirectionsWithInputUnreadEndsAsTheSystemsOwn) {
    constexpr bool resets =
#if defined(_WIN32)
        true;
#else
        false;
#endif
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    qb::io::tcp::socket ours;
    ASSERT_EQ(ours.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    qb::io::tcp::socket peer;
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    ASSERT_EQ(ours.set_nonblocking(true), 0);
    ASSERT_EQ(peer.set_nonblocking(true), 0);
    ASSERT_EQ(qb::io::socket::send(peer.native_handle(), "unread", 6), 6);
    ASSERT_GT(qb::io::socket::handle_read_ready(ours.native_handle(), 30s), 0) << "the peer's bytes never arrived";
    EXPECT_EQ(ours.disconnect(), 0) << "error " << qb::io::socket::get_last_errno();
    char       octet    = 0;
    int        got      = -1;
    int        error    = 0;
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while ((got = qb::io::socket::recv(peer.native_handle(), &octet, 1)) < 0 && std::chrono::steady_clock::now() < deadline) {
        error = qb::io::socket::get_last_errno();
        if (!qb::io::socket::not_recv_error(error))
            break;
        std::this_thread::sleep_for(1ms);
    }
    if (resets) {
        EXPECT_EQ(got, -1) << "the peer read no reset";
        EXPECT_FALSE(qb::io::socket::not_recv_error(error)) << "the peer read nothing within 30 s";
    } else {
        EXPECT_EQ(got, 0) << "the peer read no FIN (socket error " << error << ")";
    }
    ours.close();
    peer.close();
}

// ===========================================================================
// Low-level portable qb::io::socket wrapper
// ===========================================================================

TEST(TCPSocket, LowLevelPortableConnectAndTransferHelpers) {
    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("127.0.0.1", 0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread server_thread([&] {
        qb::io::socket accepted;
        // Bounded: the object-returning accept() blocks, and the client below connects
        // under a FATAL assert -- one that fires returns from the test body and leaves
        // this thread parked, which is std::terminate at ~std::thread rather than a
        // report. Gate on readiness so the accept itself cannot wait.
        ASSERT_TRUE(wait_acceptable_within(listener.native_handle())) << "no client connected within the accept budget";
        accepted = listener.accept().release_handle();
        ASSERT_TRUE(accepted.is_open());

        char buffer[32] = {};
        EXPECT_EQ(accepted.recv_n(buffer, static_cast<int>(sizeof("hello")), 30s), static_cast<int>(sizeof("hello")));
        EXPECT_STREQ(buffer, "hello");
        EXPECT_EQ(accepted.send_n("world", static_cast<int>(sizeof("world")), 30s), static_cast<int>(sizeof("world")));
    });

    const thread_joiner server_joiner{server_thread};

    qb::io::socket client;
    ASSERT_EQ(client.pconnect("127.0.0.1", port), 0);
    EXPECT_TRUE(client.is_open());
    EXPECT_EQ(client.peer_endpoint().port(), port);
    EXPECT_GE(client.tcp_rtt(), 0u);
    EXPECT_EQ(client.send_n("hello", static_cast<int>(sizeof("hello")), 30s), static_cast<int>(sizeof("hello")));

    char buffer[32] = {};
    EXPECT_EQ(client.recv_n(buffer, static_cast<int>(sizeof("world")), 30s), static_cast<int>(sizeof("world")));
    EXPECT_STREQ(buffer, "world");

    server_thread.join();
}

// The xpconnect legs are also the witness of Huly QB-319: getipsv() counts only
// globally-routable addresses, so on a host whose only IPv4 is 127.0.0.1 (run it
// under `unshare -rn sh -c 'ip link set lo up; <binary>'`) it reports no IPv4, and
// xpconnect used to refuse the 127.0.0.1 target outright. The trace names the case.
TEST(TCPSocket, LowLevelPortableConnectVariantsReachLoopbackServer) {
    constexpr int expected_connections = 4;
    SCOPED_TRACE(::testing::Message() << "getipsv() = " << qb::io::socket::getipsv()
                                      << " (no ipsv_ipv4 bit: the loopback-only host of QB-319)");

    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("127.0.0.1", 0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread         server_thread([&] { accept_low_level_connections(listener, expected_connections); });
    const thread_joiner server_joiner{server_thread};

    qb::io::socket xp_client;
    EXPECT_EQ(xp_client.xpconnect("127.0.0.1", port), 0);
    xp_client.close();

    qb::io::socket xp_timeout_client;
    EXPECT_EQ(xp_timeout_client.xpconnect_n("127.0.0.1", port, 30s), 0);
    xp_timeout_client.close();

    qb::io::socket p_timeout_client;
    EXPECT_EQ(p_timeout_client.pconnect_n("127.0.0.1", port, 30s), 0);
    p_timeout_client.close();

    qb::io::socket endpoint_timeout_client;
    EXPECT_EQ(endpoint_timeout_client.pconnect_n(qb::io::endpoint("127.0.0.1", port), 30s), 0);
    endpoint_timeout_client.close();

    qb::io::socket nonblocking_client;
    const int      ret = nonblocking_client.pconnect_n(qb::io::endpoint("127.0.0.1", port));
    const int      err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected pconnect_n result=" << ret << " errno=" << err;
    nonblocking_client.close();

    server_thread.join();
}

TEST(TCPSocket, LowLevelPortableConnectVariantsCanBindExplicitLocalPorts) {
    constexpr int expected_connections = 2;

    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("127.0.0.1", 0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread         server_thread([&] { accept_low_level_connections(listener, expected_connections); });
    const thread_joiner server_joiner{server_thread};

    qb::io::socket blocking_client;
    const auto     blocking = connect_on_available_port(
        blocking_client, [&](unsigned short local) { return blocking_client.pconnect(qb::io::endpoint("127.0.0.1", port), local); });
    ASSERT_NE(blocking.port, 0);
    EXPECT_EQ(blocking.result, 0) << "errno=" << blocking.error;
    EXPECT_EQ(blocking_client.local_endpoint().port(), blocking.port);
    blocking_client.close();

    qb::io::socket timeout_client;
    const auto     timed = connect_on_available_port(
        timeout_client, [&](unsigned short local) { return timeout_client.pconnect_n(qb::io::endpoint("127.0.0.1", port), 30s, local); });
    ASSERT_NE(timed.port, 0);
    EXPECT_EQ(timed.result, 0) << "errno=" << timed.error;
    EXPECT_EQ(timeout_client.local_endpoint().port(), timed.port);
    timeout_client.close();

    server_thread.join();

    qb::io::socket nonblocking_client;
    const auto     pending = connect_on_available_port(
        nonblocking_client, [&](unsigned short local) { return nonblocking_client.pconnect_n(qb::io::endpoint("127.0.0.1", port), local); });
    ASSERT_NE(pending.port, 0);
    EXPECT_TRUE(pending.result == 0 || pending.error == EINPROGRESS || qb::io::socket::not_send_error(pending.error))
        << "unexpected pconnect_n local-port result=" << pending.result << " errno=" << pending.error;
    EXPECT_EQ(nonblocking_client.local_endpoint().port(), pending.port);
    nonblocking_client.close();
}

// POSIX-only: this asserts that binding a client to an already-occupied local port
// fails. `pconnect*` bind the local port to INADDR_ANY (0.0.0.0:local_port — see
// socket::pconnect), while the `occupied` listener holds 127.0.0.1:port. On POSIX,
// 0.0.0.0:P overlaps 127.0.0.1:P → EADDRINUSE → the bind (hence pconnect) fails. On
// Windows those two address scopes do NOT conflict for a plain bind (even with the
// listener's SO_EXCLUSIVEADDRUSE), so the client bind legitimately succeeds — that is
// a correct Windows behavioural difference, not a qb defect, so the assertion is
// guarded to POSIX where the bind-conflict semantics it pins actually hold.
#ifndef _WIN32
TEST(TCPSocket, LowLevelPortableConnectVariantsFailWhenLocalPortIsOccupied) {
    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("127.0.0.1", 0), 0);
    const auto remote_port = listener.local_endpoint().port();
    ASSERT_NE(remote_port, 0);

    qb::io::socket occupied;
    ASSERT_EQ(occupied.pserve("127.0.0.1", 0), 0);
    const auto occupied_port = occupied.local_endpoint().port();
    ASSERT_NE(occupied_port, 0);

    qb::io::socket blocking_client;
    EXPECT_EQ(blocking_client.pconnect(qb::io::endpoint("127.0.0.1", remote_port), occupied_port), -1);

    qb::io::socket timeout_client;
    EXPECT_EQ(timeout_client.pconnect_n(qb::io::endpoint("127.0.0.1", remote_port), 1ms, occupied_port), -1);

    qb::io::socket nonblocking_client;
    EXPECT_EQ(nonblocking_client.pconnect_n(qb::io::endpoint("127.0.0.1", remote_port), occupied_port), -1);
}
#endif // !_WIN32

TEST(TCPSocket, LowLevelResolutionAndInterfaceDiscovery) {
    std::vector<qb::io::endpoint> endpoints;
    EXPECT_EQ(qb::io::socket::resolve(endpoints, "localhost", 4242), 0);
    EXPECT_FALSE(endpoints.empty());

    std::vector<qb::io::endpoint> v4_endpoints;
    EXPECT_EQ(qb::io::socket::resolve_v4(v4_endpoints, "127.0.0.1", 4242), 0);
    ASSERT_FALSE(v4_endpoints.empty());
    EXPECT_TRUE(std::all_of(v4_endpoints.begin(), v4_endpoints.end(), [](const auto &ep) { return ep.af() == AF_INET && ep.port() == 4242; }));

    std::vector<qb::io::endpoint> v6_endpoints;
    EXPECT_EQ(qb::io::socket::resolve_v6(v6_endpoints, "::1", 4242), 0);
    ASSERT_FALSE(v6_endpoints.empty());
    EXPECT_TRUE(std::all_of(v6_endpoints.begin(), v6_endpoints.end(), [](const auto &ep) { return ep.af() == AF_INET6 && ep.port() == 4242; }));

    std::vector<qb::io::endpoint> mapped_endpoints;
    EXPECT_EQ(qb::io::socket::resolve_v4to6(mapped_endpoints, "127.0.0.1", 4242), 0);
    EXPECT_FALSE(mapped_endpoints.empty());

    std::vector<qb::io::endpoint> to_v6_endpoints;
    EXPECT_EQ(qb::io::socket::resolve_tov6(to_v6_endpoints, "localhost", 4242), 0);
    EXPECT_FALSE(to_v6_endpoints.empty());

    int callback_count = 0;
    EXPECT_EQ(qb::io::socket::resolve_i(
                  [&](const qb::io::endpoint &ep) {
                      EXPECT_TRUE(ep.af() == AF_INET || ep.af() == AF_INET6);
                      ++callback_count;
                      return true;
                  },
                  "localhost", 4242, AF_UNSPEC, AI_ALL),
              0);
    EXPECT_EQ(callback_count, 1);

    std::vector<qb::io::endpoint> missing;
    EXPECT_NE(qb::io::socket::resolve(missing, "invalid.invalid.invalid", 4242), 0);
    EXPECT_TRUE(missing.empty());

    const int ip_flags = qb::io::socket::getipsv();
    EXPECT_GE(ip_flags, qb::io::inet::ip::ipsv_unavailable);

    int local_count = 0;
    qb::io::socket::traverse_local_address([&](const qb::io::endpoint &ep) {
        EXPECT_TRUE(ep.af() == AF_INET || ep.af() == AF_INET6);
        ++local_count;
        return true;
    });
    EXPECT_GE(local_count, 0);
}

// Huly QB-324: resolve_i() and traverse_local_address() hand each entry of a native list
// (getaddrinfo / getifaddrs) to a caller callback, and freed the list only after the loop: a
// callback that throws -- resolve_endpoints() allocates in it -- leaked the list. The exception
// still propagates; the leak is what LeakSanitizer reports on the base under the `sanitize`
// preset. The control: the socket error the callback leaves survives the free (on Windows
// freeaddrinfo() resets WSAGetLastError()).
TEST(TCPSocket, AThrowingResolverCallbackStillFreesTheAddressList) {
    EXPECT_THROW(qb::io::socket::resolve_i([](const qb::io::endpoint &) -> bool { throw std::runtime_error("resolver callback"); }, "localhost",
                                           4242, AF_UNSPEC, AI_ALL),
                 std::runtime_error);

    EXPECT_EQ(qb::io::socket::resolve_i(
                  [](const qb::io::endpoint &) {
                      qb::io::socket::set_last_errno(ETIMEDOUT);
                      return true;
                  },
                  "localhost", 4242, AF_UNSPEC, AI_ALL),
              0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), ETIMEDOUT) << "freeing the list must not clobber the callback's socket error";
}

TEST(TCPSocket, AThrowingInterfaceCallbackStillFreesTheInterfaceList) {
    bool handler_ran = false;
    bool threw       = false;
    try {
        qb::io::socket::traverse_local_address([&](const qb::io::endpoint &) -> bool {
            handler_ran = true;
            throw std::runtime_error("interface callback");
        });
    } catch (const std::runtime_error &) {
        threw = true;
    }
    EXPECT_EQ(threw, handler_ran) << "the handler's exception must reach the caller";
    if (!handler_ran)
        GTEST_SKIP() << "no globally-routable local address: traverse_local_address() calls no handler here";
}

TEST(TCPSocket, LowLevelSocketOptionsReadinessAndBindingHelpers) {
    qb::io::socket listener;
    ASSERT_TRUE(listener.open(AF_INET, SOCK_STREAM, 0));
    listener.reuse_address(true);
    listener.exclusive_address(false);
    EXPECT_EQ(listener.bind_any(false), 0);
    EXPECT_TRUE(listener.local_endpoint());
    EXPECT_EQ(listener.listen(), 0);

    EXPECT_EQ(listener.handle_read_ready(1ms), 0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), ETIMEDOUT);
    EXPECT_EQ(listener.handle_write_ready(1ms), 0);

    int accept_conn = 0;
    if (listener.get_optval(SOL_SOCKET, SO_ACCEPTCONN, accept_conn) == 0) {
        EXPECT_NE(accept_conn, 0);
    }

    qb::io::socket raw_socket(static_cast<::socket_type>(listener));
    EXPECT_TRUE(raw_socket.is_open());
    EXPECT_EQ(raw_socket.native_handle(), listener.native_handle());
    EXPECT_EQ(listener.release_handle(), raw_socket.native_handle());
    raw_socket.close();

    // set_keepalive must actually take effect — read SO_KEEPALIVE back rather
    // than only smoke-checking the call's return value.
    qb::io::socket keepalive_socket;
    ASSERT_TRUE(keepalive_socket.open(AF_INET, SOCK_STREAM, 0));
    EXPECT_LE(keepalive_socket.set_keepalive(1, 1, 1, 1), 0);
    int keepalive_flag = 0;
    ASSERT_EQ(keepalive_socket.get_optval(SOL_SOCKET, SO_KEEPALIVE, keepalive_flag), 0);
    EXPECT_NE(keepalive_flag, 0) << "set_keepalive(1, ...) did not enable SO_KEEPALIVE";
    EXPECT_GE(qb::io::socket::tcp_rtt(keepalive_socket.native_handle()), 0u);
    qb::io::socket::init_ws32_lib();
}

TEST(TCPSocket, LowLevelNonBlockingAndTimeoutFailuresAreRestored) {
    qb::io::socket closed;
    EXPECT_EQ(qb::io::socket::set_nonblocking(closed.native_handle(), true), -1);
    EXPECT_EQ(closed.shutdown(QB_SD_BOTH), -1); // QB_SD_BOTH is qb's portable alias (==SHUT_RDWR on POSIX)

    // A timed connect leaves the socket BLOCKING, and test_nonblocking() says so even when the socket was
    // non-blocking before: on Windows it answers from a cache the static helpers used to bypass, so it kept
    // saying "non-blocking" (Huly QB-318). POSIX reads the real mode -- the same assertions are its control.
    // The answer is 1 or 0 (-1: the mode cannot be read): POSIX returned the raw O_NONBLOCK bit, 2048 on
    // Linux (Huly QB-1003).
    qb::io::socket client;
    ASSERT_TRUE(client.open(AF_INET, SOCK_STREAM, 0));
    ASSERT_EQ(client.set_nonblocking(true), 0);
    ASSERT_EQ(client.test_nonblocking(), 1);
    EXPECT_EQ(client.connect_n(qb::io::endpoint().as_in("127.0.0.1", 9), 1ms), -1);
    EXPECT_EQ(client.test_nonblocking(), 0);

    // An untimed connect leaves the socket NON-BLOCKING (its connect is in progress, or refused).
    qb::io::socket untimed;
    ASSERT_TRUE(untimed.open(AF_INET, SOCK_STREAM, 0));
    ASSERT_EQ(untimed.test_nonblocking(), 0);
    (void) untimed.connect_n(qb::io::endpoint().as_in("127.0.0.1", 9));
    EXPECT_EQ(untimed.test_nonblocking(), 1);

    // The static form reads a raw descriptor. POSIX asks fcntl(). Winsock has no getter, and the
    // zero-length recv() the Windows form probed with BLOCKS on a blocking socket with nothing to read,
    // answers 0 in both modes when data is pending, and read WSAEWOULDBLOCK -- the one unambiguous
    // answer, non-blocking -- as "blocking" (Huly QB-1003). It answers -1 there now: the member, which
    // tracks the mode its own calls set, is the Windows question.
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    qb::io::tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.local_endpoint().port()), qb::io::SocketStatus::Done);
    ASSERT_EQ(peer.set_nonblocking(true), 0);
    EXPECT_EQ(peer.test_nonblocking(), 1) << "the member answers on every platform";
#ifdef _WIN32
    EXPECT_EQ(qb::io::socket::test_nonblocking(peer.native_handle()), -1) << "a connected non-blocking socket with nothing to read";
#else
    EXPECT_EQ(qb::io::socket::test_nonblocking(peer.native_handle()), 1);
    ASSERT_EQ(peer.set_nonblocking(false), 0);
    EXPECT_EQ(qb::io::socket::test_nonblocking(peer.native_handle()), 0);
#endif

    qb::io::socket udp(AF_INET, SOCK_DGRAM, 0);
    ASSERT_TRUE(udp.is_open());
    ASSERT_EQ(udp.bind("127.0.0.1", 0), 0);
    const int disconnect_result = udp.disconnect();
    EXPECT_TRUE(disconnect_result == 0 || disconnect_result == -1)
        << "unexpected UDP disconnect result=" << disconnect_result << " errno=" << qb::io::socket::get_last_errno();
}

TEST(TCPSocket, StaticHelpersAndErrorClassifiers) {
    EXPECT_TRUE(qb::io::socket::not_send_error(EWOULDBLOCK));
    EXPECT_TRUE(qb::io::socket::not_send_error(EAGAIN));
    EXPECT_TRUE(qb::io::socket::not_send_error(EINTR));
    EXPECT_TRUE(qb::io::socket::not_send_error(ENOBUFS));
    EXPECT_FALSE(qb::io::socket::not_send_error(ECONNRESET));

    EXPECT_TRUE(qb::io::socket::not_recv_error(EWOULDBLOCK));
    EXPECT_TRUE(qb::io::socket::not_recv_error(EAGAIN));
    EXPECT_TRUE(qb::io::socket::not_recv_error(EINTR));
    EXPECT_FALSE(qb::io::socket::not_recv_error(ECONNRESET));

    EXPECT_NE(qb::io::socket::strerror(EINVAL), nullptr);
    EXPECT_NE(qb::io::socket::gai_strerror(EAI_NONAME), nullptr);

    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(qb::io::socket::get_last_errno(), 0);
}

// ===========================================================================
// COVERAGE ADDITIONS (system/sys__socket.cpp)
// ===========================================================================

// The static, non-blocking `connect_n(socket_type, endpoint)` overload (no
// timeout, no wait): it flips the fd to non-blocking and issues a single
// connect(), returning whatever the kernel reports (0 on the immediate loopback
// success, or in-progress). Distinct from both the timed connect_n and the
// instance disconnect() path below.
TEST(TCPSocket, StaticNonBlockingConnectNReachesLoopback) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::socket client;
    ASSERT_TRUE(client.open(AF_INET, SOCK_STREAM, 0));
    const qb::io::endpoint ep("127.0.0.1", port);

    // Static fd-based overload: connect_n(socket_type, endpoint).
    const int ret = qb::io::socket::connect_n(client.native_handle(), ep);
    const int err = qb::io::socket::get_last_errno();
    EXPECT_TRUE(ret == 0 || err == EINPROGRESS || qb::io::socket::not_send_error(err))
        << "unexpected static connect_n(s, ep) result=" << ret << " errno=" << err;
    EXPECT_TRUE(client.is_open());
    client.close();
}

// disconnect(): the instance disconnect() (and its static counterpart) issue a
// connect() to an AF_UNSPEC address, which on a connected datagram/stream socket
// dissolves the association. Drive both the instance and static forms over a UDP
// socket bound to loopback (a connectionless dissolve is well-defined).
TEST(TCPSocket, LowLevelDisconnectDissolvesAssociation) {
    qb::io::socket peer(AF_INET, SOCK_DGRAM, 0);
    ASSERT_TRUE(peer.is_open());
    ASSERT_EQ(peer.bind("127.0.0.1", 0), 0);
    const auto peer_port = peer.local_endpoint().port();
    ASSERT_NE(peer_port, 0);

    qb::io::socket sender(AF_INET, SOCK_DGRAM, 0);
    ASSERT_TRUE(sender.is_open());
    ASSERT_EQ(sender.connect(qb::io::endpoint("127.0.0.1", peer_port)), 0);

    // Instance disconnect(): connect(AF_UNSPEC) on a connected UDP socket.
    const int instance_result = sender.disconnect();
    EXPECT_TRUE(instance_result == 0 || instance_result == -1) << "unexpected instance disconnect result=" << instance_result;

    // Static disconnect(socket_type): same dissolve via the fd-based entry point.
    qb::io::socket sender2(AF_INET, SOCK_DGRAM, 0);
    ASSERT_TRUE(sender2.is_open());
    ASSERT_EQ(sender2.connect(qb::io::endpoint("127.0.0.1", peer_port)), 0);
    const int static_result = qb::io::socket::disconnect(sender2.native_handle());
    EXPECT_TRUE(static_result == 0 || static_result == -1) << "unexpected static disconnect result=" << static_result;
}

// send_n / recv_n must traverse their EWOULDBLOCK retry loop, not merely a single
// syscall. Push a payload larger than a single socket buffer so the sender's
// non-blocking send() returns short / would-block at least once (driving the
// handle_write_ready() continue branch), while the receiver pulls the whole thing
// back through recv_n()'s handle_read_ready() retry branch. Verifies the full
// payload survives the round-trip.
TEST(TCPSocket, LowLevelSendNRecvNTraverseWouldBlockRetryLoop) {
    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("127.0.0.1", 0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    // A payload comfortably larger than typical loopback socket buffers, so the
    // non-blocking sender cannot flush it in one shot and must wait on writability.
    constexpr int     payload_size = 4 * 1024 * 1024;
    std::vector<char> payload(payload_size);
    for (int i = 0; i < payload_size; ++i) {
        payload[static_cast<std::size_t>(i)] = static_cast<char>(i & 0xFF);
    }

    std::thread server_thread([&] {
        qb::io::socket accepted;
        ASSERT_TRUE(wait_acceptable_within(listener.native_handle())) << "no client connected within the accept budget";
        accepted = listener.accept().release_handle();
        ASSERT_TRUE(accepted.is_open());
        const int sent = accepted.send_n(payload.data(), payload_size, 30s);
        EXPECT_EQ(sent, payload_size) << "send_n did not flush the full payload through the retry loop";
    });

    const thread_joiner server_joiner{server_thread};

    qb::io::socket client;
    ASSERT_EQ(client.pconnect("127.0.0.1", port), 0);

    std::vector<char> received(payload_size, 0);
    const int         got = client.recv_n(received.data(), payload_size, 30s);
    EXPECT_EQ(got, payload_size) << "recv_n did not drain the full payload through the retry loop";
    EXPECT_EQ(received, payload) << "payload corrupted across the send_n/recv_n round-trip";

    server_thread.join();
    client.close();
}

// The timed connect_n(socket_type, endpoint, timeout) failure legs: connecting to
// a routable-but-closed loopback port resolves quickly to a connection refused,
// driving the SO_ERROR readback branch (so_error != 0) rather than a select()
// timeout. The companion `connect_n` to a black-hole (discard) port with a tiny
// timeout drives the select()-times-out leg.
TEST(TCPSocket, TimedConnectNSurfacesRefusedAndTimeoutFailures) {
    // 1) Connection refused: connect_n to a reserved loopback port nobody listens on --
    //    a port bound, read and released is another process's as soon as it asks. The
    //    kernel refuses promptly, surfacing via the SO_ERROR readback (so_error != 0)
    //    branch of connect_n.
    constexpr unsigned short dead_port = 1;

    qb::io::socket refused_client;
    ASSERT_TRUE(refused_client.open(AF_INET, SOCK_STREAM, 0));
    const int refused_ret = qb::io::socket::connect_n(refused_client.native_handle(), qb::io::endpoint("127.0.0.1", dead_port), 30s);
    EXPECT_EQ(refused_ret, -1) << "connect_n to a closed loopback port must fail";
    refused_client.close();

    // 2) Select timeout: connect_n to a non-routable address with a sub-millisecond
    //    deadline so select() returns 0 (timeout) before the SYN can resolve. The
    //    documented non-routable test sink 192.0.2.1 (TEST-NET-1, RFC 5737) black-
    //    holes the SYN; a 1ns budget guarantees the select()<=0 timeout branch.
    qb::io::socket timeout_client;
    ASSERT_TRUE(timeout_client.open(AF_INET, SOCK_STREAM, 0));
    const int timeout_ret = qb::io::socket::connect_n(timeout_client.native_handle(), qb::io::endpoint("192.0.2.1", 9), qb::duration(1));
    EXPECT_EQ(timeout_ret, -1) << "connect_n to a black-holed address with a 1ns budget must time out";
    timeout_client.close();
}

// xpconnect / xpconnect_n IPv6 leg: dual-stack name resolution that yields an
// AF_INET6 endpoint drives the `case AF_INET6` arm of the resolve_i switch. Bind
// an IPv6 listener and connect by the literal `::1` host string, which resolves
// (only) to AF_INET6 and therefore exercises the v6 branch of both helpers.
TEST(TCPSocket, CrossStackXpConnectReachesIPv6LoopbackServer) {
    if (!ipv6_loopback_available()) {
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    }

    constexpr int expected_connections = 2;

    qb::io::socket listener;
    ASSERT_EQ(listener.pserve("::1", 0), 0);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread         server_thread([&] { accept_low_level_connections(listener, expected_connections); });
    const thread_joiner server_joiner{server_thread};

    qb::io::socket xp_client;
    EXPECT_EQ(xp_client.xpconnect("::1", port), 0) << "xpconnect could not reach the ::1 loopback server";
    xp_client.close();

    qb::io::socket xp_timeout_client;
    EXPECT_EQ(xp_timeout_client.xpconnect_n("::1", port, 30s), 0) << "xpconnect_n could not reach the ::1 loopback server";
    xp_timeout_client.close();

    server_thread.join();
}

// ===========================================================================
// Typed tcp::socket edge branches in source/io/src/tcp/socket.cpp: the read/write
// len>INT_MAX clamp and the URI dispatch fallthrough for an unknown address family.
// No peer required — an invalid fd rejects the read/write immediately (EBADF is
// returned before the buffer is touched), and the fallthrough returns before any
// socket operation.
// ===========================================================================

TEST(TCPSocket, ReadWriteClampAndUnknownAddressFamilyUriFallthrough) {
    // read()/write() clamp a len beyond INT_MAX before calling recv()/send(); on a
    // closed descriptor the syscall then fails cleanly with -1 (the buffer is never
    // accessed, so the oversized len is safe under the sanitizers).
    qb::io::tcp::socket closed;
    char                buffer[8] = {};
    const std::size_t   oversize  = static_cast<std::size_t>(std::numeric_limits<int>::max()) + 1;
    EXPECT_EQ(closed.read(buffer, oversize), -1);
    EXPECT_EQ(closed.write(buffer, oversize), -1);

    // A URI whose address family is neither AF_INET/AF_INET6/AF_UNIX falls through the
    // switch to the -1 error return in bind()/connect()/connect(timeout)/n_connect().
    const qb::io::uri unknown_af("", AF_UNSPEC);
    {
        qb::io::tcp::socket sock;
        EXPECT_EQ(sock.bind(unknown_af), -1);
    }
    {
        qb::io::tcp::socket sock;
        EXPECT_EQ(sock.connect(unknown_af), -1);
    }
    {
        qb::io::tcp::socket sock;
        EXPECT_EQ(sock.connect(unknown_af, 1s), -1);
    }
    {
        qb::io::tcp::socket sock;
        EXPECT_EQ(sock.n_connect(unknown_af), -1);
    }
}
