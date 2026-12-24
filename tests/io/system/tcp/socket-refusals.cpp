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
 *    non-blocking connect to a Unix socket whose server's backlog is full, and the socket is not connected.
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
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/socket.h>
#endif

#if !defined(_WIN32)
#include <dlfcn.h>
#include <poll.h>
#endif

using namespace std::chrono_literals;

namespace socket_refusals_test {

/// A path for a Unix socket of one case, its file removed before and after.
struct unix_path {
    explicit unix_path(std::string const &name)
        : path((std::filesystem::temp_directory_path() / ("qb-sr-" + std::to_string(pid()) + "-" + name)).string()) {
        remove();
    }
    unix_path(unix_path const &)            = delete;
    unix_path &operator=(unix_path const &) = delete;
    ~unix_path() {
        remove();
    }
    void
    remove() const noexcept {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    static long
    pid() noexcept {
#if defined(_WIN32)
        return static_cast<long>(::GetCurrentProcessId());
#else
        return static_cast<long>(::getpid());
#endif
    }
    std::string path;
};

/// The error of a call that answered -1; 0 for one that succeeded.
[[maybe_unused]] int
error_of(int answer) noexcept {
    return answer == 0 ? 0 : qb::io::socket::get_last_errno();
}

#if defined(__linux__)

/// A Unix server with no room left in its backlog: the next non-blocking connect is refused with a would-block.
struct full_backlog {
    explicit full_backlog(std::string const &name)
        : at(name) {
        if (server.listen_un(at.path) != 0 || ::listen(server.native_handle(), 0) != 0)
            return;
        for (int i = 0; i < 64 && refused_with == 0; ++i) {
            qb::io::socket client;
            if (!client.open(AF_UNIX, SOCK_STREAM, 0))
                return;
            if (client.connect_n(qb::io::endpoint().as_un(at.path.c_str())) == 0)
                waiting.push_back(std::move(client));
            else
                refused_with = errno;
        }
    }
    unix_path                   at;
    qb::io::tcp::listener       server;
    std::vector<qb::io::socket> waiting;
    int                         refused_with = 0; ///< what the system answered the connect that found no room
};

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
 * @test A connect to a Unix server whose backlog is full is told its refusal, by every form that waits for its end
 * @brief Linux answers it EAGAIN, and nothing is under way: the socket stays unconnected, polls writable, its SO_ERROR 0.
 *        The timed connects took the answer for a connect under way and told a success; the socket's first write failed.
 */
TEST(SocketRefusals, AConnectToAFullUnixBacklogIsToldAsItCame) {
    full_backlog full("full");
    ASSERT_EQ(full.refused_with, EAGAIN) << "this system answers a full backlog otherwise";
    qb::io::uri const      remote("unix://" + full.at.path);
    qb::io::endpoint const at = qb::io::endpoint().as_un(full.at.path.c_str());

    qb::io::socket raw;
    ASSERT_TRUE(raw.open(AF_UNIX, SOCK_STREAM, 0));
    EXPECT_EQ(error_of(raw.connect_n(at, 2s)), EAGAIN);
    EXPECT_EQ(raw.peer_endpoint().len(), 0) << "connected after all";
    EXPECT_EQ(raw.test_nonblocking(), 0) << "a timed connect leaves the socket blocking, refused or not";

    auto const refused = [](char const *what, std::function<int(qb::io::tcp::socket &)> const &connects) {
        qb::io::tcp::socket client;
        EXPECT_EQ(error_of(connects(client)), EAGAIN) << what;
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
    qb::io::tcp::socket accepted;
    ASSERT_EQ(full.server.accept(accepted), 0);
    qb::io::tcp::socket admitted;
    EXPECT_EQ(error_of(admitted.connect(remote, 2s)), 0);
    EXPECT_NE(admitted.peer_endpoint().len(), 0);
}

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

#ifdef QB_HAS_SSL
/**
 * @test The TLS socket's connects tell the same refusal, and mint no TLS session on a socket that is not connected
 */
TEST(SocketRefusals, ATlsConnectToAFullUnixBacklogIsToldAsItCame) {
    full_backlog full("full-tls");
    ASSERT_EQ(full.refused_with, EAGAIN);
    qb::io::uri const      remote("unix://" + full.at.path);
    qb::io::endpoint const at      = qb::io::endpoint().as_un(full.at.path.c_str());
    auto const             refused = [](char const *what, std::function<int(qb::io::tcp::ssl::socket &)> const &connects) {
        qb::io::tcp::ssl::socket client;
        client.set_insecure();
        EXPECT_EQ(error_of(connects(client)), EAGAIN) << what;
        EXPECT_EQ(client.ssl_handle(), nullptr) << what << ": a TLS session on a socket that is not connected";
        EXPECT_EQ(client.peer_endpoint().len(), 0) << what << ": connected after all";
    };
    refused("connect(uri, deadline)", [&](auto &client) { return client.connect(remote, 2s); });
    refused("connect(endpoint, host, deadline)", [&](auto &client) { return client.connect(at, "", 2s); });
    refused("n_connect(uri)", [&](auto &client) { return client.n_connect(remote); });
    refused("n_connect(endpoint, host)", [&](auto &client) { return client.n_connect(at, ""); });
}
#endif

#endif // __linux__
