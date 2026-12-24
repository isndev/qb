/**
 * @file qb/tests/io/unit/quic/quic-close-alloc.cpp
 * @brief A QUIC registry's walking closes, the list of keys they take first refused by the allocator: they still hold
 *        no place in the table across the release of a session, and let go what is theirs (Huly QB-1284).
 *
 * clearSessions(connection_id) walks the table when its index does not know every session, and clearSessions() always
 * walks it. Both take the keys first, then let each session go by its key: a release runs the session's destructor,
 * the program's code, which may take out or admit any session. When the list of keys cannot be made, the walk begins
 * again after each release, as many times as it counted sessions to let go. The first allocation of each close is made
 * to fail; the first session it lets go takes out, in its destructor, the session a walk holding its place would read
 * next.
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
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async/quic/io_handler.h>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below fails one

// Registered only where a program can replace the forms (tests/io/unit/CMakeLists.txt, uri-alloc's gate): the header
// replaces them all there, and none where a sanitizer's runtime defines them strong.
static_assert(qb::test::global_allocation::replaced,
              "registered where the header replaces no form: tests/io/unit/CMakeLists.txt's gate of this binary and "
              "qb_test_global_allocation.h's disagree");

// The Nth allocation of the calling thread fails, while armed, whichever form makes it.
namespace quic_close_alloc_test::injection {

thread_local int  countdown = -1;    ///< -1: off; otherwise the allocations left before the one that fails.
thread_local bool fired     = false; ///< Whether the armed allocation was reached, and failed.
thread_local bool every     = false; ///< Every allocation fails, while set; `fired` says whether one was asked for.

inline bool
fail_now() noexcept {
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

/**
 * @test A connection's walking close whose list of keys cannot be made lets its sessions go one walk at a time
 * @brief Huly QB-1284: a session put in through sessions() makes the close walk; its first allocation fails. The first
 *        session it lets go takes out, in its destructor, the session a walk holding its place would read next. Every
 *        session of the connection is let go, the one taken out too, and no other connection's.
 */
TEST(QuicCloseAlloc, AWalkingCloseWhoseKeysCannotBeListedLetsItsSessionsGoOneWalkAtATime) {
    using namespace quic_close_alloc_test;
    if (debug_library())
        GTEST_SKIP() << "MSVC's debug standard library allocates in noexcept operations";
    Registry registry;
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    registry.sessions().emplace(key{99, 0}, std::make_shared<Session>(registry, 0)); // the closes walk
    std::uint64_t      closing = 0;
    std::optional<key> next;
    for (std::uint64_t c = 1; c <= 8 && !next; ++c)
        if ((next = walked_after_first_of(registry, c)))
            closing = c;
    ASSERT_TRUE(next.has_value());
    registry.on_destroyed = [&registry, taken = *next](Session &) {
        registry.unregisterSession(taken.connection_id, taken.stream_id);
    };
    injection::fired     = false;
    injection::countdown = 0; // the close's first allocation: its list of keys
    registry.clearSessions(closing);
    injection::countdown = -1;
    EXPECT_TRUE(injection::fired) << "the close made no allocation: the case proves nothing";
    EXPECT_FALSE(registry.on_destroyed) << "no session of the connection was destroyed by its close";
    EXPECT_EQ(registry.session(next->connection_id, next->stream_id), nullptr);
    for (std::uint64_t s = 0; s < 4; ++s)
        EXPECT_EQ(registry.session(closing, 4 * s), nullptr) << "a session of the closed connection is left";
    EXPECT_EQ(registry.session_count(), 8u * 4u + 1u - 4u - (next->connection_id == closing ? 0u : 1u));
}

/**
 * @test clearSessions() whose list of keys cannot be made lets every session go, the first of the table each time
 * @brief Huly QB-1284: its first allocation fails; the first session it lets go takes out, in its destructor, the one a
 *        walk holding its place would read next. Every session is let go.
 */
TEST(QuicCloseAlloc, ClearSessionsWhoseKeysCannotBeListedLetsEverySessionGo) {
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
    EXPECT_TRUE(injection::fired) << "clearSessions() made no allocation: the case proves nothing";
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(registry.session_count(), 0u);
    EXPECT_EQ(registry.taken_out_count(), 0u);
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
