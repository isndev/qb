/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/connect-fallback.cpp
 * @brief A connect falls back through a list of addresses (Huly QB-164), asynchronously and blocking.
 *
 * Every case is hermetic: the addresses are given, not resolved -- a closed loopback port (nothing listens
 * on it: refused), a loopback listener, and on Linux an address that drops SYNs (a listener whose accept
 * queue is full). What is pinned:
 *  - the async connector, callback and coroutine forms, tries the next address when one is refused, and
 *    delivers exactly one failure when every address refuses; an empty list fails;
 *  - an address that does not answer gives way within its share of the deadline
 *    (`tcp::connect_attempt_budget`), not at the deadline;
 *  - a socket handed over OPEN gets the first address only; one handed over not open falls back;
 *  - TLS: the fallback is the TCP connect's, and a TLS failure on an address that answered is final;
 *  - the blocking `tcp::socket::connect(endpoints)` (and its TLS twin) run the same fallback;
 *  - `connect_attempt_budget` shares the time the way it says.
 */

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#include "../../shared/ssl_fixtures.h"
#endif

#include "../../shared/coroutine_test_support.h"

using namespace std::chrono_literals;
using qb::io::endpoint;

// A named namespace: these helpers are handed to coroutine-spawning framework templates
// (qb/scripts/check-coro-fixture-linkage.py).
namespace connect_fallback_test {

/// A loopback port nothing listens on: bound once to learn a free port, then closed.
[[nodiscard]] std::uint16_t
closed_port() {
    qb::io::tcp::listener probe;
    if (probe.listen_v4(0, "127.0.0.1") != 0)
        return 0;
    const auto port = probe.local_endpoint().port();
    probe.disconnect();
    probe.close();
    return port;
}

[[nodiscard]] endpoint
loopback(std::uint16_t port) {
    return endpoint().as_in("127.0.0.1", port);
}

/// A plain loopback listener: the kernel completes the TCP handshake into its backlog, no accept needed.
struct PlainServer {
    qb::io::tcp::listener lst;
    std::uint16_t         port = 0;
    PlainServer() {
        if (lst.listen_v4(0, "127.0.0.1") == 0)
            port = lst.local_endpoint().port();
    }
};

class ConnectFallback : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }
    void
    TearDown() override {
        if (qb::io::async::listener::current.has_coro_scheduler()) {
            qb::io::async::run_for(5ms);
            qb::io::async::listener::current.reset_coro_scheduler();
        }
        qb::io::async::listener::current.clear();
    }
};

/// Wake a thread blocked in `accept()` on `port`: a shutdown of the listener does so on Linux and not on
/// Windows, a connection does everywhere.
void
wake_accept(std::uint16_t port) {
    qb::io::tcp::socket waker;
    (void) waker.connect(loopback(port), 1s);
}

} // namespace connect_fallback_test

using connect_fallback_test::closed_port;
using connect_fallback_test::ConnectFallback;
using connect_fallback_test::loopback;
using connect_fallback_test::PlainServer;

// ---------------------------------------------------------------------------
// The attempt budget
// ---------------------------------------------------------------------------

TEST(ConnectAttemptBudget, SharesTheTimeLeftWithATwoSecondFloor) {
    using qb::io::tcp::connect_attempt_budget;
    EXPECT_EQ(connect_attempt_budget(6s, 2), qb::duration{3s}) << "an equal share";
    EXPECT_EQ(connect_attempt_budget(3s, 2), qb::duration{2s}) << "never under two seconds";
    EXPECT_EQ(connect_attempt_budget(1s, 3), qb::duration{1s}) << "never over what is left";
    EXPECT_EQ(connect_attempt_budget(5s, 1), qb::duration{5s}) << "the last address gets all of it";
    EXPECT_EQ(connect_attempt_budget(0s, 3), qb::duration::zero());
    EXPECT_EQ(connect_attempt_budget(-1s, 2), qb::duration::zero());
}

// ---------------------------------------------------------------------------
// Asynchronous: the connector
// ---------------------------------------------------------------------------

TEST_F(ConnectFallback, TheConnectorFallsBackPastARefusedAddress) {
    PlainServer server;
    const auto  refused = closed_port();
    ASSERT_NE(server.port, 0);
    ASSERT_NE(refused, 0);

    std::optional<qb::io::tcp::socket> got;
    std::atomic<bool>                  done{false};
    qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        got  = co_await qb::io::async::tcp::connect(std::vector<endpoint>{loopback(refused), loopback(server.port)}, "", 5s);
        done = true;
    });
    ASSERT_TRUE(qb::io::test::pump_until([&] { return done.load(); }, 10s)) << "the connect never completed";
    ASSERT_TRUE(got.has_value()) << "the connector did not fall back to the listening address";
    EXPECT_EQ(got->peer_endpoint().port(), server.port);
}

