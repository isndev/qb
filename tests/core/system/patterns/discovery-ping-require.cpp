/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/discovery-ping-require.cpp
 * @brief Coroutine actor discovery & liveness: `qb::ping` (targeted) + `qb::require<T>` (typed).
 *
 * The modern awaitable replacement for the legacy `require<T>()` + `on(RequireEvent&)` + `is<T>()`
 * dance. Built on the kernel `PingEvent`/`RequireEvent` (which carry an echoed correlation id), with
 * replies routed automatically by `Actor`'s default `on(RequireEvent&)` — no handler boilerplate.
 * Proven here against the running engine:
 *   - PING (alive): a known live target replies → `ping` returns true;
 *   - PING (dead): a default/invalid target never replies → `ping` returns false after its window;
 *   - REQUIRE (all): three live `DiscWorker`s are all discovered within the window (exact count 3);
 *   - REQUIRE (none-of-type): with a live actor of a DIFFERENT type present, `require<GhostWorker>`
 *     returns EMPTY when no actor of that type exists (it must not match the unrelated live actor);
 *   - PING cancel: killed while parked on a never-answering ping → `cancelled_error` (no hang).
 *
 * Cleanups vs the monolith: the `qb::io::async::listener::current.clear()` cross-test isolation
 * smell is REMOVED — each test owns its own `qb::Main`, so there is no leftover timer to scrub.
 * Results are mirrored to atomics behind a "ran" flag asserted after join(); shutdown is event-
 * driven from the probe coroutine the instant discovery resolves (the cancel test arms only a
 * generous backstop stop).
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>
#include <qb/io/async.h>
#include <atomic>
#include <chrono>

using namespace qb;
using namespace std::chrono_literals;

namespace {
std::atomic<int>  g_disc_alive{-1}; // ping known target
std::atomic<int>  g_disc_dead{-1};  // ping invalid target
std::atomic<int>  g_disc_count{-1}; // require<DiscWorker> count
std::atomic<int>  g_disc_empty{-1}; // require<GhostWorker> count (expected 0)
std::atomic<bool> g_disc_cancelled{false};
std::atomic<bool> g_disc_ran{false}; // the probe coroutine reached its terminal state
} // namespace

// Plain actor: the kernel auto-registers PingEvent, so it answers discovery/liveness out of the box.
class DiscWorker : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_return true;
    }
};

// A type that is never instantiated — require<GhostWorker> must find none of them.
class GhostWorker : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_return true;
    }
};

class DiscProbe : public qb::Actor {
    qb::ActorId _target;

public:
    explicit DiscProbe(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        // No registerEvent<RequireEvent> / on(RequireEvent) — Actor routes discovery replies by default.
        auto target = _target;
        spawn([target](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            g_disc_alive.store(co_await qb::ping(c, target, 60s) ? 1 : 0);         // alive
            g_disc_dead.store(co_await qb::ping(c, qb::ActorId{}, 100ms) ? 1 : 0); // invalid → timeout
            // Discover all. A window the host's stops eat finds too few: it is opened again, five times at most.
            auto found = co_await qb::require<DiscWorker>(c, 120ms);
            for (int again = 0; again < 4 && found.size() < 3; ++again)
                found = co_await qb::require<DiscWorker>(c, 120ms);
            g_disc_count.store(static_cast<int>(found.size()));
            g_disc_ran.store(true);
            qb::Main::stop(); // event-driven: stop the instant discovery resolves
        });
        co_return true;
    }
};

TEST(Discovery, PingAndRequire) {
    g_disc_alive.store(-1);
    g_disc_dead.store(-1);
    g_disc_count.store(-1);
    g_disc_ran.store(false);
    qb::Main   main;
    const auto w0 = main.addActor<DiscWorker>(0);
    main.addActor<DiscWorker>(0);
    main.addActor<DiscWorker>(0);
    main.addActor<DiscProbe>(0, w0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_disc_ran.load()) << "the discovery probe coroutine must have run";
    EXPECT_EQ(g_disc_alive.load(), 1) << "a known live worker must reply to ping";
    EXPECT_EQ(g_disc_dead.load(), 0) << "an invalid id must time out (no reply)";
    EXPECT_EQ(g_disc_count.load(), 3) << "all three DiscWorkers discovered within the window";
}

