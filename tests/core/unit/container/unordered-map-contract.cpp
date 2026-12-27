/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/container/unordered-map-contract.cpp
 * @brief The `qb::unordered_map` properties the framework actually leans on, plus the one
 *        place its "drop-in for std::unordered_map" promise used to fail.
 *
 * `qb::unordered_map` is `ska::unordered_map`, unconditionally. Until 3.0.0 the alias resolved
 * to a *different container per build* — ska under `NDEBUG`, `std::unordered_map` otherwise —
 * which made the identity and layout of a public type depend on a build macro and aborted at
 * runtime when a Debug consumer linked a Release libqb. That switch is gone and
 * `qbmModuleConfig.cmake.in` carries a configure-time tripwire against its return, so these
 * tests now pin one container rather than two. (This file's own header claimed the switch was
 * still live until 3.0 — a per-build container is exactly the kind of claim that keeps reading
 * as true long after it stops being.)
 *
 * Three properties are load-bearing, and none was pinned anywhere:
 *
 * 1. **`it = map.erase(it)` while iterating visits every element exactly once.** The HTTP/2 server
 *    walks `_server_streams` and erases as it goes on the GOAWAY path
 *    (`qbm/http/2/protocol/server.h`), and the pattern recurs in the idle-stream sweep and the
 *    pending-flush loops. If the flat map's backward-shift deletion moved a not-yet-visited entry
 *    behind the cursor, streams would be silently skipped — no crash, just a stream that never
 *    gets its error event and never gets reclaimed.
 *
 * 2. **A reference into the map stays valid across a rehash** (node stability). `VirtualCore`
 *    holds `Actor` objects by `unique_ptr` inside the map and hands out raw pointers; the HTTP/2
 *    server takes `Http2ServerStream &` references and keeps using them across calls that can
 *    insert. Iterators are NOT stable across a rehash — only the pointed-to values are — so this
 *    test states both halves explicitly rather than leaving the distinction to folklore.
 *
 * 3. **`contains()` exists and agrees with `find()` and `count()`.** A qb addition to the fork:
 *    C++20 gave every standard associative container a `contains()`, upstream ska predates
 *    C++20, and the alias advertises itself as a drop-in — so its absence was the single point
 *    where that promise failed, and it failed as a compile error naming a template deep inside
 *    the vendored header. The test is a three-way agreement rather than a bare existence check,
 *    because a `contains()` that disagreed with `find()` would be worse than none at all, and it
 *    covers all four aliases: a member added to a shared base reaches map and set together, and
 *    only checking one is how the other silently misses it.
 *
 * 4. **The standard members the fork shipped broken behave as the standard says** (Huly QB-369 to
 *    QB-373). `try_emplace` builds the mapped value from all of its arguments, zero or several,
 *    and constructs nothing on a hit. `merge` moves the absent keys and leaves the present ones in
 *    the source. `bucket(key)` compiles and names a bucket of the table. With an allocator that
 *    is not equal to the source's, the allocator-extended move constructor and the move
 *    assignment re-allocate every element and free nothing through an allocator that did not
 *    allocate it; the move assignment also installs the source's hasher before it re-inserts.
 *    Upstream stole the storage regardless of the allocators, and re-inserted with the old hasher.
 *    qb's own callers (the event router, qbm-http's status handlers) only ever passed one argument
 *    to `try_emplace`, the only form that compiled. Nothing in qb calls `merge` or `bucket`, or uses
 *    a stateful allocator, so none of these defects was reached until now.
 *
 * 5. **The case-folding wrappers (`icase_unordered_map`, `icase_map`) erase through the folded
 *    key, whatever form the key arrives in** (Huly QB-279), and their iterator and range `erase`
 *    forms erase positions. qbm-http's `Headers::remove_header` is the caller that reached it.
 *
 * 6. **A value whose destructor reaches its table finds it whole and without its own entry** (Huly QB-1284). The node
 *    map's erase takes an entry out -- counted out, unlinked -- before it destroys its value; a destructor may erase
 *    another entry, and insert during an erase; a range erase takes its whole range out before the first of its values
 *    dies. The fork destroyed the value first, in a node still linked: `io_handler`'s session registry, whose table
 *    holds a session's last owner, destroyed a session twice when its destructor broadcast. The flat map's erase moves
 *    the value out of its slot and lets it die last, where its type moves without throwing.
 *
 * 7. **The node table's slots, walked as clear() walks them** (Huly QB-1284): the head of a slot's chain, reached through
 *    the table's detail access type (`ska::detailv10::slot_access`, no member of the public table), walked ascending and
 *    taken again after each erase, lets the values go in the order clear() destroys them, allocating nothing.
 *
 *    And the entries handed out (Huly QB-1396, `slot_access::hand_out`): the array taken out whole and the table left
 *    as a new one, the values let go in that same order by the table's owner, each after the owner was shown what it
 *    kept of it; a value's destructor finds the table with none of them, and what it puts in stays. Nothing is done
 *    for a table whose array a clear() walks.
 *
 * 8. **Each entry leaves the table just before its value dies** (Huly QB-1284). clear(), the destructor and the
 *    assignments of the node map let the entries go one by one, in 3.3.0's order, each unlinked and counted out before
 *    its value is destroyed: the value's destructor finds the table whole, without its own entry and with the others
 *    -- a search, a walk, size(), an erase by key or by a position it holds -- and may insert, reserve, rehash, clear()
 *    again, swap, move or assign the table; during clear() alone it may also end it, or what owns it. An insertion, a
 *    reserve or a rehash made meanwhile parts the table from the entries still to die: they die in the walk, in its
 *    order, and the table holds what was put in since. No value is destroyed twice, and clear() keeps the slots. 3.3.0
 *    destroyed each value in an entry still linked and counted, and an insertion, a second clear() or the table's end
 *    freed what the walk read next.
 *
 *    The flat table lets its values go all at once, before the first one dies, in their slots, which come back after the
 *    last: a destructor finds the table empty. In both tables, at every death, `size()` is what a walk visits and what
 *    `find()` finds. What dies quietly -- no destructor, a string, a pair of such -- pays for none of it.
 *
 * 9. **Whatever throws, the node table is whole and nothing is leaked** (Huly QB-1284): its count is what a walk visits,
 *    and each entry is found by its key. A hash that throws while the table takes another array leaves the table with the
 *    entries and the array it had; so do a comparison and an allocation. Under a policy whose slots do not tell one array's from
 *    another's -- the prime one -- the entries that go back are hashed again, and one whose hash throws again is let go
 *    and counted out. A value's destructor that throws leaves the entries it did not reach.
 *
 * 10. **No maximum load factor and no count loses an entry** (Huly QB-1284): the factor's magnitude is what counts, 0,
 *    infinity, a denormal and a NaN included, and a count of slots out of reach has 3.3.0's answer, or is refused where
 *    3.3.0 made an array that cannot be used.
 */

#include <algorithm>
#include <cstddef>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <qb/system/container/unordered_map.h>
#include <qb/system/container/unordered_set.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace {

/// Reported on a failure so the message names the container under test.
constexpr const char *
config_name() noexcept {
    return "qb::unordered_map -> ska::unordered_map (unconditional since 3.0.0)";
}

} // namespace

TEST(UnorderedMapContract, EraseWhileIteratingVisitsEveryElementExactlyOnce) {
    // Sized to cross several growth/shrink thresholds, since the hazard (if any) lives in the
    // rehash / backward-shift machinery rather than in any single erase.
    for (const int n : {8, 64, 512, 4096}) {
        qb::unordered_map<std::uint32_t, std::uint32_t> m;
        for (int i = 0; i < n; ++i)
            m[static_cast<std::uint32_t>(i)] = static_cast<std::uint32_t>(i);

        std::set<std::uint32_t> visited;
        for (auto it = m.begin(); it != m.end();) {
            ASSERT_TRUE(visited.insert(it->first).second)
                << config_name() << ", n=" << n << ": key " << it->first << " was visited twice — erase() moved an already-seen entry "
                << "back in front of the cursor";
            if (it->first % 2u == 0u)
                it = m.erase(it);
            else
                ++it;
        }

        EXPECT_EQ(visited.size(), static_cast<std::size_t>(n))
            << config_name() << ", n=" << n << ": the walk skipped " << (static_cast<std::size_t>(n) - visited.size())
            << " element(s) — erase() moved an unvisited entry behind the cursor";
        EXPECT_EQ(m.size(), static_cast<std::size_t>(n / 2)) << config_name() << ", n=" << n;
        for (int i = 0; i < n; ++i) {
            const bool present = m.find(static_cast<std::uint32_t>(i)) != m.end();
            EXPECT_EQ(present, (i % 2) != 0) << config_name() << ", n=" << n << ": key " << i << " survived the wrong way";
        }
    }
}

TEST(UnorderedMapContract, ValuesStayPutAcrossARehashEvenThoughIteratorsDoNot) {
    qb::unordered_map<std::uint32_t, std::uint64_t> m;
    m[1] = 0xAAAA;

    // A raw pointer to the mapped value — the shape VirtualCore and the HTTP/2 server both use.
    std::uint64_t *pinned = &m[1];
    *pinned               = 0xBBBB;

    // Force many rehashes.
    for (std::uint32_t i = 2; i < 4096; ++i)
        m[i] = i;

    ASSERT_NE(m.find(1), m.end());
    EXPECT_EQ(m[1], 0xBBBBu);
    EXPECT_EQ(*pinned, 0xBBBBu) << config_name()
                                << ": a reference into the map did NOT survive a rehash. VirtualCore hands out raw "
                                   "Actor* from its actor map and the HTTP/2 server keeps stream references across "
                                   "inserts — both would become use-after-free.";
    EXPECT_EQ(pinned, &m[1]) << config_name() << ": the mapped value moved during rehash";
}

// ---------------------------------------------------------------------------
// contains() — the drop-in promise, on all four aliases
// ---------------------------------------------------------------------------

namespace {

/// Assert the three lookups agree, on any of the four qb aliases. A `contains()` that
/// disagreed with `find()` would be worse than no `contains()` at all, so the property under
/// test is agreement, not existence.
template <typename Map>
void
expect_map_lookups_agree(const char *which) {
    Map m;
    for (int i = 0; i < 64; ++i)
        m[i] = i * 10;

    for (int i = 0; i < 128; ++i) {
        const bool by_find     = m.find(i) != m.end();
        const bool by_count    = m.count(i) != 0;
        const bool by_contains = m.contains(i);
        ASSERT_EQ(by_contains, by_find) << which << ": contains() disagrees with find() for key " << i;
        ASSERT_EQ(by_contains, by_count) << which << ": contains() disagrees with count() for key " << i;
        ASSERT_EQ(by_contains, i < 64) << which << ": wrong answer for key " << i;
    }

    // Erase must be observed by contains() too — a stale positive is the failure that would
    // matter, since it is the spelling most callers will reach for on a liveness check.
    m.erase(7);
    EXPECT_FALSE(m.contains(7)) << which << ": contains() still reports an erased key";
    EXPECT_EQ(m.find(7), m.end()) << which << ": find() still reports an erased key";

    // And on an empty container, where a bad end() comparison would show.
    Map empty;
    EXPECT_FALSE(empty.contains(0)) << which << ": contains() on an empty map";
}

template <typename Set>
void
expect_set_lookups_agree(const char *which) {
    Set s;
    for (int i = 0; i < 64; ++i)
        s.insert(i);

    for (int i = 0; i < 128; ++i) {
        const bool by_find     = s.find(i) != s.end();
        const bool by_contains = s.contains(i);
        ASSERT_EQ(by_contains, by_find) << which << ": contains() disagrees with find() for key " << i;
        ASSERT_EQ(by_contains, i < 64) << which << ": wrong answer for key " << i;
    }

    s.erase(7);
    EXPECT_FALSE(s.contains(7)) << which << ": contains() still reports an erased key";

    Set empty;
    EXPECT_FALSE(empty.contains(0)) << which << ": contains() on an empty set";
}

} // namespace

TEST(UnorderedMapContract, ContainsAgreesWithFindAndCountOnEveryAlias) {
    // Both node-based and flat variants: the member was added once to each vendored base
    // (sherwood_v10_table and sherwood_v3_table), and each base serves a map and a set.
    expect_map_lookups_agree<qb::unordered_map<int, int>>("qb::unordered_map");
    expect_map_lookups_agree<qb::unordered_flat_map<int, int>>("qb::unordered_flat_map");
    expect_set_lookups_agree<qb::unordered_set<int>>("qb::unordered_set");
    expect_set_lookups_agree<qb::unordered_flat_set<int>>("qb::unordered_flat_set");
}

TEST(UnorderedMapContract, ContainsWorksForANonTrivialKey) {
    // std::string keys exercise the hashing/equality path rather than the identity-hash one,
    // which is what most callers actually use (header names, actor service names, route paths).
    qb::unordered_map<std::string, int> m;
    m["alpha"] = 1;
    m["beta"]  = 2;

    EXPECT_TRUE(m.contains("alpha"));
    EXPECT_TRUE(m.contains("beta"));
    EXPECT_FALSE(m.contains("gamma"));
    EXPECT_EQ(m.contains("alpha"), m.find("alpha") != m.end());
    EXPECT_EQ(m.contains("gamma"), m.find("gamma") != m.end());

    qb::unordered_set<std::string> s{"one", "two"};
    EXPECT_TRUE(s.contains("one"));
    EXPECT_FALSE(s.contains("three"));
}

// ---------------------------------------------------------------------------
// try_emplace -- the mapped value from every argument, nothing on a hit (Huly QB-369)
// ---------------------------------------------------------------------------

namespace {

/// A mapped type that needs two constructor arguments, and has no default constructor.
struct two_args {
    int a;
    int b;
    two_args(int x, int y)
        : a(x)
        , b(y) {}
};

/// Counts every construction, copies and moves included.
int g_counted_made = 0;

struct counted {
    int v;
    explicit counted(int x)
        : v(x) {
        ++g_counted_made;
    }
    counted(const counted &o)
        : v(o.v) {
        ++g_counted_made;
    }
    counted(counted &&o) noexcept
        : v(o.v) {
        ++g_counted_made;
    }
    counted &operator=(const counted &) = default;
    counted &operator=(counted &&)      = default;
};

/// Neither copyable nor movable: only a table that builds the pair where it stays can hold it.
struct immovable {
    int v;
    explicit immovable(int x)
        : v(x) {}
    immovable(const immovable &)            = delete;
    immovable &operator=(const immovable &) = delete;
};

/// The two table families, as a type: `Tables::map<K, V>`.
struct node_tables {
    template <typename K, typename V>
    using map = qb::unordered_map<K, V>;
};
struct flat_tables {
    template <typename K, typename V>
    using map = qb::unordered_flat_map<K, V>;
};

template <typename Tables>
void
expect_try_emplace_contract(const char *which) {
    typename Tables::template map<int, int> zero;
    const auto [z, z_inserted] = zero.try_emplace(1);
    EXPECT_TRUE(z_inserted) << which;
    EXPECT_EQ(z->second, 0) << which << ": try_emplace(k) value-initialises the mapped value";

    typename Tables::template map<int, two_args> several;
    const auto [s, s_inserted] = several.try_emplace(2, 3, 4);
    EXPECT_TRUE(s_inserted) << which;
    EXPECT_EQ(s->second.a, 3) << which << ": try_emplace(k, a, b) builds the mapped value from (a, b)";
    EXPECT_EQ(s->second.b, 4) << which;

    typename Tables::template map<int, std::unique_ptr<int>> owning;
    EXPECT_TRUE(owning.try_emplace(5, std::make_unique<int>(50)).second) << which;
    auto keep                  = std::make_unique<int>(51);
    const auto [o, o_inserted] = owning.try_emplace(5, std::move(keep));
    EXPECT_FALSE(o_inserted) << which;
    EXPECT_EQ(*o->second, 50) << which << ": a hit leaves the mapped value alone";
    ASSERT_NE(keep.get(), nullptr) << which << ": a hit must not move from its arguments";
    EXPECT_EQ(*keep, 51) << which;

    typename Tables::template map<int, counted> hits;
    hits.try_emplace(7, 70);
    g_counted_made             = 0;
    const auto [h, h_inserted] = hits.try_emplace(7, 71);
    EXPECT_FALSE(h_inserted) << which;
    EXPECT_EQ(h->second.v, 70) << which;
    EXPECT_EQ(g_counted_made, 0) << which << ": a hit constructed a mapped value";
}

} // namespace

TEST(UnorderedMapContract, TryEmplaceBuildsTheMappedValueFromEveryArgument) {
    // Upstream forwarded `key, args...` to the PAIR's constructor: try_emplace(k) and
    // try_emplace(k, a, b) did not compile, on either table.
    expect_try_emplace_contract<node_tables>("qb::unordered_map");
    expect_try_emplace_contract<flat_tables>("qb::unordered_flat_map");
}

TEST(UnorderedMapContract, TryEmplaceOnTheNodeMapBuildsInPlace) {
    // The node table constructs the pair once, in the node it keeps for the element's lifetime;
    // the flat table builds a pair and moves it into its slot, because robin-hood displacement
    // relocates its elements anyway.
    qb::unordered_map<int, counted> m;
    g_counted_made = 0;
    EXPECT_TRUE(m.try_emplace(1, 10).second);
    EXPECT_EQ(g_counted_made, 1) << "a miss on the node map built the mapped value more than once";

    qb::unordered_map<int, immovable> pinned;
    const auto [it, inserted] = pinned.try_emplace(3, 30);
    EXPECT_TRUE(inserted);
    EXPECT_EQ(it->second.v, 30);
    for (int i = 4; i < 200; ++i) // growth relinks the nodes; it never moves an element
        pinned.try_emplace(i, i * 10);
    ASSERT_EQ(pinned.size(), 197u);
    EXPECT_EQ(pinned.find(3)->second.v, 30);
    EXPECT_EQ(pinned.find(199)->second.v, 1990);
}

// ---------------------------------------------------------------------------
// merge -- absent keys move, present keys stay in the source (Huly QB-372)
// ---------------------------------------------------------------------------

TEST(UnorderedMapContract, MergeMovesTheAbsentKeysAndLeavesThePresentOnes) {
    qb::unordered_map<int, std::string> dst{{1, "one"}};
    qb::unordered_map<int, std::string> src{{1, "uno"}, {2, "two"}, {3, "three"}};

    dst.merge(src);
    EXPECT_EQ(dst.size(), 3u);
    EXPECT_EQ(dst.at(1), "one") << "merge overwrote a key the destination already held";
    EXPECT_EQ(dst.at(2), "two");
    EXPECT_EQ(dst.at(3), "three");
    ASSERT_EQ(src.size(), 1u) << "the merged elements must LEAVE the source (upstream copied them)";
    EXPECT_EQ(src.at(1), "uno") << "the element whose key was already present stays in the source";

    // The rvalue overload has the same contract: the source keeps what was not taken.
    qb::unordered_map<int, std::string> more{{1, "eins"}, {4, "four"}};
    dst.merge(std::move(more));
    EXPECT_EQ(dst.size(), 4u);
    EXPECT_EQ(dst.at(4), "four");
    ASSERT_EQ(more.size(), 1u); // merge(&&) leaves the source valid, holding what it kept
    EXPECT_EQ(more.at(1), "eins");

    // Merging a map into itself changes nothing.
    dst.merge(dst);
    EXPECT_EQ(dst.size(), 4u);
    EXPECT_EQ(dst.at(1), "one");
}

TEST(UnorderedMapContract, MergeMovesAMoveOnlyMappedValue) {
    // Upstream copied through const iterators, in both overloads: neither compiled for a
    // move-only mapped type.
    qb::unordered_map<int, std::unique_ptr<int>> dst;
    dst.emplace(1, std::make_unique<int>(1));
    qb::unordered_map<int, std::unique_ptr<int>> src;
    src.emplace(1, std::make_unique<int>(-1));
    src.emplace(2, std::make_unique<int>(2));
    const int *moved = src.at(2).get();

    dst.merge(src);
    ASSERT_EQ(dst.size(), 2u);
    EXPECT_EQ(dst.at(2).get(), moved) << "the owned object moved, it was not rebuilt";
    EXPECT_EQ(*dst.at(1), 1);
    ASSERT_EQ(src.size(), 1u);
    EXPECT_EQ(*src.at(1), -1);

    qb::unordered_map<int, std::unique_ptr<int>> tail;
    tail.emplace(3, std::make_unique<int>(3));
    dst.merge(std::move(tail));
    EXPECT_EQ(*dst.at(3), 3);
}

namespace unordered_map_contract_test {

// A mapped value that counts how often it is moved or copied: a merge that relinks nodes builds none.
struct Counted {
    static inline int built = 0;
    int               value;
    explicit Counted(int v)
        : value(v) {}
    Counted(Counted &&other) noexcept
        : value(other.value) {
        ++built;
    }
    Counted(Counted const &other)
        : value(other.value) {
        ++built;
    }
    Counted &operator=(Counted &&) noexcept = default;
    Counted &operator=(Counted const &)     = default;
};

// Another hasher: std::unordered_map::merge accepts a source whose hasher and equality differ.
struct ShiftedHash {
    std::size_t
    operator()(int k) const noexcept {
        return std::hash<int>{}(k) * 31u + 7u;
    }
};

// Whether `D::merge` takes an `S` -- a requirement on the overload set, read without calling anything.
template <typename D, typename S>
concept merges_from = requires(D &dst, S &src) { dst.merge(src); };

} // namespace unordered_map_contract_test

TEST(UnorderedMapContract, MergeRelinksTheNodesItTakes) {
    // Huly QB-1004: merge allocated a node per element it took, built the element again in it and freed the
    // source's -- std::unordered_map::merge relinks the node, so "pointers and references to the transferred elements
    // remain valid, but now refer into *this". qb::unordered_map promises std's stability contract.
    using unordered_map_contract_test::Counted;
    qb::unordered_map<int, Counted> dst;
    dst.emplace(1, Counted(1));
    qb::unordered_map<int, Counted, unordered_map_contract_test::ShiftedHash> src;
    for (int k = 1; k <= 64; ++k)
        src.emplace(k, Counted(-k));
    const auto *taken = &*src.find(40);
    const auto *kept  = &*src.find(1);

    Counted::built = 0;
    dst.merge(src);
    EXPECT_EQ(Counted::built, 0) << "the merged elements were built again";
    ASSERT_EQ(dst.size(), 64u);
    EXPECT_EQ(&*dst.find(40), taken) << "a merged element moved to another address";
    EXPECT_EQ(dst.at(40).value, -40);
    EXPECT_EQ(dst.at(1).value, 1) << "the destination's own element was replaced";
    ASSERT_EQ(src.size(), 1u);
    EXPECT_EQ(&*src.find(1), kept) << "the element merge left behind moved";
    for (int k = 2; k <= 64; ++k)
        ASSERT_EQ(dst.at(k).value, -k) << k;

    // Every node of the source is still reachable and released exactly once: erase what is left, and let both go.
    src.erase(1);
    EXPECT_TRUE(src.empty());
    EXPECT_EQ(src.begin(), src.end());
}

TEST(UnorderedMapContract, TheFlatMapMergesAsTheNodeMapDoes) {
    // Huly QB-1004: qb::unordered_flat_map had no merge. An open-addressing table has no node to relink: the absent
    // keys MOVE in, one element each, the present ones stay in the source -- std's contract minus node stability,
    // which a flat table never offers.
    qb::unordered_flat_map<int, std::string> dst{{1, "one"}};
    qb::unordered_flat_map<int, std::string> src{{1, "uno"}, {2, "two"}, {3, "three"}};
    dst.merge(src);
    EXPECT_EQ(dst.size(), 3u);
    EXPECT_EQ(dst.at(1), "one");
    EXPECT_EQ(dst.at(2), "two");
    EXPECT_EQ(dst.at(3), "three");
    ASSERT_EQ(src.size(), 1u);
    EXPECT_EQ(src.at(1), "uno");

    qb::unordered_flat_map<int, std::string> more{{1, "eins"}, {4, "four"}};
    dst.merge(std::move(more));
    EXPECT_EQ(dst.at(4), "four");
    ASSERT_EQ(more.size(), 1u);
    EXPECT_EQ(more.at(1), "eins");
    dst.merge(dst);
    EXPECT_EQ(dst.size(), 4u);

    qb::unordered_flat_map<int, std::unique_ptr<int>> owner;
    qb::unordered_flat_map<int, std::unique_ptr<int>> giver;
    giver.emplace(5, std::make_unique<int>(5));
    const int *object = giver.at(5).get();
    owner.merge(giver);
    EXPECT_EQ(owner.at(5).get(), object) << "a move-only mapped value moved";
    EXPECT_TRUE(giver.empty());

    qb::unordered_flat_set<int> set_dst{1};
    qb::unordered_flat_set<int> set_src{1, 2};
    set_dst.merge(set_src);
    EXPECT_EQ(set_dst.size(), 2u);
    ASSERT_EQ(set_src.size(), 1u);
    EXPECT_TRUE(set_src.contains(1));

    // The source set holds the same element type, as std::unordered_set::merge's does; its hasher and equality may
    // differ. A set of another element type is no source: emplace() of a foreign element builds a T before its lookup,
    // so a merge from one emptied every element it then left behind.
    using unordered_map_contract_test::merges_from;
    using unordered_map_contract_test::ShiftedHash;
    EXPECT_TRUE((merges_from<qb::unordered_flat_set<int>, qb::unordered_flat_set<int, ShiftedHash>>) );
    EXPECT_FALSE((merges_from<qb::unordered_flat_set<std::string>, qb::unordered_flat_set<std::string_view>>) );
    EXPECT_FALSE((merges_from<qb::unordered_flat_set<long>, qb::unordered_flat_set<int>>) );
}

TEST(UnorderedMapContract, TheNodeSetMergesByRelinkingToo) {
    // The node set shares the node map's table: its merge relinks the same way (it had none before Huly QB-1004).
    qb::unordered_set<std::string> dst{"a"};
    qb::unordered_set<std::string> src{"a", "b", "c"};
    const std::string             *taken = &*src.find("b");
    dst.merge(src);
    ASSERT_EQ(dst.size(), 3u);
    EXPECT_EQ(&*dst.find("b"), taken) << "a merged element moved to another address";
    ASSERT_EQ(src.size(), 1u);
    EXPECT_TRUE(src.contains("a"));
    qb::unordered_set<std::string> more{"d"};
    dst.merge(std::move(more));
    EXPECT_TRUE(dst.contains("d"));
    EXPECT_TRUE(more.empty());
}

// ---------------------------------------------------------------------------
// bucket(key) -- compiles, and names a bucket of the table (Huly QB-373)
// ---------------------------------------------------------------------------

namespace {

template <typename Container>
void
expect_bucket_names_a_bucket(Container &c, const char *which) {
    for (int k = 0; k < 256; ++k) {
        const auto b = c.bucket(k);
        ASSERT_LT(b, c.bucket_count()) << which << ": bucket(" << k << ") is past the table";
        ASSERT_EQ(b, c.bucket(k)) << which << ": bucket(" << k << ") is not a function of the key";
    }
}

} // namespace

TEST(UnorderedMapContract, BucketOfAKeyNamesABucketOfTheTable) {
    // Upstream's node table spelled `.template index_for_hash<0>(...)` against a member that is
    // not a template: the first call to bucket() on a node map or set did not compile. An EMPTY node
    // table counts one bucket while its fibonacci policy (shift 63) spans the sentinel's two slots:
    // bucket(k) answered 1 for half the keys until it answered the empty case itself.
    qb::unordered_map<int, int> node_map;
    expect_bucket_names_a_bucket(node_map, "qb::unordered_map (empty)");
    qb::unordered_set<int> node_set;
    expect_bucket_names_a_bucket(node_set, "qb::unordered_set (empty)");
    for (int i = 0; i < 1000; ++i) {
        node_map[i] = i;
        node_set.insert(i);
    }
    expect_bucket_names_a_bucket(node_map, "qb::unordered_map");
    expect_bucket_names_a_bucket(node_set, "qb::unordered_set");

    // An EMPTY flat table counted no bucket at all while its policy answered 0 or 1 (Huly QB-1004): bucket(k) was past
    // the table, and the two families disagreed on what an empty table holds. Both count the one bucket every key is in.
    qb::unordered_flat_map<int, int> flat_map;
    qb::unordered_flat_set<int>      flat_set;
    EXPECT_EQ(flat_map.bucket_count(), (qb::unordered_map<int, int>().bucket_count())) << "an empty table, two answers";
    EXPECT_EQ(flat_set.bucket_count(), (qb::unordered_set<int>().bucket_count()));
    expect_bucket_names_a_bucket(flat_map, "qb::unordered_flat_map (empty)");
    expect_bucket_names_a_bucket(flat_set, "qb::unordered_flat_set (empty)");
    for (int i = 0; i < 1000; ++i) {
        flat_map[i] = i;
        flat_set.insert(i);
    }
    expect_bucket_names_a_bucket(flat_map, "qb::unordered_flat_map");
    expect_bucket_names_a_bucket(flat_set, "qb::unordered_flat_set");
}

// ---------------------------------------------------------------------------
// Moves across unequal allocators (Huly QB-370, QB-371)
// ---------------------------------------------------------------------------

namespace {

/// One allocator identity: the allocators of a type compare equal exactly when they share a
/// ledger, so two ledgers are two allocators neither of which may free the other's storage.
struct alloc_ledger {
    std::size_t live = 0;
};

/// Which ledger allocated each live block. A block freed through any other ledger is a foreign
/// free: storage released by an allocator that did not allocate it.
struct alloc_registry {
    std::map<const void *, alloc_ledger *> owner;
    std::size_t                            foreign_frees = 0;
    std::size_t                            unknown_frees = 0;
};

alloc_registry &
registry() {
    static alloc_registry r;
    return r;
}

template <typename T, typename Propagate = std::false_type>
struct ledger_alloc {
    using value_type                             = T;
    using propagate_on_container_move_assignment = Propagate;
    template <typename U>
    struct rebind {
        using other = ledger_alloc<U, Propagate>;
    };

    alloc_ledger *ledger;

    explicit ledger_alloc(alloc_ledger &l) noexcept
        : ledger(&l) {}
    template <typename U>
    ledger_alloc(const ledger_alloc<U, Propagate> &o) noexcept
        : ledger(o.ledger) {}

    T *
    allocate(std::size_t n) {
        auto *p             = static_cast<T *>(::operator new(n * sizeof(T)));
        registry().owner[p] = ledger;
        ++ledger->live;
        return p;
    }
    void
    deallocate(T *p, std::size_t) noexcept {
        auto &reg = registry();
        auto  it  = reg.owner.find(p);
        if (it == reg.owner.end()) {
            ++reg.unknown_frees;
        } else {
            if (it->second != ledger)
                ++reg.foreign_frees;
            --it->second->live;
            reg.owner.erase(it);
        }
        ::operator delete(p);
    }

