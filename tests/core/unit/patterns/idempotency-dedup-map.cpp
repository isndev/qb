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
 */

#include <atomic>
#include <cstddef>
#include <optional>
#include <gtest/gtest.h>
#include <new>
#include <qb/core/patterns.h>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below counts each

// This binary's allocations, counted: what clear() and the destructor allocate is read as the count's difference.
namespace dedup_map_alloc {
std::atomic<std::size_t> made{0};
std::atomic<std::size_t> refuse{0}; ///< n: the n-th allocation from now is refused; 0: none is, or it was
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
    EXPECT_EQ(m.size(), 0u) << "what the dying values put goes too";
    for (int const key : {1, 2, 3, 101, 102})
        EXPECT_FALSE(m.contains(key)) << key;
    m.put(4, Tattler{});
    EXPECT_TRUE(m.contains(4)) << "the map works on";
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
