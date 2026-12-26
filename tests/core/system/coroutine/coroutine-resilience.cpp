/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/coroutine/coroutine-resilience.cpp
 * @brief The resilience combinators on the running engine: `qb::ask_retry` + `qb::ask_guarded`.
 *
 * The pure `CircuitBreaker` state machine is unit-tested in unit/patterns/circuit-breaker.cpp.
 * This is the *engine half*: the two free functions that drive real cross-actor `ask` round-trips
 * under `qb::Main` (qb/core/patterns/resilience.h). Each scenario is proven against framework-
 * observable truth, never wall-clock timing:
 *
 *   ask_retry
 *     - succeeds on the first try (no spurious retry);
 *     - succeeds after N transient timeouts (the flaky dependency eventually answers);
 *     - exhausts its attempts and throws `timeout_error` (and asks EXACTLY max_attempts times);
 *     - GROWS its backoff between attempts — proven by the responder's own arrival timestamps
 *       (each gap is at least the ask timeout plus that attempt's backoff, a LOWER bound the
 *       engine's timers can only overshoot), not by a sleep;
 *     - a kill aborts the retry loop with `cancelled_error`.
 *
 *   ask_guarded (CircuitBreaker-protected ask)
 *     - closed: passes every call through, breaker stays closed;
 *     - trips open after the failure threshold, then fails fast with `circuit_open_error`
 *       (EXACT counts: threshold timeouts, the rest open-rejected, breaker ends open);
 *     - half-open recovery: an open breaker admits one trial after cooldown; once the dependency
 *       is healthy that trial succeeds and CLOSES the breaker (the engine recovery path);
 *     - a kill is NOT counted as a breaker failure (failure_count stays 0, breaker stays closed).
 *
 * De-flaking: every in-coroutine `EXPECT_*` is paired with a post-`join()` `g_*_ran` guard so a
 * never-scheduled coroutine cannot pass the test vacuously; shutdown is event-driven (a control
 * event / a counter reached / the shared KillThenStopHelper), and the only timing constants are
 * the centralized retry tunables below — chosen with wide margins, with the ctest TIMEOUT as the
 * sole wall-clock backstop (no tight EXPECT_LT is ever used as an oracle).
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite, and reports no teardown
 * residual of a cross-core or detached ask (Huly QB-1246).
 *
 * Promoted from the engine half of the former test-actor-coroutine-resilience.cpp; responders and
 * the kill-then-stop driver are hoisted to shared/AskResponders.h (single source of truth).
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>

#include "../../shared/AskResponders.h"

using namespace qb;
using namespace std::chrono_literals;

using qb::test::Echoer;
using qb::test::FlakyMarket;
using qb::test::KillThenStopHelper;
using qb::test::Ping;
using qb::test::SilentMarket;

namespace {

// --- Centralized timing tunables (wide-margin; the ctest TIMEOUT is the real backstop) ---------

/// Per-attempt ask timeout — long enough that a *responding* dependency never spuriously times out,
/// short enough that an exhausting retry sequence stays well under the ctest timeout.
constexpr auto kAskTimeout = 40ms;

/// Deadline for an ask that MUST succeed against a healthy dependency (the calls a closed breaker
/// passes through, the half-open recovery trial): only a hang reaches it. Deliberately far larger
/// than @ref kAskTimeout: that one is sized to EXPIRE against a silent peer, which is the opposite
/// requirement. Reusing it made a success-path assertion depend on the machine completing an actor
/// round trip within 40ms — a property of the runner, not of the code under test, and one a loaded
/// Windows CI runner does not hold.
constexpr auto kRecoveryAskTimeout = 60s;

/// First backoff and growth factor. With multiplier 2 and a 320ms cap, the first few inter-attempt
/// gaps are ~20ms, ~40ms, ~80ms — comfortably distinguishable by the VirtualCore clock.
constexpr auto   kBackoff    = 20ms;
constexpr double kMultiplier = 2.0;
constexpr auto   kMaxBackoff = 320ms;

/// How far under `kAskTimeout + backoff_n` an inter-arrival gap may measure and still pass
/// (BackoffGrowsBetweenAttempts). It must stay STRICTLY below `kBackoff`: an engine whose backoff
/// never grows arrives every 60ms, and the third bound (`40 + 80 - slack`) rejects that only while
/// `slack < 20ms`. What it absorbs: the same-core delivery delay between the retry's send and the
/// responder's handler (microseconds), and the event loop's clock TICK -- on Windows the loop reads
/// `GetSystemTimeAsFileTime`, which advances once per system tick (1ms inside a qb process,
/// `sys__socket.cpp`'s `timeBeginPeriod(1)`), so a timer armed late in a tick fires up to one tick
/// early against the steady clock (measured: gap0 59.35ms on a 60ms nominal). 10ms is ten of those
/// ticks and half the smallest step the bound must still distinguish.
constexpr auto kGapSlack = 10ms;

/// Delay before the kill-then-stop driver fires (interrupts an in-flight ask) and then stops.
constexpr auto kKillAfter = 25ms;
constexpr auto kStopAfter = 400ms;

[[nodiscard]] qb::retry_policy
make_policy(int attempts) {
    qb::retry_policy p;
    p.max_attempts = attempts;
    p.backoff      = kBackoff;
    p.multiplier   = kMultiplier;
    p.max_backoff  = kMaxBackoff;
    p.jitter       = 0.0; // deterministic growth: jitter is tested separately (it only shrinks waits)
    return p;
}

} // namespace

// ===========================================================================
// ask_retry
// ===========================================================================

namespace {
std::atomic<int>  g_retry_result{-1};
std::atomic<bool> g_retry_timed_out{false};
std::atomic<bool> g_retry_cancelled{false};
std::atomic<bool> g_retry_ran{false};

void
reset_retry_flags() {
    g_retry_result.store(-1);
    g_retry_timed_out.store(false);
    g_retry_cancelled.store(false);
    g_retry_ran.store(false);
}
} // namespace

// Drives one ask_retry against a target, recording the outcome and a ran-guard, then stops cleanly.
class RetryClient : public qb::Actor {
    qb::ActorId _target;
    int         _attempts;

public:
    RetryClient(qb::ActorId t, int attempts)
        : _target(t)
        , _attempts(attempts) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto t        = _target;
        auto attempts = _attempts;
        spawn([t, attempts](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            try {
                // MSVC 19.51 with /O2 and ASan needs the policy made before the transfer (C4737).
                const auto policy = make_policy(attempts);
                auto       r      = co_await qb::ask_retry(ctx, t, Ping{7}, kAskTimeout, policy);
                g_retry_result.store(r.response);
            } catch (const qb::io::async::timeout_error &) {
                g_retry_timed_out.store(true);
            }
            g_retry_ran.store(true); // proves the coroutine actually reached its end
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskRetry, SucceedsFirstTry) {
    reset_retry_flags();
    qb::Main main;
    auto     echo = main.addActor<Echoer>(0);
    main.addActor<RetryClient>(0, echo, 3);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_retry_ran.load()) << "the retry coroutine must have run to completion";
    EXPECT_EQ(g_retry_result.load(), 14) << "7 * 2, answered on the first attempt";
    EXPECT_FALSE(g_retry_timed_out.load());
}

TEST(ActorAskRetry, SucceedsAfterTransientTimeouts) {
    reset_retry_flags();
    qb::Main main;
    auto     flaky = main.addActor<FlakyMarket>(0, /*reply_on=*/3); // answers only the 3rd attempt
    main.addActor<RetryClient>(0, flaky, 5);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_retry_ran.load());
    EXPECT_EQ(g_retry_result.load(), 14) << "eventually answered after 2 transient timeouts";
    EXPECT_FALSE(g_retry_timed_out.load());
}

TEST(ActorAskRetry, ExhaustsAndThrowsTimeout) {
    reset_retry_flags();
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    main.addActor<RetryClient>(0, silent, 3);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_retry_ran.load());
    EXPECT_TRUE(g_retry_timed_out.load()) << "all attempts timed out -> timeout_error propagated";
    EXPECT_EQ(g_retry_result.load(), -1) << "no value was ever produced";
}

