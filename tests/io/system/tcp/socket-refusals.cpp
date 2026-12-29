/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/socket-refusals.cpp
 * @brief A socket call that the system, or the address, refuses is told as that refusal -- never as a success, as
 *        another address's, nor as a deadline (Huly QB-1284).
 *
 *  - a connect is under way for EINPROGRESS or EINTR on POSIX, never for a would-block: Linux answers one to a
 *    non-blocking connect to a Unix socket whose server's backlog is full, and the socket is not connected;
 *  - a Unix path that does not fit `sun_path` names no address: listen, bind, connect and send refuse it with one error,
 *    nothing is created, and neither the socket at the path cut to what fits nor a connected socket's peer hears of it;
 *  - the timed calls wait for any descriptor: one past FD_SETSIZE, which no fd_set holds, is no refusal of theirs;
 *  - a timed connect that is refused says so when the system knows it: at once on POSIX, after about two seconds on
 *    Windows, which sends its SYN again -- not at the deadline, as a timeout;
 *  - a TCP socket is never connected to itself: nobody listens at the address it is bound to;
 *  - a Unix path is told whole, whatever alphabet it is written in, and one the system cannot take is an error: neither
 *    ends the process, whose code page on Windows holds few of the names a file may have.
 *
 * The last two hold through every door: the socket's own connects, timed or not, plain or TLS, and the loop's -- plain,
 * TLS, STARTTLS --, which finish a non-blocking connect themselves.
 *
 * The answers are the system's wherever it gives them. What no host gives on demand -- a connect interrupted, or made at
 * once, an IPv4 address refused with a would-block, the server's port given to the client, a name with two addresses --
 * comes from this binary's own `connect()` and `getaddrinfo()`, on Linux: for the cases that ask for them, on the thread
 * that asks; the system's otherwise. Its `poll()`, `select()` and `getsockname()` are the system's, and note what they are
 * asked; a case has some end at once, as if their time had passed.
 */

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/udp/server.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/udp/socket.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/socket.h>
#endif

#if !defined(_WIN32)
#include <csignal>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/resource.h>
#include <sys/select.h>
#endif

#include "../../shared/coroutine_test_support.h"
#include "../../shared/loopback_fixture.h"
#include "../../shared/unix_socket_path.h"

using namespace std::chrono_literals;

namespace socket_refusals_test {

using qb::io::test::unix_socket_path;

/// A directory of one case, for paths of a length asked: removed, with what it holds, before and after.
struct own_directory : unix_socket_path {
    explicit own_directory(std::string const &name)
        : unix_socket_path(name) {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
        std::filesystem::create_directory(path, ec);
    }
    ~own_directory() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    /// A path of exactly `octets` octets in it, its last one `last`.
    [[nodiscard]] std::string
    path_of(std::size_t octets, char last = 'p') const {
        std::string full = path + "/p";
        EXPECT_LT(full.size(), octets) << "the directory leaves no room for a path of that length";
        full.resize(octets, 'p');
        full.back() = last;
        return full;
    }
    [[nodiscard]] std::size_t
    files() const {
        std::size_t count = 0;
        for ([[maybe_unused]] auto const &entry : std::filesystem::directory_iterator(path))
            ++count;
        return count;
    }
};

/// The longest path a Unix address holds with its NUL: 107 octets on Linux and Windows, 103 on macOS and the BSDs.
constexpr std::size_t longest_path = sizeof(sockaddr_un::sun_path) - 1;

[[nodiscard]] qb::io::endpoint
unix_endpoint(std::string const &path) {
    return qb::io::endpoint().as_un(path.c_str());
}

/// Whether a connection waits at `server`, a listener in non-blocking mode.
[[nodiscard]] bool
was_reached(qb::io::tcp::listener const &server) {
    qb::io::tcp::socket taken;
    return server.accept(taken) == 0;
}

/// Whether a connection comes to `server`, which may be told of it after its client is.
[[nodiscard]] bool
is_reached(qb::io::tcp::listener &server) {
    qb::io::tcp::socket taken;
    return qb::io::test::accept_within(server, taken, 5s);
}

/// A datagram object that counts how it ends; what is published on it is what its cases ask.
class DatagramObject : public qb::io::async::udp::server<DatagramObject> {
public:
    using Protocol         = qb::protocol::text::command<DatagramObject>;
    int disconnected_count = 0;

    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_count;
    }
};

/// An address of this host whose connect every system answers with a reset: its port is a reserved one, which the system hands
/// to no socket that asks for any. One that a socket holds without listening will not do: macOS answers nothing there, and
/// the connect meets its deadline.
[[nodiscard]] qb::io::endpoint
nobody_listens() {
    return qb::io::endpoint("127.0.0.1", 1);
}

/// What a connect of a socket to its own address is told: qb's refusal, or that of macOS, which makes no such connection
/// over IPv4.
[[nodiscard]] int
refused_itself([[maybe_unused]] qb::io::endpoint const &itself) {
#if defined(__APPLE__)
    if (itself.af() == AF_INET)
        return EINVAL;
#endif
    return ECONNREFUSED;
}

/// The loopback addresses this host has.
[[nodiscard]] std::vector<char const *>
loopbacks() {
    std::vector<char const *> there{"127.0.0.1"};
    qb::io::tcp::socket       probe;
    if (probe.bind(qb::io::endpoint("::1", 0)) == 0)
        there.push_back("::1");
    return there;
}

/// The error of a call that answered -1; 0 for one that succeeded.
[[maybe_unused]] int
error_of(int answer) noexcept {
    return answer == 0 ? 0 : qb::io::socket::get_last_errno();
}

/// The error of a plain bind() to `at`: 0 where no socket holds that port. A listener does not ask it: its SO_REUSEADDR lets it
/// listen, on macOS, on the port of a socket that is still connected. There the port of a connection its close reset is free some
/// tenths of a millisecond after that close, at times (Huly QB-1486): it is asked again for a second. The port of one closed
/// without a reset waits for half a minute.
[[nodiscard]] int
held(qb::io::endpoint const &at) {
    auto const asked = [&at] {
        qb::io::socket plain;
        EXPECT_TRUE(plain.open(at.af(), SOCK_STREAM, 0));
        return error_of(plain.bind(at));
    };
#if defined(__APPLE__)
    auto const until  = std::chrono::steady_clock::now() + 1s;
    int        answer = asked();
    while (answer == EADDRINUSE && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(50us);
        answer = asked();
    }
    return answer;
#else
    return asked();
#endif
}

#if defined(__linux__) || defined(_WIN32)
/// What the system answers a non-blocking connect to a Unix socket whose server's backlog is full.
#if defined(_WIN32)
constexpr int full_backlog_error = WSAENOBUFS;
#else
constexpr int full_backlog_error = EAGAIN;
#endif

/// A Unix server with no room left in its backlog.
struct full_backlog {
    explicit full_backlog(std::string const &name)
        : at(name) {
        auto const here = qb::io::endpoint().as_un(at.path.c_str());
        if (!server.open(AF_UNIX, SOCK_STREAM, 0) || server.bind(here) != 0 || server.listen(1) != 0)
            return;
        for (int i = 0; i < 64 && refused_with == 0; ++i) {
            qb::io::socket client;
            if (!client.open(AF_UNIX, SOCK_STREAM, 0))
                return;
            if (client.connect_n(here) == 0 || qb::io::socket::connect_in_progress(qb::io::socket::get_last_errno()))
                waiting.push_back(std::move(client));
            else
                refused_with = qb::io::socket::get_last_errno();
        }
    }
    unix_socket_path            at;
    qb::io::socket              server;
    std::vector<qb::io::socket> waiting;
    int                         refused_with = 0; ///< what the system answered the connect that found no room
};
#endif

#if defined(__linux__)

/// What this binary's connect() and getaddrinfo() answer on this thread in place of the system's, while one lives.
struct planned_answers {
    planned_answers();
    planned_answers(planned_answers const &)            = delete;
    planned_answers &operator=(planned_answers const &) = delete;
    ~planned_answers();
    bool              interrupted = false;   ///< a connect that the system started is told interrupted
    bool              at_once     = false;   ///< a connect that the system started is told once it is made
    int               own_ports   = 0;       ///< how many of the next connects have the address they reach as their own
    int               told        = 0;       ///< how many connects had a planned answer
    int               names       = 0;       ///< how many times getsockname() was asked
    std::vector<int>  polls;                 ///< the timeouts poll() was asked, in milliseconds
    std::vector<long> selects;               ///< the timeouts select() was asked, in whole seconds
    int               passed            = 0; ///< how many of the next ones end at once, as if their time had passed
    int               interrupted_polls = 0; ///< how many of the next ones a signal ends, ten milliseconds in
};
thread_local planned_answers *plan = nullptr;
planned_answers::planned_answers() {
    plan = this;
}
planned_answers::~planned_answers() {
    plan = nullptr;
}

