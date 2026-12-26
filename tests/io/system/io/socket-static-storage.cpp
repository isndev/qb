/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/io/socket-static-storage.cpp
 * @brief The constructor of a global object, before `main`, and its destructor, after it, open a socket, resolve a name
 *        and exchange over a connection as `main` does (Huly QB-1331).
 *
 * Windows refuses a socket to a process that has not started Winsock, and an object of qb-io's own with static storage
 * started it: a global object of the program constructed before that one opened no socket and resolved no name (10093,
 * WSANOTINITIALISED). At exit, a build without TLS ended Winsock as that object was destroyed: the sockets of an object
 * destroyed after it were closed under it, and it opened no other. POSIX has nothing to start nor to end, and holds the
 * same cases.
 *
 * One request that finds Winsock not started starts it for the next ones: each has a child process of its own, this
 * binary again, whose global object reads in its environment which one to make, and when. What the child was answered is
 * compared with what `main` is.
 *
 * The object comes before qb-io's own: under Microsoft's ABI by `init_seg`, elsewhere by the link order, this file before
 * the static library. That it does is asked of Windows itself: Winsock is not started when its constructor runs. With a
 * shared library it is, by the library's own initialisation, and the cases are skipped.
 */

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ostream>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include <qb/ev/ev.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/udp/socket.h>

#include "../../shared/static_exit_support.h"

#if defined(_MSC_VER)
#pragma warning(disable : 4073) // it says what the next line asks for: this file's objects before every other's
#pragma init_seg(lib)
#endif

namespace socket_static_storage_test {

using qb::io::test::static_exit::stderr_is;

constexpr char kAsked[] = "QB_SOCKET_STATIC_STORAGE"; ///< the child's environment: when, then what

[[nodiscard]] std::string
refused(int const error = qb::io::socket::get_last_errno()) {
    return "refused, error " + std::to_string(error);
}

/// Both ends of a connection of this process to itself.
struct connection {
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   near_end;
    qb::io::tcp::socket   far_end;

    [[nodiscard]] bool
    make() {
        return listener.listen_v4(0, "127.0.0.1") == 0 && near_end.connect_v4("127.0.0.1", listener.local_endpoint().port()) == 0
               && listener.accept(far_end) == 0;
    }

    [[nodiscard]] std::string
    exchange() const {
        char read[4] = {};
        if (near_end.write("ping", 4) != 4)
            return refused();
        // What was written may not be readable yet on a loopback connection (macOS): a would-block is asked again.
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        int        got = far_end.read(read, sizeof read);
        while (got < 0 && qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()) && std::chrono::steady_clock::now() < end)
            got = far_end.read(read, sizeof read);
        return got == 4 ? "read " + std::string(read, sizeof read) : refused();
    }
};

std::string
open() {
    qb::io::socket s;
    return s.open(AF_INET, SOCK_STREAM, 0) ? "opened" : refused();
}

#if defined(_WIN32)
std::string
open_ex() {
    qb::io::socket s;
    return s.open_ex(AF_INET, SOCK_STREAM, 0) ? "opened" : refused();
}
#endif

std::string
tcp_socket() {
    qb::io::tcp::socket s;
    return s.init() == 0 ? "opened" : refused();
}

std::string
udp_socket() {
    qb::io::udp::socket s;
    return s.init() ? "opened" : refused();
}

std::string
resolve() {
    std::vector<qb::io::endpoint> found;
    const int                     answer = qb::io::socket::resolve_v4(found, "localhost", 80);
    return answer == 0 && !found.empty() ? found.front().to_string() : refused(answer);
}

std::string
resolve_endpoints() {
    std::error_code ec;
    const auto      found = qb::io::tcp::resolve_endpoints(AF_INET, "127.0.0.1", 80, ec);
    return found.size() == 1 ? found.front().to_string() : refused(ec.value());
}

/// The families of the host's own addresses. A refusal is told by the last error alone: the call answers none.
std::string
own_addresses() {
    qb::io::socket::set_last_errno(0);
    const int families = qb::io::socket::getipsv();
#if defined(_WIN32)
    if (qb::io::socket::get_last_errno() == WSANOTINITIALISED)
        return refused();
#endif
    return "families " + std::to_string(families);
}

std::string
exchange() {
    connection both;
    return both.make() ? both.exchange() : refused();
}

/// A loop made there tells what a socket of its own receives.
std::string
loop() {
    connection both;
    if (!both.make())
        return refused();
    struct ev_loop *const made = ev_loop_new(EVFLAG_AUTO);
    if (made == nullptr)
        return "no loop";
    ev_io      watcher;
    int        told    = 0;
    auto const on_read = [](struct ev_loop *l, ev_io *w, int) {
        ++*static_cast<int *>(w->data);
        ev_break(l, EVBREAK_ALL);
    };
#if defined(_WIN32)
    ev_io_init_sock(&watcher, on_read, both.far_end.native_handle(), EV_READ);
#else
    ev_io_init(&watcher, on_read, both.far_end.native_handle(), EV_READ);
#endif
    watcher.data = &told;
    ev_io_start(made, &watcher);
    const bool sent = both.near_end.write("ping", 4) == 4;
    if (sent)
        ev_run(made, 0);
    ev_io_stop(made, &watcher);
    ev_loop_destroy(made);
    return sent && told == 1 ? "told" : "not told";
}

