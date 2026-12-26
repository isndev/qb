/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/init/init-ready-async.cpp
 * @brief `ActorHandle::ready_async` is event-driven: resumed by the pass that ends the child's
 *        activation, whichever way it ends (Huly QB-62).
 *
 * Until 3.2 `ready_async` polled `ready()` through a 1 ms cancellable sleep: a timer armed and
 * disarmed a thousand times a second for a wait the core could answer on the spot, and a child
 * whose init FAILED was only ever reported through the waiter's own timeout. The awaiter behind it
 * now links a waiter node into the core's Activating entry and is fired -- once, unlinked first --
 * by whichever path ends the activation. This file pins that contract, edge by edge:
 *
 *   - ResumedByThePassThatActivates     -- the parent resumes within two core passes of the child's
 *                                          init completing (a 1 ms poll is hundreds of passes);
 *   - FailedInitReportedAtOnce           -- `co_return false` in the child: `false` in milliseconds,
 *                                          not after the waiter's 60 s timeout;
 *   - ThrowingInitReportedAtOnce         -- an init that throws after suspending: the same;
 *   - ActivationDeadlineReportedAtOnce   -- the core's activation deadline failing the child is
 *                                          reported the pass it fires, not at the waiter's timeout;
 *   - ChildKilledWhileActivating         -- a `KillEvent` reaching an Activating child (the gate lets
 *                                          it through) ends the wait with `false`;
 *   - WaiterTimeoutLeavesNothingBehind   -- a waiter that times out before the child activates is
 *                                          unlinked: the child then activates normally and `ready()`
 *                                          reads true, with nothing left in the core to fire;
 *   - AlreadyActiveDoesNotSuspend        -- a sync-init child answers `true` without a suspension;
 *   - InvalidHandleDoesNotSuspend        -- a default handle answers `false` without a suspension;
 *   - TwoWaitersOnOneChild               -- three coroutines awaiting the same child all resume `true`.
 *
 * tier=system. Every in-actor observation is mirrored to a post-`join()` atomic so a never-scheduled
 * parent cannot pass the test vacuously; every timing assertion is a generous bound on a mechanism
 * that is deterministic (a pass count, a wall-clock ceiling an order of magnitude above the event),
 * never a measurement of speed. The two floors -- a wait cannot end before the child's sleep, nor
 * before the activation deadline -- count from a reading taken BEFORE the child is added, hence before
 * its timer or its deadline is armed: a reading taken after it also counts out the time this core's
 * thread waits for its processor in between -- core 0 of every engine is pinned to one processor by
 * default and `ctest -j` runs several at once -- and a deadline that fired on time read 20 ms short
 * (Huly QB-1284).
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>
#include <string>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>

#include "../../shared/InitFixtures.h"

using namespace std::chrono_literals;

namespace init_ready_async_test {

// An init waits here for a condition, however slow the host: the bound on an init is init-deadline.cpp's subject.
[[maybe_unused]] const qb::test::ScopedDeadline kInitsMayTakeLong{600'000'000'000ull};

using clock = std::chrono::steady_clock;

// ===========================================================================
// 1. Resumed by the pass that activates: a pass counter on the parent, read by the child when its
//    init body completes and by the parent when it resumes.
// ===========================================================================
std::atomic<std::uint64_t> g_passes{0};
std::atomic<std::uint64_t> g_pass_at_init_done{0};
std::atomic<std::uint64_t> g_pass_at_resume{0};
std::atomic<bool>          g_p1_ready{false};
std::atomic<bool>          g_p1_ran{false};

class SlowChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(20ms); // the Activating window
        g_pass_at_init_done.store(g_passes.load());
        co_return true;
    }
};

class CountingParent
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        auto       child = addRefActor<SlowChild>();
        const bool ok    = co_await child.ready_async(context(), 60s);
        g_pass_at_resume.store(g_passes.load());
        g_p1_ready.store(ok && child.ready());
        if (child.ready())
            child->kill();
        g_p1_ran.store(true);
        kill();
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        g_passes.fetch_add(1);
    }
};

TEST(InitReadyAsync, ResumedByThePassThatActivates) {
    g_passes.store(0);
    g_pass_at_init_done.store(0);
    g_pass_at_resume.store(0);
    g_p1_ready.store(false);
    g_p1_ran.store(false);
    qb::Main main;
    main.addActor<CountingParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p1_ran.load());
    EXPECT_TRUE(g_p1_ready.load());
    // The child's `co_return` runs in the io phase of pass P; the pump of THAT pass completes the
    // activation and schedules the parent, whose frame runs in the io phase of pass P + 1 -- before
    // that pass's callbacks tick the counter. Two is the ceiling with room; a 1 ms poll on a core
    // that passes every few microseconds reads in the hundreds.
    EXPECT_LE(g_pass_at_resume.load() - g_pass_at_init_done.load(), 2u)
        << "init done at pass " << g_pass_at_init_done.load() << ", parent resumed at pass " << g_pass_at_resume.load();
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 2. A failed init (`co_return false`) is reported the pass it fails, not at the waiter's timeout.
// ===========================================================================
std::atomic<bool>         g_p2_ran{false};
std::atomic<bool>         g_p2_result{true};
std::atomic<std::int64_t> g_p2_wait_ms{-1};

class FailingChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(20ms);
        co_return false; // a clean init failure
    }
};

class FailWaitingParent : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        const auto t0    = clock::now(); // before the child's sleep is armed, inside addRefActor
        auto       child = addRefActor<FailingChild>();
        const bool ok    = co_await child.ready_async(context(), 60s); // the poll would wait this minute
        g_p2_wait_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count());
        g_p2_result.store(ok);
        g_p2_ran.store(true);
        kill();
        co_return true;
    }
};

TEST(InitReadyAsync, FailedInitReportedAtOnce) {
    g_p2_ran.store(false);
    g_p2_result.store(true);
    g_p2_wait_ms.store(-1);
    qb::Main main;
    main.addActor<FailWaitingParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p2_ran.load());
    EXPECT_FALSE(g_p2_result.load()) << "a failed init must resolve ready_async to false";
    EXPECT_LT(g_p2_wait_ms.load(), 30'000) << "reported through the waiter's 60 s timeout, not when the init failed";
    EXPECT_GE(g_p2_wait_ms.load(), 20) << "the child's 20 ms Activating window was not waited for";
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 3. An init that THROWS after suspending: the same, `false` at once.
// ===========================================================================
std::atomic<bool>         g_p3_ran{false};
std::atomic<bool>         g_p3_result{true};
std::atomic<std::int64_t> g_p3_wait_ms{-1};

class ThrowingChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(20ms);
        throw std::runtime_error("init failed loudly");
    }
};

class ThrowWaitingParent : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        auto       child = addRefActor<ThrowingChild>();
        const auto t0    = clock::now();
        const bool ok    = co_await child.ready_async(context(), 60s);
        g_p3_wait_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count());
        g_p3_result.store(ok);
        g_p3_ran.store(true);
        kill();
        co_return true;
    }
};

TEST(InitReadyAsync, ThrowingInitReportedAtOnce) {
    g_p3_ran.store(false);
    g_p3_result.store(true);
    g_p3_wait_ms.store(-1);
    qb::Main main;
    main.addActor<ThrowWaitingParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p3_ran.load());
    EXPECT_FALSE(g_p3_result.load());
    EXPECT_LT(g_p3_wait_ms.load(), 30'000);
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 4. The core's activation deadline failing the child is reported the pass it fires.
// ===========================================================================
std::atomic<bool>         g_p4_ran{false};
std::atomic<bool>         g_p4_result{true};
std::atomic<std::int64_t> g_p4_wait_ms{-1};
constexpr std::int64_t    k_p4_deadline_ms = 50;

class StuckChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(30s); // never completes on its own; the deadline cancels it
        co_return true;
    }
};

/// The waiter is a coroutine spawned by an already-active parent: a 50 ms activation deadline
/// would otherwise cancel the PARENT's own suspended `onInit()` along with the child's (the
/// deadline bounds every Activating actor), and the observation would never be recorded.
class DeadlineWaitingParent : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        const auto t0    = clock::now(); // before the child's deadline is armed, inside addRefActor
        auto       child = addRefActor<StuckChild>();
        spawn([child, t0](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const bool ok = co_await child.ready_async(ctx, 60s); // longer than the deadline
            g_p4_wait_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count());
            g_p4_result.store(ok);
            g_p4_ran.store(true);
            ctx.push<qb::KillEvent>(); // to self: the parent dies once the observation is recorded
        });
        co_return true; // the parent is active before it waits
    }
};

TEST(InitReadyAsync, ActivationDeadlineReportedAtOnce) {
    g_p4_ran.store(false);
    g_p4_result.store(true);
    g_p4_wait_ms.store(-1);
    const auto saved                        = qb::VirtualCore::activation_deadline_ns;
    qb::VirtualCore::activation_deadline_ns = static_cast<std::uint64_t>(k_p4_deadline_ms) * 1000u * 1000u;
    {
        qb::Main main;
        main.addActor<DeadlineWaitingParent>(0);
        main.start(false);
        main.join();
        EXPECT_FALSE(main.hasError());
    }
    qb::VirtualCore::activation_deadline_ns = saved;
    ASSERT_TRUE(g_p4_ran.load());
    EXPECT_FALSE(g_p4_result.load()) << "a child failed by the activation deadline must resolve to false";
    EXPECT_LT(g_p4_wait_ms.load(), 30'000) << "reported at the waiter's 60 s timeout instead of the 50 ms deadline";
    EXPECT_GE(g_p4_wait_ms.load(), k_p4_deadline_ms) << "resolved before the deadline could have fired";
}

// ===========================================================================
// 5. A KillEvent reaching an Activating child (the gate lets kills through) ends the wait: false.
// ===========================================================================
std::atomic<bool>         g_p5_ran{false};
std::atomic<bool>         g_p5_result{true};
std::atomic<std::int64_t> g_p5_wait_ms{-1};

class KilledChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(1h); // the kill lands long before this
        co_return true;
    }
};

