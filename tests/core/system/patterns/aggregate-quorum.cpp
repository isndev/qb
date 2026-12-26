/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/aggregate-quorum.cpp
 * @brief Quorum scatter-gather: `qb::ask_quorum(ctx, targets, k, req, timeout)` — first K of N.
 *
 * `ask_quorum` fills the gap between `ask_any` (k = 1) and `ask_all` (k = N): it asks every target
 * and resolves with the FIRST `k` successful replies, in completion order. It throws `timeout_error`
 * (carrying the first underlying error) once the quorum becomes provably UNREACHABLE, and
 * `cancelled_error` if the asker is killed. Proven here against the running engine:
 *   - HAPPY PATH: 3-of-5 returns exactly k results whose sum is the responder-computed value;
 *   - UNREACHABLE: 2 repliers + 3 silent → quorum of 3 impossible → timeout_error, no result;
 *   - CANCEL: killed while parked on silent targets → cancelled_error (not timeout);
 *   - EDGES: k == 0 resolves immediately with an empty vector (no wait); k > n clamps to n;
 *   - REFUSED: a target that cannot be asked, for want of memory, is one that will not answer: the quorum ends;
 *   - FRAME RECLAIM: a completed quorum leaves the coroutine-frame allocator balanced (the awaiter
 *     plus all N collectors are reclaimed) — caught via the thread-local live_frames invariant.
 *
 * Outcomes are mirrored to atomics (size / sum / which exception) so a never-scheduled coroutine
 * cannot pass vacuously: a successful run asserts an exact size, the failure runs assert the exact
 * exception flag. Shutdown is event-driven (the asker stops the engine when ask_quorum resolves) or,
 * for the cancel test, the moment cancellation is observed.
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>
#include "../../shared/ProbeResponders.h"
#include "qb_test_global_allocation.h"

using namespace qb;
using namespace std::chrono_literals;
using qb::test::FastResponder;
using qb::test::Probe;
using qb::test::SilentResponder;

namespace {
std::atomic<int>  g_q_size{-1};
std::atomic<int>  g_q_sum{0};
std::atomic<bool> g_q_timeout{false};
std::atomic<bool> g_q_cancelled{false};
std::atomic<bool> g_q_ran{false}; // the asker coroutine reached a terminal state (ran-guard)

void
reset_quorum() {
    g_q_size.store(-1);
    g_q_sum.store(0);
    g_q_timeout.store(false);
    g_q_cancelled.store(false);
    g_q_ran.store(false);
}
} // namespace

class QuorumAsker : public qb::Actor {
    std::vector<qb::ActorId> _targets;
    std::size_t              _k;
    qb::duration             _timeout;
    bool                     _stop_on_done;

public:
    QuorumAsker(std::vector<qb::ActorId> targets, std::size_t k, qb::duration timeout, bool stop_on_done)
        : _targets(std::move(targets))
        , _k(k)
        , _timeout(timeout)
        , _stop_on_done(stop_on_done) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Probe>(*this);
        auto targets = _targets;
        auto k       = _k;
        auto to      = _timeout;
        auto stop    = _stop_on_done;
        spawn([targets, k, to, stop](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            try {
                auto r = co_await qb::ask_quorum(c, targets, k, Probe{10}, to);
                g_q_size.store(static_cast<int>(r.size()));
                int s = 0;
                for (auto const &e : r)
                    s += e.response;
                g_q_sum.store(s);
            } catch (const qb::io::async::timeout_error &) {
                g_q_timeout.store(true);
            } catch (const qb::io::async::cancelled_error &) {
                g_q_cancelled.store(true);
            }
            g_q_ran.store(true);
            if (stop)
                qb::Main::stop(); // event-driven shutdown for the self-resolving cases
        });
        co_return true;
    }
    void
    on(Probe &e) {
        resolve_ask(e);
    }
};

TEST(AskQuorum, ReturnsFirstKResults) {
    reset_quorum();
    qb::Main                 main;
    std::vector<qb::ActorId> targets;
    for (int i = 0; i < 5; ++i)
        targets.push_back(main.addActor<FastResponder>(0));
    main.addActor<QuorumAsker>(0, targets, /*k*/ 3, 60s, /*stop*/ true);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_q_ran.load()) << "the quorum asker coroutine must have run";
    EXPECT_EQ(g_q_size.load(), 3) << "exactly k results, no more";
    EXPECT_EQ(g_q_sum.load(), 3 * 11) << "each gathered response = seq(10)+1 = 11";
    EXPECT_FALSE(g_q_timeout.load());
    EXPECT_FALSE(g_q_cancelled.load());
}

