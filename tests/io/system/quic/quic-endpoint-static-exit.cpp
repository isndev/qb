/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/quic/quic-endpoint-static-exit.cpp
 * @brief A QUIC endpoint closes without arming its timer -- so an endpoint with STATIC STORAGE, closed by its
 *        destructor after its thread's event loop, ends cleanly when the process exits (Huly QB-1246).
 *
 * `endpoint::close()` asks the backend to close, sends what that leaves to send, reports the connections it ends,
 * then stops its two watchers and closes its socket. A closed backend still has a deadline -- its closing period --
 * and the drain of its last packets armed the endpoint's timer for it, for the next line to stop: a start and a stop
 * of the same watcher, in the same call. In a running program nothing shows. But `exit()` destroys the main thread's
 * thread-locals -- `listener::current` among them -- before the objects with static storage: an endpoint a program
 * keeps there (an HTTP/3 client, a server) is closed by its destructor AFTER its thread's loop, and the timer it
 * started there was a write into the freed loop -- an abort (`free(): corrupted unsorted chunks`) or a segmentation
 * fault at exit in a Release build, a heap-use-after-free under AddressSanitizer. Stopping a watcher there is safe;
 * `close()` now holds its timer aside while the backend closes: its drains arm nothing.
 *
 * The cases after the loop each run in a CHILD process (a death test, re-executed): an `atexit` handler registered
 * before the endpoint is built is their judge (`static_exit_support.h`). The two in-process cases pin what the timer
 * held aside must not break: an endpoint that closes connects again and completes a handshake -- its timer is its
 * own again -- and a handler that closes and connects again from inside the close, whose `connect()` is refused (Huly
 * QB-1283), leaves the endpoint the two registrations it had and none behind it once destroyed.
 */

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>

#include "qb_test_private_member.h"
#include "../../shared/coroutine_test_support.h"
#include "../../shared/quic_test_doubles.h"
#include "../../shared/ssl_fixtures.h"
#include "../../shared/static_exit_support.h"

using namespace std::chrono_literals;

namespace quic_endpoint_static_exit_test {

using namespace qb::io::test::static_exit;
using qb::io::test::CallbackQuicServer;
using qb::io::test::ssl_resource_path;

using State = qb::io::async::quic::endpoint::state;

/// The server of a case in a child: on the heap, reachable to the end, never destroyed.
CallbackQuicServer *g_server = nullptr;

[[nodiscard]] qb::io::quic::tls_config
client_tls() {
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    return tls;
}

[[nodiscard]] std::string
listen_on(CallbackQuicServer &server) {
    if (!server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}))
        return {};
    return "quic://127.0.0.1:" + std::to_string(server.local_endpoint().port());
}

enum class state {
    never_connected,
    connecting, ///< connect() asked, no pass of the loop since
    connected,  ///< the handshake done, nothing sent
    closed,     ///< close() by the program, then `exit()`
};

[[noreturn]] void
run_endpoint(state const st, site const where) {
    std::atexit(judge);                                         // first: it runs after the destructor of `object`
    static_cast<void>(qb::io::async::listener::current.size()); // the thread's listener exists: the endpoint goes after it
    if (!qb::io::test::require_ssl_files())
        setup_failed("the TLS test certificate is missing");
    g_server              = new CallbackQuicServer;
    const std::string uri = listen_on(*g_server);
    if (uri.empty())
        setup_failed("the QUIC server did not start");
    static at_exit<qb::io::async::quic::endpoint> object;
    qb::io::async::quic::endpoint                &client = object.client;
    if (st != state::never_connected) {
        if (!client.connect(qb::io::uri{uri}, client_tls(), {"h3"}))
            setup_failed("connect() started nothing");
        if (st != state::connecting && !pump_until(nullptr, [&] {
                return g_server->current_state() == State::connected && client.current_state() == State::connected;
            }))
            setup_failed("the QUIC handshake did not complete");
        if (st == state::closed)
            client.close(0, "done");
    }
    leave(where);
}

class QuicEndpointStaticExitDeathTest : public in_a_child_from {};

TEST_P(QuicEndpointStaticExitDeathTest, NeverConnected) {
    EXPECT_EXIT(run_endpoint(state::never_connected, GetParam()), ::testing::ExitedWithCode(0), stderr_is(verdict(-1, 0, 0, 0, 0, 0, 0)));
}

