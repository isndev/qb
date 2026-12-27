/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/patterns/idempotency-dedup-map.cpp
 * @brief LRU semantics of `qb::dedup_map` — the store behind `answer_idempotent` (pure, no engine).
 *
 * `dedup_map` is a bounded LRU cache of `key → response` with NO threading and NO engine, so its
 * order/eviction logic is fully unit-testable (daemon-free, parallel-safe). The behaviour the
 * idempotent responder relies on is pinned exactly:
 *   - `find` HITS return the stored value AND promote the key to most-recently-used;
 *   - inserting past capacity evicts the LEAST-recently-used entry (and a prior `find` changes which
 *     entry that is — the canonical LRU differential);
 *   - `put` on an existing key UPDATES in place (no growth, value replaced) and promotes;
 *   - `contains` reports membership WITHOUT promoting (a peek must not perturb LRU order);
 *   - `clear` empties the map; `capacity` clamps to >= 1.
 *   - copies own their index and remain independent through source mutation/destruction;
 *   - failed copy assignment leaves the destination unchanged; moves keep a valid LRU.
 *   - a hash with throwing swap keeps copy construction but cannot use copy assignment.
 *   - a value whose destructor reaches back into its map dies with the map whole: evicted or replaced once the new
 *     value is in, cleared, destroyed with the map or moved over once nothing names it; clear() and the destructor
 *     allocate nothing; a key that cannot be assigned still evicts; a put() out of memory leaves a map that works on.
 *   - a put() that throws, whatever threw, leaves for each key the old reply or the new one, within the capacity.
 *   - what a key's equality throws leaves `contains` as it leaves `find`.
 *   - a reply whose type says it dies quietly leaves the map the same: a model of it, and what throws, agree.
 */

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <gtest/gtest.h>
#include <memory_resource>
#include <new>
#include <qb/core/patterns.h>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below counts each

// This binary's allocations, counted: what clear() and the destructor allocate is read as the count's difference.
namespace dedup_map_alloc {
std::atomic<std::size_t> made{0};
std::atomic<std::size_t> refuse{0}; ///< n: the n-th allocation from now is refused; 0: none is, or it was

/// MSVC's debug standard library allocates a container proxy in a std::string's move, which the standard makes noexcept: a
/// failure injected there terminates inside the library, whatever a map catches.
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
constexpr bool standard_library_allocates_in_noexcept = true;
#else
constexpr bool standard_library_allocates_in_noexcept = false;
#endif
} // namespace dedup_map_alloc

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    dedup_map_alloc::made.fetch_add(1, std::memory_order_relaxed);
    std::size_t const left = dedup_map_alloc::refuse.load(std::memory_order_relaxed);
    if (left != 0)
        dedup_map_alloc::refuse.store(left - 1, std::memory_order_relaxed);
    return left != 1;
}

namespace throwing_swap_test {
struct Key {
    int  value;
    bool operator==(const Key &) const = default;
};
} // namespace throwing_swap_test

template <>
struct std::hash<throwing_swap_test::Key> {
    std::size_t
    operator()(throwing_swap_test::Key key) const noexcept {
        return std::hash<int>{}(key.value);
    }
    friend void
    swap(hash &, hash &) noexcept(false) {}
};

static_assert(!std::is_nothrow_swappable_v<std::hash<throwing_swap_test::Key>>);
static_assert(!std::is_copy_assignable_v<qb::dedup_map<throwing_swap_test::Key, int>>);
static_assert(std::is_copy_assignable_v<qb::dedup_map<int, int>>);

namespace {
struct CopyFault {
    int   value;
    bool *fail_copy;

    CopyFault(int value, bool &fail_copy)
        : value(value)
        , fail_copy(&fail_copy) {}
    CopyFault(const CopyFault &other)
        : value(other.value)
        , fail_copy(other.fail_copy) {
        if (*fail_copy)
            throw std::runtime_error("copy failed");
    }
    CopyFault(CopyFault &&)                 = default;
    CopyFault &operator=(const CopyFault &) = default;
    CopyFault &operator=(CopyFault &&)      = default;
};
} // namespace

TEST(DedupMap, FindPromotesAndEvictsLeastRecentlyUsed) {
    qb::dedup_map<int, int> m(2);
    m.put(1, 10);
    m.put(2, 20);
    EXPECT_EQ(m.size(), 2u);

    // Touch 1 → 1 becomes MRU, so 2 is now the LRU candidate for eviction.
    ASSERT_NE(m.find(1), nullptr);
    EXPECT_EQ(*m.find(1), 10);

    m.put(3, 30); // over capacity → evict the LRU (2), NOT the just-touched 1.
    EXPECT_EQ(m.size(), 2u);
    EXPECT_EQ(m.find(2), nullptr) << "the least-recently-used entry must be evicted";
    ASSERT_NE(m.find(1), nullptr) << "a find()-promoted entry must survive eviction";
    ASSERT_NE(m.find(3), nullptr);
    EXPECT_EQ(*m.find(3), 30);
}