    friend bool
    operator==(const ledger_alloc &a, const ledger_alloc &b) noexcept {
        return a.ledger == b.ledger;
    }
    friend bool
    operator!=(const ledger_alloc &a, const ledger_alloc &b) noexcept {
        return a.ledger != b.ledger;
    }
};

/// A hasher with state: two seeds place the same key in different buckets.
struct seeded_hash {
    std::uint64_t seed = 0;
    seeded_hash()      = default;
    explicit seeded_hash(std::uint64_t s)
        : seed(s) {}
    std::size_t
    operator()(int k) const noexcept {
        return static_cast<std::size_t>((static_cast<std::uint64_t>(static_cast<std::uint32_t>(k)) + seed) * 0x9E3779B97F4A7C15ull);
    }
};

template <typename Propagate = std::false_type>
using ledger_pair_alloc = ledger_alloc<std::pair<const int, std::string>, Propagate>;

template <typename Propagate = std::false_type>
using ledger_node_map = qb::unordered_map<int, std::string, seeded_hash, std::equal_to<int>, ledger_pair_alloc<Propagate>>;
template <typename Propagate = std::false_type>
using ledger_flat_map = qb::unordered_flat_map<int, std::string, seeded_hash, std::equal_to<int>, ledger_pair_alloc<Propagate>>;

std::string
value_of(int k) {
    return "value-" + std::to_string(k) + "-long-enough-to-leave-the-small-string-buffer";
}

template <typename Map>
void
fill_with_values(Map &m, int n) {
    for (int k = 0; k < n; ++k)
        m.emplace(k, value_of(k));
}

template <typename Map>
void
expect_holds(Map &m, int n, const char *which) {
    ASSERT_EQ(m.size(), static_cast<std::size_t>(n)) << which;
    for (int k = 0; k < n; ++k) {
        const auto it = m.find(k);
        ASSERT_NE(it, m.end()) << which << ": key " << k << " is in the table and find() misses it";
        EXPECT_EQ(it->second, value_of(k)) << which;
    }
}

/// QB-370: the allocator-extended move constructor with an allocator unequal to the source's.
template <typename Map>
void
expect_alloc_extended_move(const char *which) {
    using A    = ledger_pair_alloc<>;
    registry() = {};
    alloc_ledger la, lb;
    {
        Map src(A{la});
        fill_with_values(src, 300);
        Map dst(std::move(src), A{lb});
        expect_holds(dst, 300, which);
        dst.emplace(1000, value_of(1000)); // grows dst through ITS allocator
        src.emplace(2000, value_of(2000)); // the source stays usable, through its own
        EXPECT_EQ(src.count(2000), 1u) << which;
    }
    EXPECT_EQ(registry().foreign_frees, 0u) << which << ": a block was freed by an allocator that did not allocate it";
    EXPECT_EQ(registry().unknown_frees, 0u) << which;
    EXPECT_EQ(la.live, 0u) << which;
    EXPECT_EQ(lb.live, 0u) << which;

    // Control: with an EQUAL allocator the storage is stolen -- no block allocated, none freed.
    registry() = {};
    {
        Map src(A{la});
        fill_with_values(src, 300);
        const std::size_t before = la.live;
        Map               dst(std::move(src), A{la});
        EXPECT_EQ(la.live, before) << which << ": an equal-allocator move must steal, not rebuild";
        expect_holds(dst, 300, which);
    }
    EXPECT_EQ(registry().foreign_frees, 0u) << which;
    EXPECT_EQ(la.live, 0u) << which;
}

/// QB-371: the move assignment between unequal, non-propagating allocators, with hashers that
/// place the keys differently.
template <template <typename> class MapOf>
void
expect_move_assignment(const char *which) {
    using A    = ledger_pair_alloc<>;
    registry() = {};
    alloc_ledger la, lb;
    {
        MapOf<std::false_type> dst(0, seeded_hash{1}, std::equal_to<int>{}, A{la});
        dst.emplace(9999, value_of(9999));
        MapOf<std::false_type> src(0, seeded_hash{2}, std::equal_to<int>{}, A{lb});
        fill_with_values(src, 300);

        dst = std::move(src);
        EXPECT_EQ(dst.hash_function().seed, 2u) << which << ": the source's hasher was not installed";
        expect_holds(dst, 300, which);
        EXPECT_EQ(dst.count(9999), 0u) << which;
        for (int k = 0; k < 300; ++k)
            EXPECT_EQ(dst.erase(k), 1u) << which << ": erase(" << k << ") missed a key the table holds";
        EXPECT_TRUE(dst.empty()) << which;
    }
    EXPECT_EQ(registry().foreign_frees, 0u) << which;
    EXPECT_EQ(registry().unknown_frees, 0u) << which;
    EXPECT_EQ(la.live, 0u) << which;
    EXPECT_EQ(lb.live, 0u) << which;

    // Control 1: equal allocators -- the storage is swapped, never rebuilt.
    registry() = {};
    {
        MapOf<std::false_type> dst(0, seeded_hash{1}, std::equal_to<int>{}, A{la});
        MapOf<std::false_type> src(0, seeded_hash{2}, std::equal_to<int>{}, A{la});
        fill_with_values(src, 300);
        const std::size_t before = la.live;
        dst                      = std::move(src);
        EXPECT_EQ(la.live, before) << which << ": an equal-allocator move assignment allocated or freed";
        expect_holds(dst, 300, which);
    }
    EXPECT_EQ(registry().foreign_frees, 0u) << which;

    // Control 2: a propagating allocator travels with the storage.
    using P    = ledger_pair_alloc<std::true_type>;
    registry() = {};
    {
        MapOf<std::true_type> dst(0, seeded_hash{1}, std::equal_to<int>{}, P{la});
        dst.emplace(9999, value_of(9999));
        MapOf<std::true_type> src(0, seeded_hash{2}, std::equal_to<int>{}, P{lb});
        fill_with_values(src, 300);
        dst = std::move(src);
        expect_holds(dst, 300, which);
    }
    EXPECT_EQ(registry().foreign_frees, 0u) << which;
    EXPECT_EQ(la.live, 0u) << which;
    EXPECT_EQ(lb.live, 0u) << which;
}

template <typename P>
using node_map_of = ledger_node_map<P>;
template <typename P>
using flat_map_of = ledger_flat_map<P>;

// noexcept tells the truth: the steal cannot throw, the element-wise path allocates.
using std_node  = qb::unordered_map<int, int>;
using std_flat  = qb::unordered_flat_map<int, int>;
using std_alloc = std::allocator<std::pair<const int, int>>;
static_assert(std::is_nothrow_move_constructible_v<std_node> && std::is_nothrow_move_assignable_v<std_node>);
static_assert(std::is_nothrow_move_constructible_v<std_flat> && std::is_nothrow_move_assignable_v<std_flat>);
static_assert(std::is_nothrow_constructible_v<std_node, std_node &&, const std_alloc &>);
static_assert(std::is_nothrow_constructible_v<std_flat, std_flat &&, const std_alloc &>);
static_assert(!std::is_nothrow_move_assignable_v<ledger_node_map<>>, "unequal non-propagating allocators re-allocate");
static_assert(!std::is_nothrow_move_assignable_v<ledger_flat_map<>>, "unequal non-propagating allocators re-allocate");
static_assert(std::is_nothrow_move_assignable_v<ledger_node_map<std::true_type>>, "a propagating allocator only swaps");
static_assert(std::is_nothrow_move_assignable_v<ledger_flat_map<std::true_type>>, "a propagating allocator only swaps");
static_assert(!std::is_nothrow_constructible_v<ledger_node_map<>, ledger_node_map<> &&, const ledger_pair_alloc<> &>);
static_assert(!std::is_nothrow_constructible_v<ledger_flat_map<>, ledger_flat_map<> &&, const ledger_pair_alloc<> &>);

} // namespace

TEST(UnorderedMapContract, AnAllocatorExtendedMoveFreesEveryBlockThroughItsAllocator) {
    // Upstream stole the source's storage whatever the allocators, and the destination later
    // freed, through ITS allocator, blocks the source's allocator had made.
    expect_alloc_extended_move<ledger_node_map<>>("qb::unordered_map");
    expect_alloc_extended_move<ledger_flat_map<>>("qb::unordered_flat_map");
}

TEST(UnorderedMapContract, AMoveAssignmentAcrossUnequalAllocatorsKeepsEveryKeyFindable) {
    // Upstream re-inserted the elements with the destination's OLD hasher and installed the
    // source's afterwards: every key sat in the bucket of a hash the table no longer computed.
    expect_move_assignment<node_map_of>("qb::unordered_map");
    expect_move_assignment<flat_map_of>("qb::unordered_flat_map");
}

// --- 5. The case-folding wrappers erase through the folded key, whatever the key form ----------
// `icase_basic_map` stores every key folded to lower case, so each lookup must fold its argument
// first. Its key `erase` did, but the wrapper also imported the base's whole `erase` overload set
// to expose the iterator forms, and that set includes the base's NON-folding `erase(const Key &)`.
// For a `const std::string` lvalue the folding template deduces the very same parameter type, the
// non-template wins the tie, and the lookup ran case-sensitively against the folded storage:
// `remove_header(name)` with a `const std::string` silently kept the header (Huly QB-279). The
// same import gave the iterator forms to the folding template on the ska map, where `erase(it)`
// did not compile at all.

namespace {

template <typename Map>
[[nodiscard]] Map
icase_fixture() {
    Map map;
    map.emplace("Content-Length", 1);
    map.emplace("X-Other", 2);
    return map;
}

} // namespace

template <typename Map>
class IcaseMapErase : public ::testing::Test {};
using IcaseMaps = ::testing::Types<qb::icase_unordered_map<int>, qb::icase_map<int>>;
TYPED_TEST_SUITE(IcaseMapErase, IcaseMaps);

TYPED_TEST(IcaseMapErase, EveryKeyFormErasesThroughTheFoldedKey) {
    using Map                = TypeParam;
    const auto expect_erased = [](Map &map, std::size_t erased, const char *form) {
        EXPECT_EQ(erased, 1u) << form << ": the key was not found through its folded form";
        EXPECT_FALSE(map.has("content-length")) << form;
        EXPECT_EQ(map.size(), 1u) << form << ": the wrong entry went";
        EXPECT_TRUE(map.has("x-other")) << form;
    };

    {
        Map               map = icase_fixture<Map>();
        const std::string key = "CONTENT-length";
        expect_erased(map, map.erase(key), "const std::string lvalue");
    }
    {
        Map         map = icase_fixture<Map>();
        std::string key = "content-LENGTH";
        expect_erased(map, map.erase(key), "std::string lvalue");
    }
    {
        Map map = icase_fixture<Map>();
        expect_erased(map, map.erase(std::string("Content-Length")), "std::string rvalue");
    }
    {
        Map                    map = icase_fixture<Map>();
        const std::string_view key = "CONTENT-LENGTH";
        expect_erased(map, map.erase(key), "std::string_view");
    }
    {
        Map map = icase_fixture<Map>();
        expect_erased(map, map.erase("Content-length"), "string literal");
    }
    {
        Map               map    = icase_fixture<Map>();
        const std::string absent = "Content-Type";
        EXPECT_EQ(map.erase(absent), 0u) << "an absent key erased something";
        EXPECT_EQ(map.size(), 2u);
    }
}

TYPED_TEST(IcaseMapErase, IteratorAndRangeFormsErasePositionsNotKeys) {
    using Map = TypeParam;
    {
        Map  map = icase_fixture<Map>();
        auto it  = map.find("X-OTHER");
        ASSERT_TRUE(it != map.end());
        map.erase(it); // iterator lvalue
        EXPECT_EQ(map.size(), 1u);
        EXPECT_FALSE(map.has("x-other"));
        map.erase(map.begin()); // iterator rvalue
        EXPECT_TRUE(map.empty());
    }
    {
        Map        map = icase_fixture<Map>();
        const auto it  = std::as_const(map).find("content-length");
        ASSERT_TRUE(it != map.cend());
        map.erase(it); // const_iterator lvalue
        EXPECT_EQ(map.size(), 1u);
        EXPECT_TRUE(map.has("x-other"));
    }
    {
        Map map = icase_fixture<Map>();
        map.erase(map.cbegin(), map.cend()); // range
        EXPECT_TRUE(map.empty());
    }
}

// --- 6. A lookup folds its key on the stack; only an insert builds the folded std::string -------
// `find`, `has`, `at` and `erase(key)` used to call `_Trait::convert` -- a std::string of the folded
// key, heap-allocated past the small-string capacity -- for every lookup. They now fold the key into
// a stack buffer and look that view up through the base map's transparent hash and equality
// (`qb::string_hash` / `std::equal_to<>`, or `std::less<>` for icase_map); only a key longer than the
// buffer, and every INSERT (the stored key must be the folded std::string), still convert. The hash
// values are std::hash<std::string>'s, so buckets and iteration order are what they were.

namespace {

/// `string_to_lower` with counters: how many keys were converted (a std::string built) and how many
/// were folded in place.
struct counting_fold_trait {
    using folds_as = counting_fold_trait; // else a build with assertions converts each key it folds, to compare

    inline static int converts = 0;
    inline static int folds    = 0;

    template <std::size_t N>
    static std::string
    convert(const char (&str)[N]) {
        ++converts;
        return qb::string_to_lower::convert(str);
    }
    static std::string
    convert(std::string const &str) {
        ++converts;
        return qb::string_to_lower::convert(str);
    }
    static std::string
    convert(std::string_view const &str) {
        ++converts;
        return qb::string_to_lower::convert(str);
    }
    static void
    fold(const char *src, char *dst, std::size_t n) noexcept {
        ++folds;
        qb::string_to_lower::fold(src, dst, n);
    }
    static void
    reset() noexcept {
        converts = folds = 0;
    }
};

/// The byte-wise reference the eight-byte fold must agree with.
char
reference_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
}

} // namespace

template <typename Map>
class IcaseMapLookup : public ::testing::Test {};
using CountingIcaseMaps =
    ::testing::Types<qb::icase_basic_map<qb::unordered_map<std::string, int, qb::string_hash, std::equal_to<>>, counting_fold_trait>,
                     qb::icase_basic_map<std::map<std::string, int, std::less<>>, counting_fold_trait>>;
TYPED_TEST_SUITE(IcaseMapLookup, CountingIcaseMaps);

TYPED_TEST(IcaseMapLookup, LookupsFoldOnTheStackAndInsertsConvert) {
    using Map = TypeParam;
    counting_fold_trait::reset();
    Map map;
    map["Content-Length"] = 1;
    map.emplace("X-Other", 2);
    map.try_emplace(std::string("Transfer-Encoding"), 3);
    EXPECT_EQ(counting_fold_trait::converts, 3) << "every insert builds the folded key";
    EXPECT_EQ(counting_fold_trait::folds, 0);

    const std::string      lvalue = "CONTENT-length";
    const std::string_view view   = "x-OTHER";
    const char            *ptr    = "transfer-ENCODING";
    counting_fold_trait::reset();
    EXPECT_EQ(map.find("content-LENGTH")->second, 1) << "string literal";
    EXPECT_EQ(map.find(lvalue)->second, 1) << "const std::string";
    EXPECT_EQ(map.find(view)->second, 2) << "std::string_view";
    EXPECT_EQ(map.find(ptr)->second, 3) << "const char *";
    EXPECT_TRUE(map.has("CONTENT-LENGTH") && map.has(lvalue) && map.has(view) && map.has(ptr));
    EXPECT_EQ(map.at(lvalue), 1);
    EXPECT_EQ(std::as_const(map).at(ptr), 3);
    EXPECT_TRUE(std::as_const(map).find(view) != map.cend());
    EXPECT_EQ(counting_fold_trait::converts, 0) << "a lookup never builds a std::string";
    EXPECT_EQ(counting_fold_trait::folds, 11) << "one stack fold per lookup";

    counting_fold_trait::reset();
    EXPECT_THROW((void) map.at("absent"), std::out_of_range);
    EXPECT_THROW((void) std::as_const(map).at(std::string("absent")), std::out_of_range);
    EXPECT_EQ(counting_fold_trait::converts, 0);

    counting_fold_trait::reset();
    EXPECT_EQ(map.erase(lvalue), 1u) << "erase folds the const std::string on the stack too";
    EXPECT_EQ(map.erase("absent"), 0u);
    EXPECT_FALSE(map.has("content-length"));
    EXPECT_EQ(map.size(), 2u);
    EXPECT_EQ(counting_fold_trait::converts, 0);
    EXPECT_EQ(counting_fold_trait::folds, 3);
}

TYPED_TEST(IcaseMapLookup, AKeyLongerThanTheStackBufferIsConvertedAndStillFound) {
    using Map = TypeParam;
    Map               map;
    const std::string stored(200, 'K');
    map[stored] = 7;
    counting_fold_trait::reset();
    EXPECT_EQ(map.find(std::string(200, 'k'))->second, 7);
    EXPECT_TRUE(map.has(stored));
    EXPECT_EQ(map.erase(std::string_view(stored)), 1u);
    EXPECT_TRUE(map.empty());
    EXPECT_EQ(counting_fold_trait::converts, 3) << "a 200-byte key does not fit the stack buffer";
    EXPECT_EQ(counting_fold_trait::folds, 0);
}

namespace {

/// The three folds of one text -- into a buffer, onto itself, and writing only what changes -- against the reference.
/// Returns how many bytes the fold changes, so a caller can prove its texts did put the folds to work.
std::size_t
expect_the_three_folds_agree(const std::string &in, const char *where) {
    const std::size_t n = in.size();
    std::string       expected(in);
    std::size_t       changed = 0;
    for (auto &c : expected) {
        const char folded = reference_lower(c);
        changed += folded != c;
        c = folded;
    }
    std::string out(n, '\0');
    qb::string_to_lower::fold(in.data(), out.data(), n);
    EXPECT_EQ(out, expected) << "into a buffer, " << where << ", n=" << n;
    std::string in_place(in);
    qb::string_to_lower::fold(in_place.data(), in_place.data(), n);
    EXPECT_EQ(in_place, expected) << "in place, " << where << ", n=" << n;
    std::string changed_only(in);
    qb::detail::icase_lower_in_place(changed_only.data(), n);
    EXPECT_EQ(changed_only, expected) << "fold_in_place, " << where << ", n=" << n;
    return changed;
}

} // namespace

TEST(StringToLower, FoldAgreesWithTheByteWiseReferenceAtEveryLengthAndWordBoundary) {
    // Every byte value, then letters around both ends of the range: every window of up to forty bytes, from EVERY
    // start. Until 3.4 the starts stopped at 24, so no window reached the first capital (the byte 65) and the three
    // folds were compared with the reference only over texts a fold leaves as they are: a fold that lowercased nothing
    // past its first byte, or skipped its last word, passed every comparison here.
    std::string source;
    for (int b = 0; b < 256; ++b)
        source.push_back(static_cast<char>(b));
    source += "aZ-AzZ@[`{Az";
    std::size_t changed = 0;
    for (std::size_t n = 0; n <= 40; ++n) {
        for (std::size_t start = 0; start + n <= source.size(); ++start)
            changed += expect_the_three_folds_agree(source.substr(start, n), ("start=" + std::to_string(start)).c_str());
    }
    EXPECT_GT(changed, 20000u) << "the windows must cross the capitals: a fold is only compared where it changes a byte";

    // Drawn texts, capitals among the bytes that sit on each side of them and the same letters with the high bit set:
    // a capital at any place in a word, a word with one capital or eight, a tail with a capital only in its last bytes.
    const std::string alphabet = std::string("AZMQ@[`{azmq-_ 09\xC1\xDA\xE1\xFA\x7F\x80\xFF") + '\0';
    std::uint64_t     state    = 0x9E3779B97F4A7C15ULL;
    const auto        draw     = [&state](std::uint64_t bound) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::size_t>(state % bound);
    };
    std::size_t drawn_changed = 0;
    for (int text = 0; text < 20000; ++text) {
        std::string in(draw(66), '\0'); // 0..65 bytes: under a word, whole words, every tail
        for (auto &c : in)
            c = alphabet[draw(alphabet.size())];
        drawn_changed += expect_the_three_folds_agree(in, "drawn");
    }
    EXPECT_GT(drawn_changed, 50000u) << "four letters in twenty-five are capitals: the drawn texts must hold them";
    EXPECT_EQ(qb::string_to_lower::convert("Content-Type"), "content-type");
    EXPECT_EQ(qb::string_to_lower::convert(std::string("ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`")), "abcdefghijklmnopqrstuvwxyz[\\]^_`");
    EXPECT_EQ(qb::string_to_lower::convert(std::string_view("\x80\xC1\xDA\xFF"
                                                            "AZ")),
              std::string("\x80\xC1\xDA\xFF"
                          "az"));
}

