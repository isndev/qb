/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/winsock-start.cpp
 * @brief A Winsock that does not start says why to the call that needed it, is asked again by the next one, and once
 *        started is not asked any more (Huly QB-1331).
 *
 * qb-io started Winsock from an object with static storage and did not read the answer: where Windows refused, every
 * socket of the process failed for its whole life with 10093, "WSAStartup was not called", in place of the reason.
 *
 * Windows does not refuse on demand. This file defines the entry of the import table through which a static qb-io calls
 * WSAStartup(), so the call is answered here: refused, or handed to Windows. It is refused from the start, qb-io's own
 * static initialisation included. Registered on 64-bit Windows with a static qb-io alone.
 */

#include <atomic>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/tcp/socket.h>
#include <qb/io/udp/socket.h>

#ifndef _WIN32
#error "a Windows property: registered on WIN32 alone (qb/tests/io/unit/CMakeLists.txt)"
#endif

namespace winsock_start_test {

constinit std::atomic<int> refusal{WSASYSNOTREADY}; ///< what WSAStartup() answers; 0: Windows does
constinit std::atomic<int> starts{0};               ///< the calls of WSAStartup(), refused or not

int WSAAPI
answer(WORD const version, LPWSADATA const about) {
    ++starts;
    if (const int refused = refusal; refused != 0)
        return refused;
    static const auto windows =
        reinterpret_cast<decltype(&answer)>(reinterpret_cast<void (*)()>(::GetProcAddress(::GetModuleHandleW(L"ws2_32.dll"), "WSAStartup")));
    return windows(version, about);
}

/// Every call that needs Winsock says that it is refused, and why.
void
every_call_says(int const why) {
    SCOPED_TRACE(why);
    const auto told = [] {
        return qb::io::socket::get_last_errno();
    };
    const auto none = [] {
        qb::io::socket::set_last_errno(0);
    };

    none();
    EXPECT_EQ(qb::io::socket::init_ws32_lib(), why);
    EXPECT_EQ(told(), why);

    qb::io::socket s;
    none();
    EXPECT_FALSE(s.open(AF_INET, SOCK_STREAM, 0));
    EXPECT_EQ(told(), why);
    none();
    EXPECT_FALSE(s.open_ex(AF_INET, SOCK_STREAM, 0));
    EXPECT_EQ(told(), why);
    none();
    EXPECT_FALSE(s.reopen(AF_INET, SOCK_STREAM, 0));
    EXPECT_EQ(told(), why);

    qb::io::tcp::socket tcp;
    none();
    EXPECT_EQ(tcp.init(), -1);
    EXPECT_EQ(told(), why);
    none();
    EXPECT_NE(tcp.connect_v4("127.0.0.1", 9), 0);
    EXPECT_EQ(told(), why);
    EXPECT_FALSE(tcp.is_open());

    qb::io::udp::socket udp;
    none();
    EXPECT_FALSE(udp.init());
    EXPECT_EQ(told(), why);

    std::vector<qb::io::endpoint> found;
    EXPECT_EQ(qb::io::socket::resolve_v4(found, "localhost", 80), why);
    std::error_code ec;
    EXPECT_TRUE(qb::io::tcp::resolve_endpoints(AF_INET, "127.0.0.1", 80, ec).empty());
    EXPECT_EQ(ec, std::error_code(why, std::system_category())) << ec.message();
    EXPECT_TRUE(found.empty());

    none();
    EXPECT_EQ(qb::io::socket::getipsv(), 0);
    EXPECT_EQ(told(), why);
}

TEST(WinsockStart, ARefusalIsToldToEachCallAndTheNextOneAsksAgain) {
    ASSERT_GE(starts, 1) << "qb-io's static initialisation did not come through this file: nothing below would be a proof";

    every_call_says(WSASYSNOTREADY);
    refusal = WSAEPROCLIM; // the answer of the moment, not the first one kept
    every_call_says(WSAEPROCLIM);
    refusal = 0;

    // Windows starts it from here on, for the first threads that ask, all at once.
    std::atomic<bool>        go{false};
    std::atomic<int>         opened{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 8; ++i)
        threads.emplace_back([&] {
            while (!go)
                std::this_thread::yield();
            qb::io::socket s;
            if (s.open(AF_INET, SOCK_STREAM, 0))
                ++opened;
        });
    go = true;
    for (auto &t : threads)
        t.join();
    EXPECT_EQ(opened, 8);

    const int made = starts;
    for (int i = 0; i < 100; ++i) {
        qb::io::socket s;
        ASSERT_TRUE(s.open(AF_INET, SOCK_STREAM, 0)) << qb::io::socket::get_last_errno();
    }
    std::vector<qb::io::endpoint> found;
    EXPECT_EQ(qb::io::socket::resolve_v4(found, "localhost", 80), 0);
    EXPECT_EQ(qb::io::socket::init_ws32_lib(), 0);
    EXPECT_EQ(starts, made) << "a Winsock that is started was asked to start again";

    // The first open_ex() of the process asks the socket for Windows' extensions: refused a socket, it keeps the reason.
    qb::io::socket s;
    EXPECT_FALSE(s.open_ex(AF_INET, 77, 0));
    EXPECT_EQ(qb::io::socket::get_last_errno(), WSAESOCKTNOSUPPORT);
    EXPECT_TRUE(s.open_ex(AF_INET, SOCK_STREAM, 0));
}

} // namespace winsock_start_test

extern "C" {
extern decltype(&winsock_start_test::answer) const __imp_WSAStartup;
decltype(&winsock_start_test::answer) const        __imp_WSAStartup = &winsock_start_test::answer;
}