TEST_F(ConnectFallback, EveryAddressRefusedIsOneFailure) {
    const auto a = closed_port();
    const auto b = closed_port();
    ASSERT_NE(a, 0);
    ASSERT_NE(b, 0);
    int  calls = 0;
    bool open  = true;
    qb::io::async::tcp::connect<qb::io::tcp::socket>(
        std::vector<endpoint>{loopback(a), loopback(b)}, "",
        [&](qb::io::tcp::socket &&s) {
            ++calls;
            open = s.is_open();
        },
        5s);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return calls > 0; }, 10s)) << "no completion";
    EXPECT_FALSE(qb::io::test::pump_until([&] { return calls > 1; }, 50ms));
    EXPECT_EQ(calls, 1) << "the failure was delivered more than once";
    EXPECT_FALSE(open);
}

TEST_F(ConnectFallback, AnEmptyListFails) {
    int  calls = 0;
    bool open  = true;
    qb::io::async::tcp::connect<qb::io::tcp::socket>(std::vector<endpoint>{}, "", [&](qb::io::tcp::socket &&s) {
        ++calls;
        open = s.is_open();
    });
    ASSERT_TRUE(qb::io::test::pump_until([&] { return calls > 0; })) << "no completion";
    EXPECT_EQ(calls, 1);
    EXPECT_FALSE(open);
}

TEST_F(ConnectFallback, ASocketHandedOverOpenGetsTheFirstAddressOnly) {
    PlainServer server;
    const auto  refused = closed_port();
    ASSERT_NE(server.port, 0);
    ASSERT_NE(refused, 0);

    // Handed over OPEN: its descriptor may carry options a fresh one would not -- one attempt.
    {
        qb::io::tcp::socket opened;
        ASSERT_EQ(opened.init(AF_INET), 0);
        int  calls = 0;
        bool open  = true;
        qb::io::async::tcp::connect(
            std::move(opened), std::vector<endpoint>{loopback(refused), loopback(server.port)}, "",
            [&](qb::io::tcp::socket &&s) {
                ++calls;
                open = s.is_open();
            },
            5s);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return calls > 0; }, 10s)) << "no completion";
        EXPECT_FALSE(open) << "a socket handed over open was replaced to reach the second address";
    }
    // Handed over NOT open -- what a socket built from a TLS Context is until it connects: it falls back.
    {
        qb::io::tcp::socket fresh;
        int                 calls = 0;
        std::uint16_t       peer  = 0;
        qb::io::async::tcp::connect(
            std::move(fresh), std::vector<endpoint>{loopback(refused), loopback(server.port)}, "",
            [&](qb::io::tcp::socket &&s) {
                ++calls;
                if (s.is_open())
                    peer = s.peer_endpoint().port();
            },
            5s);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return calls > 0; }, 10s)) << "no completion";
        EXPECT_EQ(peer, server.port) << "a socket handed over not open did not fall back";
    }
}

TEST_F(ConnectFallback, AnAddressThatDoesNotAnswerGivesWayWithinItsShare) {
    // A listener whose accept queue is full: Linux (and the BSDs) then DROP an incoming SYN -- the address
    // neither refuses nor answers, and only the attempt's share of the deadline moves the connect on.
    PlainServer silent;
    ASSERT_NE(silent.port, 0);
    ASSERT_EQ(::listen(silent.lst.native_handle(), 0), 0);
    qb::io::tcp::socket filler;
    ASSERT_EQ(filler.connect(loopback(silent.port)), 0) << "the first connection fills the queue";

    // Is the address really silent here? A probe that connects means this system answers instead
    // (Windows completes the handshake into a minimum backlog): the share has nothing to prove.
    qb::io::tcp::socket probe;
    const int           pr = probe.connect(loopback(silent.port), 300ms);
    probe.disconnect();
    if (pr == 0)
        GTEST_SKIP() << "this system accepts past a full queue: no address here drops SYNs";

    PlainServer server;
    ASSERT_NE(server.port, 0);
    std::optional<qb::io::tcp::socket> got;
    std::atomic<bool>                  done{false};
    const auto                         t0 = std::chrono::steady_clock::now();
    qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        got  = co_await qb::io::async::tcp::connect(std::vector<endpoint>{loopback(silent.port), loopback(server.port)}, "", 6s);
        done = true;
    });
    ASSERT_TRUE(qb::io::test::pump_until([&] { return done.load(); }, 10s)) << "the connect never completed";
    const auto took = std::chrono::steady_clock::now() - t0;
    ASSERT_TRUE(got.has_value()) << "the connect waited out the whole deadline on the silent address";
    EXPECT_EQ(got->peer_endpoint().port(), server.port);
    EXPECT_LT(took, 5s) << "the silent address did not give way within its share (3 s of 6)";
}

