/**
 * @file system/tcp/connector-async.cpp
 * @brief Successful `qb::io::async::tcp::connect` over loopback — fresh and moved-in sockets.
 *
 * The async connector (`qb::io::async::tcp::connect`, qb/io/async/tcp/connector.h) drives a
 * non-blocking connect to completion on the in-process libev loop and hands the caller an OPEN,
 * usable socket via the completion callback. These are SYSTEM tests (network): a real loopback
 * server thread accepts and echoes one byte so the connected socket is proven end-to-end usable.
 *
 * Contracts proven (the connector's happy path — its failure/timeout semantics live in
 * system/async/async-connect-timeout.cpp and are not duplicated here):
 *   - the default overload connects a FRESH socket; the callback receives an open socket that can
 *     write a byte and read the server's echo back;
 *   - the move-in overload (`connect(std::move(existing), …)`) reuses a caller-provided socket and is
 *     equally usable end-to-end;
 *   - the completion callback is delivered from the loop (the caller pumps it), never synchronously.
 *
 * Restructured from the dissolved system/test-async-io.cpp (ConnectorSucceedsWithFreshAndExistingSocket
 * — and the success-half framing of the connector group). Ports are ephemeral via the shared
 * `qb::io::test::reserve_free_tcp_port`-style loopback (here a local listener bound to `:0`); the
 * hand-rolled poll loops become `qb::io::test::pump_until`. No file-local main().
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

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <vector>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/tcp/acceptor.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/accept.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/loopback_fixture.h"

using namespace qb::io;
using namespace std::chrono_literals;
using qb::io::test::accept_within;
using qb::io::test::pump_until;
using qb::io::test::read_some_within;
using qb::io::test::reserve_free_tcp_port;
using qb::io::test::reset_async_context;

namespace {

class ConnectorAsyncTest : public ::testing::Test {
protected:
    void
    SetUp() override {
        reset_async_context();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
};

// Accept `count` connections, echo one byte on each, then disconnect. Runs on a
// dedicated thread so the calling thread can pump the connector's loop.
//
// Both waits are bounded, and both have to be: the caller `join()`s this thread
// unconditionally after its own EXPECTs, which are non-fatal. So a connect that
// never lands (the connector regressed) would park the accept forever, and a
// client that holds the delivered fd open without writing (the self-hold leak the
// first test in this file guards) would park the read forever — in either case the
// caller's assertion has already been recorded and is then never printed, because
// the binary never exits. Bounding them here is what lets those EXPECTs be read.
void
echo_one_byte_server(qb::io::tcp::listener &listener, int count) {
    for (int i = 0; i < count; ++i) {
        qb::io::tcp::socket accepted;
        ASSERT_TRUE(accept_within(listener, accepted)) << "connect #" << i << " never reached the echo server";
        char marker = 0;
        ASSERT_EQ(read_some_within(accepted, &marker, sizeof(marker)), 1) << "echo server never received the client's marker byte";
        ASSERT_EQ(accepted.write(&marker, sizeof(marker)), 1);
        accepted.disconnect();
    }
}

// A minimal raw acceptor driving the `qb::io::transport::accept` transport
// directly (the same _Prot base that `use<>::tcp::server` builds on, but without
// the io_handler/session layer on top). It listens on an ephemeral loopback port,
// and on each accepted connection records the fd and bumps a counter. Its sole
// purpose is to exercise the accept-transport's accept→getAccepted→flush hand-off
// and its `close()` path from a SYSTEM test, deterministically over loopback.
struct RawAcceptorServer : qb::io::async::tcp::acceptor<RawAcceptorServer, qb::io::transport::accept> {
    std::atomic<int> *accepted_count = nullptr;
    // The portable descriptor type, not `int`: on Windows a native handle is a SOCKET
    // (UINT_PTR, 64-bit and unsigned), so storing it in an `int` truncates it and turns the
    // sentinel comparison below into a sign test that means nothing there.
    ::socket_type last_handle = qb::io::invalid_socket;

    void
    on(qb::io::tcp::socket &&accepted) {
        last_handle = accepted.native_handle();
        if (accepted_count)
            accepted_count->fetch_add(1);
        accepted.disconnect();
    }
};

} // namespace

// =============================================================================
// Tearing down the event loop while a connect is still in flight must reclaim the
// connector (its self-held shared_ptr, the captured completion callback, and the
// half-open socket fd) instead of leaking it. Regression: the connector's io watcher
// had no teardown hook, so listener::clear() detached it without breaking the
// self-hold cycle. Verified by ASan/LSan in CI and a live-capture counter here.
// =============================================================================
TEST_F(ConnectorAsyncTest, ClearWhileConnectInFlightReclaimsConnector) {
    static std::atomic<long> live;
    live.store(0);
    struct Tracer {
        Tracer() {
            live.fetch_add(1);
        }
        Tracer(const Tracer &) {
            live.fetch_add(1);
        }
        Tracer(Tracer &&) noexcept {
            live.fetch_add(1);
        }
        ~Tracer() {
            live.fetch_sub(1);
        }
    };
    {
        Tracer probe;
        async::tcp::connect<qb::io::tcp::socket>(
            uri("tcp://240.0.0.1:9"),                                // non-routable: stays in flight
            [probe](qb::io::tcp::socket &&) { (void) probe; }, 60s); // long deadline: never completes here
    }
    for (int i = 0; i < 8; ++i)
        async::run(EVRUN_NOWAIT); // arm the io watcher + deadline

    if (live.load() == 0) {
        GTEST_SKIP() << "connect to 240.0.0.1 did not stay in flight on this host";
    }
    async::listener::current.clear(); // tear down mid-connect
    EXPECT_EQ(live.load(), 0) << "in-flight connector leaked at loop teardown";
}

// =============================================================================
// Connect deadline bounds a slow OS connect-failure (Windows TCP refused-latency)
//
// ROOT CAUSE (proven via a raw-Winsock probe, zero qb code): a non-blocking
// connect to a REFUSED loopback port on Windows takes ~2.0s for the OS itself to
// surface WSAECONNREFUSED — it's the Windows TCP SYN-retransmit / connect-retry
// policy, below qb/libev/wepoll entirely (Linux/macOS report the RST in <10ms).
// The framework cannot make the OS refuse faster, but its connect DEADLINE must
// bound the wait so a caller is never stuck for the OS's full refused-latency.
//
// This test pins exactly that guarantee: a short (300ms) deadline must deliver an
// empty socket WELL before the OS's ~2s refusal. On Linux the RST arrives first
// (deadline never needed); on Windows the deadline preempts the slow refusal. The
// assertion (< 1.5s) holds on every platform and proves the deadline — not the OS
// connect-retry — is what bounds the wait.
// =============================================================================
TEST_F(ConnectorAsyncTest, ConnectDeadlineBoundsSlowRefusedConnect) {
    const auto port = reserve_free_tcp_port();
    ASSERT_NE(port, 0);

    std::atomic<bool> done{false};
    bool              socket_open = true;
    int               callbacks   = 0;

    const auto start = std::chrono::steady_clock::now();
    async::tcp::connect<qb::io::tcp::socket>(
        uri{"tcp://127.0.0.1:" + std::to_string(port)},
        [&](qb::io::tcp::socket &&sock) {
            ++callbacks;
            socket_open = sock.is_open();
            done        = true;
        },
        300ms); // short deadline — must win against the OS's ~2s refused-latency

    EXPECT_TRUE(pump_until([&] { return done.load(); }, 5s)) << "connect never completed";
    const auto elapsed = std::chrono::steady_clock::now() - start;

    EXPECT_EQ(callbacks, 1) << "exactly one completion callback";
    EXPECT_FALSE(socket_open) << "a refused/deadlined connect must hand back a closed socket";
    EXPECT_LT(elapsed, 1500ms) << "the connect deadline must bound the wait below the OS connect-failure latency "
                                  "(took "
                               << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << "ms)";
}

// =============================================================================
// Fresh-socket connect: open + usable end-to-end
// =============================================================================

TEST_F(ConnectorAsyncTest, FreshSocketConnectsAndEchoesByte) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread server([&] { echo_one_byte_server(listener, 1); });

    std::atomic<bool> done{false};
    bool              connected = false;
    bool              echoed    = false;

    async::tcp::connect<qb::io::tcp::socket>(
        uri{"tcp://127.0.0.1:" + std::to_string(port)},
        [&](qb::io::tcp::socket &&sock) {
            connected = sock.is_open();
            if (sock.is_open()) {
                ASSERT_EQ(sock.write("a", 1), 1);
                char reply = 0;
                // Bounded, and this is the site where it matters most: the completion
                // callback runs on the MAIN thread, from inside the `pump_until` below.
                // A blocking read here parks the one thread that would otherwise get to
                // evaluate that pump's deadline, so the bound cannot fire at all and the
                // wedge is total — worse than the same blocking read on a worker thread,
                // which at least leaves the main thread free to report.
                echoed = (read_some_within(sock, &reply, sizeof(reply)) == 1) && (reply == 'a');
                sock.disconnect();
            }
            done = true;
        },
        1s);

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "fresh-socket connect callback never delivered";
    EXPECT_TRUE(connected) << "fresh socket connect did not yield an open socket";
    EXPECT_TRUE(echoed) << "connected fresh socket did not round-trip the echo byte";

    server.join();
}

// =============================================================================
// Move-in connect: a caller-provided socket is reused + usable end-to-end
// =============================================================================

TEST_F(ConnectorAsyncTest, MovedInSocketConnectsAndEchoesByte) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread server([&] { echo_one_byte_server(listener, 1); });

    std::atomic<bool>   done{false};
    bool                connected = false;
    bool                echoed    = false;
    qb::io::tcp::socket existing; // caller-provided, default-constructed

    async::tcp::connect<qb::io::tcp::socket>(
        std::move(existing), uri{"tcp://127.0.0.1:" + std::to_string(port)},
        [&](qb::io::tcp::socket &&sock) {
            connected = sock.is_open();
            if (sock.is_open()) {
                ASSERT_EQ(sock.write("b", 1), 1);
                char reply = 0;
                // Bounded — see FreshSocketConnectsAndEchoesByte: this runs on the main
                // thread inside pump_until, so a blocking read disables the pump's own bound.
                echoed = (read_some_within(sock, &reply, sizeof(reply)) == 1) && (reply == 'b');
                sock.disconnect();
            }
            done = true;
        },
        1s);

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "moved-in-socket connect callback never delivered";
    EXPECT_TRUE(connected) << "moved-in socket connect did not yield an open socket";
    EXPECT_TRUE(echoed) << "connected moved-in socket did not round-trip the echo byte";

    server.join();
}

// =============================================================================
// Failure path: a connect to a port with no listener completes through the
// connector's failure machinery and hands the caller a CLOSED socket.
//
// The success cases above only walk `finalize_transport_connect()==done` and
// `deliver(std::move(socket_))`. This case drives the other tail of the
// connector: an unconnectable loopback target makes the non-blocking connect
// fail (synchronously as ECONNREFUSED, or asynchronously via the writable
// event with SO_ERROR set), which routes through `deliver_failure_deferred()`
// / the `on()` error branch and `deliver(Socket_{})`. The callback must still
// be delivered exactly once, from the loop, with a NON-open socket. No server
// thread is needed — the whole point is that nothing is listening.
//
// The target port is reserved via the shared loopback helper (bind :0, read
// the kernel assignment, close) so it is almost certainly unbound for the
// brief connect window — and on loopback a connect to an unbound port refuses
// immediately rather than hanging, keeping this deterministic under a bounded
// pump. A generous 2s timeout is supplied purely as a backstop; the refusal,
// not the deadline, is what completes the connect.
// =============================================================================

TEST_F(ConnectorAsyncTest, ConnectToUnlistenedPortDeliversClosedSocket) {
    const auto port = reserve_free_tcp_port();
    ASSERT_NE(port, 0);

    std::atomic<bool> done{false};
    bool              callback_socket_open = true; // must be flipped to false
    int               callbacks            = 0;

    async::tcp::connect<qb::io::tcp::socket>(
        uri{"tcp://127.0.0.1:" + std::to_string(port)},
        [&](qb::io::tcp::socket &&sock) {
            ++callbacks;
            callback_socket_open = sock.is_open();
            done                 = true;
        },
        2s);

    // The pump budget MUST exceed the connect deadline (2s). A refused connect is
    // normally detected promptly via RST, but on Windows the wepoll readiness for a
    // failed connect can occasionally be delayed, so the connector falls back to its
    // own 2s deadline to deliver the closed socket. With an equal 2s pump budget this
    // was a photo finish — pump_until could time out at ~2002ms in the same tick the
    // deadline callback fires (intermittent failure). Giving the pump headroom makes
    // the test observe the (guaranteed) delivery deterministically; the asserted
    // contract (one callback, closed socket) is unchanged.
    EXPECT_TRUE(pump_until([&] { return done.load(); }, 5s)) << "failed-connect callback never delivered";
    EXPECT_EQ(callbacks, 1) << "connector must deliver its completion callback exactly once";
    EXPECT_FALSE(callback_socket_open) << "a refused connect must hand back a closed socket";
}

// =============================================================================
// No-deadline connect: a `timeout == 0` connect drives the connector's no-deadline
// branch (`arm_deadline()` early-returns because `deadline_ <= 0`), while the EV_WRITE
// completion still delivers an open, usable socket. The success cases above all pass a
// positive timeout (so the deadline is armed); this one proves the zero-timeout path —
// the connector's documented "0 = wait indefinitely for writability" contract —
// completes purely on writability with no deadline timer in play.
// =============================================================================

TEST_F(ConnectorAsyncTest, FreshSocketConnectsWithoutDeadlineAndEchoesByte) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    ASSERT_NE(port, 0);

    std::thread server([&] { echo_one_byte_server(listener, 1); });

    std::atomic<bool> done{false};
    bool              connected = false;
    bool              echoed    = false;

    // No timeout argument -> qb::duration::zero() -> deadline_ == 0 -> arm_deadline()
    // takes its `deadline_ <= 0.` early return; only the EV_WRITE completion drives it.
    async::tcp::connect<qb::io::tcp::socket>(uri{"tcp://127.0.0.1:" + std::to_string(port)}, [&](qb::io::tcp::socket &&sock) {
        connected = sock.is_open();
        if (sock.is_open()) {
            ASSERT_EQ(sock.write("z", 1), 1);
            char reply = 0;
            // Bounded — see FreshSocketConnectsAndEchoesByte: this runs on the main
            // thread inside pump_until, so a blocking read disables the pump's own bound.
            echoed = (read_some_within(sock, &reply, sizeof(reply)) == 1) && (reply == 'z');
            sock.disconnect();
        }
        done = true;
    });

    EXPECT_TRUE(pump_until([&] { return done.load(); })) << "no-deadline connect callback never delivered";
    EXPECT_TRUE(connected) << "no-deadline connect did not yield an open socket";
    EXPECT_TRUE(echoed) << "no-deadline connected socket did not round-trip the echo byte";

    server.join();
}

// =============================================================================
// Accept transport (qb::io::transport::accept): the async acceptor's accept loop.
//
// A raw `acceptor<_, transport::accept>` listens on an ephemeral loopback port and
// auto-starts its accept watcher via `listen()`. A real client connects; the loop's
// readiness drives `transport::accept::read()` to the `SocketStatus::Done` branch,
// which returns the accepted fd, then the accept protocol's `onMessage()` moves the
// socket out via `getAccepted()` (and `flush()` releases its handle so the move owns
// it). We then explicitly close the listener through the accept transport's `close()`
// to cover the listener-teardown path. All bounded by pump_until — a stall fails loud.
// =============================================================================

TEST_F(ConnectorAsyncTest, AcceptTransportAcceptsClientAndClosesListener) {
    std::atomic<int>  accepted_count{0};
    RawAcceptorServer server;
    server.accepted_count = &accepted_count;

    // Public listen() must start the accept watcher on an ephemeral loopback port.
    ASSERT_TRUE(server.listen(qb::io::uri{"tcp://127.0.0.1:0"})) << "acceptor listen must bind and start";
    const auto port = server.transport().local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::tcp::socket client;
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), SocketStatus::Done);

    EXPECT_TRUE(pump_until([&] { return accepted_count.load() == 1; })) << "accept transport never accepted the loopback client";
    EXPECT_EQ(accepted_count.load(), 1);
    EXPECT_NE(server.last_handle, qb::io::invalid_socket) << "accepted socket should carry a valid native handle";

    client.disconnect();

    // Drive transport::accept::close() (listener teardown) explicitly through the
    // accept base, then confirm the listener is no longer accepting.
    static_cast<qb::io::transport::accept &>(server).close();
    EXPECT_FALSE(server.transport().is_open()) << "accept transport close() must shut the listening socket";
}

// ─────────── a connect that fails tells its own error ──────────────────────────────────────────────────────────

namespace {

/// What a plain connect's completion read: the thread's error before anything else, and whether the socket is open.
struct Told {
    bool called = false;
    bool open   = true;
    int  error  = -1;
};

auto
complete_into(Told &told) {
    return [&told](qb::io::tcp::socket &&socket) {
        told.error  = qb::io::socket::get_last_errno();
        told.called = true;
        told.open   = socket.is_open();
    };
}

std::string
spelled(int error) {
    return std::to_string(error) + " (" + std::error_code(error, std::system_category()).message() + ")";
}

// The awaiter is still neither copied nor moved (Huly QB-302): its two new members change nothing of that.
static_assert(!std::is_copy_constructible_v<qb::io::async::tcp::connect_awaiter<qb::io::tcp::socket>>
              && !std::is_move_constructible_v<qb::io::async::tcp::connect_awaiter<qb::io::tcp::socket>>);

} // namespace

// A connect that is refused hands its callback the refusal as the thread's error -- the connect's own, never what the
// connector's teardown or a deferred delivery left. No deadline: on Windows a refusal can take
// two seconds to come, and a deadline would answer first.
TEST_F(ConnectorAsyncTest, ARefusedConnectTellsItsCallbackTheRefusal) {
    const auto port = reserve_free_tcp_port();
    ASSERT_NE(port, 0);
    Told told;
    async::tcp::connect<qb::io::tcp::socket>(uri{"tcp://127.0.0.1:" + std::to_string(port)}, complete_into(told));
    ASSERT_TRUE(pump_until([&] { return told.called; }, 10s)) << "the refused connect never completed";
    std::cout << "[ CONNECT  ] refused: the thread's error " << spelled(told.error) << '\n';
    EXPECT_FALSE(told.open);
    EXPECT_EQ(told.error, ECONNREFUSED) << spelled(told.error);
}

// A connect to a URI whose host is empty reaches no address: the empty name is never looked up -- macOS answers "" with
// loopback --, though a listener waits on loopback on the port (Huly QB-1284: "tcp://:<port>" read the host ":<port>"
// until then, which no lookup resolves). The name is refused as one the resolver does not know, EAI_NONAME, and told
// by the connector's one rule (connector.h, run()): the thread's error is the resolver's when that is a system code --
// on Windows, where EAI_NONAME is WSAHOST_NOT_FOUND --, else EADDRNOTAVAIL, no address to try; the typed code is the
// resolver's answer (`resolve_endpoints()`): EAI_NONAME in `resolver_category()`, a system code on Windows.
TEST_F(ConnectorAsyncTest, AConnectToAnEmptyHostReachesNoAddress) {
#if defined(_WIN32)
    constexpr int thread_error = WSAHOST_NOT_FOUND;
    auto const    typed_error  = std::error_code(EAI_NONAME, std::system_category());
#else
    constexpr int thread_error = EADDRNOTAVAIL;
    auto const    typed_error  = std::error_code(EAI_NONAME, qb::io::resolver_category());
#endif
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = listener.local_endpoint().port();
    Told       told;
    async::tcp::connect<qb::io::tcp::socket>(uri{"tcp://:" + std::to_string(port)}, complete_into(told));
    ASSERT_TRUE(pump_until([&] { return told.called; }, 10s)) << "the connect never completed";
    EXPECT_FALSE(told.open) << "an empty host reached the loopback listener";
    EXPECT_EQ(told.error, thread_error) << spelled(told.error);

    bool            typed_called = false, typed_open = true;
    std::error_code typed;
    async::tcp::connect<qb::io::tcp::socket>(uri{"tcp://:" + std::to_string(port)},
                                             [&](qb::io::tcp::socket &&socket, std::error_code const &code) {
                                                 typed_called = true;
                                                 typed_open   = socket.is_open();
                                                 typed        = code;
                                             });
    ASSERT_TRUE(pump_until([&] { return typed_called; }, 10s)) << "the typed connect never completed";
    EXPECT_FALSE(typed_open) << "an empty host reached the loopback listener";
    EXPECT_EQ(typed, typed_error) << typed.category().name() << " " << typed.value() << " " << typed.message();
}

// The coroutine form: a refused connect resumes the `co_await` with an EMPTY optional, as documented, and the awaiter
// tells why -- `error()`, the system's refusal, `message()` empty (no TLS reason). Unnamed, the form compiles and is
// empty on failure as before.
TEST_F(ConnectorAsyncTest, ARefusedConnectIsToldByItsAwaiter) {
    const qb::io::test::coroutine_scope_cleanup cleanup;
    const auto                                  port = reserve_free_tcp_port();
    ASSERT_NE(port, 0);
    for (const bool named : {true, false}) {
        SCOPED_TRACE(named ? "a named awaiter" : "unnamed");
        bool            done = false, engaged = true;
        std::error_code error;
        std::string     message = "untouched";
        async::coro_scheduler().spawn([&]() -> async::task<void> {
            const uri remote{"tcp://127.0.0.1:" + std::to_string(port)};
            if (named) {
                auto op     = async::tcp::connect(remote);
                auto socket = co_await op;
                engaged     = socket.has_value();
                error       = op.error();
                message     = op.message();
            } else {
                auto socket = co_await async::tcp::connect(remote);
                engaged     = socket.has_value();
            }
            done = true;
        });
        ASSERT_TRUE(pump_until([&] { return done; }, 10s)) << "the awaited connect never resumed";
        EXPECT_FALSE(engaged) << "a refused connect resumed with a socket";
        if (named) {
            EXPECT_EQ(error, std::error_code(ECONNREFUSED, std::system_category())) << error.message();
            EXPECT_TRUE(message.empty()) << message;
        }
    }
}

#if !defined(_WIN32) // which answers ECONNREFUSED for a path nobody listens on too: the two errors would not differ
// Over several addresses, the error told is that of the attempt that ended the run: the last address's, when every
// address failed -- an AF_UNIX path nobody listens on (ENOENT) and a refused TCP port (ECONNREFUSED), in both orders.
TEST_F(ConnectorAsyncTest, AConnectOverSeveralAddressesIsToldTheErrorOfTheAttemptThatEndedIt) {
    const auto port = reserve_free_tcp_port();
    ASSERT_NE(port, 0);
    const std::string nobody = "/tmp/qb-cas-" + std::to_string(::getpid()) + ".sock";
    std::error_code   ignored;
    std::filesystem::remove(nobody, ignored);
    const qb::io::endpoint refused{"127.0.0.1", port};
    const qb::io::endpoint unix_path = qb::io::endpoint().as_un(nobody.c_str());
    for (const bool refused_last : {true, false}) {
        SCOPED_TRACE(refused_last ? "the AF_UNIX path, then the refused port" : "the refused port, then the AF_UNIX path");
        Told told;
        async::tcp::connect<qb::io::tcp::socket>(refused_last ? std::vector{unix_path, refused} : std::vector{refused, unix_path},
                                                 std::string{}, complete_into(told));
        ASSERT_TRUE(pump_until([&] { return told.called; }, 10s)) << "the connect never completed";
        std::cout << "[ CONNECT  ] " << (refused_last ? "path, refused: " : "refused, path: ") << spelled(told.error) << '\n';
        EXPECT_FALSE(told.open);
        EXPECT_EQ(told.error, refused_last ? ECONNREFUSED : ENOENT) << spelled(told.error);
    }
}
#endif
