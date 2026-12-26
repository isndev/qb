/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

/**
 * @file unit/coroutine/suspension-tracking-refusal.cpp
 * @brief `set_suspension_tracking(true)` refused its memory, and the recorder it makes when it is not (Huly QB-1284).
 *
 *  - each allocation of the call, refused in turn -- the table, what a standard library's maps take when they are
 *    built (MSVC's), the recorder's frame --, answers false and leaves the thread as it was: tracking off, no recorder,
 *    no table, no count in a gate, not a byte held. Under MSVC's debug standard library three of them are refused: the
 *    others are asked by constructors the library declares noexcept (`can_be_refused`);
 *  - with a name alive the table stays, for the name, and tracking is off;
 *  - granted after a refusal, the recorder is the coroutine a task's awaiter transfers to: it records the wait and
 *    hands the thread to the awaited task. Under clang-cl without optimisation the call that made it returned another
 *    handle than its own: the first case here read false with nothing refused, or the transfer jumped through it;
 *  - a thread refused, then granted, that exits with tracking on leaves no count and no block.
 */

#include <cstddef>
#include <ostream>
#include <string_view>
#include <thread>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async/coroutine/sync.h>
#define QB_TEST_GLOBAL_ALLOCATION_LIVE
#include "qb_test_global_allocation.h"

namespace suspension_tracking_refusal_test {

using namespace qb::io::async;
using tracking = detail::suspension_tracking;

thread_local int attempt; ///< the allocations this thread asked for since a refusal was armed
thread_local int refuse;  ///< the one to refuse, counted from 1; 0: none are counted; `none`: all are, none refused
thread_local int denied;  ///< how many were refused

constexpr int none = -1;

/// Refuses this thread's `nth` allocation from here to the end of the scope, or counts them (`none`).
struct refusing {
    explicit refusing(int nth) noexcept {
        attempt = denied = 0;
        refuse           = nth;
    }
    ~refusing() {
        refuse = 0;
    }
};

/// Whether the `nth` of the `asked` allocations `set_suspension_tracking(true)` makes can be refused and the program
/// go on. MSVC's debug standard library (`_ITERATOR_DEBUG_LEVEL` above 0) gives its containers a proxy, and
/// `std::unordered_map`'s bucket vector allocates its own in a constructor the library declares noexcept: refused
/// there, the program ends inside the library, whatever qb catches. With it the sweep refuses the first allocation --
/// the table --, the second -- the first a map's constructor asks, in one that may throw -- and the last, the
/// recorder's frame.
[[nodiscard]] constexpr bool
can_be_refused([[maybe_unused]] int nth, [[maybe_unused]] int asked) noexcept {
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL != 0
    return nth <= 2 || nth == asked;
#else
    return true;
#endif
}

} // namespace suspension_tracking_refusal_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    using namespace suspension_tracking_refusal_test;
    if (refuse == 0 || ++attempt != refuse)
        return true;
    ++denied;
    return false;
}

namespace suspension_tracking_refusal_test {

/// What tracking holds for this thread, and what the process holds in all.
struct held {
    bool        on;
    bool        frames;
    void       *recorder;
    void       *table;
    int         tracking_threads;
    int         frames_threads;
    std::size_t octets;