// --- Backoff actually GROWS between retries ------------------------------------------------------
//
// Two oracles, deliberately split, because they answer different questions and only one of them can
// be made load-insensitive:
//
//   1. BackoffScheduleGrowsAndClamps — the SCHEDULE itself. `ask_retry` advances its wait by
//      `qb::detail::grow_backoff(current, multiplier, max_backoff)` (resilience.h), so the series is
//      a deterministic property of the policy. Asserting it reads no clock at all and therefore
//      cannot be perturbed by the runner. This is the primary oracle for "the backoff grows".
//
//   2. BackoffGrowsBetweenAttempts — that the ENGINE actually applies it, via the arrival timeline.
//      This one is a clock measurement, so it asserts only what load can never falsify: each gap
//      is AT LEAST the ask timeout plus that attempt's backoff. A timer never fires early, and a
//      loaded runner can only make a gap LONGER. See the note on that test.
//
// Why the split, recorded so this is not rediscovered a fourth time: the arrival gaps are
// `ask_timeout + backoff_n`, i.e. ~60/80/120ms here, and any comparison BETWEEN gaps rests on the
// runner not stretching one of them by more than the difference. Comparing ADJACENT gaps has a
// margin of exactly `kBackoff` = 20ms; measured on a loaded 4-core VM (150 samples taken while the
// system tier ran at -j4) that margin fell to **0.21ms**, and it later went negative for real in a
// `-j4` lane (83.9 vs 91.2ms). Comparing FIRST against LAST widened the margin to 60ms — and that
// went negative too, on the first ctest pass over a freshly built Windows tree at -j4 (four engines
// pinning their core 0 to CPU 0): gaps of 134/210/120 ms and 176/142/162 ms, the first gap stretched
// by 74-116 ms of runner delay on a 60 ms nominal. There is no margin a difference can be given that
// a runner cannot exceed, which is why the assertion is a lower bound now.
//
// The lower bound was rejected once before, for a real reason that has since been removed:
// `Actor::time()` is sampled once per VirtualCore loop turn, so an arrival stamped with it could
// come in UNDER its true elapsed time by the whole turn (gap0 measured 53.2ms against 60ms nominal
// on that loaded VM). `FlakyMarket::ArrivalLog` stamps with `qb::mono_now()` read INSIDE the
// handler now (AskResponders.h), so a gap is late only by the same-core delivery delay between the
// retry's send and the responder's handler -- microseconds, unless the thread is preempted at that
// exact instant, which `kGapSlack` absorbs.
//
// This is the third time this class has bitten this file; the first is recorded at
// `kRecoveryAskTimeout` above. Raising the constants was rejected each time: it makes the test
// slower and leaves it fragile, just less often — which is exactly what produced that earlier note.

