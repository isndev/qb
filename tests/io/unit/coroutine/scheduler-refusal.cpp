/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

#include <array>
#include <chrono>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <new>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/combinators.h>
#include <qb/io/async/coroutine/generator.h>
#include <qb/io/async/coroutine/sync.h>
#include "qb_test_global_allocation.h"

namespace scheduler_refusal_test {

using namespace qb::io::async;
using namespace std::chrono_literals;

thread_local int         attempt;
thread_local int         refuse;
thread_local int         denied;
thread_local std::size_t requested;

struct refusal {
    // Negative refuses every request, positive just that one.
    explicit refusal(int nth = -1) noexcept {
        attempt = denied = 0;
        requested        = 0;
        refuse           = nth;
    }
    ~refusal() {
        refuse = 0;
    }
};

} // namespace scheduler_refusal_test

bool
qb::test::global_allocation::admit(std::size_t size) noexcept {
    using namespace scheduler_refusal_test;
    if (!refuse)
        return true;
    ++attempt;
    requested += size;
    if (refuse > 0 && attempt != refuse)
        return true;
    ++denied;
    return false;
}

namespace scheduler_refusal_test {

class SchedulerRefusal : public ::testing::Test {
protected:
    void
    SetUp() override {
        if (!qb::test::global_allocation::replaced)
            GTEST_SKIP() << "the runtime owns the global allocation functions";
    }
};

using frame = detail::CoroutineFrameAllocator;

// Keep these frames independent of the calling frame, even under optimization.
task<void> QB_NOINLINE
record(int &ran) {
    ++ran;
    co_return;
}

task<void> QB_NOINLINE
twice(int &ran) {
    ++ran;
    co_await std::suspend_always{};
    ++ran;
}

task<void>
ping(channel<int> &out, channel<int> &in, int &value) {
    for (int i = 0; i < 1000; ++i) {
        co_await out.send(value);
        value = (co_await in.recv()).value();
    }
}

task<void>
pong(channel<int> &in, channel<int> &out) {
    for (int i = 0; i < 1000; ++i) {
        auto value = co_await in.recv();
        co_await out.send(value.value() + 1);
    }
}

TEST_F(SchedulerRefusal, OneListenerTurnRunsTheWholeChannelExchange) {
    auto        &s = coro_scheduler();
    channel<int> there, back;
    int          value = 0;
    auto         a     = ping(there, back, value);
    auto         b     = pong(there, back);
    s.schedule_resume(a.handle());
    s.schedule_resume(b.handle());
    qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(value, 1000);
    EXPECT_TRUE(a.done());
    EXPECT_TRUE(b.done());
    EXPECT_FALSE(s.has_ready());
}

task<void>
yield_loop(int &n) {
    while (++n < 1000)
        co_await sleep(0ms);
}

TEST_F(SchedulerRefusal, TheBoundCountsResumesIncludingYields) {
    auto &s = coro_scheduler();
    int   n = 0;
    auto  t = yield_loop(n);
    s.enqueue_for_later(t.handle());
    EXPECT_EQ(s.run_ready(637), 637u);
    EXPECT_EQ(n, 637);
    EXPECT_EQ(s.pending_count(), 1u);
    EXPECT_EQ(s.run_ready(637), 363u);
    EXPECT_TRUE(t.done());
    EXPECT_EQ(n, 1000);
}

TEST_F(SchedulerRefusal, EveryWakeDoorAdmitsOneEntryOnEachScheduler) {
    auto                      &loop = coro_scheduler();
    int                        ran  = 0;
    CoroutineScheduler         first;
    std::array<task<void>, 96> frames;
    for (auto &t : frames)
        t = twice(ran);
    CoroutineScheduler late;
    for (auto *s : {&first, &late}) {
        CoroutineScheduler::set_current(s);
        bool admitted = true;
        {
            refusal all;
            for (std::size_t i = 0; i < frames.size(); ++i) {
                auto h = frames[i].handle();
                switch (i % 5) {
                    case 0:
                        s->schedule_resume(h);
                        break;
                    case 1:
                        s->enqueue_for_later(h);
                        break;
                    case 2:
                        schedule_via_current(h);
                        break;
                    case 3:
                        resume_via_current(h);
                        break;
                    default:
                        enqueue_for_later_via_current(h);
                        break;
                }
                admitted &= s->pending_count() == i + 1;
                auto place = s->last_place();
                resume_via_current(h);
                s->enqueue_for_later(h);
                admitted &= s->last_place() == place;
            }
        }
        EXPECT_GE(denied, 2);
        EXPECT_TRUE(admitted);
        EXPECT_EQ(s->pending_count(), frames.size());
        EXPECT_EQ(s->run_ready(), frames.size());
        EXPECT_FALSE(s->has_work());
    }
    CoroutineScheduler::set_current(&loop);
    EXPECT_EQ(ran, 192);
}

TEST_F(SchedulerRefusal, ABlockCanExpandTheReserveAgainAfterBothBuffersWereTaken) {
    std::thread([] {
        auto                       &s   = coro_scheduler();
        int                         ran = 0;
        std::array<task<void>, 130> tasks;
        for (auto &t : tasks) {
            t = record(ran);
            refusal all;
            s.schedule_resume(t.handle());
        }
        EXPECT_EQ(s.run_ready(), tasks.size());
        EXPECT_EQ(ran, 130);
        EXPECT_FALSE(s.has_work());
    }).join();
}

TEST_F(SchedulerRefusal, CreatingTheNextBlockCanFailAndBeRetried) {
    // At block 65 both reserves double. Refuse the frame, ring and table in turn.
    for (int nth : {1, 2, 3}) {
        std::thread([nth] {
            auto                      &s   = coro_scheduler();
            int                        ran = 0;
            std::array<task<void>, 65> tasks;
            for (std::size_t i = 0; i < 64; ++i)
                tasks[i] = record(ran);
            auto const before = frame::live_frames;
            bool       failed = false;
            try {
                refusal one(nth);
                tasks.back() = record(ran);
            } catch (std::bad_alloc const &) {
                failed = true;
            }
            EXPECT_TRUE(failed) << nth;
            EXPECT_EQ(frame::live_frames, before);
            EXPECT_FALSE(tasks.back());
            tasks.back() = record(ran);
            {
                refusal all;
                for (auto &t : tasks)
                    s.schedule_resume(t.handle());
            }
            EXPECT_EQ(s.run_ready(), tasks.size());
            EXPECT_EQ(ran, 65);
        }).join();
    }
}

TEST_F(SchedulerRefusal, APoolHitReusesItsPlaceAndAnOversizedDeleteReturnsIt) {
    std::thread([] {
        (void) coro_scheduler();
        constexpr auto large  = frame::kAlign * frame::kMaxBucket + 1;
        auto const     before = frame::live_frames;
        // Only the system block itself should allocate after the first one.
        frame::deallocate(frame::allocate(large), large);
        for (int i = 0; i < 64; ++i) {
            refusal second(2);
            frame::deallocate(frame::allocate(large), large);
        }
        std::array<void *, 64> blocks{};
        for (auto &p : blocks)
            p = frame::allocate(128);
        frame::deallocate(blocks.back(), 128);
        void *hit = nullptr;
        {
            refusal all;
            hit = frame::allocate(128);
        }
        EXPECT_EQ(attempt, 0);
        EXPECT_EQ(hit, blocks.back());
        blocks.back() = hit;
        for (auto *p : blocks)
            frame::deallocate(p, 128);
        EXPECT_EQ(frame::live_frames, before);
    }).join();
}

TEST_F(SchedulerRefusal, FramesMadeOnOneThreadCanEndOnAnother) {
    constexpr auto          large = frame::kAlign * frame::kMaxBucket + 1;
    int                     ran   = 0;
    std::vector<task<void>> made;
    for (int n = 0; n < 40; ++n)
        made.push_back(record(ran));
    std::array<void *, 40> blocks{};
    for (auto &p : blocks)
        p = frame::allocate(large);
    std::thread([&] {
        made.clear();
        for (auto *p : blocks)
            frame::deallocate(p, large); // more blocks than this thread ever counted
        EXPECT_EQ(detail::wake_budget::bound, 0u);
        auto &scheduler = coro_scheduler();
        for (int n = 0; n < 100; ++n)
            scheduler.spawn(record(ran));
        while (scheduler.has_ready())
            scheduler.run_ready();
        EXPECT_LE(detail::wake_budget::bound, 100u);
    }).join();
    EXPECT_EQ(ran, 100);
}

struct alignas(128) wide {
    int value;
};

task<wide> QB_NOINLINE
aligned() {
    co_return wide{17};
}

task<void> QB_NOINLINE
oversized(int &ran) {
    volatile char bytes[frame::kAlign * frame::kMaxBucket + 1]{};
    bytes[0] = 1;
    co_await std::suspend_always{};
    ran += bytes[0];
}

async_generator<int> QB_NOINLINE
produce() {
    co_await sleep(0ms);
    co_yield 1;
}

TEST_F(SchedulerRefusal, OversizedRealignedAndGeneratorBlocksCanBeTheFirstOnTheThread) {
    for (int type : {0, 1, 2}) {
        std::thread([type] {
            auto      &s      = coro_scheduler();
            int        ran    = 0;
            auto const before = frame::live_frames;
            {
                if (type == 0) {
                    auto t = oversized(ran);
                    t.handle().resume();
                    refusal all;
                    s.schedule_resume(t.handle());
                    s.run_ready();
                } else if (type == 1) {
                    auto t = aligned();
                    {
                        refusal all;
                        s.schedule_resume(t.handle());
                        s.run_ready();
                    }
                    ran = t.await_resume().value;
                } else {
                    auto g        = produce();
                    auto next     = g.next();
                    auto producer = next.await_suspend(std::noop_coroutine());
                    {
                        refusal all;
                        producer.resume();
                        s.run_ready();
                    }
                    ran = next.await_resume().value_or(0);
                }
            }
            EXPECT_GT(denied, 0);
            EXPECT_EQ(ran, type == 1 ? 17 : 1);
            EXPECT_EQ(frame::live_frames, before);
        }).join();
    }
}

TEST_F(SchedulerRefusal, SpawnKeepsAnExistingPlaceAndDefersOnTheSchedulerThatFinishesIt) {
    int   ran   = 0;
    auto &owner = coro_scheduler();
    auto  t     = twice(ran);
    owner.schedule_resume(t.handle());
    auto place = owner.last_place();
    auto h     = owner.spawn_tracked(std::move(t));
    EXPECT_EQ(owner.last_place(), place);
    EXPECT_EQ(owner.pending_count(), 1u);
    EXPECT_EQ(owner.run_ready(), 1u);
    ASSERT_EQ(ran, 1);
    CoroutineScheduler other;
    CoroutineScheduler::set_current(&other);
    {
        refusal all;
        h.resume();
    }
    EXPECT_EQ(attempt, 0);
    EXPECT_TRUE(other.has_work());
    other.run_ready();
    CoroutineScheduler::set_current(&owner);
    EXPECT_EQ(ran, 2);
    EXPECT_FALSE(owner.has_work());
}

TEST_F(SchedulerRefusal, SpawnRefusalLeavesTheTaskOwnedByItsCaller) {
    int  refused = 0;
    bool failed  = true;
    for (int nth = 1; failed; ++nth) {
        CoroutineScheduler s;
        auto              *previous = CoroutineScheduler::current_ptr();
        CoroutineScheduler::set_current(&s);
        int  ran = 0;
        auto t   = record(ran);
        failed   = false;
        try {
            refusal one(nth);
            s.spawn(std::move(t));
        } catch (std::bad_alloc const &) {
            failed = true;
        }
        EXPECT_EQ(static_cast<bool>(t), failed);
        EXPECT_EQ(s.has_work(), !failed);
        if (t) {
            ++refused;
            EXPECT_FALSE(t.handle().promise().spawned_);
            EXPECT_EQ(s.active_count(), 0u);
            s.spawn(std::move(t));
        }
        EXPECT_EQ(s.run_ready(), 1u);
        EXPECT_EQ(ran, 1);
        CoroutineScheduler::set_current(previous);
    }
    EXPECT_GE(refused, 1) << "the premise: a scheduler's first spawn asks for memory";
}

TEST_F(SchedulerRefusal, RejectedOwnerGrowthKeepsAllSixteenRoots) {
    std::thread([] {
        auto &s     = coro_scheduler();
        int   ran   = 0;
        auto  first = s.spawn_tracked(record(ran));
        for (int i = 1; i < 16; ++i)
            s.spawn(record(ran));
        auto t      = record(ran);
        bool failed = false;
        try {
            refusal one(1); // the ownership set doubles
            s.spawn(std::move(t));
        } catch (std::bad_alloc const &) {
            failed = true;
        }
        EXPECT_TRUE(failed);
        EXPECT_TRUE(t);
        EXPECT_EQ(s.pending_count(), 16u);
        if (t)
            s.spawn(std::move(t));
        s.cancel_spawned(first);
        EXPECT_EQ(s.pending_count(), 16u);
        {
            refusal all;
            s.run_ready();
        }
        EXPECT_EQ(attempt, 0);
        EXPECT_EQ(ran, 16);
        EXPECT_FALSE(s.has_work());
    }).join();
}

TEST_F(SchedulerRefusal, TheEndOfACoroutineAsksForNothingWhateverWaitsAndWhateverIsCancelled) {
    CoroutineScheduler s;
    auto              *previous = CoroutineScheduler::current_ptr();
    CoroutineScheduler::set_current(&s);
    int ran = 0;
    for (int i = 0; i < 48; ++i) {
        auto h = s.spawn_tracked(record(ran));
        s.forget(h);
        {
            refusal all;
            h.resume();
        }
        EXPECT_EQ(attempt, 0);
        if (i % 2 == 0)
            s.cancel_spawned(h);
    }
    s.run_ready();
    CoroutineScheduler::set_current(previous);
    EXPECT_FALSE(s.has_work());
    EXPECT_EQ(ran, 48);
}

task<void>
append(int *order, int &n, int value) {
    order[n++] = value;
    co_return;
}

task<void>
turn(int &steps) {
    co_await sleep(0ms);
    ++steps;
    co_await std::suspend_always{};
    ++steps;
}

task<void>
fill_while_draining(CoroutineScheduler &s, task<void> &first, task<void> &second, task<void> &kept, int &turns) {
    s.schedule_resume(first.handle());
    s.schedule_resume(second.handle()); // the full, wrapped ring has to compact here
    kept.handle().resume();             // leaves the place it took before compaction
    ++turns;
    co_await sleep(0ms);
    ++turns;
}

/// A coroutine type of the program, whose end hands its frame to the scheduler: `defer_frame_destruction()`.
struct program_task {
    struct promise_type {
        program_task
        get_return_object() noexcept {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always
        initial_suspend() const noexcept {
            return {};
        }
        auto
        final_suspend() const noexcept {
            struct hands_over {
                bool
                await_ready() const noexcept {
                    return false;
                }
                bool
                await_suspend(std::coroutine_handle<> h) const noexcept {
                    defer_frame_destruction(h);
                    return true;
                }
                void
                await_resume() const noexcept {}
            };
            return hands_over{};
        }
        void
        return_void() const noexcept {}
        void
        unhandled_exception() const noexcept {
            std::terminate();
        }
    };
    std::coroutine_handle<> handle;
};

/// Says its name when it is destroyed, with the frame it is a parameter of. Moved, it is the one it was moved to.
struct says_its_end {
    std::vector<int> *ends;
    int               name;
    says_its_end(std::vector<int> &where, int it) noexcept
        : ends(&where)
        , name(it) {}
    says_its_end(says_its_end &&other) noexcept
        : ends(std::exchange(other.ends, nullptr))
        , name(other.name) {}
    ~says_its_end() {
        if (ends)
            ends->push_back(name);
    }
};

program_task QB_NOINLINE
of_the_program(says_its_end) {
    co_return;
}

task<void> QB_NOINLINE
spawned(says_its_end) {
    co_return;
}

// One drain destroys both kinds: the spawned coroutines first, then the frames of the program's types, each kind the last
// one that ended first.
TEST_F(SchedulerRefusal, ADrainDestroysTheSpawnedFramesThenTheProgramsEachLastFirst) {
    std::vector<int> ends;
    ends.reserve(8);
    auto        s        = std::make_unique<CoroutineScheduler>();
    auto *const previous = CoroutineScheduler::current_ptr();
    CoroutineScheduler::set_current(s.get());
    for (int i = 0; i < 3; ++i) { // 0, 10, 1, 11, 2, 12 end in that order
        s->spawn_tracked(spawned(says_its_end{ends, i})).resume();
        of_the_program(says_its_end{ends, 10 + i}).handle.resume();
    }
    EXPECT_TRUE(ends.empty());
    EXPECT_EQ(s->run_ready(), 0u);
    EXPECT_EQ(ends, (std::vector<int>{2, 1, 0, 12, 11, 10}));
    EXPECT_FALSE(s->has_work());
    s.reset(); // while it is the thread's
    CoroutineScheduler::set_current(previous);
}

// The end of a coroutine of the program's type cannot be refused: with no memory for a longer list, the frame that has
// waited longest is destroyed and gives its place. Each frame is destroyed once, by that or by the drain.
TEST_F(SchedulerRefusal, AFrameHandedOverWithoutMemoryTakesThePlaceOfTheOldest) {
    std::vector<int> ends;
    ends.reserve(64);
    auto        s        = std::make_unique<CoroutineScheduler>();
    auto *const previous = CoroutineScheduler::current_ptr();
    CoroutineScheduler::set_current(s.get());
    std::vector<program_task> made;
    for (int i = 0; i < 20; ++i)
        made.push_back(of_the_program(says_its_end{ends, i}));
    int asked = 0;
    {
        refusal none;
        for (auto const &one : made)
            one.handle.resume();
        asked = denied;
    }
    EXPECT_GE(asked, 12) << "no longer list was asked for: the case proves nothing";
    std::vector<int> expected;
    for (int i = 0; i < 12; ++i)
        expected.push_back(i);
    EXPECT_EQ(ends, expected) << "the frames that gave their place";
    EXPECT_EQ(s->run_ready(), 0u);
    for (int i = 19; i >= 12; --i)
        expected.push_back(i);
    EXPECT_EQ(ends, expected);
    // And with memory again the list grows: nothing is destroyed before its drain.
    ends.clear();
    for (int i = 0; i < 20; ++i)
        of_the_program(says_its_end{ends, i}).handle.resume();
    EXPECT_TRUE(ends.empty());
    s->run_ready();
    EXPECT_EQ(ends.size(), 20u);
    s.reset(); // while it is the thread's
    CoroutineScheduler::set_current(previous);
}

TEST_F(SchedulerRefusal, RefusedGrowthKeepsWrappedOrderAndPlaces) {
    CoroutineScheduler s;
    auto              *previous = CoroutineScheduler::current_ptr();
    CoroutineScheduler::set_current(&s);
    int order[70]{}, n = 0, turns = 0, steps = 0;
    for (int i = 0; i < 47; ++i) {
        auto t = record(n);
        s.schedule_resume(t.handle());
        s.run_ready();
    }
    n           = 0;
    auto a      = append(order, n, 80);
    auto b      = append(order, n, 81);
    auto kept   = turn(steps);
    auto driver = fill_while_draining(s, a, b, kept, turns);
    s.schedule_resume(driver.handle());
    kept.handle().resume();
    std::array<task<void>, 62> rest;
    for (int i = 0; i < 62; ++i) {
        rest[i] = append(order, n, i);
        s.schedule_resume(rest[i].handle());
    }
    std::size_t ran = 0;
    rest[3]         = {}; // start the counted table before refusal
    {
        refusal all;
        for (int i : {26, 50, 61})
            rest[i] = {};
        ran = s.run_ready(59);
    }
    EXPECT_EQ(denied, 1);
    EXPECT_EQ(ran, 59u);
    EXPECT_EQ(turns, 1);
    EXPECT_EQ(steps, 1);
    EXPECT_EQ(s.pending_count(), 3u);
    EXPECT_EQ(s.run_ready(), 3u);
    EXPECT_EQ(turns, 2);
    EXPECT_EQ(steps, 1);
    EXPECT_EQ(n, 60);
    int at = 0;
    for (int i = 0; i < 62; ++i)
        if (rest[i]) {
            EXPECT_EQ(order[at++], i);
        }
    EXPECT_EQ(order[58], 80);
    EXPECT_EQ(order[59], 81);
    CoroutineScheduler::set_current(previous);
}

TEST_F(SchedulerRefusal, ARefusedCountClearsOnlyTheLastEntryAndCompactionConsumesTheCounts) {
    CoroutineScheduler         s;
    int                        order[70]{}, n = 0;
    auto                       again = append(order, n, 99);
    std::array<task<void>, 61> rest;
    s.schedule_resume(again.handle());
    s.forget(again.handle());
    for (int i = 0; i < 7; ++i) {
        rest[i] = append(order, n, i);
        s.schedule_resume(rest[i].handle());
        s.forget(rest[i].handle());
    }
    // Eight distinct addresses fill the first table. Refuse its doubling
    // when the same address is forgotten again, then reuse it once more.
    s.schedule_resume(again.handle());
    {
        refusal all;
        s.forget(again.handle());
    }
    EXPECT_EQ(denied, 1);
    for (int i = 7; i < 61; ++i) {
        rest[i] = append(order, n, i);
        s.schedule_resume(rest[i].handle());
    }
    s.schedule_resume(again.handle());
    {
        refusal all;
        s.schedule_resume(rest[0].handle());
        // Compaction consumed all eight counts. A new one fits without growth.
        s.forget(rest[0].handle());
        s.schedule_resume(rest[0].handle());
    }
    EXPECT_EQ(denied, 1);
    EXPECT_EQ(s.run_ready(), 56u);
    EXPECT_EQ(n, 56);
    for (int i = 0; i < 54; ++i)
        EXPECT_EQ(order[i], i + 7);
    EXPECT_EQ(order[54], 99);
    EXPECT_EQ(order[55], 0);
    EXPECT_FALSE(s.has_ready());
}

TEST_F(SchedulerRefusal, ActiveBuffersReleaseTheirSparesAtTheNextAdmission) {
    std::thread([] {
        auto                  &s     = coro_scheduler();
        constexpr auto         large = frame::kAlign * frame::kMaxBucket + 1;
        int                    n     = 0;
        auto                   a     = record(n);
        auto                   b     = record(n);
        std::array<void *, 63> blocks{};
        for (auto &p : blocks)
            p = frame::allocate(large);
        s.schedule_resume(a.handle());
        s.schedule_resume(b.handle());
        s.run_ready();
        for (auto *p : blocks)
            frame::deallocate(p, large);
        // The small active buffers now suffice. Each spare must be taken
        // afresh when the population crosses the active capacity again.
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            {
                refusal count(100);
                blocks[i] = frame::allocate(large);
            }
            if (i == 14 || i == 62) {
                EXPECT_EQ(attempt, i == 14 ? 2 : 3);
            }
        }
        for (auto *p : blocks)
            frame::deallocate(p, large);
    }).join();
}

// Only the count table grows during reclamation. Count the slots it initializes
// across all doublings, then reuse the same table without another allocation.
template <std::size_t N>
std::size_t
reclaim_work() {
    CoroutineScheduler        s;
    int                       ran = 0;
    std::array<task<void>, N> tasks;
    for (auto &t : tasks)
        t = record(ran);
    std::size_t slots = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (auto &t : tasks)
            s.schedule_resume(t.handle());
        {
            refusal count(100);
            for (auto &t : tasks)
                s.forget(t.handle());
        }
        if (!pass)
            slots = requested / (sizeof(void *) + sizeof(std::size_t));
        else
            EXPECT_EQ(attempt, 0);
        EXPECT_EQ(s.pending_count(), 0u);
        EXPECT_EQ(s.run_ready(), 0u);
    }
    EXPECT_EQ(ran, 0);
    return slots;
}

