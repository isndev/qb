/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/concurrency/flush-wait-is-bounded.cpp
 * @brief A core that waits for a full mailbox gives its pass back after a time, not only after a number
 *        of attempts (Huly QB-1370).
 *
 * A flush refused by a peer's full ring retries, and yields the CPU between two attempts, up to 512 of
 * them. On a quiet host the yields return at once and the attempts end the wait. When another thread
 * wants the same CPU, a yield can give it a whole time slice: until 3.4 the 448 yields of ONE pass then
 * took seconds, and the timers and messages of the core waited as long.
 *
 * Here every yield of the sender costs a time slice. On Windows its core shares one CPU with a core that
 * spins in a handler. Elsewhere the scheduler may let the yielding thread go on at once, so this binary
 * defines the `sched_yield()` that `std::this_thread::yield()` calls, and makes it last 2 ms. qb-core binds
 * to the executable's definition, but for a shared qb-core on Mach-O: the test is not registered there.
 *
 * The sink's ring stays full, its core held in a handler, and a tick is not inbound work: each pass of
 * the sender waits for the ring. Counted, never timed: past the 64 attempts that only pause, the first
 * yield outlasts the limit, and the retry behind it is the pass's last. Without the limit a pass uses
 * all 512.
 *
 * The second case is a sender whose inbound work never ends. After two waits in a row that find the sink's
 * consumer still, a flush no longer waits: it gives its pass back to that work at the first refusal. Where the
 * waits were ended by their time, the thread that wants this CPU may be the sink's, so such a pass still yields
 * once; without that it kept the CPU for its whole slice, thousands of passes, each refused. Each pass is
 * counted by what it let happen: the `sched_yield()` calls of its thread, or on Windows the turns of the core that
 * spins on the same CPU.
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sched.h>
#endif

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>
#include <qb/system/cpu.h>

namespace flush_wait_is_bounded_test {

using namespace std::chrono_literals;

constexpr std::uint32_t kFill   = 8 * qb::detail::max_deliverable_buckets; // the batch the sink holds, its ring, and more behind
constexpr std::size_t   kPasses = 3;
constexpr std::uint64_t kSpins  = 64; // `kFlushSpinAttempts`, VirtualCore.cpp

constexpr std::size_t kStalledPasses = 32;
#ifdef _WIN32
constexpr std::size_t kThatYield = kStalledPasses / 8; // the CPU may go to a thread of another program; without a yield, one pass or two
#else
constexpr std::size_t kThatYield = kStalledPasses;
#endif

struct Hold : qb::Event {};
struct Again : qb::Event {};
struct Fill : qb::Event {
    std::uint32_t seq;
    explicit Fill(std::uint32_t const n) noexcept
        : seq(n) {}
};

std::atomic<bool> g_slow_yields{false}; // POSIX: read by the sched_yield() below
std::atomic<bool> g_spinning{true};     // Windows: false until the thread that shares the sender's CPU spins
std::atomic<bool> g_held{false}, g_release{false}, g_late{false};
std::uint32_t     g_in_order = 0;

#ifdef _WIN32
std::atomic<std::uint64_t> g_turns{0}; // of the core that spins on the sender's CPU

std::uint64_t
gave_way() {
    return g_turns.load(std::memory_order_relaxed);
}
#else
thread_local std::uint64_t t_yields = 0; // the sched_yield() calls of this thread

std::uint64_t
gave_way() {
    return t_yields;
}
#endif

// Holds a handler until the sender has what it came for; a sender that never gets it must not hang the test.
template <typename Wait>
void
hold(Wait const wait) {
    for (const auto since = qb::mono_now(); !g_release.load(std::memory_order_acquire); wait())
        if (qb::mono_now() - since > 90s) {
            g_late.store(true, std::memory_order_release);
            return;
        }
}

class Sink : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Hold>(*this);
        registerEvent<Fill>(*this);
        co_return true;
    }
    void
    on(Hold const &) {
        g_held.store(true, std::memory_order_release);
        hold([] { std::this_thread::sleep_for(1ms); });
    }
    void
    on(Fill const &fill) {
        g_in_order += fill.seq == g_in_order;
        if (fill.seq == kFill - 1)
            kill();
    }
};

class Sender
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorId   _sink;
    std::uint64_t _blocked = 0;
    bool          _ready   = false;

public:
    static inline std::vector<std::uint64_t> attempts; // refused, in each measured pass

    explicit Sender(qb::ActorId sink) noexcept
        : _sink(sink) {}
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        push<Hold>(_sink);
        for (std::uint32_t i = 0; i < kFill; ++i)
            push<Fill>(_sink, i);
        co_return true;
    }
    // Behind the flush and the receive of the pass: what the counter gained since the last tick is that flush's.
    void
    on(qb::LoopEvent const &) override {
        const auto blocked = getCoreStats().sends_blocked;
        if (_ready)
            attempts.push_back(blocked - _blocked);
        else if (blocked != 0 && g_held.load(std::memory_order_acquire) && g_spinning.load(std::memory_order_acquire)) {
            _ready = true;
            g_slow_yields.store(true, std::memory_order_relaxed);
        }
        _blocked = blocked;
        if (attempts.size() == kPasses || g_late.load(std::memory_order_acquire)) {
            g_slow_yields.store(false, std::memory_order_relaxed);
            g_release.store(true, std::memory_order_release);
            kill();
        }
    }
};

