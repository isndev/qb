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
 *    nothing is created, and neither the socket at the path cut to what fits nor a connected socket's peer hears of it.
 *
 * The answers are the system's wherever it gives them. The three that no host gives on demand -- a connect interrupted,
 * an IPv4 address refused with a would-block, a name with two addresses -- come from this binary's own `connect()` and
 * `getaddrinfo()`, on Linux: for the cases that ask for them, on the thread that asks; the system's otherwise.
 */

#include <cerrno>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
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
#include <dlfcn.h>
#include <poll.h>
#endif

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

/// The error of a call that answered -1; 0 for one that succeeded.
[[maybe_unused]] int
error_of(int answer) noexcept {
    return answer == 0 ? 0 : qb::io::socket::get_last_errno();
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
    bool interrupted = false; ///< a connect that the system started is told interrupted
    int  told        = 0;     ///< how many connects had a planned answer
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
    if (plan != nullptr && address != nullptr && address->sa_family == AF_INET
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
    return answer;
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

#ifdef QB_HAS_SSL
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
#endif // Linux, Windows