TEST_F(SchedulerRefusal, ReclaimOfWokenFramesCountsEachAddressWithLinearTableWork) {
    std::thread([] {
        // At half load, 16 + 32 + ... + 2N = 4N - 16 slots.
        auto const small = reclaim_work<64>();
        auto const large = reclaim_work<256>();
        EXPECT_EQ(small, 240u);
        EXPECT_EQ(large + 16, 4 * (small + 16));
    }).join();
}

TEST_F(SchedulerRefusal, ARefusedFirstCountDoesNotHideTheLiveEntryAheadOfIt) {
    CoroutineScheduler s;
    int                order[3]{}, n = 0;
    auto               first  = append(order, n, 1);
    auto               last   = append(order, n, 3);
    auto               middle = append(order, n, 2);
    s.schedule_resume(first.handle());
    s.schedule_resume(last.handle());
    {
        refusal all;
        s.forget(last.handle());
        s.schedule_resume(middle.handle());
        s.schedule_resume(last.handle());
    }
    EXPECT_EQ(denied, 1);
    EXPECT_EQ(s.run_ready(3), 3u);
    EXPECT_EQ(n, 3);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
    EXPECT_EQ(order[2], 3);
    EXPECT_FALSE(s.has_ready());
}

TEST_F(SchedulerRefusal, ForgetAndRequeueNeedNoStorageEvenAfterTheReserveIsConsumed) {
    int                ran = 0;
    CoroutineScheduler s;
    auto               t = record(ran);
    {
        refusal all;
        for (int i = 0; i < 600; ++i) {
            s.schedule_resume(t.handle());
            s.forget(t.handle());
        }
        s.enqueue_for_later(t.handle());
        s.run_ready();
    }
    EXPECT_GT(denied, 1);
    EXPECT_EQ(ran, 1);
    EXPECT_FALSE(s.has_ready());
}