// The endpoint's destructor closes a live connection after the loop: the backend's last packets leave, and no timer
// is started for its closing period.
TEST_P(QuicEndpointStaticExitDeathTest, Connected) {
    EXPECT_EXIT(run_endpoint(state::connected, GetParam()), ::testing::ExitedWithCode(0), stderr_is(verdict(-1, 0, 0, 0, 0, 0, 0)));
}

TEST_P(QuicEndpointStaticExitDeathTest, ClosedByTheProgram) {
    EXPECT_EXIT(run_endpoint(state::closed, GetParam()), ::testing::ExitedWithCode(0), stderr_is(verdict(-1, 0, 0, 0, 0, 0, 0)));
}

INSTANTIATE_TEST_SUITE_P(Exit, QuicEndpointStaticExitDeathTest, ::testing::Values(site::main, site::callback), site_name);

class QuicEndpointStaticExitOnceDeathTest : public in_a_child {};

TEST_F(QuicEndpointStaticExitOnceDeathTest, AHandshakeInFlight) {
    EXPECT_EXIT(run_endpoint(state::connecting, site::main), ::testing::ExitedWithCode(0), stderr_is(verdict(-1, 0, 0, 0, 0, 0, 0)));
}

// ---- A close its handler made, left to the timer (Huly QB-1284) ----------------------------------------------------

/// The tests' door to an endpoint's timer: its private member, read through qb_test_private_member.h's door.
struct endpoint_timer_event {
    using type = qb::io::async::event::timer *qb::io::async::quic::endpoint::*;
};

/// A client closed by the handler of its `connected`; a close it is told is the case's callback.
class ClosesFromItsHandler : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    qb::io::test::FakeQuicBackend *raw = nullptr;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        raw->close_like_native = true; // close() queues the client's own close
        this->close(0, "from the handler");
        raw->throw_on_next_event_drain = true; // the drain on the stack, which would tell it, fails
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        ++g.calls;
    }
};

/// Ends the child with the endpoint closed, its close untold and its timer armed to tell it: a second away, so that
/// no pass before the end reaches it.
[[noreturn]] void
run_a_close_left_to_the_timer(site const where) {
    std::atexit(judge);                                         // first: it runs after the destructor of `object`
    static_cast<void>(qb::io::async::listener::current.size()); // the thread's listener exists: the endpoint goes after it
    auto                                 backend = std::make_unique<qb::io::test::FakeQuicBackend>();
    auto *const                          raw     = backend.get();
    static at_exit<ClosesFromItsHandler> object{std::unique_ptr<qb::io::quic::backend>(std::move(backend))};
    ClosesFromItsHandler                &client = object.client;
    client.raw                                  = raw;
    if (!client.connect(qb::io::uri{"quic://127.0.0.1:4433"}))
        setup_failed("connect() started nothing");
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 0, 0, 0, "", {}});
    try {
        client.poll();
    } catch (std::runtime_error const &) {
        // the failed drain's, which goes on from the program's call
    }
    qb::io::async::event::timer *const timer = client.*qb::io::test::private_member<endpoint_timer_event>::pointer;
    for (int failures = 1; failures < 11; ++failures) { // the retries that fail too: the eleventh waits 1024 ms
        if (!timer || !timer->is_active())
            setup_failed("no retry is armed");
        timer->stop(); // its instant come at once, as the loop runs an expired timer -- once, whatever the clock says
        timer->feed_event(EV_TIMER);
        raw->throw_on_next_event_drain = true;
        ev_invoke_pending(timer->loop);
    }
    if (client.current_state() != State::closed || g.calls != 0 || raw->throw_on_next_event_drain || !timer->is_active())
        setup_failed("the close is not left to the timer");
    leave(where);
}

// The endpoint's destructor stops that timer after the loop, and starts none: it drains the backend once more, and what
// it takes there is told to nobody -- the class whose handler it was is gone.
TEST_P(QuicEndpointStaticExitDeathTest, ClosedByItsHandlerItsCloseLeftToTheTimer) {
    EXPECT_EXIT(run_a_close_left_to_the_timer(GetParam()), ::testing::ExitedWithCode(0), stderr_is(verdict(-1, 0, 0, 0, 0, 0, 0)));
}

