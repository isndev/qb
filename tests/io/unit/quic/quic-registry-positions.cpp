/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/quic/quic-registry-positions.cpp
 * @brief A QUIC registry asks its sessions' table for no position it does not read (Huly QB-1284)
 *
 * The table's erase answers a position it has not looked for yet: turning it into an iterator, where the erased entry
 * ended its chain, reads the slots down to the next one held. A registry that lets a session go has no use for it, and
 * one that asked for it read every slot under the session's at each release: a registry destroyed with its sessions
 * read as many slots as sessions times slots.
 *
 * The cases count, they measure no time: the position's type is a member class of the table, specialised here for the
 * one table these cases' registry holds -- the same two members, the same two conversions, each counting itself and
 * the slots it reads. No other translation unit names that table: its session type is this file's. The first case is
 * the control: were the specialisation another table's, it would count nothing and that case would fail.
 *
 * The member class is private to the table; an explicit specialisation may name it (the standard's [temp.spec]). Built
 * with GCC and Clang, clang-cl included: registered with those (tests/io/unit/CMakeLists.txt).
 *
 * @ingroup IO
 */

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include <qb/io/async/quic/io_handler.h>

namespace quic_registry_positions_test {

struct Registry;

/// A session type of one's own, counted as it is destroyed.
struct Session {
    Session(Registry &, std::uint64_t id) noexcept
        : _id(id) {}
    ~Session();
    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _id;
    }
    std::uint64_t _id;
};

inline std::uint64_t positions_asked = 0; ///< positions of the sessions' table turned into iterators
inline std::uint64_t slots_read      = 0; ///< slots those conversions read to find the next entry
inline std::uint64_t destroyed       = 0; ///< sessions destroyed

inline Session::~Session() {
    ++destroyed;
}

namespace quic     = qb::io::async::quic;
using sessions_map = qb::unordered_map<quic::stream_key, std::shared_ptr<Session>, quic::stream_key_hash>;
using entry_value  = std::pair<quic::stream_key, std::shared_ptr<Session>>;
using entry_alloc  = std::allocator<std::pair<const quic::stream_key, std::shared_ptr<Session>>>;
using entry_node   = ska::detailv10::sherwood_v10_entry<entry_value, entry_alloc>;

} // namespace quic_registry_positions_test

/// The position an erase of the registry's sessions' table answers: the table's own, counted.
template <>
struct ska::detailv10::sherwood_v10_table<
    quic_registry_positions_test::entry_value, qb::io::async::quic::stream_key, qb::io::async::quic::stream_key_hash,
    ska::detailv10::KeyOrValueHasher<qb::io::async::quic::stream_key, quic_registry_positions_test::entry_value,
                                     qb::io::async::quic::stream_key_hash>,
    std::equal_to<qb::io::async::quic::stream_key>,
    ska::detailv10::KeyOrValueEquality<qb::io::async::quic::stream_key, quic_registry_positions_test::entry_value,
                                       std::equal_to<qb::io::async::quic::stream_key>>,
    quic_registry_positions_test::entry_alloc,
    std::allocator_traits<quic_registry_positions_test::entry_alloc>::rebind_alloc<quic_registry_positions_test::entry_node>,
    std::allocator_traits<quic_registry_positions_test::entry_alloc>::rebind_alloc<
        std::allocator_traits<quic_registry_positions_test::entry_alloc>::rebind_traits<quic_registry_positions_test::entry_node>::pointer>>::
    convertible_to_iterator {
    EntryPointer  element;
    EntryPointer *bucket;

    operator iterator() {
        ++quic_registry_positions_test::positions_asked;
        if (element)
            return {element, bucket};
        do {
            --bucket;
            ++quic_registry_positions_test::slots_read;
        } while (!*bucket);
        return {*bucket, bucket};
    }
    operator const_iterator() {
        ++quic_registry_positions_test::positions_asked;
        if (element)
            return {element, bucket};
        do {
            --bucket;
            ++quic_registry_positions_test::slots_read;
        } while (!*bucket);
        return {*bucket, bucket};
    }
};

namespace quic_registry_positions_test {

struct Registry : public quic::io_handler<Registry, Session> {};

// The table the specialisation names is the one the registry holds.
static_assert(std::is_same_v<Registry::session_map_t, sessions_map>);

/// `sessions` sessions registered, on connections of four streams numbered from `first`.
inline void
hold(Registry &registry, std::uint64_t sessions, std::uint64_t first = 1) {
    for (std::uint64_t i = 0; i < sessions; ++i)
        ASSERT_NE(registry.registerSession(first + i / 4, 4 * (i % 4)), nullptr);
}

inline void
begin_counting() {
    positions_asked = 0;
    slots_read      = 0;
    destroyed       = 0;
}

} // namespace quic_registry_positions_test