/// The name that resolves to `refusing_address`, whose connects are refused with a would-block, then to 127.0.0.1.
constexpr char const *two_addresses    = "two-addresses.invalid";
constexpr char const *refusing_address = "127.0.0.2";

#endif

} // namespace socket_refusals_test

using namespace socket_refusals_test;

#if defined(__linux__)

extern "C" int
connect(int fd, sockaddr const *address, socklen_t length) {
    static auto const systems = reinterpret_cast<int (*)(int, sockaddr const *, socklen_t)>(::dlsym(RTLD_NEXT, "connect"));
    if (plan != nullptr && plan->own_ports > 0 && address != nullptr && address->sa_family == AF_INET) {
        --plan->own_ports;
        EXPECT_EQ(::bind(fd, address, length), 0) << "the port is another's";
    } else if (plan != nullptr && address != nullptr && address->sa_family == AF_INET
               && reinterpret_cast<sockaddr_in const *>(address)->sin_addr.s_addr == ::inet_addr(refusing_address)) {
        ++plan->told;
        errno = EAGAIN;
        return -1;
    }
    int const answer = systems(fd, address, length);
    if (plan != nullptr && plan->interrupted && answer != 0 && errno == EINPROGRESS) {
        ++plan->told;
        errno = EINTR;
    }
    if (plan != nullptr && plan->at_once && answer != 0 && errno == EINPROGRESS) {
        ++plan->told;
        pollfd    made{fd, POLLOUT, 0};
        int       error = 0;
        socklen_t size  = sizeof(error);
        if (::poll(&made, 1, 5000) == 1 && ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) == 0 && error == 0)
            return 0;
        errno = error;
    }
    return answer;
}

extern "C" int
getsockname(int fd, sockaddr *address, socklen_t *length) noexcept {
    static auto const systems = reinterpret_cast<int (*)(int, sockaddr *, socklen_t *)>(::dlsym(RTLD_NEXT, "getsockname"));
    if (plan != nullptr)
        ++plan->names;
    return systems(fd, address, length);
}

// Under another name in this file: a fortified <poll.h> defines `poll` inline.
extern "C" int system_poll_noted(pollfd *descriptors, nfds_t count, int timeout) __asm__("poll");
extern "C" int
system_poll_noted(pollfd *descriptors, nfds_t count, int timeout) {
    static auto const systems = reinterpret_cast<int (*)(pollfd *, nfds_t, int)>(::dlsym(RTLD_NEXT, "poll"));
    if (plan != nullptr) {
        plan->polls.push_back(timeout);
        if (plan->interrupted_polls > 0) {
            --plan->interrupted_polls;
            systems(nullptr, 0, 10);
            errno = EINTR;
            return -1;
        }
    }
    return systems(descriptors, count, timeout);
}

extern "C" int
select(int count, fd_set *readable, fd_set *writable, fd_set *failed, timeval *timeout) {
    static auto const systems = reinterpret_cast<int (*)(int, fd_set *, fd_set *, fd_set *, timeval *)>(::dlsym(RTLD_NEXT, "select"));
    if (plan != nullptr && timeout != nullptr) {
        plan->selects.push_back(timeout->tv_sec);
        if (plan->passed > 0) {
            --plan->passed;
            return 0;
        }
    }
    return systems(count, readable, writable, failed, timeout);
}

extern "C" int
getaddrinfo(char const *name, char const *service, addrinfo const *hints, addrinfo **answers) {
    using resolver            = int (*)(char const *, char const *, addrinfo const *, addrinfo **);
    static auto const systems = reinterpret_cast<resolver>(::dlsym(RTLD_NEXT, "getaddrinfo"));
    if (plan == nullptr || name == nullptr || std::strcmp(name, two_addresses) != 0)
        return systems(name, service, hints, answers);
    addrinfo *second = nullptr;
    int       error  = systems("127.0.0.1", service, hints, &second);
    if (error == 0 && (error = systems(refusing_address, service, hints, answers)) == 0)
        (*answers)->ai_next = second; // one entry each: a numeric address and one socket type
    return error;
}

// ---------------------------------------------------------------------------
// A connect is under way for EINPROGRESS, or EINTR, alone
// ---------------------------------------------------------------------------

/**
 * @test A connect that a signal interrupts goes on: the timed one waits for its end
 */
TEST(SocketRefusals, AConnectInterruptedIsUnderWay) {
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    planned_answers planned;
    planned.interrupted = true;
    qb::io::tcp::socket client;
    EXPECT_EQ(error_of(client.connect(server.local_endpoint(), 5s)), 0);
    EXPECT_EQ(client.peer_endpoint().to_string(), server.local_endpoint().to_string());
    EXPECT_EQ(planned.told, 1) << "no connect was interrupted";
}

/**
 * @test A non-blocking connect by name leaves an address refused with a would-block for the next one
 */
TEST(SocketRefusals, AWouldBlockLeavesTheAddressForTheNext) {
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    auto const reaches_the_second = [&](auto &client) {
        planned_answers planned;
        int const       error = error_of(client.n_connect_v4(two_addresses, server.local_endpoint().port()));
        EXPECT_EQ(planned.told, 1) << "the first address was not tried";
        ASSERT_TRUE(error == 0 || error == EINPROGRESS) << "error " << error;
        pollfd connected{client.native_handle(), POLLOUT, 0};
        ASSERT_EQ(::poll(&connected, 1, 5000), 1);
        EXPECT_EQ(client.peer_endpoint().to_string(), server.local_endpoint().to_string());
    };
    qb::io::tcp::socket plain;
    reaches_the_second(plain);
#ifdef QB_HAS_SSL
    qb::io::tcp::ssl::socket tls;
    reaches_the_second(tls);
    EXPECT_NE(tls.ssl_handle(), nullptr) << "the connect under way got no TLS session";
#endif
}
#endif // __linux__

// ---------------------------------------------------------------------------
// A Unix path that does not fit names no address
// ---------------------------------------------------------------------------

/**
 * @test A Unix path past `sun_path` is refused by every stream call, with one error; nothing is created nor reached
 * @brief The path was cut to what fits: the listen bound that other file and answered a success, the connects reached the
 *        server that listens there. Two paths that share their first 107 octets were one socket.
 */
TEST(SocketRefusals, AUnixPathThatDoesNotFitIsRefusedByEveryStreamCall) {
    for (std::size_t const octets : {longest_path + 1, longest_path + 2, longest_path + 60}) {
        SCOPED_TRACE(::testing::Message() << "a path of " << octets << " octets");
        own_directory         own("long");
        std::string const     asked = own.path_of(octets);
        qb::io::tcp::listener somebody_else;
        ASSERT_EQ(error_of(somebody_else.listen_un(asked.substr(0, longest_path))), 0);
        ASSERT_EQ(somebody_else.set_nonblocking(true), 0);
        ASSERT_EQ(own.files(), 1u);

        auto const at      = unix_endpoint(asked);
        auto const refused = [](char const *what, auto &&socket, auto const &call) {
            qb::io::socket::set_last_errno(0);
            EXPECT_EQ(call(socket), -1) << what;
            EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::socket_error_name_too_long) << what;
        };
        using client   = qb::io::tcp::socket;
        using listener = qb::io::tcp::listener;
        using raw      = qb::io::socket;
        refused("listen_un(path)", listener{}, [&](auto &s) { return s.listen_un(asked); });
        refused("listen(endpoint)", listener{}, [&](auto &s) { return s.listen(at); });
        refused("connect_un(path)", client{}, [&](auto &s) { return s.connect_un(asked); });
        refused("connect(endpoint)", client{}, [&](auto &s) { return s.connect(at); });
        refused("connect(endpoint, deadline)", client{}, [&](auto &s) { return s.connect(at, 2s); });
        refused("connect(endpoints)", client{}, [&](auto &s) { return s.connect(std::vector{at}); });
        refused("n_connect_un(path)", client{}, [&](auto &s) { return s.n_connect_un(asked); });
        refused("n_connect(endpoint)", client{}, [&](auto &s) { return s.n_connect(at); });
        refused("bind(endpoint)", client{}, [&](auto &s) { return s.bind(at); });
        refused("pserve(endpoint)", raw{}, [&](auto &s) { return s.pserve(at); });
        refused("pconnect(endpoint)", raw{}, [&](auto &s) { return s.pconnect(at); });
        refused("pconnect_n(endpoint, deadline)", raw{}, [&](auto &s) { return s.pconnect_n(at, 2s); });
        refused("pconnect_n(endpoint)", raw{}, [&](auto &s) { return s.pconnect_n(at); });
        qb::io::uri const remote("unix://" + asked);
        refused("listen(uri)", listener{}, [&](auto &s) { return s.listen(remote); });
        refused("connect(uri)", client{}, [&](auto &s) { return s.connect(remote); });
        refused("connect(uri, deadline)", client{}, [&](auto &s) { return s.connect(remote, 2s); });
        refused("n_connect(uri)", client{}, [&](auto &s) { return s.n_connect(remote); });
        refused("bind(uri)", client{}, [&](auto &s) { return s.bind(remote); });
        // A socket already open, in its family and in another: the same refusal.
        for (int const family : {AF_UNIX, AF_INET}) {
            SCOPED_TRACE(family == AF_UNIX ? "open as a Unix socket" : "open as an IPv4 socket");
            auto const open_in = [&](auto &s) {
                EXPECT_EQ(s.init(family), 0);
                if (family == AF_INET) {
                    EXPECT_EQ(s.bind(qb::io::endpoint("127.0.0.1", 0)), 0); // its family is known once bound (Windows)
                }
            };
            refused("connect_un(path)", client{}, [&](auto &s) { return open_in(s), s.connect_un(asked); });
            refused("connect(endpoint, deadline)", client{}, [&](auto &s) { return open_in(s), s.connect(at, 2s); });
            refused("n_connect_un(path)", client{}, [&](auto &s) { return open_in(s), s.n_connect_un(asked); });
            refused("bind(endpoint)", client{}, [&](auto &s) { return open_in(s), s.bind(at); });
        }
#ifdef QB_HAS_SSL
        using tls = qb::io::tcp::ssl::socket; // its non-blocking forms: a handshake with the wrong server would not end
        refused("TLS n_connect(endpoint, host)", tls{}, [&](auto &s) { return s.n_connect(at, ""); });
        refused("TLS n_connect_un(path)", tls{}, [&](auto &s) { return s.n_connect_un(asked); });
#endif
#if defined(__linux__)
        // A bind to a Unix address with no path gives the socket an abstract name of the system's choice: not here.
        client unbound;
        ASSERT_EQ(unbound.bind(at), -1);
        EXPECT_LE(unbound.local_endpoint().len(), offsetof(sockaddr_un, sun_path)) << "the refused bind named the socket";
#endif
        EXPECT_FALSE(was_reached(somebody_else)) << "a connect reached the server at the path cut to what fits";
        EXPECT_EQ(own.files(), 1u) << "a refused listen or bind left a file";
    }
}