// ---------------------------------------------------------------------------
// Blocking: tcp::socket::connect(endpoints)
// ---------------------------------------------------------------------------

TEST(ConnectFallbackBlocking, TheBlockingConnectFallsBackPastARefusedAddress) {
    PlainServer server;
    const auto  refused = closed_port();
    ASSERT_NE(server.port, 0);
    ASSERT_NE(refused, 0);
    {
        qb::io::tcp::socket s;
        ASSERT_EQ(s.connect(std::vector<endpoint>{loopback(refused), loopback(server.port)}), 0);
        EXPECT_EQ(s.peer_endpoint().port(), server.port);
    }
    {
        qb::io::tcp::socket s;
        ASSERT_EQ(s.connect(std::vector<endpoint>{loopback(refused), loopback(server.port)}, 5s), 0) << "the timed form";
        EXPECT_EQ(s.peer_endpoint().port(), server.port);
    }
    {
        qb::io::tcp::socket s;
        ASSERT_EQ(s.init(AF_INET), 0);
        EXPECT_NE(s.connect(std::vector<endpoint>{loopback(refused), loopback(server.port)}), 0)
            << "a socket open before the call was replaced to reach the second address";
    }
    {
        qb::io::tcp::socket s;
        EXPECT_NE(s.connect(std::vector<endpoint>{}), 0);
    }
}

#ifdef QB_HAS_SSL
// ---------------------------------------------------------------------------
// TLS: the fallback is the TCP connect's; a TLS failure is final
// ---------------------------------------------------------------------------

namespace connect_fallback_test {

std::filesystem::path
fixture(const char *name) {
    return std::filesystem::path(__FILE__).parent_path().parent_path() / "resources" / "ssl" / name;
}

/// A TLS loopback server on a thread: accepts up to `n` connections and drives each handshake.
struct TlsServer {
    qb::io::tcp::ssl::listener        lst;
    std::uint16_t                     port = 0;
    std::atomic<int>                  accepted{0};
    std::atomic<bool>                 stop{false};
    qb::io::test::teardown_rendezvous rendezvous;
    std::thread                       thread;

    explicit TlsServer(int n, std::chrono::milliseconds handshake_delay = 0ms) {
        lst.init(qb::io::ssl::create_server_context(TLS_server_method(), fixture("cert.pem"), fixture("key.pem")));
        if (lst.listen_v4(0, "127.0.0.1") != 0)
            return;
        port   = lst.local_endpoint().port();
        thread = std::thread([this, n, handshake_delay] {
            for (int i = 0; i < n && !stop.load(); ++i) {
                qb::io::tcp::ssl::socket s;
                if (lst.accept(s) != 0 || stop.load())
                    continue;
                ++accepted;
                std::this_thread::sleep_for(handshake_delay); // the TCP connect is up; the TLS handshake waits
                const auto deadline = std::chrono::steady_clock::now() + 3s;
                while (!s.handshake_complete() && std::chrono::steady_clock::now() < deadline && s.handshake_status() >= 0)
                    std::this_thread::sleep_for(1ms);
                (void) rendezvous.wait_client();
            }
            rendezvous.server_done();
        });
    }
    ~TlsServer() {
        stop = true;
        rendezvous.release_all();
        if (thread.joinable() && port != 0)
            wake_accept(port);
        lst.disconnect();
        if (thread.joinable())
            thread.join();
    }
};

/// Accepts one connection and closes it at once: the TCP connect succeeds, the TLS handshake fails.
struct ClosingServer {
    qb::io::tcp::listener lst;
    std::uint16_t         port = 0;
    std::thread           thread;
    ClosingServer() {
        if (lst.listen_v4(0, "127.0.0.1") != 0)
            return;
        port   = lst.local_endpoint().port();
        thread = std::thread([this] {
            qb::io::tcp::socket s;
            if (lst.accept(s) == 0)
                s.disconnect();
        });
    }
    ~ClosingServer() {
        if (thread.joinable() && port != 0)
            wake_accept(port);
        lst.disconnect();
        if (thread.joinable())
            thread.join();
    }
};

/// Accepts one connection, reads the client's first TLS bytes, then RESETS it -- SO_LINGER 0 and no shutdown, so a
/// reset and no FIN: the TCP connect succeeded and the reset lands in the middle of the handshake, deterministically.
struct ResettingServer {
    qb::io::tcp::listener lst;
    std::uint16_t         port = 0;
    std::thread           thread;
    std::atomic<bool>     hello_read{false};
    ResettingServer() {
        if (lst.listen_v4(0, "127.0.0.1") != 0)
            return;
        port   = lst.local_endpoint().port();
        thread = std::thread([this] {
            qb::io::tcp::socket s;
            if (lst.accept(s) != 0)
                return;
            char       buf[512];
            const auto until = std::chrono::steady_clock::now() + 5s;
            while (!hello_read && std::chrono::steady_clock::now() < until) {
                if (s.read(buf, sizeof(buf)) > 0)
                    hello_read = true;
                else
                    std::this_thread::sleep_for(1ms);
            }
            const ::linger hard{1, 0};
            (void) s.set_optval(SOL_SOCKET, SO_LINGER, hard);
            s.close(QB_SD_NONE);
        });
    }
    ~ResettingServer() {
        if (thread.joinable() && port != 0)
            wake_accept(port);
        lst.disconnect();
        if (thread.joinable())
            thread.join();
    }
};

} // namespace connect_fallback_test