TEST(DedupMap, PutUpdatesInPlaceWithoutGrowth) {
    qb::dedup_map<int, int> m(2);
    m.put(1, 10);
    m.put(1, 11); // same key → replace value, no new entry
    EXPECT_EQ(m.size(), 1u) << "re-putting a key must update in place, not grow the map";
    ASSERT_NE(m.find(1), nullptr);
    EXPECT_EQ(*m.find(1), 11);
}

TEST(DedupMap, ContainsDoesNotPromote) {
    qb::dedup_map<int, int> m(2);
    m.put(1, 10);
    m.put(2, 20);
    EXPECT_TRUE(m.contains(1)); // peek at 1 — must NOT promote it
    EXPECT_FALSE(m.contains(9));
    // Since contains() did not promote 1, the LRU is still 1; inserting 3 evicts 1, not 2.
    m.put(3, 30);
    EXPECT_FALSE(m.contains(1)) << "contains() must not promote — 1 stays LRU and is evicted";
    EXPECT_TRUE(m.contains(2));
    EXPECT_TRUE(m.contains(3));
}

TEST(DedupMap, ClearEmpties) {
    qb::dedup_map<int, int> m(2);
    m.put(1, 10);
    m.put(2, 20);
    m.clear();
    EXPECT_EQ(m.size(), 0u);
    EXPECT_FALSE(m.contains(1));
    EXPECT_FALSE(m.contains(2));
    EXPECT_EQ(m.find(1), nullptr);
}

TEST(DedupMap, ZeroCapacityClampsToOne) {
    qb::dedup_map<int, int> z(0); // capacity clamps to >= 1
    EXPECT_EQ(z.capacity(), 1u);
    z.put(1, 1);
    z.put(2, 2); // evicts 1 (cap 1)
    EXPECT_EQ(z.size(), 1u);
    EXPECT_FALSE(z.contains(1));
    EXPECT_TRUE(z.contains(2));
}

TEST(DedupMap, CopyConstructionKeepsValuesAndLruIndependent) {
    qb::dedup_map<int, int> source(2);
    source.put(1, 10);
    source.put(2, 20);

    qb::dedup_map<int, int> copy(source);
    ASSERT_NE(copy.find(1), nullptr); // promote 1 only in the copy
    EXPECT_EQ(*copy.find(1), 10);
    source.put(1, 11); // changing the source must not change the copy
    EXPECT_EQ(*copy.find(1), 10);

    copy.put(3, 30); // copy's LRU is 2
    EXPECT_FALSE(copy.contains(2));
    EXPECT_TRUE(copy.contains(1));
    EXPECT_TRUE(source.contains(2));
    EXPECT_EQ(*source.find(1), 11);
}

TEST(DedupMap, CopyConstructionAllowsHashWithThrowingSwap) {
    qb::dedup_map<throwing_swap_test::Key, int> source(2);
    source.put({1}, 10);
    qb::dedup_map<throwing_swap_test::Key, int> copy(source);
    ASSERT_NE(copy.find({1}), nullptr);
    EXPECT_EQ(*copy.find({1}), 10);
}

TEST(DedupMap, CopyAssignmentSurvivesSourceDestruction) {
    qb::dedup_map<int, int> copy(2);
    copy.put(9, 90);
    {
        qb::dedup_map<int, int> source(2);
        source.put(1, 10);
        source.put(2, 20);
        copy = source;
    }

    EXPECT_FALSE(copy.contains(9));
    ASSERT_NE(copy.find(1), nullptr);
    EXPECT_EQ(*copy.find(1), 10);
    copy.put(3, 30);
    EXPECT_FALSE(copy.contains(2));
    EXPECT_TRUE(copy.contains(1));
    const auto &alias = copy;
    copy              = alias;
    EXPECT_EQ(*copy.find(1), 10);
}

TEST(DedupMap, FailedCopyAssignmentLeavesDestinationUnchanged) {
    bool                          fail_copy = false;
    qb::dedup_map<int, CopyFault> source(2);
    source.put(1, CopyFault{10, fail_copy});
    qb::dedup_map<int, CopyFault> destination(1);
    destination.put(9, CopyFault{90, fail_copy});

    fail_copy = true;
    EXPECT_THROW(destination = source, std::runtime_error);
    fail_copy = false;
    EXPECT_EQ(destination.capacity(), 1u);
    EXPECT_TRUE(destination.contains(9));
    EXPECT_FALSE(destination.contains(1));
    ASSERT_NE(destination.find(9), nullptr);
    EXPECT_EQ(destination.find(9)->value, 90);
}

TEST(DedupMap, MoveConstructionAndAssignmentRetainLru) {
    qb::dedup_map<int, int> source(2);
    source.put(1, 10);
    source.put(2, 20);
    qb::dedup_map<int, int> moved(std::move(source));
    source.clear();
    ASSERT_NE(moved.find(1), nullptr);
    moved.put(3, 30);
    EXPECT_FALSE(moved.contains(2));

    qb::dedup_map<int, int> assigned(1);
    assigned.put(9, 90);
    assigned = std::move(moved);
    moved.clear();
    EXPECT_EQ(assigned.capacity(), 2u);
    ASSERT_NE(assigned.find(1), nullptr);
    EXPECT_EQ(*assigned.find(1), 10);
    EXPECT_TRUE(assigned.contains(3));
}

