/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/accept-goes-on.cpp
 * @brief What an acceptor does with the error of an accept(), plain and TLS, on each platform (Huly QB-1383).
 *
 *  - one connection's error -- its peer gave up before the accept, the network failed it --: the server goes on, and
 *    serves the next connection at once;
 *  - a want of descriptors or memory: the server goes on, rests between two accepts instead of asking at each pass of the
 *    loop, and serves the connection that waited once there is room, with no other one to wake it;
 *  - an error of the listening socket: the server ends, and tells that error;
 *  - what the program asks during that rest -- `pause_reading()`, `stop()`, `disconnect()`, the server's destruction --
 *    holds: the end of the rest undoes none of it.
 *
 * Most errors have no call that brings them about on demand: they come from this binary's own accept(), put before the
 * system's -- `accept4()` on Linux, `accept()` on the other POSIX systems, the import `__imp_accept` on Windows --, for the
 * case that asks and on its thread. The system's own answer is used where it gives one: a descriptor table filled and a
 * listening socket shut down on Linux, and on Windows a peer that resets a connection the listener has yet to answer
 * (`SO_CONDITIONAL_ACCEPT`, set in this binary's own listen()).
 */

#include <cerrno>
#include <memory>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/socket.h>
#ifdef QB_HAS_SSL
#include <openssl/ssl.h>
#endif

#if !defined(_WIN32)
#include <dlfcn.h>
#include <filesystem>
#include <iterator>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "../../shared/coroutine_test_support.h"

namespace accept_goes_on_test {

using qb::io::test::pump_until;

/// What this binary's accept() answers on this thread in place of the system's, while one lives.
struct planned_accepts {
    planned_accepts();
    planned_accepts(planned_accepts const &)            = delete;
    planned_accepts &operator=(planned_accepts const &) = delete;
    ~planned_accepts();
    int    error   = 0;     ///< the error an accept is answered; 0: the system's answer
    bool   taken   = false; ///< the connection has left the backlog when the error is told: it was that connection's
    int    told    = 0;     ///< how many accepts were answered that error
    double told_at = 0.;    ///< when the last of them was, on the loop's clock
    int    asked   = 0;     ///< how many accepts were made
    int    systems = 0;     ///< the last error the system itself answered one with; an empty backlog is none
};
constinit thread_local planned_accepts *plan = nullptr;
planned_accepts::planned_accepts() {
    plan = this;
}
planned_accepts::~planned_accepts() {
    plan = nullptr;
}

/// An accept(): the plan's answer, or the system's.
template <typename System>
socket_type
answered(System const &system) {
    if (plan == nullptr)
        return system();
    ++plan->asked;
    if (plan->error == 0) {
        socket_type const connection = system();
        if (connection == qb::io::invalid_socket)
            if (int const error = qb::io::socket::get_last_errno(); !qb::io::socket_no_error(error))
                plan->systems = error;
        return connection;
    }
    if (plan->taken) {
        socket_type const connection = system();
        if (connection == qb::io::invalid_socket)
            return connection; // none waited
        QB_CLOSESOCKET(connection);
    }
    ++plan->told;
    plan->told_at = ::ev_clock_now();
    qb::io::socket::set_last_errno(plan->error);
    return qb::io::invalid_socket;
}

/// A server that keeps how it ended; its sessions only have to exist.
template <template <typename, typename> typename Base, template <typename, typename> typename SessionBase>
struct serving {
    class Server;
    class Session : public SessionBase<Session, Server> {
    public:
        using Protocol = qb::protocol::text::command<Session>;
        explicit Session(Server &server)
            : SessionBase<Session, Server>(server) {}
        void
        on(typename Protocol::message &&) {}
    };
    class Server : public Base<Server, Session> {
    public:
        int             ended  = 0;
        int             reason = 0;
        std::error_code error;
        void
        on(qb::io::async::event::disconnected &&event) {
            ++ended;
            reason = event.reason;
            error  = event.error_code;
        }
    };
};

template <typename Server, typename Session>
using plain_server = typename qb::io::use<Server>::tcp::template server<Session>;
template <typename Session, typename Server>
using plain_session = typename qb::io::use<Session>::tcp::template client<Server>;
struct Plain : serving<plain_server, plain_session> {
    static void
    prepare(Server &) {}
};

#ifdef QB_HAS_SSL
template <typename Server, typename Session>
using tls_server = typename qb::io::use<Server>::tcp::ssl::template server<Session>;
template <typename Session, typename Server>
using tls_session = typename qb::io::use<Session>::tcp::ssl::template client<Server>;
/// No certificate: a session is registered at its accept, before the first octet of its handshake.
struct Tls : serving<tls_server, tls_session> {
    static void
    prepare(Server &server) {
        server.transport().init(qb::io::ssl::Context::adopt(::SSL_CTX_new(::TLS_server_method())));
    }
};
using Transports = ::testing::Types<Plain, Tls>;
#else
using Transports = ::testing::Types<Plain>;
#endif

/// The errors a platform documents, or a TLS listener tells, as one pending connection's.
constexpr int connections_errors[] = {
    ECONNABORTED,
#if defined(_WIN32)
    WSAECONNRESET,
#else
    EPROTO,
#endif
#if defined(__linux__)
    ENETDOWN,      ENOPROTOOPT, EHOSTDOWN, ENONET, EHOSTUNREACH, EOPNOTSUPP, ENETUNREACH,
#endif
};

/// Those that leave the connection in the backlog: no descriptor, no memory, a rule that refuses it for now.
constexpr int errors_that_last[] = {
    ENOBUFS,
#if defined(_WIN32)
    WSAEMFILE,
#else
    EMFILE,
    ENFILE,
    ENOMEM,
#endif
#if defined(__linux__)
    EPERM,
#endif
};

/// Those of the listening socket itself.
constexpr int listeners_errors[] = {
#if defined(_WIN32)
    WSAEINVAL,
    WSAENOTSOCK,
    WSAENETDOWN,
#else
    EINVAL,
    ENOTSOCK,
    EBADF,
#endif
};

template <typename Transport>
class AcceptGoesOn : public ::testing::Test {
public:
    using Server = typename Transport::Server;

protected:
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }

    /// A server that listens on a port of its own, started.
    static std::unique_ptr<Server>
    started() {
        auto server = std::make_unique<Server>();
        Transport::prepare(*server);
        EXPECT_EQ(server->transport().listen_v4(0, "127.0.0.1"), 0);
        server->start();
        return server;
    }

    /// A connection to `server`, waiting in its backlog.
    static qb::io::tcp::socket
    connected(Server &server) {
        qb::io::tcp::socket client;
        EXPECT_EQ(client.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), 0);
        return client;
    }
};
TYPED_TEST_SUITE(AcceptGoesOn, Transports);

} // namespace accept_goes_on_test