using connect_fallback_test::ClosingServer;
using connect_fallback_test::ResettingServer;
using connect_fallback_test::TlsServer;

TEST_F(ConnectFallback, TheTlsConnectorFallsBackPastARefusedAddress) {
    TlsServer  server(1);
    const auto refused = closed_port();
    ASSERT_NE(server.port, 0);
    ASSERT_NE(refused, 0);

    std::optional<qb::io::tcp::ssl::socket> got;
    std::atomic<bool>                       done{false};
    qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        got  = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(std::vector<endpoint>{loopback(refused), loopback(server.port)},
                                                                             "localhost", 5s, /*verify_peer*/ false);
        done = true;
    });
    ASSERT_TRUE(qb::io::test::pump_until([&] { return done.load(); }, 10s)) << "the connect never completed";
    ASSERT_TRUE(got.has_value()) << "the TLS connector did not fall back to the listening address";
    EXPECT_TRUE(got->handshake_complete());
    server.rendezvous.client_done();
    EXPECT_TRUE(server.rendezvous.wait_server());
}

TEST_F(ConnectFallback, ATlsFailureOnAnAddressThatAnsweredIsFinal) {
    ClosingServer first;
    TlsServer     second(1);
    ASSERT_NE(first.port, 0);
    ASSERT_NE(second.port, 0);

    std::optional<qb::io::tcp::ssl::socket> got;
    std::atomic<bool>                       done{false};
    qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        got  = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(std::vector<endpoint>{loopback(first.port), loopback(second.port)},
                                                                             "localhost", 5s, /*verify_peer*/ false);
        done = true;
    });
    ASSERT_TRUE(qb::io::test::pump_until([&] { return done.load(); }, 10s)) << "the connect never completed";
    EXPECT_FALSE(got.has_value()) << "a TLS failure was taken as a reason to try the next address";
    EXPECT_EQ(second.accepted.load(), 0) << "the second address was tried after a TLS failure";
}

// The same rule when the peer RESETS the connection during the handshake. The connector read SO_ERROR on every event,
// handshake events included, so the reset read as a failed TCP connect and the next address was tried -- what the
// case above did on a CI runner whenever the closing server's reset beat the client's read (Huly QB-164). Whether the
// reset reaches SO_ERROR or the TLS read first is a race, lost about one time in three on Linux: the case runs it
// twenty times, which a connector that reads SO_ERROR past the TCP connect fails with near certainty.
TEST_F(ConnectFallback, AResetDuringTheTlsHandshakeIsFinal) {
    for (int round = 0; round < 20; ++round) {
        SCOPED_TRACE("round " + std::to_string(round));
        ResettingServer first;
        TlsServer       second(1);
        ASSERT_NE(first.port, 0);
        ASSERT_NE(second.port, 0);

        std::optional<qb::io::tcp::ssl::socket> got;
        std::atomic<bool>                       done{false};
        qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
            got = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(
                std::vector<endpoint>{loopback(first.port), loopback(second.port)}, "localhost", 5s, /*verify_peer*/ false);
            done = true;
        });
        ASSERT_TRUE(qb::io::test::pump_until([&] { return done.load(); }, 10s)) << "the connect never completed";
        EXPECT_TRUE(first.hello_read.load()) << "the first server never read the client's hello: the reset did not land mid-handshake";
        ASSERT_FALSE(got.has_value()) << "a reset during the TLS handshake was taken as a failed TCP connect";
        ASSERT_EQ(second.accepted.load(), 0) << "the second address was tried after a reset during the handshake";
    }
}