/**
 * @test The longest path an address holds is a path like another: bound, reached, its last octet part of it
 */
TEST(SocketRefusals, AUnixPathOfTheGreatestLengthIsServedWhole) {
    own_directory         own("longest");
    std::string const     path = own.path_of(longest_path);
    qb::io::tcp::listener server;
    ASSERT_EQ(error_of(server.listen_un(path)), 0);
    EXPECT_TRUE(std::filesystem::exists(std::filesystem::symlink_status(path))) << "the socket is at another path";
    EXPECT_EQ(server.local_endpoint().to_string(), path);
    qb::io::tcp::socket client;
    EXPECT_EQ(error_of(client.connect_un(path)), 0);
    qb::io::tcp::socket timed;
    EXPECT_EQ(error_of(timed.connect(unix_endpoint(path), 2s)), 0);
    qb::io::tcp::socket neighbour;
    EXPECT_NE(neighbour.connect_un(own.path_of(longest_path, 'q')), 0) << "a path that differs in its last octet is another";
}

/**
 * @test A datagram named to a path past `sun_path` is refused and reaches nobody: not the socket at the cut path, nor the
 *       peer of a connected socket, which an EMPTY destination names
 */
TEST(SocketRefusals, ADatagramNamedToAUnixPathThatDoesNotFitReachesNobody) {
    own_directory     own("long-dgram");
    std::string const asked = own.path_of(longest_path + 1);
    auto const        at    = unix_endpoint(asked);
    auto const        sends = [&](char const *what, qb::io::udp::socket const &socket) {
        qb::io::socket::set_last_errno(0);
        EXPECT_EQ(socket.write("lost", 4, at), -1) << what;
        EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::socket_error_name_too_long) << what;
    };
    qb::io::udp::socket v4;
    ASSERT_EQ(v4.bind_v4(0, "127.0.0.1"), 0);
    sends("an IPv4 socket", v4);
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(v4.bind(at), -1);
    EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::socket_error_name_too_long) << "bind() of a bound IPv4 socket";
    qb::io::udp::socket unopened;
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(unopened.bind_un(asked), -1);
    EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::socket_error_name_too_long) << "bind_un()";
    EXPECT_EQ(own.files(), 0u);
#if !defined(_WIN32) // no Unix datagram socket on Windows
    std::string const   short_path = own.path_of(own.path.size() + 4);
    qb::io::udp::socket somebody_else, peer;
    ASSERT_EQ(somebody_else.bind_un(asked.substr(0, longest_path)), 0);
    ASSERT_EQ(peer.bind_un(short_path), 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(unix_endpoint(short_path)), 0);
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(generic.connect(at), -1) << "connect() of a connected datagram socket";
    EXPECT_EQ(qb::io::socket::get_last_errno(), qb::io::socket_error_name_too_long);
    qb::io::udp::socket connected(std::move(generic));
    sends("a connected socket", connected);
    qb::io::udp::socket named;
    ASSERT_TRUE(named.init(AF_UNIX));
    sends("a socket not connected", named);
    char             buffer[8] = {};
    qb::io::endpoint from;
    EXPECT_EQ(somebody_else.try_read(buffer, sizeof(buffer), from), -1) << "the socket at the cut path got " << buffer;
    EXPECT_EQ(peer.try_read(buffer, sizeof(buffer), from), -1) << "the connected peer got " << buffer;
    // The refused connect left the association: an EMPTY destination still goes to the peer.
    EXPECT_EQ(connected.write("kept", 4, qb::io::endpoint{}), 4);
    ASSERT_EQ(peer.try_read(buffer, sizeof(buffer), from), 4);
    EXPECT_EQ(std::string_view(buffer, 4), "kept");
#endif
}

/**
 * @test A datagram object that sends to such a path drops that datagram, counts it and goes on
 * @brief The refusal is one datagram's on every system -- the object serves every peer --, and a connected object's peer
 *        hears the next datagram alone.
 */
TEST(SocketRefusals, ADatagramObjectDropsWhatItNamesToAUnixPathThatDoesNotFit) {
    qb::io::async::init();
    own_directory own("long-object");
    auto const    at     = unix_endpoint(own.path_of(longest_path + 1));
    auto const    serves = [&](char const *what, qb::io::udp::socket &&transport, qb::io::udp::socket &peer, qb::io::endpoint const &next) {
        SCOPED_TRACE(what);
        DatagramObject object;
        object.transport() = std::move(transport);
        object.start();
        ASSERT_NE(object.publish_to(at, "lost", 4), nullptr);
        ASSERT_NE(object.publish_to(next, "next", 4), nullptr);
        object.ready_to_write();
        char             buffer[8] = {};
        int              got       = -1;
        qb::io::endpoint from;
        auto const       deadline = std::chrono::steady_clock::now() + 5s;
        while (got < 0 && object.disconnected_count == 0 && std::chrono::steady_clock::now() < deadline) {
            qb::io::async::run(EVRUN_NOWAIT);
            got = peer.read_timeout(buffer, sizeof(buffer), from, 1ms);
        }
        EXPECT_EQ(object.disconnected_count, 0) << "the object ended for one datagram's destination";
        ASSERT_EQ(got, 4) << "the datagram behind the refused one did not leave";
        EXPECT_EQ(std::string_view(buffer, 4), "next");
        EXPECT_EQ(object.dropped_writes(), 1u);
        EXPECT_LT(peer.try_read(buffer, sizeof(buffer), from), 0) << "the peer got another datagram: " << buffer;
    };
    {
        qb::io::udp::socket socket, peer;
        ASSERT_EQ(socket.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
        auto const to_the_peer = peer.local_endpoint();
        serves("an IPv4 object", std::move(socket), peer, to_the_peer);
    }
#if !defined(_WIN32)
    {
        std::string const   path = own.path_of(own.path.size() + 4);
        qb::io::udp::socket peer, somebody_else;
        ASSERT_EQ(peer.bind_un(path), 0);
        ASSERT_EQ(somebody_else.bind_un(own.path_of(longest_path)), 0); // the path cut to what fits
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(unix_endpoint(path)), 0);
        serves("a connected Unix object", qb::io::udp::socket(std::move(generic)), peer, qb::io::endpoint{});
        char             buffer[8] = {};
        qb::io::endpoint from;
        EXPECT_LT(somebody_else.try_read(buffer, sizeof(buffer), from), 0) << "the socket at the cut path got " << buffer;
    }
#endif
    qb::io::async::listener::current.clear();
}

#if defined(__linux__)
/**
 * @test The abstract namespace: a path cannot name it, its address can, to its last octet
 */