// ---------------------------------------------------------------------------------------------
// A cached value whose destructor reaches back into its map -- a response holding a handle that tells the responder
// it is gone -- dies with the map whole. A Tattler, as it dies, looks a key up in its map and records what it saw (the
// map's size, whether the key is there and the key field of what it found); some also put an entry. A sticky one keeps
// its map when it is moved from: it would show an eviction that moved it out. An evicted value dies inside the list's
// pop_front(), which unlinks the node before it destroys the entry (libstdc++, libc++ and the MSVC STL).
// Until 3.4 clear() destroyed the values while the index still named them, an eviction destroyed the evicted value
// before the new entry was in, a replacement released the old value inside the assignment, the destructor destroyed
// the values after the index, and a move assignment destroyed the old values while the old index named them: a value
// reaching back read a list mid-clear or a destroyed index (AddressSanitizer: heap-use-after-free), or a half-made map.
// ---------------------------------------------------------------------------------------------
namespace dedup_map_reentry_test {

struct Tattler;
using Map = qb::dedup_map<int, Tattler>;

struct Seen {
    int         who;               ///< the key field of the value that died
    bool        moved_from;        ///< it was a moved-from value
    std::size_t size;              ///< the map's size as it died
    bool        found     = false; ///< its probe key was in the map
    int         found_who = -1;    ///< the key field of what the probe found
};
std::vector<Seen> g_seen;

struct Tattler {
    int  who        = 0;
    Map *map        = nullptr; ///< armed while set: it reaches back into this map as it dies
    int  probe      = 0;       ///< the key it looks up as it dies
    int  put_key    = 0;       ///< a key it puts (a disarmed value) as it dies; 0: none
    bool sticky     = false;   ///< a moved-from value keeps the map, and reaches back too
    bool moved_from = false;

    Tattler() = default;
    Tattler(int const w, Map &m, int const p, int const k = 0, bool const s = false)
        : who(w)
        , map(&m)
        , probe(p)
        , put_key(k)
        , sticky(s) {}
    Tattler(Tattler &&other) noexcept
        : who(other.who)
        , map(other.sticky ? other.map : std::exchange(other.map, nullptr))
        , probe(other.probe)
        , put_key(other.put_key)
        , sticky(other.sticky) {
        other.moved_from = true;
    }
    Tattler &
    operator=(Tattler &&other) noexcept {
        if (this != &other) {
            die(); // what this value held goes, as it would for a handle
            who              = other.who;
            map              = other.sticky ? other.map : std::exchange(other.map, nullptr);
            probe            = other.probe;
            put_key          = other.put_key;
            sticky           = other.sticky;
            other.moved_from = true;
        }
        return *this;
    }
    Tattler(Tattler const &)            = delete;
    Tattler &operator=(Tattler const &) = delete;
    ~Tattler() {
        die();
    }
    void die() noexcept;
};

void
Tattler::die() noexcept {
    Map *const m = std::exchange(map, nullptr);
    if (m == nullptr)
        return;
    Seen seen{who, moved_from, m->size()};
    if (Tattler const *const found = m->find(probe)) {
        seen.found     = true;
        seen.found_who = found->who;
    }
    g_seen.push_back(seen);
    if (put_key != 0)
        m->put(put_key, Tattler{});
}

} // namespace dedup_map_reentry_test

TEST(DedupMap, AValueDyingInClearMeetsAConsistentMapAndWhatItPutsGoesToo) {
    using namespace dedup_map_reentry_test;
    g_seen.clear();
    Map m(8);
    m.put(1, Tattler{1, m, 2, 101});   // 2 is being cleared: not found
    m.put(2, Tattler{2, m, 101, 102}); // 101, put by 1 as it died: found
    m.put(3, Tattler{3, m, 102});      // 102, put by 2: found
    m.clear();
    ASSERT_EQ(g_seen.size(), 3u);
    EXPECT_FALSE(g_seen[0].found) << "an entry being cleared is found by no lookup";
    EXPECT_TRUE(g_seen[1].found) << "what a dying value put is in the map, whole";
    EXPECT_TRUE(g_seen[2].found);
    // What size() counts is what a lookup finds, at each death: not an entry that no lookup names any more (Huly QB-1390).
    EXPECT_EQ(g_seen[0].size, 0u) << "no entry being cleared is counted";
    EXPECT_EQ(g_seen[1].size, 1u) << "101";
    EXPECT_EQ(g_seen[2].size, 2u) << "101 and 102";
    EXPECT_EQ(m.size(), 0u) << "what the dying values put goes too";
    for (int const key : {1, 2, 3, 101, 102})
        EXPECT_FALSE(m.contains(key)) << key;
    m.put(4, Tattler{});
    EXPECT_TRUE(m.contains(4)) << "the map works on";
}