task<void>
sleep_once(timer_awaiter &timer, bool &caught) {
    try {
        co_await timer;
    } catch (std::bad_alloc const &) {
        caught = true;
    }
}

TEST_F(SchedulerRefusal, RegistrationFailureLeavesTheWatcherAndOldSetAlone) {
    CoroutineScheduler s;
    auto              *previous = CoroutineScheduler::current_ptr();
    CoroutineScheduler::set_current(&s);
    int                        ran = 0;
    std::array<task<void>, 16> held;
    for (auto &t : held) {
        t = record(ran);
        s.register_suspended(t.handle());
    }
    auto timer  = sleep(1h);
    bool caught = false;
    auto t      = sleep_once(timer, caught);
    {
        refusal one(1);
        t.handle().resume();
    }
    EXPECT_TRUE(caught);
    EXPECT_FALSE(timer.started_);
    EXPECT_FALSE(timer.handle_);
    EXPECT_EQ(timer.scheduler_, nullptr);
    EXPECT_EQ(s.active_count(), held.size());
    if (caught) {
        auto retry = sleep_once(timer, caught);
        retry.handle().resume();
        EXPECT_TRUE(timer.started_);
        timer.wake();
        s.run_ready();
        EXPECT_TRUE(retry.done());
    }
    for (auto &old : held)
        s.unregister_suspended(old.handle());
    EXPECT_EQ(s.active_count(), 0u);
    CoroutineScheduler::set_current(previous);
}

