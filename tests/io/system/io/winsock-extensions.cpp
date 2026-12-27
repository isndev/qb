/**
 * @file qb/io/tests/system/io/winsock-extensions.cpp
 * @brief `accept_ex()`, `connect_ex()` and `translate_sockaddrs()` in a process that calls no `open_ex()` (Huly QB-1357).
 *
 * Windows gives AcceptEx(), ConnectEx() and GetAcceptExSockaddrs() through a socket. `open_ex()` asked for the three, and
 * the calls that use them took them as given: with sockets opened by `open()` they called a null function. Nothing in this
 * program calls `open_ex()`, and the cases run in the order they are written: the first has no socket yet.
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
 * @ingroup IO
 */

#include <gtest/gtest.h>

#include <array>

#include <qb/io/system/sys__socket.h>

namespace {

using qb::io::socket;

constexpr DWORD kAddress = sizeof(sockaddr_storage) + 16; // what AcceptEx() asks for each address
constexpr DWORD kTooLong = 10'000;

/// An operation Windows ends later, and the event that says so.
struct operation {
    OVERLAPPED state{};
    operation() {
        state.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    }
    ~operation() {
        ::CloseHandle(state.hEvent);
    }
    operation(operation const &)            = delete;
    operation &operator=(operation const &) = delete;

    /// Whether the call that started it, which answered @p at_once, ended well in time.
    bool
    ended_well(SOCKET const s, bool const at_once) {
        if (!at_once && socket::get_last_errno() != ERROR_IO_PENDING)
            return false;
        DWORD moved = 0, flags = 0;
        return ::WaitForSingleObject(state.hEvent, kTooLong) == WAIT_OBJECT_0 && ::WSAGetOverlappedResult(s, &state, &moved, FALSE, &flags);
    }
};

/// The addresses read before main(): before any accept, in whatever order the cases run (Huly QB-1360).
struct read_first {
    std::array<char, 2 * kAddress> written{};
    sockaddr                      *local = reinterpret_cast<sockaddr *>(written.data()), *remote = local;
    int                            local_size = 1, remote_size = 1;
    read_first() {
        socket::translate_sockaddrs(written.data(), 0, kAddress, kAddress, &local, &local_size, &remote, &remote_size);
    }
};
const read_first before_any_accept;

TEST(WinsockExtensions, BeforeAnyAcceptThereIsNoAddressToRead) {
    EXPECT_EQ(before_any_accept.local, nullptr);
    EXPECT_EQ(before_any_accept.remote, nullptr);
    EXPECT_EQ(before_any_accept.local_size, 0);
    EXPECT_EQ(before_any_accept.remote_size, 0);
}

TEST(WinsockExtensions, ACallOnNoSocketFailsAndSaysWhy) {
    ASSERT_EQ(socket::init_ws32_lib(), 0);
    std::array<char, 2 * kAddress> written{};
    DWORD                          moved = 0;
    operation                      one;
    EXPECT_FALSE(socket::accept_ex(INVALID_SOCKET, INVALID_SOCKET, written.data(), 0, kAddress, kAddress, &moved, &one.state));
    EXPECT_EQ(socket::get_last_errno(), WSAENOTSOCK);

    auto const nowhere = qb::io::endpoint().as_in("127.0.0.1", 9);
    socket::set_last_errno(0);
    EXPECT_FALSE(socket::connect_ex(INVALID_SOCKET, &nowhere.sa_, static_cast<int>(nowhere.len()), nullptr, 0, &moved, &one.state));
    EXPECT_EQ(socket::get_last_errno(), WSAENOTSOCK);
}

TEST(WinsockExtensions, SocketsOpenedByOpenAcceptAndConnect) {
    socket listening, accepted, asking;
    ASSERT_TRUE(listening.open());
    ASSERT_EQ(listening.bind("127.0.0.1", 0), 0);
    ASSERT_EQ(listening.listen(), 0);
    ASSERT_TRUE(accepted.open());
    ASSERT_TRUE(asking.open());
    ASSERT_EQ(asking.bind("127.0.0.1", 0), 0); // ConnectEx() takes a socket bound already

    std::array<char, 2 * kAddress> written{};
    DWORD                          moved = 0;
    operation                      accept, connect;
    bool const                     accepted_at_once =
        socket::accept_ex(listening.native_handle(), accepted.native_handle(), written.data(), 0, kAddress, kAddress, &moved, &accept.state);
    if (!accepted_at_once)
        ASSERT_EQ(socket::get_last_errno(), ERROR_IO_PENDING);

    auto const to = listening.local_endpoint();
    bool const connected_at_once =
        socket::connect_ex(asking.native_handle(), &to.sa_, static_cast<int>(to.len()), nullptr, 0, &moved, &connect.state);
    EXPECT_TRUE(connect.ended_well(asking.native_handle(), connected_at_once));
    socket::set_last_errno(ERROR_IO_PENDING); // the accept's own answer, read above
    ASSERT_TRUE(accept.ended_well(listening.native_handle(), accepted_at_once));

    sockaddr *local = nullptr, *remote = nullptr;
    int       local_size = 0, remote_size = 0;
    socket::translate_sockaddrs(written.data(), 0, kAddress, kAddress, &local, &local_size, &remote, &remote_size);
    ASSERT_NE(local, nullptr);
    ASSERT_NE(remote, nullptr);
    EXPECT_EQ(qb::io::endpoint(local).port(), to.port());
    EXPECT_EQ(qb::io::endpoint(remote).port(), asking.local_endpoint().port());
}

} // namespace