// The schedule `ask_retry` consumes, asserted directly — no clock, no engine, no load sensitivity.
// `grow_backoff` is the exact call resilience.h makes between attempts, so this is the real series
// and not a restatement of the arithmetic.
TEST(ActorAskRetry, BackoffScheduleGrowsAndClamps) {
    const auto                policy = make_policy(8);
    std::vector<qb::duration> schedule;
    qb::duration              wait = policy.backoff;
    for (int i = 0; i < 8; ++i) {
        schedule.push_back(wait);
        wait = qb::detail::grow_backoff(wait, policy.multiplier, policy.max_backoff);
    }

    ASSERT_EQ(schedule.front(), kBackoff) << "the first wait is policy.backoff verbatim";
    // Strictly increasing, doubling, until the cap is reached.
    for (std::size_t i = 1; i < schedule.size(); ++i) {
        if (schedule[i - 1] == kMaxBackoff)
            break;
        EXPECT_GT(schedule[i], schedule[i - 1]) << "backoff " << i << " must exceed backoff " << (i - 1) << " (multiplier > 1)";
        EXPECT_EQ(schedule[i], (std::min) (schedule[i - 1] * 2, qb::duration{kMaxBackoff})) << "multiplier 2, clamped at max_backoff";
    }
    // The cap is reached and then held exactly — never exceeded, never resumed growing.
    EXPECT_EQ(schedule[4], qb::duration{kMaxBackoff}) << "20->40->80->160->320ms hits the cap";
    for (std::size_t i = 4; i < schedule.size(); ++i)
        EXPECT_EQ(schedule[i], qb::duration{kMaxBackoff}) << "backoff " << i << " stays clamped";
}

namespace {
std::atomic<bool>         g_grow_ran{false};
std::atomic<std::int64_t> g_grow_elapsed_ns{0};
} // namespace