class KillingParent : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        auto child = addRefActor<KilledChild>();
        push<qb::KillEvent>(child.id()); // delivered through the gate, on this core's next pass
        const auto t0 = clock::now();
        const bool ok = co_await child.ready_async(context(), 60s);
        g_p5_wait_ms.store(std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count());
        g_p5_result.store(ok);
        g_p5_ran.store(true);
        kill();
        co_return true;
    }
};

TEST(InitReadyAsync, ChildKilledWhileActivating) {
    g_p5_ran.store(false);
    g_p5_result.store(true);
    g_p5_wait_ms.store(-1);
    qb::Main main;
    main.addActor<KillingParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p5_ran.load());
    EXPECT_FALSE(g_p5_result.load()) << "a child killed while Activating must resolve to false";
    EXPECT_LT(g_p5_wait_ms.load(), 30'000) << "the kill was not reported to the waiter";
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 6. A waiter that times out first leaves nothing behind: the child activates later, `ready()`
//    reads true, and the core fires nothing into a wait that is over.
// ===========================================================================
std::atomic<bool> g_p6_ran{false};
std::atomic<bool> g_p6_timed_out{false};
std::atomic<bool> g_p6_ready_later{false};

class LaterChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(120ms);
        co_return true;
    }
};

class ImpatientParent : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        auto       child = addRefActor<LaterChild>();
        const bool ok    = co_await child.ready_async(context(), 30ms); // times out first
        g_p6_timed_out.store(!ok && !child.ready());
        co_await context().sleep(300ms); // the child activates meanwhile; the old waiter is gone
        g_p6_ready_later.store(child.ready());
        if (child.ready())
            child->kill();
        g_p6_ran.store(true);
        kill();
        co_return true;
    }
};

TEST(InitReadyAsync, WaiterTimeoutLeavesNothingBehind) {
    g_p6_ran.store(false);
    g_p6_timed_out.store(false);
    g_p6_ready_later.store(false);
    qb::Main main;
    main.addActor<ImpatientParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p6_ran.load());
    EXPECT_TRUE(g_p6_timed_out.load()) << "a 30 ms wait on a 120 ms init must time out with false";
    EXPECT_TRUE(g_p6_ready_later.load()) << "the child must still activate after the waiter gave up";
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 7 + 8. No suspension when the answer is known: an active child (true), an invalid handle (false).
// ===========================================================================
std::atomic<bool>          g_p7_ran{false};
std::atomic<bool>          g_p7_active_true{false};
std::atomic<bool>          g_p7_invalid_false{false};
std::atomic<std::uint64_t> g_p7_passes{0};
std::atomic<std::uint64_t> g_p7_passes_spent{99};

class SyncChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_return true; // no Activating phase
    }
};

class NoSuspendParent
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        auto                       child  = addRefActor<SyncChild>();
        const auto                 before = g_p7_passes.load();
        const bool                 a      = co_await child.ready_async(context(), 60s); // already active
        qb::ActorHandle<SyncChild> none;
        const bool                 b = co_await none.ready_async(context(), 60s); // invalid: never
        g_p7_passes_spent.store(g_p7_passes.load() - before);
        g_p7_active_true.store(a);
        g_p7_invalid_false.store(!b);
        if (child.ready())
            child->kill();
        g_p7_ran.store(true);
        kill();
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        g_p7_passes.fetch_add(1);
    }
};

TEST(InitReadyAsync, KnownAnswersDoNotSuspend) {
    g_p7_ran.store(false);
    g_p7_active_true.store(false);
    g_p7_invalid_false.store(false);
    g_p7_passes.store(0);
    g_p7_passes_spent.store(99);
    qb::Main main;
    main.addActor<NoSuspendParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p7_ran.load());
    EXPECT_TRUE(g_p7_active_true.load()) << "an already-active child answers true";
    EXPECT_TRUE(g_p7_invalid_false.load()) << "an invalid handle answers false";
    EXPECT_EQ(g_p7_passes_spent.load(), 0u) << "neither answer may suspend the coroutine (no pass elapsed)";
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 9. Three waiters on one activation: all fired, all true.
// ===========================================================================
std::atomic<int>  g_p9_true{0};
std::atomic<int>  g_p9_done{0};
std::atomic<bool> g_p9_ran{false};

class SharedChild : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(20ms);
        co_return true;
    }
};