// A key equal to no key, itself included: no lookup finds its entry, and an eviction has to find its name all the same.
TEST(DedupMap, AKeyEqualToNoneLeavesWithItsEntry) {
    qb::dedup_map<double, int> m(2);
    double const               none = std::numeric_limits<double>::quiet_NaN();
    for (int i = 0; i < 10; ++i) {
        m.put(none, i);
        EXPECT_LE(m.size(), 2u) << "the map holds no more than its capacity, after " << i + 1;
    }
    m.put(1., 1);
    m.put(2., 2);
    EXPECT_EQ(m.size(), 2u);
    EXPECT_FALSE(m.contains(none));
    ASSERT_NE(m.find(1.), nullptr);
    ASSERT_NE(m.find(2.), nullptr);
    EXPECT_EQ(*m.find(1.), 1);
    EXPECT_EQ(*m.find(2.), 2);
}

TEST(DedupMap, WhatADyingValuePutsUnderAnyKeyGoesInClearToo) {
    struct Putter {
        qb::dedup_map<double, Putter> *map = nullptr; ///< armed while set: it puts an entry under @c key as it dies
        double                         key = 0.;
        Putter()                           = default;
        Putter(qb::dedup_map<double, Putter> &m, double const k)
            : map(&m)
            , key(k) {}
        Putter(Putter &&other) noexcept
            : map(std::exchange(other.map, nullptr))
            , key(other.key) {}
        Putter &operator=(Putter &&) = delete;
        ~Putter() {
            if (auto *const m = std::exchange(map, nullptr)) {
                m->put(key, Putter{});
                EXPECT_EQ(m->contains(key), !std::isnan(key)) << "what a dying value put is in the map";
            }
        }
    };
    qb::dedup_map<double, Putter> m(8);
    m.put(1., Putter{m, std::numeric_limits<double>::quiet_NaN()}); // equal to no key, itself included
    m.put(2., Putter{m, 3.});                                       // the key of an entry that is being cleared too
    m.put(3., Putter{});
    m.clear();
    EXPECT_EQ(m.size(), 0u);
    EXPECT_FALSE(m.contains(3.));
    m.put(4., Putter{});
    EXPECT_EQ(m.size(), 1u);
}

TEST(DedupMap, AnEvictedValueDiesOnceTheNewEntryIsIn) {
    using namespace dedup_map_reentry_test;
    g_seen.clear();
    Map m(2);
    m.put(1, Tattler{1, m, 3});
    m.put(2, Tattler{}); // disarmed
    m.put(3, Tattler{}); // evicts 1
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].who, 1);
    EXPECT_EQ(g_seen[0].size, 2u) << "the map held its two entries, the new one in";
    EXPECT_TRUE(g_seen[0].found) << "the entry that evicted it was in";
    EXPECT_FALSE(m.contains(1));
    EXPECT_TRUE(m.contains(2));
    EXPECT_TRUE(m.contains(3));
}

TEST(DedupMap, AnEvictedValueDiesInItsNodeUnlinkedAndUnlistedTheNewEntryIn) {
    using namespace dedup_map_reentry_test;
    g_seen.clear();
    Map m(2);
    m.put(1, Tattler{1, m, 1, 0, true}); // sticky: had the eviction moved it out, its moved-from self would reach back too
    m.put(2, Tattler{});
    g_seen.clear();      // put()'s own argument, moved from into the node, reached back as it died
    m.put(3, Tattler{}); // evicts 1
    ASSERT_EQ(g_seen.size(), 1u) << "the evicted value is not moved: it dies where it stood, once";
    EXPECT_FALSE(g_seen[0].moved_from);
    EXPECT_EQ(g_seen[0].size, 2u) << "the new entry is in, and the evicted one's node out of the list";
    EXPECT_FALSE(g_seen[0].found) << "and out of the index";
    EXPECT_TRUE(m.contains(2));
    EXPECT_TRUE(m.contains(3));
}

// A response type that declares its copy and no move: a move of it copies, and leaves the value it came from as it was.
// An eviction that moved the value out left one to die in the node, before the new entry was in: what it put brought
// the map above its capacity.
TEST(DedupMap, AnEvictedValueOfATypeThatOnlyCopiesDiesWithTheMapWholeToo) {
    struct Copied {
        qb::dedup_map<int, Copied> *map = nullptr; ///< the one object it is given to puts an entry in it as it dies
        Copied()                        = default;
        Copied(Copied const &) noexcept {}
        Copied &
        operator=(Copied const &) noexcept {
            return *this;
        }
        ~Copied() {
            if (auto *const m = std::exchange(map, nullptr))
                m->put(9, Copied{});
        }
    };
    qb::dedup_map<int, Copied> m(2);
    m.put(1, Copied{});
    m.put(2, Copied{});
    const_cast<Copied *>(m.find(1))->map = &m;
    ASSERT_NE(m.find(2), nullptr); // 1 is the least recently used again
    m.put(3, Copied{});            // evicts 1, which puts 9, which evicts 2
    EXPECT_EQ(m.size(), 2u) << "the map holds no more than its capacity";
    EXPECT_FALSE(m.contains(1));
    EXPECT_FALSE(m.contains(2));
    EXPECT_TRUE(m.contains(3));
    EXPECT_TRUE(m.contains(9));
}