// Asker that exhausts a multi-attempt retry against a flaky target, then stops once the loop is done.
class BackoffProbeClient : public qb::Actor {
    qb::ActorId _target;
    int         _attempts;

public:
    BackoffProbeClient(qb::ActorId t, int attempts)
        : _target(t)
        , _attempts(attempts) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto t        = _target;
        auto attempts = _attempts;
        spawn([t, attempts](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto started = qb::mono_now();
            try {
                const auto policy = make_policy(attempts);
                co_await qb::ask_retry(ctx, t, Ping{1}, kAskTimeout, policy);
            } catch (const qb::io::async::timeout_error &) {
                // expected: the target never answers within the budget
            }
            g_grow_elapsed_ns.store((qb::mono_now() - started).count());
            g_grow_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskRetry, BackoffGrowsBetweenAttempts) {
    g_grow_ran.store(false);
    // Caller-owned timeline; the responder fills it on core 0, we read it after join() (happens-before).
    FlakyMarket::ArrivalLog log;
    qb::Main                main;
    // reply_on far beyond max_attempts -> never answers; we get one arrival per attempt.
    auto flaky = main.addActor<FlakyMarket>(0, /*reply_on=*/100, &log);
    main.addActor<BackoffProbeClient>(0, flaky, /*attempts=*/4); // 4 arrivals -> 3 gaps
    main.start(false);
    main.join();

    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_grow_ran.load());
    EXPECT_EQ(log.count(), 4u) << "ask_retry must send exactly max_attempts requests";

    // Measure the entire operation from before its first arm to the final timeout.
    // Arrival-to-arrival gaps can shrink when a request's delivery is delayed.
    // The pure schedule test above independently pins each growth/clamp step.
    qb::duration minimum = 4 * kAskTimeout;
    auto         backoff = qb::duration{kBackoff};
    for (int attempt = 1; attempt < 4; ++attempt) {
        minimum += backoff;
        backoff = qb::detail::grow_backoff(backoff, kMultiplier, qb::duration{kMaxBackoff});
    }
    EXPECT_GE(g_grow_elapsed_ns.load(), (minimum - kGapSlack).count());
}

// --- A kill aborts the retry loop with cancelled_error -------------------------------------------

namespace {
std::atomic<bool> g_retry_cancel_ran{false};
} // namespace

// Retries forever against a silent target; the shared KillThenStopHelper kills it mid-wait.
class RetryCancelClient : public qb::Actor {
    qb::ActorId _target;

public:
    explicit RetryCancelClient(qb::ActorId t)
        : _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto t = _target;
        spawn([t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            try {
                // A long per-attempt timeout + many attempts: we are killed long before it exhausts.
                const auto policy = make_policy(50);
                co_await qb::ask_retry(ctx, t, Ping{1}, 100ms, policy);
            } catch (const qb::io::async::cancelled_error &) {
                g_retry_cancelled.store(true);
            }
            g_retry_cancel_ran.store(true);
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskRetry, CancelledOnKillAbortsRetries) {
    g_retry_cancelled.store(false);
    g_retry_cancel_ran.store(false);
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    auto     client = main.addActor<RetryCancelClient>(0, silent);
    main.addActor<KillThenStopHelper<>>(0, client, kKillAfter, kStopAfter);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_retry_cancel_ran.load()) << "the retry coroutine must have unwound";
    EXPECT_TRUE(g_retry_cancelled.load()) << "the kill must surface as cancelled_error, aborting retries";
}

// ===========================================================================
// ask_guarded (CircuitBreaker-protected ask)
// ===========================================================================

namespace {
std::atomic<int>  g_guard_success{0};
std::atomic<int>  g_guard_timeout{0};
std::atomic<int>  g_guard_open{0};
std::atomic<bool> g_guard_cancelled{false};
std::atomic<bool> g_guard_ran{false};

void
reset_guard_flags() {
    g_guard_success.store(0);
    g_guard_timeout.store(0);
    g_guard_open.store(0);
    g_guard_cancelled.store(false);
    g_guard_ran.store(false);
}

using State = qb::CircuitBreaker::State;
} // namespace

// Issues N guarded asks in a loop, tallying success / open-rejection / timeout, then stops.
class GuardClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;
    int                                 _calls;
    qb::duration                        _timeout;

public:
    GuardClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t, int calls, qb::duration timeout)
        : _breaker(std::move(b))
        , _target(t)
        , _calls(calls)
        , _timeout(timeout) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        auto n = _calls;
        auto d = _timeout;
        spawn([b, t, n, d](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            for (int i = 0; i < n; ++i) {
                try {
                    auto r = co_await qb::ask_guarded(ctx, b, t, Ping{i}, d);
                    (void) r;
                    g_guard_success.fetch_add(1);
                } catch (const qb::circuit_open_error &) {
                    g_guard_open.fetch_add(1);
                } catch (const qb::io::async::timeout_error &) {
                    g_guard_timeout.fetch_add(1);
                }
            }
            g_guard_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, ClosedPassesThrough) {
    reset_guard_flags();
    auto     breaker = std::make_shared<qb::CircuitBreaker>(2u, 10s);
    qb::Main main;
    auto     echo = main.addActor<Echoer>(0);
    main.addActor<GuardClient>(0, breaker, echo, 3, kRecoveryAskTimeout);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_guard_ran.load());
    EXPECT_EQ(g_guard_success.load(), 3) << "every closed-breaker call passes through";
    EXPECT_EQ(g_guard_open.load(), 0);
    EXPECT_EQ(g_guard_timeout.load(), 0);
    EXPECT_EQ(breaker->state(), State::closed);
    EXPECT_EQ(breaker->failure_count(), 0u);
}

TEST(ActorAskGuarded, TripsOpenThenFailsFast) {
    reset_guard_flags();
    auto     breaker = std::make_shared<qb::CircuitBreaker>(2u, 10s); // opens after 2 failures
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    main.addActor<GuardClient>(0, breaker, silent, 4, kAskTimeout); // 2 timeouts trip it, next 2 fail fast
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_guard_ran.load());
    EXPECT_EQ(g_guard_success.load(), 0);
    EXPECT_EQ(g_guard_timeout.load(), 2) << "first two attempts actually time out (request sent)";
    EXPECT_EQ(g_guard_open.load(), 2) << "remaining two fail fast with circuit_open_error (no request)";
    EXPECT_EQ(breaker->state(), State::open);
}

// --- NEW: half-open -> recovery path on the running engine ---------------------------------------
//
// A breaker with a SHORT cooldown is tripped open by real timeouts against a silent dependency;
// once the cooldown elapses it admits one half-open trial, and because the dependency is now
// healthy that trial SUCCEEDS and closes the breaker. The oracle is the breaker's own observable
// state after join() (closed) plus an explicit "the recovery call returned a real value", not any
// wall-clock measurement. A FlakyMarket that answers from the (threshold+1)-th request onward is
// the dependency: the first `threshold` requests are dropped (tripping the breaker), and the
// half-open trial after cooldown is answered.

namespace {
std::atomic<int>  g_recover_success{0};
std::atomic<int>  g_recover_timeout{0};
std::atomic<int>  g_recover_open{0};
std::atomic<int>  g_recover_value{-1};
std::atomic<bool> g_recover_ran{false};
} // namespace