class TwoWaiterParent : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        auto child = addRefActor<SharedChild>();
        // Two spawned waiters, capturing the handle BY VALUE (never `this`), plus the parent's own
        // await on the same child: three nodes on one activation.
        for (int i = 0; i < 2; ++i) {
            spawn([child](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
                if (co_await child.ready_async(ctx, 60s))
                    g_p9_true.fetch_add(1);
                g_p9_done.fetch_add(1);
            });
        }
        if (co_await child.ready_async(context(), 60s))
            g_p9_true.fetch_add(1);
        co_await context().sleep(50ms); // the two spawned waiters resume on the passes after ours
        if (child.ready())
            child->kill();
        g_p9_ran.store(true);
        kill();
        co_return true;
    }
};

TEST(InitReadyAsync, TwoWaitersOnOneChild) {
    g_p9_true.store(0);
    g_p9_done.store(0);
    g_p9_ran.store(false);
    qb::Main main;
    main.addActor<TwoWaiterParent>(0);
    main.start(false);
    main.join();
    ASSERT_TRUE(g_p9_ran.load());
    EXPECT_EQ(g_p9_done.load(), 2) << "both spawned waiters must have resumed";
    EXPECT_EQ(g_p9_true.load(), 3) << "all three waiters on the same activation must resume true";
    EXPECT_FALSE(main.hasError());
}

// QB-263: phase order is established by FIFO events, a shared gate and the callback/reap phase.
// All fields are written on core 0 and inspected only after start(false)/join().
enum class ReadyDeathControl { death, healthy, cancel };

struct ReadyDeathWindowProbe {
    qb::io::async::async_event init_gate;
    unsigned                   ticks                      = 0;
    unsigned                   sequence                   = 0;
    unsigned                   marker_sequence            = 0;
    unsigned                   gate_sequence              = 0;
    unsigned                   init_sequence              = 0;
    unsigned                   business_sequence          = 0;
    unsigned                   kill_sequence              = 0;
    unsigned                   destructor_sequence        = 0;
    unsigned                   waiter_sequence            = 0;
    unsigned                   child_inits                = 0;
    unsigned                   child_dtors                = 0;
    unsigned                   business_calls             = 0;
    unsigned                   waiter_results             = 0;
    bool                       child_admitted             = false;
    bool                       marker_seen                = false;
    bool                       gate_opened                = false;
    bool                       init_finished              = false;
    bool                       business_saw_finished_init = false;
    bool                       waiter_started             = false;
    bool                       waiter_started_unready     = false;
    bool                       waiter_finished            = false;
    bool                       waiter_cancelled           = false;
    bool                       ready_answer               = true;
    bool                       resolved_at_resume         = true;
    bool                       killed_during_replay       = false;
    bool                       killed_after_notification  = false;
    bool                       callback_window_missing    = false;
    bool                       guard_exhausted            = false;
};

struct ReadyDeathBusiness : qb::Event {};
struct ReadyDeathMarker : qb::Event {};
struct ReadyDeathFinished : qb::Event {};

qb::io::async::task<void>
wait_ready_death_gate(std::shared_ptr<ReadyDeathWindowProbe> probe) {
    co_await probe->init_gate.wait();
}

class ReadyDeathWindowChild : public qb::Actor {
    std::shared_ptr<ReadyDeathWindowProbe> _probe;
    bool                                   _kill_during_replay;

public:
    ReadyDeathWindowChild(std::shared_ptr<ReadyDeathWindowProbe> probe, bool kill_during_replay)
        : _probe(std::move(probe))
        , _kill_during_replay(kill_during_replay) {}

    ~ReadyDeathWindowChild() override {
        ++_probe->child_dtors;
        _probe->destructor_sequence = ++_probe->sequence;
    }

    qb::io::async::task<bool>
    onInit() final {
        // Copies made before suspension: nothing below the await reads an actor member.
        const auto probe = _probe;
        const auto ctx   = context();
        ++probe->child_inits;
        registerEvent<ReadyDeathBusiness>(*this);
        co_await ctx.cancellable(wait_ready_death_gate(probe));
        probe->init_finished = true;
        probe->init_sequence = ++probe->sequence;
        co_return true;
    }

    void
    on(ReadyDeathBusiness &) {
        ++_probe->business_calls;
        _probe->business_saw_finished_init = _probe->init_finished;
        _probe->business_sequence          = ++_probe->sequence;
        if (_kill_during_replay) {
            _probe->killed_during_replay = true;
            _probe->kill_sequence        = ++_probe->sequence;
            kill();
        }
    }
};