namespace {

/// One page of memory the test can turn read-only: a store into it then stops the process, which is how a test sees a
/// write that leaves every byte as it was.
class read_only_page {
    char       *_data = nullptr;
    std::size_t _size = 0;

public:
    read_only_page() noexcept {
#if defined(_WIN32)
        SYSTEM_INFO info;
        GetSystemInfo(&info);
        _size = info.dwPageSize;
        _data = static_cast<char *>(VirtualAlloc(nullptr, _size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
#else
        _size         = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        void *const p = mmap(nullptr, _size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        _data         = p == MAP_FAILED ? nullptr : static_cast<char *>(p);
#endif
    }

    ~read_only_page() {
        if (!_data)
            return;
#if defined(_WIN32)
        VirtualFree(_data, 0, MEM_RELEASE);
#else
        munmap(_data, _size);
#endif
    }

    read_only_page(read_only_page const &)            = delete;
    read_only_page &operator=(read_only_page const &) = delete;

    [[nodiscard]] char *
    data() const noexcept {
        return _data;
    }

    [[nodiscard]] std::size_t
    size() const noexcept {
        return _size;
    }

    /// From here on the page may be read and not written.
    [[nodiscard]] bool
    make_read_only() noexcept {
#if defined(_WIN32)
        DWORD before = 0;
        return VirtualProtect(_data, _size, PAGE_READONLY, &before) != 0;
#else
        return mprotect(_data, _size, PROT_READ) == 0;
#endif
    }
};

} // namespace

// The in-place fold skips unchanged words and scalar bytes (Huly QB-1248): a text already lowercase is folded here in a page
// the process may read and not write -- at every length across both paths (the byte loop under eight, the words and
// their overlapped tail) and from every offset in a word. One store into it, of the very byte it holds, stops the test.
TEST(StringToLower, FoldInPlaceWritesNothingIntoATextAlreadyLowercase) {
    read_only_page page;
    ASSERT_NE(page.data(), nullptr) << "no page could be mapped";
    const std::string_view text = "content-type: text/html; charset=utf-8 \x80\xC1\xDA\xFF"
                                  "[\\]^_`{|}~0123456789 az-09";
    ASSERT_LE(text.size(), page.size());
    std::memcpy(page.data(), text.data(), text.size());
    ASSERT_TRUE(page.make_read_only());
    for (std::size_t n = 0; n <= 40; ++n) {
        for (std::size_t start = 0; start + n <= text.size() && start < 16; ++start)
            qb::detail::icase_lower_in_place(page.data() + start, n);
    }
    EXPECT_EQ(std::string_view(page.data(), text.size()), text);
}

TEST(StringHash, EqualsStdHashOfTheSameBytesSoBucketsAndOrderAreUnchanged) {
    for (const char *key : {"", "a", "content-type", "transfer-encoding", "x-a-rather-long-header-name-past-the-small-string"}) {
        const std::string s(key);
        EXPECT_EQ(qb::string_hash{}(std::string_view(s)), std::hash<std::string>{}(s)) << key;
    }
}

// --- 7. lookup_fold_capacity names the bound of the stack fold -------------------------------------
// A caller that must not allocate -- qbm-http's noexcept Headers::has_header / remove_header -- has
// to know which keys a lookup folds on the stack (Huly QB-1068): exactly those of up to
// lookup_fold_capacity bytes; one byte more converts. A map that converts every key says 0.
static_assert(qb::icase_unordered_map<int>::lookup_fold_capacity == 128);
static_assert(qb::icase_map<int>::lookup_fold_capacity == 128);
static_assert(qb::icase_basic_map<std::map<std::string, int>>::lookup_fold_capacity == 0,
              "std::less<std::string> is not transparent: every lookup converts");

TYPED_TEST(IcaseMapLookup, TheLookupFoldCapacityIsTheLongestKeyFoldedOnTheStack) {
    using Map                 = TypeParam;
    constexpr std::size_t cap = Map::lookup_fold_capacity;
    static_assert(cap > 0);
    Map map;
    map[std::string(cap, 'K')]     = 1;
    map[std::string(cap + 1, 'K')] = 2;

    counting_fold_trait::reset();
    EXPECT_EQ(map.find(std::string(cap, 'k'))->second, 1);
    EXPECT_EQ(counting_fold_trait::converts, 0) << "a key of exactly the capacity folds on the stack";
    EXPECT_EQ(counting_fold_trait::folds, 1);

    counting_fold_trait::reset();
    EXPECT_EQ(map.find(std::string(cap + 1, 'k'))->second, 2);
    EXPECT_EQ(counting_fold_trait::converts, 1) << "one byte more converts";
    EXPECT_EQ(counting_fold_trait::folds, 0);
}

// --- 8. noexcept only where nothing can throw (Huly QB-1074) --------------------------------------
// `convert_key` returns the folded key as a std::string, built by the trait, so an exhausted heap
// throws std::bad_alloc out of it; it was declared noexcept, which turned that exception into
// std::terminate(). The defaulted move members were declared noexcept whatever the base map's
// move does: MSVC's std::map allocates its sentinel node in its move constructor, so an icase_map
// moved on a full heap terminated there too. Each is now as nothrow as what it runs. The failure
// is injected the way an allocation fails -- std::bad_alloc out of the conversion, out of the
// base's move -- since a test cannot exhaust the heap at a chosen allocation.

namespace unordered_map_contract_test {

/// A trait whose conversion fails as the std::string it builds would on an exhausted heap.
struct failing_convert_trait {
    template <std::size_t N>
    static std::string
    convert(const char (&)[N]) {
        throw std::bad_alloc();
    }
    static std::string
    convert(std::string const &) {
        throw std::bad_alloc();
    }
    static std::string
    convert(std::string_view const &) {
        throw std::bad_alloc();
    }
};

/// The base map an MSVC std::map is to a move on an exhausted heap: its move members allocate.
struct allocating_move_map : std::map<std::string, int, std::less<>> {
    allocating_move_map() = default;
    allocating_move_map(allocating_move_map &&) {
        throw std::bad_alloc();
    }
    allocating_move_map &
    operator=(allocating_move_map &&) {
        throw std::bad_alloc();
    }
};

} // namespace unordered_map_contract_test

TEST(IcaseMapNoexcept, ConvertKeyReportsAFailedAllocationInsteadOfTerminating) {
    using unordered_map_contract_test::failing_convert_trait;
    using Map = qb::icase_basic_map<qb::unordered_map<std::string, int, qb::string_hash, std::equal_to<>>, failing_convert_trait>;
    EXPECT_FALSE(noexcept(qb::icase_unordered_map<int>::convert_key(std::string_view{"Key"})))
        << "convert_key builds a std::string: it can throw std::bad_alloc";
    EXPECT_FALSE(noexcept(qb::icase_map<int>::convert_key("Key")));
    EXPECT_THROW((void) Map::convert_key(std::string_view{"Key"}), std::bad_alloc);
    EXPECT_THROW((void) Map::convert_key("Key"), std::bad_alloc);
    EXPECT_EQ(qb::icase_unordered_map<int>::convert_key(std::string("Content-Type")), "content-type");
}

TEST(IcaseMapNoexcept, TheMoveMembersAreAsNothrowAsTheBaseMapsOwn) {
    using unordered_map_contract_test::allocating_move_map;
    using Base = std::map<std::string, int, std::less<>>;
    using Flat = qb::unordered_map<std::string, int, qb::string_hash, std::equal_to<>>;
    EXPECT_EQ(std::is_nothrow_move_constructible_v<qb::icase_map<int>>, std::is_nothrow_move_constructible_v<Base>);
    EXPECT_EQ(std::is_nothrow_move_assignable_v<qb::icase_map<int>>, std::is_nothrow_move_assignable_v<Base>);
    EXPECT_EQ(std::is_nothrow_move_constructible_v<qb::icase_unordered_map<int>>, std::is_nothrow_move_constructible_v<Flat>);
    EXPECT_EQ(std::is_nothrow_move_assignable_v<qb::icase_unordered_map<int>>, std::is_nothrow_move_assignable_v<Flat>);

    using Map = qb::icase_basic_map<allocating_move_map>;
    EXPECT_FALSE(std::is_nothrow_move_constructible_v<Map>);
    Map source;
    EXPECT_THROW(Map moved(std::move(source)), std::bad_alloc) << "a move that allocates must report its failure";
    Map target;
    EXPECT_THROW(target = std::move(source), std::bad_alloc);
}

// In 3.3.0 direct conversion copies even a string rvalue. The map alone may transfer its buffer.
TEST(UnorderedMapContract, DirectConversionCopiesAndOnlyInsertionTakesTheBuffer) {
    static_assert(std::is_same_v<decltype(qb::string_to_lower::convert(std::declval<std::string>())), std::string>,
                  "a string of its own: a reference to the argument would outlive a temporary in the caller's hands");
    static_assert(!noexcept(qb::string_to_lower::convert(std::declval<std::string>())));
    const std::string &kept = qb::string_to_lower::convert(std::string(40, 'Q'));
    EXPECT_EQ(kept, std::string(40, 'q')) << "bound to a reference, the result outlives the temporary it was made from";
    std::size_t letters = 0;
    for (const char c : qb::string_to_lower::convert(std::string(40, 'Q')))
        letters += c == 'q';
    EXPECT_EQ(letters, 40u) << "walked in a range-for, likewise";

    std::string       key(40, 'X'); // past every small-string capacity: the bytes live in a heap buffer
    const char *const buffer = key.data();
    const std::string folded = qb::string_to_lower::convert(std::move(key));
    EXPECT_EQ(folded, std::string(40, 'x'));
    EXPECT_EQ(key, std::string(40, 'X'));
    EXPECT_NE(folded.data(), buffer);
    EXPECT_EQ(qb::icase_map<int>::convert_key(std::move(key)), folded);
    EXPECT_EQ(key, std::string(40, 'X'));

    std::string short_key = "Content-Type"; // inside every small-string buffer
    EXPECT_EQ(qb::string_to_lower::convert(std::move(short_key)), "content-type");
    std::string seven = "FIELD12"; // under eight bytes: the byte-wise fold
    EXPECT_EQ(qb::string_to_lower::convert(std::move(seven)), "field12");

    const std::string spelled(40, 'Y');
    std::string       copied_from = spelled;
    EXPECT_EQ(qb::string_to_lower::convert(copied_from), std::string(40, 'y'));
    EXPECT_EQ(copied_from, spelled) << "an lvalue is converted into a copy and left as it was";

    qb::icase_unordered_map<int> map;
    std::string                  name(40, 'Z');
    const auto *const            original = name.data();
    map[std::move(name)]                  = 1;
    EXPECT_EQ(map.begin()->first.data(), original);
    EXPECT_TRUE(map.has(std::string(40, 'z')));
    EXPECT_TRUE(map.has(std::string(40, 'Z')));
}

namespace unordered_map_contract_test {

/// Count conversion and in-place insertion separately.
struct counting_in_place_trait {
    using folds_as = counting_in_place_trait;

    inline static int converts = 0;
    inline static int in_place = 0;

    template <std::size_t N>
    static std::string
    convert(const char (&str)[N]) {
        ++converts;
        return qb::string_to_lower::convert(str);
    }
    static std::string
    convert(std::string const &str) {
        ++converts;
        return qb::string_to_lower::convert(str);
    }
    static std::string
    convert(std::string &&str) {
        ++converts;
        return qb::string_to_lower::convert(std::move(str));
    }
    static std::string
    convert(std::string_view const &str) {
        ++converts;
        return qb::string_to_lower::convert(str);
    }
    static void
    fold(const char *src, char *dst, std::size_t n) noexcept {
        qb::string_to_lower::fold(src, dst, n);
    }
    static void
    fold_in_place(char *text, std::size_t n) noexcept {
        ++in_place;
        qb::detail::icase_lower_in_place(text, n);
    }
    static void
    reset() noexcept {
        converts = in_place = 0;
    }
};

} // namespace unordered_map_contract_test

template <typename Map>
class IcaseMapGivenUpKey : public ::testing::Test {};
using InPlaceIcaseMaps =
    ::testing::Types<qb::icase_basic_map<qb::unordered_map<std::string, int, qb::string_hash, std::equal_to<>>,
                                         unordered_map_contract_test::counting_in_place_trait>,
                     qb::icase_basic_map<std::map<std::string, int, std::less<>>, unordered_map_contract_test::counting_in_place_trait>>;
TYPED_TEST_SUITE(IcaseMapGivenUpKey, InPlaceIcaseMaps);

// The map's own path for a std::string given as a non-const rvalue: folded where the caller holds it and moved in as it
// is -- the trait builds no string, and the stored key lives in the very buffer the caller's did. Every other key form
// is converted, and what the caller still owns is left as it was.
TYPED_TEST(IcaseMapGivenUpKey, AnInsertFoldsItWhereItIsAndMovesItIn) {
    using unordered_map_contract_test::counting_in_place_trait;
    TypeParam map;
    // Forty bytes: past every small-string capacity, so a buffer's address tells a move from a copy.
    std::string       first         = "X-Emplaced-" + std::string(29, 'A');
    std::string       second        = "X-Try-Emplaced-" + std::string(25, 'B');
    std::string       third         = "X-Subscripted-" + std::string(26, 'C');
    const char *const first_buffer  = first.data();
    const char *const second_buffer = second.data();
    const char *const third_buffer  = third.data();
    counting_in_place_trait::reset();
    EXPECT_TRUE(map.emplace(std::move(first), 1).second);
    EXPECT_TRUE(map.try_emplace(std::move(second), 2).second);
    map[std::move(third)] = 3;
    EXPECT_EQ(counting_in_place_trait::converts, 0) << "a key given up is not converted into another string";
    EXPECT_EQ(counting_in_place_trait::in_place, 3) << "it is folded where it is, once an insert";
    ASSERT_EQ(map.size(), 3u);
    const auto stored = [&map](std::string_view key) {
        return map.find(key)->first.data();
    };
    EXPECT_EQ(stored("x-emplaced-" + std::string(29, 'a')), first_buffer) << "emplace: the caller's buffer is the stored key's";
    EXPECT_EQ(stored("x-try-emplaced-" + std::string(25, 'b')), second_buffer) << "try_emplace: likewise";
    EXPECT_EQ(stored("x-subscripted-" + std::string(26, 'c')), third_buffer) << "operator[]: likewise";
    EXPECT_EQ(map.find("X-SUBSCRIPTED-" + std::string(26, 'c'))->second, 3);

    // What the caller does not give up is converted, and left as it was.
    std::string            lvalue = "Content-Type";
    const std::string      fixed  = "Content-Length";
    const std::string_view view   = "Transfer-Encoding";
    counting_in_place_trait::reset();
    map.emplace(lvalue, 4);
    map.try_emplace(std::move(fixed), 5); // a const rvalue cannot be folded where it is
    map[view]     = 6;
    map["Accept"] = 7;
    EXPECT_EQ(counting_in_place_trait::converts, 4);
    EXPECT_EQ(counting_in_place_trait::in_place, 0);
    EXPECT_EQ(lvalue, "Content-Type");
    EXPECT_EQ(fixed, "Content-Length");
    EXPECT_EQ(map.size(), 7u);
    EXPECT_TRUE(map.has("content-type") && map.has("CONTENT-LENGTH") && map.has("transfer-encoding") && map.has("accept"));
}

// A key given up for a key the map ALREADY holds stays with the caller: not moved from (try_emplace and operator[]
// promise that of every map), but folded -- the fold comes before the map can say whether it holds the key, and a
// lookup first would cost every insert of a new key a second one. The stored key and its value are as they were.
TYPED_TEST(IcaseMapGivenUpKey, AKeyTheMapAlreadyHoldsStaysWithTheCallerFolded) {
    TypeParam         map;
    const std::string spelled = "X-Already-There-" + std::string(24, 'D');
    std::string       lowered = spelled;
    for (auto &c : lowered)
        c = reference_lower(c);
    map[spelled]             = 1;
    const char *const stored = map.find(spelled)->first.data();

    std::string       again  = spelled;
    const char *const buffer = again.data();
    const auto        tried  = map.try_emplace(std::move(again), 2);
    EXPECT_FALSE(tried.second);
    EXPECT_EQ(tried.first->second, 1) << "the value the map held";
    EXPECT_EQ(again, lowered) << "try_emplace: the key is left with the caller, folded";
    EXPECT_EQ(again.data(), buffer) << "try_emplace: and not moved from";

    std::string       once_more   = spelled;
    const char *const more_buffer = once_more.data();
    EXPECT_EQ(map[std::move(once_more)], 1);
    EXPECT_EQ(once_more, lowered) << "operator[]: the key is left with the caller, folded";
    EXPECT_EQ(once_more.data(), more_buffer) << "operator[]: and not moved from";

    EXPECT_EQ(map.size(), 1u);
    EXPECT_EQ(map.find(spelled)->first.data(), stored) << "the stored key is the one the map had";
}

// emplace() promises less than try_emplace() of a standard map: an argument it does not insert may have been moved into a
// node that is then dropped. qb::unordered_map's only reads its arguments on a hit, so the shipped icase_unordered_map
// leaves a key given up for a key it already holds exactly as try_emplace() does.
TEST(UnorderedMapContract, EmplaceOfAKeyTheHashMapAlreadyHoldsLeavesItWithTheCallerFolded) {
    qb::icase_unordered_map<int> map;
    const std::string            spelled = "X-Already-There-" + std::string(24, 'E');
    map.emplace(spelled, 1);
    std::string       again  = spelled;
    const char *const buffer = again.data();
    EXPECT_FALSE(map.emplace(std::move(again), 2).second);
    EXPECT_EQ(again, "x-already-there-" + std::string(24, 'e'));
    EXPECT_EQ(again.data(), buffer);
    EXPECT_EQ(map.at(spelled), 1);
}

// In 3.3.0 the opaque base uses the copying string overload even for an rvalue lookup.
TEST(UnorderedMapContract, ALookupLeavesTheKeyItWasGivenAsItWas) {
    qb::icase_basic_map<std::map<std::string, int>> map;
    map.emplace(std::string("Content-Type"), 1);
    std::string probe = "CONTENT-TYPE";
    EXPECT_NE(map.find(std::move(probe)), map.end());
    EXPECT_EQ(probe, "CONTENT-TYPE") << "find() moved the caller's key into its conversion";
    EXPECT_EQ(map.erase(std::move(probe)), 1u);
    EXPECT_EQ(probe, "CONTENT-TYPE") << "erase(key) moved the caller's key into its conversion";
}

// An empty table, whatever it once held (Huly QB-1284): both families keep their slots after an erase, and begin() of
// a table that holds nothing is end() at once, clear() returns at once -- nothing else changes. Grown to 4 096 entries
// then emptied by erase: begin() == end() (const and not), a range-for visits nothing, clear() twice keeps the slots
// (no shrink), and a table refilled with a fixed key set iterates them in the order a fresh table of the same slot
// count does -- the order the parent commit gives (its digest is printed, to compare across commits).
namespace unordered_map_empty_test {

template <typename Map>
std::vector<int>
order_of(Map const &m) {
    std::vector<int> out;
    for (auto const &entry : m)
        out.push_back(entry.first);
    return out;
}

template <typename Map>
void
empty_after_erase(char const *family) {
    Map m;
    for (int k = 0; k < 4096; ++k)
        m.emplace(k, k);
    const auto slots = m.bucket_count();
    for (int k = 0; k < 4096; ++k)
        ASSERT_EQ(m.erase(k), 1u);
    ASSERT_TRUE(m.empty());
    EXPECT_EQ(m.bucket_count(), slots) << family << ": an erase keeps the slots";
    EXPECT_TRUE(m.begin() == m.end()) << family;
    EXPECT_TRUE(static_cast<Map const &>(m).begin() == static_cast<Map const &>(m).end()) << family;
    EXPECT_TRUE(m.cbegin() == m.cend()) << family;
    std::size_t visits = 0;
    for ([[maybe_unused]] auto const &entry : m)
        ++visits;
    EXPECT_EQ(visits, 0u) << family;
    m.clear();
    m.clear();
    EXPECT_TRUE(m.empty()) << family;
    EXPECT_EQ(m.bucket_count(), slots) << family << ": clear() keeps the slots";
    std::vector<int> keys;
    for (int k = 0; k < 37; ++k)
        keys.push_back((k * 7919) % 10007);
    for (auto const k : keys)
        m.emplace(k, k);
    Map fresh;
    fresh.rehash(slots);
    ASSERT_EQ(fresh.bucket_count(), slots) << family;
    for (auto const k : keys)
        fresh.emplace(k, k);
    const auto refilled = order_of(m);
    EXPECT_EQ(refilled, order_of(fresh)) << family << ": a refilled table iterates as a fresh one of its slot count";
    std::uint64_t digest = 1469598103934665603ull;
    for (auto const k : refilled)
        digest = (digest ^ static_cast<std::uint64_t>(k)) * 1099511628211ull;
    std::printf("        [%s] %zu slots, refilled order digest %llu\n", family, static_cast<std::size_t>(slots),
                static_cast<unsigned long long>(digest));
    EXPECT_FALSE(m.begin() == m.end()) << family << ": begin() of a table that holds entries is the first";
}

} // namespace unordered_map_empty_test

TEST(UnorderedMapContract, AnEmptiedTableBeginsAtItsEndAndClearsAtOnceItsSlotsKept) {
    unordered_map_empty_test::empty_after_erase<qb::unordered_map<int, int>>("qb::unordered_map");
    unordered_map_empty_test::empty_after_erase<qb::unordered_flat_map<int, int>>("qb::unordered_flat_map");
}

// The same table answers without reading a slot, which no result above shows: it would read 4 096 empty ones and answer
// the same, a pass of the core for a table that once held a burst. So each slot of an emptied table is written over, in
// the storage its allocator gave, with what a held entry reads as: a begin() that looks for the first entry finds one,
// a clear() that looks for the entries to destroy writes their slots.
namespace unordered_map_slots_test {

struct Block { ///< the slots' storage: the last array an allocator of this test gave
    unsigned char *at    = nullptr;
    std::size_t    count = 0;
    std::size_t    width = 0;
};
Block g_block;
alignas(std::max_align_t) unsigned char g_decoy[64]; ///< an entry of the node family no allocator gave: no next, a zero pair

template <typename T>
struct Allocator {
    using value_type = T;
    Allocator()      = default;
    template <typename U>
    Allocator(Allocator<U> const &) noexcept {}
    T *
    allocate(std::size_t const n) {
        T *const p = std::allocator<T>{}.allocate(n);
        if (n > 1)
            g_block = {reinterpret_cast<unsigned char *>(p), n, sizeof(T)};
        return p;
    }
    void
    deallocate(T *const p, std::size_t const n) noexcept {
        if (static_cast<void *>(p) != static_cast<void *>(g_decoy))
            std::allocator<T>{}.deallocate(p, n);
    }
    template <typename U>
    bool
    operator==(Allocator<U> const &) const noexcept {
        return true;
    }
};

/// @p held is what a slot that holds an entry starts with; the slots are the block's but one, the end's: its first or its last.
template <typename Map>
void
no_slot_is_read(char const *family, std::vector<unsigned char> const &held, bool const end_first) {
    SCOPED_TRACE(family);
    Map m;
    for (int k = 0; k < 64; ++k)
        m.emplace(k, k);
    for (int k = 0; k < 64; ++k)
        ASSERT_EQ(m.erase(k), 1u);
    Block const block = g_block;
    ASSERT_GT(block.count, 64u);
    ASSERT_GE(block.width, held.size());
    unsigned char *const slots = block.at + (end_first ? block.width : 0);
    std::size_t const    count = block.count - 1;
    const auto           bytes = [&] {
        return std::vector<unsigned char>(slots, slots + count * block.width);
    };
    const auto empty = bytes();
    for (std::size_t n = 0; n < count; ++n)
        std::copy(held.begin(), held.end(), slots + n * block.width);
    const auto written = bytes();
    EXPECT_TRUE(m.begin() == m.end()) << "begin() read a slot";
    EXPECT_TRUE(std::as_const(m).begin() == std::as_const(m).end()) << "begin() const read a slot";
    EXPECT_TRUE(m.cbegin() == m.cend()) << "cbegin() read a slot";
    m.clear();
    EXPECT_EQ(m.size(), 0u) << "clear() counted out an entry";
    EXPECT_TRUE(bytes() == written) << "clear() wrote a slot";
    std::copy(empty.begin(), empty.end(), slots);
}

} // namespace unordered_map_slots_test

TEST(UnorderedMapContract, AnEmptiedTableBeginsAndClearsWithoutReadingASlot) {
    using namespace unordered_map_slots_test;
    using Pairs = Allocator<std::pair<int const, int>>;
    // qb::unordered_map: a slot is the pointer to its first entry.
    std::vector<unsigned char> to_decoy(sizeof(void *));
    void *const                decoy = g_decoy;
    std::memcpy(to_decoy.data(), &decoy, sizeof decoy);
    no_slot_is_read<qb::unordered_map<int, int, std::hash<int>, std::equal_to<int>, Pairs>>("qb::unordered_map", to_decoy, true);
    // qb::unordered_flat_map: a slot starts with its entry's distance from its first choice, negative in an empty one.
    no_slot_is_read<qb::unordered_flat_map<int, int, std::hash<int>, std::equal_to<int>, Pairs>>("qb::unordered_flat_map", {0}, false);
}

// A table of ONE slot (Huly QB-1284). The power-of-two policy makes one -- rehash(1) of a table that holds one entry --
// and "no slot above the first" then no longer says "the static empty array": the entry is found, comes along when the
// table grows, and dies with the table. The fork left it behind in the growth -- the key lost, the entry and its array
// never freed -- and 3.3.0 never destroyed it at the table's end.
TEST(UnorderedMapContract, ATableOfOneSlotKeepsItsEntryWhenItGrowsAndWhenItEnds) {
    using one_slot_map = qb::unordered_map<int, std::shared_ptr<int>, ska::power_of_two_std_hash<int>>;
    std::weak_ptr<int> grown, ended;
    {
        one_slot_map table;
        auto         value = std::make_shared<int>(1);
        grown              = value;
        table.emplace(1, std::move(value));
        table.rehash(1);
        ASSERT_EQ(table.bucket_count(), 1u) << "the policy no longer makes an array of one slot: the case proves nothing";
        EXPECT_EQ(table.size(), 1u);
        EXPECT_TRUE(table.find(1) != table.end());
        table.emplace(2, std::make_shared<int>(2)); // the table grows from its one slot
        EXPECT_EQ(table.size(), 2u);
        EXPECT_TRUE(table.find(1) != table.end()) << "the growth left the one slot's entry behind";
        EXPECT_TRUE(table.find(2) != table.end());
        std::size_t walked = 0;
        for ([[maybe_unused]] auto const &entry : table)
            ++walked;
        EXPECT_EQ(walked, 2u);
    }
    EXPECT_TRUE(grown.expired()) << "the entry of the one slot was never destroyed";
    {
        one_slot_map table; // ends with its one slot and its entry
        auto         value = std::make_shared<int>(3);
        ended              = value;
        table.emplace(3, std::move(value));
        table.rehash(1);
        ASSERT_EQ(table.bucket_count(), 1u);
        table.clear();
        EXPECT_TRUE(ended.expired()) << "clear() left the one slot's entry";
        value = std::make_shared<int>(4);
        ended = value;
        table.emplace(4, std::move(value));
        table.rehash(1);
        ASSERT_EQ(table.bucket_count(), 1u);
    }
    EXPECT_TRUE(ended.expired()) << "the table ended without destroying the one slot's entry";
}

// A value whose destructor reaches its table during an erase (Huly QB-1284). The node map's erase takes the entry out
// of the table -- counted out, unlinked -- before it destroys the value, as std::unordered_map's does: a destructor
// meets the table whole and without its own entry, may erase another entry and may insert, the table growing. A
// session registry whose table held a session's last owner met its shared_ptr half destroyed in a node still linked,
// copied it and destroyed the session twice. (clear(), the destructor and the assignments: the next section.)
namespace unordered_map_reentry_test {

struct reaching;
/// Eight consecutive keys to a slot: a chain whose next entry a destructor erases.
struct by_eight {
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 8);
    }
};
using table_t = qb::unordered_map<int, reaching, by_eight>;

/// What the destructors saw.
struct seen {
    std::size_t destroyed    = 0;
    std::size_t found_itself = 0; ///< destructors that found their own key in the table
    std::size_t size_wrong   = 0; ///< destructors that read a size other than the count of entries a walk visits
};

/// A value that reads its table when it is destroyed -- and erases one more key, or inserts 64, when asked. A value
/// built with no table (inserted by another's destructor, moved from) does nothing.
struct reaching {
    table_t *table      = nullptr;
    seen    *log        = nullptr;
    int      key        = 0;
    int      erase_too  = -1;
    int      insert_too = -1;

    reaching(table_t *t, seen *l, int k)
        : table(t)
        , log(l)
        , key(k) {}
    reaching(reaching &&other) noexcept
        : table(std::exchange(other.table, nullptr))
        , log(other.log)
        , key(other.key)
        , erase_too(other.erase_too)
        , insert_too(other.insert_too) {}
    reaching(reaching const &)            = delete;
    reaching &operator=(reaching const &) = delete;
    reaching &operator=(reaching &&)      = delete;

    ~reaching() {
        if (!table)
            return;
        ++log->destroyed;
        if (table->find(key) != table->end())
            ++log->found_itself;
        std::size_t visited = 0;
        for ([[maybe_unused]] auto const &entry : *table)
            ++visited;
        if (visited != table->size())
            ++log->size_wrong;
        if (erase_too >= 0)
            table->erase(erase_too);
        if (insert_too >= 0)
            for (int k = insert_too; k < insert_too + 64; ++k)
                table->try_emplace(k, nullptr, nullptr, k);
    }
};

inline void
fill(table_t &table, seen &log, int count) {
    for (int k = 0; k < count; ++k)
        table.try_emplace(k, &table, &log, k);
}

} // namespace unordered_map_reentry_test

TEST(UnorderedMapContract, AnEraseTakesTheEntryOutBeforeItDestroysTheValue) {
    using namespace unordered_map_reentry_test;
    seen    log;
    table_t table;
    fill(table, log, 8);
    EXPECT_EQ(table.erase(3), 1u);
    table.erase(table.find(4));
    EXPECT_EQ(log.destroyed, 2u);
    EXPECT_EQ(log.found_itself, 0u) << "a destructor found its own entry in the table";
    EXPECT_EQ(log.size_wrong, 0u) << "a destructor read a size the table's entries do not have";
    auto last = table.cbegin(); // the eight keys share a slot: a range inside it is erased by the range erase's own loop
    for (int i = 0; i < 3; ++i)
        ++last;
    table.erase(table.cbegin(), last);
    EXPECT_EQ(log.destroyed, 5u);
    EXPECT_EQ(log.found_itself, 0u) << "the range erase inside a slot: a destructor found its own entry in the table";
    EXPECT_EQ(log.size_wrong, 0u) << "the range erase inside a slot: a destructor read a size the entries do not have";
    table.erase(table.begin(), table.end());
    EXPECT_EQ(log.destroyed, 8u);
    EXPECT_EQ(log.found_itself, 0u) << "the range erase: a destructor found its own entry in the table";
    EXPECT_EQ(log.size_wrong, 0u) << "the range erase: a destructor read a size the table's entries do not have";
    EXPECT_TRUE(table.empty());
}

TEST(UnorderedMapContract, AValuesDestructorMayEraseAnotherEntryOrInsertDuringAnErase) {
    using namespace unordered_map_reentry_test;
    seen    log;
    table_t table;
    fill(table, log, 8);
    table.find(3)->second.erase_too = 5;
    EXPECT_EQ(table.erase(3), 1u);
    EXPECT_EQ(log.destroyed, 2u);
    EXPECT_EQ(table.size(), 6u);
    EXPECT_FALSE(table.contains(5));

    const auto slots                 = table.bucket_count();
    table.find(6)->second.insert_too = 1000; // 64 more: the table grows inside the erase
    table.erase(table.find(6));
    EXPECT_GT(table.bucket_count(), slots) << "the table did not grow: the case proves less than it says";
    EXPECT_EQ(table.size(), 5u + 64u);
    EXPECT_FALSE(table.contains(6));
    EXPECT_EQ(log.found_itself, 0u);
    EXPECT_EQ(log.size_wrong, 0u);
}

// The head of a slot's chain (Huly QB-1284), through the table's detail access type: end() for an empty slot, one past
// the last or an empty table. Walking the slots ascending and taking each slot's head again after each erase lets the values
// go in the order clear() destroys them -- what a registry that lets its sessions go one at a time does at its end.
namespace unordered_map_slot_test {

inline std::vector<int> gone;

struct noted {
    int key = 0;
    ~noted() {
        gone.push_back(key);
    }
};

/// Eight consecutive keys to a slot: chains of several entries.
struct by_eight {
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 8);
    }
};

using table_t = qb::unordered_map<int, std::unique_ptr<noted>, by_eight>;

inline table_t::iterator
slot_head_of(table_t &table, std::size_t slot) {
    return ska::detailv10::slot_access::head(table, slot);
}

inline void
fill(table_t &table) {
    for (int k = 0; k < 200; ++k) {
        auto value = std::make_unique<noted>();
        value->key = k;
        table.emplace(k, std::move(value));
    }
}

} // namespace unordered_map_slot_test

TEST(UnorderedMapContract, TheSlotHeadsWalkedAscendingLetTheValuesGoInTheOrderClearDoes) {
    using namespace unordered_map_slot_test;
    table_t empty;
    EXPECT_TRUE(slot_head_of(empty, 0) == empty.end()) << "an empty table";
    table_t cleared;
    fill(cleared);
    gone.clear();
    cleared.clear();
    const std::vector<int> clear_order = std::exchange(gone, {});
    ASSERT_EQ(clear_order.size(), 200u);

    table_t walked;
    fill(walked);
    ASSERT_EQ(walked.bucket_count(), cleared.bucket_count());
    EXPECT_TRUE(slot_head_of(walked, walked.bucket_count()) == walked.end()) << "one past the last slot";
    gone.clear();
    std::size_t slots_seen = 0;
    for (std::size_t slot = 0; slot < walked.bucket_count(); ++slot) {
        slots_seen += slot_head_of(walked, slot) != walked.end() ? 1 : 0;
        for (auto head = slot_head_of(walked, slot); head != walked.end(); head = slot_head_of(walked, slot)) {
            EXPECT_EQ(walked.bucket(head->first), slot) << "a head that is not its slot's";
            walked.erase(head);
        }
    }
    EXPECT_TRUE(walked.empty());
    EXPECT_GT(slots_seen, 1u);
    EXPECT_EQ(gone, clear_order) << "the walk let the values go in another order than clear()";
}

// The entries handed out to the table's owner (Huly QB-1396): the session registry's end lets its sessions go this
// way, outside its table. The owner is shown what it kept of each entry -- here the value -- after the entry is freed
// and before the value dies; the values die in clear()'s order, and each destructor finds a table that holds none of
// the entries handed out: as a new one, and what the destructor puts in it stays.
namespace unordered_map_hand_out_test {

struct noted;
using table_t = qb::unordered_map<int, std::unique_ptr<noted>, unordered_map_slot_test::by_eight>;

/// What the walk did, in order: +key where the owner was shown the value of `key`, -key - 1 where that value died.
inline std::vector<int> events;
inline table_t         *watched      = nullptr; ///< the table the values were in
inline std::size_t      found        = 0;       ///< entries the destructors found in it, summed
inline int              puts_one_in  = -1;      ///< the key whose destructor puts an entry in the table
inline int              hands_out_in = -1;      ///< the key whose destructor asks for the entries itself
inline int              handed_under = -1;      ///< what that call answered: 1 handed out, 0 refused

struct noted {
    int key = 0;
    ~noted();
};

inline std::unique_ptr<noted>
value_of(int key) {
    auto value = std::make_unique<noted>();
    value->key = key;
    return value;
}

inline bool
hand_out(table_t &table) {
    return ska::detailv10::slot_access::hand_out(
        table, [](auto &entry) noexcept { return std::move(entry.second); },
        [](std::unique_ptr<noted> const &kept) noexcept { events.push_back(kept->key); });
}

inline noted::~noted() {
    events.push_back(-key - 1);
    if (!watched)
        return;
    found += watched->size();
    if (key == puts_one_in)
        watched->emplace(1000, nullptr);
    if (key == hands_out_in)
        handed_under = hand_out(*watched) ? 1 : 0;
}

inline void
fill(table_t &table) {
    for (int k = 0; k < 200; ++k)
        table.emplace(k, value_of(k));
}

/// The keys in the order their values died.
inline std::vector<int>
deaths() {
    std::vector<int> keys;
    for (const int event : events)
        if (event < 0)
            keys.push_back(-event - 1);
    return keys;
}

} // namespace unordered_map_hand_out_test

TEST(UnorderedMapContract, TheEntriesHandedOutDieInTheOrderClearLetsThemGoAndFindTheTableWithNone) {
    using namespace unordered_map_hand_out_test;
    watched = nullptr;
    table_t empty;
    events.clear();
    EXPECT_TRUE(hand_out(empty)) << "a table with no entry";
    EXPECT_TRUE(events.empty());
    EXPECT_EQ(empty.bucket_count(), table_t().bucket_count());

    table_t cleared;
    fill(cleared);
    events.clear();
    cleared.clear();
    const std::vector<int> clear_order = deaths();
    ASSERT_EQ(clear_order.size(), 200u);

    for (const bool a_destructor_puts_one_in : {false, true}) {
        SCOPED_TRACE(a_destructor_puts_one_in ? "a destructor puts an entry in the table" : "the destructors read the table");
        table_t table;
        fill(table);
        ASSERT_EQ(table.bucket_count(), cleared.bucket_count());
        events.clear();
        watched           = &table;
        found             = 0;
        puts_one_in       = a_destructor_puts_one_in ? clear_order[100] : -1;
        const bool handed = hand_out(table);
        watched           = nullptr;
        puts_one_in       = -1;

        EXPECT_TRUE(handed);
        EXPECT_EQ(deaths(), clear_order) << "the values died in another order than clear() lets them go";
        ASSERT_EQ(events.size(), 400u);
        for (std::size_t i = 0; i < events.size(); i += 2) {
            ASSERT_EQ(events[i], clear_order[i / 2]) << "the owner was not shown the value just before it died";
            ASSERT_EQ(events[i + 1], -clear_order[i / 2] - 1);
        }
        if (a_destructor_puts_one_in) {
            EXPECT_EQ(found, 99u) << "the 99 destructors after the one that put an entry in find that entry alone";
            ASSERT_EQ(table.size(), 1u) << "what a destructor put in the table did not stay";
            EXPECT_TRUE(table.contains(1000));
        } else {
            EXPECT_EQ(found, 0u) << "a destructor found an entry handed out still in the table";
            EXPECT_TRUE(table.empty());
            EXPECT_EQ(table.bucket_count(), table_t().bucket_count()) << "the table kept an array it handed the entries of";
        }
    }
}

// The array of a table under clear() is the walk's: a value's destructor that asks for the entries there is refused,
// nothing is done, and the walk lets every value go, once.
TEST(UnorderedMapContract, NoEntryIsHandedOutOfATableThatAClearWalks) {
    using namespace unordered_map_hand_out_test;
    table_t table;
    fill(table);
    events.clear();
    watched      = &table;
    found        = 0;
    handed_under = -1;
    hands_out_in = 57;
    table.clear();
    watched      = nullptr;
    hands_out_in = -1;

    EXPECT_EQ(handed_under, 0) << "the entries of an array a clear() walks were handed out";
    EXPECT_EQ(events.size(), 200u) << "a value shown to the owner, or one that did not die once";
    EXPECT_EQ(deaths().size(), 200u);
    EXPECT_TRUE(table.empty());
}

// Each entry leaves the table just before its value dies (Huly QB-1284). clear(), the table's destructor and its
// assignments let the entries go one by one -- unlinked, counted out -- in 3.3.0's order: a value's destructor finds the
// table whole, without its own entry and with the others. It may search the table, walk it, read its size, erase
// another entry by its key or by a position it holds, insert, reserve, rehash, clear() again, swap, move or assign the
// table, and end it or what owns it. An insertion, a reserve or a rehash made meanwhile parts the table from the
// entries still to die: they die in the walk, in its order, and the table holds what was put in since. 3.3.0 destroyed
// each value in an entry still linked and counted, and freed under its walk what an insertion, a second clear() or the
// table's end let go.
namespace unordered_map_emptying_test {

/// Eight keys a slot: the entry of key k and the entry of its partner, k ^ 1, share a chain.
struct by_eight {
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 8);
    }
};

/// The two layouts: a value's partner in another slot, or in its own chain.
struct another_slot {
    using hash = std::hash<int>;
    static const char *
    name() {
        return "the partner in another slot";
    }
};
struct same_chain {
    using hash = by_eight;
    static const char *
    name() {
        return "the partner in the same chain";
    }
};

/// What a value's destructor does to its table, besides reading it.
enum class act {
    look,              // nothing more
    erase_key,         // erases its partner by key
    erase_held,        // erases its partner, when it has not begun to die, through a position held since before
    insert_one,        // inserts one entry
    insert_many,       // inserts 64 entries
    insert_midway,     // the value at the middle of the walk inserts one entry: half died before, half are still to die
    insert_throw,      // inserts a value whose constructor throws, and catches
    set_factor_insert, // sets the load factor, then inserts one entry
    reserve,           // reserve(4096)
    give_back,         // rehash(0)
    clear_again,       // clear()
    clear_insert,      // the first calls clear(); the next one to die, inside that clear(), inserts one entry
    clear_then_insert, // the first calls clear(), then inserts one entry: the outer clear() still walks the array
    swap_local,        // swaps the table with one that dies in the destructor
    move_local,        // moves the table into one that dies in the destructor
    assign_in,         // move-assigns a table of three entries to it
    copy_in,           // copy-assigns a table of three entries to it
    clear_source,      // clears the table an assignment takes from (nothing more under clear() or the destruction)
    swap_kept,         // the first swaps the table with one that outlives clear() (three entries)
    move_kept,         // the first moves the table into one that outlives clear()
    end_table,         // the first deletes the table
    end_owner,         // the first deletes what owns the table; every destructor reads the owner
    part_twice,        // the first inserts eight values that reach the table too; the second calls clear() again, and the
                       // first of the eight to die there inserts three entries: two partings under one clear()
    refill,            // a value of part_twice's refill
};

/// How the table lets its entries go.
enum class way { clear, destruction, move_assignment, copy_assignment };

struct cannot_be_built {};

