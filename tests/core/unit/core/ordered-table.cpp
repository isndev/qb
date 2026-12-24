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
 *        in the order they came; the entries it compares, and those it hashes.
 *
 * The table holds a core's activations, a bus's subscribers, a spawner's requests and an actor's watches. Its order,
 * its bound on the slots and what its operations read are pinned with its users (`patterns/spawn-on.cpp`,
 * `patterns/pubsub-dead-subscribers.cpp`, `engine/death-watch.cpp`); here, what no user of it shows.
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

/// A key that counts what the table reads of it.
struct Read {
    static inline std::uint64_t reads = 0;
    std::uint64_t               value = 0;
    friend bool
    operator==(Read const &l, Read const &r) noexcept {
        ++reads;
        return l.value == r.value;
    }
};

} // namespace ordered_table_test

template <>
struct std::hash<ordered_table_test::Read> {
    std::size_t
    operator()(ordered_table_test::Read const &key) const noexcept {
        ++ordered_table_test::Read::reads;
        return std::hash<std::uint64_t>{}(key.value);
    }
};

namespace ordered_table_test {

// A table that compares its first entries one after the other, and hashes past them, is one table: whatever the number
// it compares -- none, one, the default --, seeded steps around that number find, refuse, replace, take and drop the
// same entries as a vector that is searched whole, and a copy, a move and an emptied table go on alike.
template <std::size_t Scanned>
void
against_a_vector() {
    SCOPED_TRACE(testing::Message() << "compares " << Scanned);
    using Small          = qb::detail::ordered_table<Read, std::uint64_t, Scanned>;
    using Model          = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    std::uint64_t state  = 0x9e3779b97f4a7c15u + Scanned;
    const auto    random = [&state](std::uint64_t const below) {
        state ^= state << 13, state ^= state >> 7, state ^= state << 17;
        return state % below;
    };
    Small      table;
    Model      model;
    const auto held = [&model](std::uint64_t const key) {
        return std::find_if(model.begin(), model.end(), [key](auto const &entry) { return entry.first == key; });
    };
    for (std::uint64_t step = 1; step <= 60000; ++step) {
        const std::uint64_t most = 1 + (step / 200) % 24; // the entries wander from 0 to twice the default and more
        const std::uint64_t key  = random(2 * most);
        const auto          at   = held(key);
        const bool          has  = at != model.end();
        ASSERT_EQ(table.contains(Read{key}), has);
        if (std::uint64_t const *const value = table.find(Read{key}); has)
            ASSERT_TRUE(value != nullptr && *value == at->second);
        else
            ASSERT_EQ(value, nullptr);
        switch (random(5)) {
            case 0:
                if (model.size() < most || has) {
                    ASSERT_EQ(table.insert(Read{key}, step), !has);
                    if (!has)
                        model.emplace_back(key, step);
                }
                break;
            case 1:
                if (model.size() < most && !has) {
                    table.append(Read{key}, step); // for a caller that has looked, as this one has
                    model.emplace_back(key, step);
                }
                break;
            case 2:
                table.insert_or_assign(Read{key}, step);
                if (has)
                    at->second = step;
                else
                    model.emplace_back(key, step);
                break;
            case 3:
                ASSERT_EQ(table.erase(Read{key}), has);
                if (has)
                    model.erase(at);
                break;
            case 4:
                if (std::optional<std::uint64_t> const taken = table.take(Read{key}); has) {
                    ASSERT_TRUE(taken.has_value() && *taken == at->second);
                    model.erase(at);
                } else
                    ASSERT_FALSE(taken.has_value());
                break;
        }
        if (step % 97 == 0) {
            const auto odd = [](auto const &, std::uint64_t const &value) noexcept {
                return value % 2 != 0;
            };
            ASSERT_EQ(table.erase_if(odd), std::erase_if(model, [](auto const &entry) { return entry.second % 2 != 0; }));
        }
        if (step % 101 == 0) {
            Small copy(table);
            Small moved(std::move(table));
            ASSERT_TRUE(table.empty());
            table = step % 2 == 0 ? std::move(moved) : std::move(copy);
        }
        Model walked;
        table.for_each([&walked](Read const &k, std::uint64_t const &value) { walked.emplace_back(k.value, value); });
        ASSERT_EQ(walked, model) << "step " << step;
        ASSERT_EQ(table.size(), model.size());
        ASSERT_LE(table.slots(), 2 * model.size() + 1);
        if (model.empty()) {
            ASSERT_TRUE(table.packed()) << "no entry, no hole";
        }
    }
}

TEST(OrderedTable, FewOrManyEntriesAreFoundAlikeWhateverTheTableCompares) {
    against_a_vector<0>();
    against_a_vector<1>();
    against_a_vector<2>();
    against_a_vector<8>();
}

// What a lookup reads: at most the entries the table compares while it holds no more, and a hash and its few compares
// past them, an entry held or not, whatever the number of the entries, however they came, and whatever room the table
// kept of those it held before.
TEST(OrderedTable, ALookupReadsAFewKeysWhateverTheNumberOfTheEntries) {
    for (bool const appended : {false, true})
        for (std::uint64_t const n : {1u, 8u, 9u, 1000u, 16000u}) {
            SCOPED_TRACE(testing::Message() << n << " entries" << (appended ? " appended" : " inserted"));
            qb::detail::ordered_table<Read, qb::detail::no_value> table;
            for (int const time : {1, 2}) {
                SCOPED_TRACE(testing::Message() << "time " << time);
                for (std::uint64_t k = 0; k < n; ++k) {
                    if (appended) {
                        table.append(Read{k});
                    } else {
                        ASSERT_TRUE(table.insert(Read{k}));
                    }
                }
                Read::reads = 0;
                for (std::uint64_t k = 0; k < 2 * n; ++k)
                    ASSERT_EQ(table.contains(Read{k}), k < n);
                EXPECT_LE(Read::reads, 8 * 2 * n);
                for (std::uint64_t k = 0; k < n; ++k)
                    ASSERT_TRUE(table.erase(Read{k}));
                ASSERT_TRUE(table.empty());
            }
        }
}

} // namespace ordered_table_test