task<void>
callback_once(async_awaiter<int> &op, bool &caught) {
    try {
        (void) co_await op;
    } catch (std::bad_alloc const &) {
        caught = true;
    }
}

TEST_F(SchedulerRefusal, CallbackSetupFailureRetractsTheRegistration) {
    CoroutineScheduler s;
    auto              *previous = CoroutineScheduler::current_ptr();
    CoroutineScheduler::set_current(&s);
    bool               started = false, caught = false;
    async_awaiter<int> op([&](auto) { started = true; });
    auto               t = callback_once(op, caught);
    s.register_suspended(t.handle());
    s.unregister_suspended(t.handle());
    {
        refusal all;
        t.handle().resume();
    }
    EXPECT_TRUE(caught);
    EXPECT_FALSE(started);
    EXPECT_FALSE(op.handle_);
    EXPECT_EQ(op.scheduler_, nullptr);
    EXPECT_EQ(s.active_count(), 0u);
    EXPECT_FALSE(s.has_work());
    CoroutineScheduler::set_current(previous);
}

TEST_F(SchedulerRefusal, OldPlaceDoesNotRemoveANewerWakeAtTheSameAddress) {
    CoroutineScheduler s;
    int                ran = 0;
    auto               a   = record(ran);
    auto               b   = record(ran);
    s.schedule_resume(a.handle());
    s.schedule_resume(b.handle());
    auto place = s.last_place();
    s.forget(b.handle());
    s.schedule_resume(b.handle());
    s.leave_queue(b.handle(), place);
    EXPECT_EQ(s.run_ready(), 2u);
    EXPECT_EQ(ran, 2);
}