TEST(SocketRefusals, AnAbstractNameIsReachedByItsAddressAlone) {
    auto const abstract = [](char last) {
        std::string name = "qb-sr-" + std::to_string(::getpid());
        name.resize(sizeof(sockaddr_un::sun_path) - 1, 'a');
        name.back() = last;
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::memcpy(address.sun_path + 1, name.data(), name.size()); // the whole of sun_path: a NUL and 107 octets
        return qb::io::endpoint().as_is_raw(&address, sizeof(address));
    };
    qb::io::tcp::listener server;
    ASSERT_EQ(error_of(server.listen(abstract('a'))), 0);
    ASSERT_EQ(server.set_nonblocking(true), 0);
    qb::io::tcp::socket client;
    EXPECT_EQ(error_of(client.connect(abstract('a'), 2s)), 0);
    qb::io::tcp::socket accepted;
    ASSERT_EQ(server.accept(accepted), 0);
    qb::io::tcp::socket neighbour;
    EXPECT_EQ(error_of(neighbour.connect(abstract('b'), 2s)), ECONNREFUSED);

    // As a path: its first octet, a NUL, ends it. No address, and not one too long.
    std::string const     as_a_path(abstract('a').un_.sun_path, sizeof(sockaddr_un::sun_path));
    qb::io::tcp::socket   by_path;
    qb::io::tcp::listener second;
    EXPECT_EQ(by_path.connect_un(as_a_path), -1);
    EXPECT_EQ(second.listen_un(as_a_path), -1);
    EXPECT_NE(server.accept(accepted), 0) << "the abstract server was reached by a path";
}
#endif

#if defined(__linux__) || defined(_WIN32)
/**
 * @test A connect to a Unix server whose backlog is full is told its refusal, by every form that waits for its end
 * @brief Linux answers it EAGAIN, and nothing is under way: the socket stays unconnected, polls writable, its SO_ERROR 0.
 *        The timed connects took the answer for a connect under way and told a success; the socket's first write failed.
 *        Windows answers WSAENOBUFS, which was told already.
 */