    static held
    now() noexcept {
        return {
            tracking::on,
            tracking::frames,
            tracking::recorder,
            tracking::table,
            tracking::gate.tracking.load(),
            tracking::gate.frames.load(),
            qb::test::global_allocation::live()
        };
    }
    bool operator==(held const &) const = default;
};

std::ostream &
operator<<(std::ostream &os, held const &h) {
    return os << "{on " << h.on << ", frames " << h.frames << ", recorder " << h.recorder << ", table " << h.table << ", gate.tracking "
              << h.tracking_threads << ", gate.frames " << h.frames_threads << ", " << h.octets << " octets held}";
}

class SuspensionTrackingRefusal : public ::testing::Test {
protected:
    void
    SetUp() override {
        if (!qb::test::global_allocation::replaced)
            GTEST_SKIP() << "the runtime owns the global allocation functions";
    }
    void
    TearDown() override {
        (void) coro_scheduler().set_suspension_tracking(false);
    }
};

// Out of line: frames of their own, whatever the optimiser makes of the caller.
task<void> QB_NOINLINE
waits(async_event &ev, int &done) {
    co_await ev.wait();
    ++done;
}

task<void> QB_NOINLINE
awaits_it(async_event &ev, int &done) {
    co_await waits(ev, done);
    ++done;
}

void
drain(CoroutineScheduler &s) {
    for (int turn = 0; turn < 16 && s.run_ready() != 0; ++turn) {
    }
}

[[nodiscard]] parked_coroutine const *
at(std::vector<parked_coroutine> const &all, void const *frame) {
    for (auto const &p : all)
        if (p.frame == frame)
            return &p;
    return nullptr;
}

[[nodiscard]] std::string_view
kind_of(parked_coroutine const *p) {
    return p && p->kind ? std::string_view{p->kind} : std::string_view{};
}

TEST_F(SuspensionTrackingRefusal, EachAllocationRefusedInTurnAnswersFalseAndLeavesTheThreadAsItWas) {
    auto &s = coro_scheduler();
    // once before the measure: what a thread sets up the first time it tracks is not the call's to give back
    ASSERT_TRUE(s.set_suspension_tracking(true));
    ASSERT_TRUE(s.set_suspension_tracking(false));
    const held before = held::now();
    ASSERT_FALSE(before.on);
    ASSERT_EQ(before.recorder, nullptr);
    ASSERT_EQ(before.table, nullptr) << "a name left by another case keeps the table: this case would prove nothing";

    int asked = 0;
    {
        refusing nothing(none);
        ASSERT_TRUE(s.set_suspension_tracking(true)) << "refused nothing, it answered false: " << held::now();
        asked = attempt;
    }
    EXPECT_TRUE(CoroutineScheduler::suspension_tracking());
    EXPECT_NE(tracking::recorder, nullptr);
    ASSERT_TRUE(s.set_suspension_tracking(false));
    ASSERT_EQ(held::now(), before) << "turned on and off, it left something behind";
    ASSERT_GE(asked, 2) << "the table and the recorder's frame are two allocations at least";

    for (int nth = 1; nth <= asked; ++nth) {
        if (!can_be_refused(nth, asked))
            continue;
        bool on = true;
        {
            refusing one(nth);
            on = s.set_suspension_tracking(true);
            ASSERT_EQ(denied, 1) << "its allocation " << nth << " of " << asked << " was not asked for";
        }
        ASSERT_FALSE(on) << "refused its allocation " << nth << " of " << asked << ", it answered true";
        ASSERT_EQ(held::now(), before) << "refused its allocation " << nth << " of " << asked << ", it left something behind";
    }
    ASSERT_TRUE(s.set_suspension_tracking(true)) << "refused, then granted, it answered false";
    ASSERT_TRUE(s.set_suspension_tracking(false));
    EXPECT_EQ(held::now(), before);
}

TEST_F(SuspensionTrackingRefusal, WithANameAliveARefusedRecorderLeavesTheTableAndTrackingOff) {
    auto       &s = coro_scheduler();
    async_event ev;
    int         done = 0;
    s.spawn("named", waits(ev, done));
    drain(s);
    ASSERT_NE(tracking::table, nullptr) << "a name is kept in the thread's table";
    const held before = held::now();
    ASSERT_FALSE(before.on);

    bool on = true;
    {
        refusing first(1); // the table is there: the call's first allocation is the recorder's frame
        on = s.set_suspension_tracking(true);
        EXPECT_EQ(denied, 1);
    }
    EXPECT_FALSE(on);
    EXPECT_EQ(held::now(), before);
    const auto dump = s.dump();
    ASSERT_EQ(dump.size(), 1u);
    EXPECT_EQ(dump.front().name, "named") << "the refusal took the name with it";

    ev.set();
    drain(s);
    EXPECT_EQ(done, 1);
    EXPECT_EQ(tracking::table, nullptr) << "the last name went and the table stayed";
    EXPECT_FALSE(tracking::frames);
}

TEST_F(SuspensionTrackingRefusal, GrantedAfterARefusalTheRecorderRecordsATaskAwaitAndHandsTheThreadOn) {
    auto &s = coro_scheduler();
    {
        refusing first(1);
        ASSERT_FALSE(s.set_suspension_tracking(true));
    }
    ASSERT_TRUE(s.set_suspension_tracking(true));
    ASSERT_NE(tracking::recorder, nullptr);

    async_event ev;
    int         done = 0;
    const auto  root = s.spawn_tracked(awaits_it(ev, done));
    drain(s); // the root awaits its task: the awaiter transfers to the recorder, the recorder to the task, which parks
    {
        const auto  dump   = s.dump();
        auto const *parked = at(dump, root.address());
        ASSERT_NE(parked, nullptr);
        EXPECT_EQ(kind_of(parked), "task") << "the recorder did not record the wait it was handed";
        ASSERT_NE(parked->waits_on, nullptr);
        auto const *awaited = at(dump, parked->waits_on);
        ASSERT_NE(awaited, nullptr) << "the awaited task is not parked: the recorder did not hand the thread on";
        EXPECT_EQ(kind_of(awaited), "event");
    }
    ev.set();
    drain(s);
    EXPECT_EQ(done, 2);
    ASSERT_TRUE(s.set_suspension_tracking(false));
    EXPECT_EQ(tracking::recorder, nullptr);
    EXPECT_EQ(tracking::table, nullptr);
}

TEST_F(SuspensionTrackingRefusal, AThreadRefusedThenGrantedThatExitsWithTrackingOnLeavesNoCountAndNoBlock) {
    std::thread([] {}).join(); // what the runtime keeps from the first thread it starts is not this case's
    const held before  = held::now();
    int        asked   = 0;
    int        refused = 0;
    bool       granted = false;
    held       inside{};
    std::thread([&] {
        {
            refusing nothing(none);
            if (!detail::set_thread_tracking(true))
                return;
            asked = attempt;
        }
        (void) detail::set_thread_tracking(false);
        for (int nth = 1; nth <= asked; ++nth) {
            if (!can_be_refused(nth, asked))
                continue;
            refusing one(nth);
            if (detail::set_thread_tracking(true))
                return; // refused, it answered true: `refused` says so
            refused += denied;
        }
        granted = detail::set_thread_tracking(true);
        inside  = held::now();
        // and exits with tracking on: its reaper destroys the recorder and frees the table
    }).join();
    ASSERT_TRUE(granted);
    int expected = 0;
    for (int nth = 1; nth <= asked; ++nth)
        expected += can_be_refused(nth, asked) ? 1 : 0;
    EXPECT_GE(expected, 2) << "the table and the recorder's frame are two allocations at least";
    EXPECT_EQ(refused, expected) << "an allocation refused in the thread was not answered false";
    EXPECT_TRUE(inside.on);
    EXPECT_NE(inside.recorder, nullptr);
    EXPECT_EQ(inside.tracking_threads, before.tracking_threads + 1);
    EXPECT_EQ(inside.frames_threads, before.frames_threads + 1);
    EXPECT_EQ(held::now(), before) << "the thread exited and left a count or a block";
}

} // namespace suspension_tracking_refusal_test
