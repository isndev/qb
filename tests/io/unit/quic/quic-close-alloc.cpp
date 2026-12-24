/**
 * @file qb/tests/io/unit/quic/quic-close-alloc.cpp
 * @brief A QUIC registry's closes with the allocator refusing what they ask: they still hold no place in the table
 *        across the release of a session, and let go what is theirs (Huly QB-1284).
 *
 * A release runs the session's destructor, the program's code, which may take out or admit any session. A connection's
 * close in a table of few slots asks for no memory, but for the list of the sessions it has left that an admission from
 * such a destructor makes; in a large table it asks for an index and, past a number of ids held on the stack, for their
 * list. Without them it lets as many sessions go, found again in the table. clearSessions() asks for none: the table
 * leaves the registry before its sessions go.
 *
 * A registry of few slots keeps nothing but its table of sessions: an admission asks for the memory of the session and of
 * its place in the table, a session taken out and a connection's close for none.
 *
 * A registry destroyed with its sessions lets them go in its destructor's body, in its table's order, and allocates
 * nothing to do it: with every allocation refused, each session is destroyed once, in that order.
 *
 * Alone in its binary: it replaces the global allocation functions (tests/shared/qb_test_global_allocation.h, all twenty
 * forms) to make the Nth allocation of the calling thread fail, and is registered where a program can replace them, as
 * uri-alloc is. Skipped under MSVC's debug standard library, as uri-alloc is.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/quic/io_handler.h>
#include <qb/io/async/quic/server.h>
#include <qb/io/async/quic/endpoint.h>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below fails one
#include "qb_test_private_member.h"
#include "../../shared/quic_test_doubles.h"

// Registered only where a program can replace the forms (tests/io/unit/CMakeLists.txt, uri-alloc's gate): the header
// replaces them all there, and none where a sanitizer's runtime defines them strong.
static_assert(qb::test::global_allocation::replaced,
              "registered where the header replaces no form: tests/io/unit/CMakeLists.txt's gate of this binary and "
              "qb_test_global_allocation.h's disagree");

// The Nth allocation of the calling thread fails, while armed, whichever form makes it.
namespace quic_close_alloc_test::injection {

thread_local int         countdown = -1;    ///< -1: off; otherwise the allocations left before the one that fails.
thread_local bool        fired     = false; ///< Whether the armed allocation was reached, and failed.
thread_local bool        every     = false; ///< Every allocation fails, while set; `fired` says whether one was asked for.
thread_local std::size_t asked     = 0;     ///< The allocations asked for.

inline bool
fail_now() noexcept {
    ++asked;
    if (every) {
        fired = true;
        return true;
    }
    if (countdown < 0)
        return false;
    if (countdown-- == 0) {
        countdown = -1;
        fired     = true;
        return true;
    }
    return false;
}

} // namespace quic_close_alloc_test::injection

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    return !quic_close_alloc_test::injection::fail_now();
}

namespace quic_close_alloc_test {

struct Registry;

/// A session of qb's own base whose destruction runs what the case handed its registry, once.
struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() noexcept;
};

struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {
    std::function<void(Session &)> on_destroyed; ///< run by the first session destroyed after it is set, then cleared

    /// The sessions let go while what they read of the registry lives: a case that failed leaves some.
    ~Registry() {
        on_destroyed = nullptr;
        clearSessions();
    }
};

inline Session::~Session() noexcept {
    if (auto act = std::exchange(server().on_destroyed, nullptr))
        act(*this);
}

using key = qb::io::async::quic::stream_key;

/// The entry a walk of the table holds when it lets the first session of `connection_id` go: the key after it.
inline std::optional<key>
walked_after_first_of(Registry &registry, std::uint64_t connection_id) {
    bool first = false;
    for (auto const &[k, session] : registry.sessions()) {
        if (first)
            return k;
        first = k.connection_id == connection_id;
    }
    return std::nullopt;
}

/// MSVC's debug standard library allocates in operations the standard makes noexcept (uri-alloc says which): a failure
/// injected there terminates inside the library.
inline bool
debug_library() noexcept {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    return true;
#else
    return false;
#endif
}

} // namespace quic_close_alloc_test

namespace quic_close_alloc_count_test {

struct Registry;

/// A session type of one's own: the registry keeps nothing of one it lets go.
struct Session {
    std::uint64_t stream_id;
    explicit Session(std::uint64_t id) noexcept
        : stream_id(id) {}
    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return stream_id;
    }
};
struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {};

} // namespace quic_close_alloc_count_test

namespace quic_close_kept_test {
using endpoint      = qb::io::async::quic::endpoint;
using backend_event = qb::io::quic::backend_event;
struct kept_batch {
    using type = std::vector<backend_event> endpoint::*;
};
struct kept_from {
    using type = std::size_t endpoint::*;
};
struct event_drain_streak {
    using type = std::uint32_t endpoint::*;
};

struct Server : endpoint {
    using endpoint::endpoint;
    std::vector<std::uint64_t> connected;
    std::vector<std::uint64_t> closed;
    void
    dispatch(qb::io::async::quic::event::connected const &event) override {
        connected.push_back(event.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &event) override {
        closed.push_back(event.connection_id);
    }
};
} // namespace quic_close_kept_test
template struct qb::io::test::private_member_door<quic_close_kept_test::kept_batch, &qb::io::async::quic::endpoint::_batch>;
template struct qb::io::test::private_member_door<quic_close_kept_test::kept_from, &qb::io::async::quic::endpoint::_batch_at>;
template struct qb::io::test::private_member_door<quic_close_kept_test::event_drain_streak,
                                                  &qb::io::async::quic::endpoint::_event_drain_failures>;

TEST(QuicCloseAlloc, PersistentPeerRegistrationFailureDoesNotHideTheListenersClose) {
    namespace t = quic_close_kept_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto     *raw = new qb::io::test::FakeQuicBackend;
    t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.connected.reserve(2);
    server.closed.reserve(2);
    // What a drain whose listing of 7 failed left: the batch it kept, told from its first event, and its streak of
    // failed event drains.
    auto &kept = server.*qb::io::test::private_member<t::kept_batch>::pointer;
    kept.push_back({t::backend_event::kind::connected, 7, 0, 0, "h3", {}});
    server.*qb::io::test::private_member<t::kept_from>::pointer          = 0;
    server.*qb::io::test::private_member<t::event_drain_streak>::pointer = 1;
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 0, 0, 0, {}, {}});

    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    bool threw                              = false;
    try {
        server.close();
    } catch (...) {
        threw = true;
    }
    quic_close_alloc_test::injection::every = false;
    EXPECT_TRUE(quic_close_alloc_test::injection::fired) << "the peer registration did not try to allocate";
    EXPECT_FALSE(threw) << "close() propagated a persistent peer-registration allocation failure";
    EXPECT_TRUE(server.connected.empty());
    EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{0}));
}

/**
 * @test A retry of a kept batch that fails again still drains its packets, and keeps the batch
 * @brief A pass that tells is followed by one packet drain: what its handlers left the backend to write leaves once
 *        they have run. The pass that retries a kept batch is such a pass also when the listing fails again before any
 *        handler ran: the call drains its packets twice -- its own drain, then the pass's --, lets the failure go on,
 *        and the batch waits whole for the next drain, which tells it.
 */