TEST(SocketRefusals, AConnectToAFullUnixBacklogIsToldAsItCame) {
    full_backlog full("full");
    ASSERT_EQ(full.refused_with, full_backlog_error) << "this system answers a full backlog otherwise";
    qb::io::uri const      remote(full.at.uri());
    qb::io::endpoint const at = qb::io::endpoint().as_un(full.at.path.c_str());

    qb::io::socket raw;
    ASSERT_TRUE(raw.open(AF_UNIX, SOCK_STREAM, 0));
    EXPECT_EQ(error_of(raw.connect_n(at, 2s)), full_backlog_error);
    EXPECT_EQ(raw.peer_endpoint().len(), 0) << "connected after all";
    EXPECT_EQ(raw.test_nonblocking(), 0) << "a timed connect leaves the socket blocking, refused or not";

    auto const refused = [](char const *what, std::function<int(qb::io::tcp::socket &)> const &connects) {
        qb::io::tcp::socket client;
        EXPECT_EQ(error_of(connects(client)), full_backlog_error) << what;
        EXPECT_EQ(client.peer_endpoint().len(), 0) << what << ": connected after all";
    };
    refused("connect(uri, deadline)", [&](auto &client) { return client.connect(remote, 2s); });
    refused("connect(endpoint, deadline)", [&](auto &client) { return client.connect(at, 2s); });
    refused("n_connect(uri)", [&](auto &client) { return client.n_connect(remote); });

    // Refused, its place goes to the next address of a list.
    qb::io::tcp::listener other;
    ASSERT_EQ(other.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket client;
    EXPECT_EQ(error_of(client.connect(std::vector<qb::io::endpoint>{at, other.local_endpoint()}, 5s)), 0);
    EXPECT_EQ(client.peer_endpoint().to_string(), other.local_endpoint().to_string());

    // The server takes one connection: there is room, and the same connect succeeds.
    qb::io::socket const accepted = full.server.accept();
    ASSERT_TRUE(accepted.is_open());
    qb::io::tcp::socket admitted;
    EXPECT_EQ(error_of(admitted.connect(remote, 2s)), 0);
    EXPECT_NE(admitted.peer_endpoint().len(), 0);
}

#endif // Linux, Windows

/**
 * @test A Unix socket is where its path says, and a client reaches it there, in any alphabet
 */
TEST(SocketRefusals, AUnixPathIsNamedInAnyAlphabet) {
    own_directory const at("names");
    // On Windows a non-blocking connect is under way for a while, a Unix one's too.
    auto const taken = [](int answer) {
        return answer == 0 || qb::io::socket::connect_in_progress(qb::io::socket::get_last_errno());
    };
    for (char16_t const *name : {u"caf\u00e9", u"\u0141ukasz", u"\u65e5\u672c", u"\uff21"}) { // the last: an A for a best fit
        auto const file      = std::filesystem::path(at.path) / std::filesystem::path(name);
        auto const file_name = file.u8string(); // printed as octets: a GoogleTest built before C++20 has no char8_t
        SCOPED_TRACE(std::string(file_name.begin(), file_name.end()));
        qb::io::tcp::listener server;
        ASSERT_EQ(error_of(server.listen_un(file)), 0);
        ASSERT_EQ(server.set_nonblocking(true), 0);
        std::error_code error;
        EXPECT_TRUE(std::filesystem::exists(std::filesystem::symlink_status(file, error))) << "the socket is not at its path";
        {
            qb::io::tcp::socket client;
            EXPECT_EQ(error_of(client.connect_un(file)), 0);
            EXPECT_TRUE(is_reached(server));
        }
        {
            qb::io::tcp::socket client;
            EXPECT_TRUE(taken(client.n_connect_un(file)));
            EXPECT_TRUE(is_reached(server));
        }
#ifdef QB_HAS_SSL
        {
            qb::io::tcp::ssl::socket client;
            EXPECT_TRUE(taken(client.n_connect_un(file)));
            EXPECT_TRUE(is_reached(server));
        }
#endif
#if !defined(_WIN32) // no AF_UNIX datagram there
        {
            auto const          other = std::filesystem::path(file).concat(u".dgram");
            qb::io::udp::socket datagram;
            EXPECT_EQ(error_of(datagram.bind_un(other)), 0);
            EXPECT_TRUE(std::filesystem::exists(std::filesystem::symlink_status(other, error)));
        }
#endif
        server.close();
        std::filesystem::remove(file, error);
    }
}

#if defined(_WIN32)
/**
 * @test A name that has no UTF-8, half of a surrogate pair, is an error of every call that takes a path
 */
TEST(SocketRefusals, AUnixPathNoAddressCanHoldIsRefused) {
    own_directory const at("half");
    auto const          half = std::filesystem::path(at.path) / std::wstring(1, static_cast<wchar_t>(0xd800));
    auto const          told = [&](char const *what, auto &&call) {
        SCOPED_TRACE(what);
        ::WSASetLastError(0);
        EXPECT_EQ(call(), -1);
        EXPECT_EQ(qb::io::socket::get_last_errno(), WSAEINVAL);
    };
    told("listen_un()", [&] { return qb::io::tcp::listener{}.listen_un(half); });
    told("connect_un()", [&] { return qb::io::tcp::socket{}.connect_un(half); });
    told("n_connect_un()", [&] { return qb::io::tcp::socket{}.n_connect_un(half); });
    told("bind_un()", [&] { return qb::io::udp::socket{}.bind_un(half); });
#ifdef QB_HAS_SSL
    told("TLS connect_un()", [&] { return qb::io::tcp::ssl::socket{}.connect_un(half); });
    told("TLS n_connect_un()", [&] { return qb::io::tcp::ssl::socket{}.n_connect_un(half); });
#endif
    EXPECT_EQ(at.files(), 0u);
}
#endif

#if defined(QB_HAS_SSL) && (defined(__linux__) || defined(_WIN32))
/**
 * @test The TLS socket's connects tell the same refusal, and mint no TLS session on a socket that is not connected
 */
TEST(SocketRefusals, ATlsConnectToAFullUnixBacklogIsToldAsItCame) {
    full_backlog full("full-tls");
    ASSERT_EQ(full.refused_with, full_backlog_error);
    qb::io::uri const      remote(full.at.uri());
    qb::io::endpoint const at      = qb::io::endpoint().as_un(full.at.path.c_str());
    auto const             refused = [](char const *what, std::function<int(qb::io::tcp::ssl::socket &)> const &connects) {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        EXPECT_EQ(error_of(connects(client)), full_backlog_error) << what;
        EXPECT_EQ(client.ssl_handle(), nullptr) << what << ": a TLS session on a socket that is not connected";
        EXPECT_EQ(client.peer_endpoint().len(), 0) << what << ": connected after all";
    };
    refused("connect(uri, deadline)", [&](auto &client) { return client.connect(remote, 2s); });
    refused("connect(endpoint, host, deadline)", [&](auto &client) { return client.connect(at, "", 2s); });
    refused("n_connect(uri)", [&](auto &client) { return client.n_connect(remote); });
    refused("n_connect(endpoint, host)", [&](auto &client) { return client.n_connect(at, ""); });
}
#endif

#if !defined(_WIN32) // an fd_set holds any socket there
// ---------------------------------------------------------------------------
// The timed calls wait for any descriptor
// ---------------------------------------------------------------------------

namespace socket_refusals_test {

/// The process's soft limit on descriptors raised past FD_SETSIZE, and put back.
struct room_past_the_sets {
    room_past_the_sets() {
        if (::getrlimit(RLIMIT_NOFILE, &before) != 0)
            return;
        rlimit raised = before;
        if (raised.rlim_cur != RLIM_INFINITY && raised.rlim_cur < FD_SETSIZE + 64)
            raised.rlim_cur = FD_SETSIZE + 64;
        there = ::setrlimit(RLIMIT_NOFILE, &raised) == 0;
    }
    room_past_the_sets(room_past_the_sets const &)            = delete;
    room_past_the_sets &operator=(room_past_the_sets const &) = delete;
    ~room_past_the_sets() {
        ::setrlimit(RLIMIT_NOFILE, &before);
    }
    rlimit before{};
    bool   there = false;
};

/// An IPv4 socket under a low descriptor, or under one past FD_SETSIZE.
[[nodiscard]] qb::io::socket
opened(bool past, int type = SOCK_STREAM) {
    qb::io::socket low(AF_INET, type, 0);
    if (!past)
        return low;
    qb::io::socket high(::fcntl(low.native_handle(), F_DUPFD, FD_SETSIZE));
    low.close(QB_SD_NONE); // the descriptor alone: a shutdown would reach the socket the other one shares
    return high;
}

} // namespace socket_refusals_test

/**
 * @test A timed connect on a descriptor past FD_SETSIZE connects, is refused, or meets its deadline, as on any other
 * @brief It answered EINVAL at once: a process that holds a thousand descriptors made no timed connect.
 */
TEST(SocketRefusals, ATimedConnectTakesAnyDescriptor) {
    room_past_the_sets const room;
    ASSERT_TRUE(room.there) << "this process may not open a descriptor past FD_SETSIZE";
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    qb::io::endpoint const nobody = nobody_listens();
    for (bool const past : {false, true}) {
        SCOPED_TRACE(past ? "a descriptor past FD_SETSIZE" : "a low descriptor");
        qb::io::socket client = opened(past);
        ASSERT_EQ(client.native_handle() >= FD_SETSIZE, past);
        EXPECT_EQ(error_of(client.connect_n(server.local_endpoint(), 5s)), 0);
        EXPECT_EQ(client.peer_endpoint().to_string(), server.local_endpoint().to_string());
        EXPECT_EQ(client.test_nonblocking(), 0);
        qb::io::socket refused = opened(past);
        EXPECT_EQ(error_of(refused.connect_n(nobody, 5s)), ECONNREFUSED);
#if defined(__linux__) // where a listener whose queue is full lets a connect wait
        qb::io::tcp::listener silent;
        ASSERT_EQ(silent.listen_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(::listen(silent.native_handle(), 0), 0);
        qb::io::tcp::socket filler;
        ASSERT_EQ(filler.connect(silent.local_endpoint()), 0);
        qb::io::socket waiting = opened(past);
        auto const     start   = std::chrono::steady_clock::now();
        EXPECT_EQ(error_of(waiting.connect_n(silent.local_endpoint(), 60ms)), ETIMEDOUT);
        EXPECT_GE(std::chrono::steady_clock::now() - start, 60ms);
#endif
    }
}

/**
 * @test The timed transfers and the readiness waits answer the same on a descriptor past FD_SETSIZE as on a low one
 */
TEST(SocketRefusals, TheTimedTransfersTakeAnyDescriptor) {
    room_past_the_sets const room;
    ASSERT_TRUE(room.there);
    for (bool const past : {false, true}) {
        SCOPED_TRACE(past ? "a descriptor past FD_SETSIZE" : "a low descriptor");
        qb::io::tcp::listener server;
        ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
        qb::io::socket client = opened(past);
        ASSERT_EQ(client.connect(server.local_endpoint()), 0);
        qb::io::tcp::socket peer;
        ASSERT_EQ(server.accept(peer), 0);

        auto const told = [](int answer) {
            return std::pair{answer, answer > 0 ? 0 : qb::io::socket::get_last_errno()};
        };
        EXPECT_EQ(told(client.handle_read_ready(1ms)), std::pair(0, ETIMEDOUT));
        EXPECT_EQ(told(client.handle_read_ready(-1s)), std::pair(0, ETIMEDOUT)) << "a time already over";
        EXPECT_EQ(told(client.handle_write_ready(1ms)), std::pair(1, 0));
        char buffer[8] = {};
        EXPECT_EQ(client.recv_n(buffer, 4, 20ms), 0) << "nothing to read";
        ASSERT_EQ(peer.write("four", 4), 4);
        EXPECT_EQ(told(client.handle_read_ready(5s)), std::pair(1, 0));
        EXPECT_EQ(told(client.handle_read_ready(qb::duration::max())), std::pair(1, 0)) << "a wait with no end";
        EXPECT_EQ(client.recv_n(buffer, 8, 20ms), 4) << "what came before the deadline";
        EXPECT_EQ(std::string_view(buffer, 4), "four");
        EXPECT_EQ(client.send_n("five!", 5, 5s), 5);

        // A peer that does not read: the send stops at its deadline with what the system took, less than it was given.
        std::vector<char> const much(64u << 20u, 'x');
        int const               sent = client.send_n(much.data(), static_cast<int>(much.size()), 60ms);
        EXPECT_GT(sent, 0);
        EXPECT_LT(sent, static_cast<int>(much.size()));
        EXPECT_EQ(told(client.handle_write_ready(1ms)), std::pair(0, ETIMEDOUT));

        qb::io::udp::socket datagrams(opened(past, SOCK_DGRAM)), sender;
        ASSERT_EQ(datagrams.bind(qb::io::endpoint("127.0.0.1", 0)), 0);
        ASSERT_TRUE(sender.init());
        qb::io::endpoint from;
        EXPECT_EQ(datagrams.read_timeout(buffer, sizeof(buffer), from, 1ms), -ETIMEDOUT);
        ASSERT_EQ(sender.write("ping", 4, datagrams.local_endpoint()), 4);
        EXPECT_EQ(datagrams.read_timeout(buffer, sizeof(buffer), from, 5s), 4);

        // A descriptor that is not open, and one that never was.
        socket_type const gone = client.native_handle();
        client.close();
        EXPECT_EQ(told(qb::io::socket::handle_read_ready(gone, 5s)), std::pair(-1, EBADF));
        EXPECT_EQ(told(qb::io::socket::handle_read_ready(-1, 5s)), std::pair(-1, EINVAL));
    }
    // select() hands its caller sets, which hold no such descriptor: refused, and the sets left alone.
    qb::io::socket const high = opened(true);
    fd_set               readable;
    FD_ZERO(&readable);
    EXPECT_EQ(high.select(&readable, nullptr, nullptr, 1ms), -1);
    EXPECT_EQ(qb::io::socket::get_last_errno(), EINVAL);
}

/**
 * @test A signal does not end the wait on a descriptor past FD_SETSIZE, no more than on a low one
 */
TEST(SocketRefusals, ASignalDoesNotEndAWaitPastTheSets) {
    room_past_the_sets const room;
    ASSERT_TRUE(room.there);
    static std::atomic<int> signals{0};
    signals = 0;
    struct sigaction counts{}, before{};
    counts.sa_handler = [](int) {
        ++signals;
    };
    ASSERT_EQ(::sigaction(SIGUSR1, &counts, &before), 0); // no SA_RESTART
    for (bool const past : {false, true}) {
        SCOPED_TRACE(past ? "a descriptor past FD_SETSIZE" : "a low descriptor");
        qb::io::udp::socket sender;
        ASSERT_TRUE(sender.init());
        qb::io::socket receiver = opened(past, SOCK_DGRAM);
        ASSERT_EQ(receiver.bind("127.0.0.1", 0), 0);
        int const         first  = signals;
        pthread_t const   waiter = ::pthread_self();
        std::atomic<bool> ended{false};
        std::thread       other([&] {
            for (int i = 0; i < 5; ++i) {
                std::this_thread::sleep_for(20ms);
                ::pthread_kill(waiter, SIGUSR1);
            }
            std::this_thread::sleep_for(20ms);
            EXPECT_FALSE(ended) << "a signal ended the wait";
            EXPECT_EQ(sender.write("ping", 4, receiver.local_endpoint()), 4);
        });
        EXPECT_EQ(receiver.handle_read_ready(20s), 1);
        ended = true;
        other.join();
        EXPECT_GE(signals - first, 1);
        // Interrupted until its deadline, the wait ends there.
        std::atomic<bool> stop{false};
        std::thread       storm([&] {
            while (!stop) {
                ::pthread_kill(waiter, SIGUSR1);
                std::this_thread::sleep_for(1ms);
            }
        });
        char              octet;
        EXPECT_EQ(receiver.recv(&octet, 1), 1);
        auto const start = std::chrono::steady_clock::now();
        EXPECT_EQ(receiver.handle_read_ready(50ms), 0);
        EXPECT_EQ(qb::io::socket::get_last_errno(), ETIMEDOUT);
        EXPECT_GE(std::chrono::steady_clock::now() - start, 50ms);
        stop = true;
        storm.join();
    }
    ::sigaction(SIGUSR1, &before, nullptr);
}

#if defined(__linux__)
/**
 * @test A wait past FD_SETSIZE asks the system once, in whole milliseconds rounded up, and never more than it counts
 */
TEST(SocketRefusals, AWaitPastTheSetsAsksForWholeMilliseconds) {
    room_past_the_sets const room;
    ASSERT_TRUE(room.there);
    qb::io::socket const quiet = opened(true, SOCK_DGRAM);
    auto const           asked = [&](qb::duration time, auto const &wait) {
        planned_answers planned;
        wait(time);
        return planned.polls;
    };
    auto const reads = [&](qb::duration time) {
        EXPECT_EQ(quiet.handle_read_ready(time), 0);
    };
    auto const writes = [&](qb::duration time) {
        EXPECT_EQ(quiet.handle_write_ready(time), 1);
    };
    EXPECT_EQ(asked(0s, reads), std::vector{0});
    EXPECT_EQ(asked(-1s, reads), std::vector{0});
    EXPECT_EQ(asked(100us, reads), std::vector{1});
    EXPECT_EQ(asked(1ms, reads), std::vector{1});
    EXPECT_EQ(asked(1001us, reads), std::vector{2});
    EXPECT_EQ(asked(std::chrono::hours{24 * 365}, writes), std::vector{std::numeric_limits<int>::max()});
    EXPECT_EQ(asked(qb::duration::max(), writes), std::vector{std::numeric_limits<int>::max()});
    EXPECT_TRUE(asked(1s,
                      [&](qb::duration time) {
                          qb::io::socket const low = opened(false, SOCK_DGRAM);
                          EXPECT_EQ(low.handle_write_ready(time), 1);
                      })
                    .empty())
        << "select() waits for the others, as before";

    // Interrupted three times, ten milliseconds in: what is asked next is what is left, not the whole again.
    planned_answers planned;
    planned.interrupted_polls = 3;
    EXPECT_EQ(quiet.handle_write_ready(5s), 1);
    ASSERT_EQ(planned.polls.size(), 4u);
    for (int i = 0; i < 4; ++i)
        EXPECT_LE(planned.polls[static_cast<std::size_t>(i)], 5000 - 10 * i) << "wait " << i + 1;
}

/**
 * @test A wait longer than every select() takes is made of several, and goes on until the descriptor is ready
 * @brief macOS refuses more than 100000000 seconds: a wait for as long as it takes answered EINVAL there, data waiting or not.
 */
TEST(SocketRefusals, AWaitLongerThanSelectTakesIsMadeOfSeveral) {
    constexpr long       longest = 100'000'000;
    qb::io::socket const quiet   = opened(false, SOCK_DGRAM); // nothing to read, room to write
    auto const           asked   = [&](qb::duration time, int passed, int answer, auto const &wait) {
        planned_answers planned;
        planned.passed = passed;
        EXPECT_EQ(wait(time), answer);
        if (answer == 0) {
            EXPECT_EQ(qb::io::socket::get_last_errno(), ETIMEDOUT);
        }
        return planned.selects;
    };
    auto const reads = [&](qb::duration time) {
        return quiet.handle_read_ready(time);
    };
    auto const writes = [&](qb::duration time) {
        return quiet.handle_write_ready(time);
    };
    EXPECT_EQ(asked(qb::duration::max(), 0, 1, writes), (std::vector{longest}));
    EXPECT_EQ(asked(qb::duration::max(), 3, 1, writes), (std::vector{longest, longest, longest, longest}));
    EXPECT_EQ(asked(std::chrono::seconds{longest}, 0, 1, writes), (std::vector{longest}));
    EXPECT_EQ(asked(std::chrono::seconds{2 * longest + 7}, 3, 0, reads), (std::vector{longest, longest, 7L}));
    EXPECT_EQ(asked(std::chrono::seconds{longest + 7}, 1, 1, writes), (std::vector{longest, 7L}));
    EXPECT_EQ(asked(2s, 0, 1, writes), (std::vector{2L}));
    EXPECT_EQ(asked(-1s, 0, 0, reads), (std::vector{0L}));
}
#endif
#endif // !_WIN32

// ---------------------------------------------------------------------------
// A timed connect that is refused
// ---------------------------------------------------------------------------

/**
 * @test A timed connect to a port nobody listens on is told refused, when the system knows it, and a list goes on to the next
 * @brief Winsock tells a failed connect in the except set of select() alone, which the wait did not ask: it lasted its whole
 *        time and told WSAETIMEDOUT.
 */
TEST(SocketRefusals, ARefusedTimedConnectIsToldRefused) {
    qb::io::endpoint const nobody = nobody_listens();
    qb::io::tcp::listener  server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);

    auto const          start = std::chrono::steady_clock::now();
    qb::io::tcp::socket client;
    EXPECT_EQ(error_of(client.connect(nobody, 20s)), ECONNREFUSED);
    EXPECT_LT(std::chrono::steady_clock::now() - start, 10s) << "told by the deadline, not by the refusal";

    qb::io::tcp::socket next;
    EXPECT_EQ(error_of(next.connect(std::vector{nobody, server.local_endpoint()}, 40s)), 0);
    EXPECT_EQ(next.peer_endpoint().to_string(), server.local_endpoint().to_string());
    EXPECT_LT(std::chrono::steady_clock::now() - start, 20s) << "the refused address kept its share of the deadline";
}

/**
 * @test A connect that fails closes the descriptor it opened, and no other
 * @brief The socket holds a descriptor after the call only where it held one before, or where the connect is under way; the
 *        error is the connect's. It connects again on the same socket (Huly QB-1424).
 */
TEST(SocketRefusals, AConnectThatFailsClosesTheDescriptorItOpened) {
    qb::io::endpoint const nobody = nobody_listens();
    qb::io::tcp::listener  server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);

    auto const closes = [&](char const *what, auto &&socket, auto const &connects) {
        SCOPED_TRACE(what);
        EXPECT_EQ(error_of(connects(socket)), ECONNREFUSED);
        EXPECT_FALSE(socket.is_open()) << "the descriptor of the refused connect was left";
    };
    closes("connect()", qb::io::tcp::socket{}, [&](auto &socket) { return socket.connect(nobody); });
    closes("connect(), timed", qb::io::tcp::socket{}, [&](auto &socket) { return socket.connect(nobody, 20s); });
#ifdef QB_HAS_SSL
    closes("connect(), TLS", qb::io::tcp::ssl::socket{}, [&](auto &socket) { return socket.connect(nobody); });
    closes("connect(), TLS, timed", qb::io::tcp::ssl::socket{}, [&](auto &socket) { return socket.connect(nobody, "", 20s); });
#endif

    qb::io::tcp::socket client;
    if (int const error = error_of(client.n_connect(nobody)); error != 0) {
        EXPECT_EQ(client.is_open(), qb::io::socket::connect_in_progress(error)) << "error " << error;
    }
    client.close();
    EXPECT_EQ(error_of(client.connect(nobody)), ECONNREFUSED);
    EXPECT_EQ(error_of(client.connect(server.local_endpoint())), 0) << "the socket connects no more";
    EXPECT_TRUE(client.is_open());

#if !defined(_WIN32) // refused at once
    qb::io::tcp::socket nameless;
    EXPECT_EQ(error_of(nameless.n_connect(qb::io::endpoint().as_un("/nonexistent/qb-1424.sock"))), ENOENT);
    EXPECT_FALSE(nameless.is_open()) << "the descriptor of the refused connect was left";
#endif

    qb::io::tcp::socket opened; // by its program: its options, its address, are not the connect's to drop
    ASSERT_EQ(opened.init(), 0);
    auto const descriptor = opened.native_handle();
    EXPECT_EQ(error_of(opened.connect(nobody)), ECONNREFUSED);
    EXPECT_EQ(opened.native_handle(), descriptor);
}