/// What the destructors saw and did.
struct seen {
    std::vector<int> died;               // by key: how many times each value began to die
    std::vector<int> order;              // the keys, in the order their values began to die
    std::size_t      alive      = 0;     // values of the table that have not begun to die
    std::size_t      put        = 0;     // what destructors put in the table, and is still there
    bool             parted     = false; // a destructor made the table part with the entries still to die
    bool             ended      = false; // a destructor ended the table: nothing of it is read any more
    bool             once       = false; // the act only the first destructor does has been done
    bool             inner      = false; // clear_insert: the nested clear() is running
    std::size_t      slots      = 0;     // bucket_count() before the table lets go
    std::size_t      acted      = 0;
    std::size_t      caught     = 0;
    std::size_t      erased     = 0;
    const int       *owner_word = nullptr; // end_owner: a word of the owner, read by every destructor
    void            *owner      = nullptr; // end_owner: the owner, and how to end it
    void (*end_owner)(void *)   = nullptr;
    long read                   = 0; // end_owner: the sum of what the destructors read of the owner
    // against the property, counted
    std::size_t bad_size = 0, found_itself = 0, bad_partner = 0, bad_walk = 0, bad_slots = 0, bad_end = 0, bad_erase = 0, bad_factor = 0;
};

template <typename Layout>
struct reaching;
template <typename Layout>
using table_of = qb::unordered_map<int, reaching<Layout>, typename Layout::hash>;

/// What a destructor holds since before the table lets go: a position to each entry, end(), and the table that
/// outlives clear().
template <typename Layout>
struct held {
    static inline std::vector<typename table_of<Layout>::iterator> at;
    static inline typename table_of<Layout>::const_iterator        end_before;
    static inline table_of<Layout>                                *kept   = nullptr;
    static inline table_of<Layout>                                *source = nullptr; // the table an assignment takes from
};

/// A value whose destructor checks the table it is in against the property, then acts on it.
template <typename Layout>
struct reaching {
    using table_t = table_of<Layout>;

    table_t *table = nullptr;
    seen    *log   = nullptr;
    int      key   = -1;
    act      what  = act::look;

    reaching() = default;
    reaching(table_t *t, seen *l, int k, act w)
        : table(t)
        , log(l)
        , key(k)
        , what(w) {}
    explicit reaching(cannot_be_built) {
        throw std::runtime_error("a value that cannot be built");
    }
    reaching(reaching &&other) noexcept
        : table(std::exchange(other.table, nullptr))
        , log(other.log)
        , key(other.key)
        , what(other.what) {}
    reaching(reaching const &) noexcept {} // a copy reaches nothing
    reaching &operator=(reaching &&)      = delete;
    reaching &operator=(reaching const &) = delete;

    ~reaching() {
        if (!table)
            return;
        const auto k = static_cast<std::size_t>(key);
        if (++log->died[k] > 1)
            return; // a second destruction of one value: counted, and it does nothing more
        log->order.push_back(key);
        if (what != act::refill)
            --log->alive;
        if (what == act::end_owner)
            log->read += *log->owner_word; // every value reads what owns its table when it dies
        if (log->ended)
            return;
        if (what == act::part_twice || what == act::refill) {
            part_twice();
            return;
        }
        table_t   &t             = *table;
        const int  partner       = key ^ 1;
        const bool partner_alive = !log->died[static_cast<std::size_t>(partner)];
        // what this destructor reads of the table, against the property
        log->bad_size += t.size() == (log->parted ? 0 : log->alive) + log->put ? 0 : 1;
        log->found_itself += t.find(key) == t.end() ? 0 : 1;
        log->bad_partner += (t.find(partner) != t.end()) == (partner_alive && !log->parted) ? 0 : 1;
        std::size_t walked = 0;
        for ([[maybe_unused]] auto const &entry : t)
            ++walked;
        log->bad_walk += walked == t.size() ? 0 : 1;
        log->bad_factor += t.max_load_factor() == 1.0f ? 0 : 1;
        if (!log->parted) {
            log->bad_slots += t.bucket_count() == log->slots ? 0 : 1;
            log->bad_end += held<Layout>::end_before == t.end() ? 0 : 1;
        }
        ++log->acted;
        switch (what) {
            case act::look:
                break;
            case act::clear_source:
                if (held<Layout>::source)
                    held<Layout>::source->clear();
                break;
            case act::erase_key:
                if (!log->parted) {
                    const std::size_t n = t.erase(partner);
                    log->erased += n;
                    log->bad_erase += n == (partner_alive ? 1u : 0u) ? 0 : 1;
                }
                break;
            case act::erase_held:
                if (!log->parted && partner_alive) {
                    t.erase(held<Layout>::at[static_cast<std::size_t>(partner)]);
                    ++log->erased;
                }
                break;
            case act::set_factor_insert:
                t.max_load_factor(1.0f);
                [[fallthrough]];
            case act::insert_one:
                log->put += t.try_emplace(100000 + key).second ? 1 : 0;
                log->parted = true;
                break;
            case act::insert_midway:
                if (!log->once && log->order.size() * 2 >= log->died.size()) {
                    log->once = true;
                    log->put += t.try_emplace(100000 + key).second ? 1 : 0;
                    log->parted = true;
                }
                break;
            case act::insert_many:
                for (int i = 0; i < 64; ++i)
                    log->put += t.try_emplace(100000 + key * 64 + i).second ? 1 : 0;
                log->parted = true;
                break;
            case act::insert_throw:
                try {
                    t.try_emplace(300000 + key, cannot_be_built{});
                } catch (std::runtime_error const &) {
                    ++log->caught;
                }
                log->parted = true; // the table made room before the value was built
                break;
            case act::reserve:
                t.reserve(4096);
                log->parted = true;
                break;
            case act::give_back: {
                const std::size_t slots_before = t.bucket_count();
                t.rehash(0); // the slots the entries left need: nothing happens while that is the count the table has
                if (t.bucket_count() != slots_before)
                    log->parted = true;
                break;
            }
            case act::clear_again:
                t.clear(); // the others die here, inside this destructor
                break;
            case act::clear_insert:
                if (!log->once) {
                    log->once  = true;
                    log->inner = true;
                    t.clear();
                    log->inner = false;
                } else if (log->inner && !log->parted) {
                    log->put += t.try_emplace(100000 + key).second ? 1 : 0;
                    log->parted = true;
                }
                break;
            case act::clear_then_insert:
                if (!log->once) {
                    log->once = true;
                    t.clear(); // the others die here, and this clear() returns
                    log->put += t.try_emplace(100000 + key).second ? 1 : 0;
                    log->parted = true;
                }
                break;
            case act::swap_local: {
                table_t local;
                t.swap(local);
                log->parted = true;
                break;
            }
            case act::move_local: {
                table_t local(std::move(t));
                log->parted = true;
                break;
            }
            case act::assign_in:
            case act::copy_in: {
                table_t three;
                for (int i = 0; i < 3; ++i)
                    three.try_emplace(200000 + key * 3 + i);
                if (what == act::assign_in)
                    t = std::move(three);
                else
                    t = three;
                log->put    = 3;
                log->parted = true;
                break;
            }
            case act::swap_kept:
                if (!log->once) {
                    log->once = true;
                    t.swap(*held<Layout>::kept);
                    log->put    = t.size();
                    log->parted = true;
                }
                break;
            case act::move_kept:
                if (!log->once) {
                    log->once          = true;
                    held<Layout>::kept = new table_t(std::move(t));
                    log->parted        = true;
                }
                break;
            case act::end_table:
                if (!log->once) {
                    log->once  = true;
                    log->ended = true;
                    delete table;
                }
                break;
            case act::end_owner:
                if (!log->once) {
                    log->once  = true;
                    log->ended = true;
                    log->end_owner(log->owner); // the owner dies here, and its table with it
                }
                break;
            case act::part_twice:
            case act::refill:
                break; // part_twice()
        }
    }

    /// Two partings under one clear(). `log->died` holds the table's values, then the eight of the refill.
    void
    part_twice() {
        table_t  &t     = *table;
        const int first = static_cast<int>(log->died.size()) - 8; // the key of the refill's first value
        if (what == act::part_twice && !log->once) {
            log->once = true;
            for (int i = 0; i < 8; ++i) // the table parts with its array, then takes eight values that reach it
                t.try_emplace(first + i, &t, log, first + i, act::refill);
            log->parted = true;
        } else if (what == act::part_twice && !log->inner) {
            log->inner = true;
            t.clear(); // the eight die here, under the clear() that still walks the first array
        } else if (what == act::refill && !log->put) {
            for (int i = 0; i < 3; ++i) // the table parts again, from the array this second clear() walks
                log->put += t.try_emplace(100000 + i).second ? 1 : 0;
        }
    }
};

/// A table is whole: a walk visits size() entries, and fifty more go in and are found.
template <typename Table>
bool
whole(Table &t) {
    const std::size_t had    = t.size();
    std::size_t       walked = 0;
    for ([[maybe_unused]] auto const &entry : t)
        ++walked;
    bool ok = walked == had;
    for (int i = 0; i < 50; ++i)
        t.try_emplace(700000 + i);
    for (int i = 0; i < 50; ++i)
        ok = ok && t.find(700000 + i) != t.end();
    return ok && t.size() == had + 50;
}

/// What became of a table of `entries` values that reach it, let go one `way`.
struct report {
    seen        log;
    std::size_t once = 0, more = 0, never = 0; // values destroyed once, more than once, never
    std::size_t left                   = 0;    // size() afterwards
    std::size_t slots_after            = 0;    // bucket_count() afterwards
    bool        whole_after            = true; // the table, and the one it changed hands with, whole afterwards
    bool        empty_shared_untouched = true; // the array every empty table shares was not written to
    bool        content_ok             = true; // an assignment left exactly what it assigned; a kept table holds what it should
};

template <typename Layout>
report
emptied(way how, act what, int entries) {
    using table_t = table_of<Layout>;
    report        r;
    seen         &log = r.log;
    const table_t never_filled;
    const auto    end_of_an_empty_table = never_filled.end();
    log.died.assign(static_cast<std::size_t>(entries) + (what == act::part_twice ? 8u : 0u), 0);
    log.alive       = static_cast<std::size_t>(entries);
    const auto fill = [&](table_t &t) {
        for (int k = 0; k < entries; ++k)
            t.try_emplace(k, &t, &log, k, what);
        held<Layout>::at.resize(static_cast<std::size_t>(entries));
        for (int k = 0; k < entries; ++k)
            held<Layout>::at[static_cast<std::size_t>(k)] = t.find(k);
        held<Layout>::end_before = t.end();
        log.slots                = t.bucket_count();
    };
    if (what == act::end_owner) {
        struct owner_t {
            int     word = 42; // declared before the table: alive while the table is destroyed
            table_t table;
        };
        auto *owner = new owner_t;
        fill(owner->table);
        log.owner      = owner;
        log.owner_word = &owner->word;
        log.end_owner  = [](void *o) {
            delete static_cast<owner_t *>(o);
        };
        owner->table.clear(); // the first value destroyed deletes the owner
    } else if (what == act::end_table) {
        auto *t = new table_t;
        fill(*t);
        t->clear(); // the first value destroyed deletes the table
    } else if (what == act::swap_kept || what == act::move_kept) {
        table_t other;
        for (int i = 0; i < 3; ++i)
            other.try_emplace(600000 + i);
        held<Layout>::kept = what == act::swap_kept ? &other : nullptr;
        {
            table_t t;
            fill(t);
            t.clear();
            r.left        = t.size();
            r.slots_after = t.bucket_count();
            table_t &kept = *held<Layout>::kept;
            r.content_ok  = what == act::swap_kept ? r.left == 3 && kept.empty() : r.left == 0 && kept.empty();
            r.whole_after = whole(t) && whole(kept);
        }
        if (what == act::move_kept)
            delete held<Layout>::kept;
    } else if (how == way::clear) {
        table_t t;
        fill(t);
        t.clear();
        r.left        = t.size();
        r.slots_after = t.bucket_count();
        r.whole_after = whole(t);
    } else if (how == way::destruction) {
        auto t = std::make_unique<table_t>();
        fill(*t);
    } else {
        table_t t, from;
        fill(t);
        for (int i = 0; i < 5; ++i)
            from.try_emplace(500000 + i);
        held<Layout>::source = &from;
        if (how == way::move_assignment)
            t = std::move(from);
        else
            t = from;
        held<Layout>::source = nullptr;
        const int assigned   = what == act::clear_source ? 0 : 5; // what the source held once the last destructor had run
        r.left               = t.size();
        r.content_ok         = r.left == static_cast<std::size_t>(assigned);
        for (int i = 0; i < assigned; ++i)
            r.content_ok = r.content_ok && t.find(500000 + i) != t.end();
        r.whole_after = whole(t) && whole(from); // the table moved from, or copied, is a table still
    }
    for (const int d : log.died)
        (d == 1 ? r.once : d == 0 ? r.never : r.more) += 1;
    r.empty_shared_untouched = end_of_an_empty_table == never_filled.end();
    return r;
}

/// The property, whatever the destructors did: every value died once, and each destructor found the table without its
/// own entry and with the others -- or, once a destructor had parted it from them, with what was put in since.
template <typename Layout>
void
expect_each_entry_left_as_its_value_died(report const &r, int entries, const char *what) {
    const auto n = static_cast<std::size_t>(entries);
    EXPECT_EQ(r.once, n) << Layout::name() << ", " << what << ", " << entries << ": values destroyed once";
    EXPECT_EQ(r.more, 0u) << Layout::name() << ", " << what << ", " << entries << ": a value destroyed more than once";
    EXPECT_EQ(r.never, 0u) << Layout::name() << ", " << what << ", " << entries << ": a value never destroyed";
    EXPECT_EQ(r.log.bad_size, 0u) << Layout::name() << ", " << what << ", " << entries
                                  << ": a destructor read a size that is not the others still there plus what was put in";
    EXPECT_EQ(r.log.found_itself, 0u) << Layout::name() << ", " << what << ", " << entries << ": a destructor found its own entry";
    EXPECT_EQ(r.log.bad_partner, 0u) << Layout::name() << ", " << what << ", " << entries
                                     << ": a destructor found a partner that had begun to die, or missed one still there";
    EXPECT_EQ(r.log.bad_walk, 0u) << Layout::name() << ", " << what << ", " << entries << ": a destructor's walk did not visit size() entries";
    EXPECT_EQ(r.log.bad_slots, 0u) << Layout::name() << ", " << what << ", " << entries << ": a destructor read another bucket_count()";
    EXPECT_EQ(r.log.bad_end, 0u) << Layout::name() << ", " << what << ", " << entries << ": an end() taken before did not equal end()";
    EXPECT_EQ(r.log.bad_factor, 0u) << Layout::name() << ", " << what << ", " << entries << ": a destructor read another load factor";
    EXPECT_EQ(r.log.bad_erase, 0u) << Layout::name() << ", " << what << ", " << entries
                                   << ": an erase by key did not answer what the table held";
    EXPECT_TRUE(r.whole_after) << Layout::name() << ", " << what << ", " << entries << ": the table is not whole afterwards";
    EXPECT_TRUE(r.content_ok) << Layout::name() << ", " << what << ", " << entries << ": the table does not hold what it should afterwards";
    EXPECT_TRUE(r.empty_shared_untouched) << Layout::name() << ", " << what << ", " << entries
                                          << ": the array every empty table shares was written to";
}

inline constexpr way every_way[]  = {way::clear, way::destruction, way::move_assignment, way::copy_assignment};
inline constexpr int every_size[] = {2, 16, 200};
inline const char *
name_of(way how) {
    return how == way::clear             ? "clear()"
           : how == way::destruction     ? "destruction"
           : how == way::move_assignment ? "move assignment"
                                         : "copy assignment";
}

/// Built in place only, and destroyed where it is: a value that neither copies nor moves, whose destructor reads the
/// size of its table.
struct pinned {
    qb::unordered_map<int, pinned> *table;
    std::size_t                    *others; // the values of the table that have not begun to die
    std::size_t                    *wrong;
    pinned(qb::unordered_map<int, pinned> *t, std::size_t *o, std::size_t *w)
        : table(t)
        , others(o)
        , wrong(w) {}
    pinned(pinned const &)            = delete;
    pinned &operator=(pinned const &) = delete;
    ~pinned() {
        --*others;
        *wrong += table->size() == *others ? 0 : 1;
    }
};

} // namespace unordered_map_emptying_test

template <typename Layout>
class TableEmptying : public ::testing::Test {};
using emptying_layouts = ::testing::Types<unordered_map_emptying_test::another_slot, unordered_map_emptying_test::same_chain>;
TYPED_TEST_SUITE(TableEmptying, emptying_layouts);

TYPED_TEST(TableEmptying, AValuesDestructorFindsTheTableWithoutItsEntryAndWithTheOthers) {
    using namespace unordered_map_emptying_test;
    for (const way how : every_way)
        for (const int entries : every_size) {
            const auto r = emptied<TypeParam>(how, act::look, entries);
            expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
            EXPECT_EQ(r.log.acted, static_cast<std::size_t>(entries)) << name_of(how);
            if (how == way::clear) {
                EXPECT_EQ(r.left, 0u);
                EXPECT_EQ(r.slots_after, r.log.slots) << "clear() did not keep the slots";
            }
        }
}

TYPED_TEST(TableEmptying, ADestructorMayEraseAnotherEntryByItsKeyOrByAPositionItHolds) {
    using namespace unordered_map_emptying_test;
    for (const act what : {act::erase_key, act::erase_held})
        for (const way how : every_way)
            for (const int entries : every_size) {
                const auto r = emptied<TypeParam>(how, what, entries);
                expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
                EXPECT_EQ(r.log.erased, static_cast<std::size_t>(entries) / 2) << name_of(how) << ": each pair's first to die erases the other";
                EXPECT_EQ(r.log.acted, static_cast<std::size_t>(entries)) << name_of(how);
                if (how == way::clear) {
                    EXPECT_EQ(r.slots_after, r.log.slots) << "clear() did not keep the slots";
                }
            }
}

// insert_midway is the parting at the middle of the walk: the values that died before it are gone, the rest of the
// walk's chain and the slots to come are gathered. While a table holds a walked array no slot gains an entry -- every
// insertion parts -- so nothing stands behind the walk: it is why the gathering needs no order of its own.
TYPED_TEST(TableEmptying, WhatADestructorInsertsStaysAndPartsTheTableFromTheEntriesStillToDie) {
    using namespace unordered_map_emptying_test;
    for (const act what : {act::insert_one, act::insert_many, act::set_factor_insert, act::insert_midway})
        for (const way how : every_way)
            for (const int entries : every_size) {
                const auto r = emptied<TypeParam>(how, what, entries);
                expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
                EXPECT_EQ(r.log.put,
                          what == act::insert_midway ? 1u : static_cast<std::size_t>(entries) * (what == act::insert_many ? 64u : 1u))
                    << name_of(how);
                if (how == way::clear) {
                    EXPECT_EQ(r.left, r.log.put) << "what the destructors inserted during clear() did not stay";
                    EXPECT_GE(r.slots_after, r.log.slots) << "clear() lost slots";
                }
            }
}

TYPED_TEST(TableEmptying, AnInsertionThatThrowsWhileTheTableLetsGoLosesNothingAndKeepsTheSlots) {
    using namespace unordered_map_emptying_test;
    for (const way how : every_way)
        for (const int entries : every_size) {
            const auto r = emptied<TypeParam>(how, act::insert_throw, entries);
            expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
            EXPECT_EQ(r.log.caught, static_cast<std::size_t>(entries)) << name_of(how) << ": every destructor caught what its insertion threw";
            if (how == way::clear) {
                EXPECT_EQ(r.left, 0u);
                EXPECT_EQ(r.slots_after, r.log.slots) << "clear() did not keep the slots";
            }
        }
}

TYPED_TEST(TableEmptying, ADestructorMayReserveRehashOrClearTheTableAgain) {
    using namespace unordered_map_emptying_test;
    for (const act what : {act::reserve, act::give_back, act::clear_again, act::clear_insert, act::clear_then_insert})
        for (const way how : every_way)
            for (const int entries : every_size) {
                const auto r = emptied<TypeParam>(how, what, entries);
                expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
                if (what == act::clear_insert || what == act::clear_then_insert) {
                    EXPECT_EQ(r.log.put, 1u) << name_of(how) << ": the insertion in or after the nested clear() did not happen";
                }
                if (how == way::clear) {
                    EXPECT_EQ(r.left, r.log.put);
                    if (what == act::reserve) {
                        EXPECT_GE(r.slots_after, 4096u) << "the slots a destructor reserved are gone";
                    } else if (what != act::give_back) {
                        EXPECT_GE(r.slots_after, r.log.slots) << "clear() lost slots";
                    }
                }
            }
}

TYPED_TEST(TableEmptying, ADestructorMaySwapMoveOrAssignTheTable) {
    using namespace unordered_map_emptying_test;
    for (const act what : {act::swap_local, act::move_local, act::assign_in, act::copy_in})
        for (const way how : every_way)
            for (const int entries : every_size) {
                const auto r = emptied<TypeParam>(how, what, entries);
                expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
                if (how == way::clear) {
                    EXPECT_EQ(r.left, r.log.put);
                }
            }
    for (const act what : {act::swap_kept, act::move_kept}) // the table changes hands with one that outlives clear()
        for (const int entries : every_size) {
            const auto r = emptied<TypeParam>(way::clear, what, entries);
            expect_each_entry_left_as_its_value_died<TypeParam>(r, entries,
                                                                what == act::swap_kept ? "swap with a kept table" : "move to a kept table");
            EXPECT_TRUE(r.log.once) << "no destructor made the table change hands: the case proves nothing";
        }
}

TYPED_TEST(TableEmptying, ADestructorMayEndTheTableOrWhatOwnsIt) {
    using namespace unordered_map_emptying_test;
    for (const act what : {act::end_table, act::end_owner})
        for (const int entries : every_size) {
            const auto r = emptied<TypeParam>(way::clear, what, entries);
            expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, what == act::end_table ? "the table ended" : "the owner ended");
            EXPECT_TRUE(r.log.ended) << "no destructor ended the table: the case proves nothing";
            EXPECT_EQ(r.log.acted, 1u);
            if (what == act::end_owner) {
                EXPECT_EQ(r.log.read, 42L * entries) << "a value died after what owns its table, and read it";
            }
        }
}

// A destructor of the target's values may empty the table an assignment takes from: what is assigned is what that table
// holds once the last of them has run. And an assignment of a table to itself leaves it as it was.
TYPED_TEST(TableEmptying, ADestructorMayEmptyTheSourceOfTheAssignmentItDiesIn) {
    using namespace unordered_map_emptying_test;
    for (const way how : {way::move_assignment, way::copy_assignment})
        for (const int entries : every_size) {
            const auto r = emptied<TypeParam>(how, act::clear_source, entries);
            expect_each_entry_left_as_its_value_died<TypeParam>(r, entries, name_of(how));
            EXPECT_EQ(r.left, 0u) << name_of(how) << ": the target took entries its source no longer held";
            EXPECT_EQ(r.log.acted, static_cast<std::size_t>(entries)) << name_of(how);
        }
    seen log;
    log.died.assign(16, 0);
    log.alive = 16;
    table_of<TypeParam> table;
    for (int k = 0; k < 16; ++k)
        table.try_emplace(k, &table, &log, k, act::look);
    held<TypeParam>::at.assign(16, table.end());
    held<TypeParam>::end_before = table.end();
    log.slots                   = table.bucket_count();
    table_of<TypeParam> &same   = table;
    table                       = std::move(same);
    table                       = same;
    EXPECT_EQ(table.size(), 16u) << "an assignment of a table to itself let entries go";
    EXPECT_EQ(log.order.size(), 0u) << "an assignment of a table to itself destroyed a value";
}

// Two partings under one clear(): the first destructor makes the table part with its array and refills it with values
// that reach it too; the second calls clear() again, and a value of the refill, dying there, makes the table part from
// the array that second clear() walks. Every value of both arrays dies once, each array is freed once (the sanitizer's
// word), and the table holds what the last parting put in.
TYPED_TEST(TableEmptying, ATableMayPartTwiceUnderOneClear) {
    using namespace unordered_map_emptying_test;
    for (const way how : every_way)
        for (const int entries : every_size) {
            const auto r = emptied<TypeParam>(how, act::part_twice, entries);
            EXPECT_EQ(r.once, static_cast<std::size_t>(entries) + 8u) << TypeParam::name() << ", " << name_of(how) << ": values destroyed once";
            EXPECT_EQ(r.more, 0u) << TypeParam::name() << ", " << name_of(how);
            EXPECT_EQ(r.never, 0u) << TypeParam::name() << ", " << name_of(how)
                                   << ": a value of the first array or of the refill never destroyed";
            EXPECT_TRUE(r.log.inner) << "no destructor called clear() again: the case proves nothing";
            EXPECT_EQ(r.log.put, 3u) << "no value of the refill made the table part again: the case proves nothing";
            EXPECT_TRUE(r.whole_after) << TypeParam::name() << ", " << name_of(how);
            if (how == way::clear) {
                EXPECT_EQ(r.left, 3u) << "the table does not hold what the last parting put in";
            }
        }
}

// 3.3.0's order -- the slots ascending, each chain from its head -- whatever the destructors do short of an erase: the
// entries a table parted from die in the order clear() would have met them in.
TYPED_TEST(TableEmptying, TheEntriesStillToDieGoInTheOrderClearLetsThemGo) {
    using namespace unordered_map_emptying_test;
    for (const int entries : every_size) {
        const auto plain = emptied<TypeParam>(way::clear, act::look, entries).log.order;
        ASSERT_EQ(plain.size(), static_cast<std::size_t>(entries));
        for (const act what :
             {act::insert_one, act::insert_many, act::insert_midway, act::insert_throw, act::reserve, act::give_back, act::clear_again,
              act::clear_insert, act::clear_then_insert, act::swap_local, act::move_local, act::assign_in, act::copy_in, act::swap_kept,
              act::move_kept, act::end_table, act::end_owner}) {
            EXPECT_EQ(emptied<TypeParam>(way::clear, what, entries).log.order, plain)
                << TypeParam::name() << ", " << entries << " entries, act " << static_cast<int>(what);
        }
    }
}

// A value with no destructor runs nobody's code: clear() frees the entries where they are -- each slot left empty, the
// count settled once -- and keeps the slots; the table is whole afterwards, with one entry a slot and with chains.
template <typename Map>
void
expect_plain_values_cleared_in_place(const char *family) {
    Map table;
    for (const int entries : {1, 2, 16, 200}) {
        for (int k = 0; k < entries; ++k)
            table.emplace(k, k * 3);
        const auto slots = table.bucket_count();
        table.clear();
        EXPECT_TRUE(table.empty()) << family << " of " << entries;
        EXPECT_EQ(table.size(), 0u) << family << " of " << entries;
        EXPECT_TRUE(table.begin() == table.end()) << family << " of " << entries;
        EXPECT_EQ(table.bucket_count(), slots) << family << " of " << entries << ": clear() did not keep the slots";
        for (int k = 0; k < entries; ++k)
            EXPECT_TRUE(table.find(k) == table.end()) << family << " of " << entries << ": key " << k << " found after clear()";
        table.clear(); // of an emptied table
        EXPECT_EQ(table.bucket_count(), slots) << family << " of " << entries;
    }
    for (int k = 0; k < 300; ++k)
        table.emplace(k, k);
    EXPECT_EQ(table.size(), 300u) << family;
    for (int k = 0; k < 300; ++k)
        ASSERT_TRUE(table.find(k) != table.end()) << family << ": key " << k << " lost after a clear() and a refill";
}

TEST(UnorderedMapContract, ATableOfValuesWithNoDestructorIsClearedWhereItIsAndKeepsItsSlots) {
    using namespace unordered_map_emptying_test;
    expect_plain_values_cleared_in_place<qb::unordered_map<int, int>>("qb::unordered_map");
    expect_plain_values_cleared_in_place<qb::unordered_map<int, int, by_eight>>("qb::unordered_map, chains of eight");
}

TEST(UnorderedMapContract, AValueThatOnlyBuildsInPlaceIsClearedAndDestroyedWhereItIs) {
    using namespace unordered_map_emptying_test;
    static_assert(!std::is_move_constructible_v<pinned> && !std::is_copy_constructible_v<pinned>);
    std::size_t others = 0, wrong = 0;
    {
        qb::unordered_map<int, pinned> table;
        for (int k = 0; k < 40; ++k)
            table.try_emplace(k, &table, &others, &wrong);
        const auto slots = table.bucket_count();
        others           = table.size();
        table.clear();
        EXPECT_TRUE(table.empty());
        EXPECT_EQ(table.bucket_count(), slots);
        table.try_emplace(1, &table, &others, &wrong); // one entry, cleared
        others = 1;
        table.clear();
        for (int k = 0; k < 40; ++k)
            table.try_emplace(k, &table, &others, &wrong);
        others = table.size();
    } // destroyed with 40
    EXPECT_EQ(wrong, 0u) << "a destructor read a size that is not the number of the values still to die";
}