/// Ends the child with a client connected over the double, whose drains of events fail from then on: its destructor closes
/// it, both drains of that close fail, and its closes are left to a timer it must not start -- the loop is gone.
[[noreturn]] void
run_a_close_whose_drains_fail_after_the_loop(site const where) {
    std::atexit(judge);                                         // first: it runs after the destructor of `object`
    static_cast<void>(qb::io::async::listener::current.size()); // the thread's listener exists: the endpoint goes after it
    auto                                          backend = std::make_unique<qb::io::test::FakeQuicBackend>();
    auto *const                                   raw     = backend.get();
    static at_exit<qb::io::async::quic::endpoint> object{std::unique_ptr<qb::io::quic::backend>(std::move(backend))};
    if (!object.client.connect(qb::io::uri{"quic://127.0.0.1:4433"}))
        setup_failed("connect() started nothing");
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 0, 0, 0, "", {}});
    object.client.poll();
    if (object.client.current_state() != State::connected)
        setup_failed("the client was not told connected");
    raw->close_like_native  = true;
    raw->event_drain_throws = 1000;
    leave(where);
}

TEST_P(QuicEndpointStaticExitDeathTest, ConnectedItsClosesDrainsFailing) {
    EXPECT_EXIT(run_a_close_whose_drains_fail_after_the_loop(GetParam()), ::testing::ExitedWithCode(0),
                stderr_is(verdict(-1, 0, 0, 0, 0, 0, 0)));
}

// ---- What the timer held aside must not break ----------------------------------------------------------------------

/// A client whose handler, told its connection ended, closes and connects again -- once, and from inside the close
/// that reports it. That connect() is refused, nothing registered: a start from under the endpoint's own close() waits
/// for that close to return (Huly QB-1283; before it, the connect() registered a timer the close released as it
/// resumed, and the close then ended what the handler started).
class ReconnectsFromItsClose : public qb::io::async::quic::endpoint {
public:
    std::string again;
    int         asked    = 0; ///< connect() calls made from inside a close
    int         accepted = 0; ///< ... that the endpoint accepted

protected:
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        if (!again.empty() && asked == 0) {
            ++asked;
            this->close(0, "from the handler");
            if (this->connect(qb::io::uri{again}, client_tls(), {"h3"}))
                ++accepted;
        }
    }
};

// ---- exit() from the endpoint's own handler (Huly QB-1284) ---------------------------------------------------------
//
// `exit()` destroys the objects with static storage -- and the calling thread's thread_locals -- under the handler's
// frames, which never resume: nothing reads the endpoint after its destruction, and the process exits with the status
// it asked for. Every shape of a small program: an endpoint that is a static, one on the heap that a static owns, a
// thread_local one, and the child a handler fork()s; over the backend double and the native backend. A refusal made at
// the destruction aborted them all (status 134, the atexit handlers skipped); the frames refuse only when control
// returns to them.

/// The line the case's atexit handler writes: registered before the endpoint is built, it runs after its destructor.
constexpr char exit_reached[] = "atexit: the end of exit() reached";

enum class backend_kind { the_double, native };
enum class storage { a_static, owned_by_a_static, a_thread_local, a_forked_child };

/// A client whose handler ends the process: `on(connected)` calls `exit(0)` -- or, for `a_forked_child`, fork()s and
/// the child exits from the handler while the parent waits for it, then ends with the child's status.
class ExitsFromItsHandler : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    bool fork_first = false;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        if (!fork_first)
            std::exit(0);
#ifndef _WIN32
        std::fflush(stderr);
        const pid_t child = ::fork();
        if (child == 0)
            std::exit(0); // the child: the endpoint it inherited is destroyed under this handler's frames
        int status = -1;
        if (child < 0 || ::waitpid(child, &status, 0) != child)
            setup_failed("fork() or waitpid() failed");
        std::fprintf(stderr, "the forked child ended: %s %d\n", WIFEXITED(status) ? "status" : "signal",
                     WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status));
        std::fflush(stderr);
        std::_Exit(WIFEXITED(status) ? WEXITSTATUS(status) : 1); // the parent: its own atexit handler is not the case's
#endif
    }
};

[[nodiscard]] std::unique_ptr<qb::io::quic::backend>
a_double(qb::io::test::FakeQuicBackend *&raw) {
    auto backend = std::make_unique<qb::io::test::FakeQuicBackend>();
    raw          = backend.get();
    return backend;
}