TEST(QuicCloseAlloc, ARetryOfAKeptBatchThatFailsAgainStillDrainsItsPacketsAndKeepsTheBatch) {
    namespace t = quic_close_kept_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    auto     *raw = new qb::io::test::FakeQuicBackend;
    t::Server server{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.connected.reserve(2);
    server.closed.reserve(2);
    auto &kept = server.*qb::io::test::private_member<t::kept_batch>::pointer;
    kept.push_back({t::backend_event::kind::connected, 7, 0, 0, "h3", {}});
    server.*qb::io::test::private_member<t::kept_from>::pointer          = 0;
    server.*qb::io::test::private_member<t::event_drain_streak>::pointer = 1;
    const int drains_before                                              = raw->drain_packets_calls;

    quic_close_alloc_test::injection::fired = false;
    quic_close_alloc_test::injection::every = true;
    bool refused                            = false;
    try {
        server.poll();
    } catch (std::bad_alloc const &) {
        refused = true;
    }
    quic_close_alloc_test::injection::every = false;
    EXPECT_TRUE(quic_close_alloc_test::injection::fired) << "the peer registration did not try to allocate";
    EXPECT_TRUE(refused) << "the listing's failure did not go on from the call that met it";
    EXPECT_TRUE(server.connected.empty()) << "a peer that could not be listed was told connected";
    EXPECT_EQ(raw->drain_packets_calls, drains_before + 2) << "the pass whose kept batch failed again drained no packet";

    server.poll(); // the allocator answers again: the batch is still there, whole
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{7}));
    EXPECT_TRUE(server.closed.empty());
}