struct request {
    char const *name;
    std::string (*ask)();

    friend std::ostream &
    operator<<(std::ostream &out, request const &r) {
        return out << r.name;
    }
};

constexpr request requests[] = {
    {"Open", &open},
#if defined(_WIN32)
    {"OpenEx", &open_ex},
#endif
    {"TcpSocket", &tcp_socket},
    {"UdpSocket", &udp_socket},
    {"Resolve", &resolve},
    {"ResolveEndpoints", &resolve_endpoints},
    {"OwnAddresses", &own_addresses},
    {"Exchange", &exchange},
    {"Loop", &loop},
};

[[nodiscard]] std::string
ask(std::string const &name) {
    for (auto const &r : requests)
        if (name == r.name)
            return r.ask();
    return "no such request";
}

/// Nothing served a socket to this process yet. On POSIX the question has no meaning: whoever asks is the first.
[[nodiscard]] bool
nobody_started_the_sockets() {
#if defined(_WIN32)
    const SOCKET s = ::WSASocketW(AF_INET, SOCK_STREAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (s == INVALID_SOCKET)
        return ::WSAGetLastError() == WSANOTINITIALISED;
    ::closesocket(s);
    return false;
#else
    return true;
#endif
}

void
say(char const *const when, std::string const &answer) {
    std::fprintf(stderr, "%s: %s\n", when, answer.c_str());
    std::fflush(stderr);
}

struct component {
    bool        first; ///< its constructor ran before qb-io's static objects
    std::string asked; ///< what its destructor asks, in a child that is told to end
    std::string answered;
    bool        kept_made = false;
    bool        ending    = false;
    connection  kept;

    component()
        : first(nobody_started_the_sockets()) {
        char const *const given = std::getenv(kAsked);
        std::string const text  = given == nullptr ? "" : given;
        const auto        space = text.find(' ');
        if (space == std::string::npos)
            return;
        if (text.compare(0, space, "constructor") == 0)
            answered = ask(text.substr(space + 1));
        else
            asked = text.substr(space + 1);
        if (asked == "Kept")
            kept_made = kept.make();
    }
    component(component const &)            = delete;
    component &operator=(component const &) = delete;
    ~component() {
        if (!ending)
            return;
        if (asked == "Kept")
            say("destructor", kept_made ? kept.exchange() : "no connection was made");
        else
            say("destructor", ask(asked));
    }
};
component global_object;

/// What the children of a case are asked.
class asked_of_a_child {
public:
    explicit asked_of_a_child(std::string const &when_and_what) {
        GTEST_FLAG_SET(death_test_style, "threadsafe"); // a child runs its static initialisation again: never a fork
        set(when_and_what.c_str());
    }
    asked_of_a_child(asked_of_a_child const &)            = delete;
    asked_of_a_child &operator=(asked_of_a_child const &) = delete;
    ~asked_of_a_child() {
        set("");
    }

private:
    static void
    set(char const *const value) {
#if defined(_WIN32)
        ::_putenv_s(kAsked, value);
#else
        ::setenv(kAsked, value, 1);
#endif
    }
};

#define SKIP_UNLESS_FIRST()   \
    if (!global_object.first) \
    GTEST_SKIP() << "Winsock was started before this program's objects were constructed (a shared qb-io)"

class SocketStaticStorage : public ::testing::TestWithParam<request> {};

TEST_P(SocketStaticStorage, AConstructorBeforeMainIsServedAsMainIs) {
    SKIP_UNLESS_FIRST();
    const std::string from_main = GetParam().ask();
    ASSERT_EQ(from_main.find("refused"), std::string::npos) << from_main;
    const asked_of_a_child child(std::string("constructor ") + GetParam().name);
    EXPECT_EXIT(
        {
            say("constructor", global_object.answered);
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), stderr_is("constructor: " + from_main + "\n"));
}

TEST_P(SocketStaticStorage, ADestructorAfterMainIsServedAsMainIs) {
    SKIP_UNLESS_FIRST();
    const std::string from_main = GetParam().ask();
    ASSERT_EQ(from_main.find("refused"), std::string::npos) << from_main;
    const asked_of_a_child child(std::string("destructor ") + GetParam().name);
    EXPECT_EXIT(
        {
            global_object.ending = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), stderr_is("destructor: " + from_main + "\n"));
}

INSTANTIATE_TEST_SUITE_P(Sockets, SocketStaticStorage, ::testing::ValuesIn(requests),
                         [](::testing::TestParamInfo<request> const &i) { return std::string(i.param.name); });

TEST(SocketStaticStorageKept, AConnectionMadeBeforeMainServesTheDestructorThatRunsAfterIt) {
    SKIP_UNLESS_FIRST();
    const asked_of_a_child child("destructor Kept");
    EXPECT_EXIT(
        {
            global_object.ending = true;
            std::exit(0);
        },
        ::testing::ExitedWithCode(0), stderr_is("destructor: read ping\n"));
}

} // namespace socket_static_storage_test