class ReadyDeathWindowDriver
    : public qb::Actor
    , public qb::ICallback {
    std::shared_ptr<ReadyDeathWindowProbe> _probe;
    bool                                   _kill_during_replay;
    ReadyDeathControl                      _control;
    qb::ActorHandle<ReadyDeathWindowChild> _child;

public:
    ReadyDeathWindowDriver(std::shared_ptr<ReadyDeathWindowProbe> probe, bool kill_during_replay, ReadyDeathControl control)
        : _probe(std::move(probe))
        , _kill_during_replay(kill_during_replay)
        , _control(control) {}

    qb::io::async::task<bool>
    onInit() final {
        registerEvent<ReadyDeathMarker>(*this);
        registerEvent<ReadyDeathFinished>(*this);
        registerCallback(*this);
        _child                 = addRefActor<ReadyDeathWindowChild>(_probe, _kill_during_replay);
        _probe->child_admitted = _child.valid();
        // Same ordered pipe: the marker cannot be received until business was stashed.
        push<ReadyDeathBusiness>(_child.id());
        push<ReadyDeathMarker>(id());
        const auto probe = _probe;
        auto       child = _child;
        spawn([probe, child](qb::ScopedCoroContext ctx) mutable -> qb::io::async::task<void> {
            probe->waiter_started         = true;
            probe->waiter_started_unready = child.valid() && child.get() == nullptr;
            try {
                const bool result = co_await child.ready_async(ctx, qb::duration::zero());
                // These two observations are adjacent, with no suspension or actor dereference.
                probe->ready_answer       = result;
                probe->resolved_at_resume = child.get() != nullptr;
                ++probe->waiter_results;
            } catch (const qb::io::async::cancelled_error &) {
                probe->waiter_cancelled = true;
            }
            probe->waiter_finished = true;
            probe->waiter_sequence = ++probe->sequence;
            ctx.push<ReadyDeathFinished>();
        });
        co_return true;
    }

    void
    on(ReadyDeathMarker &) {
        _probe->marker_seen     = true;
        _probe->marker_sequence = ++_probe->sequence;
    }

    void
    on(ReadyDeathFinished &) {
        push<qb::KillEvent>(_child.id()); // also cleans a still-Activating cancellation control
        kill();
    }

    void
    on(qb::LoopEvent const &) final {
        ++_probe->ticks;
        if (_probe->marker_seen && _probe->waiter_started && !_probe->gate_opened) {
            if (_control == ReadyDeathControl::cancel) {
                auto scope = context().token();
                scope.cancel(); // only the waiter scope; child has its independent actor scope
            }
            _probe->gate_opened   = true;
            _probe->gate_sequence = ++_probe->sequence;
            _probe->init_gate.set();
        }
        // The core pumps completion and notifies activation waiters before this callback.
        // In this mode the replayed handler does not kill, so this callback is reached before reap.
        if (_control == ReadyDeathControl::death && !_kill_during_replay && _probe->init_finished && _probe->business_calls == 1
            && !_probe->waiter_finished && !_probe->killed_after_notification) {
            if (auto *live = _child.get()) {
                _probe->killed_after_notification = true;
                _probe->kill_sequence             = ++_probe->sequence;
                live->kill();
            } else {
                _probe->callback_window_missing = true;
            }
        }
        if (_probe->ticks >= 32 && !_probe->waiter_finished) {
            // Pass budget is a cleanup backstop, not the mechanism/ordering oracle.
            _probe->guard_exhausted = true;
            _probe->init_gate.set();
            broadcast<qb::KillEvent>();
            kill();
        }
    }
};

void
check_ready_death_window(bool kill_during_replay, ReadyDeathControl control = ReadyDeathControl::death) {
    const auto probe = std::make_shared<ReadyDeathWindowProbe>();
    qb::Main   main;
    main.addActor<ReadyDeathWindowDriver>(0, probe, kill_during_replay, control);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(probe->child_admitted);
    EXPECT_TRUE(probe->marker_seen);
    EXPECT_TRUE(probe->gate_opened);
    if (control != ReadyDeathControl::cancel) {
        EXPECT_TRUE(probe->init_finished);
        EXPECT_TRUE(probe->business_saw_finished_init);
    }
    EXPECT_TRUE(probe->waiter_started);
    EXPECT_TRUE(probe->waiter_started_unready);
    EXPECT_TRUE(probe->waiter_finished);
    EXPECT_EQ(probe->waiter_cancelled, control == ReadyDeathControl::cancel);
    EXPECT_FALSE(probe->callback_window_missing);
    EXPECT_FALSE(probe->guard_exhausted);
    EXPECT_EQ(probe->child_inits, 1u);
    EXPECT_EQ(probe->child_dtors, 1u);
    EXPECT_EQ(probe->waiter_results, control == ReadyDeathControl::cancel ? 0u : 1u);
    EXPECT_LT(probe->marker_sequence, probe->gate_sequence);
    if (control != ReadyDeathControl::cancel) {
        const bool healthy = control == ReadyDeathControl::healthy;
        EXPECT_EQ(probe->business_calls, 1u);
        EXPECT_EQ(probe->ready_answer, healthy);
        EXPECT_EQ(probe->resolved_at_resume, healthy);
        EXPECT_FALSE(probe->ready_answer && !probe->resolved_at_resume) << "ready_async true must imply an immediately resolvable handle";
        EXPECT_LT(probe->gate_sequence, probe->init_sequence);
        EXPECT_LT(probe->init_sequence, probe->business_sequence);
        if (healthy) {
            EXPECT_LT(probe->business_sequence, probe->waiter_sequence);
            EXPECT_LT(probe->waiter_sequence, probe->destructor_sequence);
        } else {
            EXPECT_LT(probe->business_sequence, probe->kill_sequence);
            EXPECT_LT(probe->kill_sequence, probe->destructor_sequence);
            EXPECT_LT(probe->destructor_sequence, probe->waiter_sequence);
        }
        EXPECT_EQ(probe->killed_during_replay, !healthy && kill_during_replay);
        EXPECT_EQ(probe->killed_after_notification, !healthy && !kill_during_replay);
    }
}