/**
 * @test A registry of few slots asks for the memory of its sessions and of its table, no more
 * @brief Huly QB-1284: 64 connections of 4 streams admitted, one stream taken out of each, then every other connection
 *        closed: the registry asks for memory as many times as a plain table of the same keys, taken in in the same
 *        order, with a session made for each. Nothing is listed for the closes to come, which walk so small a table.
 */
TEST(QuicCloseAlloc, ARegistryOfFewSlotsAsksForTheMemoryOfItsTableAndNoMore) {
    using namespace quic_close_alloc_count_test;
    using quic_close_alloc_test::key;
    using quic_close_alloc_test::injection::asked;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in operations of its own";
    constexpr std::uint64_t connections = 64, streams = 4;
    const auto              each = [](auto &&call) {
        for (std::uint64_t c = 1; c <= connections; ++c)
            for (std::uint64_t s = 0; s < streams; ++s)
                call(c, 4 * s);
    };
    qb::unordered_map<key, std::shared_ptr<Session>, qb::io::async::quic::stream_key_hash> table;
    Registry                                                                               registry;

    asked = 0;
    each([&](std::uint64_t c, std::uint64_t s) { table.emplace(key{c, s}, std::make_shared<Session>(s)); });
    const std::size_t of_the_table = std::exchange(asked, 0);
    ASSERT_GE(of_the_table, 2 * connections * streams) << "the allocations are not counted: the case proves nothing";
    each([&](std::uint64_t c, std::uint64_t s) { static_cast<void>(registry.registerSession(c, s)); });
    EXPECT_EQ(std::exchange(asked, 0), of_the_table) << "the admissions";
    ASSERT_EQ(registry.session_count(), table.size());
    ASSERT_EQ(registry.sessions().bucket_count(), table.bucket_count());
    for (std::uint64_t c = 1; c <= connections; ++c)
        registry.unregisterSession(c, 0);
    EXPECT_EQ(std::exchange(asked, 0), 0u) << "the sessions taken out";
    for (std::uint64_t c = 1; c <= connections; c += 2)
        registry.clearSessions(c);
    EXPECT_EQ(std::exchange(asked, 0), 0u) << "the closes";
    EXPECT_EQ(registry.session_count(), connections * (streams - 1) / 2);
}

/**
 * @test A connection's close in a table of few slots asks for no memory
 * @brief Huly QB-1284: every allocation refused, the first session it lets go takes out, in its destructor, the session a
 *        walk holding its place would read next. Every session of the connection is let go, the one taken out too, and no
 *        other connection's.
 */
TEST(QuicCloseAlloc, AConnectionsCloseInASmallTableAsksForNoMemory) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    std::uint64_t      closing = 0;
    std::optional<key> next;
    for (std::uint64_t c = 1; c <= 8 && !next; ++c)
        if ((next = walked_after_first_of(registry, c)))
            closing = c;
    ASSERT_TRUE(next.has_value());
    registry.on_destroyed = [&registry, taken = *next](Session &) {
        injection::every = false; // the destructor's own allocations are not the close's
        registry.unregisterSession(taken.connection_id, taken.stream_id);
        injection::every = true;
    };
    injection::fired = false;
    injection::every = true;
    registry.clearSessions(closing);
    injection::every = false;
    EXPECT_FALSE(injection::fired) << "the close asked for memory";
    EXPECT_FALSE(registry.on_destroyed) << "no session of the connection was destroyed by its close";
    EXPECT_EQ(registry.session(next->connection_id, next->stream_id), nullptr);
    for (std::uint64_t s = 0; s < 4; ++s)
        EXPECT_EQ(registry.session(closing, 4 * s), nullptr) << "a session of the closed connection is left";
    EXPECT_EQ(registry.session_count(), 8u * 4u - 4u - (next->connection_id == closing ? 0u : 1u));
}

/**
 * @test A close whose list of what it has left is refused lets as many sessions go
 * @brief Huly QB-1284: the first session the close lets go admits another on its connection, in its destructor: the
 *        admission lists first what the close has left, and that allocation fails. The close lets as many sessions of the
 *        connection go as it had left, each found again in the table, and no other connection's.
 */
