/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/ordered-table.cpp
 * @brief Huly QB-1284: `qb::detail::ordered_table` and a value whose destructor calls the table back; entries that leave
 *        in the order they came.
 *
 * The table holds a core's activations, a bus's subscribers, a spawner's requests and an actor's watches. Its order,
 * its bound on the slots and what its operations read are pinned with its users (`patterns/spawn-on.cpp`,
 * `patterns/pubsub-dead-subscribers.cpp`, `engine/death-watch.cpp`); here, the two things no user of it shows.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/core/detail/ordered_table.h>

namespace ordered_table_test {

/// A value whose destructor runs a program's code once, as a captured `shared_ptr`'s last release does; inert once
/// moved from.
struct Caller {
    void (*call)(int) = nullptr;
    int id            = 0;
    Caller()          = default;
    Caller(void (*c)(int), int i) noexcept
        : call(c)
        , id(i) {}
    Caller(Caller &&other) noexcept
        : call(std::exchange(other.call, nullptr))
        , id(other.id) {}
    Caller &
    operator=(Caller &&other) noexcept {
        if (auto *const c = std::exchange(call, nullptr))
            c(id); // what it held goes first
        call = std::exchange(other.call, nullptr);
        id   = other.id;
        return *this;
    }
    ~Caller() {
        if (auto *const c = std::exchange(call, nullptr))
            c(id);
    }
};

using Table    = qb::detail::ordered_table<int, Caller>;
Table *g_table = nullptr;
int    g_calls = 0;

void
is_counted(int) {
    ++g_calls;
}
void
adds_entries(int const id) {
    ++g_calls;
    for (int k = 0; k < 64; ++k) // the slots grow, wherever their values stood
        g_table->insert(1000 * (id + 1) + k);
}
void
erases_its_own_key(int const id) {
    ++g_calls;
    g_table->erase(id);
}
void
erases_the_next(int const id) {
    ++g_calls;
    g_table->erase(id + 1);
}

/// The keys a walk visits, each found as itself by its key.
std::vector<int>
walked(Table &table) {
    std::vector<int> keys;
    table.for_each([&keys](int const key, Caller const &) { keys.push_back(key); });
    for (int const key : keys)
        EXPECT_NE(table.find(key), nullptr) << key;
    EXPECT_EQ(keys.size(), table.size());
    return keys;
}

class OrderedTableReentry : public ::testing::Test {
protected:
    Table table;
    void
    SetUp() override {
        g_table = &table;
        g_calls = 0;
    }
    void
    TearDown() override {
        // The values left are inert: a table's own end is not a call its values may answer.
        table.for_each([](int, Caller const &v) { const_cast<Caller &>(v).call = nullptr; });
        g_table = nullptr;
    }
    void
    fill(int const n, void (*const call)(int)) {
        for (int k = 0; k < n; ++k)
            table.insert(k, Caller{call, k});
    }
};

// erase() destroyed the value where it stood, the slots half updated: what the destructor inserted moved them.
TEST_F(OrderedTableReentry, AnErasedValueMayAddEntries) {
    for (int const victim : {0, 1, 3}) { // the first, one between, the last
        SCOPED_TRACE(victim);
        table   = Table{};
        g_calls = 0;
        fill(4, nullptr);
        table.insert_or_assign(victim, Caller{&adds_entries, victim});
        EXPECT_TRUE(table.erase(victim));
        EXPECT_EQ(g_calls, 1);
        EXPECT_EQ(table.size(), 3u + 64u);
        std::vector<int> expected;
        for (int k = 0; k < 4; ++k)
            if (k != victim)
                expected.push_back(k);
        for (int k = 0; k < 64; ++k)
            expected.push_back(1000 * (victim + 1) + k);
        EXPECT_EQ(walked(table), expected);
    }
}

TEST_F(OrderedTableReentry, AnErasedValueMayEraseAnother) {
    fill(8, &erases_the_next); // one erase takes its key and, value after value, every one behind it
    EXPECT_TRUE(table.erase(3));
    EXPECT_EQ(g_calls, 5);
    EXPECT_EQ(walked(table), (std::vector<int>{0, 1, 2}));
}

// insert_or_assign() assigned over the value where it stood: the old one's destructor erased the entry, and the new one
// was written in a slot that held none -- never found, never destroyed.
TEST_F(OrderedTableReentry, AReplacedValueMayEraseItsOwnKey) {
    fill(4, nullptr);
    table.insert_or_assign(1, Caller{&erases_its_own_key, 1});
    table.insert_or_assign(1, Caller{&is_counted, 1});
    EXPECT_EQ(g_calls, 2) << "the old value dies once the new one stands, and removes it: both are destroyed";
    EXPECT_EQ(walked(table), (std::vector<int>{0, 2, 3}));
}

// A walk that drops values as it goes has no such step: it takes only values with no destructor to run.
template <typename Value>
concept erases_if = requires(qb::detail::ordered_table<int, Value> &t, bool (*p)(int const &, Value const &) noexcept) { t.erase_if(p); };
static_assert(erases_if<int> && erases_if<qb::detail::no_value>);
static_assert(!erases_if<Caller> && !erases_if<std::shared_ptr<int>>, "erase_if() destroys values in the middle of its walk");

/// A value that counts its moves.
struct Moved {
    static inline std::uint64_t moves = 0;
    std::uint64_t               key   = 0;
    explicit Moved(std::uint64_t const k = 0) noexcept
        : key(k) {}
    Moved(Moved &&other) noexcept
        : key(other.key) {
        ++moves;
    }
    Moved &
    operator=(Moved &&other) noexcept {
        key = other.key;
        ++moves;
        return *this;
    }
};
using Queue = qb::detail::ordered_table<std::uint64_t, Moved>;

// Entries that leave in the order they came -- activations that complete as they began -- are the front of the walk, not
// holes in it: a removal moves its own value out, and the ones behind it stay where they are. Each one left a hole, and
// the table was packed each time the holes outnumbered the rest.
TEST(OrderedTable, EntriesThatLeaveInTheOrderTheyCameMoveNoOther) {
    constexpr std::uint64_t kN = 1024;
    Queue                   queue;
    for (std::uint64_t k = 0; k < kN; ++k)
        queue.insert(k, Moved{k});
    Moved::moves = 0;
    for (std::uint64_t k = 0; k < kN; ++k) {
        ASSERT_TRUE(queue.erase(k));
        ASSERT_EQ(queue.slots(), queue.size()) << "after " << k << ": no hole, the walk starts at the first entry";
    }
    EXPECT_EQ(Moved::moves, kN) << "each value moved out, no other moved";
}

// A first or a last entry that leaves makes no hole, but one live entry less: the bound on the slots is the walk's.
TEST(OrderedTable, TheHolesNeverOutnumberTheEntriesWhicheverLeaves) {
    for (bool const front : {true, false}) {
        SCOPED_TRACE(front);
        Queue queue;
        for (std::uint64_t k = 0; k < 7; ++k)
            queue.insert(k, Moved{k});
        for (std::uint64_t const k : {2, 3, 4}) { // 0 1 . . . 5 6
            ASSERT_TRUE(queue.erase(k));
            ASSERT_LE(queue.slots(), 2 * queue.size());
        }
        for (std::uint64_t const k : front ? std::vector<std::uint64_t>{0} : std::vector<std::uint64_t>{6}) {
            ASSERT_TRUE(queue.erase(k)); // three live, three holes
            ASSERT_EQ(queue.slots(), 6u);
        }
        ASSERT_TRUE(queue.erase(front ? 6 : 0)); // two live: packed
        EXPECT_EQ(queue.slots(), 2u);
        std::vector<std::uint64_t> keys;
        queue.for_each([&keys](std::uint64_t const key, Moved const &value) {
            EXPECT_EQ(value.key, key);
            keys.push_back(key);
        });
        EXPECT_EQ(keys, (std::vector<std::uint64_t>{1, 5}));
        EXPECT_NE(queue.find(1), nullptr);
        EXPECT_NE(queue.find(5), nullptr);
    }
}

// As many entries coming as the first ones leaving, for ever: the room the first ones left is taken back. The values stay in one
// block of a few times the live entries, and a removal and an insertion move a few values, amortized, whatever the
// number of the others.
TEST(OrderedTable, AQueueThatNeverEmptiesTakesBackTheRoomOfItsFirstEntries) {
    for (std::uint64_t const live : {std::uint64_t{1}, std::uint64_t{7}, std::uint64_t{100}}) {
        SCOPED_TRACE(live);
        Queue         queue;
        std::uint64_t next = 0;
        while (next < live)
            queue.insert(next, Moved{next}), ++next;
        const auto step = [&] {
            ASSERT_TRUE(queue.insert(next, Moved{next}));
            ++next;
            ASSERT_TRUE(queue.erase(next - live - 1));
        };
        for (std::uint64_t n = 0; n < 16 * live + 16; ++n)
            step(); // the vectors reach the size they keep
        Moved::moves                = 0;
        auto                    low = reinterpret_cast<std::uintptr_t>(queue.find(next - 1)), high = low;
        constexpr std::uint64_t kSteps = 10000;
        for (std::uint64_t n = 0; n < kSteps; ++n) {
            step();
            auto const at = reinterpret_cast<std::uintptr_t>(queue.find(next - 1));
            low           = std::min(low, at);
            high          = std::max(high, at);
        }
        EXPECT_LE((high - low) / sizeof(std::optional<Moved>), 8 * live + 8) << "the slots the values stood in";
        EXPECT_LE(Moved::moves, 4 * kSteps + 8 * live + 8);
        std::uint64_t expected = next - live;
        queue.for_each([&expected](std::uint64_t const key, Moved const &value) {
            EXPECT_EQ(key, expected);
            EXPECT_EQ(value.key, expected);
            ++expected;
        });
        EXPECT_EQ(expected, next) << "the live entries, in the order they came";
    }
}

} // namespace ordered_table_test
