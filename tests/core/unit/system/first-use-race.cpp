/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/system/first-use-race.cpp
 * @brief What the threads of a process do once per event type, done by several at once.
 *
 * The first event of a type registers how it is disposed (`qb::router::ensure_disposer`), and the first exchange of a type says
 * that it carries a correlation id (`qb::detail::ask_register_type`). Both write in a table the cores share. Here no core runs:
 * threads that start together write the same word, or hand an event over the moment they find its type registered. Registered in
 * every build, ThreadSanitizer's included, which sees the tables' accesses; the orders of atomic accesses it does not judge.
 */

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/system/event/router.h>

namespace first_use_race_test {

/// Lets its threads go once all are there, as many times as they come back.
class Together {
    unsigned const        _threads;
    std::atomic<unsigned> _arrived{0};
    std::atomic<unsigned> _round{0};

public:
    explicit Together(unsigned const threads)
        : _threads(threads) {}
    void
    wait() {
        const auto round = _round.load(std::memory_order_acquire);
        if (_arrived.fetch_add(1, std::memory_order_acq_rel) + 1 == _threads) {
            _arrived.store(0, std::memory_order_relaxed);
            _round.store(round + 1, std::memory_order_release);
        } else {
            while (_round.load(std::memory_order_acquire) == round)
                std::this_thread::yield();
        }
    }
};

template <typename Body>
void
run(unsigned const threads, Body const &body) {
    std::vector<std::thread> all;
    for (unsigned t = 0; t < threads; ++t)
        all.emplace_back([&body, t] { body(t); });
    for (auto &thread : all)
        thread.join();
}

// Sixty-four types share a word of the table: a registration that read the word and wrote it back would undo its neighbours'.
TEST(FirstUse, ExchangeTypesOfOneWordRegisteredAtOnceAreAllKnown) {
    using id_type = qb::Event::id_type;
    static_assert(sizeof(id_type) == 2);
    constexpr unsigned threads = 8;
    constexpr unsigned rounds  = 500;
    constexpr unsigned first   = 65536u - 64u; // the last ids: this program has no type that far
    auto              &word    = qb::detail::ask_types[first / 64];
    ASSERT_EQ(word.load(), 0u);
    Together together(threads);
    unsigned lost = 0;
    run(threads, [&](unsigned const t) {
        for (unsigned round = 0; round < rounds; ++round) {
            together.wait();
            for (unsigned bit = t; bit < 64; bit += threads)
                qb::detail::ask_register_type(static_cast<id_type>(first + bit));
            together.wait();
            if (t == 0) {
                lost += word.load() != ~std::uint64_t{0};
                word.store(0);
            }
        }
    });
    EXPECT_EQ(lost, 0u) << "rounds, of " << rounds << ", in which a type was forgotten";
}

/// An event header as small as the router asks for, its ids as wide as the engine's.
struct Raw {
    using id_type         = std::uint16_t;
    using id_handler_type = std::uint32_t;

    id_type         id    = 0;
    id_handler_type dest  = 0;
    bool            alive = false;

    template <typename T>
    [[nodiscard]] static id_type
    type_to_id() noexcept {
        T::registering();
        return T::number;
    }
    [[nodiscard]] id_type
    getID() const noexcept {
        return id;
    }
    [[nodiscard]] bool
    is_alive() const noexcept {
        return alive;
    }
    [[nodiscard]] id_handler_type
    getDestination() const noexcept {
        return dest;
    }
};

using Router = qb::router::memh<Raw>;

template <typename T>
[[nodiscard]] Raw *
build(std::atomic<int> &ended) {
    qb::router::ensure_disposer<Raw, T>();
    return new (::operator new(sizeof(T))) T(&ended);
}

void
drop(Router const &router, Raw *const event) {
    router.dispose(*event);
    ::operator delete(event);
}

template <std::uint16_t N>
struct Numbered : Raw {
    static constexpr id_type number = N;
    std::atomic<int>        *ended;
    explicit Numbered(std::atomic<int> *const count)
        : ended(count) {
        id = N;
    }
    ~Numbered() {
        ended->fetch_add(1, std::memory_order_relaxed);
    }
    static void
    registering() noexcept {}
};

constexpr unsigned kProducers = 3;
constexpr unsigned kTypes     = 128;

// Each type is new to its three producers at once; what each of them builds is disposed by a thread that never saw the type.
TEST(FirstUse, AnEventOfATypeSeenByAllAtOnceIsDisposedWhereverItGoes) {
    std::array<std::array<std::atomic<Raw *>, kTypes>, kProducers> handed{};
    std::atomic<int>                                               ended{0};
    Together                                                       together(kProducers);
    run(2 * kProducers, [&](unsigned const t) {
        auto &line = handed[t / 2];
        if (t % 2) {
            Router router;
            for (auto &place : line) {
                Raw *event;
                while (!(event = place.load(std::memory_order_acquire)))
                    std::this_thread::yield();
                drop(router, event);
            }
        } else {
            [&]<std::size_t... N>(std::index_sequence<N...>) {
                ((together.wait(), line[N].store(build<Numbered<N + 1>>(ended), std::memory_order_release)), ...);
            }(std::make_index_sequence<kTypes>{});
        }
    });
    EXPECT_EQ(ended.load(), static_cast<int>(kProducers * kTypes));
}

// The registration of this one is held open until another thread has come for the same type, and a while after.
struct Slow : Raw {
    static constexpr id_type        number = 1000;
    static inline std::atomic<bool> begun{false};
    static inline std::atomic<bool> other_comes{false};
    static inline std::atomic<bool> other_passed{false};

    std::atomic<int> *ended;
    explicit Slow(std::atomic<int> *const count)
        : ended(count) {
        id = number;
    }
    ~Slow() {
        ended->fetch_add(1, std::memory_order_relaxed);
    }
    static void
    registering() noexcept {
        begun.store(true);
        while (!other_comes.load())
            std::this_thread::yield();
        // The other waits for this registration: it does not pass. The time is for one that would.
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds{20};
        while (!other_passed.load() && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
    }
};

TEST(FirstUse, ATypeIsNotFoundRegisteredBeforeItIs) {
    if (Slow::begun.load())
        GTEST_SKIP() << "the type was registered in an earlier repetition of this process: that happens once";
    std::atomic<int> ended{0};
    Router           router;
    std::thread      first([&] { drop(router, build<Slow>(ended)); });
    while (!Slow::begun.load())
        std::this_thread::yield();
    Slow::other_comes.store(true);
    Raw *const event = build<Slow>(ended);
    Slow::other_passed.store(true);
    const int before = ended.load();
    drop(Router{}, event);
    EXPECT_GE(ended.load(), before + 1);
    first.join();
    EXPECT_EQ(ended.load(), 2) << "an event was handed over before its type could be disposed";
}

} // namespace first_use_race_test