// A call that throws out of a table's own steps (Huly QB-1284): the hash or the equality of a program, an allocation
// refused, a value that does not copy. The table keeps what it had and says so: nothing leaked, size(), a walk and the
// lookups agree, and it goes on working. 3.3.0 lost the entries a growth had not moved yet, never freed them, and kept
// counting them.
namespace unordered_map_fault_test {

struct fault {}; ///< what a planted fault throws

/// The one that throws: the call numbered `at` of those counted, and every later one when `lasting`.
struct planted {
    static inline long at      = -1;
    static inline long calls   = 0;
    static inline bool lasting = false;
    static void
    arm(long which, bool lasts = false) {
        at      = which;
        calls   = 0;
        lasting = lasts;
    }
    static void
    disarm() {
        at = -1;
    }
    static bool
    due() {
        ++calls;
        return at >= 0 && (calls == at || (lasting && calls > at));
    }
};

/// Which kinds of call count: the hash alone, or every step.
inline bool every_step = false;

template <typename Policy>
struct throwing_hash {
    using hash_policy = Policy;
    std::size_t
    operator()(int key) const {
        if (planted::due())
            throw fault{};
        return static_cast<std::size_t>(key) * 0x9E3779B9u + static_cast<std::size_t>(key) / 3u;
    }
};
struct throwing_equal {
    bool
    operator()(int a, int b) const {
        if (every_step && planted::due())
            throw fault{};
        return a == b;
    }
};

inline long blocks       = 0; ///< blocks taken and not given back, whatever build looks at them
inline long blocks_taken = 0; ///< blocks taken, given back or not
template <typename T>
struct counting_alloc {
    using value_type = T;
    counting_alloc() = default;
    template <typename U>
    counting_alloc(counting_alloc<U> const &) {}
    T *
    allocate(std::size_t n) {
        if (every_step && planted::due())
            throw std::bad_alloc();
        if (n > (std::size_t(1) << 20)) // more than any case needs: a table that doubles for ever is stopped here
            throw std::bad_alloc();
        T *const p = static_cast<T *>(::operator new(n * sizeof(T)));
        ++blocks;
        ++blocks_taken;
        return p;
    }
    void
    deallocate(T *p, std::size_t) {
        --blocks;
        ::operator delete(p);
    }
    template <typename U>
    bool
    operator==(counting_alloc<U> const &) const {
        return true;
    }
    template <typename U>
    bool
    operator!=(counting_alloc<U> const &) const {
        return false;
    }
};

inline long alive = 0; ///< values built and not destroyed
/// A value with a destructor, whose copy may throw. Its own death reads the table it is in, when it is told of one.
struct living {
    int number      = 0;
    void (*dying)() = nullptr;
    living() {
        ++alive;
    }
    explicit living(int n)
        : number(n) {
        ++alive;
    }
    living(living const &other)
        : number(other.number)
        , dying(other.dying) {
        if (every_step && planted::due())
            throw fault{};
        ++alive;
    }
    living(living &&other) noexcept
        : number(other.number)
        , dying(other.dying) {
        ++alive;
    }
    living &operator=(living const &) = default;
    ~living() {
        --alive;
        if (dying)
            dying();
    }
};

inline int
number_of(living const &v) {
    return v.number;
}
inline int
number_of(int v) {
    return v;
}

template <typename Policy, typename Value>
using table_of = qb::unordered_map<int, Value, throwing_hash<Policy>, throwing_equal, counting_alloc<std::pair<int, Value>>>;
template <typename Policy, typename Value>
using flat_table_of = qb::unordered_flat_map<int, Value, throwing_hash<Policy>, throwing_equal, counting_alloc<std::pair<int, Value>>>;

template <typename Table>
std::vector<int>
walk(Table const &table) {
    std::vector<int> keys;
    for (auto const &entry : table) {
        keys.push_back(entry.first);
        if (keys.size() > table.size() + 8)
            break; // a walk that does not end
    }
    return keys;
}
inline std::vector<int>
sorted(std::vector<int> keys) {
    std::sort(keys.begin(), keys.end());
    return keys;
}

/// size(), a walk and the lookups say the same thing, and each value is its key's.
template <typename Table>
::testing::AssertionResult
whole(Table const &table) {
    planted::disarm();
    const auto keys = walk(table);
    if (keys.size() != table.size())
        return ::testing::AssertionFailure() << "size() is " << table.size() << ", a walk visits " << keys.size();
    for (const int key : keys) {
        const auto found = table.find(key);
        if (found == table.end())
            return ::testing::AssertionFailure() << "key " << key << " is walked and not found";
        if (number_of(found->second) != key * 7)
            return ::testing::AssertionFailure() << "key " << key << " has another's value";
    }
    if (table.bucket_count() > 1)
        for (const int key : keys)
            if (table.bucket(key) >= table.bucket_count())
                return ::testing::AssertionFailure() << "key " << key << " is in no slot of the table";
    return ::testing::AssertionSuccess();
}

template <typename Table>
void
fill(Table &table, int entries) {
    for (int k = 0; k < entries; ++k)
        table.try_emplace(k, k * 7);
}

struct fibonacci {
    using policy = ska::fibonacci_hash_policy;
};
struct power_of_two {
    using policy = ska::power_of_two_hash_policy;
};
struct prime {
    using policy = ska::prime_number_hash_policy;
};

/// The ways to another array: by an insertion, more slots, fewer, room reserved.
enum class move_by { emplace, try_emplace, subscript, rehash_up, rehash_down, reserve };
constexpr move_by every_move[] = {move_by::emplace,   move_by::try_emplace, move_by::subscript,
                                  move_by::rehash_up, move_by::rehash_down, move_by::reserve};

/// A hash that throws at each of its calls in turn while a table of `entries` takes another array. `lasts`: it throws at
/// every later call too. Returns the number of runs in which it threw with an entry moved already.
template <typename Policy, typename Value>
long
hash_throws_while_the_table_moves(move_by how, int entries, bool lasts) {
    using table_t     = table_of<Policy, Value>;
    long after_a_move = 0;
    for (long at = 1;; ++at) {
        const long blocks_before = blocks, alive_before = alive;
        bool       threw = false;
        {
            table_t table;
            planted::disarm();
            if (how == move_by::rehash_down)
                table.rehash(256);
            fill(table, entries);
            if (how <= move_by::subscript)
                table.max_load_factor(static_cast<float>(entries) / static_cast<float>(table.bucket_count())); // full
            const auto before = walk(table);
            const auto slots  = table.bucket_count();
            const auto held   = blocks;
            const long own    = how <= move_by::subscript ? 1 : 0; // the insertion hashes its key first
            planted::arm(at, lasts);
            try {
                switch (how) {
                    case move_by::emplace:
                        table.emplace(1000, 7000);
                        break;
                    case move_by::try_emplace:
                        table.try_emplace(1000, 7000);
                        break;
                    case move_by::subscript:
                        table[1000] = Value(7000);
                        break;
                    case move_by::rehash_up:
                        table.rehash(slots * 4);
                        break;
                    case move_by::rehash_down:
                        table.rehash(entries);
                        break;
                    case move_by::reserve:
                        table.reserve(slots * 4);
                        break;
                }
            } catch (fault const &) {
                threw = true;
            }
            EXPECT_TRUE(whole(table)) << "the call " << at << " of the hash threw, " << entries << " entries, way " << static_cast<int>(how);
            if (threw) {
                const long moved = at - 1 - own;
                if (moved > 0 && moved < entries) {
                    ++after_a_move;
                    EXPECT_EQ(table.bucket_count(), slots) << "the call " << at << ": the table is not on the array it had";
                }
                EXPECT_EQ(blocks, held - static_cast<long>(before.size() - table.size())) << "a block more than the table's own";
                if (lasts && std::is_same_v<Policy, ska::prime_number_hash_policy>) {
                    EXPECT_LE(table.size(), before.size());
                } else {
                    EXPECT_EQ(sorted(walk(table)), sorted(before)) << "the call " << at << ": the table does not hold what it held";
                    if (how == move_by::rehash_down && !std::is_same_v<Policy, ska::prime_number_hash_policy>) {
                        EXPECT_EQ(walk(table), before) << "the entries are not in the order they had";
                    }
                }
                if constexpr (std::is_same_v<Value, living>) {
                    EXPECT_EQ(alive - alive_before, static_cast<long>(table.size())) << "a value lost, or destroyed and still counted";
                }
            }
            table.max_load_factor(1.0f); // it goes on: insertions, growths, an erase, clear()
            for (int k = 2000; k < 2100; ++k)
                table.try_emplace(k, k * 7);
            EXPECT_TRUE(whole(table)) << "after 100 more";
            EXPECT_EQ(table.erase(2000), 1u);
            if (at % 2) {
                table.clear();
                EXPECT_EQ(table.size(), 0u);
                table.try_emplace(3, 21);
                EXPECT_TRUE(whole(table)) << "after clear()";
            }
        }
        EXPECT_EQ(blocks, blocks_before) << "blocks kept after the table's end, call " << at;
        EXPECT_EQ(alive, alive_before) << "values kept after the table's end, call " << at;
        if (!threw || ::testing::Test::HasFailure())
            break;
    }
    planted::disarm();
    return after_a_move;
}

template <typename Layout>
class TableFaults : public ::testing::Test {
protected:
    void
    TearDown() override {
        planted::disarm();
        every_step = false;
    }
};
using fault_layouts = ::testing::Types<fibonacci, power_of_two, prime>;

} // namespace unordered_map_fault_test

using unordered_map_fault_test::TableFaults;
TYPED_TEST_SUITE(TableFaults, unordered_map_fault_test::fault_layouts);

TYPED_TEST(TableFaults, AHashThatThrowsWhileTheTableTakesAnotherArrayLeavesItAsItWas) {
    using namespace unordered_map_fault_test;
    using policy = typename TypeParam::policy;
    for (const move_by how : every_move)
        for (const int entries : {1, 2, 5, 16, 33}) {
            const long with_a_destructor = hash_throws_while_the_table_moves<policy, living>(how, entries, false);
            const long plain             = hash_throws_while_the_table_moves<policy, int>(how, entries, false);
            if (entries > 1) {
                EXPECT_GT(with_a_destructor, 0) << "no run threw after an entry had moved: the case proves nothing";
                EXPECT_GT(plain, 0) << "no run threw after an entry had moved: the case proves nothing";
            }
            if (this->HasFailure())
                return;
        }
}

// A hash that throws at every call from then on. Where the slot in the smaller of two arrays follows from the slot in the
// larger, no hash is needed to go back and nothing is lost; under the prime policy the entries it cannot place are let
// go, counted out.
TYPED_TEST(TableFaults, AHashThatGoesOnThrowingLeavesATableThatSaysWhatItHolds) {
    using namespace unordered_map_fault_test;
    using policy = typename TypeParam::policy;
    for (const move_by how : every_move)
        for (const int entries : {2, 5, 16, 33}) {
            hash_throws_while_the_table_moves<policy, living>(how, entries, true);
            hash_throws_while_the_table_moves<policy, int>(how, entries, true);
            if (this->HasFailure())
                return;
        }
}

// Every step that may throw, one after the other, through every operation that takes several: after each the two tables
// are whole, and at their end no value and no block is left.
TYPED_TEST(TableFaults, WhicheverStepThrowsTheTableIsWholeAndNothingIsLeaked) {
    using namespace unordered_map_fault_test;
    using table_t = table_of<typename TypeParam::policy, living>;
    using step    = void (*)(table_t &, table_t &);
    struct named {
        const char *name;
        step        run;
    };
    static const living value(7000);
    const named         steps[] = {
        {"emplace", [](table_t &a, table_t &) { a.emplace(1000, value); }},
        {"insert", [](table_t &a, table_t &) { a.insert(std::pair<int, living>(1000, value)); }},
        {"try_emplace", [](table_t &a, table_t &) { a.try_emplace(1000, value); }},
        {"insert_or_assign", [](table_t &a, table_t &) { a.insert_or_assign(1000, value); }},
        {"insert a range", [](table_t &a, table_t &b) { a.insert(b.begin(), b.end()); }},
        {"erase a key", [](table_t &a, table_t &) { a.erase(3); }},
        {"rehash", [](table_t &a, table_t &) { a.rehash(200); }},
        {"rehash to fewer slots",
         [](table_t &a, table_t &) {
             a.max_load_factor(4.0f);
             a.rehash(0);
         }},
        {"reserve", [](table_t &a, table_t &) { a.reserve(100); }},
        {"merge", [](table_t &a, table_t &b) { a.merge(b); }},
        {"copy",
         [](table_t &a, table_t &) {
             table_t copy(a);
             EXPECT_TRUE(whole(copy));
         }},
        {"copy assignment", [](table_t &a, table_t &b) { a = b; }},
        {"copy assignment to an empty table", [](table_t &a, table_t &) {
             table_t copy;
             copy = a;
             EXPECT_TRUE(whole(copy));
         }},
    };
    for (auto const &tried : steps) {
        long at = 1;
        for (bool threw = true; threw; ++at) {
            const long blocks_before = blocks, alive_before = alive;
            threw = false;
            {
                planted::disarm();
                table_t a, b;
                a.rehash(40);
                fill(a, 8);
                a.max_load_factor(8.0f / static_cast<float>(a.bucket_count())); // the next insertion grows it
                for (int k = 6; k < 30; ++k)
                    b.try_emplace(k, k * 7);
                every_step = true;
                planted::arm(at);
                try {
                    tried.run(a, b);
                } catch (fault const &) {
                    threw = true;
                } catch (std::bad_alloc const &) {
                    threw = true;
                }
                every_step = false;
                EXPECT_TRUE(whole(a)) << tried.name << ", step " << at;
                EXPECT_TRUE(whole(b)) << tried.name << ", step " << at << ", the other table";
                EXPECT_EQ(alive - alive_before, static_cast<long>(a.size() + b.size())) << tried.name << ", step " << at;
                for (int k = 3000; k < 3040; ++k)
                    a.try_emplace(k, k * 7);
                EXPECT_TRUE(whole(a)) << tried.name << ", step " << at << ", after 40 more";
            }
            EXPECT_EQ(blocks, blocks_before) << tried.name << ", step " << at;
            EXPECT_EQ(alive, alive_before) << tried.name << ", step " << at;
            if (this->HasFailure())
                return;
        }
        EXPECT_GT(at, 2) << tried.name << ": no step threw, the case proves nothing";
    }
}

// The entries a table lets go because their hash throws again die once the table is whole: a destructor that reads it
// finds size() and a walk in agreement, and not itself.
TEST(UnorderedMapContract, AnEntryWhoseHashThrowsAgainDiesOutsideTheTable) {
    using namespace unordered_map_fault_test;
    using table_t = table_of<ska::prime_number_hash_policy, living>;
    static table_t *reached;
    static long     deaths, wrong;
    deaths = wrong = 0;
    {
        table_t table;
        reached = &table;
        fill(table, 20);
        for (auto &entry : table)
            entry.second.dying = [] {
                ++deaths;
                const auto armed = std::exchange(planted::at, -1);
                if (walk(*reached).size() != reached->size() || !whole(*reached))
                    ++wrong;
                planted::at = armed;
            };
        planted::arm(12, true);
        EXPECT_THROW(table.rehash(400), fault);
        planted::disarm();
        EXPECT_EQ(deaths, 11) << "the eleven entries moved before the throw cannot be placed again";
        EXPECT_EQ(table.size(), 9u);
        EXPECT_EQ(wrong, 0) << "a value died in a table that was not whole";
        EXPECT_TRUE(whole(table));
        for (auto &entry : table)
            entry.second.dying = nullptr;
    }
    reached = nullptr;
}

// The maximum load factor is a program's number: whatever it is, a table keeps its entries, and rehash() and reserve()
// go on. An infinite one asks for no slot -- 3.3.0's rehash(0) then dropped the array with the entries in it, still
// counted --; so does one near zero, whose number of slots no size_t holds. Only an insertion that must grow, a copy's
// among them, is refused then: no array would do.
TYPED_TEST(TableFaults, WhateverTheMaximumLoadFactorATableKeepsItsEntries) {
    using namespace unordered_map_fault_test;
    using policy             = typename TypeParam::policy;
    constexpr float infinity = std::numeric_limits<float>::infinity();
    constexpr float none     = std::numeric_limits<float>::quiet_NaN();
    constexpr float least    = std::numeric_limits<float>::denorm_min();
    const auto      try_all  = [&]<typename table_t>(std::type_identity<table_t>) {
        for (const int entries : {0, 1, 3, 40})
            for (const float factor : {infinity, none, 1e30f, 0.0f, least, 1e-30f, -infinity, -none, -0.0f, -least, -1.0f, -0.25f})
                for (int what = 0; what < 7; ++what) {
                    const long blocks_before = blocks, alive_before = alive;
                    {
                        table_t table;
                        fill(table, entries);
                        table.max_load_factor(factor);
                        EXPECT_FALSE(std::signbit(table.max_load_factor())) << "the sign is the table's own";
                        const auto keys = sorted(walk(table));
                        try {
                            switch (what) {
                                case 0:
                                    table.rehash(0);
                                    break;
                                case 1:
                                    table.rehash(1);
                                    break;
                                case 2:
                                    table.rehash(100);
                                    break;
                                case 3:
                                    table.reserve(3);
                                    break;
                                case 4:
                                    table.reserve(100);
                                    break;
                                case 5:
                                    table = table_t(table);
                                    break;
                                case 6: {
                                    table_t other(std::move(table));
                                    table.swap(other);
                                    break;
                                }
                            }
                        } catch (std::bad_alloc const &) { // more slots than there are
                            EXPECT_TRUE(what == 5 && entries && std::fabs(factor) < 1e-20f)
                                << "a factor of " << factor << " was refused, act " << what;
                        }
                        EXPECT_EQ(sorted(walk(table)), keys) << "a factor of " << factor << ", act " << what;
                        EXPECT_TRUE(whole(table)) << "a factor of " << factor << ", act " << what << ", " << entries << " entries";
                        if (!(std::fabs(factor) < 0.1f)) {
                            table.try_emplace(500, 3500);
                            EXPECT_TRUE(whole(table)) << "a factor of " << factor << ", act " << what << ", one more";
                        } else {
                            const auto slots = table.bucket_count();
                            EXPECT_THROW(table.try_emplace(500, 3500), std::bad_alloc) << "a factor of " << factor << ", act " << what;
                            EXPECT_EQ(table.bucket_count(), slots) << "the insertion that was refused took slots";
                            EXPECT_TRUE(whole(table)) << "a factor of " << factor << ", act " << what << ", one refused";
                        }
                        table.max_load_factor(1.0f);
                        for (int k = 600; k < 700; ++k)
                            table.try_emplace(k, k * 7);
                        EXPECT_TRUE(whole(table)) << "a factor of " << factor << ", act " << what << ", then 1";
                    }
                    EXPECT_EQ(blocks, blocks_before) << "a factor of " << factor << ", act " << what;
                    EXPECT_EQ(alive, alive_before) << "a factor of " << factor << ", act " << what;
                    if (this->HasFailure())
                        return;
                }
    };
    try_all(std::type_identity<table_of<policy, living>>());
    try_all(std::type_identity<table_of<policy, int>>());
    try_all(std::type_identity<flat_table_of<policy, living>>());
    try_all(std::type_identity<flat_table_of<policy, int>>());
}

// An insertion takes the slots that hold one entry more under the factor, however small it is: one array, of the size the
// table would have come to by one array after another.
TYPED_TEST(TableFaults, AnInsertionUnderASmallFactorTakesItsSlotsAtOnce) {
    using namespace unordered_map_fault_test;
    const auto of = [&]<typename table_t>(std::type_identity<table_t>, long nodes) {
        for (const int entries : {0, 1, 3, 40})
            for (const float factor : {0.2f, 0.1f, 0.03f, 0.001f}) {
                table_t table;
                fill(table, entries);
                table.max_load_factor(factor);
                const long taken = blocks_taken;
                table.try_emplace(500, 3500);
                EXPECT_EQ(blocks_taken - taken, 1 + nodes) << "a factor of " << factor << ", " << entries << " entries";
                EXPECT_LE(static_cast<double>(table.size()), static_cast<double>(table.bucket_count()) * static_cast<double>(factor));
                EXPECT_TRUE(whole(table)) << "a factor of " << factor << ", " << entries << " entries";
            }
    };
    of(std::type_identity<table_of<typename TypeParam::policy, int>>(), 1);
    of(std::type_identity<flat_table_of<typename TypeParam::policy, int>>(), 0);
}

// A count of slots out of reach has 3.3.0's answer wherever that left a table that can be used: past 2^63 the Fibonacci
// policy makes two slots, and reserve() of a count whose slots no size_t holds does nothing. The others are refused, the
// table as it was -- the power-of-two policy too, which made an array of no slot and read past it.
TYPED_TEST(TableFaults, ACountOfSlotsOutOfReachLeavesATableThatHoldsItsEntries) {
    using namespace unordered_map_fault_test;
    using policy             = typename TypeParam::policy;
    using table_t            = table_of<policy, living>;
    constexpr auto most      = std::numeric_limits<std::size_t>::max();
    constexpr auto top       = most / 2 + 1;
    constexpr bool two_slots = std::is_same_v<policy, ska::fibonacci_hash_policy>;
    const long     before    = blocks;
    for (const int entries : {0, 20})
        for (const std::size_t count : {most, most - 1, top + top / 2, top + 1, top, top - 1, top / 2}) {
            table_t table;
            fill(table, entries);
            const auto keys  = sorted(walk(table));
            const auto slots = table.bucket_count();
            if (count > top && two_slots) {
                EXPECT_NO_THROW(table.rehash(count)) << count << " slots";
                EXPECT_EQ(table.bucket_count(), 2u) << count << " slots";
                EXPECT_NO_THROW(EXPECT_EQ(table_t{count}.bucket_count(), 2u)) << "a table of " << count << " slots";
            } else {
                EXPECT_THROW(table.rehash(count), std::bad_alloc) << count << " slots";
                EXPECT_EQ(table.bucket_count(), slots) << count << " slots";
                EXPECT_THROW(table_t{count}, std::bad_alloc) << "a table of " << count << " slots";
            }
            EXPECT_EQ(sorted(walk(table)), keys) << count << " slots";
            EXPECT_TRUE(whole(table)) << count << " slots";
            const auto had = table.bucket_count();
            if (static_cast<double>(count) >= 2.0 * static_cast<double>(top)) { // the count itself reads 2^64
                EXPECT_NO_THROW(table.reserve(count)) << "room for " << count;
                EXPECT_EQ(table.bucket_count(), had) << "room for " << count;
            } else if (static_cast<double>(count) > static_cast<double>(top) && two_slots) {
                EXPECT_NO_THROW(table.reserve(count)) << "room for " << count;
                EXPECT_EQ(table.bucket_count(), 2u) << "room for " << count;
            } else {
                EXPECT_THROW(table.reserve(count), std::bad_alloc) << "room for " << count;
                EXPECT_EQ(table.bucket_count(), had) << "room for " << count;
            }
            EXPECT_EQ(sorted(walk(table)), keys) << "room for " << count;
            for (int k = 100; k < 150; ++k)
                table.try_emplace(k, k * 7);
            EXPECT_TRUE(whole(table)) << count << ", then 50 more";
        }
    EXPECT_EQ(blocks, before);
}

// The flat table, which asks for twice the slots of a count, has the same answers; its values take more slots than the
// two of such a count as they move there.
TYPED_TEST(TableFaults, ACountOfSlotsOutOfReachLeavesAFlatTableThatHoldsItsEntries) {
    using namespace unordered_map_fault_test;
    using policy             = typename TypeParam::policy;
    using table_t            = flat_table_of<policy, living>;
    constexpr auto most      = std::numeric_limits<std::size_t>::max();
    constexpr auto top       = most / 2 + 1;
    constexpr bool two_slots = std::is_same_v<policy, ska::fibonacci_hash_policy>;
    const long     before    = blocks;
    for (const int entries : {0, 20})
        for (const std::size_t count : {most, most - 1, top + top / 2, top + 1, top, top - 1, top / 2}) {
            table_t table;
            fill(table, entries);
            const auto keys  = sorted(walk(table));
            const auto slots = table.bucket_count();
            if (count > top && two_slots) {
                EXPECT_NO_THROW(table.rehash(count)) << count << " slots";
                if (entries)
                    EXPECT_GE(table.bucket_count(), table.size()) << count << " slots";
                else
                    EXPECT_EQ(table.bucket_count(), 2u) << count << " slots";
            } else {
                EXPECT_THROW(table.rehash(count), std::bad_alloc) << count << " slots";
                EXPECT_EQ(table.bucket_count(), slots) << count << " slots";
            }
            EXPECT_EQ(sorted(walk(table)), keys) << count << " slots";
            EXPECT_TRUE(whole(table)) << count << " slots";
            const auto had = table.bucket_count();
            if (count > top / 2) { // twice the count reads 2^64 and more
                EXPECT_NO_THROW(table.reserve(count)) << "room for " << count;
            } else {
                EXPECT_THROW(table.reserve(count), std::bad_alloc) << "room for " << count;
            }
            EXPECT_EQ(table.bucket_count(), had) << "room for " << count;
            EXPECT_EQ(sorted(walk(table)), keys) << "room for " << count;
            for (int k = 100; k < 150; ++k)
                table.try_emplace(k, k * 7);
            EXPECT_TRUE(whole(table)) << count << ", then 50 more";
        }
    EXPECT_EQ(blocks, before);
}

// The factor's sign is the walk's mark: a program that sets a negative factor, from anywhere, marks nothing -- not a table
// at rest, whose entries a rehash or a move then left behind, not an empty one, which then wrote into the array every
// empty table shares.
TEST(UnorderedMapContract, ANegativeFactorIsNotTakenForAWalk) {
    using map = qb::unordered_map<int, std::string>;
    const map  bystander;
    const auto end_of_an_empty_table = bystander.end();
    for (const float factor : {-1.0f, -0.0f, -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::quiet_NaN()}) {
        map empty;
        empty.max_load_factor(factor);
        map taken(std::move(empty));
        map given;
        given.max_load_factor(factor);
        given.swap(taken);
        given = std::move(taken);
        given.clear();
        try {
            given.rehash(0);
        } catch (std::bad_alloc const &) { // a factor of 0 has no table
            EXPECT_EQ(factor, 0.0f);
        }
        ASSERT_TRUE(bystander.end() == end_of_an_empty_table) << "the array every empty table shares was written to, factor " << factor;
        map table;
        for (int k = 0; k < 20; ++k)
            table.emplace(k, "v");
        table.max_load_factor(factor);
        map other(std::move(table));
        EXPECT_EQ(other.size(), 20u) << "a move lost the entries, factor " << factor;
        other.swap(table);
        EXPECT_EQ(table.size(), 20u) << "a swap lost the entries, factor " << factor;
        table.max_load_factor(1.0f);
        table.rehash(64);
        EXPECT_EQ(table.size(), 20u);
        EXPECT_TRUE(table.find(7) != table.end());
    }
}

// A destructor that sets the factor while clear() walks the table, and inserts: whatever the number, the insertion parts
// the table from the entries still to die, stays, and the factor read back is the magnitude it gave.
TEST(UnorderedMapContract, AFactorSetFromADestructorDuringClearDoesNotEndTheWalk) {
    using namespace unordered_map_fault_test;
    using table_t = table_of<ska::fibonacci_hash_policy, living>;
    static table_t *reached;
    static float    given;
    static bool     once;
    for (const float factor :
         {1.0f, -1.0f, 2.0f, -2.0f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN(),
          -std::numeric_limits<float>::quiet_NaN()}) {
        const long blocks_before = blocks, alive_before = alive;
        {
            table_t table;
            fill(table, 20);
            reached = &table;
            given   = factor;
            once    = false;
            for (auto &entry : table)
                entry.second.dying = [] {
                    if (std::exchange(once, true))
                        return;
                    reached->max_load_factor(given);
                    reached->try_emplace(100, 700);
                };
            table.clear();
            EXPECT_EQ(table.size(), 1u) << "a factor of " << factor;
            EXPECT_TRUE(table.contains(100)) << "a factor of " << factor;
            EXPECT_TRUE(whole(table)) << "a factor of " << factor;
            EXPECT_EQ(table.max_load_factor(), std::isnan(factor) ? std::numeric_limits<float>::infinity() : std::fabs(factor));
        }
        EXPECT_EQ(blocks, blocks_before) << "a factor of " << factor;
        EXPECT_EQ(alive, alive_before) << "a factor of " << factor;
    }
    reached = nullptr;
}

// A policy of the program's own may throw too, under a hash that never does: the table that takes another array is left
// as it was, at whichever slot it is refused.
namespace unordered_map_fault_test {
struct refuses_a_slot : ska::power_of_two_hash_policy {
    static inline long calls = 0; ///< the call that throws, counted down; none at 0
    std::size_t
    index_for_hash(std::size_t hash, std::size_t mask) const {
        if (calls && !--calls)
            throw std::runtime_error("no slot");
        return ska::power_of_two_hash_policy::index_for_hash(hash, mask);
    }
};
struct sure {
    using hash_policy = refuses_a_slot;
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key);
    }
};
} // namespace unordered_map_fault_test

TEST(UnorderedMapContract, APolicyThatThrowsWhileTheTableTakesAnotherArrayLeavesItAsItWas) {
    using namespace unordered_map_fault_test;
    qb::unordered_map<int, int, sure> table;
    table.max_load_factor(4.0f); // chains, that the larger array takes apart
    for (int k = 0; k < 20; ++k)
        table.emplace(k * 3, k);
    const auto slots = table.bucket_count();
    ASSERT_EQ(slots, 8u);
    long at = 0;
    for (bool threw = true; threw && !HasFailure();) {
        refuses_a_slot::calls = ++at;
        threw                 = false;
        try {
            table.rehash(8 * slots);
        } catch (std::runtime_error const &) {
            threw = true;
        }
        refuses_a_slot::calls = 0;
        SCOPED_TRACE(::testing::Message() << "refused at the call " << at);
        EXPECT_EQ(table.bucket_count(), threw ? slots : 8 * slots);
        EXPECT_EQ(table.size(), 20u);
        EXPECT_EQ(std::distance(table.begin(), table.end()), 20);
        for (int k = 0; k < 20; ++k)
            EXPECT_EQ(table.count(k * 3), 1u) << "the key " << k * 3;
    }
    EXPECT_EQ(at, 21); // one call an entry, and the rehash that nothing refused
}

// A hash policy of the program's own, whose sizes are not each their own next size: the table that parts under clear()
// keeps the array it was given and the policy that sized it.
namespace unordered_map_fault_test {
struct strictly_over { ///< the power of two strictly over what is asked: asked for 8, 16
    std::size_t mask = 0;
    std::size_t
    index_for_hash(std::size_t hash, std::size_t) const {
        return hash & mask;
    }
    std::size_t
    next_size_over(std::size_t &size) const {
        std::size_t over = 2;
        while (over <= size)
            over *= 2;
        size = over;
        return over - 1;
    }
    void
    commit(std::size_t m) {
        mask = m;
    }
    void
    reset() {
        mask = 0;
    }
};
} // namespace unordered_map_fault_test

TEST(UnorderedMapContract, ATableThatPartsKeepsThePolicyThatSizedItsArray) {
    using namespace unordered_map_fault_test;
    using table_t = table_of<strictly_over, living>;
    static table_t    *reached;
    static bool        once;
    static std::size_t slots;
    once = false;
    table_t table;
    fill(table, 8);
    reached = &table;
    slots   = table.bucket_count();
    for (auto &entry : table)
        entry.second.dying = [] {
            if (!std::exchange(once, true)) {
                reached->try_emplace(100, 700);
                EXPECT_EQ(reached->bucket_count(), slots) << "the array it takes has the slots it had, rounded no further";
                for (int k = 101; k < 140; ++k)
                    reached->try_emplace(k, k * 7);
            }
        };
    table.clear();
    EXPECT_EQ(table.size(), 40u);
    EXPECT_TRUE(whole(table));
    reached = nullptr;
}

// A destructor that throws, out of clear(), an erase or a copy assignment, and is caught: the entry is freed, the others
// stay, found and counted, or have died with the array the table left; and no walk is thought to be running.
namespace unordered_map_fault_test {

struct thrower {
    static inline std::vector<int> throwing; ///< the values whose death throws
    static inline std::vector<int> died;
    static inline void (*acting)(int) = nullptr;
    int number                        = 0;
    explicit thrower(int n)
        : number(n) {
        ++alive;
    }
    thrower(thrower const &other)
        : number(other.number) {
        ++alive;
    }
    ~thrower() noexcept(false) {
        --alive;
        died.push_back(number);
        if (acting)
            acting(number);
        for (auto &n : throwing)
            if (n == number) {
                n = -1;
                throw fault{};
            }
    }
};
inline int
number_of(thrower const &v) {
    return v.number;
}
using throwing_table             = table_of<ska::fibonacci_hash_policy, thrower>;
inline throwing_table *thrown_in = nullptr;

} // namespace unordered_map_fault_test