TEST(DedupMap, AReplacedValueDiesOnceItsSuccessorIsIn) {
    using namespace dedup_map_reentry_test;
    g_seen.clear();
    Map m(2);
    m.put(1, Tattler{1, m, 1});
    m.put(1, Tattler{11, m, 1});
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].who, 1);
    EXPECT_TRUE(g_seen[0].found);
    EXPECT_EQ(g_seen[0].found_who, 11) << "the replaced value saw its successor in the map";
    g_seen.clear();
    m.clear(); // 11 dies: a map being cleared
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_FALSE(g_seen[0].found);
}

TEST(DedupMap, AValueDyingWithTheMapMeetsItConsistentAndWhatItPutsGoesToo) {
    using namespace dedup_map_reentry_test;
    g_seen.clear();
    {
        Map m(4);
        m.put(1, Tattler{1, m, 2, 5});
        m.put(2, Tattler{2, m, 5});
    }
    ASSERT_EQ(g_seen.size(), 2u);
    EXPECT_FALSE(g_seen[0].found) << "an entry being destroyed is found by no lookup";
    EXPECT_TRUE(g_seen[1].found) << "what a dying value put is in the map, whole, until it goes too";
}

TEST(DedupMap, AValueMovedOverDiesFirstMeetingAnEmptyMap) {
    using namespace dedup_map_reentry_test;
    g_seen.clear();
    Map a(4);
    Map b(4);
    a.put(1, Tattler{1, a, 7});
    b.put(7, Tattler{});
    a = std::move(b);
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].who, 1);
    EXPECT_EQ(g_seen[0].size, 0u) << "the map's own entries go first";
    EXPECT_FALSE(g_seen[0].found);
    EXPECT_TRUE(a.contains(7));
    EXPECT_FALSE(a.contains(1));
}

// A key type that cannot be assigned -- a const member -- keys a dedup_map as it did in 3.3.0: an eviction never
// assigns a key.
namespace const_key_test {
struct Key {
    const int v;
    bool      operator==(const Key &) const = default;
};
} // namespace const_key_test

template <>
struct std::hash<const_key_test::Key> {
    std::size_t
    operator()(const_key_test::Key const &key) const noexcept {
        return std::hash<int>{}(key.v);
    }
};

static_assert(!std::is_copy_assignable_v<const_key_test::Key>);

TEST(DedupMap, AKeyThatCannotBeAssignedStillEvicts) {
    using const_key_test::Key;
    qb::dedup_map<Key, int> m(2);
    m.put(Key{1}, 10);
    m.put(Key{2}, 20);
    m.put(Key{3}, 30); // evicts 1
    EXPECT_FALSE(m.contains(Key{1}));
    EXPECT_TRUE(m.contains(Key{2}));
    ASSERT_NE(m.find(Key{3}), nullptr);
    EXPECT_EQ(*m.find(Key{3}), 30);
    m.clear();
    EXPECT_EQ(m.size(), 0u);
}

/**
 * @test clear() and the destructor allocate nothing: they drop the entries where they are, the index first. Counted by
 *       the replaced global allocation functions (qb_test_global_allocation.h), which first see what put() allocates;
 *       skipped where a sanitizer's runtime defines every allocation form and none can be replaced.
 */
TEST(DedupMap, ClearAndTheDestructorAllocateNothing) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none counted";
    std::optional<qb::dedup_map<int, int>> m(std::in_place, 8);
    const auto                             shown = dedup_map_alloc::made.load();
    for (int k = 1; k <= 5; ++k)
        m->put(k, k);
    ASSERT_GT(dedup_map_alloc::made.load(), shown) << "the count did not see the entries put() allocates";
    auto before = dedup_map_alloc::made.load();
    m->clear();
    EXPECT_EQ(dedup_map_alloc::made.load() - before, 0u) << "clear() allocated";
    EXPECT_EQ(m->size(), 0u);
    for (int k = 1; k <= 5; ++k)
        m->put(k, k);
    before = dedup_map_alloc::made.load();
    m.reset();
    EXPECT_EQ(dedup_map_alloc::made.load() - before, 0u) << "the destructor allocated";
}

/**
 * @test A put() that runs out of memory, at each allocation it makes in turn: it throws, the key is not found, no other
 *       entry of the map is lost but one it was evicting, and the puts that follow -- of the same key too -- are found,
 *       within the capacity. An entry the index had no memory to name must not take another entry of its key out of the
 *       index as it leaves.
 */
TEST(DedupMap, APutOutOfMemoryLeavesAMapThatWorksOn) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none refused";
    for (bool const full : {false, true}) {
        SCOPED_TRACE(full ? "the map full" : "room in the map");
        int refused = 0;
        for (std::size_t nth = 1;; ++nth) {
            qb::dedup_map<int, int> m(3);
            for (int k = 1; k <= (full ? 3 : 1); ++k)
                m.put(k, 10 * k);
            dedup_map_alloc::refuse.store(nth);
            bool threw = false;
            try {
                m.put(7, 70);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            bool const reached = dedup_map_alloc::refuse.exchange(0) == 0;
            ASSERT_EQ(threw, reached) << "allocation " << nth;
            if (!threw)
                break;
            ++refused;
            EXPECT_FALSE(m.contains(7)) << "allocation " << nth;
            EXPECT_LE(m.size(), 3u) << "allocation " << nth;
            m.put(7, 71);
            for (int k = 11; k <= 12; ++k) { // fills the map again: what the refused put left is evicted before 7
                m.put(k, 10 * k);
                EXPECT_LE(m.size(), 3u) << "allocation " << nth;
            }
            ASSERT_NE(m.find(7), nullptr) << "allocation " << nth;
            EXPECT_EQ(*m.find(7), 71);
            EXPECT_TRUE(m.contains(11) && m.contains(12)) << "allocation " << nth;
        }
        EXPECT_GE(refused, 1) << "no allocation was refused";
    }
}