TEST_F(ConnectFallback, ATlsHandshakeLongerThanTheShareIsNotCutShort) {
    // The TCP connect is up at once; the server then holds the handshake 4 s -- longer than the attempt's
    // share (3 s of 6). Past the TCP connect nothing moves to the next address: the connect completes on
    // the FIRST one, within the deadline.
    TlsServer slow(1, 4000ms);
    TlsServer fast(1);
    ASSERT_NE(slow.port, 0);
    ASSERT_NE(fast.port, 0);

    std::optional<qb::io::tcp::ssl::socket> got;
    std::atomic<bool>                       done{false};
    qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        got  = co_await qb::io::async::tcp::connect<qb::io::transport::stcp>(std::vector<endpoint>{loopback(slow.port), loopback(fast.port)},
                                                                             "localhost", 6s, /*verify_peer*/ false);
        done = true;
    });
    ASSERT_TRUE(qb::io::test::pump_until([&] { return done.load(); }, 10s)) << "the connect never completed";
    ASSERT_TRUE(got.has_value()) << "the handshake was cut short";
    EXPECT_EQ(got->peer_endpoint().port(), slow.port) << "an attempt's share moved a connect that was past TCP";
    EXPECT_EQ(fast.accepted.load(), 0);
    slow.rendezvous.client_done();
    EXPECT_TRUE(slow.rendezvous.wait_server());
}

TEST(ConnectFallbackBlocking, TheBlockingTlsConnectFallsBackPastARefusedAddress) {
    TlsServer  server(1);
    const auto refused = closed_port();
    ASSERT_NE(server.port, 0);
    ASSERT_NE(refused, 0);
    qb::io::tcp::ssl::socket s;
    s.set_insecure();
    ASSERT_EQ(s.connect(std::vector<endpoint>{loopback(refused), loopback(server.port)}, "localhost"), 0);
    EXPECT_TRUE(s.handshake_complete());
    server.rendezvous.client_done();
    EXPECT_TRUE(server.rendezvous.wait_server());
}
#endif // QB_HAS_SSL

// ---------------------------------------------------------------------------
// A -1 with an error of its own (Huly QB-1284): an open socket's family refusal, the connector's step, the deadline
// ---------------------------------------------------------------------------

namespace connect_fallback_test {

/// What the thread's last error may hold before a connect: nothing, a would-block -- what a loop's thread usually holds
/// after its last read --, another connection's reset, another wait's deadline.
constexpr int planted_errors[] = {0, EAGAIN, ECONNRESET, ETIMEDOUT};

[[nodiscard]] endpoint
loopback_v6(std::uint16_t port) {
    return endpoint().as_in("::1", port);
}

[[nodiscard]] char const *
backend_name() {
    char const *const name = std::getenv("QB_EV_BACKEND");
    return name != nullptr ? name : "(the default)";
}

/// A socket open in AF_INET, bound to the loopback -- its family known on every system: Windows' getsockname() of an
/// open socket that is not bound fails, and the family then reads as no mismatch (Huly QB-310) --, or not bound where
/// POSIX reads the family of a socket that is only open.
template <typename Socket>
void
open_in_af_inet(Socket &s, bool bound) {
    auto &raw = static_cast<qb::io::tcp::socket &>(s);
    ASSERT_EQ(raw.init(AF_INET), 0);
    if (bound) {
        ASSERT_EQ(raw.bind(loopback(0)), 0);
    }
}

[[nodiscard]] std::vector<bool>
bound_shapes() {
#ifdef _WIN32
    return {true};
#else
    return {true, false};
#endif
}

/// What a failed connect handed its completion: the typed form's code, and the thread's error the completion read.
struct Told {
    int             calls = 0;
    bool            open  = true;
    std::error_code code;
    int             slot = -1;
};

/// A socket whose connect step returns -1 and sets no error -- what no call of qb's does, and a socket type of one's
/// own may: the connector reads the step's own error, and tells a value of its own for none.
struct SilentRefusalSocket : qb::io::tcp::socket {
    using qb::io::tcp::socket::socket;
    int
    n_connect(endpoint const &) noexcept {
        return -1;
    }
    int
    n_connect(qb::io::uri const &) noexcept {
        return -1;
    }
};

} // namespace connect_fallback_test

using connect_fallback_test::backend_name;
using connect_fallback_test::bound_shapes;
using connect_fallback_test::loopback_v6;
using connect_fallback_test::open_in_af_inet;
using connect_fallback_test::planted_errors;
using connect_fallback_test::SilentRefusalSocket;
using connect_fallback_test::Told;

/**
 * @test An open socket's family refusal tells EAFNOSUPPORT, whatever the thread held
 * @brief Huly QB-1284: `tcp_open_family_refuses()` answered -1 and set nothing -- its getsockname() succeeded --, so the
 *        blocking, timed and non-blocking connects and the bind of a socket open in another family told 0, a would-block
 *        or another connection's reset. A family refused is now EAFNOSUPPORT, as `connect(uri)` tells it.
 */