// Repeatedly guarded-asks the same target; sleeps a cooldown-spanning interval between bursts so the
// open breaker gets a chance to half-open and recover once the dependency is answering.
class RecoveryClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;
    unsigned                            _threshold;
    qb::duration                        _cooldown;

public:
    RecoveryClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t, unsigned threshold, qb::duration cooldown)
        : _breaker(std::move(b))
        , _target(t)
        , _threshold(threshold)
        , _cooldown(cooldown) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b         = _breaker;
        auto t         = _target;
        auto threshold = _threshold;
        auto cooldown  = _cooldown;
        spawn([b, t, threshold, cooldown](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            // Phase 1: drive `threshold` failures to trip the breaker open.
            for (unsigned i = 0; i < threshold; ++i) {
                try {
                    co_await qb::ask_guarded(ctx, b, t, Ping{static_cast<int>(i)}, kAskTimeout);
                    g_recover_success.fetch_add(1);
                } catch (const qb::circuit_open_error &) {
                    g_recover_open.fetch_add(1);
                } catch (const qb::io::async::timeout_error &) {
                    g_recover_timeout.fetch_add(1);
                }
            }
            // The breaker must be open now (event-observable, not timing).
            EXPECT_EQ(b->state(), State::open) << "threshold timeouts must have tripped the breaker open";

            // Phase 2: wait past the cooldown (cancellation-aware), then a single guarded ask must
            // be admitted as the half-open trial and, with the dependency now healthy, succeed and
            // close the breaker.
            co_await ctx.sleep(cooldown + 50ms);
            try {
                // A GENEROUS deadline here, deliberately unlike phase 1. The two phases want
                // opposite things from the same constant: phase 1 needs `kAskTimeout` (40ms) to
                // EXPIRE against a silent dependency, which is what trips the breaker; phase 2 needs
                // this ask to SUCCEED against a healthy one. Reusing 40ms made phase 2 assert that
                // the machine completes an actor round trip within 40ms -- a property of the runner,
                // not of the circuit breaker. On a loaded Windows CI runner it does not, and the
                // trial timed out with the dependency answering normally (observed:
                // g_recover_value == -1 instead of 1554). What this phase actually pins is that an
                // open breaker ADMITS one trial after the cooldown and closes on its success; the
                // deadline only has to be long enough not to be the thing under test.
                auto r = co_await qb::ask_guarded(ctx, b, t, Ping{777}, kRecoveryAskTimeout);
                g_recover_value.store(r.response);
                g_recover_success.fetch_add(1);
            } catch (const qb::circuit_open_error &) {
                g_recover_open.fetch_add(1);
            } catch (const qb::io::async::timeout_error &) {
                g_recover_timeout.fetch_add(1);
            }
            g_recover_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, HalfOpenTrialRecoversAndCloses) {
    g_recover_success.store(0);
    g_recover_timeout.store(0);
    g_recover_open.store(0);
    g_recover_value.store(-1);
    g_recover_ran.store(false);

    constexpr unsigned threshold = 2u;
    constexpr auto     cooldown  = 60ms;
    auto               breaker   = std::make_shared<qb::CircuitBreaker>(threshold, cooldown);

    qb::Main main;
    // Drops the first `threshold` requests (tripping the breaker), answers from the next on.
    auto flaky = main.addActor<FlakyMarket>(0, /*reply_on=*/static_cast<int>(threshold) + 1);
    main.addActor<RecoveryClient>(0, breaker, flaky, threshold, cooldown);
    main.start(false);
    main.join();

    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_recover_ran.load()) << "the recovery coroutine must have run to completion";
    EXPECT_EQ(g_recover_timeout.load(), static_cast<int>(threshold)) << "exactly `threshold` real timeouts trip it";
    EXPECT_EQ(g_recover_value.load(), 777 * 2) << "the half-open trial returned the dependency's real reply";
    EXPECT_EQ(g_recover_success.load(), 1) << "only the post-cooldown trial succeeded";
    EXPECT_EQ(breaker->state(), State::closed) << "a successful half-open trial closes the breaker";
    EXPECT_EQ(breaker->failure_count(), 0u);
}

// --- A kill is NOT counted as a breaker failure --------------------------------------------------

namespace {
std::atomic<bool> g_guard_cancel_ran{false};
} // namespace

// Single guarded ask against a silent target with a long timeout; the shared driver kills it mid-wait.
class GuardCancelClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;

public:
    GuardCancelClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t)
        : _breaker(std::move(b))
        , _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        spawn([b, t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            try {
                co_await qb::ask_guarded(ctx, b, t, Ping{0}, 60s); // long wait -> killed first
            } catch (const qb::io::async::cancelled_error &) {
                g_guard_cancelled.store(true);
            }
            g_guard_cancel_ran.store(true);
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, CancelledIsNotCountedAsFailure) {
    g_guard_cancelled.store(false);
    g_guard_cancel_ran.store(false);
    auto     breaker = std::make_shared<qb::CircuitBreaker>(5u, 10s);
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    auto     client = main.addActor<GuardCancelClient>(0, breaker, silent);
    main.addActor<KillThenStopHelper<>>(0, client, kKillAfter, kStopAfter);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_guard_cancel_ran.load()) << "the guarded coroutine must have unwound";
    EXPECT_TRUE(g_guard_cancelled.load()) << "the kill surfaces as cancelled_error";
    EXPECT_EQ(breaker->failure_count(), 0u) << "a kill must NOT count as a breaker failure";
    EXPECT_EQ(breaker->state(), State::closed) << "the breaker stays closed after a cancelled trial";
}