// ---------------------------------------------------------------------------------------------
// A put() that throws, whatever throws in it: the hash, the copy of the key, the copy, the move or the assignment of the
// reply, an allocation. Each is made to throw at its n-th call, n = 1, 2, ... until the put() makes fewer. Whatever
// threw, the map holds for a key the reply it held or the one being put -- never an empty one, which a repeated request
// would be answered with --, no more entries than its capacity, and none that no key finds.
// ---------------------------------------------------------------------------------------------
namespace dedup_map_throw_test {

struct Refused {};
int g_until = 0; ///< n: the n-th call from now throws; 0: none does, or it did
void
may_throw() {
    if (g_until != 0 && --g_until == 0)
        throw Refused{};
}

struct Key {
    int         v;
    std::string text; ///< of the key: what a hash or a copy may allocate
    explicit Key(int const k)
        : v(k)
        , text("order " + std::to_string(k)) {}
    Key(Key const &o)
        : v(o.v)
        , text((may_throw(), o.text)) {}
    Key(Key &&) noexcept = default;
    Key &
    operator=(Key const &o) {
        may_throw();
        v    = o.v;
        text = o.text;
        return *this;
    }
    Key &operator=(Key &&) noexcept = default;
    bool
    operator==(Key const &o) const {
        return v == o.v;
    }
};

/// Its copies may throw, its moves too (`MoveThrows`), or its assignments alone; one that throws changes nothing.
template <bool MoveThrows>
struct Reply {
    std::string text;
    explicit Reply(std::string t)
        : text(std::move(t)) {}
    Reply(Reply const &o)
        : text((may_throw(), o.text)) {}
    Reply(Reply &&o) noexcept(!MoveThrows)
        : text((MoveThrows ? may_throw() : void(), std::move(o.text))) {}
    Reply &
    operator=(Reply const &o) {
        may_throw();
        text = o.text;
        return *this;
    }
    Reply &
    operator=(Reply &&o) noexcept(false) {
        may_throw();
        text = std::move(o.text);
        return *this;
    }
};

[[nodiscard]] std::string
receipt(int const key, char const *const which) {
    return "the receipt of order " + std::to_string(key) + ", already charged, " + which;
}

} // namespace dedup_map_throw_test

template <>
struct std::hash<dedup_map_throw_test::Key> { // not noexcept: the index then keeps no hash it could trust instead
    std::size_t
    operator()(dedup_map_throw_test::Key const &key) const {
        dedup_map_throw_test::may_throw();
        return std::hash<std::string>{}(key.text);
    }
};

namespace dedup_map_throw_test {

/// One put() of @p key in a map of @p held entries (capacity 4), @p refuse arming what throws at the n-th call.
template <typename Resp, typename Refuse, typename Reached>
int
put_that_throws(int const held, int const key, Refuse const refuse, Reached const reached) {
    int threw = 0;
    for (int nth = 1;; ++nth) {
        SCOPED_TRACE("the call " + std::to_string(nth));
        qb::dedup_map<Key, Resp> m(4);
        for (int k = 1; k <= held; ++k)
            m.put(Key(k), Resp(receipt(k, "first")));
        Key const  put(key);
        Resp const value(receipt(key, "second"));
        refuse(nth);
        bool caught = false;
        try {
            m.put(put, value);
        } catch (Refused const &) {
            caught = true;
        } catch (std::bad_alloc const &) {
            caught = true;
        }
        const bool threw_it = reached();
        EXPECT_EQ(caught, threw_it);
        if (!threw_it) {
            auto const *const now = m.find(put);
            EXPECT_TRUE(now != nullptr && now->text == receipt(key, "second"));
            return threw;
        }
        ++threw;
        EXPECT_LE(m.size(), m.capacity());
        std::size_t found = 0;
        for (int k = 1; k <= 9; ++k)
            if (auto const *const r = m.find(Key(k))) {
                ++found;
                EXPECT_TRUE(r->text == receipt(k, "first") || (k == key && r->text == receipt(k, "second")))
                    << "key " << k << " is answered \"" << r->text << '"';
            }
        EXPECT_EQ(found, m.size()) << "an entry no key finds";
        EXPECT_GE(found, static_cast<std::size_t>(held - 1)) << "more than one entry lost";
        if (key <= held) {
            EXPECT_NE(m.find(put), nullptr) << "the reply being replaced is lost: the effect would run again";
        }
        for (int k = 11; k <= 20; ++k) { // it works on, within its capacity
            m.put(Key(k), Resp(receipt(k, "first")));
            EXPECT_LE(m.size(), m.capacity());
            auto const *const r = m.find(Key(k));
            EXPECT_TRUE(r != nullptr && r->text == receipt(k, "first"));
        }
    }
}

template <typename Resp>
void
every_put_that_throws() {
    struct Row {
        int         held, key;
        char const *what;
    };
    for (Row const &row :
         {Row{4, 3, "a replacement"}, Row{4, 1, "a replacement of the oldest"}, Row{4, 9, "a new key, the map full"},
          Row{2, 9, "a new key, room in the map"}, Row{1, 1, "a replacement in a map of one"}}) {
        SCOPED_TRACE(row.what);
        EXPECT_GE(put_that_throws<Resp>(
                      row.held, row.key, [](int const n) { g_until = n; }, [] { return std::exchange(g_until, 0) == 0; }),
                  2)
            << "the program's code was not called";
        if constexpr (qb::test::global_allocation::replaced && !dedup_map_alloc::standard_library_allocates_in_noexcept)
            put_that_throws<Resp>(
                row.held, row.key, [](int const n) { dedup_map_alloc::refuse.store(static_cast<std::size_t>(n)); },
                [] { return dedup_map_alloc::refuse.exchange(0) == 0; });
    }
}

} // namespace dedup_map_throw_test