TEST(ConnectFallbackBlocking, AnOpenSocketsFamilyRefusalTellsEafnosupportWhateverTheThreadHeld) {
    PlainServer server;
    ASSERT_NE(server.port, 0);
    for (const bool bound : bound_shapes()) {
        for (const int before : planted_errors) {
            SCOPED_TRACE(::testing::Message() << (bound ? "bound" : "open, not bound") << ", the thread's error before " << before);
            const auto refused = [&](char const *what, auto &&call) {
                qb::io::tcp::socket s;
                open_in_af_inet(s, bound);
                qb::io::socket::set_last_errno(before);
                const int ret   = call(s);
                const int error = qb::io::socket::get_last_errno();
                EXPECT_EQ(ret, -1) << what;
                EXPECT_EQ(error, EAFNOSUPPORT) << what << ": the refusal told what the thread held, not its own error";
            };
            refused("connect(endpoint)", [&](qb::io::tcp::socket &s) { return s.connect(loopback_v6(server.port)); });
            refused("connect(endpoint, deadline)", [&](qb::io::tcp::socket &s) { return s.connect(loopback_v6(server.port), 2s); });
            refused("n_connect(endpoint)", [&](qb::io::tcp::socket &s) { return s.n_connect(loopback_v6(server.port)); });
            if (!bound)
                refused("bind(endpoint)", [&](qb::io::tcp::socket &s) { return s.bind(loopback_v6(0)); });
        }
    }
}

/**
 * @test The connector tells an open socket's family refusal at once, typed, whatever the thread held
 * @brief Huly QB-1284: the connector read the thread's error after a -1 with none of its own: 0 delivered an EMPTY code,
 *        a would-block armed a watcher on a socket no connect was made on -- the deadline told after it --, another
 *        connection's reset was told as this connect's. The step's own -1 decides now, with the error the step set.
 */
TEST_F(ConnectFallback, TheConnectorTellsAnOpenSocketsFamilyRefusalAtOnceWhateverTheThreadHeld) {
    PlainServer server;
    ASSERT_NE(server.port, 0);
    for (const bool typed : {true, false}) {
        for (const int before : planted_errors) {
            SCOPED_TRACE(::testing::Message() << "backend " << backend_name() << ", " << (typed ? "typed" : "one-argument")
                                              << " completion, the thread's error before " << before);
            qb::io::tcp::socket s;
            open_in_af_inet(s, true);
            auto       told = std::make_shared<Told>();
            const auto t0   = std::chrono::steady_clock::now();
            qb::io::socket::set_last_errno(before);
            if (typed)
                qb::io::async::tcp::connect(
                    std::move(s), std::vector<endpoint>{loopback_v6(server.port)}, "",
                    [told](qb::io::tcp::socket &&got, std::error_code const &code) {
                        told->slot = qb::io::socket::get_last_errno();
                        ++told->calls;
                        told->open = got.is_open();
                        told->code = code;
                    },
                    3s);
            else
                qb::io::async::tcp::connect(
                    std::move(s), std::vector<endpoint>{loopback_v6(server.port)}, "",
                    [told](qb::io::tcp::socket &&got) {
                        told->slot = qb::io::socket::get_last_errno();
                        ++told->calls;
                        told->open = got.is_open();
                    },
                    3s);
            ASSERT_TRUE(qb::io::test::pump_until([&] { return told->calls > 0; }, 6s)) << "no completion";
            const auto took = std::chrono::steady_clock::now() - t0;
            EXPECT_EQ(told->calls, 1);
            EXPECT_FALSE(told->open) << "a socket no connect was made on was handed over connected";
            EXPECT_LT(took, 1s) << "the connector watched a socket no connect was made on: told at its deadline";
            EXPECT_EQ(told->slot, EAFNOSUPPORT) << "the thread's error in the completion";
            if (typed) {
                EXPECT_EQ(told->code, std::error_code(EAFNOSUPPORT, std::system_category())) << told->code.message();
            }
        }
    }
}

/**
 * @test A connect step's -1 that set no error is told ECONNABORTED at once, never the thread's error nor an empty code
 * @brief Huly QB-1284: a socket type whose step sets none -- no call of qb's, a type of one's own --: the thread's
 *        error is cleared before the step, and a failure with none is told the connector's own ECONNABORTED.
 */