/**
 * @test The counting position counts: the cases below can fail
 * @brief An erase whose position is turned into an iterator is counted once, with the slots it read; one whose
 *        position is dropped is not.
 */
TEST(QuicRegistryPositions, APositionTurnedIntoAnIteratorIsCounted) {
    namespace t = quic_registry_positions_test;
    t::Registry registry;
    t::hold(registry, 64);
    auto &table = registry.sessions();
    t::begin_counting();
    static_cast<void>(table.erase(table.begin()));
    EXPECT_EQ(t::positions_asked, 0u) << "a position nobody reads was looked for";
    for (auto it = table.begin(); it != table.end();)
        it = table.erase(it);
    EXPECT_EQ(t::positions_asked, 63u) << "one position for each erase that reads it";
    EXPECT_GT(t::slots_read, 0u) << "a walk that erases reads the slots between its entries";
    EXPECT_EQ(t::destroyed, 64u);
}

/**
 * @test A registry destroyed with its sessions asks the table for no position
 * @brief Huly QB-1284: the registry's end lets its sessions go slot by slot, and each release asked for the entry after
 *        it, which the table found by reading every slot under it: with N sessions, N positions and a number of slots
 *        read that grew as N times the table's slots. N, then four times N: none asked, no slot read.
 */
TEST(QuicRegistryPositions, ARegistryDestroyedWithItsSessionsAsksNoPosition) {
    namespace t = quic_registry_positions_test;
    for (const std::uint64_t sessions : {std::uint64_t{512}, std::uint64_t{2048}}) {
        SCOPED_TRACE(sessions);
        auto registry = std::make_unique<t::Registry>();
        t::hold(*registry, sessions);
        t::begin_counting();
        registry.reset();
        EXPECT_EQ(t::destroyed, sessions);
        EXPECT_EQ(t::positions_asked, 0u) << "positions of the table asked for and read by nobody";
        EXPECT_EQ(t::slots_read, 0u) << "slots read to find them";
    }
}

/**
 * @test A session let go asks the table for no position, whichever call lets it go
 * @brief Huly QB-1284: in a table a burst left sparse, the position after one erase is far -- every slot down to the
 *        next session. `unregisterSession()`, a connection's close -- in place, in a table of few slots or the first of a
 *        large one, then by the index --, the close after a session was put in through `sessions()`, and
 *        `clearSessions()` let their sessions go and ask for none.
 */
TEST(QuicRegistryPositions, ASessionLetGoAsksNoPosition) {
    namespace t = quic_registry_positions_test;
    t::Registry few;
    t::hold(few, 13);
    t::begin_counting();
    few.clearSessions(2);
    EXPECT_EQ(t::destroyed, 4u);
    few.clearSessions(4); // the only session of its connection
    EXPECT_EQ(t::destroyed, 5u);
    EXPECT_EQ(t::positions_asked, 0u) << "a connection's close in a table of few slots";

    t::Registry registry;
    t::hold(registry, 4096);
    t::begin_counting();
    registry.clearSessions(1);
    EXPECT_EQ(t::destroyed, 4u);
    EXPECT_EQ(t::positions_asked, 0u) << "the first close in a large table";
    for (std::uint64_t connection = 2; connection <= 1024; ++connection)
        registry.clearSessions(connection); // the burst leaves: the table keeps its slots
    ASSERT_EQ(registry.session_count(), 0u);
    t::hold(registry, 16, 5000);

    t::begin_counting();
    ASSERT_NE(registry.registerSession(7000, 0), nullptr);
    registry.unregisterSession(7000, 0);
    EXPECT_EQ(t::destroyed, 1u);
    EXPECT_EQ(t::positions_asked, 0u) << "unregisterSession()";

    t::begin_counting();
    registry.clearSessions(5000);
    EXPECT_EQ(t::destroyed, 4u);
    EXPECT_EQ(t::positions_asked, 0u) << "a connection's close";

    // One session put in through sessions(), which the registry was not told of: the next close reads the whole table.
    registry.sessions().emplace(t::quic::stream_key{9000, 0}, std::make_shared<t::Session>(registry, 0));
    t::begin_counting();
    registry.clearSessions(5001);
    EXPECT_EQ(t::destroyed, 4u);
    EXPECT_EQ(t::positions_asked, 0u) << "a connection's close after a session put in through sessions()";

    t::begin_counting();
    registry.clearSessions();
    EXPECT_EQ(t::destroyed, 9u);
    EXPECT_EQ(t::positions_asked, 0u) << "clearSessions()";
    EXPECT_EQ(t::slots_read, 0u);
}