// --- The half-open trial is owned by the call that holds it (Huly QB-297) -------------------------
//
// A half-open breaker admits ONE trial and refuses everything until that trial gives a verdict --
// on_success, on_failure -- or is released. A kill reaches ask_guarded's catch (cancelled_error) and
// released it. A frame DESTROYED while parked -- a when_any / race loser, a with_deadline expiry, a
// torn-down scope -- runs destructors, not catch blocks: the trial was never released, the breaker
// stayed half-open and refused every later call, for good. And the release a kill did make was
// nobody's in particular: a call admitted while the breaker was CLOSED, killed while someone else's
// trial was in flight, re-opened the breaker under that trial.

namespace {
std::atomic<bool> g_trial_race_ran{false};
std::atomic<int>  g_trial_race_winner{-1};
std::atomic<int>  g_trial_state_after_race{-1};
std::atomic<bool> g_trial_fresh_after_cooldown{false};
} // namespace

// Trips the breaker (threshold 1), then races the half-open trial -- a guarded ask to a silent target
// -- against a branch that wins after 5 ms: the trial's frame is destroyed parked inside the ask.
class TrialRaceClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;

public:
    TrialRaceClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t)
        : _breaker(std::move(b))
        , _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        spawn([b, t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto t0 = qb::detail::mono_nanos(); // the breaker's clock: the one ask_guarded reads (since 3.4)
            b->on_failure(t0);                        // threshold 1: open now; the cooldown is driven past below
            auto trial = [](qb::ScopedCoroContext c, std::shared_ptr<qb::CircuitBreaker> br, qb::ActorId tg) -> qb::io::async::task<int> {
                auto r = co_await qb::ask_guarded(c, br, tg, Ping{1}, 10s); // the silent target never answers
                co_return r.response;
            };
            auto fast = [](qb::ScopedCoroContext c) -> qb::io::async::task<int> {
                co_await c.sleep(5ms);
                co_return 7;
            };
            // The trial runs first (it is the half-open admission), parks in its ask, and loses.
            auto r = co_await qb::io::async::when_any(trial(ctx, b, t), fast(ctx));
            g_trial_race_winner.store(static_cast<int>(r.index));
            g_trial_state_after_race.store(static_cast<int>(b->state()));
            // A cooldown later, the breaker must admit a fresh trial: it is not wedged half-open.
            g_trial_fresh_after_cooldown.store(b->allow(t0 + static_cast<std::uint64_t>(std::chrono::nanoseconds(1h).count())));
            g_trial_race_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, HalfOpenTrialDestroyedAsARaceLoserReleasesTheBreaker) {
    g_trial_race_ran.store(false);
    g_trial_race_winner.store(-1);
    g_trial_state_after_race.store(-1);
    g_trial_fresh_after_cooldown.store(false);
    auto     breaker = std::make_shared<qb::CircuitBreaker>(1u, qb::duration::zero());
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    main.addActor<TrialRaceClient>(0, breaker, silent);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_trial_race_ran.load()) << "the race coroutine must have run to completion";
    EXPECT_EQ(g_trial_race_winner.load(), 1) << "the fast branch wins; the parked trial is the reclaimed loser";
    EXPECT_EQ(g_trial_state_after_race.load(), static_cast<int>(State::open))
        << "a trial destroyed without a verdict must be released (open, cooldown re-armed), not left half-open (QB-297)";
    EXPECT_TRUE(g_trial_fresh_after_cooldown.load()) << "after the cooldown the breaker admits a fresh trial: it is not wedged";
}

namespace {
std::atomic<bool> g_foreign_cancel_ran{false};
std::atomic<bool> g_foreign_cancel_cancelled{false};
} // namespace

// Coroutine A is admitted while the breaker is CLOSED and parks on a silent target. Coroutine B then
// drives the breaker open and through its cooldown, so the breaker is half-open on a trial that is
// not A's. The actor is killed: A unwinds through cancelled_error, and must leave that trial alone.
class ForeignTrialClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;