TEST(InitReadyAsync, ReadyResultRejectsChildKilledDuringStashReplay) {
    check_ready_death_window(true);
}

TEST(InitReadyAsync, ReadyResultRejectsChildKilledAfterNotificationBeforeResume) {
    check_ready_death_window(false);
}

TEST(InitReadyAsync, QB263HealthyPostReplayWaiterStillResolvesTrue) {
    check_ready_death_window(false, ReadyDeathControl::healthy);
}

TEST(InitReadyAsync, QB263CancelledWaiterReportsCancellationBeforeChildCleanup) {
    check_ready_death_window(false, ReadyDeathControl::cancel);
}

} // namespace init_ready_async_test

// ---------------------------------------------------------------------------------------------
// A core's teardown takes its activations out one at a time, in the order they began, each just before it dies, so
// that a dying frame still finds the activation it awaits (Huly QB-1284). A awaits B (and B awaits C in the chain). Each
// frame records, as it dies, what the core holds of the activation it awaited: its waiters (0: found, this frame's node
// already unlinked) or -1 (gone). A handler that throws tears the core down with every frame suspended: the frames die
// in the teardown, in the order the activations began. The engine's stop kills each actor in a pass first: its frame
// ends through its scope's cancellation, every activation still in the table, in the order of the kills.
// ---------------------------------------------------------------------------------------------
namespace teardown_order_test {

using namespace std::chrono_literals;

struct Death {
    char           name;
    std::ptrdiff_t awaited_waiters; ///< what the core held of the awaited activation as this frame died; -2: none awaited
};
std::vector<Death> g_deaths; // written by core 0 only, as the two below
int                g_waiting = 0;

/// Records, as its frame dies, the awaited activation's waiters (destroyed after the awaiter, declared before it).
struct Probe {
    char        name;
    qb::ActorId awaited{};
    ~Probe() {
        g_deaths.push_back({name, awaited.is_valid() ? qb::detail::activation_waiters(awaited) : -2});
    }
};

enum class Shape { a_before_b, b_before_a, chain };

class Last final : public qb::Actor { // C, or B when nothing follows it: suspended until the teardown
    const char _name;

public:
    explicit Last(char const name)
        : _name(name) {}
    qb::io::async::task<bool>
    onInit() override {
        Probe probe{_name};
        ++g_waiting;
        co_await context().sleep(30s);
        co_return true;
    }
};

class Middle final : public qb::Actor { // B in the chain: begins, then awaits C
public:
    qb::io::async::task<bool>
    onInit() override {
        Probe probe{'B'};
        co_await context().sleep(1ms); // B's activation began before C's
        auto c        = addRefActor<Last>('C');
        probe.awaited = c.id();
        ++g_waiting;
        co_await c.ready_async(context(), 30s);
        co_return true;
    }
};

qb::ActorHandle<Last> g_b; // B before A: B created by the Ender, A on a later pass

class First final : public qb::Actor { // A: awaits B
    const Shape _shape;

public:
    explicit First(Shape const shape)
        : _shape(shape) {}
    qb::io::async::task<bool>
    onInit() override {
        Probe probe{'A'};
        if (_shape == Shape::b_before_a) { // B's activation began before A's
            probe.awaited = g_b.id();
            ++g_waiting;
            co_await g_b.ready_async(context(), 30s);
            co_return true;
        }
        co_await context().sleep(1ms); // A's activation began first; B's (created now) after it
        if (_shape == Shape::chain) {
            auto b        = addRefActor<Middle>();
            probe.awaited = b.id();
            ++g_waiting;
            co_await b.ready_async(context(), 30s);
        } else {
            auto b        = addRefActor<Last>('B');
            probe.awaited = b.id();
            ++g_waiting;
            co_await b.ready_async(context(), 30s);
        }
        co_return true;
    }
};

class Ender final
    : public qb::Actor
    , public qb::ICallback {
    const Shape _shape;
    const int   _expected;
    const bool  _throw;
    int         _step = 0;

public:
    Ender(Shape const shape, int const expected, bool const by_throw)
        : _shape(shape)
        , _expected(expected)
        , _throw(by_throw) {}
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        if (_shape == Shape::b_before_a && _step == 0) {
            g_b   = addRefActor<Last>('B'); // B's activation begins
            _step = 1;
            return;
        }
        if (_shape == Shape::b_before_a && _step == 1) {
            if (g_waiting == 1) {
                _step = 2;
                addRefActor<First>(_shape); // then A's, awaiting B
            }
            return;
        }
        if (g_waiting != _expected)
            return;
        g_waiting = -1;
        g_b       = {};
        if (_throw)
            throw std::runtime_error("the core ends here, its activations suspended");
        qb::Main::stop();
    }
};

} // namespace teardown_order_test