using namespace accept_goes_on_test;

#if defined(__linux__)
extern "C" int
accept4(int listening, sockaddr *address, socklen_t *length, int flags) {
    static auto const systems = reinterpret_cast<int (*)(int, sockaddr *, socklen_t *, int)>(::dlsym(RTLD_NEXT, "accept4"));
    return answered([&] { return systems(listening, address, length, flags); });
}
#elif !defined(_WIN32)
extern "C" int
accept(int listening, sockaddr *address, socklen_t *length) {
    static auto const systems = reinterpret_cast<int (*)(int, sockaddr *, socklen_t *)>(::dlsym(RTLD_NEXT, "accept"));
    return answered([&] { return systems(listening, address, length); });
}
#else
namespace accept_goes_on_test {

template <typename Function>
Function
winsocks(char const *const name) {
    return reinterpret_cast<Function>(reinterpret_cast<void (*)()>(::GetProcAddress(::GetModuleHandleW(L"ws2_32.dll"), name)));
}

SOCKET WSAAPI
planned_accept(SOCKET const listening, sockaddr *const address, int *const length) {
    static auto const windows = winsocks<decltype(&planned_accept)>("accept");
    return answered([&] { return windows(listening, address, length); });
}

/// Whether the sockets that listen from now on answer a connection at their accept() alone: an option Winsock takes before
/// listen(), and qb opens, binds and listens in one call.
bool conditional = false;

int WSAAPI
planned_listen(SOCKET const socket, int const backlog) {
    static auto const windows = winsocks<decltype(&planned_listen)>("listen");
    if (BOOL const on = TRUE; conditional)
        EXPECT_EQ(::setsockopt(socket, SOL_SOCKET, SO_CONDITIONAL_ACCEPT, reinterpret_cast<char const *>(&on), sizeof(on)), 0);
    return windows(socket, backlog);
}

} // namespace accept_goes_on_test