public:
    ForeignTrialClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t)
        : _breaker(std::move(b))
        , _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        spawn([b, t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { // A: runs first
            try {
                co_await qb::ask_guarded(ctx, b, t, Ping{0}, 10s);
            } catch (const qb::io::async::cancelled_error &) {
                g_foreign_cancel_cancelled.store(true);
            }
            g_foreign_cancel_ran.store(true);
        });
        spawn([b](qb::ScopedCoroContext) -> qb::io::async::task<void> { // B: someone else's trial
            const auto now = qb::detail::mono_nanos();                  // the breaker's clock: the one ask_guarded reads (since 3.4)
            b->on_failure(now);                                         // open
            EXPECT_TRUE(b->allow(now + static_cast<std::uint64_t>(std::chrono::nanoseconds(10s).count()))); // half-open
            co_return;
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, ACallAdmittedWhileClosedNeverReleasesAnotherCallsTrial) {
    g_foreign_cancel_ran.store(false);
    g_foreign_cancel_cancelled.store(false);
    auto     breaker = std::make_shared<qb::CircuitBreaker>(1u, 10s);
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    auto     client = main.addActor<ForeignTrialClient>(0, breaker, silent);
    main.addActor<KillThenStopHelper<>>(0, client, kKillAfter, kStopAfter);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_foreign_cancel_ran.load()) << "the closed-state call must have unwound";
    EXPECT_TRUE(g_foreign_cancel_cancelled.load()) << "the kill surfaces as cancelled_error";
    EXPECT_EQ(breaker->state(), State::half_open)
        << "a call admitted while CLOSED holds no trial: its cancellation must not release the trial in flight (QB-297)";
}

// --- QB-1199: ask_guarded reads the monotonic clock at the call ---------------------------------
//
// A breaker's caller may also drive it by hand, with a reading of `qb::mono_now()` taken when it
// wants -- the contract of `now_ns`. A guarded ask in the same pass as a hand-fed `on_failure` must
// find the breaker open: `ask_guarded` reads that clock at the call. A reading on another clock --
// the time of day of `ctx.time()` -- is decades past the hand-fed one and admits a trial at once.
// The core's sample of the pass, which `qb::deadline` reads, is OLDER than the hand-fed reading:
// it wrapped `now - opened_at` past any cooldown until QB-1237, and counts as no time elapsed since.

namespace {
std::atomic<int> g_mixed_clock{-1}; // 0: refused as open; 1: admitted, the request went out
} // namespace

// Takes this pass's sample, opens the breaker on a later reading, then asks through it in the same pass.
class MixedClockClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;

public:
    MixedClockClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t)
        : _breaker(std::move(b))
        , _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        spawn([b, t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto sampled = qb::detail::pass_mono_nanos(); // the pass's sample, taken first
            auto       opened  = qb::detail::mono_nanos();
            while (opened <= sampled) // strictly after it: the clock ticks in tens of nanoseconds on some hosts
                opened = qb::detail::mono_nanos();
            b->on_failure(opened); // threshold 1: open for 10 s
            try {
                (void) co_await qb::ask_guarded(ctx, b, t, Ping{1}, 50ms); // the same pass: no clock may go back
                g_mixed_clock.store(1);
            } catch (const qb::circuit_open_error &) {
                g_mixed_clock.store(0);
            } catch (const qb::io::async::timeout_error &) {
                g_mixed_clock.store(1); // admitted: the silent target let the trial time out
            }
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, AHandFedReadingThenAGuardedAskInOnePassFindTheBreakerOpen) {
    g_mixed_clock.store(-1);
    auto     breaker = std::make_shared<qb::CircuitBreaker>(1u, 10s);
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    main.addActor<MixedClockClient>(0, breaker, silent);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_mixed_clock.load(), 0) << "the open breaker admitted a trial: ask_guarded read a clock other than the one that opened it";
    EXPECT_EQ(breaker->state(), State::open);
}

// A half-open trial killed in its ask gives the trial back from the cancellation path, re-arming the cooldown
// from the reading it takes there. That reading is the breaker's clock too: one stamped on the time of day is
// decades ahead of the monotonic readings that follow, which count as no time elapsed (QB-1237) -- the breaker
// refuses every call on the breaker's clock instead of admitting one a cooldown later.

namespace {
std::atomic<bool>          g_killed_trial_ran{false};
std::atomic<bool>          g_killed_trial_cancelled{false};
std::atomic<bool>          g_killed_trial_refused{false}; // the guarded ask was refused: it never was the trial
std::atomic<std::uint64_t> g_killed_trial_killed_at{0};   // the breaker's clock just before the kill, ns
} // namespace

// Opens the breaker on a reading a cooldown old, so the guarded ask is the half-open trial, then kills itself with the
// trial in flight.
class KilledTrialClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;

public:
    KilledTrialClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t)
        : _breaker(std::move(b))
        , _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        spawn([b, t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            b->on_failure(qb::detail::mono_nanos() - static_cast<std::uint64_t>(std::chrono::nanoseconds(10s).count())); // open, cooldown over
            try {
                (void) co_await qb::ask_guarded(ctx, b, t, Ping{1}, 60s); // the trial; the silent target never answers
            } catch (const qb::io::async::cancelled_error &) {
                g_killed_trial_cancelled.store(true);
            } catch (const qb::circuit_open_error &) {
                g_killed_trial_refused.store(true);
            }
            g_killed_trial_ran.store(true);
        });
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { // spawned second: the trial is out when it sleeps
            co_await ctx.sleep(kKillAfter);
            g_killed_trial_killed_at.store(qb::detail::mono_nanos());
            ctx.push<qb::KillEvent>();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

// Ends the run once the killed trial has unwound, or after 30 s.
class StopOnceTheTrialUnwound
    : public qb::Actor
    , public qb::ICallback {
    const qb::mono_time _give_up = qb::mono_now() + 30s;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (g_killed_trial_ran.load() || qb::mono_now() >= _give_up) {
            broadcast<qb::KillEvent>();
            unregisterCallback();
        }
    }
};