TEST(InitReadyAsync, ATeardownTakesEachActivationOutAloneInTheOrderTheyBegan) {
    using namespace teardown_order_test;
    struct Expect {
        Shape              shape;
        int                waiting;
        std::vector<Death> deaths;
    };
    const std::vector<Expect> runs = {
        {Shape::a_before_b, 2, {{'A', 0}, {'B', -2}}},  // B found as A's frame dies, its waiter unlinked
        {Shape::b_before_a, 2, {{'B', -2}, {'A', -1}}}, // in the teardown, B died first, detaching A's waiter
        {Shape::chain, 3, {{'A', 0}, {'B', 0}, {'C', -2}}}
    }; // each found by the frame before it
    for (const bool by_throw : {false, true}) {
        for (auto const &run : runs) {
            SCOPED_TRACE(std::string(by_throw ? "a handler throws" : "the engine stops") + ", shape "
                         + std::to_string(static_cast<int>(run.shape)));
            g_deaths.clear();
            g_waiting = 0;
            {
                qb::Main main;
                if (run.shape != Shape::b_before_a)
                    main.addActor<First>(0, run.shape);
                main.addActor<Ender>(0, run.shape, run.waiting, by_throw);
                main.start(false);
                main.join();
                EXPECT_EQ(main.hasError(), by_throw);
            }
            auto expected = run.deaths;
            if (!by_throw) { // every frame ends before the teardown, each finding what it awaited, in the kills' order
                for (auto &death : expected)
                    death.awaited_waiters = death.awaited_waiters == -1 ? 0 : death.awaited_waiters;
                auto const by_name = [](Death const &l, Death const &r) {
                    return l.name < r.name;
                };
                std::sort(expected.begin(), expected.end(), by_name);
                std::sort(g_deaths.begin(), g_deaths.end(), by_name);
            }
            ASSERT_EQ(g_deaths.size(), expected.size());
            for (std::size_t k = 0; k < expected.size(); ++k) {
                EXPECT_EQ(g_deaths[k].name, expected[k].name) << "destroyed in the order the activations began";
                EXPECT_EQ(g_deaths[k].awaited_waiters, expected[k].awaited_waiters)
                    << g_deaths[k].name << ": what the core held of the activation it awaited, as its frame died";
            }
        }
    }
}

// The same teardown with memory the case owns, for AddressSanitizer: A's frame holds a waiter node on the heap, linked
// on B's activation through detail::activation_wait() and unlinked, as the awaiter unlinks its own, as the frame dies,
// then freed. A's activation began first; a handler that throws tears the core down with both suspended. B's activation
// must not reach the node after that: under a whole-table swap the unlink missed B, and B's destructor wrote into it.
namespace teardown_heap_test {

using namespace std::chrono_literals;

int g_waiting = 0; // core 0 only

struct HeapWaiter {
    qb::detail::activation_waiter *node = new qb::detail::activation_waiter{};
    ~HeapWaiter() {
        node->unlink();
        delete node;
    }
};

void
on_fire(void *, bool) noexcept {}

class Awaited final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(30s);
        co_return true;
    }
};

class Holder final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(1ms); // its activation began before B's
        auto       b = addRefActor<Awaited>();
        HeapWaiter waiter;
        EXPECT_EQ(qb::detail::activation_wait(b.id(), *waiter.node, &on_fire, nullptr), qb::detail::activation_state::activating);
        ++g_waiting;
        co_await context().sleep(30s);
        co_return true;
    }
};

class Thrower final
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        if (g_waiting == 1) {
            g_waiting = -1;
            throw std::runtime_error("the core ends here, both activations suspended");
        }
    }
};

} // namespace teardown_heap_test

TEST(InitReadyAsync, ATeardownLeavesNoWaiterNodeLinkedToMemoryItsFrameFreed) {
    using namespace teardown_heap_test;
    g_waiting = 0;
    qb::Main main;
    main.addActor<Holder>(0);
    main.addActor<Thrower>(0);
    main.start(false);
    main.join();
    EXPECT_TRUE(main.hasError());
    EXPECT_EQ(g_waiting, -1) << "the core was torn down with both activations suspended";
}