TEST(AskQuorum, UnreachableThrowsTimeout) {
    reset_quorum();
    qb::Main                 main;
    std::vector<qb::ActorId> targets;
    targets.push_back(main.addActor<FastResponder>(0)); // 2 can answer …
    targets.push_back(main.addActor<FastResponder>(0));
    targets.push_back(main.addActor<SilentResponder>(0)); // … 3 never do → quorum of 3 impossible
    targets.push_back(main.addActor<SilentResponder>(0));
    targets.push_back(main.addActor<SilentResponder>(0));
    main.addActor<QuorumAsker>(0, targets, /*k*/ 3, 40ms, /*stop*/ true);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_q_ran.load());
    EXPECT_TRUE(g_q_timeout.load()) << "3 failures > N-k (2) → unreachable → timeout_error";
    EXPECT_EQ(g_q_size.load(), -1) << "no result delivered on an unreachable quorum";
}

// Kills the asker while it is parked on silent targets, then arms a generous backstop stop so a
// regression of the cancel path fails loudly via the assertions rather than hanging.
class QuorumKiller : public qb::Actor {
    qb::ActorId _victim;

public:
    explicit QuorumKiller(qb::ActorId v)
        : _victim(v) {}
    qb::io::async::task<bool>
    onInit() override {
        auto v = _victim;
        // Deliberate, and NOT the `[this]`-outlives-the-actor hazard: this helper is never a kill
        // target and never kills itself, so `this` is live whenever the timer fires; and a timer still
        // pending at teardown is reclaimed by listener::clear() WITHOUT firing. Must stay out-of-band:
        // it triggers the cancel under test. Do not convert to spawn + ctx.sleep.
        qb::io::async::callback([this, v] { push<qb::KillEvent>(v); }, 40ms); // kill while parked
        qb::io::async::callback([] { qb::Main::stop(); }, 2s);                // backstop only
        co_return true;
    }
};

TEST(AskQuorum, CancelledOnKill) {
    reset_quorum();
    qb::Main                 main;
    std::vector<qb::ActorId> targets;
    for (int i = 0; i < 3; ++i)
        targets.push_back(main.addActor<SilentResponder>(0)); // never answer (long timeout) → parked
    // stop=false: the asker must NOT stop the engine; cancellation observation drives shutdown.
    const auto asker = main.addActor<QuorumAsker>(0, targets, /*k*/ 2, 60s, /*stop*/ false);
    main.addActor<QuorumKiller>(0, asker);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_q_ran.load());
    EXPECT_TRUE(g_q_cancelled.load()) << "killed while waiting → cancelled_error";
    EXPECT_FALSE(g_q_timeout.load());
}

TEST(AskQuorum, ZeroKReturnsEmptyImmediately) {
    reset_quorum();
    qb::Main   main;
    const auto a = main.addActor<FastResponder>(0);
    const auto b = main.addActor<FastResponder>(0);
    main.addActor<QuorumAsker>(0, std::vector<qb::ActorId>{a, b}, /*k=*/0, 60s, /*stop*/ true);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_q_ran.load());
    EXPECT_EQ(g_q_size.load(), 0) << "k == 0 resolves immediately with nothing";
    EXPECT_FALSE(g_q_timeout.load()) << "…and does NOT wait out the window";
}

TEST(AskQuorum, KClampedToN) {
    reset_quorum();
    qb::Main   main;
    const auto a = main.addActor<FastResponder>(0);
    const auto b = main.addActor<FastResponder>(0);
    main.addActor<QuorumAsker>(0, std::vector<qb::ActorId>{a, b}, /*k=*/5, 60s, /*stop*/ true);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_q_ran.load());
    EXPECT_EQ(g_q_size.load(), 2) << "k > n clamps to n → both replies, no hang";
    EXPECT_EQ(g_q_sum.load(), 2 * 11);
    EXPECT_FALSE(g_q_timeout.load());
}

// ===========================================================================
// Destroy-while-parked: the ask_quorum awaiter is reclaimed (loses a when_any race) while its
// DETACHED per-target collectors live on. A collector that later decides the quorum must NOT
// quorum_wake() the freed ask_quorum frame. Pre-fix this was a heap-use-after-free in
// schedule_via_current (st->cont held the dead handle); the awaiter dtor now clears st->cont. The
// reclaimed frame is small (pooled → ASan masked in this build); the definitive proof is the
// pool-disabled standalone repro. This pins the path + that nothing hangs.
// ===========================================================================
namespace {
std::atomic<bool> g_q_reclaim_ran{false};
struct TriggerReply : qb::Event {};
} // namespace