TEST_F(ConnectFallback, AConnectStepThatSetsNoErrorIsToldEconnabortedAtOnce) {
    for (const int before : planted_errors) {
        SCOPED_TRACE(::testing::Message() << "backend " << backend_name() << ", the thread's error before " << before);
        auto       told = std::make_shared<Told>();
        const auto t0   = std::chrono::steady_clock::now();
        qb::io::socket::set_last_errno(before);
        qb::io::async::tcp::connect(
            SilentRefusalSocket{}, std::vector<endpoint>{loopback(1)}, "",
            [told](SilentRefusalSocket &&got, std::error_code const &code) {
                told->slot = qb::io::socket::get_last_errno();
                ++told->calls;
                told->open = got.is_open();
                told->code = code;
            },
            3s);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return told->calls > 0; }, 6s)) << "no completion";
        EXPECT_LT(std::chrono::steady_clock::now() - t0, 1s) << "a step that failed was watched until the deadline";
        EXPECT_FALSE(told->open);
        EXPECT_EQ(told->code, std::error_code(ECONNABORTED, std::system_category())) << "an empty code is no failure: " << told->code.message();
        EXPECT_EQ(told->slot, ECONNABORTED);
    }
}

/**
 * @test An awaited connect an open socket's family refuses resumes empty, with EAFNOSUPPORT in error()
 * @brief Huly QB-1284: `co_await connect_with_socket(...)` resumed with an empty optional AND an empty `error()` -- a
 *        log of `message()` wrote nothing -- or another connection's reset.
 */
TEST_F(ConnectFallback, AnAwaitedConnectAnOpenSocketsFamilyRefusesTellsEafnosupport) {
    PlainServer server;
    ASSERT_NE(server.port, 0);
    for (const int before : planted_errors) {
        SCOPED_TRACE(::testing::Message() << "backend " << backend_name() << ", the thread's error before " << before);
        qb::io::tcp::socket open_v4;
        open_in_af_inet(open_v4, true);
        bool            done = false, engaged = true;
        std::error_code error;
        qb::io::socket::set_last_errno(before);
        qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
            auto op =
                qb::io::async::tcp::connect_with_socket(std::move(open_v4), qb::io::uri{"tcp://[::1]:" + std::to_string(server.port)}, 3s);
            auto socket = co_await op;
            engaged     = socket.has_value();
            error       = op.error();
            done        = true;
        });
        ASSERT_TRUE(qb::io::test::pump_until([&] { return done; }, 6s)) << "the awaited connect never resumed";
        EXPECT_FALSE(engaged);
        EXPECT_EQ(error, std::error_code(EAFNOSUPPORT, std::system_category())) << error.message();
    }
}

/**
 * @test A blocking connect whose deadline elapses tells ETIMEDOUT, whatever the thread held
 * @brief Huly QB-1284: the timed connect restores the wait's own error after `set_nonblocking()`, which clears the last
 *        error on Windows -- a deadline that elapsed told 0 there. The address whose connect outlives the deadline: a
 *        listener whose accept queue is full, where the system drops an incoming SYN (Linux); where a full queue
 *        accepts, a CLOSED loopback port where the system answers its reset by sending the SYN again (Windows, for
 *        about two seconds: measured, WSAETIMEDOUT at 300 ms); where it refuses that port at once too (macOS), none.
 */
TEST(ConnectFallbackBlocking, ABlockingConnectWhoseDeadlineElapsesTellsEtimedout) {
    PlainServer silent; // a listener whose accept queue is full: Linux and the BSDs drop an incoming SYN
    ASSERT_NE(silent.port, 0);
    ASSERT_EQ(::listen(silent.lst.native_handle(), 0), 0);
    qb::io::tcp::socket filler;
    ASSERT_EQ(filler.connect(loopback(silent.port)), 0) << "the first connection fills the queue";
    qb::io::tcp::socket probe;
    const int           pr   = probe.connect(loopback(silent.port), 300ms);
    std::uint16_t       port = silent.port;
    probe.disconnect();
    if (pr == 0) { // a full queue accepts: a port nobody listens on
        std::uint16_t closed = 0;
        {
            PlainServer gone;
            closed = gone.port;
        } // listened, then closed -- free until the connects: the entry runs alone (serial), nothing else is handed it
        ASSERT_NE(closed, 0);
        qb::io::tcp::socket again;
        const auto          t0     = std::chrono::steady_clock::now();
        const int           cr     = again.connect(loopback(closed), 300ms);
        const auto          waited = std::chrono::steady_clock::now() - t0;
        const int           ce     = qb::io::socket::get_last_errno();
        again.disconnect();
        // The port is judged by the wait -- its deadline elapsed --, never by the error this case asserts: a connect
        // that told the wrong error would make that probe skip the case instead of failing it.
        if (cr == 0 || waited < 250ms)
            GTEST_SKIP() << "this system accepts past a full queue and answers a closed port at once (error " << ce << ", after "
                         << std::chrono::duration_cast<std::chrono::milliseconds>(waited).count()
                         << " ms): no address here lets a deadline elapse";
        port = closed;
    }
    for (const int before : planted_errors) {
        SCOPED_TRACE(::testing::Message() << "the thread's error before " << before << ", port " << (port == silent.port ? "full" : "closed"));
        qb::io::tcp::socket s;
        qb::io::socket::set_last_errno(before);
        EXPECT_EQ(s.connect(loopback(port), 300ms), -1);
        EXPECT_EQ(qb::io::socket::get_last_errno(), ETIMEDOUT);
    }
}