TEST(DedupMap, APutThatThrowsLeavesTheOldReplyOrTheNewOneWithinTheCapacity) {
    using namespace dedup_map_throw_test;
    static_assert(std::is_nothrow_move_constructible_v<Reply<false>> && !std::is_nothrow_move_assignable_v<Reply<false>>);
    static_assert(!std::is_nothrow_move_constructible_v<Reply<true>>);
    {
        SCOPED_TRACE("a reply whose assignment may throw");
        every_put_that_throws<Reply<false>>();
    }
    {
        SCOPED_TRACE("a reply whose move may throw");
        every_put_that_throws<Reply<true>>();
    }
}

// contains() asks the program's hash: what it throws reaches the caller, and the map holds what it held.
TEST(DedupMap, WhatTheHashThrowsReachesTheCallerOfContains) {
    using namespace dedup_map_throw_test;
    qb::dedup_map<Key, int> m(4);
    m.put(Key(1), 10);
    const Key held(1), other(2);
    for (Key const *key : {&held, &other}) {
        g_until = 1;
        EXPECT_THROW((void) m.contains(*key), Refused);
        EXPECT_EQ(std::exchange(g_until, 0), 0);
    }
    EXPECT_TRUE(m.contains(held));
    EXPECT_FALSE(m.contains(other));
}

// A reply of the standard library's, in a memory resource with a budget: its assignment allocates in it.
TEST(DedupMap, AReplyKeptInAMemoryResourceThatRunsOutIsNeverLeftEmpty) {
    struct Budget final : std::pmr::memory_resource {
        std::size_t left = 100;
        void *
        do_allocate(std::size_t const n, std::size_t const align) override {
            if (n > left)
                throw std::bad_alloc();
            left -= n;
            return std::pmr::new_delete_resource()->allocate(n, align);
        }
        void
        do_deallocate(void *const p, std::size_t const n, std::size_t const align) override {
            left += n;
            std::pmr::new_delete_resource()->deallocate(p, n, align);
        }
        bool
        do_is_equal(std::pmr::memory_resource const &o) const noexcept override {
            return this == &o;
        }
    } budget;
    constexpr char const *first  = "receipt 0001: charged 40 EUR, do not charge again";
    constexpr char const *second = "receipt 0001: charged 40 EUR, do not charge again, second copy of it, longer";

    qb::dedup_map<int, std::pmr::string> replies(8);
    replies.put(1, std::pmr::string(first, &budget));
    bool threw = false;
    try {
        replies.put(1, std::pmr::string(second));
    } catch (std::bad_alloc const &) {
        threw = true;
    }
    auto const *const now = replies.find(1);
    ASSERT_NE(now, nullptr);
    EXPECT_EQ(*now, threw ? first : second);
}

// ---------------------------------------------------------------------------------------------------------------------
// A reply that says it dies quietly (Huly QB-1284): what the compiler tells by itself, what a program says of its own
// type, and that the map answers the same with it.
// ---------------------------------------------------------------------------------------------------------------------
namespace dedup_map_quiet_test {

struct Number {
    int    code;
    double amount;
};
struct Said {
    int         code;
    std::string note;
    bool        operator==(Said const &) const = default;
};
struct Unsaid {
    int         code;
    std::string note;
    bool        operator==(Unsaid const &) const = default;
};

} // namespace dedup_map_quiet_test

template <>
inline constexpr bool qb::dedup_reply_dies_quietly<dedup_map_quiet_test::Said> = true;