/// Connects `client` and runs the loop until its handler ends the process.
[[noreturn]] void
connect_until_its_handler_exits(ExitsFromItsHandler &client, backend_kind const kind, qb::io::test::FakeQuicBackend *const raw) {
    if (kind == backend_kind::the_double) {
        if (!client.connect(qb::io::uri{"quic://127.0.0.1:4433"}))
            setup_failed("connect() started nothing");
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 0, 0, 0, "", {}});
        client.poll();
    } else {
        if (!qb::io::test::require_ssl_files())
            setup_failed("the TLS test certificate is missing");
        g_server              = new CallbackQuicServer;
        const std::string uri = listen_on(*g_server);
        if (uri.empty())
            setup_failed("the QUIC server did not start");
        if (!client.connect(qb::io::uri{uri}, client_tls(), {"h3"}))
            setup_failed("connect() started nothing");
        pump_for(nullptr, std::chrono::seconds(10));
    }
    setup_failed("the handler was never told the connection");
}

[[noreturn]] void
exit_from_its_handler(backend_kind const kind, storage const where) {
    std::atexit([] {
        std::fprintf(stderr, "%s\n", exit_reached);
        std::fflush(stderr);
    });
    static_cast<void>(qb::io::async::listener::current.size()); // the thread's listener exists before the endpoint
    qb::io::test::FakeQuicBackend *raw  = nullptr;
    const auto                     make = [&]() -> std::unique_ptr<ExitsFromItsHandler> {
        auto made =
            kind == backend_kind::the_double ? std::make_unique<ExitsFromItsHandler>(a_double(raw)) : std::make_unique<ExitsFromItsHandler>();
        made->fork_first = where == storage::a_forked_child;
        return made;
    };
    switch (where) {
        case storage::a_static:
        case storage::a_forked_child: {
            static ExitsFromItsHandler object = [&] {
                if (kind == backend_kind::the_double)
                    return ExitsFromItsHandler{a_double(raw)};
                return ExitsFromItsHandler{};
            }();
            object.fork_first = where == storage::a_forked_child;
            connect_until_its_handler_exits(object, kind, raw);
        }
        case storage::owned_by_a_static: {
            static std::unique_ptr<ExitsFromItsHandler> owner;
            owner = make();
            connect_until_its_handler_exits(*owner, kind, raw);
        }
        case storage::a_thread_local: {
            thread_local std::unique_ptr<ExitsFromItsHandler> owner = make();
            connect_until_its_handler_exits(*owner, kind, raw);
        }
    }
    setup_failed("no storage");
}

/// The child's stderr: the atexit line reached, no refusal, no sanitizer report.
class exited_cleanly_matcher : public ::testing::MatcherInterface<std::string const &> {
public:
    bool
    MatchAndExplain(std::string const &err, ::testing::MatchResultListener *) const override {
        return err.find(exit_reached) != std::string::npos && err.find("qb: a QUIC endpoint was destroyed") == std::string::npos
               && err.find("Sanitizer") == std::string::npos && err.find("runtime error:") == std::string::npos;
    }
    void
    DescribeTo(std::ostream *os) const override {
        *os << "holds \"" << exit_reached << "\", no refusal and no sanitizer report";
    }
};

[[nodiscard]] ::testing::Matcher<std::string const &>
exited_cleanly() {
    return ::testing::MakeMatcher(new exited_cleanly_matcher);
}

class QuicEndpointExitFromItsHandlerDeathTest : public ::testing::TestWithParam<std::tuple<backend_kind, storage>> {
protected:
    void
    SetUp() override {
        GTEST_FLAG_SET(death_test_style, "threadsafe");
    }
};

[[nodiscard]] std::string
exit_case_name(::testing::TestParamInfo<std::tuple<backend_kind, storage>> const &info) {
    static constexpr char const *kinds[]  = {"TheDouble", "Native"};
    static constexpr char const *places[] = {"AStatic", "OwnedByAStatic", "AThreadLocal", "AForkedChild"};
    return std::string(places[static_cast<int>(std::get<1>(info.param))]) + "Over" + kinds[static_cast<int>(std::get<0>(info.param))];
}

} // namespace quic_endpoint_static_exit_test
template struct qb::io::test::private_member_door<quic_endpoint_static_exit_test::endpoint_timer_event,
                                                  &qb::io::async::quic::endpoint::_timer_event>;

using namespace quic_endpoint_static_exit_test;

/**
 * @test exit() from the endpoint's own handler exits with its status, the atexit handlers run
 * @brief Huly QB-1284: a static endpoint, a heap one a static owns, a thread_local one, a forked child's: destroyed by
 *        `exit()` under the handler's frames, which never resume -- status 0, no refusal, over the double and native.
 */