TEST(UnorderedMapContract, ADestructorThatThrowsOutOfTheTableLeavesItWhole) {
    using namespace unordered_map_fault_test;
    static_assert(!std::is_nothrow_destructible_v<std::pair<int, thrower>>);
    for (const int entries : {1, 2, 8, 20})
        for (int way = 0; way < 6; ++way)
            for (const int which : {0, entries / 2, entries - 1}) {
                const long blocks_before = blocks, alive_before = alive;
                {
                    throwing_table table, source;
                    fill(table, entries);
                    source.try_emplace(77, 77 * 7);
                    const auto slots = table.bucket_count();
                    thrower::died.clear();
                    thrower::throwing.assign(1, which * 7);
                    bool threw = false;
                    try {
                        switch (way) {
                            case 0:
                                table.clear();
                                break;
                            case 1:
                                table.erase(which);
                                break;
                            case 2:
                                table.erase(table.find(which));
                                break;
                            case 3:
                                table.erase(table.begin(), table.end());
                                break;
                            case 4:
                                table = source;
                                break;
                            case 5:
                                table.erase(table.find(which), std::next(typename throwing_table::const_iterator(table.find(which))));
                                break;
                        }
                    } catch (fault const &) {
                        threw = true;
                    }
                    EXPECT_TRUE(threw) << "way " << way;
                    EXPECT_TRUE(whole(table)) << "way " << way;
                    EXPECT_EQ(table.size() + thrower::died.size(), static_cast<std::size_t>(entries)) << "way " << way;
                    EXPECT_EQ(alive - alive_before, static_cast<long>(table.size() + source.size())) << "way " << way;
                    EXPECT_FALSE(table.contains(which)) << "way " << way;
                    EXPECT_EQ(table.bucket_count(), slots) << "way " << way;
                    for (int k = 200; k < 200 + static_cast<int>(slots); ++k) // enough to grow
                        table.try_emplace(k, k * 7);
                    EXPECT_TRUE(whole(table)) << "way " << way << ", after insertions";
                    table.clear();
                    EXPECT_EQ(table.size(), 0u);
                }
                EXPECT_EQ(blocks, blocks_before) << "way " << way << ", " << entries << " entries, value " << which;
                EXPECT_EQ(alive, alive_before) << "way " << way << ", " << entries << " entries, value " << which;
            }
    thrower::throwing.clear();
}

// The same while the table has left the array to clear() -- a destructor inserted, or ended the table --, or while a
// destructor's own clear() walks the array: every value of the array dies all the same, whichever throw -- the first one
// goes on --, and the array is freed.
TEST(UnorderedMapContract, ADestructorThatThrowsWhenTheTableHasLeftTheArrayLeavesNothingBehind) {
    using namespace unordered_map_fault_test;
    static int  acts, act_at;
    static bool ended;
    for (int what = 0; what < 4; ++what)            // insert, end the table, clear() again, clear() again after an insertion
        for (const int first : {0, 3, 7})           // the act: at the first death, midway, at the last but one
            for (const int second : {0, 1, 5, 8}) { // the throw: how many deaths later at the earliest, and every death after
                const long blocks_before = blocks, alive_before = alive;
                static int kind;
                {
                    auto *const table = new throwing_table;
                    thrown_in         = table;
                    fill(*table, 12);
                    thrower::died.clear();
                    thrower::throwing.clear();
                    acts   = 0;
                    act_at = first;
                    ended  = false;
                    kind   = what;
                    static int throw_from;
                    throw_from      = first + second;
                    thrower::acting = [](int number) {
                        const int turn = acts++;
                        if (turn == act_at) {
                            if (kind == 0 || kind == 3)
                                thrown_in->try_emplace(100, 700);
                            if (kind == 1) { // the table's own destruction must not throw: this destructor alone does
                                delete std::exchange(thrown_in, nullptr);
                                ended = true;
                            }
                            if (kind >= 2)
                                try {
                                    thrown_in->clear();
                                } catch (fault const &) {
                                }
                        }
                        if (turn >= throw_from && (kind != 1 || turn == act_at) && number != 700)
                            throw fault{};
                    };
                    bool threw = false;
                    try {
                        table->clear();
                    } catch (fault const &) {
                        threw = true;
                    }
                    thrower::acting = nullptr;
                    if (kind == 1) {
                        EXPECT_TRUE(ended);
                        EXPECT_EQ(threw, second == 0);
                    } else {
                        EXPECT_TRUE(whole(*table)) << "act " << what << " at " << first << ", throws from " << throw_from;
                        EXPECT_EQ(alive - alive_before, static_cast<long>(table->size()))
                            << "act " << what << " at " << first << ", throws from " << throw_from;
                        if (kind == 0) {
                            EXPECT_EQ(threw, throw_from < 12);
                            EXPECT_EQ(thrower::died.size(), 12u) << "a value of the array the table left did not die";
                            EXPECT_TRUE(table->contains(100));
                        }
                        for (int k = 200; k < 260; ++k)
                            table->try_emplace(k, k * 7);
                        EXPECT_TRUE(whole(*table))
                            << "act " << what << " at " << first << ", throws from " << throw_from << ", after insertions";
                        delete table;
                    }
                }
                EXPECT_EQ(blocks, blocks_before) << "act " << what << " at " << first << ", throws from " << first + second;
                EXPECT_EQ(alive, alive_before) << "act " << what << " at " << first << ", throws from " << first + second;
                if (::testing::Test::HasFailure())
                    return;
            }
    thrown_in = nullptr;
}

// ---------------------------------------------------------------------------
// What an insertion asks of the hash and of the comparison (Huly QB-1284)
// ---------------------------------------------------------------------------
namespace unordered_map_asked_test {

inline long hashed = 0, compared = 0;
struct one_slot_hash { ///< every key in one slot: each entry of the table is compared with a key searched for
    std::size_t
    operator()(int) const noexcept {
        ++hashed;
        return 0;
    }
};
struct counting_equal {
    bool
    operator()(int a, int b) const noexcept {
        ++compared;
        return a == b;
    }
};
using asked_map = qb::unordered_map<int, std::string, one_slot_hash, counting_equal>;
} // namespace unordered_map_asked_test

// A copy assignment makes room for the source's entries once, under the source's factor: each of them is hashed once, for
// its insertion, and none again for a growth on the way.
TEST(UnorderedMapContract, ACopyAssignmentMakesRoomOnceUnderTheSourcesFactor) {
    using namespace unordered_map_asked_test;
    asked_map source;
    source.max_load_factor(0.5f);
    for (int k = 0; k < 20; ++k)
        source.try_emplace(k, "value");
    for (const std::size_t room : {0, 20, 40, 100}) {
        asked_map table;
        table.reserve(room); // under a factor of 1
        hashed = 0;
        table  = source;
        EXPECT_EQ(table.size(), 20u);
        EXPECT_GE(table.bucket_count(), 40u) << room;
        EXPECT_EQ(hashed, 20) << "a table with room for " << room;
    }
}

namespace unordered_map_asked_test {

struct counts_what_it_destroys {
    long destroyed = 0;
    template <typename U>
    void
    destroy(U *p) {
        ++destroyed;
        p->~U();
    }
};
/// An allocator that counts in itself what it destroys, by a base's destroy(): the table's own is the one that knows.
template <typename T>
struct counting_in_itself : counts_what_it_destroys {
    using value_type     = T;
    counting_in_itself() = default;
    template <typename U>
    counting_in_itself(counting_in_itself<U> const &other) noexcept
        : counts_what_it_destroys(other) {}
    T *
    allocate(std::size_t n) {
        return std::allocator<T>{}.allocate(n);
    }
    void
    deallocate(T *p, std::size_t n) noexcept {
        std::allocator<T>{}.deallocate(p, n);
    }
    friend bool
    operator==(counting_in_itself const &, counting_in_itself const &) noexcept {
        return true;
    }
    friend bool
    operator!=(counting_in_itself const &, counting_in_itself const &) noexcept {
        return false;
    }
};
template <typename Mapped>
using counted_map = qb::unordered_map<int, Mapped, std::hash<int>, std::equal_to<int>, counting_in_itself<std::pair<int, Mapped>>>;

struct may_throw_as_it_dies {
    ~may_throw_as_it_dies() noexcept(false) {}
};

template <typename Mapped>
void
the_tables_allocator_destroys() {
    counted_map<Mapped> table, other;
    long                destroyed = 0;
    const auto          fill      = [](auto &map) {
        for (int k = 0; k < 20; ++k)
            map.try_emplace(k);
    };
    const auto seen = [&] {
        return table.get_allocator().destroyed;
    };
    fill(table);
    table.erase(3);
    table.erase(table.find(4));
    EXPECT_EQ(seen(), destroyed += 2);
    table.erase(table.begin(), table.end());
    EXPECT_EQ(seen(), destroyed += 18);
    fill(table);
    table.clear();
    EXPECT_EQ(seen(), destroyed += 20);
    fill(table);
    table = other;
    EXPECT_EQ(seen(), destroyed += 20);
}
} // namespace unordered_map_asked_test

// A key is searched for once, before the table grows, and try_emplace() hashes it once, a growth included. Seen from the
// two function objects: a hash of each entry the table moves is what a growth adds.
TEST(UnorderedMapContract, AnInsertionSearchesForItsKeyOnceEvenWhenTheTableGrows) {
    using namespace unordered_map_asked_test;
    for (const bool grows : {false, true})
        for (int way = 0; way < 3; ++way) {
            asked_map table;
            if (!grows)
                table.reserve(64);
            for (int k = 0; k < 40; ++k) {
                const auto slots = table.bucket_count();
                hashed = compared = 0;
                switch (way) {
                    case 0:
                        table.try_emplace(k, "value");
                        break;
                    case 1:
                        table.emplace(k, "value");
                        break;
                    case 2:
                        table[k] = "value";
                        break;
                }
                const bool grew = table.bucket_count() != slots;
                EXPECT_TRUE(grows || !grew);
                EXPECT_EQ(compared, k) << "way " << way << ", entry " << k;
                EXPECT_EQ(hashed, !grew ? 1 : way == 0 ? 1 + k : 2 + k) << "way " << way << ", entry " << k;
            }
        }
}

TEST(UnorderedMapContract, TheTablesOwnAllocatorDestroysTheValuesItHolds) {
    using namespace unordered_map_asked_test;
    the_tables_allocator_destroys<std::shared_ptr<int>>(); // let go one at a time
    the_tables_allocator_destroys<may_throw_as_it_dies>(); // its entry freed whatever it throws
    the_tables_allocator_destroys<std::string>();          // destroyed where they are
    the_tables_allocator_destroys<int>();
}

// rehash() of fewer slots than the entries need under the factor takes the slots they need; from a destructor during
// clear(), those of the entries still to die: asked for no more than it has, the table does not part with them.
TEST(UnorderedMapContract, ARehashNeverLeavesFewerSlotsThanTheEntriesNeed) {
    for (const float factor : {1.0f, 0.5f, 2.0f}) {
        qb::unordered_map<int, std::string> table;
        table.max_load_factor(factor);
        for (int k = 0; k < 100; ++k)
            table.try_emplace(k, "value");
        for (const std::size_t asked : {0, 1, 10, 49}) {
            table.rehash(4096);
            table.rehash(asked);
            EXPECT_GE(static_cast<float>(table.bucket_count()) * factor, 100.0f) << asked << " slots asked for, factor " << factor;
            EXPECT_LE(table.bucket_count(), 256u) << asked << " slots asked for, factor " << factor;
        }
    }
    struct asking {
        qb::unordered_map<int, asking> *table = nullptr;
        std::size_t                    *found = nullptr;
        asking()                              = default;
        asking(qb::unordered_map<int, asking> *t, std::size_t *f)
            : table(t)
            , found(f) {}
        ~asking() {
            if (!table)
                return;
            const std::size_t others = table->size();
            if (others > 4) // five entries need the eight slots still
                table->rehash(1);
            *found += table->size() == others;
        }
    };
    qb::unordered_map<int, asking> table;
    std::size_t                    found = 0;
    table.reserve(8);
    for (int k = 0; k < 8; ++k)
        table.try_emplace(k, &table, &found);
    ASSERT_EQ(table.bucket_count(), 8u);
    table.clear();
    EXPECT_EQ(found, 8u) << "a rehash() that changes nothing parted the table from the entries still to die";
    EXPECT_EQ(table.bucket_count(), 8u);
}

// The array a table takes when it parts with the one a clear() walks has the slots of that one, and more when the factor,
// lowered since, asks for more: an insertion there keeps under the factor, as any other.
TEST(UnorderedMapContract, AnInsertionThatPartsTheTableKeepsUnderTheFactor) {
    struct lowering {
        qb::unordered_map<int, lowering> *table = nullptr;
        lowering()                              = default;
        explicit lowering(qb::unordered_map<int, lowering> *t)
            : table(t) {}
        ~lowering() {
            if (table && table->size() == 5) {
                table->max_load_factor(0.01f);
                table->try_emplace(100);
                EXPECT_EQ(table->size(), 1u);
                EXPECT_GE(static_cast<float>(table->bucket_count()) * 0.01f, 1.0f);
            }
        }
    };
    qb::unordered_map<int, lowering> table;
    for (int k = 0; k < 8; ++k)
        table.try_emplace(k, &table);
    table.clear();
    EXPECT_EQ(table.size(), 1u);
    EXPECT_TRUE(table.contains(100));
    EXPECT_EQ(table.max_load_factor(), 0.01f);

    for (const float lowered : {0.3f, 0.01f, 0.001f}) { // any other: under a factor lowered since the array was taken
        qb::unordered_map<int, int> plain;
        for (int k = 0; k < 3; ++k)
            plain.try_emplace(k, k);
        plain.max_load_factor(lowered);
        for (int k = 3; k < 30; ++k) {
            plain.try_emplace(k, k);
            EXPECT_LE(static_cast<double>(plain.size()), static_cast<double>(plain.bucket_count()) * static_cast<double>(lowered)) << k;
        }
    }
}

// ---------------------------------------------------------------------------
// What a value's destructor finds, and may do, whichever way it leaves (Huly QB-1284)
// ---------------------------------------------------------------------------
//
// size() is what a walk visits and what find() finds, at every death. The model holds the keys the table should have at
// that moment; one death, the first, the middle or the last, acts on the table.
namespace unordered_map_leaving_test {

/// Eight keys a slot: chains in the node table, entries past their own slot in the flat one.
struct by_eight {
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 8);
    }
};

inline long               alive = 0;
inline std::map<int, int> died;  ///< the deaths of each object, by its number
inline std::vector<int>   order; ///< the objects, in the order they died
inline void (*at_death)(int number) = nullptr;

struct object {
    int number;
    explicit object(int n)
        : number(n) {
        ++alive;
    }
    object(object const &)            = delete;
    object &operator=(object const &) = delete;
    ~object() {
        --alive;
        ++died[number];
        order.push_back(number);
        if (at_death)
            at_death(number);
    }
};
using owner = std::shared_ptr<object>;

struct node_table {
    template <typename Hash>
    using map                        = qb::unordered_map<int, owner, Hash>;
    static constexpr bool one_by_one = true; ///< clear() takes the entries out one at a time
};
struct flat_table {
    template <typename Hash>
    using map                        = qb::unordered_flat_map<int, owner, Hash>;
    static constexpr bool one_by_one = false; ///< all at once
};

enum class leaving {
    clear,
    end,
    copy_assignment,
    move_assignment,
    erase_key,
    erase_at,
    range_all,
    range_tail,
    range_head,
    range_middle,
    range_one,
    range_none
};
enum class act {
    look,
    erase_other,
    insert_one,
    insert_and_erase,
    insert_its_key,
    insert_many,
    clear,
    swap_out,
    move_out,
    move_in,
    copy_in,
    reserve,
    give_back
};

constexpr int another = 20000; ///< an object put under the key k by a destructor has the number k + another

template <typename Tables, typename Hash>
struct scene {
    using map                         = typename Tables::template map<Hash>;
    static inline map          *table = nullptr;
    static inline std::set<int> there; ///< the keys the table holds now
    static inline act           what  = act::look;
    static inline int           until = 0; ///< deaths before the one that acts
    static inline std::string   wrong;     ///< the first thing that was not as the model says

    static void
    check(bool ok, char const *text) {
        if (!ok && wrong.empty())
            wrong = text;
    }
    static void
    put(map &t, int key, int number) {
        t.try_emplace(key, std::make_shared<object>(number));
    }
    static void
    compare() {
        std::set<int> walked;
        for (auto const &entry : *table) {
            check(entry.second != nullptr && entry.second->number % another == entry.first, "an entry has not its key's value");
            check(walked.insert(entry.first).second, "a walk visits a key twice");
            if (walked.size() > there.size() + 1)
                break;
        }
        check(table->size() == there.size(), "size() is not what the table should hold");
        check(walked == there, "a walk does not visit what the table should hold");
        for (const int key : there)
            check(table->find(key) != table->end(), "a key the table should hold is not found");
    }
    static void
    death(int number) {
        const int key = number % another;
        if (there.count(key) && !(number < another && died.count(key + another))) {
            if (Tables::one_by_one)
                there.erase(key);
            else
                there.clear();
        }
        compare();
        if (!there.count(key))
            check(table->find(key) == table->end(), "a value's destructor finds its own entry");
        if (until-- == 0)
            acts(key);
    }
    static void
    acts(int key) {
        const auto emptied = [] {
            if (!Tables::one_by_one)
                there.clear(); // else each death takes its own key out
        };
        switch (what) {
            case act::look:
                break;
            case act::erase_other:
                if (!there.empty()) {
                    const int other = *there.rbegin();
                    there.erase(other);
                    check(table->erase(other) == 1, "erase() did not answer 1 for a key the table holds");
                }
                break;
            case act::insert_one:
                put(*table, 9000, 9000);
                there.insert(9000);
                break;
            case act::insert_and_erase:
                put(*table, 9000, 9000);
                table->erase(9000);
                break;
            case act::insert_its_key:
                put(*table, key, key + another);
                there.insert(key);
                break;
            case act::insert_many:
                for (int k = 9000; k < 9100; ++k) {
                    put(*table, k, k);
                    there.insert(k);
                }
                break;
            case act::clear:
                emptied();
                table->clear();
                check(there.empty(), "clear() let an entry stay");
                break;
            case act::swap_out: {
                map other;
                there.clear();
                table->swap(other);
                break;
            }
            case act::move_out: {
                there.clear();
                map other(std::move(*table));
                break;
            }
            case act::move_in:
            case act::copy_in: {
                map three;
                for (int k = 9200; k < 9203; ++k)
                    put(three, k, k);
                emptied();
                if (what == act::move_in)
                    *table = std::move(three);
                else
                    *table = three;
                there = {9200, 9201, 9202};
                break;
            }
            case act::reserve:
                table->reserve(500);
                break;
            case act::give_back:
                table->rehash(0);
                break;
        }
        compare();
    }

    /// A table of `entries`, `how` its values leave, the act taken by the death `at`.
    static void
    play(leaving how, act w, int entries, int at) {
        died.clear();
        order.clear();
        wrong.clear();
        there.clear();
        const long alive_before = alive;
        {
            auto held = std::make_unique<map>();
            map  source;
            table = held.get();
            for (int k = 0; k < entries; ++k)
                put(*table, k, k);
            for (int k = 9500; k < 9505; ++k)
                put(source, k, k);
            std::vector<int> walked;
            for (auto const &entry : *table)
                walked.push_back(entry.first);
            int from = 0, to = entries; // the range, in the order of the walk
            switch (how) {
                case leaving::erase_key:
                case leaving::erase_at:
                case leaving::range_one:
                    from = entries / 2, to = from + 1;
                    break;
                case leaving::range_tail:
                    from = entries / 3;
                    break;
                case leaving::range_head:
                    to = entries - entries / 3;
                    break;
                case leaving::range_middle:
                    from = entries / 4, to = entries - entries / 4;
                    break;
                case leaving::range_none:
                    from = to = entries / 2;
                    break;
                default:
                    break;
            }
            const std::vector<int> leaves(walked.begin() + from, walked.begin() + to);
            const auto             slots = table->bucket_count();
            there.insert(walked.begin(), walked.end());
            const bool range   = how >= leaving::range_all;
            const bool at_once = how == leaving::erase_key || how == leaving::erase_at || range || !Tables::one_by_one;
            if (at_once)
                for (const int key : leaves)
                    there.erase(key);
            what                            = w;
            until                           = at < 0 ? static_cast<int>(leaves.size()) - 1 : at;
            at_death                        = &scene::death;
            typename map::iterator next     = table->end();
            const auto             position = [&](auto returned) { // read when no destructor changed the table: it is valid only then
                if (w == act::look)
                    next = returned;
            };
            switch (how) {
                case leaving::clear:
                    table->clear();
                    break;
                case leaving::end:
                    held.reset();
                    break;
                case leaving::copy_assignment:
                    *table = source;
                    break;
                case leaving::move_assignment:
                    *table = std::move(source);
                    break;
                case leaving::erase_key:
                    check(table->erase(leaves[0]) == 1, "erase() did not answer 1");
                    break;
                case leaving::erase_at:
                    position(table->erase(table->find(leaves[0])));
                    break;
                default:
                    position(table->erase(std::next(table->begin(), from), std::next(table->begin(), to)));
                    break;
            }
            if (how == leaving::end) {
                there.clear();
            } else {
                if (how == leaving::copy_assignment || how == leaving::move_assignment)
                    there = {9500, 9501, 9502, 9503, 9504};
                compare();
                if (w == act::look && (range || how == leaving::erase_at))
                    check(to == entries ? next == table->end() : next != table->end() && next->first == walked[static_cast<std::size_t>(to)],
                          "the position returned is not the next entry's");
                const bool keeps_slots = w == act::look || (w == act::insert_and_erase && !Tables::one_by_one); // the larger of two arrays
                if (keeps_slots && how != leaving::copy_assignment && how != leaving::move_assignment)
                    check(table->bucket_count() == slots, "the slots are not the ones the table had");
                for (int k = 9600; k < 9700; ++k) {
                    put(*table, k, k);
                    there.insert(k);
                }
                compare();
            }
            for (const int key : leaves)
                check(died[key] == 1, "a value that leaves did not die once");
            if (w == act::look)
                check(order == leaves, "the values did not die in the order of a walk");
            at_death = nullptr;
        }
        for (auto const &[number, times] : died)
            check(times == 1, "a value died twice");
        check(alive == alive_before, "a value was never destroyed");
        EXPECT_EQ(wrong, "") << "leaving " << static_cast<int>(how) << ", act " << static_cast<int>(w) << " at the death " << at << ", "
                             << entries << " entries";
    }

    static void
    play_all(std::initializer_list<leaving> ways, std::initializer_list<act> acts_taken) {
        for (const leaving how : ways)
            for (const act w : acts_taken)
                for (const int entries : {1, 2, 5, 16, 200})
                    for (const int at : {0, 1, entries / 3, -1}) {
                        play(how, w, entries, at);
                        if (::testing::Test::HasFailure())
                            return;
                    }
    }
};
constexpr std::initializer_list<act> all_acts = {act::look,           act::erase_other, act::insert_one, act::insert_and_erase,
                                                 act::insert_its_key, act::insert_many, act::clear,      act::swap_out,
                                                 act::move_out,       act::move_in,     act::copy_in,    act::reserve,
                                                 act::give_back};

template <typename Hash>
class TableLeaving : public ::testing::Test {};
using hashes = ::testing::Types<std::hash<int>, by_eight>;

} // namespace unordered_map_leaving_test

using unordered_map_leaving_test::TableLeaving;
TYPED_TEST_SUITE(TableLeaving, unordered_map_leaving_test::hashes);

TYPED_TEST(TableLeaving, ARangeLeavesTheNodeTableBeforeItsFirstValueDies) {
    using namespace unordered_map_leaving_test;
    scene<node_table, TypeParam>::play_all(
        {leaving::range_all, leaving::range_tail, leaving::range_head, leaving::range_middle, leaving::range_one, leaving::range_none},
        all_acts);
}

TYPED_TEST(TableLeaving, AnErasedValueFindsTheNodeTableWithoutIt) {
    using namespace unordered_map_leaving_test;
    scene<node_table, TypeParam>::play_all({leaving::erase_key, leaving::erase_at}, all_acts);
}

namespace unordered_map_leaving_test {
/// Throws its number when it dies, if it is a multiple of seven.
struct numbered {
    static inline std::vector<int> died, thrown;
    static inline void (*acting)() = nullptr; ///< taken by the first death
    int number;
    explicit numbered(int n)
        : number(n) {}
    numbered(numbered const &) = default;
    ~numbered() noexcept(false) {
        died.push_back(number);
        if (died.size() == 1 && acting) {
            acting();
            return;
        }
        if (number % 7 == 0) {
            thrown.push_back(number);
            throw int(number);
        }
    }
};
using numbered_map                  = qb::unordered_map<int, numbered, by_eight>;
inline numbered_map *numbered_table = nullptr;
} // namespace unordered_map_leaving_test

// Three destructors throw: every value dies, and the FIRST exception goes on -- out of a range erase, and out of a clear()
// whose array the table has left, where no entry can stay.
TEST(UnorderedMapContract, OfTheDestructorsThatThrowTheFirstOneIsHeard) {
    using namespace unordered_map_leaving_test;
    for (const bool range : {true, false}) {
        numbered_map table;
        numbered_table = &table;
        for (int k = 1; k <= 24; ++k)
            table.try_emplace(k, k);
        numbered::died.clear();
        numbered::thrown.clear();
        numbered::acting = range ? nullptr : +[] {
            numbered_table->try_emplace(100, 100);
        };
        int heard        = -1;
        try {
            if (range)
                table.erase(table.begin(), table.end());
            else
                table.clear();
        } catch (int number) {
            heard = number;
        }
        numbered::acting = nullptr;
        ASSERT_GE(numbered::thrown.size(), 2u);
        EXPECT_EQ(heard, numbered::thrown.front());
        EXPECT_EQ(numbered::died.size(), 24u);
        EXPECT_EQ(table.size(), range ? 0u : 1u);
    }
}

TYPED_TEST(TableLeaving, AFlatTableIsEmptyAndWholeWhileTheValuesItLetsGoDie) {
    using namespace unordered_map_leaving_test;
    scene<flat_table, TypeParam>::play_all(
        {leaving::clear, leaving::end, leaving::copy_assignment, leaving::move_assignment, leaving::range_all}, all_acts);
}

TYPED_TEST(TableLeaving, AnErasedValueFindsTheFlatTableWithoutIt) {
    using namespace unordered_map_leaving_test;
    scene<flat_table, TypeParam>::play_all({leaving::erase_key, leaving::erase_at}, all_acts);
}

// The range is slots: a destructor may read the table there, it must not change it.
TYPED_TEST(TableLeaving, ThePartOfAFlatTableARangeEraseTakesIsReadWithoutIt) {
    using namespace unordered_map_leaving_test;
    scene<flat_table, TypeParam>::play_all(
        {leaving::range_tail, leaving::range_head, leaving::range_middle, leaving::range_one, leaving::range_none}, {act::look});
}

// ---------------------------------------------------------------------------
// The flat table: the moves a death costs, a destructor that throws, a value that dies quietly (Huly QB-1284)
// ---------------------------------------------------------------------------
namespace unordered_map_flat_test {

/// Every key in one slot: an entry erased is followed by the others, each moved back one slot.
struct one_slot {
    std::size_t
    operator()(int) const noexcept {
        return 0;
    }
};

inline long moves = 0, deaths = 0;
/// Dies quietly: it has no destructor.
struct moved_quietly {
    int number = 0;
    explicit moved_quietly(int n)
        : number(n) {}
    moved_quietly(moved_quietly &&other) noexcept
        : number(other.number) {
        ++moves;
    }
    moved_quietly &
    operator=(moved_quietly &&other) noexcept {
        number = other.number;
        ++moves;
        return *this;
    }
};
/// Has a destructor, and a move that throws or not.
template <bool Nothrow>
struct moved_and_dies {
    int number = 0;
    explicit moved_and_dies(int n)
        : number(n) {}
    moved_and_dies(moved_and_dies &&other) noexcept(Nothrow)
        : number(std::exchange(other.number, -1)) {
        ++moves;
    }
    moved_and_dies &
    operator=(moved_and_dies &&other) noexcept(Nothrow) {
        number = std::exchange(other.number, -1);
        ++moves;
        return *this;
    }
    ~moved_and_dies() {
        deaths += number >= 0;
    }
};
template <typename Value>
using map_of = qb::unordered_flat_map<int, Value, one_slot>;

struct counts {
    long moves, deaths;
    bool
    operator==(counts const &other) const {
        return moves == other.moves && deaths == other.deaths;
    }
    friend std::ostream &
    operator<<(std::ostream &out, counts const &c) {
        return out << c.moves << " moves, " << c.deaths << " deaths";
    }
};

/// What `leave` costs a table of five entries that stand one behind the other.
template <typename Value, typename Leave>
counts
cost_of(int entries, Leave &&leave) {
    map_of<Value> table;
    for (int k = 0; k < entries; ++k)
        table.try_emplace(k, k);
    moves = deaths = 0;
    leave(table);
    const counts seen = {moves, deaths};
    for (auto const &entry : table)
        EXPECT_EQ(entry.second.number, entry.first);
    return seen;
}

inline long             alive = 0;
inline std::vector<int> throwing, died;
inline void (*acting)(int) = nullptr;
struct fault {};
struct thrower {
    int number;
    explicit thrower(int n)
        : number(n) {
        ++alive;
    }
    thrower(thrower const &other)
        : number(other.number) {
        ++alive;
    }
    thrower(thrower &&other) noexcept
        : number(std::exchange(other.number, -1)) {
        ++alive;
    }
    thrower &
    operator=(thrower &&other) noexcept {
        number = std::exchange(other.number, -1);
        return *this;
    }
    ~thrower() noexcept(false) {
        --alive;
        if (number < 0)
            return;
        died.push_back(number);
        if (acting)
            acting(number);
        if (std::find(throwing.begin(), throwing.end(), number) != throwing.end())
            throw fault{};
    }
};
struct by_four {
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 4);
    }
};
using throwing_map             = qb::unordered_flat_map<int, thrower, by_four>;
inline throwing_map *thrown_in = nullptr;

inline void
expect_whole(throwing_map const &table) {
    std::size_t walked = 0;
    for (auto const &entry : table) {
        ++walked;
        EXPECT_EQ(entry.second.number, entry.first);
        EXPECT_TRUE(table.contains(entry.first)) << entry.first;
    }
    EXPECT_EQ(walked, table.size());
}

template <typename T>
struct another_allocator : std::allocator<T> {
    another_allocator() = default;
    template <typename U>
    another_allocator(another_allocator<U> const &) noexcept {}
    template <typename U>
    struct rebind {
        using other = another_allocator<U>;
    };
};
} // namespace unordered_map_flat_test

// The one more move is paid where the value's destructor may run code of the program's and its type moves without
// throwing; clear() moves none.
TEST(UnorderedMapContract, TheFlatTableMovesAValueOutToDieOnlyWhereItsDestructorMayReachTheTable) {
    using namespace unordered_map_flat_test;
    const auto first = [](auto &table) {
        table.erase(0);
    };
    const auto last = [](auto &table) {
        table.erase(4);
    };
    const auto position = [](auto &table) {
        table.erase(table.find(1));
    };
    const auto all = [](auto &table) {
        table.clear();
    };
    const auto range = [](auto &table) {
        table.erase(table.begin(), std::next(table.begin(), 2));
    };
    using rule   = moved_and_dies<true>;
    using throws = moved_and_dies<false>;
    EXPECT_EQ((cost_of<moved_quietly>(5, first)), (counts{4, 0}));
    EXPECT_EQ((cost_of<rule>(5, first)), (counts{4 + 1, 1}));
    EXPECT_EQ((cost_of<throws>(5, first)), (counts{4, 1}));
    EXPECT_EQ((cost_of<moved_quietly>(5, last)), (counts{0, 0}));
    EXPECT_EQ((cost_of<rule>(5, last)), (counts{0 + 1, 1}));
    EXPECT_EQ((cost_of<throws>(5, last)), (counts{0, 1}));
    EXPECT_EQ((cost_of<moved_quietly>(5, position)), (counts{3, 0}));
    EXPECT_EQ((cost_of<rule>(5, position)), (counts{3 + 1, 1}));
    EXPECT_EQ((cost_of<moved_quietly>(5, range)), (counts{3, 0}));
    EXPECT_EQ((cost_of<rule>(5, range)), (counts{3 * 3, 2}));
    EXPECT_EQ((cost_of<throws>(5, range)), (counts{3, 2}));
    EXPECT_EQ((cost_of<moved_quietly>(5, all)), (counts{0, 0}));
    EXPECT_EQ((cost_of<rule>(5, all)), (counts{0, 5}));
    EXPECT_EQ((cost_of<throws>(5, all)), (counts{0, 5}));
    EXPECT_EQ((cost_of<moved_quietly>(1, all)), (counts{0, 0}));
    EXPECT_EQ((cost_of<rule>(1, all)), (counts{0, 1}));
    EXPECT_EQ((cost_of<throws>(1, all)), (counts{0, 1}));
}