// ---------------------------------------------------------------------------
// A socket connected to itself
// ---------------------------------------------------------------------------

/**
 * @test A TCP connect that reaches the socket itself is refused by every form, and leaves the port free
 * @brief TCP lets a socket connect to the address it is bound to. A client that keeps trying a server of its own machine that
 *        is down is one day given the server's port as its own: it was told connected, read what it wrote, and the server could
 *        not start again. The port is bound here, so that the first connect meets it.
 */
TEST(SocketRefusals, ATcpSocketIsNeverConnectedToItself) {
    for (char const *const address : loopbacks()) {
        SCOPED_TRACE(address);
        auto const refused = [&](char const *what, auto &&socket, auto const &connects) {
            SCOPED_TRACE(what);
            if constexpr (std::is_same_v<std::remove_cvref_t<decltype(socket)>, qb::io::socket>) {
                ASSERT_TRUE(socket.open(std::strchr(address, ':') ? AF_INET6 : AF_INET, SOCK_STREAM, 0));
            }
            ASSERT_EQ(socket.bind(qb::io::endpoint(address, 0)), 0);
            auto const itself = socket.local_endpoint();
            EXPECT_EQ(error_of(connects(socket, itself)), refused_itself(itself));
            EXPECT_EQ(socket.peer_endpoint().len(), 0) << "connected to itself";
#if defined(__linux__)
            EXPECT_TRUE(socket.is_open());
#else
            EXPECT_EQ(socket.is_open(), refused_itself(itself) != ECONNREFUSED) << "open after the system's refusal alone";
#endif
#if defined(__linux__) // where the descriptor serves another connect, which asks for its error
            int left = -1;
            EXPECT_EQ(qb::io::socket::get_optval(socket.native_handle(), SOL_SOCKET, SO_ERROR, left), 0);
            EXPECT_EQ(left, 0) << "the undone connection left its reset to the next";
#endif
            socket.close();
            EXPECT_EQ(held(itself), 0) << "the port is still taken";
            qb::io::tcp::listener server;
            EXPECT_EQ(error_of(server.listen(itself)), 0) << "the server cannot start again";
        };
        using raw = qb::io::socket;
        using tcp = qb::io::tcp::socket;
        refused("socket::connect(endpoint)", raw{}, [](auto &s, auto const &at) { return s.connect(at); });
        refused("socket::connect_n(endpoint, deadline)", raw{}, [](auto &s, auto const &at) { return s.connect_n(at, 5s); });
        refused("connect(endpoint)", tcp{}, [](auto &s, auto const &at) { return s.connect(at); });
        refused("connect(endpoint, deadline)", tcp{}, [](auto &s, auto const &at) { return s.connect(at, 5s); });
        refused("connect(endpoints, deadline)", tcp{}, [](auto &s, auto const &at) { return s.connect(std::vector{at}, 5s); });
        refused("n_connect(endpoint), its end asked", tcp{}, [](auto &s, auto const &at) {
            int const answer = s.n_connect(at);
            if (answer == 0 || !qb::io::socket::connect_in_progress(qb::io::socket::get_last_errno()))
                return answer; // the system's own refusal, where it has one
            EXPECT_EQ(qb::io::socket::handle_write_ready(s.native_handle(), 5s), 1);
            EXPECT_TRUE(qb::io::socket::refuse_self_connection(s.native_handle(), at.port()));
            auto const told = qb::io::socket::get_last_errno();
#if !defined(__linux__)
            s.close(QB_SD_NONE); // what makes it a reset
#endif
            qb::io::socket::set_last_errno(told);
            return -1;
        });
#ifdef QB_HAS_SSL
        using tls = qb::io::tcp::ssl::socket;
        refused("TLS connect(endpoint, host, deadline)", tls{}, [](auto &s, auto const &at) {
            auto const answer = s.connect(at, "", 5s);
            EXPECT_EQ(s.ssl_handle(), nullptr) << "a TLS handshake with itself";
            return answer;
        });
#endif
    }
}