#ifdef QB_HAS_SSL
/**
 * @test The TLS socket's connects told an open socket's family refusal EAFNOSUPPORT, no TLS session minted
 * @brief Huly QB-1284: the TLS gates read the thread's error after the TCP connect's -1: a would-block passed the gate,
 *        an SSL object was minted on a socket no connect was made on, and the stale value was set again.
 */
TEST(ConnectFallbackBlocking, TheTlsSocketsConnectsTellAnOpenSocketsFamilyRefusalEafnosupport) {
    PlainServer server;
    ASSERT_NE(server.port, 0);
    for (const bool bound : bound_shapes()) {
        for (const int before : planted_errors) {
            SCOPED_TRACE(::testing::Message() << (bound ? "bound" : "open, not bound") << ", the thread's error before " << before);
            const auto refused = [&](char const *what, auto &&call) {
                qb::io::tcp::ssl::socket s;
                s.set_insecure();
                open_in_af_inet(s, bound);
                qb::io::socket::set_last_errno(before);
                const int ret   = call(s);
                const int error = qb::io::socket::get_last_errno();
                EXPECT_EQ(ret, -1) << what;
                EXPECT_EQ(error, EAFNOSUPPORT) << what;
                EXPECT_EQ(s.ssl_handle(), nullptr) << what << ": a TLS session was minted on a socket no connect was made on";
            };
            refused("connect(endpoint, host)", [&](qb::io::tcp::ssl::socket &s) { return s.connect(loopback_v6(server.port), "localhost"); });
            refused("connect(endpoint, host, deadline)",
                    [&](qb::io::tcp::ssl::socket &s) { return s.connect(loopback_v6(server.port), "localhost", 2s); });
            refused("n_connect(endpoint, host)",
                    [&](qb::io::tcp::ssl::socket &s) { return s.n_connect(loopback_v6(server.port), "localhost"); });
        }
    }
}

/**
 * @test The TLS connector and its awaiter tell an open socket's family refusal at once, EAFNOSUPPORT
 * @brief Huly QB-1284: the TLS twin of the plain connector's case -- and of the awaiter's, `connect_with_socket<stcp>`.
 */
TEST_F(ConnectFallback, TheTlsConnectorTellsAnOpenSocketsFamilyRefusalAtOnce) {
    PlainServer server;
    ASSERT_NE(server.port, 0);
    for (const int before : planted_errors) {
        SCOPED_TRACE(::testing::Message() << "backend " << backend_name() << ", the thread's error before " << before);
        qb::io::tcp::ssl::socket s;
        s.set_insecure();
        open_in_af_inet(s, true);
        auto       told = std::make_shared<Told>();
        const auto t0   = std::chrono::steady_clock::now();
        qb::io::socket::set_last_errno(before);
        qb::io::async::tcp::connect(
            std::move(s), std::vector<endpoint>{loopback_v6(server.port)}, "localhost",
            [told](qb::io::tcp::ssl::socket &&got, std::error_code const &code) {
                told->slot = qb::io::socket::get_last_errno();
                ++told->calls;
                told->open = got.is_open();
                told->code = code;
            },
            3s, /*verify_peer*/ false);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return told->calls > 0; }, 6s)) << "no completion";
        EXPECT_LT(std::chrono::steady_clock::now() - t0, 1s) << "told at the deadline";
        EXPECT_FALSE(told->open);
        EXPECT_EQ(told->code, std::error_code(EAFNOSUPPORT, std::system_category())) << told->code.message();
        EXPECT_EQ(told->slot, EAFNOSUPPORT);

        qb::io::tcp::ssl::socket open_v4;
        open_v4.set_insecure();
        open_in_af_inet(open_v4, true);
        bool            done = false, engaged = true;
        std::error_code error;
        qb::io::socket::set_last_errno(before);
        qb::io::async::listener::current.coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
            auto op = qb::io::async::tcp::connect_with_socket<qb::io::transport::stcp>(
                std::move(open_v4), qb::io::uri{"tcp://[::1]:" + std::to_string(server.port)}, 3s);
            auto socket = co_await op;
            engaged     = socket.has_value();
            error       = op.error();
            done        = true;
        });
        ASSERT_TRUE(qb::io::test::pump_until([&] { return done; }, 6s)) << "the awaited connect never resumed";
        EXPECT_FALSE(engaged);
        EXPECT_EQ(error, std::error_code(EAFNOSUPPORT, std::system_category())) << error.message();
    }
}
#endif // QB_HAS_SSL