TEST_F(SchedulerRefusal, SchedulersBeyondTheLookupCacheHaveIndependentReserves) {
    std::thread([] {
        (void) coro_scheduler();
        std::array<CoroutineScheduler, 18> schedulers;
        int                                ran = 0;
        auto                               t   = record(ran);
        {
            refusal all;
            for (auto &s : schedulers)
                s.schedule_resume(t.handle());
            t = {};
        }
        for (auto &s : schedulers)
            EXPECT_FALSE(s.has_ready());
    }).join();
}

TEST_F(SchedulerRefusal, FirstWakeCanBindWithoutAnAllocation) {
    std::thread([] {
        int  ran = 0;
        auto t   = record(ran);
        EXPECT_EQ(CoroutineScheduler::current_ptr(), nullptr);
        {
            refusal all;
            resume_via_current(t.handle());
        }
        ASSERT_NE(CoroutineScheduler::current_ptr(), nullptr);
        EXPECT_EQ(coro_scheduler().run_ready(), 1u);
        EXPECT_EQ(ran, 1);
    }).join();
}

/// The address a frame of 128 bytes would have, `n` blocks into a page the pool cut.
[[nodiscard]] void *
framed(std::size_t const n) noexcept {
    return reinterpret_cast<void *>(std::uintptr_t{0x600000000000} + n * 128);
}