/**
 * @test A connection between two sockets is no such thing, though they have one port: nor is a datagram socket's association
 */
TEST(SocketRefusals, AConnectionFromTheSamePortOfAnotherAddressStands) {
#if defined(__linux__) || defined(_WIN32) // where the whole of 127/8 is this host
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket client;
    ASSERT_EQ(client.bind(qb::io::endpoint("127.0.0.2", server.local_endpoint().port())), 0);
    EXPECT_EQ(error_of(client.connect(server.local_endpoint(), 5s)), 0);
    EXPECT_EQ(client.peer_endpoint().to_string(), server.local_endpoint().to_string());
#endif
    qb::io::socket datagrams;
    ASSERT_TRUE(datagrams.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(datagrams.bind("127.0.0.1", 0), 0);
    EXPECT_EQ(error_of(datagrams.connect(datagrams.local_endpoint())), 0) << "a datagram socket may send to itself";
    EXPECT_EQ(datagrams.send("self", 4), 4);
    char buffer[8] = {};
    EXPECT_EQ(datagrams.recv(buffer, sizeof(buffer)), 4);
}

/**
 * @test Whether a socket is connected to itself, answered no, leaves the last error as it was, whichever question failed
 */
TEST(SocketRefusals, ASocketThatIsNotConnectedToItselfKeepsTheLastError) {
    auto const asked = [](socket_type s, unsigned short port) {
        qb::io::socket::set_last_errno(ETIMEDOUT);
        EXPECT_FALSE(qb::io::socket::refuse_self_connection(s, port));
        return qb::io::socket::get_last_errno();
    };
    qb::io::tcp::listener server;
    ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket client;
    ASSERT_EQ(client.connect(server.local_endpoint()), 0);
    EXPECT_EQ(asked(client.native_handle(), server.local_endpoint().port()), ETIMEDOUT) << "connected to a server";
    qb::io::tcp::socket bound;
    ASSERT_EQ(bound.bind(qb::io::endpoint("127.0.0.1", 0)), 0);
    EXPECT_EQ(asked(bound.native_handle(), bound.local_endpoint().port()), ETIMEDOUT) << "not connected";
    EXPECT_EQ(asked(qb::io::inet::invalid_socket, 1), ETIMEDOUT) << "no socket";
}

#if defined(__linux__)
/**
 * @test On Linux the refused socket is one a refusal leaves: its descriptor connects again, and the port the SYSTEM gave it
 *       is the server's while it is still open. An ordinary connect asks the system one name more.
 */
TEST(SocketRefusals, ASocketGivenTheServersPortTriesAgain) {
    std::uint16_t port = 0;
    {
        qb::io::tcp::socket free_one;
        ASSERT_EQ(free_one.bind(qb::io::endpoint("127.0.0.1", 0)), 0);
        port = free_one.local_endpoint().port();
    }
    qb::io::endpoint const at("127.0.0.1", port);
    qb::io::tcp::socket    client;
    ASSERT_EQ(client.init(AF_INET), 0);
    constexpr int local_port_range = 51; // IP_LOCAL_PORT_RANGE, Linux 6.3: the ports connect() chooses from
    if (client.set_optval(IPPROTO_IP, local_port_range, (static_cast<std::uint32_t>(port) << 16u) | port) != 0)
        GTEST_SKIP() << "this kernel lets no socket choose the range of its local ports (error " << errno << ")";
    EXPECT_EQ(error_of(client.connect(at, 5s)), ECONNREFUSED);
    ASSERT_TRUE(client.is_open());
    int const             descriptor = client.native_handle();
    qb::io::tcp::listener server;
    ASSERT_EQ(error_of(server.listen(at)), 0) << "the server's port is still the client's";
    ASSERT_EQ(client.set_optval(IPPROTO_IP, local_port_range, std::uint32_t{0}), 0);
    planned_answers noted;
    EXPECT_EQ(error_of(client.connect(at, 5s)), 0);
    EXPECT_EQ(noted.names, 2) << "the open socket's family, then whether it reached itself";
    EXPECT_EQ(client.native_handle(), descriptor);
    qb::io::tcp::socket fresh;
    noted.names = 0;
    EXPECT_EQ(error_of(fresh.connect(at, 5s)), 0);
    EXPECT_EQ(noted.names, 1);
}
#endif

// ---------------------------------------------------------------------------
// The loop's connects: both refusals again, through each of its doors
// ---------------------------------------------------------------------------

namespace socket_refusals_test {

/// A STARTTLS negotiator that keeps the plaintext, and counts how often it was asked.
struct keeps_plaintext {
    static constexpr bool enabled = true;
    static inline int     asked   = 0;
    qb::io::async::tcp::starttls_action
    advance(qb::io::tcp::socket &, int) {
        ++asked;
        return qb::io::async::tcp::starttls_action::keep_plaintext;
    }
};

struct plain_door {
    using socket                        = qb::io::tcp::socket;
    static constexpr char const *name   = "plain";
    static constexpr bool        secure = false; ///< a handshake follows the TCP connect
    static void
    connect(qb::io::uri const &to, auto done) {
        qb::io::async::tcp::connect<socket>(to, std::move(done), 5s);
    }
    static void
    connect(socket own, qb::io::uri const &to, auto done) {
        qb::io::async::tcp::connect(std::move(own), to, std::move(done), 5s);
    }
};

#ifdef QB_HAS_SSL
struct tls_door {
    using socket                        = qb::io::tcp::ssl::socket;
    static constexpr char const *name   = "tls";
    static constexpr bool        secure = true;
    static void
    connect(qb::io::uri const &to, auto done) {
        qb::io::async::tcp::connect<socket>(to, std::move(done), 5s, false);
    }
    static void
    connect(socket own, qb::io::uri const &to, auto done) {
        qb::io::async::tcp::connect(std::move(own), to, std::move(done), 5s, false);
    }
};

struct starttls_door {
    using socket                        = qb::io::tcp::ssl::socket;
    static constexpr char const *name   = "starttls";
    static constexpr bool        secure = false; // its negotiator keeps the plaintext
    static void
    connect(qb::io::uri const &to, auto done) {
        qb::io::async::tcp::starttls_connect<socket, keeps_plaintext>(to, std::move(done), 5s, false);
    }
    static void
    connect(socket own, qb::io::uri const &to, auto done) {
        qb::io::async::tcp::starttls_connect<socket, keeps_plaintext>(std::move(own), to, std::move(done), 5s);
    }
};

using loop_doors = ::testing::Types<plain_door, tls_door, starttls_door>;
#else
using loop_doors = ::testing::Types<plain_door>;
#endif

struct door_name {
    template <typename Door>
    static std::string
    GetName(int) {
        return Door::name;
    }
};

/// How a connect of the loop ended.
struct loop_end {
    int             calls = 0;
    bool            open  = false;
    std::string     peer;
    std::error_code told;
};

template <typename Door>
class LoopConnects : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::async::init();
        keeps_plaintext::asked = 0;
    }
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }

    std::function<void()> in_completion; ///< what the completion does last

    /// Begins a connect; its end is written in what this returns.
    template <typename... To>
    [[nodiscard]] std::shared_ptr<loop_end>
    begin(To &&...to) {
        auto end = std::make_shared<loop_end>();
        Door::connect(std::forward<To>(to)..., [this, end](auto &&given, std::error_code const &error) {
            ++end->calls;
            end->open = given.is_open();
            end->peer = given.peer_endpoint().to_string();
            end->told = error;
            if (in_completion)
                in_completion();
        });
        return end;
    }

    static void
    wait_for(std::shared_ptr<loop_end> const &end) {
        EXPECT_TRUE(qb::io::test::pump_until([&] { return end->calls > 0; }, 10s)) << "the connect never completed";
        EXPECT_EQ(end->calls, 1);
        EXPECT_EQ(end->open, !end->told) << end->told.message();
    }

    static void
    expect_refused(loop_end const &end, int error) {
        EXPECT_FALSE(end.open) << "told connected";
        EXPECT_EQ(end.told, std::error_code(error, std::system_category())) << end.told.message();
        EXPECT_EQ(keeps_plaintext::asked, 0) << "a negotiation began on a connect that was refused";
    }
};

} // namespace socket_refusals_test