TEST(UnorderedMapContract, OnlyAValueKnownToRunNobodysCodeDiesQuietly) {
    using qb::detail::dies_quietly_v;
    static_assert(dies_quietly_v<int> && dies_quietly_v<void *> && dies_quietly_v<std::string_view>);
    static_assert(dies_quietly_v<std::string> && dies_quietly_v<const std::string>);
    static_assert(dies_quietly_v<std::pair<const std::string, std::string>> && dies_quietly_v<std::pair<int, std::pair<int, std::string>>>);
    static_assert(!dies_quietly_v<std::shared_ptr<int>> && !dies_quietly_v<std::unique_ptr<int>> && !dies_quietly_v<std::vector<int>>);
    static_assert(!dies_quietly_v<std::pair<int, std::shared_ptr<int>>> && !dies_quietly_v<std::pair<std::shared_ptr<int>, std::string>>);
    static_assert(!dies_quietly_v<std::basic_string<char, std::char_traits<char>, unordered_map_flat_test::another_allocator<char>>>);
    struct named : std::string {};
    static_assert(!dies_quietly_v<named>);
    // and what dies quietly dies all the same: texts too long to stand in the string itself, for the leak check
    const auto text = [](int k) {
        return std::string(64, 'x') + std::to_string(k);
    };
    const auto each = [&](auto table) {
        const auto fill = [&](auto &t) {
            for (int k = 0; k < 40; ++k)
                t.try_emplace(k, text(k));
        };
        fill(table);
        table.erase(3);
        table.erase(table.find(4));
        table.erase(std::next(table.begin(), 2), std::next(table.begin(), 9));
        EXPECT_EQ(table.size(), 31u);
        for (auto const &entry : table)
            EXPECT_EQ(entry.second, text(entry.first));
        table.clear();
        EXPECT_TRUE(table.empty());
        fill(table);
        table.erase(table.begin(), table.end());
        EXPECT_TRUE(table.empty());
        fill(table);
        auto other = table;
        table      = other;
        table      = std::move(other);
        EXPECT_EQ(table.size(), 40u);
    };
    each(qb::unordered_flat_map<int, std::string>{});
    each(qb::unordered_map<int, std::string>{});
}

// A destructor that throws out of an erase or a clear() leaves a table that finds what it holds: clear() leaves the values
// it had not reached, one taken by a destructor's insertion keeps that, and those not reached die.
TEST(UnorderedMapContract, ADestructorThatThrowsOutOfTheFlatTableLeavesItWhole) {
    using namespace unordered_map_flat_test;
    for (const int entries : {1, 2, 9, 24})
        for (const int which : {0, entries / 2, entries - 1})
            for (int way = 0; way < 6; ++way)
                for (const bool inserts : {false, true}) {
                    if (inserts && way != 0)
                        continue;
                    SCOPED_TRACE(::testing::Message()
                                 << entries << " entries, " << which << " throws, way " << way << (inserts ? ", inserts" : ""));
                    {
                        throwing_map table, source;
                        for (int k = 0; k < entries; ++k)
                            table.try_emplace(k, k);
                        source.try_emplace(77, 77);
                        thrown_in        = &table;
                        const auto slots = table.bucket_count();
                        throwing.assign(1, which);
                        if (inserts)
                            throwing.push_back(entries - 1); // a second one: the first goes on
                        died.clear();
                        acting     = !inserts ? nullptr : +[](int number) {
                            if (number < 100 && !thrown_in->contains(100))
                                thrown_in->try_emplace(100, 100);
                        };
                        bool threw = false;
                        try {
                            switch (way) {
                                case 0:
                                    table.clear();
                                    break;
                                case 1:
                                    table.erase(which);
                                    break;
                                case 2:
                                    table.erase(table.find(which));
                                    break;
                                case 3:
                                    table.erase(table.begin(), table.end());
                                    break;
                                case 4:
                                    table = source;
                                    break;
                                case 5:
                                    table.erase(table.find(which), std::next(table.find(which)));
                                    break;
                            }
                        } catch (fault const &) {
                            threw = true;
                        }
                        acting = nullptr;
                        throwing.clear();
                        EXPECT_TRUE(threw);
                        expect_whole(table);
                        EXPECT_FALSE(table.contains(which));
                        EXPECT_EQ(alive, static_cast<long>(table.size() + source.size()));
                        if (inserts) {
                            EXPECT_EQ(table.size(), 1u);
                            EXPECT_EQ(died.size(), static_cast<std::size_t>(entries));
                        } else {
                            EXPECT_EQ(table.size() + died.size(), static_cast<std::size_t>(entries));
                            EXPECT_EQ(table.bucket_count(), slots);
                        }
                        for (int k = 200; k < 260; ++k)
                            table.try_emplace(k, k);
                        expect_whole(table);
                        table.clear();
                        EXPECT_TRUE(table.empty());
                        table.try_emplace(1, 1);
                        expect_whole(table);
                    }
                    EXPECT_EQ(alive, 0);
                    if (::testing::Test::HasFailure())
                        return;
                }
}

// ---------------------------------------------------------------------------
// A value with a destructor and no move constructor (Huly QB-1284): what moves it copies it
// ---------------------------------------------------------------------------
namespace unordered_map_copied_test {

/// The most common shape there is: a destructor that reaches the table, and nothing said of a move. Moved, it is copied,
/// and the one left behind is a whole value whose destructor runs too.
struct registered {
    using table_type = qb::unordered_flat_map<int, registered>;
    table_type *table;
    int         key;
    ~registered() {
        if (at_death)
            at_death(*this);
    }
    static inline std::function<void(registered const &)> at_death;
};
static_assert(std::is_nothrow_move_constructible_v<std::pair<int, registered>>);

inline void
fill(registered::table_type &table, int entries) {
    table.reserve(64);
    for (int k = 0; k < entries; ++k)
        table.try_emplace(k, registered{&table, k});
}
} // namespace unordered_map_copied_test

// clear(), the erase of all, an assignment and the end, of a table that holds one value or two: the first destructor finds
// it empty, whatever the type's move leaves behind, and what it inserts there is what the second one finds.
TEST(UnorderedMapContract, AValueThatMovesByACopyFindsTheFlatTableEmpty) {
    using namespace unordered_map_copied_test;
    using table_type = registered::table_type;
    enum way { by_clear, by_range, by_copy_assignment, by_move_assignment, by_its_end };
    for (const int entries : {1, 2})
        for (const way how : {by_clear, by_range, by_copy_assignment, by_move_assignment, by_its_end}) {
            SCOPED_TRACE(::testing::Message() << entries << " entries, way " << how);
            auto       table = std::make_unique<table_type>();
            table_type other;
            fill(*table, entries);
            const auto slots     = table->bucket_count();
            int        deaths    = 0;
            registered::at_death = [&](registered const &v) {
                if (v.key == 100) // the one inserted below
                    return;
                EXPECT_EQ(v.table->size(), static_cast<std::size_t>(deaths));
                EXPECT_EQ(std::distance(v.table->begin(), v.table->end()), deaths);
                EXPECT_FALSE(v.table->contains(v.key));
                if (deaths++ == 0)
                    v.table->try_emplace(100, registered{nullptr, 100});
                EXPECT_TRUE(v.table->contains(100));
            };
            switch (how) {
                case by_clear:
                    table->clear();
                    break;
                case by_range:
                    table->erase(table->begin(), table->end());
                    break;
                case by_copy_assignment:
                    *table = other;
                    break;
                case by_move_assignment:
                    *table = std::move(other);
                    break;
                case by_its_end:
                    delete table.release(); // the pointer is null while the table ends
                    break;
            }
            registered::at_death = nullptr;
            EXPECT_EQ(deaths, entries);
            if (how == by_clear || how == by_range) {
                EXPECT_EQ(table->size(), 1u);
                EXPECT_TRUE(table->contains(100));
                EXPECT_LE(table->bucket_count(), slots);
            } else if (table) {
                EXPECT_TRUE(table->empty());
            }
        }
}

// erase() destroys the one left in the slot first, the table still holding it, then the one moved out. Neither changes the
// table; both may search it and walk it: every other entry is found, and every entry walked reads as it was put in.
TEST(UnorderedMapContract, AValueThatMovesByACopyMaySearchTheFlatTableAsItIsErased) {
    using namespace unordered_map_copied_test;
    registered::table_type table;
    for (int k = 0; k < 200; ++k)
        table.try_emplace(k, registered{&table, k});
    std::set<int> held;
    for (int k = 0; k < 200; ++k)
        held.insert(k);
    int deaths           = 0;
    registered::at_death = [&](registered const &v) {
        ++deaths;
        std::set<int> walked;
        for (auto const &entry : table) {
            EXPECT_EQ(entry.second.key, entry.first);
            EXPECT_EQ(entry.second.table, &table);
            walked.insert(entry.first);
        }
        for (int k : held) {
            EXPECT_TRUE(table.contains(k)) << k << " as " << v.key << " dies";
            EXPECT_EQ(walked.count(k), 1u) << k << " as " << v.key << " dies";
        }
    };
    for (int k = 0; k < 200; k += 3) {
        held.erase(k);
        if (k % 2)
            table.erase(k);
        else
            table.erase(table.find(k));
        EXPECT_EQ(table.size(), held.size());
        EXPECT_FALSE(table.contains(k));
    }
    EXPECT_GE(deaths, 2 * 67);
    for (int part = 1; !held.empty(); part = part % 7 + 1) { // and a part of it
        const auto begin = std::next(table.begin(), static_cast<std::ptrdiff_t>(held.size() / 3));
        auto       end   = begin;
        for (int i = 0; i < part && end != table.end(); ++i)
            held.erase((end++)->first);
        table.erase(begin, end);
        EXPECT_EQ(table.size(), held.size());
    }
    EXPECT_TRUE(table.empty());
    registered::at_death = nullptr;
}

// ---------------------------------------------------------------------------
// The part of a flat table a range erase takes (Huly QB-1284): out of the table before the first of its values dies
// ---------------------------------------------------------------------------
namespace unordered_map_part_test {

/// The slot of a key is its hundreds: the test makes the chains.
struct by_hundred {
    using hash_policy = ska::power_of_two_hash_policy;
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 100);
    }
};

inline long moves = 0;
struct parted {
    static inline std::function<void(int)> at_death;
    int                                    number;
    explicit parted(int n)
        : number(n) {}
    parted(parted &&other) noexcept
        : number(std::exchange(other.number, -1)) {
        ++moves;
    }
    parted &
    operator=(parted &&other) noexcept {
        number = std::exchange(other.number, -1);
        ++moves;
        return *this;
    }
    ~parted() {
        if (number >= 0 && at_death)
            at_death(number);
    }
};
} // namespace unordered_map_part_test

// Every part of dense tables of long chains. At each death the table is without the whole part: a walk visits the others in
// their order, find() finds each. The values die in the order of a walk; the position returned is that of the entry that
// followed the part; and each entry that moves back -- once, as in 3.3.0 -- costs one swap with the value that stood in
// its slot.
TEST(UnorderedMapContract, ThePartARangeEraseTakesLeavesAFlatTableBeforeItsFirstValueDies) {
    using namespace unordered_map_part_test;
    using table_type    = qb::unordered_flat_map<int, parted, by_hundred>;
    std::uint32_t state = 4321;
    const auto    next  = [&state](std::uint32_t below) { // the same numbers on every platform
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 8) % below);
    };
    long inside = 0, farther = 0; // the parts that end inside a chain; the entries moved back by two slots or more
    for (int layout = 0; layout < 6; ++layout) {
        const int     homes = 15 + 2 * layout, entries = 24; // more than one entry a slot, to about one
        std::set<int> drawn;
        while (static_cast<int>(drawn.size()) < entries)
            drawn.insert(100 * next(static_cast<std::uint32_t>(homes)) + next(5));
        const int size = static_cast<int>(drawn.size());
        for (int from = 0; from < size; ++from)
            for (int to = from; to <= size; ++to) {
                table_type table;
                table.max_load_factor(0.9f);
                table.rehash(512); // up to nine slots away
                for (int k : drawn)
                    table.try_emplace(k, k);
                const auto slots = table.bucket_count();
                ASSERT_LE(slots, 2048u);
                std::vector<int> walked, left, order;
                for (auto const &entry : table)
                    walked.push_back(entry.first);
                left = walked;
                left.erase(left.begin() + from, left.begin() + to);
                const std::vector<int>      part(walked.begin() + from, walked.begin() + to);
                std::map<int, void const *> stood;
                for (int k : left)
                    stood[k] = &*table.find(k);
                long wrong       = 0;
                parted::at_death = [&](int number) {
                    order.push_back(number);
                    std::size_t at = 0;
                    for (auto const &entry : table) {
                        wrong += at == left.size() || entry.first != left[at] || entry.second.number != entry.first;
                        at += at != left.size();
                    }
                    wrong += at != left.size() || table.size() != left.size();
                    for (int k : left)
                        wrong += table.find(k) == table.end();
                    for (int k : part)
                        wrong += table.find(k) != table.end();
                };
                moves               = 0;
                const auto returned = table.erase(std::next(table.begin(), from), std::next(table.begin(), to));
                const long spent    = moves;
                parted::at_death    = nullptr;
                long moved          = 0;
                for (int k : left) {
                    const auto by = static_cast<char const *>(stood[k]) - reinterpret_cast<char const *>(&*table.find(k));
                    moved += by != 0;
                    farther += by > static_cast<std::ptrdiff_t>(2 * sizeof(*table.begin()));
                }
                inside += moved != 0;
                SCOPED_TRACE(::testing::Message() << "layout " << layout << ", from " << from << " to " << to << " of " << size);
                EXPECT_EQ(wrong, 0);
                EXPECT_EQ(order, part);
                EXPECT_EQ(spent, 3 * moved); // the entry's, and out and in for the value in its slot
                if (to == size) {
                    EXPECT_EQ(returned, table.end());
                } else {
                    EXPECT_EQ(returned->first, walked[static_cast<std::size_t>(to)]);
                }
                EXPECT_EQ(table.bucket_count(), slots);
                for (int k : order) // what was taken is put in again: the slots given back are good
                    EXPECT_TRUE(table.try_emplace(k, k).second);
                EXPECT_EQ(table.size(), walked.size());
                for (int k : walked)
                    EXPECT_EQ(table.at(k).number, k);
                if (::testing::Test::HasFailure())
                    return;
            }
    }
    EXPECT_GE(inside, 1000);
    EXPECT_GE(farther, 1000);
}

// What a part leaves behind is a table like any other: its entries may be erased one by one, the others found each time,
// and a second part may reach over the slots the first one gave back.
TEST(UnorderedMapContract, WhatTheErasedPartOfAFlatTableLeavesMayBeErasedInItsTurn) {
    using namespace unordered_map_part_test;
    using table_type  = qb::unordered_flat_map<int, parted, by_hundred>;
    const int entries = 24;
    long      wrong = 0, seconds = 0;
    for (int homes = 15; homes < 27; homes += 3)
        for (int from = 0; from < entries; ++from)
            for (int to = from + 1; to <= entries; ++to)
                for (bool one_by_one : {true, false}) {
                    table_type table;
                    table.max_load_factor(0.9f);
                    table.rehash(512); // up to nine slots away
                    for (int k = 0; k < entries; ++k)
                        table.try_emplace(100 * (k * 11 % homes) + k / homes, k); // two entries in some slots, one in the others
                    std::vector<int> left, order;
                    for (auto const &entry : table)
                        left.push_back(entry.first);
                    ASSERT_EQ(left.size(), static_cast<std::size_t>(entries));
                    table.erase(std::next(table.begin(), from), std::next(table.begin(), to));
                    left.erase(left.begin() + from, left.begin() + to);
                    if (one_by_one) {
                        while (!left.empty()) {
                            wrong += table.erase(left.front()) != 1;
                            left.erase(left.begin());
                            for (int k : left)
                                wrong += table.find(k) == table.end();
                        }
                    } else if (left.size() > 2) {
                        std::vector<int> part;
                        for (std::size_t i = 1; i + 1 < left.size(); ++i)
                            part.push_back(table.at(left[i]).number);
                        parted::at_death = [&](int number) {
                            order.push_back(number);
                        };
                        table.erase(std::next(table.begin()), std::next(table.begin(), static_cast<std::ptrdiff_t>(left.size()) - 1));
                        parted::at_death = nullptr;
                        wrong += order != part || table.size() != 2;
                        wrong += table.find(left.front()) == table.end() || table.find(left.back()) == table.end();
                        ++seconds;
                    }
                    SCOPED_TRACE(::testing::Message() << homes << " homes, from " << from << " to " << to << ", one by one " << one_by_one);
                    ASSERT_EQ(wrong, 0);
                }
    EXPECT_GE(seconds, 1000);
}

// ---------------------------------------------------------------------------
// The insertion that makes the table grow (Huly QB-1284): what it is given may be in the table, and may be refused
// ---------------------------------------------------------------------------
namespace unordered_map_growing_test {

inline std::string
text(int k) { ///< longer than a string holds in its own body: read after its entry died, it is freed memory
    return "a text that lives on the heap, number " + std::to_string(k);
}

/// Eight texts a slot: the flat table reaches the limit of its search long before its load factor.
struct crowded {
    std::size_t
    operator()(std::string const &key) const {
        const auto at = key.rfind(' ');
        return at == std::string::npos ? 0 : static_cast<std::size_t>(std::stoi(key.substr(at)) / 8);
    }
};

inline long granted = -1; ///< the allocations still granted, all of them when negative
template <typename T>
struct refusing : std::allocator<T> {
    refusing() = default;
    template <typename U>
    refusing(refusing<U> const &) noexcept {}
    template <typename U>
    struct rebind {
        using other = refusing<U>;
    };
    T *
    allocate(std::size_t n) {
        if (granted == 0)
            throw std::bad_alloc();
        granted -= granted > 0;
        return std::allocator<T>::allocate(n);
    }
};

struct in_nodes {
    template <typename K, typename V, typename H>
    using map = qb::unordered_map<K, V, H, std::equal_to<K>, refusing<std::pair<K, V>>>;
    template <typename H>
    using set                   = qb::unordered_set<std::string, H>;
    static constexpr bool slots = false;
};
struct in_slots {
    template <typename K, typename V, typename H>
    using map = qb::unordered_flat_map<K, V, H, std::equal_to<K>, refusing<std::pair<K, V>>>;
    template <typename H>
    using set                   = qb::unordered_flat_set<std::string, H>;
    static constexpr bool slots = true;
};

/// How often the table grew, by the reason it had: its load factor, or the limit of its search.
struct growths {
    int by_the_factor = 0, by_the_limit = 0;
    template <typename Table, typename Insert>
    void
    see(Table &table, Insert &&insert) {
        const auto slots = table.bucket_count();
        const bool full  = static_cast<double>(table.size() + 1) > static_cast<double>(slots) * static_cast<double>(table.max_load_factor());
        insert();
        if (table.bucket_count() > slots)
            ++(full ? by_the_factor : by_the_limit);
    }
};

template <typename Table>
void
fill(Table &table, int entries) {
    table.max_load_factor(0.9f);
    for (int k = 0; k < entries; ++k)
        table.emplace(text(k), text(1000 + k));
}
template <typename Table>
void
expect_filled(Table &table, int entries) {
    ASSERT_EQ(table.size(), static_cast<std::size_t>(entries));
    for (int k = 0; k < entries; ++k) {
        const auto found = table.find(text(k));
        ASSERT_NE(found, table.end()) << "entry " << k << " of " << entries;
        EXPECT_EQ(found->second, text(1000 + k));
    }
}

/// A key changed where it is, its entry left where the former key filed it: one the table does not find there.
template <typename Table>
void
change_in_place(Table &table, std::string &key) {
    int k = 5000;
    do
        key = text(k++);
    while (table.find(std::string(key)) != table.end());
}

/// Puts its table's own text in it, by a reference to an entry still to die, when the table lets it go.
struct naming {
    using table_type  = qb::unordered_map<std::string, naming>;
    table_type *table = nullptr;
    std::string name;
    naming(table_type *t, std::string n)
        : table(t)
        , name(std::move(n)) {}
    naming(naming const &) = delete;
    ~naming() {
        if (table && table->size() == 7)
            table->try_emplace(table->begin()->second.name, nullptr, "put");
    }
};

/// Ten numbers a slot, the next ten in the next one: 20 to 23 stand in the slots 2 to 5 and 10 in the slot 1; then 11
/// takes the slot of 20, which pushes on the three behind it, and 23 has no slot left in reach. Three slots are free.
struct by_ten {
    using hash_policy = ska::power_of_two_hash_policy;
    std::size_t
    operator()(int key) const noexcept {
        return static_cast<std::size_t>(key / 10);
    }
};
template <typename Value>
struct about_to_push {
    using map = in_slots::map<int, Value, by_ten>;
    map table;
    explicit about_to_push(Value const &value) {
        table.max_load_factor(0.9f);
        for (int k : {20, 21, 22, 23, 10})
            table.emplace(k, value);
        EXPECT_EQ(table.bucket_count(), 8u);
    }
    void
    expect_whole(std::size_t slots) {
        EXPECT_EQ(table.bucket_count(), slots);
        EXPECT_EQ(table.size(), 5u + (table.count(11) != 0));
        std::size_t walked = 0;
        for (auto const &entry : table)
            walked += table.count(entry.first);
        EXPECT_EQ(walked, table.size());
        for (int k : {20, 21, 22, 23, 10})
            EXPECT_TRUE(table.contains(k)) << k;
    }
};

/// A value made of a number and of nothing when it is refused.
struct refused_value {
    int number;
    explicit refused_value(int n)
        : number(n) {
        if (n < 0)
            throw std::invalid_argument("refused");
    }
};

/// A key that moves, is assigned nothing, and has a swap of its own.
struct swapped_key {
    int number;
    explicit swapped_key(int n) noexcept
        : number(n) {}
    swapped_key(swapped_key &&other) noexcept
        : number(other.number) {}
    swapped_key &operator=(swapped_key &&) = delete;
    friend void
    swap(swapped_key &a, swapped_key &b) noexcept {
        const int n = a.number;
        a.number    = b.number;
        b.number    = n;
    }
    friend bool
    operator==(swapped_key const &a, swapped_key const &b) noexcept {
        return a.number == b.number;
    }
};
struct by_ten_swapped {
    using hash_policy         = ska::power_of_two_hash_policy;
    static inline int refused = 0; ///< the call that throws, counted down; none at 0
    std::size_t
    operator()(swapped_key const &key) const {
        if (refused && !--refused)
            throw std::invalid_argument("refused");
        return static_cast<std::size_t>(key.number / 10);
    }
};
} // namespace unordered_map_growing_test

template <typename Tables>
class TableGrowing : public ::testing::Test {
protected:
    void
    TearDown() override {
        unordered_map_growing_test::granted = -1;
    }
};
using GrowingTables = ::testing::Types<unordered_map_growing_test::in_nodes, unordered_map_growing_test::in_slots>;
TYPED_TEST_SUITE(TableGrowing, GrowingTables);

template <typename Tables, typename Hash>
unordered_map_growing_test::growths
insert_what_the_table_holds() {
    using namespace unordered_map_growing_test;
    using map = typename Tables::template map<std::string, std::string, Hash>;
    using set = typename Tables::template set<Hash>;
    growths grown;
    for (int entries = 1; entries <= 40; ++entries) {
        for (int way = 0; way < 14; ++way) {
            map table;
            fill(table, entries);
            auto at = table.begin();
            for (int k = 0; k < entries / 2; ++k)
                ++at;
            std::string key = at->second, value = "put";
            grown.see(table, [&] {
                switch (way) {
                    case 0: // the key: a mapped value
                        table.emplace(at->second, "put");
                        break;
                    case 1:
                        table.emplace(std::as_const(at->second), "put");
                        break;
                    case 2:
                        table.emplace(std::move(at->second), "put");
                        break;
                    case 3:
                        table[at->second] = "put";
                        break;
                    case 4:
                        table[std::as_const(at->second)] = "put";
                        break;
                    case 5:
                        table.try_emplace(at->second, "put");
                        break;
                    case 6: // a pointer into a text short enough to live in its entry
                        at->second = "short";
                        key        = "short";
                        table.emplace(at->second.c_str(), "put");
                        break;
                    case 7: // the mapped value
                        value = std::exchange(key, text(5000));
                        table.emplace(key, at->second);
                        break;
                    case 8:
                        value = std::exchange(key, text(5000));
                        table.emplace(key, std::as_const(at->second));
                        break;
                    case 9:
                        value = std::exchange(key, text(5000));
                        table.try_emplace(key, at->second);
                        break;
                    case 10: // both
                        value = key;
                        table.emplace(at->second, at->second);
                        break;
                    case 11: // an entry whose key is not the one it was filed under
                        change_in_place(table, at->first);
                        key = at->first;
                        table.insert(std::as_const(*at));
                        break;
                    case 12:
                        change_in_place(table, at->first);
                        key = at->first;
                        table.emplace(at->first, "put");
                        break;
                    case 13:
                        change_in_place(table, at->first);
                        key              = at->first;
                        table[at->first] = "put";
                        break;
                }
            });
            const auto found = table.find(key);
            EXPECT_NE(found, table.end()) << "way " << way << ", " << entries << " entries";
            if (found == table.end())
                continue;
            if (way < 11) { // from there on the entry changed in place holds the key as well
                EXPECT_EQ(found->second, value) << "way " << way << ", " << entries << " entries";
                EXPECT_EQ(table.size(), static_cast<std::size_t>(entries) + 1) << "way " << way;
                EXPECT_EQ(table[table.begin()->first], table.begin()->second); // held already: nothing is put in
                EXPECT_EQ(table.size(), static_cast<std::size_t>(entries) + 1) << "way " << way;
            }
        }
        for (int way = 0; way < 3; ++way) {
            set table;
            table.max_load_factor(0.9f);
            for (int k = 0; k < entries; ++k)
                table.insert(text(k));
            auto &changed = const_cast<std::string &>(*table.begin());
            change_in_place(table, changed);
            const std::string key = changed;
            grown.see(table, [&] {
                switch (way) {
                    case 0:
                        table.insert(std::as_const(changed));
                        break;
                    case 1:
                        table.emplace(changed);
                        break;
                    case 2:
                        table.insert(std::move(changed));
                        break;
                }
            });
            EXPECT_TRUE(table.contains(key)) << "way " << way << ", " << entries << " entries";
        }
    }
    return grown;
}

// The insertion that grows the table reads what it is given where it is, in an entry of that table: a mapped value
// taken for the new key, a value copied to another key, both, a key changed in place since its entry was filed.
TYPED_TEST(TableGrowing, WhatIsInsertedMayBeReadInTheTableThatGrows) {
    using namespace unordered_map_growing_test;
    const auto wide = insert_what_the_table_holds<TypeParam, std::hash<std::string>>();
    EXPECT_GE(wide.by_the_factor, 50);
    const auto close = insert_what_the_table_holds<TypeParam, crowded>();
    EXPECT_GE(close.by_the_factor + close.by_the_limit, 50);
    EXPECT_EQ(close.by_the_limit >= 30, TypeParam::slots) << close.by_the_limit;
}

// A flat table exchanges its values by the swap they have. A key that no assignment takes, but that has a swap of its own,
// may be in one, whichever step of a growth throws -- one that an entry pushed on asks for is undone by exchanges.
TEST(UnorderedMapContract, AKeyThatIsSwappedAndNeverAssignedMayBeInAFlatTable) {
    using namespace unordered_map_growing_test;
    using set   = qb::unordered_flat_set<swapped_key, by_ten_swapped>;
    int stopped = 0;
    for (int at = 1;; ++at) {
        set table;
        table.max_load_factor(0.9f);
        for (int k : {20, 21, 22, 23, 10})
            table.emplace(swapped_key(k));
        ASSERT_EQ(table.bucket_count(), 8u);
        by_ten_swapped::refused = at;
        bool threw              = false;
        try {
            table.emplace(swapped_key(11)); // 23 is pushed out of its reach: the table grows
        } catch (std::invalid_argument const &) {
            threw = true;
        }
        by_ten_swapped::refused = 0;
        EXPECT_EQ(table.size(), threw ? 5u : 6u) << "the call " << at << " of the hash";
        for (int k : {20, 21, 22, 23, 10})
            EXPECT_TRUE(table.contains(swapped_key(k))) << k << ", the call " << at << " of the hash";
        EXPECT_EQ(table.contains(swapped_key(11)), !threw);
        if (!threw)
            break;
        ++stopped;
    }
    EXPECT_GE(stopped, 7) << "the hash of the new key, then those of the values that move";
}

// The same from a value's destructor during clear(): the entry the key is read in is one still to die.
TEST(UnorderedMapContract, WhatIsInsertedDuringClearMayBeReadInAnEntryStillToDie) {
    using namespace unordered_map_growing_test;
    naming::table_type table;
    for (int k = 0; k < 8; ++k)
        table.try_emplace(text(k), &table, text(1000 + k));
    table.clear();
    ASSERT_EQ(table.size(), 1u);
    EXPECT_EQ(table.begin()->first.substr(0, 38), text(0).substr(0, 38));
    EXPECT_EQ(table.begin()->second.name, "put");
    EXPECT_TRUE(table.contains(std::string(table.begin()->first)));
}

// An allocation refused to the insertion that grows the table: the key and the value given up to it are still the
// caller's, the table holds what it held and finds it, and the same insertion does what it says once memory is there.
TYPED_TEST(TableGrowing, AnAllocationRefusedTakesNothingFromTheCallerNorFromTheTable) {
    using namespace unordered_map_growing_test;
    using map = typename TypeParam::template map<std::string, std::string, crowded>;
    growths grown;
    for (int entries = 0; entries <= 40; ++entries) {
        for (int way = 0; way < 3; ++way) {
            map table;
            fill(table, entries);
            const auto insert = [&](std::string &key, std::string &value) {
                if (way == 0)
                    table.emplace(std::move(key), std::move(value));
                else if (way == 1)
                    table[std::move(key)] = std::move(value);
                else
                    table.emplace(std::as_const(key), std::as_const(value));
            };
            std::string key = text(entries), value = text(1000 + entries);
            const auto  slots  = table.bucket_count();
            bool        thrown = false;
            granted            = 0;
            try {
                insert(key, value);
            } catch (std::bad_alloc const &) {
                thrown = true;
            }
            granted = -1;
            if (thrown) {
                EXPECT_EQ(key, text(entries)) << "way " << way << ", " << entries << " entries";
                EXPECT_EQ(value, text(1000 + entries)) << "way " << way << ", " << entries << " entries";
                EXPECT_EQ(table.bucket_count(), slots);
                expect_filled(table, entries);
                grown.see(table, [&] { insert(key, value); });
            }
            expect_filled(table, entries + 1);
        }
    }
    EXPECT_GE(grown.by_the_factor + grown.by_the_limit, 12);
    EXPECT_EQ(grown.by_the_limit >= 6, TypeParam::slots) << grown.by_the_limit;
}