extern "C" {
extern decltype(&planned_accept) const __imp_accept;
decltype(&planned_accept) const        __imp_accept = &planned_accept;
extern decltype(&planned_listen) const __imp_listen;
decltype(&planned_listen) const        __imp_listen = &planned_listen;
}
#endif

namespace accept_goes_on_test {

// ---------------------------------------------------------------------------
// One connection's error is that connection's
// ---------------------------------------------------------------------------

/**
 * @test A connection that failed before its accept is dropped; the server serves the next one
 */
TYPED_TEST(AcceptGoesOn, AConnectionThatFailedIsNotTheServersEnd) {
    for (int const error : connections_errors) {
        SCOPED_TRACE(::testing::Message() << "error " << error << ": " << std::system_category().message(error));
        auto const      server = this->started();
        planned_accepts planned;
        planned.error     = error;
        planned.taken     = true;
        auto const failed = this->connected(*server);
        ASSERT_TRUE(pump_until([&] { return planned.told == 1; })) << "no accept was made";
        planned.error = 0;
        EXPECT_EQ(server->ended, 0) << "the server ended, with " << server->error.message();
        if (server->ended != 0)
            continue;
        auto const next = this->connected(*server);
        EXPECT_TRUE(pump_until([&] { return server->session_count() == 1; })) << "the server accepts no more";
    }
}

#if defined(_WIN32)
/**
 * @test The system's own answer: a peer that resets a connection the listener has yet to answer
 */
TYPED_TEST(AcceptGoesOn, APeerThatResetsBeforeTheAcceptIsNotTheServersEnd) {
    conditional       = true;
    auto const server = this->started();
    conditional       = false;
    planned_accepts planned; // the system's answers, counted
    {
        qb::io::tcp::socket gone;
        ASSERT_EQ(gone.init(), 0);
        ASSERT_EQ(gone.set_nonblocking(true), 0);
        static_cast<void>(gone.n_connect_v4("127.0.0.1", server->transport().local_endpoint().port()));
        ASSERT_GT(qb::io::socket::handle_read_ready(server->transport().native_handle(), std::chrono::seconds(30)), 0)
            << "the connection never came to the listener";
        linger const reset{1, 0};
        ASSERT_EQ(gone.set_optval(SOL_SOCKET, SO_LINGER, reset), 0);
    } // closed: a reset
    ASSERT_TRUE(pump_until([&] { return planned.systems != 0 || server->session_count() != 0; }))
        << "the system never told the reset: " << planned.asked << " accepts found an empty backlog, and nothing here is a proof";
    ASSERT_EQ(server->session_count(), 0u) << "the system gave the dead connection: nothing here is a proof";
    ASSERT_EQ(planned.systems, WSAECONNRESET) << std::system_category().message(planned.systems);
    EXPECT_EQ(server->ended, 0) << "the server ended, with " << server->error.message();
    if (server->ended != 0)
        return;
    qb::io::tcp::socket next;
    ASSERT_EQ(next.init(), 0);
    ASSERT_EQ(next.set_nonblocking(true), 0); // answered at its accept: a blocking connect would wait for this thread
    static_cast<void>(next.n_connect_v4("127.0.0.1", server->transport().local_endpoint().port()));
    EXPECT_TRUE(pump_until([&] { return server->session_count() == 1; })) << "the server accepts no more";
}
#endif

// ---------------------------------------------------------------------------
// A want of descriptors or memory: the server rests, and goes on
// ---------------------------------------------------------------------------

/// What the loop does with a connection that waits and that no accept can take: `passes` of it.
constexpr int passes = 2000;

/// How long an acceptor rests, as acceptor.h and the CHANGELOG say it, in the loop's seconds; and what the conversion to them
/// may round.
constexpr double rest = 0.1, rounding = 1e-6;

/**
 * @brief The rest that follows a refusal, read off the loop: the deadline of its timer, the one timer of these cases.
 * @details It was armed between the last refusal and now, for `rest`: its deadline is no earlier than the one plus `rest`, no
 *          later than the other plus `rest`. Nothing is timed: a thread that the host stops widens the two bounds.
 */
void
rests_as_long_as_it_says(planned_accepts const &planned) {
    struct ev_loop *const loop = qb::io::async::listener::current.loop();
    ASSERT_TRUE(pump_until([&] { return planned.told != 0 && *::ev_timer_count_addr(loop) != 0; })) << "it does not rest";
    ASSERT_EQ(*::ev_timer_count_addr(loop), 1);
    double const due = ::ev_timer_next(loop);
    EXPECT_GE(due - planned.told_at, rest - rounding) << "it rests less than it says";
    EXPECT_LE(due - ::ev_clock_now(), rest + rounding) << "it rests longer than it says";
}

/**
 * @test Refused a descriptor or memory, the server neither ends nor asks at each pass, and serves the connection that waited
 */
TYPED_TEST(AcceptGoesOn, AWantOfDescriptorsOrMemoryIsWaitedOut) {
    for (int const error : errors_that_last) {
        SCOPED_TRACE(::testing::Message() << "error " << error << ": " << std::system_category().message(error));
        auto const      server = this->started();
        planned_accepts planned;
        planned.error      = error;
        auto const waiting = this->connected(*server);
        ASSERT_TRUE(pump_until([&] { return planned.told != 0; })) << "no accept was made";
        for (int pass = 0; pass < passes; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_LT(planned.told, passes / 10) << "an accept at each pass of the loop, while the connection waits";
        EXPECT_EQ(server->ended, 0) << "the server ended, with " << server->error.message();
        if (server->ended != 0)
            continue;
        ASSERT_NO_FATAL_FAILURE(rests_as_long_as_it_says(planned));
        int const before = planned.told;
        EXPECT_TRUE(pump_until([&] { return planned.told > before; })) << "it asked no more";
        planned.error = 0; // there is room again, and no other connection comes
        EXPECT_TRUE(pump_until([&] { return server->session_count() == 1; })) << "the connection that waited was never served";
        EXPECT_EQ(server->ended, 0);
    }
}

#if defined(__linux__)
/// The descriptors this process holds, the one that lists them included.
std::ptrdiff_t
descriptors() {
    return std::distance(std::filesystem::directory_iterator("/proc/self/fd"), std::filesystem::directory_iterator{});
}

/// A descriptor table with no room, for as long as one lives: the limit is its last number taken, whatever ends the case.
class full_table {
    rlimit           _before{};
    std::vector<int> _taken;

public:
    bool full = false; ///< it could be made so
    full_table() {
        if (::getrlimit(RLIMIT_NOFILE, &_before) != 0)
            return;
        _taken.reserve(64);
        while (_taken.size() < 64) {
            int const fd = ::dup(0);
            if (fd < 0)
                break;
            _taken.push_back(fd);
        }
        if (_taken.empty())
            return;
        rlimit none   = _before;
        none.rlim_cur = static_cast<rlim_t>(_taken.back() + 1); // the lowest numbers were taken first: none is free below
        full          = ::setrlimit(RLIMIT_NOFILE, &none) == 0;
    }
    full_table(full_table const &)            = delete;
    full_table &operator=(full_table const &) = delete;
    ~full_table() {
        if (full) {
            EXPECT_EQ(::setrlimit(RLIMIT_NOFILE, &_before), 0);
        }
        for (int const fd : _taken)
            ::close(fd);
    }
};

/**
 * @test The system's own answer: a descriptor table that is full, then has room
 */
TYPED_TEST(AcceptGoesOn, AFullDescriptorTableIsWaitedOut) {
    auto const      server = this->started();
    planned_accepts planned;
    auto const      waiting = this->connected(*server);
    // A rest from its beginning to its end first, on an answer that is planned: UBSan reads a class's virtual table through a
    // pipe the first time it meets the class, and calls the object invalid when the full table below refuses it that pipe.
    planned.error = ENOBUFS;
    ASSERT_TRUE(pump_until([&] { return planned.told >= 2; })) << "it was not refused twice";
    planned.error = 0; // the system's answers from here on, counted
    planned.asked = 0;

    auto const held  = descriptors();
    int        probe = 0, why = 0, asked = 0, ended = 0;
    {
        full_table const table;
        ASSERT_TRUE(table.full);
        probe = ::dup(0);
        why   = errno;
        if (probe >= 0)
            ::close(probe);
        static_cast<void>(pump_until([&] { return planned.asked != 0; })); // the rest under way ends: judged below, with room again
        for (int pass = 0; pass < passes; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        asked = planned.asked;
        ended = server->ended;
    }
    EXPECT_EQ(descriptors(), held) << "a descriptor of this case's is left to the next";
    ASSERT_EQ(probe, -1) << "the table was not full: nothing here is a proof";
    ASSERT_EQ(why, EMFILE);
    EXPECT_GT(asked, 0) << "no accept was made";
    EXPECT_LT(asked, passes / 10) << "an accept at each pass of the loop, while the table is full";
    ASSERT_EQ(ended, 0) << "the server ended, with " << server->error.message();
    EXPECT_TRUE(pump_until([&] { return server->session_count() == 1; })) << "the connection that waited was never served";
}
#endif

// ---------------------------------------------------------------------------
// The program's word holds during that rest
// ---------------------------------------------------------------------------

/**
 * @test Told to accept no more while it rests, a server does not begin again when the rest ends
 */
TYPED_TEST(AcceptGoesOn, TheEndOfTheRestUndoesNothingTheProgramAsked) {
    auto const      paused = this->started(), stopped = this->started(), witness = this->started();
    planned_accepts planned;
    planned.error     = ENOBUFS;
    auto const first  = this->connected(*paused);
    auto const second = this->connected(*stopped);
    ASSERT_TRUE(pump_until([&] { return planned.told >= 2; })) << "the two servers were not refused";
    paused->pause_reading();
    stopped->stop();
    int const  two   = planned.told;
    auto const third = this->connected(*witness); // refused after them: its rest ends after theirs
    ASSERT_TRUE(pump_until([&] { return planned.told > two; }));
    planned.error = 0;
    ASSERT_TRUE(pump_until([&] { return witness->session_count() == 1; }));
    for (int pass = 0; pass < 100; ++pass)
        qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(paused->session_count(), 0u) << "a suspended server accepted";
    EXPECT_EQ(stopped->session_count(), 0u) << "a stopped server accepted";
    paused->resume_reading();
    stopped->start();
    EXPECT_TRUE(pump_until([&] { return paused->session_count() == 1 && stopped->session_count() == 1; }));
}

/**
 * @test A server ended while it rests is told so once; one destroyed leaves nothing on the loop
 */
TYPED_TEST(AcceptGoesOn, AServerEndsWhileItRests) {
    auto            ended = this->started(), destroyed = this->started();
    planned_accepts planned;
    planned.error     = ENOBUFS;
    auto const first  = this->connected(*ended);
    auto const second = this->connected(*destroyed);
    ASSERT_TRUE(pump_until([&] { return planned.told >= 2; })) << "the two servers were not refused";
    ended->disconnect(7);
    destroyed.reset();
    ASSERT_TRUE(pump_until([&] { return ended->ended == 1; })) << "the end asked for did not come";
    EXPECT_EQ(ended->reason, 7);
    ended.reset();
    EXPECT_EQ(qb::io::async::listener::current.size(), 0u) << "something of a destroyed server is still on the loop";
    int const told = planned.told;
    for (int pass = 0; pass < 100; ++pass)
        qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(planned.told, told) << "a server that is gone accepted";
}

// ---------------------------------------------------------------------------
// The listening socket's own error is the server's end
// ---------------------------------------------------------------------------

/**
 * @test An error of the listening socket ends the server, which tells it, and no accept follows
 */
TYPED_TEST(AcceptGoesOn, AnErrorOfTheListeningSocketEndsTheServer) {
    for (int const error : listeners_errors) {
        SCOPED_TRACE(::testing::Message() << "error " << error << ": " << std::system_category().message(error));
        auto const      server = this->started();
        planned_accepts planned;
        planned.error      = error;
        auto const waiting = this->connected(*server);
        ASSERT_TRUE(pump_until([&] { return planned.told != 0; })) << "no accept was made";
        for (int pass = 0; pass < 100; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(server->ended, 1);
        EXPECT_EQ(server->error, std::error_code(error, std::system_category())) << server->error.message();
        EXPECT_EQ(planned.told, 1) << "a listener that is dead was asked again";
        EXPECT_EQ(server->session_count(), 0u);
    }
}

#if defined(__linux__)
/**
 * @test The system's own answer: a listening socket shut down, whose accept() says it listens no more
 */
TYPED_TEST(AcceptGoesOn, AListeningSocketShutDownEndsTheServer) {
    auto const server = this->started();
    qb::io::async::run(EVRUN_NOWAIT);
    ASSERT_EQ(server->transport().disconnect(), 0);
    ASSERT_TRUE(pump_until([&] { return server->ended != 0; })) << "the server was not told";
    EXPECT_EQ(server->ended, 1);
    EXPECT_EQ(server->error, std::error_code(EINVAL, std::system_category())) << server->error.message();
}
#endif

} // namespace accept_goes_on_test