// ---------------------------------------------------------------------------------------------------------------------
// A wait on an actor that is still being added (Huly QB-1284): begun from its constructor or from the first part of its
// onInit(), before anything suspends, by a coroutine that runs there -- work that waits for its own actor. The actor is
// in no bank yet: the wait is told what becomes of it all the same, once, and its timeout runs from its beginning.
// ---------------------------------------------------------------------------------------------------------------------
namespace added_actor_wait_test {

using namespace std::chrono_literals;

enum class From { constructor, on_init };
enum class Becomes {
    active_at_once,  ///< its onInit() awaits nothing
    active_later,    ///< the same, after five passes
    refused_at_once, ///< its onInit() returns false, having awaited nothing
    refused_later,
    thrown,   ///< its onInit() throws, having awaited nothing
    killed,   ///< by itself, in the first part of its onInit()
    timed_out ///< its onInit() outlives the wait's timeout
};

struct OneWait { // core 0's thread
    From                      from;
    Becomes                   becomes;
    bool                      at_start;   ///< added before the engine starts, not by an actor at run time
    int                       told   = 0; ///< how many times the wait ended
    bool                      answer = false;
    bool                      ended  = false; ///< the driver saw it
    qb::io::async::task<void> wait{};         ///< the program's: no actor's end ends it
};
OneWait *g_run = nullptr;

class Added final : public qb::Actor {
    static qb::io::async::task<void>
    wait_for(qb::ActorHandle<Added> const me, qb::ScopedCoroContext const ctx) {
        const bool ok = co_await me.ready_async(ctx, g_run->becomes == Becomes::timed_out ? qb::duration(2ms) : qb::duration(600s));
        ++g_run->told;
        g_run->answer = ok;
    }
    void
    begin() {
        g_run->wait = wait_for(qb::ActorHandle<Added>(this), qb::ScopedCoroContext(this, qb::io::async::cancellation_token{}));
        g_run->wait.handle().resume();
        EXPECT_EQ(g_run->told, 0) << "told before anything was decided";
    }

public:
    Added() {
        if (g_run->from == From::constructor)
            begin();
    }
    qb::io::async::task<bool>
    onInit() override {
        if (g_run->from == From::on_init)
            begin();
        switch (g_run->becomes) {
            case Becomes::active_at_once:
                break;
            case Becomes::active_later:
            case Becomes::refused_later:
                for (int i = 0; i < 5; ++i)
                    co_await context().cancellation_point();
                EXPECT_EQ(g_run->told, 0) << "told while the onInit() runs";
                co_return g_run->becomes == Becomes::active_later;
            case Becomes::refused_at_once:
                co_return false;
            case Becomes::thrown:
                throw std::runtime_error("refused");
            case Becomes::killed:
                kill();
                break;
            case Becomes::timed_out:
                co_await context().until_cancelled();
                break;
        }
        co_return true;
    }
};

class Driver final
    : public qb::Actor
    , public qb::ICallback {
    int                                   _passes = 0;
    std::chrono::steady_clock::time_point _since{};

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++_passes == 1) {
            _since = std::chrono::steady_clock::now();
            if (!g_run->at_start)
                (void) addRefActor<Added>();
        }
        g_run->ended = g_run->told != 0;
        if (g_run->ended ? _passes > 32 : std::chrono::steady_clock::now() - _since > 60s) // the second: never told
            qb::Main::stop();
    }
};

TEST(InitReadyAsync, AWaitBegunWhileItsActorIsBeingAddedIsToldWhatBecomesOfIt) {
    struct Row {
        Becomes     becomes;
        bool        answer;
        bool        at_start; ///< the engine starts whatever it answers
        char const *name;
    };
    constexpr Row rows[] = {
        {Becomes::active_at_once, true, true, "active at once"},
        {Becomes::active_later, true, true, "active later"},
        {Becomes::refused_at_once, false, false, "refused at once"},
        {Becomes::refused_later, false, true, "refused later"},
        {Becomes::thrown, false, false, "thrown"},
        {Becomes::killed, false, true, "killed"},
        {Becomes::timed_out, false, true, "timed out"}
    };
    struct Way {
        From        from;
        bool        at_start;
        char const *name;
    };
    for (Way const &way :
         {Way{From::constructor, false, ", from its constructor"}, Way{From::on_init, false, ", from its onInit()"},
          Way{From::constructor, true, ", from its constructor, before the start"}}) // in its onInit() then it is in the core's table
        for (Row const &row : rows) {
            if (way.at_start && !row.at_start)
                continue;
            SCOPED_TRACE(std::string(row.name) + way.name);
            OneWait run{.from = way.from, .becomes = row.becomes, .at_start = way.at_start};
            g_run = &run;
            {
                qb::Main main;
                if (way.at_start)
                    main.addActor<Added>(0);
                main.addActor<Driver>(0);
                main.start(false);
                main.join();
                EXPECT_FALSE(main.hasError());
            }
            EXPECT_TRUE(run.ended) << "the wait never ended";
            EXPECT_EQ(run.told, 1);
            EXPECT_EQ(run.answer, row.answer);
            run.wait = {};
            g_run    = nullptr;
        }
}

} // namespace added_actor_wait_test
