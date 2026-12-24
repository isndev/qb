/**
 * @file system/io/descriptor-inheritance.cpp
 * @brief A program this process launches is given none of the descriptors qb opened, unless this process says so.
 *
 * In 3.3.0 a launched program had each socket and file of qb: once its parent was gone it still kept the listening port,
 * so that a server started again did not get it, and a connection's peer did not see the end (Huly QB-1284).
 *
 * On POSIX this binary is launched again and says what it was given. The parent first moves its descriptors to numbers
 * the child has no reason to use by itself (from `kFirst` on), and the child, before `main()`, writes the numbers open
 * from there on into a pipe, then ends. The pipe has such a number too and is given on purpose: a child that does not
 * name it has not looked. What this process was itself given by the one that launched it, the child has too: it is left
 * out. On Windows the mark a handle carries is read: CreateProcess() gives a child the marked ones.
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
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/system/file.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/udp/socket.h>

#include "../../shared/unix_socket_path.h"

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace descriptor_inheritance_test {

/// A descriptor of this process and what it is, as a case names it.
struct opened {
    std::string   what;
    ::socket_type descriptor;
};

using names = std::vector<std::string>;

#if defined(_WIN32)

[[nodiscard]] HANDLE
handle_of(::socket_type const descriptor) {
    return reinterpret_cast<HANDLE>(descriptor);
}

[[nodiscard]] ::socket_type
descriptor_of(qb::io::sys::file const &file) {
    return static_cast<::socket_type>(::_get_osfhandle(file.native_handle()));
}

/// What a program that wants a child to have one does.
[[nodiscard]] bool
hand_on(::socket_type const descriptor) {
    return ::SetHandleInformation(handle_of(descriptor), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) != FALSE;
}

[[nodiscard]] bool
keep_here(::socket_type const descriptor) {
    return ::SetHandleInformation(handle_of(descriptor), HANDLE_FLAG_INHERIT, 0) != FALSE;
}

/// Those of `here` that a child is given.
[[nodiscard]] names
given_to_a_child(std::vector<opened> const &here) {
    names given;
    for (auto const &one : here) {
        DWORD marks = 0;
        if (!::GetHandleInformation(handle_of(one.descriptor), &marks))
            ADD_FAILURE() << one.what << ": not a handle, error " << ::GetLastError();
        else if ((marks & HANDLE_FLAG_INHERIT) != 0)
            given.push_back(one.what);
    }
    return given;
}

struct high_numbers {}; // a mark is read whatever the handle's number

#else

/// No descriptor of a program that has just started: three streams, and the few a sanitizer or a C library keeps.
constexpr int kFirst = 64;
/// One past the last number looked at.
constexpr int kEnd = 1024;
/// Set for the child alone: the number of the pipe it answers on.
constexpr char const *kAnswerOn = "QB_TEST_DESCRIPTORS_GIVEN";

[[nodiscard]] std::vector<int>
open_from_first() {
    std::vector<int> open;
    for (int number = kFirst; number < kEnd; ++number)
        if (::fcntl(number, F_GETFD) != -1)
            open.push_back(number);
    return open;
}

/// The child: before `main()`, so before a case opens anything.
[[maybe_unused]] bool const is_no_child = [] {
    char const *const answer_on = std::getenv(kAnswerOn);
    if (answer_on == nullptr)
        return true;
    std::string answer;
    for (int const number : open_from_first())
        answer += std::to_string(number) + ' ';
    const auto written = ::write(std::atoi(answer_on), answer.data(), answer.size());
    ::_exit(written == static_cast<ssize_t>(answer.size()) ? 0 : 1);
}();

/// What the program that launched this one gave it: no descriptor of qb's. Read before `main()` as well, not by each case:
/// what qb had left open in an earlier one would be taken for it.
std::vector<int> const from_the_launcher = open_from_first();

[[nodiscard]] bool
is_from_the_launcher(int const number) {
    return std::find(from_the_launcher.begin(), from_the_launcher.end(), number) != from_the_launcher.end();
}

[[nodiscard]] ::socket_type
descriptor_of(qb::io::sys::file const &file) {
    return file.native_handle();
}

/// What a program that wants a child to have one does.
[[nodiscard]] bool
hand_on(int const descriptor) {
    return ::fcntl(descriptor, F_SETFD, 0) == 0;
}

[[nodiscard]] bool
keep_here(int const descriptor) {
    return ::fcntl(descriptor, F_SETFD, FD_CLOEXEC) == 0;
}

/// While it lives, the numbers under `kFirst` are taken: what is opened gets one from there on.
class high_numbers {
public:
    high_numbers() {
        for (int number = ::open("/dev/null", O_RDONLY | O_CLOEXEC); number != -1;) {
            if (number >= kFirst) {
                ::close(number);
                break;
            }
            _taken.push_back(number);
            number = ::fcntl(number, F_DUPFD_CLOEXEC, 0);
        }
    }
    high_numbers(high_numbers const &)            = delete;
    high_numbers &operator=(high_numbers const &) = delete;
    ~high_numbers() {
        for (int const number : _taken)
            ::close(number);
    }

private:
    std::vector<int> _taken;
};

/// Those of `here` that a child is given, and by its number any other from `kFirst` on but the launcher's.
[[nodiscard]] names
given_to_a_child(std::vector<opened> const &here) {
    int answer[2];
    if (::pipe(answer) != 0 || !keep_here(answer[0])) {
        ADD_FAILURE() << "no pipe";
        return {};
    }
    const std::string   answer_on = std::string(kAnswerOn) + '=' + std::to_string(answer[1]);
    std::vector<char *> environment;
    for (char **variable = environ; *variable != nullptr; ++variable)
        environment.push_back(*variable);
    environment.push_back(const_cast<char *>(answer_on.c_str()));
    environment.push_back(nullptr);
    const std::string self        = qb::io::sys::self_path().string();
    char *const       arguments[] = {const_cast<char *>(self.c_str()), nullptr};

    pid_t     child    = -1;
    int const launched = ::posix_spawn(&child, self.c_str(), nullptr, nullptr, arguments, environment.data());
    ::close(answer[1]);
    std::string text;
    if (launched == 0) {
        char part[512];
        for (ssize_t size; (size = ::read(answer[0], part, sizeof(part))) > 0;)
            text.append(part, static_cast<std::size_t>(size));
        int ended = -1;
        EXPECT_EQ(::waitpid(child, &ended, 0), child);
        EXPECT_TRUE(WIFEXITED(ended) && WEXITSTATUS(ended) == 0) << "the child ended with " << ended;
    }
    ::close(answer[0]);
    EXPECT_EQ(launched, 0) << "no child: error " << launched;

    names given;
    bool  looked = false;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t const end    = text.find(' ', at);
        int const         number = std::stoi(text.substr(at, end - at));
        at                       = end + 1;
        if (number == answer[1]) {
            looked = true;
            continue;
        }
        auto const known = std::find_if(here.begin(), here.end(), [number](opened const &one) { return one.descriptor == number; });
        if (known != here.end())
            given.push_back(known->what);
        else if (!is_from_the_launcher(number))
            given.push_back("the descriptor " + std::to_string(number));
    }
    EXPECT_TRUE(looked) << "the child does not name the pipe it was given: \"" << text << '"';
    return given;
}

#endif

/// The numbers of a case, and the files and addresses it uses.
class DescriptorInheritance : public ::testing::Test {
protected:
    /// `descriptor`, once it is open and at a number the child is asked about.
    void
    keep(std::string what, ::socket_type const descriptor) {
        ASSERT_NE(descriptor, qb::io::invalid_socket) << what;
#if !defined(_WIN32)
        ASSERT_GE(descriptor, kFirst) << what;
        ASSERT_LT(descriptor, kEnd) << what;
#endif
        here.push_back({std::move(what), descriptor});
    }

    high_numbers        numbers;
    std::vector<opened> here;
};

TEST_F(DescriptorInheritance, WhatQbOpensStaysInThisProcess) {
    std::vector<qb::io::socket> alive;
    // Both ends of a connection to `at`: `accept` fills in the accepted one. It returns nothing, for in a `const` cl 19.51
    // makes a constant of what a lambda returns, evaluated without the lambda's EXPECT_.
    auto const connect = [&](std::string const &what, qb::io::endpoint const &at, auto accept) {
        qb::io::tcp::socket client;
        ASSERT_EQ(client.connect(at), 0) << what;
        keep(what + ", the connecting end", client.native_handle());
        alive.emplace_back(client.release_handle());
        ::socket_type accepted = qb::io::invalid_socket;
        accept(accepted);
        keep(what, accepted);
        alive.emplace_back(accepted);
    };

    qb::io::test::unix_socket_path const path{"inheritance"}, plain_path{"inheritance-plain"};
    for (std::string const family : {"IPv4", "Unix"}) {
        bool const            is_unix = family == "Unix";
        qb::io::tcp::listener listener;
        qb::io::socket        plain;
        qb::io::endpoint      plain_at;
        if (is_unix)
            plain_at.as_un(plain_path.path.c_str());
        else
            plain_at = qb::io::endpoint("127.0.0.1", 0);
        ASSERT_EQ(is_unix ? listener.listen_un(path.path) : listener.listen_v4(0, "127.0.0.1"), 0) << family;
        keep(family + ": tcp::listener", listener.native_handle());
        ASSERT_TRUE(plain.open(is_unix ? AF_UNIX : AF_INET)) << family;
        ASSERT_EQ(plain.bind(plain_at), 0) << family;
        ASSERT_EQ(plain.listen(), 0) << family;
        keep(family + ": a listening socket", plain.native_handle());

        qb::io::endpoint at = plain_at;
        if (is_unix)
            at.as_un(path.path.c_str());
        else {
            at       = qb::io::endpoint("127.0.0.1", listener.local_endpoint().port());
            plain_at = qb::io::endpoint("127.0.0.1", plain.local_endpoint().port());
        }
        connect(family + ": tcp::listener::accept()", at, [&](::socket_type &accepted) { accepted = listener.accept().release_handle(); });
        connect(family + ": tcp::listener::accept(socket &)", at, [&](::socket_type &accepted) {
            qb::io::tcp::socket filled;
            EXPECT_EQ(listener.accept(filled), 0);
            accepted = filled.release_handle();
        });
        connect(family + ": socket::accept()", plain_at, [&](::socket_type &accepted) { accepted = plain.accept().release_handle(); });
        connect(family + ": socket::accept_n()", plain_at, [&](::socket_type &accepted) { EXPECT_EQ(plain.accept_n(accepted), 0); });
        alive.emplace_back(listener.release_handle());
        alive.push_back(std::move(plain));
    }

    qb::io::udp::socket datagrams;
    ASSERT_TRUE(datagrams.init());
    keep("the datagram socket", datagrams.native_handle());

    qb::io::sys::file file(qb::io::sys::self_path(), O_RDONLY);
    ASSERT_TRUE(file.is_open());
    keep("the file", descriptor_of(file));

#if defined(_WIN32)
    qb::io::socket extended;
    ASSERT_TRUE(extended.open_ex());
    keep("the socket of open_ex()", extended.native_handle());
#endif

    EXPECT_EQ(given_to_a_child(here), names{});
}

TEST_F(DescriptorInheritance, AProgramHandsOnTheOneItNames) {
    qb::io::tcp::listener listener, other;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(other.listen_v4(0, "127.0.0.1"), 0);
    keep("the listener", listener.native_handle());
    keep("the other listener", other.native_handle());
    ASSERT_TRUE(hand_on(listener.native_handle()));

    EXPECT_EQ(given_to_a_child(here), names{"the listener"});
}

/// What the program opened itself is as it opened it, whether qb is given a socket, a socket's place or a file.
TEST_F(DescriptorInheritance, WhatQbIsGivenIsLeftAsItIs) {
    std::vector<qb::io::socket> alive;
    for (bool const handed_on : {true, false}) {
        std::string const which = handed_on ? ", handed on" : ", kept here";
        auto const        raw   = [&]() -> ::socket_type {
            auto const descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
            EXPECT_TRUE(handed_on ? hand_on(descriptor) : keep_here(descriptor));
            return descriptor;
        };
        alive.emplace_back(raw());
        keep("given to the constructor" + which, alive.back().native_handle());
        alive.emplace_back();
        alive.back() = raw();
        keep("assigned" + which, alive.back().native_handle());
        qb::io::tcp::socket stream{qb::io::socket{raw()}};
        keep("given to a TCP socket" + which, stream.native_handle());
        alive.emplace_back(stream.release_handle());
    }
    EXPECT_EQ(given_to_a_child(here),
              (names{"given to the constructor, handed on", "assigned, handed on", "given to a TCP socket, handed on"}));
}

/// A listener the program opened, given to qb: a child is given it, and none of the connections qb accepted from it. On
/// Windows an accepted socket is marked as its listener was when it was opened.
TEST_F(DescriptorInheritance, WhatAGivenListenerAcceptsStaysInThisProcess) {
    qb::io::socket listener{::socket(AF_INET, SOCK_STREAM, 0)};
    ASSERT_EQ(listener.bind(qb::io::endpoint("127.0.0.1", 0)), 0);
    ASSERT_EQ(listener.listen(), 0);
    keep("the listener", listener.native_handle());

    qb::io::endpoint const at("127.0.0.1", listener.local_endpoint().port());
    qb::io::tcp::socket    first, second;
    ASSERT_EQ(first.connect(at), 0);
    qb::io::socket const returned = listener.accept();
    keep("what accept() returns", returned.native_handle());
    ASSERT_EQ(second.connect(at), 0);
    ::socket_type filled = qb::io::invalid_socket;
    ASSERT_EQ(listener.accept_n(filled), 0);
    qb::io::socket const accepted(filled);
    keep("what accept_n() gives", filled);

    EXPECT_EQ(given_to_a_child(here), names{"the listener"});
}

#if !defined(_WIN32)
TEST_F(DescriptorInheritance, AFileGivenToQbIsLeftAsItIs) {
    int const handed_on = ::open("/dev/null", O_RDONLY);
    int const kept_here = ::open("/dev/null", O_RDONLY | O_CLOEXEC);
    keep("the file, handed on", handed_on);
    keep("the file, kept here", kept_here);
    qb::io::sys::file constructed(handed_on), opened(kept_here);

    EXPECT_EQ(given_to_a_child(here), names{"the file, handed on"});
}

/// The loop's own: its backend's, and those of the watchers that need one (a wake-up, a signal, a path, a date).
TEST_F(DescriptorInheritance, TheDescriptorsOfALoopStayInThisProcess) {
    constexpr std::pair<unsigned, char const *> backends[] = {
        {EVBACKEND_SELECT, "select"}, {EVBACKEND_POLL, "poll"},        {EVBACKEND_EPOLL, "epoll"},
        {EVBACKEND_KQUEUE, "kqueue"}, {EVBACKEND_IOURING, "io_uring"},
    };
    std::string looked_at;
    for (auto const &[backend, name] : backends) {
        if ((ev_supported_backends() & backend) == 0)
            continue;
        SCOPED_TRACE(name);
        struct ev_loop *const loop = ev_loop_new(backend | EVFLAG_SIGNALFD);
        if (loop == nullptr)
            continue; // built, and this system does not have it
        looked_at += std::string(looked_at.empty() ? "" : ", ") + name;
        auto const nothing = [](struct ev_loop *, auto *, int) {
        };
        ev_async    wake_up;
        ev_signal   signal;
        ev_stat     path;
        ev_periodic date;
        ev_async_init(&wake_up, nothing);
        ev_signal_init(&signal, nothing, SIGWINCH);
        ev_stat_init(&path, nothing, "/tmp", 0.);
        ev_periodic_init(&date, nothing, ev_time() + 3600., 0., nullptr);
        ev_async_start(loop, &wake_up);
        ev_signal_start(loop, &signal);
        ev_stat_start(loop, &path);
        ev_periodic_start(loop, &date);
        ev_run(loop, EVRUN_NOWAIT);

        auto const open = open_from_first();
        EXPECT_FALSE(std::all_of(open.begin(), open.end(), is_from_the_launcher)) << "the loop opened none: nothing was looked at";
        EXPECT_EQ(given_to_a_child({}), names{});

        ev_periodic_stop(loop, &date);
        ev_stat_stop(loop, &path);
        ev_signal_stop(loop, &signal);
        ev_async_stop(loop, &wake_up);
        ev_loop_destroy(loop);
    }
    EXPECT_FALSE(looked_at.empty());
    RecordProperty("backends", looked_at);
    std::cout << "backends looked at: " << looked_at << '\n';
}
#endif

} // namespace descriptor_inheritance_test