TEST(QuicCloseAlloc, ACloseWhoseListIsRefusedLetsAsManySessionsGo) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 3; ++c)
        for (std::uint64_t s = 0; s < 6; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    bool admitted         = false;
    registry.on_destroyed = [&](Session &) {
        injection::fired     = false;
        injection::countdown = 0; // the first allocation the admission makes
        admitted             = registry.registerSession(2, 100) != nullptr;
        injection::countdown = -1;
    };
    registry.clearSessions(2);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_TRUE(injection::fired) << "the admission asked for no memory: the case proves nothing";
    EXPECT_TRUE(admitted) << "the allocation that failed is the admission's own: the case proves nothing";
    std::size_t left = 0;
    for (auto const &[k, session] : registry.sessions())
        left += k.connection_id == 2;
    EXPECT_EQ(left, 1u) << "the close let go fewer or more sessions than it had left";
    EXPECT_EQ(registry.session_count(), 2u * 6u + 1u);
}

/**
 * @test A connection's close in a large table, its index or its list of ids refused, lets its sessions go in the table
 * @brief Huly QB-1284: the second close of small connections in a table of many slots makes an index, and the ones after
 *        read their streams' ids there, listed past those the stack holds. Every allocation of each refused in turn, the
 *        close walks the table: every session of the connection is let go, and no other connection's.
 */
TEST(QuicCloseAlloc, ACloseInALargeTableWalksWhenItsIndexOrItsListIsRefused) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    registry.sessions().rehash(8192);
    constexpr std::uint64_t many = 80;
    std::size_t             held = 0;
    for (std::uint64_t c = 1; c <= 6; ++c)
        for (std::uint64_t s = 0; s < many; ++s, ++held)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    const auto close = [&](std::uint64_t connection_id, bool refused) {
        injection::fired = false;
        injection::every = refused;
        registry.clearSessions(connection_id);
        injection::every = false;
        held -= many;
        EXPECT_EQ(registry.session_count(), held) << "connection " << connection_id;
        for (std::uint64_t s = 0; s < many; ++s)
            EXPECT_EQ(registry.session(connection_id, 4 * s), nullptr);
        return injection::fired;
    };
    close(1, false);
    EXPECT_TRUE(close(2, true)) << "the close asked for no index: the case proves nothing";
    close(3, false); // makes it
    EXPECT_TRUE(close(4, true)) << "the close asked for no list of ids: the case proves nothing";
    close(5, false);
    close(6, false);
    EXPECT_EQ(registry.session_count(), 0u);
}

/**
 * @test clearSessions() lets every session go and asks for no memory
 * @brief Huly QB-1284: every allocation under it would fail; the first session it lets go takes a sibling out, in its
 *        destructor, which finds none in the registry. Every session is let go once.
 */
TEST(QuicCloseAlloc, ClearSessionsLetsEverySessionGoAndAsksForNoMemory) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    auto second = registry.sessions().begin();
    ++second;
    ASSERT_NE(second, registry.sessions().end());
    registry.on_destroyed = [&registry, taken = second->first](Session &) {
        registry.unregisterSession(taken.connection_id, taken.stream_id);
    };
    injection::fired     = false;
    injection::countdown = 0;
    registry.clearSessions();
    injection::countdown = -1;
    EXPECT_FALSE(injection::fired) << "clearSessions() asked for memory";
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(registry.session_count(), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), 0u);
}

namespace quic_close_alloc_room_test {

class Server;
class Session : public qb::io::async::quic::client<Session, Server> {
public:
    using qb::io::async::quic::client<Session, Server>::client;
};
class Server : public qb::io::async::quic::server<Server, Session> {};

/// What the registration of one more stream asks of the allocator.
inline std::size_t
asked_by_a_registration(Server &server, std::uint64_t connection_id) {
    namespace injection = quic_close_alloc_test::injection;
    injection::asked    = 0;
    static_cast<void>(server.registerSession(connection_id, 0));
    return injection::asked;
}

} // namespace quic_close_alloc_room_test

/**
 * @test The session registered after clearSessions() asks for what it asked before it
 * @brief Huly QB-1284: the table leaves a server's registry for the clear, and its room comes back: the first session of a
 *        connector's next connection makes no table again.
 */