// require<T> with a live actor of a DIFFERENT type present must return empty (no false match).
class RequireEmptyProbe : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        spawn([](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            auto found = co_await qb::require<GhostWorker>(c, 120ms);
            g_disc_empty.store(static_cast<int>(found.size()));
            g_disc_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
};

TEST(Discovery, RequireEmptyWhenNoneOfType) {
    g_disc_empty.store(-1);
    g_disc_ran.store(false);
    qb::Main main;
    main.addActor<DiscWorker>(0); // a live actor of a DIFFERENT type — must not match
    main.addActor<RequireEmptyProbe>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_disc_ran.load());
    EXPECT_EQ(g_disc_empty.load(), 0) << "window elapsed with no GhostWorker → empty, no false match";
}

// Parks a ping on a never-answering target, is killed, and must surface cancelled_error.
class DiscProbeCancel : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        spawn([](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            try {
                co_await qb::ping(c, qb::ActorId{}, 60s); // never answers; long wait
            } catch (const qb::io::async::cancelled_error &) {
                g_disc_cancelled.store(true);
                qb::Main::stop(); // event-driven: stop the instant the parked ping is cancelled
            }
            g_disc_ran.store(true);
        });
        co_return true;
    }
};

class DiscKiller : public qb::Actor {
    qb::ActorId _victim;

public:
    explicit DiscKiller(qb::ActorId v)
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

TEST(Discovery, PingCancelledOnKill) {
    g_disc_cancelled.store(false);
    g_disc_ran.store(false);
    qb::Main   main;
    const auto victim = main.addActor<DiscProbeCancel>(0);
    main.addActor<DiscKiller>(0, victim);
    main.start(false);
    main.join(); // must not hang — kill wakes the parked ping, which throws cancelled
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_disc_cancelled.load()) << "a kill while parked on ping must surface as cancelled";
}

namespace discovery_ping_require_test {
struct beyond_the_pool {
    volatile char bytes[8192];
};

/// A ping()/require() wait driven on the thread's scheduler, no engine, in a frame beyond the pool: 1 returned,
/// 2 cancelled_error, 3 another exception.
inline qb::io::async::task<void>
discovery_wait(std::shared_ptr<qb::detail::discovery_state> st, std::uint64_t id, int *outcome) {
    beyond_the_pool pad{};
    pad.bytes[0] = 1;
    try {
        qb::detail::discovery_awaiter aw{st, qb::duration{0}, id};
        co_await aw;
        *outcome = 1;
    } catch (qb::io::async::cancelled_error const &) {
        *outcome = 2;
    } catch (...) {
        *outcome = 3;
    }
    pad.bytes[1] = pad.bytes[0];
}

inline std::size_t
hooks_linked(qb::io::async::cancellation_token const &t) {
    std::size_t n  = 0;
    auto       *st = t.get_state();
    for (auto *h = st->hooks.next; h != &st->hooks; h = h->next)
        ++n;
    return n;
}
} // namespace discovery_ping_require_test

// A ping()/require() wait reclaimed while parked (a when_any loser) unlinks its hook from the token (QB-1284): the
// token's later cancel() reaches nothing of the freed frame. Without the unlink in ~discovery_awaiter, that cancel()
// fires a hook in freed memory (a heap-use-after-free under AddressSanitizer).
TEST(Discovery, AWaitReclaimedWhileParkedLeavesNoHookOnTheToken) {
    namespace t = discovery_ping_require_test;
    qb::io::async::CoroutineScheduler sched;
    qb::io::async::CoroutineScheduler::set_current(&sched);
    {
        qb::io::async::cancellation_token tok;
        auto                              st = std::make_shared<qb::detail::discovery_state>();
        st->token                            = tok;
        std::uint64_t const id               = qb::detail::take_discovery(*st, qb::ActorId{});
        int                 outcome          = 0;
        auto const          h                = sched.spawn_tracked(t::discovery_wait(st, id, &outcome));
        sched.run_ready();
        EXPECT_EQ(t::hooks_linked(tok), 1u) << "the parked wait linked no hook";
        sched.cancel_spawned(h); // destroyed while parked
        EXPECT_EQ(t::hooks_linked(tok), 0u) << "the reclaimed wait left its hook on the token";
        tok.cancel(); // a hook left linked would fire here, in the freed frame
        sched.run_ready();
        EXPECT_EQ(outcome, 0) << "the reclaimed wait was resumed";
    }
    qb::io::async::CoroutineScheduler::set_current(nullptr);
}
