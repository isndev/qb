/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/tcp/connector-alloc.cpp
 * @brief A connect whose start fails for want of memory leaves nothing: each allocation of `connector::run()` fails in
 *        turn (Huly QB-1284).
 *
 * A connect over several addresses with a deadline registers three things on the loop, one after the other: the watcher
 * of its descriptor, the deadline's timer, an attempt's. One that cannot be made is thrown out of `run()`, and what was
 * registered before it goes: a program that keeps the connector finds no timer of it on the loop, no completion called
 * then or later, and itself the connector's one owner. A client that cannot make its protocol is not made: its constructor
 * throws. Alone in its binary: it replaces the global allocation functions.
 */

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <iostream>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/tcp/connector.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>

#include "qb_test_global_allocation.h"

static_assert(qb::test::global_allocation::replaced, "this binary is registered where a program can replace the global allocation functions");

namespace connector_alloc_test {

/// The allocations made while armed; the `fail_at`-th of them fails (from 0; -1: none).
inline std::atomic<bool> armed{false};
inline std::atomic<int>  made{0}, fail_at{-1};

} // namespace connector_alloc_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    using namespace connector_alloc_test;
    return !armed.load(std::memory_order_relaxed) || made.fetch_add(1, std::memory_order_relaxed) != fail_at.load(std::memory_order_relaxed);
}

namespace connector_alloc_test {

using qb::io::async::listener;

/// A connect that stays under way, on the descriptor of a listener the case owns: it allocates nothing of its own.
struct pending_socket {
    static inline thread_local qb::io::tcp::listener const *watched = nullptr;
    bool                                                    open    = false;

    [[nodiscard]] bool
    is_open() const noexcept {
        return open;
    }
    [[nodiscard]] auto
    native_handle() const noexcept {
        return watched->native_handle();
    }
    int
    n_connect(qb::io::uri const &) noexcept {
        return n_connect(qb::io::endpoint{});
    }
    int
    n_connect(qb::io::endpoint const &) noexcept {
        open = true;
        qb::io::socket::set_last_errno(EINPROGRESS);
        return -1;
    }
    [[nodiscard]] int
    handshake_status() const noexcept {
        return 0;
    }
    template <typename T>
    int
    get_optval(int, int, T &out) const noexcept {
        out = T{};
        return 0;
    }
    void
    disconnect() noexcept {
        open = false;
    }
};

struct count_it {
    int *completions;
    void
    operator()(pending_socket &&) const noexcept {
        ++*completions;
    }
};
using connector = qb::io::async::tcp::connector<pending_socket, count_it>;

/// What the program finds after a run() one of whose allocations failed, or none did.
struct outcome {
    bool        listening   = false;
    bool        threw       = false;
    int         allocations = 0;
    std::size_t added       = 99; ///< handlers the loop has that it had not before run()
    std::size_t added_later = 99; ///< the same after the loop ran
    int         completions = 99;
    long        owners      = 0;
};

outcome
run_with_a_failing_allocation(int const failing) {
    outcome     seen;
    std::thread worker([&seen, failing] { // a thread of its own: its pools are empty, each thing registered is an allocation
        qb::io::async::init();
        {
            qb::io::tcp::listener watched;
            seen.listening          = watched.listen_v4(0, "127.0.0.1") == 0;
            pending_socket::watched = &watched;
            int        completions  = 0;
            auto const op           = std::make_shared<connector>(
                count_it{&completions}, std::vector<qb::io::endpoint>(3, qb::io::endpoint().as_in("127.0.0.1", 9)), std::string{}, 60.);
            const std::size_t before = listener::current.size();
            made                     = 0;
            fail_at                  = failing;
            armed                    = true;
            try {
                op->run();
            } catch (std::bad_alloc const &) {
                seen.threw = true;
            }
            armed            = false;
            seen.allocations = made;
            seen.added       = listener::current.size() - before;
            seen.owners      = op.use_count();
            for (int pass = 0; pass < 8; ++pass)
                qb::io::async::run(EVRUN_NOWAIT);
            seen.added_later = listener::current.size() - before;
            seen.completions = completions;
            listener::current.clear(); // a connect still under way goes with its loop
        }
    });
    worker.join();
    return seen;
}

/// A client with a protocol of its own: the one thing its constructor asks memory for.
struct text_client : qb::io::use<text_client>::tcp::client<> {
    using Protocol = qb::protocol::text::command<text_client>;
    int messages   = 0;
    void
    on(Protocol::message &&) {
        ++messages;
    }
};

} // namespace connector_alloc_test

using namespace connector_alloc_test;

TEST(ConnectorAlloc, AStartThatFailsForWantOfMemoryLeavesNothingOfTheConnect) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    const outcome whole = run_with_a_failing_allocation(-1);
    ASSERT_TRUE(whole.listening);
    ASSERT_FALSE(whole.threw);
    EXPECT_EQ(whole.added, 3u) << "the watcher, the deadline's timer and the attempt's";
    EXPECT_EQ(whole.owners, 2) << "a connect under way holds itself";
    std::cout << "[  COUNT   ] allocations of a run() over three addresses with a deadline: " << whole.allocations << "\n";
    ASSERT_GE(whole.allocations, 3) << "each of the three is an allocation: fewer, and a failure between two timers is not met";
    for (int failing = 0; failing < whole.allocations; ++failing) {
        SCOPED_TRACE("allocation " + std::to_string(failing));
        const outcome seen = run_with_a_failing_allocation(failing);
        ASSERT_TRUE(seen.listening);
        EXPECT_TRUE(seen.threw);
        EXPECT_EQ(seen.allocations, failing + 1) << "nothing is allocated after the one that failed";
        EXPECT_EQ(seen.added, 0u);
        EXPECT_EQ(seen.added_later, 0u);
        EXPECT_EQ(seen.completions, 0);
        EXPECT_EQ(seen.owners, 1) << "the program's";
    }
}

TEST(ClientAlloc, AClientThatCannotMakeItsProtocolIsNotMade) {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    GTEST_SKIP() << "MSVC's debug standard library allocates in functions it declares noexcept";
#endif
    std::thread worker([] {
        qb::io::async::init();
        {
            const text_client first;
        } // what a thread makes once, for its first client
        const std::size_t before = listener::current.size();
        int               asked  = 0;
        for (int failing = -1; failing < asked; ++failing) {
            SCOPED_TRACE("allocation " + std::to_string(failing));
            bool threw = false, attached = false;
            made    = 0;
            fail_at = failing;
            armed   = true;
            try {
                text_client client;
                armed    = false;
                attached = client.protocol() != nullptr && client.protocol()->ok();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            armed = false;
            if (failing < 0) {
                asked = made;
                EXPECT_TRUE(attached);
            }
            EXPECT_EQ(threw, failing >= 0);
            EXPECT_EQ(listener::current.size(), before) << "what the loop had of it goes with it";
        }
        EXPECT_GE(asked, 2) << "the protocol, and its place on the client's list";
        text_client client; // the thread makes one as before
        EXPECT_TRUE(client.protocol()->ok());
    });
    worker.join();
}