// A value whose constructor throws in that insertion: the table is as it was, its slots too in the flat table.
TYPED_TEST(TableGrowing, AValueThatIsNotMadeLeavesTheTableAsItWas) {
    using namespace unordered_map_growing_test;
    using map = typename TypeParam::template map<std::string, refused_value, crowded>;
    for (int entries = 0; entries <= 40; ++entries) {
        map table;
        table.max_load_factor(0.9f);
        for (int k = 0; k < entries; ++k)
            table.emplace(text(k), k);
        const auto slots = table.bucket_count();
        EXPECT_THROW(table.emplace(text(entries), -1), std::invalid_argument);
        if (entries && TypeParam::slots) {
            EXPECT_EQ(table.bucket_count(), slots) << entries;
        }
        EXPECT_EQ(table.size(), static_cast<std::size_t>(entries));
        for (int k = 0; k < entries; ++k) {
            const auto found = table.find(text(k));
            ASSERT_NE(found, table.end()) << "entry " << k << " of " << entries;
            EXPECT_EQ(found->second.number, k);
        }
        EXPECT_FALSE(table.contains(text(entries)));
    }
}

// What goes too far is not what is inserted but an entry it pushes on. Refused, that entry goes back where find() looks
// for it -- in 3.3.0 it stayed in the slot of the value inserted, before its own, out of reach until the next growth --,
// and so does a value given whole; a key and a value given one by one may be lost, as in 3.3.0.
TEST(UnorderedMapContract, AnEntryPushedTooFarGoesBackWhenNothingIsInserted) {
    using namespace unordered_map_growing_test;
    {
        about_to_push<std::string>  t(text(1));
        std::pair<int, std::string> whole(11, text(2));
        for (int way = 0; way < 3; ++way) {
            std::string value = text(2);
            granted           = 0;
            if (way == 0)
                EXPECT_THROW(t.table.emplace(11, std::move(value)), std::bad_alloc);
            else if (way == 1)
                EXPECT_THROW(t.table.insert(std::move(whole)), std::bad_alloc);
            else
                EXPECT_THROW(t.table.try_emplace(11, std::move(value)), std::bad_alloc);
            granted = -1;
            t.expect_whole(8);
            EXPECT_FALSE(t.table.contains(11));
        }
        EXPECT_EQ(whole.second, text(2));
        t.table.insert(std::move(whole));
        t.expect_whole(32); // 16 slots have the same limit
        EXPECT_EQ(t.table.at(11), text(2));
    }
    {
        about_to_push<refused_value> t(refused_value(1));
        EXPECT_THROW(t.table.emplace(11, -1), std::invalid_argument);
        t.expect_whole(8);
        EXPECT_FALSE(t.table.contains(11));
    }
    {
        about_to_push<std::string> t(text(1));
        t.table.emplace(11, t.table.find(23)->second);
        t.expect_whole(32);
        EXPECT_EQ(t.table.at(11), text(1));
    }
}

// ---------------------------------------------------------------------------
// A refused allocation, wherever it falls (Huly QB-1284)
// ---------------------------------------------------------------------------
namespace unordered_map_refused_test {

using unordered_map_growing_test::granted;
using unordered_map_growing_test::refusing;

inline long hashes_left = -1, faults_left = 0; ///< the hashes before the first that throws, never when negative; how many throw
struct fault {};

/// The slot of a key is chosen by the test: `Policy` takes the hash as it is, or not.
template <typename Policy>
struct by_hundred {
    using hash_policy = Policy;
    std::size_t
    operator()(int key) const {
        if (hashes_left > 0)
            --hashes_left;
        else if (hashes_left == 0 && faults_left > 0) {
            --faults_left;
            throw fault{};
        }
        return static_cast<std::size_t>(key / 100);
    }
};
template <typename Policy>
using map_of =
    qb::unordered_flat_map<int, std::shared_ptr<int>, by_hundred<Policy>, std::equal_to<int>, refusing<std::pair<int, std::shared_ptr<int>>>>;

/// A number whose destructor throws once, after so many deaths of values moved from; never when negative.
struct throws_moved_from {
    static inline long deaths_left = -1;
    int                number;
    explicit throws_moved_from(int n)
        : number(n) {}
    throws_moved_from(throws_moved_from &&other) noexcept
        : number(std::exchange(other.number, -1)) {}
    throws_moved_from &
    operator=(throws_moved_from &&other) noexcept {
        number = std::exchange(other.number, -1);
        return *this;
    }
    ~throws_moved_from() noexcept(false) {
        if (number == -1 && deaths_left >= 0 && deaths_left-- == 0)
            throw fault{};
    }
};

/// Every key found, with its value, once; as many as size() says.
template <typename Map>
bool
holds(Map const &map, std::set<int> const &keys) {
    std::multiset<int> walked;
    for (auto const &entry : map) {
        walked.insert(entry.first);
        if (!entry.second || *entry.second != entry.first)
            return false;
    }
    for (int k : keys) {
        const auto found = map.find(k);
        if (found == map.end() || found->first != k)
            return false;
    }
    return map.size() == keys.size() && walked == std::multiset<int>(keys.begin(), keys.end());
}

/// Where each entry stands, in the order of a walk.
template <typename Map>
std::vector<std::pair<void const *, int>>
places(Map const &map) {
    std::vector<std::pair<void const *, int>> seen;
    for (auto const &entry : map)
        seen.emplace_back(&entry, entry.first);
    return seen;
}

struct tally {
    int refused = 0, second = 0; ///< operations refused, and refused after an allocation that was granted
};

/// `change` asked of a table of these keys with 0, 1, 2... allocations granted, until it is done: each time it is refused
/// the table holds what it held, and does what is asked of it after: that change, or the erase of each entry. Refused the
/// first allocation, it has every entry in the slot it had: a reference to one is still good.
template <typename Map, typename Fill, typename Change>
void
refuse_each(Fill &&fill, std::set<int> const &before, std::set<int> const &after, Change &&change, tally &seen) {
    for (long grants = 0; grants < 40; ++grants) {
        Map map;
        fill(map);
        ASSERT_TRUE(holds(map, before));
        const auto stood   = places(map);
        bool       refused = false;
        granted            = grants;
        try {
            change(map);
        } catch (std::bad_alloc const &) {
            refused = true;
        }
        granted = -1;
        if (!refused) {
            EXPECT_TRUE(holds(map, after));
            return;
        }
        ++seen.refused;
        seen.second += grants > 0;
        ASSERT_TRUE(holds(map, before)) << "after " << grants << " allocations granted";
        if (grants == 0) {
            ASSERT_EQ(places(map), stood);
        }
        auto left = before;
        if (seen.refused % 2) {
            change(map);
            left = after;
            ASSERT_TRUE(holds(map, left)) << "after " << grants << " allocations granted";
        }
        while (!left.empty()) {
            ASSERT_EQ(map.erase(*left.begin()), 1u);
            left.erase(left.begin());
            ASSERT_TRUE(holds(map, left)) << "after " << grants << " allocations granted";
        }
    }
    FAIL() << "refused forty times";
}

template <typename Policy>
tally
refuse_everywhere() {
    using map = map_of<Policy>;
    tally         seen;
    std::uint32_t state = 12345;
    const auto    next  = [&state](std::uint32_t below) { // the same numbers on every platform
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 8) % below);
    };
    for (int round = 0; round < 400; ++round) {
        std::vector<int> order;
        std::set<int>    keys;
        const int        entries = 1 + next(12), homes = 1 + next(round % 2 ? 4 : 32); // a slot of twelve asks for 4 096
        while (static_cast<int>(keys.size()) < entries) {
            const int key = 100 * next(static_cast<std::uint32_t>(homes)) + next(12);
            if (keys.insert(key).second)
                order.push_back(key);
        }
        const int  gone = next(3) ? 0 : next(static_cast<std::uint32_t>(entries));
        const auto fill = [&](map &m) {
            m.max_load_factor(round % 3 ? 0.9f : 0.5f);
            for (int k : order)
                m.emplace(k, std::make_shared<int>(k));
            for (int i = 0; i < gone; ++i)
                m.erase(order[static_cast<std::size_t>(i)]);
            if (round % 5 == 0) // more entries than the factor now allows
                m.max_load_factor(0.25f);
        };
        for (int i = 0; i < gone; ++i)
            keys.erase(order[static_cast<std::size_t>(i)]);
        int added;
        do
            added = 100 * next(static_cast<std::uint32_t>(homes)) + next(50);
        while (keys.count(added));
        auto with = keys;
        with.insert(added);
        const auto value = std::make_shared<int>(added);
        refuse_each<map>(fill, keys, with, [&](map &m) { m.emplace(added, value); }, seen);
        refuse_each<map>(fill, keys, with, [&](map &m) { m.try_emplace(added, value); }, seen);
        refuse_each<map>(fill, keys, keys, [&](map &m) { m.rehash(0); }, seen);
        refuse_each<map>(fill, keys, keys, [&](map &m) { m.rehash(2 * m.bucket_count()); }, seen);
        if (::testing::Test::HasFatalFailure() || ::testing::Test::HasNonfatalFailure()) {
            ADD_FAILURE() << "round " << round;
            break;
        }
    }
    return seen;
}
} // namespace unordered_map_refused_test

// Whatever allocation of an insertion or of a rehash is refused -- the larger slots, those of a second growth in a row,
// those of a growth while the values move --, every entry is still there and found, once, and the table goes on.
TEST(UnorderedMapContract, AnAllocationRefusedAnywhereLeavesTheFlatTableWhole) {
    using namespace unordered_map_refused_test;
    for (const tally seen :
         {refuse_everywhere<ska::fibonacci_hash_policy>(), refuse_everywhere<ska::power_of_two_hash_policy>(),
          refuse_everywhere<ska::prime_number_hash_policy>()}) {
        EXPECT_GE(seen.refused, 600);
        EXPECT_GE(seen.second, 60);
    }
}

// A hash that throws while the values move to larger slots: they are all there again, in the slots they had. One that
// throws for some of them again as they come back lets go of those: destroyed, counted out, the others found. The same
// under a factor lowered since, and in an insertion that has pushed entries on.
TEST(UnorderedMapContract, AHashThatThrowsWhileTheFlatTableGrowsLeavesItWhole) {
    using namespace unordered_map_refused_test;
    const std::set<int> spread = {100, 200, 201, 300, 700, 800, 801, 900}, close = {100, 200, 201, 202, 203};
    for (const bool pushed : {false, true})
        for (const float factor : {0.9f, 0.1f})
            for (const int faults : {1, 2, 4, 100})
                for (int before = 0; before < (pushed ? 5 : 8); ++before) {
                    if (pushed && factor < 0.5f)
                        continue; // the factor asks for the growth
                    SCOPED_TRACE(::testing::Message() << (pushed ? "pushed, " : "") << faults << " throw after " << before);
                    auto const                           &keys = pushed ? close : spread;
                    map_of<ska::power_of_two_hash_policy> map;
                    map.max_load_factor(0.9f);
                    for (int k : keys)
                        map.emplace(k, std::make_shared<int>(k));
                    map.max_load_factor(factor);
                    std::vector<std::weak_ptr<int>> values;
                    for (auto const &entry : map)
                        values.push_back(entry.second);
                    const auto slots = map.bucket_count();
                    hashes_left      = before + pushed; // the insertion's own hash is the first
                    faults_left      = faults;
                    if (pushed) {
                        EXPECT_THROW(map.emplace(101, std::make_shared<int>(101)), fault);
                    } else {
                        EXPECT_THROW(map.rehash(2 * slots), fault);
                    }
                    hashes_left = -1;
                    EXPECT_EQ(map.bucket_count(), slots);
                    std::set<int> left;
                    for (auto const &entry : map)
                        left.insert(entry.first);
                    EXPECT_TRUE(holds(map, left));
                    EXPECT_EQ(left.size(), keys.size() - static_cast<std::size_t>(std::min(faults - 1, before))); // those that had moved
                    EXPECT_EQ(std::count_if(values.begin(), values.end(), [](auto const &v) { return !v.expired(); }),
                              static_cast<std::ptrdiff_t>(left.size()));
                    while (!left.empty()) {
                        EXPECT_EQ(map.erase(*left.rbegin()), 1u);
                        left.erase(std::prev(left.end()));
                        EXPECT_TRUE(holds(map, left));
                    }
                    map.emplace(5000, std::make_shared<int>(5000));
                    EXPECT_TRUE(holds(map, {5000}));
                }
}

// A flat table with slots and no entry takes others: the former are freed.
TEST(UnorderedMapContract, AnEmptyFlatTableChangesItsSlots) {
    using namespace unordered_map_refused_test;
    map_of<ska::fibonacci_hash_policy> map;
    map.rehash(8);
    map.rehash(64);
    EXPECT_EQ(map.bucket_count(), 64u);
    map.emplace(1, std::make_shared<int>(1));
    map.erase(1);
    map.rehash(16);
    EXPECT_EQ(map.bucket_count(), 16u);
    map.emplace(1, std::make_shared<int>(1));
    EXPECT_TRUE(holds(map, {1}));
}

// The same for a destructor that throws as a value moved to its new slot is destroyed in the former one.
TEST(UnorderedMapContract, ADestructorThatThrowsWhileTheFlatTableGrowsLeavesItWhole) {
    using namespace unordered_map_refused_test;
    for (int before = 0; before < 8; ++before) {
        qb::unordered_flat_map<int, throws_moved_from, by_hundred<ska::power_of_two_hash_policy>> map;
        const std::set<int> keys = {100, 200, 201, 300, 700, 800, 801, 900};
        for (int k : keys)
            map.try_emplace(k, k);
        const auto slots               = map.bucket_count();
        throws_moved_from::deaths_left = before;
        EXPECT_THROW(map.rehash(2 * slots), fault);
        throws_moved_from::deaths_left = -1;
        EXPECT_EQ(map.bucket_count(), slots);
        EXPECT_EQ(map.size(), keys.size());
        for (int k : keys) {
            const auto found = map.find(k);
            ASSERT_NE(found, map.end()) << k << ", thrown after " << before;
            EXPECT_EQ(found->second.number, k);
        }
    }
}

// ---------------------------------------------------------------------------
// The table changes hands while clear(), its end or the erase of all it holds lets its values go (Huly QB-1284)
// ---------------------------------------------------------------------------
//
// Each way a table's array or its content passes to or from another table, taken by a value's destructor while clear()
// walks that array: the entries still to die stay with the walk, each dies once and is freed by the allocator it was
// taken from, and both tables are whole and at rest. The same while erase(begin(), end()) lets go the range it took out,
// and while the table ends: what it is given then dies too. In 3.3.0 the other table received entries clear() was freeing.
namespace unordered_map_hands_test {

struct arena { ///< what an allocator takes its blocks from
    long blocks  = 0;
    bool refuses = false; ///< the next block asked for is refused
};
inline long wrong_arena = 0; ///< blocks given back to an arena they were not taken from

/// `Goes`: the allocator goes along with a copy assignment, a move assignment and a swap.
template <typename T, bool Goes>
struct arena_alloc {
    using value_type                             = T;
    using is_always_equal                        = std::false_type;
    using propagate_on_container_copy_assignment = std::bool_constant<Goes>;
    using propagate_on_container_move_assignment = std::bool_constant<Goes>;
    using propagate_on_container_swap            = std::bool_constant<Goes>;
    template <typename U>
    struct rebind {
        using other = arena_alloc<U, Goes>;
    };
    struct alignas(std::max_align_t) label { ///< before each block: the arena it was taken from
        arena *from;
    };

    arena *of;
    explicit arena_alloc(arena &a) noexcept
        : of(&a) {}
    template <typename U>
    arena_alloc(arena_alloc<U, Goes> const &other) noexcept
        : of(other.of) {}
    T *
    allocate(std::size_t n) {
        if (std::exchange(of->refuses, false))
            throw std::bad_alloc();
        auto *const block = static_cast<label *>(::operator new(sizeof(label) + n * sizeof(T)));
        block->from       = of;
        ++of->blocks;
        return reinterpret_cast<T *>(block + 1);
    }
    void
    deallocate(T *p, std::size_t) noexcept {
        auto *const block = reinterpret_cast<label *>(p) - 1;
        wrong_arena += block->from != of;
        --block->from->blocks;
        ::operator delete(block);
    }
    friend bool
    operator==(arena_alloc const &a, arena_alloc const &b) noexcept {
        return a.of == b.of;
    }
    friend bool
    operator!=(arena_alloc const &a, arena_alloc const &b) noexcept {
        return a.of != b.of;
    }
};

inline std::map<int, int> died;              ///< the deaths of each value built with a number, copies apart
inline long               living_ones   = 0; ///< values built and not destroyed
inline int                until_the_act = 0; ///< the act is taken by the death that brings this to 0
inline void (*act_taken)()              = nullptr;

struct mortal {
    int  number;
    bool copy = false;
    explicit mortal(int n)
        : number(n) {
        ++living_ones;
    }
    mortal(mortal const &other)
        : number(other.number)
        , copy(true) {
        ++living_ones;
    }
    mortal(mortal &&other) noexcept
        : number(std::exchange(other.number, -1))
        , copy(other.copy) {
        ++living_ones;
    }
    mortal &
    operator=(mortal &&other) noexcept { // the flat table's: it exchanges the entries an insertion displaces
        number = std::exchange(other.number, -1);
        copy   = other.copy;
        return *this;
    }
    ~mortal() {
        --living_ones;
        if (number < 0 || copy)
            return;
        ++died[number];
        if (until_the_act && --until_the_act == 0)
            act_taken();
    }
};

template <bool Goes>
struct in_nodes {
    static constexpr bool  goes   = Goes;
    static constexpr float factor = 1.0f;
    using map = qb::unordered_map<int, mortal, std::hash<int>, std::equal_to<int>, arena_alloc<std::pair<int, mortal>, Goes>>;
};
template <bool Goes>
struct in_slots {
    static constexpr bool  goes   = Goes;
    static constexpr float factor = 0.5f;
    using map = qb::unordered_flat_map<int, mortal, std::hash<int>, std::equal_to<int>, arena_alloc<std::pair<int, mortal>, Goes>>;
};

/// What the dying value does with the table being cleared and the one kept beside it.
enum class hand { take, give, trade, traded, build, build_there, copy, copy_there, copy_in, copy_out, refused };
constexpr hand every_hand[] = {hand::take, hand::give,       hand::trade,   hand::traded,   hand::build,  hand::build_there,
                               hand::copy, hand::copy_there, hand::copy_in, hand::copy_out, hand::refused};

template <typename Table>
struct world {
    using map                       = typename Table::map;
    using allocator                 = arena_alloc<std::pair<int, mortal>, Table::goes>;
    static inline map        *table = nullptr;
    static inline map        *kept  = nullptr;
    static inline arena      *there = nullptr; ///< the arena of `kept`
    static inline hand        way   = hand::take;
    static inline std::size_t rest  = 0; ///< the entries still to die when the act began

    static std::unique_ptr<map>
    table_in(arena &a) {
        return std::make_unique<map>(0, std::hash<int>{}, std::equal_to<int>{}, allocator(a));
    }
    template <typename... Args>
    static void
    kept_is(Args &&...args) {
        map *const fresh = new map(std::forward<Args>(args)...);
        delete std::exchange(kept, fresh);
    }
    static void
    act() {
        rest = table->size();
        switch (way) {
            case hand::take:
                *kept = std::move(*table);
                break;
            case hand::give:
                *table = std::move(*kept);
                break;
            case hand::trade:
                kept->swap(*table);
                break;
            case hand::traded:
                table->swap(*kept);
                break;
            case hand::build:
                kept_is(std::move(*table));
                break;
            case hand::build_there:
                kept_is(std::move(*table), allocator(*there));
                break;
            case hand::copy:
                kept_is(*table);
                break;
            case hand::copy_there:
                kept_is(*table, allocator(*there));
                break;
            case hand::copy_in:
                *kept = *table;
                break;
            case hand::copy_out:
                *table = *kept;
                break;
            case hand::refused: {
                table->get_allocator().of->refuses = true;
                EXPECT_THROW(table->try_emplace(5000, 5000), std::bad_alloc);
                EXPECT_EQ(table->size(), rest) << "a refused insertion parted the table from its entries";
                break;
            }
        }
    }
};

/// The keys a table holds, each found, each value its key's; the table at rest.
template <typename Table>
std::vector<int>
keys_of(typename Table::map const &table) {
    std::vector<int> keys;
    for (auto const &entry : table) {
        keys.push_back(entry.first);
        EXPECT_EQ(entry.second.number, entry.first);
        EXPECT_EQ(table.count(entry.first), 1u);
        if (keys.size() > table.size())
            break;
    }
    EXPECT_EQ(keys.size(), table.size());
    EXPECT_EQ(table.max_load_factor(), Table::factor);
    std::sort(keys.begin(), keys.end());
    return keys;
}

/// How a table of 12 lets its values go.
enum class leave { by_clear, by_range, by_its_end };

/// A table of 12 lets its values go, and the `at`-th to die takes `way`; `holds` entries in the table kept beside it.
template <typename Table>
void
hands_change(hand way, int at, int holds, bool one_arena, leave how) {
    using w          = world<Table>;
    using map        = typename w::map;
    const int number = 12;
    arena     here, other;
    died.clear();
    wrong_arena = 0;
    static arena     nowhere;
    static map const empty{typename w::allocator(nowhere)}; // on the array every empty table of the type shares
    const auto       end_of_the_empty = empty.end();
    {
        w::there   = one_arena ? &here : &other;
        w::way     = way;
        auto table = w::table_in(here);
        auto kept  = w::table_in(*w::there);
        for (int k = 0; k < number; ++k)
            table->try_emplace(k, k);
        for (int k = 1000; k < 1000 + holds; ++k)
            kept->try_emplace(k, k);
        w::table      = table.get();
        w::kept       = kept.release();
        act_taken     = &w::act;
        until_the_act = at;
        switch (how) {
            case leave::by_clear:
                table->clear();
                break;
            case leave::by_range:
                table->erase(table->begin(), table->end());
                break;
            case leave::by_its_end:
                table.reset();
                break;
        }
        kept.reset(w::kept);
        ASSERT_EQ(until_the_act, 0);

        for (int k = 0; k < number; ++k)
            EXPECT_EQ(died[k], 1) << "the value " << k << " of the table that was cleared";
        // the entries still to die are the walk's: the other table has none of them, or a copy of each
        std::vector<int> theirs;
        for (int k = 1000; k < 1000 + holds; ++k)
            theirs.push_back(k);
        const bool copied    = way == hand::copy || way == hand::copy_there || way == hand::copy_in;
        const bool exchanged = way == hand::take && !Table::goes && one_arena; // as two tables whose allocators stay and are equal do
        const bool given     = way == hand::give || way == hand::trade || way == hand::traded || way == hand::copy_out || exchanged;
        const bool left      = way == hand::copy_out || way == hand::refused;
        if (table) {
            EXPECT_EQ(keys_of<Table>(*table), given ? theirs : std::vector<int>{});
        }
        if (copied) {
            const auto keys = keys_of<Table>(*kept);
            EXPECT_EQ(keys.size(), w::rest);
            EXPECT_TRUE(keys.empty() || keys.back() < number) << "a copy of an entry the table did not hold";
        } else {
            EXPECT_EQ(keys_of<Table>(*kept), left ? theirs : std::vector<int>{});
        }
        EXPECT_EQ(living_ones, static_cast<long>((table ? table->size() : 0) + kept->size()));
        EXPECT_TRUE(empty.end() == end_of_the_empty && empty.empty()) << "the array every empty table shares was written";

        for (map *m : {table.get(), kept.get()}) { // both go on
            if (!m)
                continue;
            const auto had = m->size();
            for (int k = 2000; k < 2040; ++k)
                m->try_emplace(k, k);
            EXPECT_EQ(m->size(), had + 40);
            EXPECT_EQ(keys_of<Table>(*m).size(), had + 40);
            EXPECT_EQ(m->erase(2000), 1u);
        }
        if (table) {
            table->clear();
            EXPECT_TRUE(table->empty());
            table->try_emplace(7, 7);
            EXPECT_EQ(keys_of<Table>(*table), std::vector<int>{7});
        }
    }
    for (int k = 1000; k < 1000 + holds; ++k)
        EXPECT_EQ(died[k], 1) << "the value " << k << " of the table kept";
    EXPECT_EQ(living_ones, 0);
    EXPECT_EQ(here.blocks, 0);
    EXPECT_EQ(other.blocks, 0);
    EXPECT_EQ(wrong_arena, 0) << "blocks given back to another arena";
}

template <typename Table>
class TableHands : public ::testing::Test {};
using tables = ::testing::Types<in_nodes<true>, in_nodes<false>, in_slots<true>, in_slots<false>>;

} // namespace unordered_map_hands_test

using unordered_map_hands_test::TableHands;
TYPED_TEST_SUITE(TableHands, unordered_map_hands_test::tables);

TYPED_TEST(TableHands, ATableMayChangeHandsWhileItsValuesDie) {
    using namespace unordered_map_hands_test;
    for (const hand way : every_hand)
        for (const int at : {1, 6, 11, 12})
            for (const int holds : {0, 4})
                for (const bool one_arena : {true, false}) {
                    if (!one_arena && (way == hand::trade || way == hand::traded) && !TypeParam::goes)
                        continue; // two allocators that stay and differ do not swap
                    for (const leave how : {leave::by_clear, leave::by_range, leave::by_its_end}) {
                        SCOPED_TRACE(::testing::Message()
                                     << "left " << static_cast<int>(how) << ", " << "way " << static_cast<int>(way) << ", taken at the death "
                                     << at << ", " << holds << " entries kept, " << (one_arena ? "one arena" : "two arenas"));
                        hands_change<TypeParam>(way, at, holds, one_arena, how);
                        if (this->HasFailure())
                            return;
                    }
                }
}

// A table may be a member of the type its values are of, or of a class that only names it: its class asks nothing of the
// type until a member of the table is called, as in 3.3.0 -- a JSON value holds the map of its members, a tree its
// branches. A question about the type in the class's own body would keep the programs below from compiling.
namespace unordered_map_of_its_own_test {

struct in_nodes {
    template <typename Value>
    using map = qb::unordered_map<std::string, Value>;
    template <typename Value, typename Hash, typename Equal>
    using set = qb::unordered_set<Value, Hash, Equal>;
};
struct in_slots {
    template <typename Value>
    using map = qb::unordered_flat_map<std::string, Value>;
    template <typename Value, typename Hash, typename Equal>
    using set = qb::unordered_flat_set<Value, Hash, Equal>;
};

template <typename Table>
struct json {
    using object = typename Table::template map<json>;
    std::variant<std::nullptr_t, double, std::string, std::vector<json>, object> data;
};

template <typename Table>
struct tree {
    typename Table::template map<tree>                branches;
    std::optional<typename Table::template map<tree>> pruned;
    int                                               leaves = 0;
};

// The destructor throws, as far as the compiler knows: the table keeps the first exception.
template <typename Table>
struct throwing_tree {
    typename Table::template map<throwing_tree> branches;
    int                                         leaves = 0;
    throwing_tree()                                    = default;
    throwing_tree(throwing_tree const &)               = default;
    throwing_tree(throwing_tree &&)                    = default;
    throwing_tree &operator=(throwing_tree const &)    = default;
    throwing_tree &operator=(throwing_tree &&)         = default;
    ~throwing_tree() noexcept(false) {}
};

struct node_hash {
    template <typename Node>
    std::size_t
    operator()(Node const &node) const noexcept(noexcept(std::size_t(node.id))) {
        return std::size_t(node.id);
    }
};
struct node_equal {
    template <typename Node>
    bool
    operator()(Node const &a, Node const &b) const noexcept {
        return a.id == b.id;
    }
};
template <typename Table>
struct node {
    typename Table::template set<node, node_hash, node_equal> next;
    int                                                       id = 0;
};

// A class that names the table, whose values' type only its source file completes.
struct entry;
template <typename Table>
struct registry {
    typename Table::template map<entry> entries;
    registry();
    registry(registry const &);
    ~registry();
};
struct entry {
    int rank = 0;
};
template <typename Table>
registry<Table>::registry() = default;
template <typename Table>
registry<Table>::registry(registry const &) = default;
template <typename Table>
registry<Table>::~registry() = default;

template <typename Table>
class TableOfItsOwn : public ::testing::Test {};
using tables = ::testing::Types<in_nodes, in_slots>;

} // namespace unordered_map_of_its_own_test

using unordered_map_of_its_own_test::TableOfItsOwn;
TYPED_TEST_SUITE(TableOfItsOwn, unordered_map_of_its_own_test::tables);

TYPED_TEST(TableOfItsOwn, AVariantHoldsATableOfTheTypeThatHoldsIt) {
    using value  = unordered_map_of_its_own_test::json<TypeParam>;
    using object = typename value::object;
    value outer;
    outer.data                                = object{};
    std::get<object>(outer.data)["list"].data = std::vector<value>(3);
    std::get<object>(outer.data)["name"].data = std::string{"x"};
    const value copy                          = outer;
    outer                                     = value{};
    ASSERT_TRUE(std::holds_alternative<object>(copy.data));
    const object &members = std::get<object>(copy.data);
    ASSERT_EQ(members.size(), 2u);
    EXPECT_EQ(std::get<std::vector<value>>(members.at("list").data).size(), 3u);
    EXPECT_EQ(std::get<std::string>(members.at("name").data), "x");
}

TYPED_TEST(TableOfItsOwn, AMemberIsATableOfItsClass) {
    unordered_map_of_its_own_test::tree<TypeParam> root;
    root.branches["a"].branches["b"].leaves = 3;
    root.pruned.emplace()["c"].leaves       = 4;
    auto copy                               = root;
    root                                    = {};
    EXPECT_EQ(copy.branches.at("a").branches.at("b").leaves, 3);
    EXPECT_EQ(copy.pruned->at("c").leaves, 4);
    EXPECT_EQ(copy.branches.erase("a"), 1u);
    EXPECT_TRUE(copy.branches.empty());
}

TYPED_TEST(TableOfItsOwn, AMemberIsATableOfItsClassWhoseDestructorMayThrow) {
    unordered_map_of_its_own_test::throwing_tree<TypeParam> root;
    root.branches["a"].branches["b"].leaves = 3;
    auto copy                               = root;
    root.branches.clear();
    EXPECT_TRUE(root.branches.empty());
    EXPECT_EQ(copy.branches.at("a").branches.at("b").leaves, 3);
    copy.branches.erase(copy.branches.begin(), copy.branches.end());
    EXPECT_TRUE(copy.branches.empty());
}

TYPED_TEST(TableOfItsOwn, AMemberIsASetOfItsClass) {
    unordered_map_of_its_own_test::node<TypeParam> first, second;
    second.id = 2;
    first.next.insert(second);
    first.next.insert(second);
    const auto copy = first;
    first           = {};
    EXPECT_EQ(copy.next.size(), 1u);
    EXPECT_TRUE(copy.next.contains(second));
}

TYPED_TEST(TableOfItsOwn, AClassNamesATableWhoseValuesAreCompletedLater) {
    unordered_map_of_its_own_test::registry<TypeParam> all;
    all.entries["a"].rank = 7;
    const auto copy       = all;
    all.entries.clear();
    EXPECT_EQ(copy.entries.at("a").rank, 7);
    EXPECT_TRUE(all.entries.empty());
}