TEST(QuicCloseAlloc, ASessionAfterAWholeClearFindsTheRoomTheTableHad) {
    using namespace quic_close_alloc_room_test;
    if (quic_close_alloc_test::debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    qb::io::async::init();
    Server server;
    for (std::uint64_t c = 1; c <= 10; ++c)
        ASSERT_NE(server.registerSession(c, 0), nullptr);
    const std::size_t before = asked_by_a_registration(server, 11); // a table with room
    ASSERT_GT(before, 0u);
    server.clearSessions();
    ASSERT_EQ(server.session_count(), 0u);
    EXPECT_EQ(asked_by_a_registration(server, 1), before);
    server.clearSessions();
    server.clearSessions(); // empty: nothing to give back
    EXPECT_EQ(asked_by_a_registration(server, 1), before);
}

namespace quic_close_alloc_end_test {

struct Registry;

/// The stream ids of the sessions destroyed, in that order: storage reserved before any allocation is made to fail.
inline std::vector<std::uint64_t> order;

struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() noexcept {
        order.push_back(id());
    }
};

/// A registry with no destructor of its own, as qb's facades: its sessions are let go by the registry's.
struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {};

/// A value of a plain table, recording its destruction as a session does.
struct probe {
    std::uint64_t id = 0;
    ~probe() {
        order.push_back(id);
    }
};

} // namespace quic_close_alloc_end_test

/**
 * @test A registry destroyed while every allocation fails lets its sessions go, in its table's order
 * @brief Huly QB-1284: the registry's destructor lets every session go in its body, in the order the table's own
 *        destruction let them go -- 3.3.0's, a table of the same keys taken in in the same order --, and allocates
 *        nothing to do it: with every allocation refused, each session is destroyed once, in that order.
 */
TEST(QuicCloseAlloc, ARegistryDestroyedWhileEveryAllocationFailsLetsItsSessionsGoInItsTablesOrder) {
    using namespace quic_close_alloc_end_test;
    using qb::io::async::quic::stream_key;
    using quic_close_alloc_test::injection::every;
    using quic_close_alloc_test::injection::fired;
    order.clear();
    order.reserve(256);
    {
        qb::unordered_map<stream_key, std::shared_ptr<probe>, qb::io::async::quic::stream_key_hash> table;
        for (std::uint64_t c = 1; c <= 4; ++c)
            for (std::uint64_t s = 0; s < 8; ++s) {
                auto value = std::make_shared<probe>();
                value->id  = 64 * c + 4 * s;
                table.emplace(stream_key{c, 64 * c + 4 * s}, std::move(value));
            }
        table = {};
    }
    const std::vector<std::uint64_t> table_order = order;
    ASSERT_EQ(table_order.size(), 32u);
    order.clear();
    auto registry = std::make_unique<Registry>();
    for (std::uint64_t c = 1; c <= 4; ++c)
        for (std::uint64_t s = 0; s < 8; ++s)
            ASSERT_NE(registry->registerSession(c, 64 * c + 4 * s), nullptr);
    order.clear();
    fired = false;
    every = true; // from here, every allocation fails
    registry.reset();
    every = false;
    EXPECT_FALSE(fired) << "the registry's destruction asked for an allocation";
    EXPECT_EQ(order, table_order) << "the registry let its sessions go in another order";
}

/**
 * @test A session its program owns, let go with no room for its notice of the registry, is disposed of there
 * @brief Huly QB-1284: the notice says, at a `dispose()` made later, whether the registry is still there. With none, that
 *        `dispose()` would read a registry that may be gone: the session is disposed of as it is let go.
 */
TEST(QuicCloseAlloc, ASessionItsProgramOwnsLetGoWithNoRoomForItsNoticeIsDisposedOf) {
    using namespace quic_close_alloc_end_test;
    using quic_close_alloc_test::injection::every;
    using quic_close_alloc_test::injection::fired;
    order.clear();
    order.reserve(4);
    auto registry = std::make_unique<Registry>();
    ASSERT_NE(registry->registerSession(1, 0), nullptr);
    ASSERT_NE(registry->registerSession(2, 0), nullptr);
    const auto with_no_room = registry->session_handle(1, 0);
    const auto with_room    = registry->session_handle(2, 0);
    fired                   = false;
    every                   = true;
    registry->clearSessions(1);
    every = false;
    EXPECT_TRUE(fired) << "nothing was asked for: the case shows nothing";
    EXPECT_FALSE(with_no_room->is_connected());
    registry->clearSessions(2);
    EXPECT_TRUE(with_room->is_connected());
    registry.reset();
    with_no_room->dispose();
    with_room->dispose();
    EXPECT_FALSE(with_room->is_connected());
}