TEST_F(SchedulerRefusal, APointerTableTakesAQuarterOfItsSlotsThenHalf) {
    constexpr std::size_t                            last = 8193;
    std::vector<std::pair<std::size_t, std::size_t>> grown; // the entry that asked for slots, and how many
    grown.reserve(16);
    detail::flat_ptr_set set;
    {
        refusal none(std::numeric_limits<int>::max()); // counts what is asked for, refuses nothing
        for (std::size_t n = 1; n <= last; ++n) {
            requested = 0;
            ASSERT_TRUE(set.insert(framed(n)));
            if (requested)
                grown.emplace_back(n, requested / sizeof(void *));
        }
    }
    const std::vector<std::pair<std::size_t, std::size_t>> expected{{1, 32},      {9, 64},       {17, 128},    {33, 256},
                                                                    {65, 512},    {129, 1024},   {257, 2048},  {513, 4096},
                                                                    {1025, 8192}, {2049, 16384}, {8193, 32768}};
    EXPECT_EQ(grown, expected);
    for (std::size_t n = 2; n <= last; n += 2)
        ASSERT_EQ(set.erase(framed(n)), 1u);
    EXPECT_EQ(set.size(), (last + 1) / 2);
    for (std::size_t n = 0; n <= last + 1; ++n)
        ASSERT_EQ(set.count(framed(n)), n <= last ? n % 2 : 0u) << n;
    std::size_t seen = 0;
    set.for_each([&seen](void *) { ++seen; });
    EXPECT_EQ(seen, set.size());
    set.clear();
    EXPECT_TRUE(set.empty());
    EXPECT_EQ(set.count(framed(1)), 0u);
}