class DeferredQuorumResponder : public qb::Actor {
    std::optional<qb::test::Probe> _pending;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::test::Probe>(*this);
        registerEvent<TriggerReply>(*this);
        co_return true;
    }
    void
    on(qb::test::Probe &p) {
        _pending = p; // store; answer only on TriggerReply (so the asker parks then loses the race)
    }
    void
    on(TriggerReply &) {
        if (_pending)
            qb::answer(*this, *_pending, [](qb::test::Probe const &r) { return r.seq + 1; });
    }
};

class ReclaimQuorumAsker : public qb::Actor {
    qb::ActorId _target;

public:
    explicit ReclaimQuorumAsker(qb::ActorId t)
        : _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::test::Probe>(*this);
        auto target = _target;
        spawn([target](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            std::vector<qb::ActorId> targets{target};
            // ask_quorum spawns a detached collector + parks; race it against a faster timer so the
            // quorum frame is reclaimed while parked (st->cont would dangle without the dtor fix).
            (void) co_await qb::io::async::when_any(qb::ask_quorum<qb::test::Probe>(c, targets, 1, qb::test::Probe{1}, 60s),
                                                    [](qb::ScopedCoroContext timer_context) -> qb::io::async::task<int> {
                                                        co_await timer_context.sleep(5ms);
                                                        co_return 99;
                                                    }(c));
            c.template push_to<TriggerReply>(target); // now make the collector's ask resolve → quorum_wake
            co_await c.sleep(80ms);
            g_q_reclaim_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(qb::test::Probe &e) {
        (void) resolve_ask(e);
    }
};

TEST(AskQuorum, ReclaimedWhileParkedNoUAF) {
    g_q_reclaim_ran.store(false);
    qb::Main   main;
    const auto target = main.addActor<DeferredQuorumResponder>(0);
    main.addActor<ReclaimQuorumAsker>(0, target);
    main.start(false);
    main.join(); // must not hang or crash — the reclaimed quorum frame is never resumed by the collector
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_q_reclaim_ran.load()) << "the asker coroutine must have run to completion";
}

TEST(AskQuorum, ReclaimsAllCoroutineFrames) {
    reset_quorum();
    // Single core → this thread is the worker; live_frames is ours to measure across the run.
    const long baseline = qb::io::async::detail::CoroutineFrameAllocator::live_frames;
    {
        qb::Main                 main;
        std::vector<qb::ActorId> targets;
        for (int i = 0; i < 5; ++i)
            targets.push_back(main.addActor<FastResponder>(0));
        main.addActor<QuorumAsker>(0, targets, /*k*/ 3, 60s, /*stop*/ true);
        main.start(false);
        main.join();
    }
    EXPECT_TRUE(g_q_ran.load());
    EXPECT_EQ(g_q_size.load(), 3);
    EXPECT_EQ(qb::io::async::detail::CoroutineFrameAllocator::live_frames, baseline)
        << "ask_quorum leaked coroutine frames (quorum awaiter + N collectors)";
}

// The quorum awaiter is neither copyable nor movable (Huly QB-1000): it parks its coroutine in the quorum state and
// its destructor detaches it, so a copy destroyed first detached the live wait. A compile-time oracle.
TEST(AskQuorum, AwaiterIsNeitherCopyableNorMovable) {
    using quorum_t = qb::detail::quorum_awaiter<Probe>;
    static_assert(!std::is_copy_constructible_v<quorum_t> && !std::is_move_constructible_v<quorum_t>);
    static_assert(!std::is_copy_assignable_v<quorum_t> && !std::is_move_assignable_v<quorum_t>);
}

// ===========================================================================
// Refused the memory to ask one target, a quorum counts it as one that will not answer: it goes on with the others, and ends
// when they are too few. It waited for ever, that target never asked and no timeout running (Huly QB-1284).
// ===========================================================================
namespace aggregate_quorum_test {
thread_local std::size_t refuse = 0; ///< n: this thread's n-th allocation from now is refused; 0: none is, or it was
} // namespace aggregate_quorum_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    return aggregate_quorum_test::refuse == 0 || --aggregate_quorum_test::refuse != 0;
}