// The same sink, for a core that has an event of its own to receive at every pass. The batch is sent once every yield costs a
// time slice, so that each wait is ended by its time.
class BusySender
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorId   _sink;
    std::uint64_t _blocked  = 0;
    std::uint64_t _gave_way = 0;
    bool          _sent     = false;

public:
    static inline std::size_t stalled = 0, yielded = 0, waited_since = 0; // passes

    explicit BusySender(qb::ActorId sink) noexcept
        : _sink(sink) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Again>(*this);
        registerCallback(*this);
        push<Hold>(_sink);
        push<Again>(id());
        co_return true;
    }
    void
    on(Again const &) {
        push<Again>(id());
    }
    void
    on(qb::LoopEvent const &) override {
        const auto refused = getCoreStats().sends_blocked - _blocked;
        const auto turns   = gave_way() - _gave_way;
        if (!_sent) {
            if (g_held.load(std::memory_order_acquire) && g_spinning.load(std::memory_order_acquire)) {
                _sent = true;
                g_slow_yields.store(true, std::memory_order_relaxed);
                for (std::uint32_t i = 0; i < kFill; ++i)
                    push<Fill>(_sink, i);
            }
        } else if (refused == 1) { // given back at the first refusal
            ++stalled;
            yielded += turns != 0;
        } else {
            waited_since += stalled != 0;
        }
        _blocked += refused;
        _gave_way += turns;
        if (stalled == kStalledPasses || g_late.load(std::memory_order_acquire)) {
            g_slow_yields.store(false, std::memory_order_relaxed);
            g_release.store(true, std::memory_order_release);
            kill();
        }
    }
};

#ifdef _WIN32
class Spinner : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Hold>(*this);
        push<Hold>(id());
        co_return true;
    }
    void
    on(Hold const &) {
        g_spinning.store(true, std::memory_order_release);
        hold([] { g_turns.fetch_add(1, std::memory_order_relaxed); });
        kill();
    }
};

// A yield runs the thread that waits for this CPU, for its time slice.
void
make_yields_slow(qb::Main &main, std::vector<unsigned> const &cpus) {
    g_spinning.store(false);
    const qb::CoreIdSet shared{static_cast<qb::CoreId>(cpus.back())};
    main.core(0).setAffinity(shared);
    main.core(1).setAffinity(qb::CoreIdSet{static_cast<qb::CoreId>(cpus.front())});
    main.core(2).setAffinity(shared).addActor<Spinner>();
}
#else
void
make_yields_slow(qb::Main &, std::vector<unsigned> const &) {}
#endif

template <typename Sending>
void
run() {
    for (auto *flag : {&g_slow_yields, &g_held, &g_release, &g_late}) // --gtest_repeat
        flag->store(false);
    g_in_order      = 0;
    const auto cpus = qb::detail::inherited_cpus();
    qb::Main   main;
    const auto sink = main.addActor<Sink>(1);
    main.addActor<Sending>(0, sink);
    make_yields_slow(main, cpus);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());
    ASSERT_FALSE(g_late.load()) << "the measured passes did not end in 90 s";
    EXPECT_EQ(g_in_order, kFill) << "what the wait gave up on is sent by the next passes, in order";
}

TEST(FlushWaitIsBounded, APassGivesUpOnAFullRingOnceAYieldCostsATimeSlice) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the sink holds its core while the sender's waits for it";
    Sender::attempts.clear();
    ASSERT_NO_FATAL_FAILURE(run<Sender>());
    ASSERT_EQ(Sender::attempts.size(), kPasses);
    for (const auto n : Sender::attempts) {
        EXPECT_GT(n, kSpins) << "the sink's ring was not full: nothing was tested";
        EXPECT_LE(n, 2 * kSpins) << "the pass went on yielding, a time slice each";
    }
}

TEST(FlushWaitIsBounded, APassThatDoesNotWaitYieldsWhereTheWaitsWereEndedByTheirTime) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the sink holds its core while the sender's works";
    BusySender::stalled = BusySender::yielded = BusySender::waited_since = 0;
    ASSERT_NO_FATAL_FAILURE(run<BusySender>());
    ASSERT_EQ(BusySender::stalled, kStalledPasses);
    EXPECT_EQ(BusySender::waited_since, 0u) << "the sink's consumer has not moved, and the sender has work of its own";
    EXPECT_GE(BusySender::yielded, kThatYield) << "the sender kept the CPU from the thread that waits for it";
}

} // namespace flush_wait_is_bounded_test

#ifndef _WIN32
#ifndef __THROW // on glibc's declaration, and no other
#define __THROW
#endif
extern "C" int
sched_yield() __THROW {
    ++flush_wait_is_bounded_test::t_yields;
    if (flush_wait_is_bounded_test::g_slow_yields.load(std::memory_order_relaxed))
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    return 0;
}
#endif