TYPED_TEST_SUITE(LoopConnects, loop_doors, door_name);

/**
 * @test A socket handed over with the address it is to reach as its own is refused, and its port is free in the completion
 */
TYPED_TEST(LoopConnects, ASocketIsNeverConnectedToItself) {
    for (char const *const address : loopbacks()) {
        SCOPED_TRACE(address);
        typename TypeParam::socket own;
        ASSERT_EQ(own.bind(qb::io::endpoint(address, 0)), 0);
        auto const            itself = own.local_endpoint();
        qb::io::tcp::listener server;
        int                   taken = -1, listening = -1;
        auto const            asked = [&] {
            taken     = held(itself);
            listening = error_of(server.listen(itself));
        };
        bool const undone   = refused_itself(itself) == ECONNREFUSED;
        this->in_completion = undone ? std::function<void()>(asked) : nullptr;
        auto const end      = this->begin(std::move(own), qb::io::uri("tcp://" + itself.to_string()));
        this->wait_for(end);
        this->expect_refused(*end, refused_itself(itself));
        if (!undone) // the system's refusal: the socket is closed after its completion, as for any
            asked();
        EXPECT_EQ(taken, 0) << "the port is still taken";
        EXPECT_EQ(listening, 0) << "the server cannot start again";
    }
}

#if defined(__linux__) || defined(_WIN32)
/**
 * @test A connect to a Unix server whose backlog is full is told the refusal as it came
 * @brief On Linux the would-block was taken for a connect under way: the socket polls writable, its SO_ERROR reads 0, and the
 *        completion was handed an open socket that is not connected, and no error.
 */
TYPED_TEST(LoopConnects, AFullUnixBacklogIsToldAsItCame) {
    full_backlog full("full-loop");
    ASSERT_EQ(full.refused_with, full_backlog_error);
    auto const end = this->begin(qb::io::uri(full.at.uri()));
    this->wait_for(end);
    this->expect_refused(*end, full_backlog_error);
}
#endif

#if defined(__linux__)
/**
 * @test An address refused either way leaves its place to the next address of its name; each connect made asks one name
 */
TYPED_TEST(LoopConnects, ARefusedAddressLeavesItsPlaceToTheNext) {
    for (bool const itself : {false, true}) {
        SCOPED_TRACE(itself ? "the first address is the socket's own" : "the first address is refused with a would-block");
        qb::io::tcp::listener server;
        ASSERT_EQ(server.listen_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(server.set_nonblocking(true), 0);
        auto const      next = server.local_endpoint();
        planned_answers planned;
        planned.own_ports       = itself ? 1 : 0;
        auto const          end = this->begin(qb::io::uri(std::string("tcp://") + two_addresses + ":" + std::to_string(next.port())));
        qb::io::tcp::socket taken;
        EXPECT_TRUE(qb::io::test::pump_until([&] { return server.accept(taken) == 0 || end->calls > 0; }, 10s));
        EXPECT_TRUE(taken.is_open() || server.accept(taken) == 0) << "the next address was not tried";
        if (TypeParam::secure)
            taken.close(); // it has no TLS: the handshake ends there
        this->wait_for(end);
        EXPECT_EQ(planned.told, itself ? 0 : 1) << "the first address was not tried";
        EXPECT_EQ(planned.own_ports, 0);
        EXPECT_EQ(planned.names, itself ? 2 : 1) << "one for each connect that was made";
        EXPECT_EQ(end->open, !TypeParam::secure);
        if (end->open) {
            EXPECT_EQ(end->peer, next.to_string());
        }
    }
}

/**
 * @test A connect that is made at once is judged so too: the answer of the socket's own connect
 */
TYPED_TEST(LoopConnects, AConnectMadeAtOnceToItselfIsRefused) {
    std::uint16_t port = 0;
    {
        qb::io::tcp::socket free_one;
        ASSERT_EQ(free_one.bind(qb::io::endpoint("127.0.0.1", 0)), 0);
        port = free_one.local_endpoint().port();
    }
    planned_answers planned;
    planned.at_once   = true;
    planned.own_ports = 1;
    auto const end    = this->begin(qb::io::uri("tcp://127.0.0.1:" + std::to_string(port)));
    this->wait_for(end);
    EXPECT_EQ(planned.told, 1) << "the connect was not made at once";
    this->expect_refused(*end, ECONNREFUSED);
}
#endif

#if defined(__linux__) || defined(_WIN32)
namespace socket_refusals_test {

/// One connect of the loop, by coroutine; its failure thrown, as a retry policy counts one.
qb::io::async::task<qb::io::tcp::socket>
connect_or_throw(qb::io::uri remote) {
    auto connecting = qb::io::async::tcp::connect(remote, 2s);
    auto socket     = co_await connecting;
    if (!socket)
        throw std::system_error(connecting.error());
    co_return std::move(*socket);
}

} // namespace socket_refusals_test

/**
 * @test A retry policy counts a full Unix backlog as a failure, and connects once the server takes a connection
 */
TEST(SocketRefusals, ARetryPolicyCountsAFullUnixBacklogAsAFailure) {
    qb::io::async::init();
    full_backlog full("full-retry");
    ASSERT_EQ(full.refused_with, full_backlog_error);
    std::vector<std::error_code>       failures;
    qb::io::tcp::socket                accepted;
    std::optional<qb::io::tcp::socket> got;
    bool                               done = false;
    qb::io::async::retry_policy        policy{.max_attempts = 5, .base_delay = 5ms};
    policy.on_retry = [&](std::size_t, std::exception const &failure) {
        auto const *const told = dynamic_cast<std::system_error const *>(&failure);
        failures.push_back(told ? told->code() : std::error_code{});
        if (failures.size() == 2)
            accepted = full.server.accept(); // the server takes one: there is room for the third attempt
    };
    auto const attempt = [&] {
        return connect_or_throw(qb::io::uri(full.at.uri()));
    };
    qb::io::async::coro_scheduler().spawn([&]() -> qb::io::async::task<void> {
        got  = co_await qb::io::async::with_retry(attempt, policy);
        done = true;
    });
    EXPECT_TRUE(qb::io::test::pump_until([&] { return done; }, 10s)) << "the retried connect never ended";
    std::error_code const refused(full_backlog_error, std::system_category());
    EXPECT_EQ(failures, (std::vector{refused, refused}));
    ASSERT_TRUE(got.has_value());
    EXPECT_NE(got->peer_endpoint().len(), 0) << "the policy was handed a socket that is not connected";
    EXPECT_EQ(got->write("hello", 5), 5);
    qb::io::async::run_for(5ms);
    qb::io::async::listener::current.reset_coro_scheduler();
    qb::io::async::listener::current.clear();
}
#endif