namespace dedup_map_quiet_test {

template <typename... Replies>
inline constexpr bool all_quiet = (qb::dedup_reply_dies_quietly<Replies> && ...);
template <typename... Replies>
inline constexpr bool none_quiet = (!qb::dedup_reply_dies_quietly<Replies> && ...);

static_assert(all_quiet<int, double, Number, void *, std::string, std::wstring, std::vector<int>, std::vector<std::string>,
                        std::vector<std::vector<Number>>, Said, std::vector<Said>>);
static_assert(none_quiet<Unsaid, std::vector<Unsaid>, std::pmr::string, std::pmr::vector<int>, std::shared_ptr<int>, std::unique_ptr<int>,
                         std::function<void()>, std::vector<std::shared_ptr<int>>>);

/// The map beside the plainest LRU there is, a vector of pairs, least recently used first: they agree at every step.
template <typename Reply>
void
agrees_with_a_model() {
    std::minstd_rand                   random(7);
    qb::dedup_map<int, Reply>          map(8);
    std::vector<std::pair<int, Reply>> model;
    auto const                         place = [&](int const key) {
        return std::find_if(model.begin(), model.end(), [key](auto const &entry) { return entry.first == key; });
    };
    for (int step = 0; step < 20'000; ++step) {
        SCOPED_TRACE(step);
        int const  key  = static_cast<int>(random() % 12);
        auto const what = random() % 64;
        auto       held = place(key);
        if (what == 0) {
            map.clear();
            model.clear();
        } else if (what == 1) {
            auto other = std::move(map);
            map        = std::move(other);
        } else if (what < 24) {
            auto const *const found = map.find(key);
            ASSERT_EQ(found != nullptr, held != model.end());
            if (found != nullptr) {
                ASSERT_EQ(*found, held->second);
                std::rotate(held, held + 1, model.end());
            }
        } else {
            Reply reply{step, std::string(random() % 40, static_cast<char>('a' + step % 26))}; // in the string, or on the heap
            map.put(key, reply);
            if (held != model.end())
                model.erase(held);
            else if (model.size() == 8)
                model.erase(model.begin());
            model.emplace_back(key, std::move(reply));
        }
        ASSERT_EQ(map.size(), model.size());
        for (int other = 0; other < 12; ++other)
            ASSERT_EQ(map.contains(other), place(other) != model.end()) << other;
    }
}

} // namespace dedup_map_quiet_test

TEST(DedupMap, AReplyThatSaysItDiesQuietlyLeavesTheMapTheSame) {
    {
        SCOPED_TRACE("it says it");
        dedup_map_quiet_test::agrees_with_a_model<dedup_map_quiet_test::Said>();
    }
    {
        SCOPED_TRACE("it does not");
        dedup_map_quiet_test::agrees_with_a_model<dedup_map_quiet_test::Unsaid>();
    }
}

// A put() that memory is refused to, the reply a std::string: the compiler tells that one, and it is moved in place.
TEST(DedupMap, AQuietReplyIsNeverLeftEmptyByAPutThatThrows) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "the global allocation functions are not this program's";
    if (dedup_map_alloc::standard_library_allocates_in_noexcept)
        GTEST_SKIP() << "MSVC's debug standard library: an injected failure terminates inside it";
    std::string const first(60, 'a'), second(60, 'b');
    for (int const key : {1, 2, 3}) // held, held, new in a full map
        for (std::size_t n = 1;; ++n) {
            SCOPED_TRACE(::testing::Message() << "key " << key << ", allocation " << n << " refused");
            ASSERT_LT(n, 16u);
            qb::dedup_map<int, std::string> replies(2);
            replies.put(1, first);
            replies.put(2, first);
            std::string value = second;
            bool        threw = false;
            dedup_map_alloc::refuse.store(n);
            try {
                replies.put(key, std::move(value));
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            bool const refused = dedup_map_alloc::refuse.exchange(0) == 0;
            EXPECT_EQ(threw, refused);
            EXPECT_LE(replies.size(), 2u);
            for (int held = 1; held <= 3; ++held)
                if (auto const *const now = replies.find(held)) {
                    EXPECT_EQ(*now, held == key && !threw ? second : first) << held;
                }
            if (!refused)
                break;
        }
}

namespace throwing_equality_test {
struct Refused {};
struct Key {
    int                value;
    static inline bool throws = false;

    friend bool
    operator==(Key const &a, Key const &b) {
        if (throws)
            throw Refused{};
        return a.value == b.value;
    }
};
} // namespace throwing_equality_test

template <>
struct std::hash<throwing_equality_test::Key> {
    std::size_t
    operator()(throwing_equality_test::Key const &key) const noexcept {
        return static_cast<std::size_t>(key.value);
    }
};

/// `contains` was noexcept and ended the process there (Huly QB-1284).
TEST(DedupMap, WhatAKeysEqualityThrowsLeavesEveryLookup) {
    using throwing_equality_test::Key;
    qb::dedup_map<Key, int> cache(4);
    cache.put(Key{1}, 10);
    Key::throws = true;
    EXPECT_THROW((void) cache.find(Key{1}), throwing_equality_test::Refused);
    EXPECT_THROW((void) cache.contains(Key{1}), throwing_equality_test::Refused);
    Key::throws = false;
    EXPECT_TRUE(cache.contains(Key{1}));
    EXPECT_FALSE(cache.contains(Key{2}));
}