TEST_F(SchedulerRefusal, AReservedPointerTableTakesItsBoundWithoutMemory) {
    for (const std::size_t bound : {1u, 8u, 9u, 2048u, 2049u, 8192u, 8193u}) {
        for (const bool ahead : {false, true}) {
            detail::flat_ptr_set        set;
            detail::wake_buffer<void *> spare;
            for (std::size_t n = 1; n < bound; ++n)
                ASSERT_TRUE(set.insert(framed(n)));
            set.prepare(spare, bound);
            {
                refusal every;
                if (ahead)
                    set.use_reserve(spare); // what a wake does before it adds
                EXPECT_TRUE(set.insert(framed(bound), &spare)) << bound;
                EXPECT_TRUE(!ahead || denied == 0) << bound;
            }
            EXPECT_EQ(set.size(), bound);
            for (std::size_t n = 1; n <= bound; ++n)
                ASSERT_EQ(set.count(framed(n)), 1u) << n << " of " << bound;
        }
    }
}

TEST_F(SchedulerRefusal, DuplicateInAFullPointerTableNeedsNoRoom) {
    std::thread([] {
        auto                      &s = coro_scheduler();
        std::array<task<void>, 16> tasks;
        int                        ran = 0;
        for (auto &t : tasks) {
            t = twice(ran);
            refusal all;
            s.schedule_resume(t.handle());
        }
        s.run_ready(1);
        s.schedule_resume(tasks.front().handle());
        {
            refusal all;
            s.schedule_resume(tasks.back().handle());
        }
        EXPECT_EQ(attempt, 0);
        EXPECT_EQ(s.run_ready(), tasks.size());
        EXPECT_EQ(ran, 17);
    }).join();
}