/// Answers nothing, and counts what it was asked.
class SilentCounter : public qb::Actor {
public:
    static inline int asked = 0;

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Probe>(*this);
        co_return true;
    }
    void
    on(Probe &) {
        ++asked;
    }
};

/// Answers at once, and counts what they were asked, both of them together.
class FastCounter : public qb::Actor {
public:
    static inline int asked = 0;

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Probe>(*this);
        co_return true;
    }
    void
    on(Probe &p) {
        ++asked;
        qb::answer(*this, p, [](Probe const &r) { return r.seq + 1; });
    }
};

class QuorumRefused : public qb::Actor {
    qb::ActorId _silent, _fast, _other;

    static qb::io::async::task<void>
    arm(std::size_t nth) {
        aggregate_quorum_test::refuse = nth;
        co_return;
    }
    static qb::io::async::task<void>
    look() {
        reached = std::exchange(aggregate_quorum_test::refuse, 0) == 0;
        co_return;
    }
    /// Queued behind the coroutine that asks its quorum: what it queues runs behind what the quorum queued.
    static qb::io::async::task<void>
    look_behind() {
        qb::io::async::coro_scheduler().spawn(look());
        co_return;
    }

    enum class refused { nothing, once_queued, while_asking };
    void
    ask(std::vector<qb::ActorId> targets, refused what, std::size_t nth = 0) {
        spawn([targets = std::move(targets), what, nth](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            auto const mine = targets; // the frame's own
            if (what == refused::once_queued)
                qb::io::async::coro_scheduler().spawn(arm(nth)); // runs before what the quorum queues
            else if (what == refused::while_asking)
                aggregate_quorum_test::refuse = nth;
            try {
                answers = (co_await qb::ask_quorum(ctx, mine, 1, Probe{10}, 60s)).size();
            } catch (...) {
            }
            ++ended;
        });
        if (what != refused::nothing)
            qb::io::async::coro_scheduler().spawn(look_behind());
    }

public:
    static inline bool        reached = false;
    static inline std::size_t answers = 0;
    static inline int         ended = 0, without_one = 0;
    static inline bool        left_waiting = true;

    QuorumRefused(qb::ActorId silent, qb::ActorId fast, qb::ActorId other)
        : _silent(silent)
        , _fast(fast)
        , _other(other) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Probe>(*this);
        spawn([this](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            // A coroutine takes a frame kept from an earlier one while there is any: quorums left waiting take them all.
            constexpr int waiting = 256;
            for (int i = 0; i < waiting; ++i)
                ask({_silent}, refused::nothing);
            co_await ctx.sleep(1ms);
            ask({_silent}, refused::once_queued, 1);
            for (int turn = 0; turn < 200 && ended == 0 && SilentCounter::asked <= waiting; ++turn)
                co_await ctx.sleep(5ms);
            left_waiting = ended == 0 && SilentCounter::asked <= waiting;
            // Each allocation of a quorum in turn, two targets asked and one answer enough. Both answer: whichever is the one
            // not asked, the other ends the quorum. With a silent one left alone, it would wait, as it should.
            for (std::size_t nth = 1; nth <= 16; ++nth) {
                auto const before = ended, asked = FastCounter::asked;
                answers = 0;
                ask({_fast, _other}, refused::while_asking, nth);
                for (int turn = 0; turn < 200 && ended == before; ++turn)
                    co_await ctx.sleep(5ms);
                EXPECT_EQ(ended, before + 1) << "allocation " << nth << ": the quorum waits";
                without_one += reached && answers == 1 && FastCounter::asked == asked + 1;
            }
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Probe &e) {
        resolve_ask(e);
    }
};

TEST(AskQuorum, ATargetThatCannotBeAskedIsOneThatWillNotAnswer) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none refused";
#if defined(_MSC_VER) && defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    GTEST_SKIP() << "MSVC's debug standard library: an injected failure terminates inside it";
#endif
    QuorumRefused::ended = QuorumRefused::without_one = SilentCounter::asked = FastCounter::asked = 0;
    QuorumRefused::left_waiting                                                                   = true;
    qb::Main   main;
    auto const silent = main.addActor<SilentCounter>(0);
    auto const fast   = main.addActor<FastCounter>(0);
    auto const other  = main.addActor<FastCounter>(0);
    main.addActor<QuorumRefused>(0, silent, fast, other);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_FALSE(QuorumRefused::left_waiting) << "the quorum waits for a target nobody asked";
    EXPECT_GE(QuorumRefused::without_one, 1) << "no quorum went on without the target it could not ask";
}