TEST_P(QuicEndpointExitFromItsHandlerDeathTest, ExitsWithItsStatus) {
#ifdef _WIN32
    if (std::get<1>(GetParam()) == storage::a_forked_child)
        GTEST_SKIP() << "no fork() on Windows";
#endif
    EXPECT_EXIT(exit_from_its_handler(std::get<0>(GetParam()), std::get<1>(GetParam())), ::testing::ExitedWithCode(0), exited_cleanly());
}

INSTANTIATE_TEST_SUITE_P(Exit, QuicEndpointExitFromItsHandlerDeathTest,
                         ::testing::Combine(::testing::Values(backend_kind::the_double, backend_kind::native),
                                            ::testing::Values(storage::a_static, storage::owned_by_a_static, storage::a_thread_local,
                                                              storage::a_forked_child)),
                         exit_case_name);

// close() puts the timer back: the endpoint connects again and its handshake -- which the timer drives when a packet
// is lost, and whose idle teardown is the timer's alone -- completes on the same registration.
TEST(QuicEndpointClose, AnEndpointThatClosedConnectsAgainOnItsOwnTimer) {
    ASSERT_TRUE(qb::io::test::require_ssl_files());
    CallbackQuicServer            server;
    qb::io::async::quic::endpoint client;
    const std::string             uri = listen_on(server);
    ASSERT_FALSE(uri.empty());
    const std::size_t registered_idle = qb::io::async::listener::current.size();
    for (int round = 0; round < 3; ++round) {
        ASSERT_TRUE(client.connect(qb::io::uri{uri}, client_tls(), {"h3"}));
        ASSERT_TRUE(pump_until(nullptr, [&] { return client.current_state() == State::connected && server.connected == round + 1; }))
            << "round " << round << ": the handshake did not complete";
        client.close(0, "again");
        EXPECT_EQ(client.current_state(), State::closed);
        ASSERT_TRUE(pump_until(nullptr, [&] { return server.closed == round + 1; })) << "round " << round << ": the server never saw the close";
    }
    // One io watcher and one timer for the client, registered at its first connect and kept: a close that lost its
    // timer would register another at every connect.
    EXPECT_EQ(qb::io::async::listener::current.size(), registered_idle + 2u);
}

// The close holds the endpoint's timer aside and gives it back as it returns, whatever its handlers did. A handler
// that closes and connects again from inside it is refused (Huly QB-1283): nothing registered, nothing left on the loop
// after the endpoint is destroyed -- and once the close returned, the endpoint connects again on its two registrations.
TEST(QuicEndpointClose, AHandlerThatConnectsAgainFromInsideTheCloseLeavesTheTwoRegistrations) {
    ASSERT_TRUE(qb::io::test::require_ssl_files());
    CallbackQuicServer server;
    const std::string  uri = listen_on(server);
    ASSERT_FALSE(uri.empty());
    const std::size_t registered_before = qb::io::async::listener::current.size();
    {
        ReconnectsFromItsClose client;
        ASSERT_TRUE(client.connect(qb::io::uri{uri}, client_tls(), {"h3"}));
        ASSERT_TRUE(pump_until(nullptr, [&] { return client.current_state() == State::connected && server.connected == 1; }));
        EXPECT_EQ(qb::io::async::listener::current.size(), registered_before + 2u);
        client.again = uri;
        client.close(0, "and again");
        ASSERT_EQ(client.asked, 1) << "the close reported no connection ended: the case is no witness";
        EXPECT_EQ(client.accepted, 0) << "a connect() from under the endpoint's own close() was accepted";
        EXPECT_EQ(qb::io::async::listener::current.size(), registered_before + 2u) << "the close left a second timer registered";
        EXPECT_EQ(client.current_state(), State::closed);
        ASSERT_TRUE(client.connect(qb::io::uri{uri}, client_tls(), {"h3"})) << "the close returned, and a connect() was refused";
        ASSERT_TRUE(pump_until(nullptr, [&] { return client.current_state() == State::connected && server.connected == 2; }));
        EXPECT_EQ(qb::io::async::listener::current.size(), registered_before + 2u) << "the connect after the close registered again";
    }
    EXPECT_EQ(qb::io::async::listener::current.size(), registered_before) << "a destroyed endpoint left a registration behind";
}