TEST(ActorAskGuarded, AKilledHalfOpenTrialReArmsTheCooldownOnTheBreakersClock) {
    g_killed_trial_ran.store(false);
    g_killed_trial_cancelled.store(false);
    g_killed_trial_refused.store(false);
    g_killed_trial_killed_at.store(0);
    auto     breaker = std::make_shared<qb::CircuitBreaker>(1u, 10s);
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    main.addActor<KilledTrialClient>(0, breaker, silent);
    main.addActor<StopOnceTheTrialUnwound>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_killed_trial_ran.load()) << "the trial must have unwound";
    EXPECT_FALSE(g_killed_trial_refused.load()) << "the cooldown was over: the guarded ask must be admitted as the trial";
    EXPECT_TRUE(g_killed_trial_cancelled.load()) << "the kill surfaces as cancelled_error";
    EXPECT_EQ(breaker->state(), State::open) << "the killed trial is given back: open again, the cooldown re-armed";
    EXPECT_FALSE(breaker->allow(qb::detail::mono_nanos()))
        << "admitted well inside the re-armed 10 s cooldown: the release did not re-arm it from a reading of the breaker's clock";
    // The admission is the cooldown's start too (QB-1264): a release stamped before the kill -- with the admission, or any
    // older reading -- leaves the cooldown running from the admission: a cooldown after the kill, less a nanosecond, only a
    // reading taken at the kill still refuses.
    auto const killed_at = g_killed_trial_killed_at.load();
    ASSERT_NE(killed_at, 0u);
    EXPECT_FALSE(breaker->allow(killed_at + static_cast<std::uint64_t>(std::chrono::nanoseconds(10s).count()) - 1))
        << "the cooldown ran from the admission: the release was not stamped with a reading taken at the kill";
    EXPECT_TRUE(breaker->allow(qb::detail::mono_nanos() + static_cast<std::uint64_t>(std::chrono::nanoseconds(10s).count())))
        << "a cooldown after the kill, the breaker admits a fresh trial: refused, the release was stamped on a clock ahead of the breaker's";
}

// `ask_guarded` reads the monotonic clock at the call, not the core's sample of the pass (QB-1199): the breaker's cooldown
// ends on a reading taken after the sample, and a guarded ask in that pass must be admitted. On the sample, older than the
// cooldown's end, it would be refused until a later pass -- no wrap since QB-1237, but a cooldown measured on a stale clock.

namespace {
std::atomic<int> g_fresh_reading{-1}; // 0: refused as open; 1: admitted as the half-open trial
} // namespace

// Takes this pass's sample, then opens the breaker on a later reading less the cooldown: the cooldown ends at that reading.
class FreshReadingClient : public qb::Actor {
    std::shared_ptr<qb::CircuitBreaker> _breaker;
    qb::ActorId                         _target;

public:
    FreshReadingClient(std::shared_ptr<qb::CircuitBreaker> b, qb::ActorId t)
        : _breaker(std::move(b))
        , _target(t) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        auto b = _breaker;
        auto t = _target;
        spawn([b, t](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto sampled = qb::detail::pass_mono_nanos(); // the pass's sample, taken first
            auto       ends    = qb::detail::mono_nanos();
            while (ends <= sampled) // strictly after it: the clock ticks in tens of nanoseconds on some hosts
                ends = qb::detail::mono_nanos();
            b->on_failure(ends - static_cast<std::uint64_t>(std::chrono::nanoseconds(10s).count())); // its 10 s cooldown ends at `ends`
            try {
                (void) co_await qb::ask_guarded(ctx, b, t, Ping{1}, 50ms); // the same pass, after `ends`
                g_fresh_reading.store(1);
            } catch (const qb::circuit_open_error &) {
                g_fresh_reading.store(0);
            } catch (const qb::io::async::timeout_error &) {
                g_fresh_reading.store(1); // admitted: the silent target let the trial time out
            }
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Ping &e) {
        resolve_ask(e);
    }
};

TEST(ActorAskGuarded, AGuardedAskReadsTheClockAtTheCallNotThePassSample) {
    g_fresh_reading.store(-1);
    auto     breaker = std::make_shared<qb::CircuitBreaker>(1u, 10s);
    qb::Main main;
    auto     silent = main.addActor<SilentMarket>(0);
    main.addActor<FreshReadingClient>(0, breaker, silent);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_fresh_reading.load(), 1)
        << "the cooldown had ended on the clock at the call: ask_guarded read an older one, the core's sample of the pass";
}