struct foreign_task {
    struct promise_type {
        foreign_task
        get_return_object() noexcept {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always
        initial_suspend() const noexcept {
            return {};
        }
        std::suspend_always
        final_suspend() const noexcept {
            return {};
        }
        void
        return_void() const noexcept {}
        void
        unhandled_exception() const noexcept {
            std::terminate();
        }
    };
    std::coroutine_handle<promise_type> handle;
};

foreign_task
receive(channel<int> &ch, int &got) {
    try {
        got = (co_await ch.recv()).value_or(-1);
    } catch (std::bad_alloc const &) {
        got = -2;
    }
}

foreign_task
wait_through_base(awaiter_base &op, int &result) {
    try {
        co_await op;
        result = 1;
    } catch (std::bad_alloc const &) {
        result = -1;
    }
}

TEST_F(SchedulerRefusal, BaseReferenceKeepsTheForeignPromiseUntilAdmission) {
    std::thread([] {
        auto &s      = coro_scheduler();
        int   result = 0;
        auto  op     = sleep(0ms);
        auto  t      = wait_through_base(op, result);
        {
            refusal all;
            t.handle.resume();
        }
        EXPECT_EQ(result, -1);
        EXPECT_TRUE(t.handle.done());
        EXPECT_FALSE(op.handle_);
        EXPECT_FALSE(s.has_work());
        t.handle.destroy();
    }).join();
}

TEST_F(SchedulerRefusal, TimedChannelRegistrationFailsBeforeHandoff) {
    std::thread([] {
        auto &s = coro_scheduler();
        (void) listener::current.loop();
        channel<int> ch;
        auto         recv = ch.recv_for(1h);
        auto         send = ch.send_for(42, 1h);
        {
            refusal one(1);
            recv.handle().resume();
        }
        ASSERT_TRUE(recv.done());
        EXPECT_THROW((void) recv.await_resume(), std::bad_alloc);
        EXPECT_FALSE(ch.try_send(7));
        {
            refusal one(1);
            send.handle().resume();
        }
        ASSERT_TRUE(send.done());
        EXPECT_THROW((void) send.await_resume(), std::bad_alloc);
        EXPECT_FALSE(ch.try_recv());
        EXPECT_EQ(s.active_count(), 0u);
    }).join();
}

TEST_F(SchedulerRefusal, UnregisteredHandleCanRetryAfterRefusedRingGrowth) {
    std::thread([] {
        auto        &s = coro_scheduler();
        channel<int> ch;
        int          got    = 0;
        auto         t      = receive(ch, got);
        bool         failed = false;
        try {
            refusal all;
            s.schedule_resume(t.handle);
        } catch (std::bad_alloc const &) {
            failed = true;
        }
        EXPECT_TRUE(failed);
        EXPECT_FALSE(s.has_ready());
        s.schedule_resume(t.handle);
        EXPECT_EQ(s.run_ready(), 1u);
        EXPECT_TRUE(ch.try_send(42));
        s.run_ready();
        EXPECT_EQ(got, 42);
        t.handle.destroy();
    }).join();
}

TEST_F(SchedulerRefusal, AForeignWaitCanFailBeforeItLinks) {
    std::thread([] {
        auto        &s = coro_scheduler();
        channel<int> ch;
        int          got = 0;
        auto         t   = receive(ch, got);
        {
            refusal all;
            t.handle.resume();
        }
        EXPECT_EQ(got, -2);
        EXPECT_TRUE(t.handle.done());
        EXPECT_FALSE(ch.try_send(1));
        EXPECT_FALSE(s.has_work());
        t.handle.destroy();
    }).join();
}

TEST_F(SchedulerRefusal, ForeignFramesWakeAfterResetWithoutBindingOrGrowingOnCredit) {
    std::thread([] {
        (void) coro_scheduler();
        channel<int>                 ch;
        std::array<foreign_task, 80> tasks{};
        int                          got[80]{};
        int                          i = 0;
        for (auto &t : tasks) {
            t = receive(ch, got[i++]);
            t.handle.resume();
        }
        listener::current.reset_coro_scheduler();
        ASSERT_EQ(CoroutineScheduler::current_ptr(), nullptr);
        int sent = 0;
        {
            refusal all;
            for (int j = 0; j < 80; ++j)
                sent += ch.try_send(j + 1);
        }
        EXPECT_EQ(sent, 80);
        EXPECT_GE(denied, 2);
        EXPECT_EQ(coro_scheduler().run_ready(), tasks.size());
        for (int j = 0; j < 80; ++j) {
            EXPECT_EQ(got[j], j + 1);
            tasks[j].handle.destroy();
        }
    }).join();
}

task<void>
branch(async_event &ev, int &ran) {
    co_await ev.wait();
    ++ran;
}

task<void>
race(async_event &ev, int &ran, bool any, bool &done) {
    if (any)
        (void) co_await when_any(branch(ev, ran), branch(ev, ran));
    else
        (void) co_await when_all(branch(ev, ran), branch(ev, ran));
    done = true;
}

TEST_F(SchedulerRefusal, QueuedBranchesAndTheirParentRunOnce) {
    for (bool any : {true, false}) {
        auto       &s = coro_scheduler();
        async_event ev;
        int         ran  = 0;
        bool        done = false;
        auto        t    = race(ev, ran, any, done);
        t.handle().resume();
        EXPECT_EQ(s.pending_count(), 2u);
        EXPECT_EQ(s.run_ready(), 2u);
        {
            refusal all;
            ev.set();
        }
        EXPECT_EQ(s.pending_count(), 2u);
        EXPECT_EQ(s.run_ready(), any ? 2u : 3u);
        EXPECT_EQ(ran, any ? 1 : 2);
        EXPECT_TRUE(done);
        EXPECT_FALSE(s.has_work());
    }
}

} // namespace scheduler_refusal_test
