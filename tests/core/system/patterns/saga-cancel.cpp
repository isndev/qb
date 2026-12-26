/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/saga-cancel.cpp
 * @brief Saga compensation aborts cleanly when the actor is killed mid-rollback (`qb::run_saga`).
 *
 * `run_saga` runs forward steps, each able to register a compensation, and on a (non-cancel) failure
 * runs the compensations in REVERSE order before re-throwing. Crucially, the rollback itself is
 * cancellation-aware: if a compensation throws `cancelled_error` (the actor is being killed mid-
 * rollback), `SagaScope::compensate()` STOPS rather than spinning through the remaining undos. This
 * test pins that abort precisely:
 *
 *   step 1 (ok) registers compA (asks the ok peer)        → would run LAST in rollback
 *   step 2 (ok) registers compB (asks a SILENT peer)      → runs FIRST in rollback, then parks
 *   step 3 TIMES OUT → rollback begins → compB starts, parks on the silent peer
 *   the actor is KILLED while compB is parked → compB's ask is cancelled → rollback aborts
 *
 * The teeth: compB was REACHED (`g_compB_started`), but compA's body was NEVER ENTERED
 * (`!g_compA_entered`) and therefore certainly never completed (`!g_compA_ran`) — the cancel-aware
 * rollback short-circuited exactly where documented. `g_compA_entered` is checked as the very first
 * line of compA's body, so it is a true "did we even start the next compensation" probe.
 *
 * The peer sends the kill only when it receives compB's request. With the peer and the saga
 * on one core, the ask has suspended by then. No timer has to land between the two ask deadlines.
 * Check the cancellation itself before the rollback rethrows the original timeout. The stop
 * timer only bounds a broken run and must never be the source of the cancellation.
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>
#include <qb/io/async.h>
#include <array>
#include <atomic>
#include <chrono>
#include <coroutine>
#include <cstddef>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>

#include "../../../io/shared/own_log.h"
#include "qb_test_global_allocation.h"

using namespace qb;
using namespace std::chrono_literals;

namespace {
std::atomic<bool> g_compA_entered{false};   // compA's body — must NOT even be entered (abort skips it)
std::atomic<bool> g_compA_ran{false};       // compA completed — must be false on kill
std::atomic<bool> g_compB_started{false};   // runs FIRST in rollback — reached, then cancelled
std::atomic<bool> g_compB_cancelled{false}; // the kill cancelled the parked compensation
std::atomic<bool> g_backstop{false};        // teardown must not supply the cancellation under test
} // namespace

struct SagaQ : public qb::Request<int> {
    int v{0};
    SagaQ() = default;
    explicit SagaQ(int x)
        : v(x) {}
};

class OkPeer : public qb::Actor { // answers immediately
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<SagaQ>(*this);
        co_return true;
    }
    void
    on(SagaQ &q) {
        qb::answer(*this, q, [](SagaQ const &r) { return r.v; });
    }
};

class SilentPeer : public qb::Actor { // never answers
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<SagaQ>(*this);
        qb::io::async::callback(
            [] {
                g_backstop.store(true);
                qb::Main::stop();
            },
            5s);
        co_return true;
    }
    void
    on(SagaQ &q) {
        // Leave the forward step (5) unanswered. Kill the asker only once its rollback (4) has parked.
        if (q.v == 4)
            push<qb::KillEvent>(q.getSource());
    }
};

class SagaActor : public qb::Actor {
    qb::ActorId _ok;
    qb::ActorId _silent;

public:
    SagaActor(qb::ActorId ok, qb::ActorId silent)
        : _ok(ok)
        , _silent(silent) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<SagaQ>(*this);
        auto ok     = _ok;
        auto silent = _silent;
        spawn([ok, silent](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            try {
                co_await qb::run_saga(ctx, [ok, silent](qb::ScopedCoroContext c, qb::SagaScope &saga) -> qb::io::async::task<void> {
                    (void) co_await qb::ask(c, ok, SagaQ{1}, 500ms); // step 1 ok
                    saga.on_compensate([c, ok]() -> qb::io::async::task<void> {
                        g_compA_entered.store(true);                     // compA body entered?
                        (void) co_await qb::ask(c, ok, SagaQ{2}, 500ms); // compA — runs LAST
                        g_compA_ran.store(true);
                    });
                    (void) co_await qb::ask(c, ok, SagaQ{3}, 500ms); // step 2 ok
                    saga.on_compensate([c, silent]() -> qb::io::async::task<void> {
                        g_compB_started.store(true); // compB — runs FIRST
                        try {
                            (void) co_await qb::ask(c, silent, SagaQ{4}, 1000ms);
                        } catch (const qb::io::async::cancelled_error &) {
                            g_compB_cancelled.store(true);
                            throw;
                        }
                    });
                    (void) co_await qb::ask(c, silent, SagaQ{5}, 30ms); // step 3 TIMES OUT → rollback
                });
            } catch (const qb::io::async::timeout_error &) {
                // The original failure is rethrown after compensation.
            } catch (const qb::io::async::cancelled_error &) {
                // possible if the kill races the rethrow — also acceptable
            }
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(SagaQ &e) {
        resolve_ask(e); // route our own asks' replies back to the saga coroutine
    }
};

TEST(SagaCancel, CompensationAbortsOnKillMidRollback) {
    g_compA_entered.store(false);
    g_compA_ran.store(false);
    g_compB_started.store(false);
    g_compB_cancelled.store(false);
    g_backstop.store(false);
    qb::Main   main;
    const auto ok     = main.addActor<OkPeer>(0);
    const auto silent = main.addActor<SilentPeer>(0);
    main.addActor<SagaActor>(0, ok, silent);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_FALSE(g_backstop.load()) << "the saga must finish before the stop timer";
    EXPECT_TRUE(g_compB_cancelled.load()) << "the kill must cancel the pending compensation";
    EXPECT_TRUE(g_compB_started.load()) << "rollback must reach the first compensation";
    EXPECT_FALSE(g_compA_entered.load()) << "…and abort there: compA's body must never be entered";
    EXPECT_FALSE(g_compA_ran.load()) << "(so compA certainly did not complete either)";
}

/**
 * @test A compensation that throws is logged, and the rollback goes on
 * @brief Huly QB-1283: `SagaScope::compensate()` contained a compensation's exception without a word --
 *        a rollback could end incomplete with nothing said. The compensations registered before it still run (LIFO),
 *        and its `what()` reaches the log.
 */
TEST(SagaCompensation, ACompensationThatThrowsIsLoggedAndTheRollbackGoesOn) {
#ifndef QB_WITH_LOGGING
    GTEST_SKIP() << "built without logging: no line to read";
#else
    qb::io::test::own_log log;
    std::atomic<int>      ran{0};
    std::atomic<bool>     done{false};
    {
        qb::io::async::init();
        qb::SagaScope saga;
        saga.on_compensate([&ran]() -> qb::io::async::task<void> { // registered first: runs last
            ++ran;
            co_return;
        });
        saga.on_compensate([&ran]() -> qb::io::async::task<void> {
            ++ran;
            throw std::runtime_error("qb1283-saga-tag");
            co_return;
        });
        qb::io::async::coro_scheduler().spawn([&saga, &done]() -> qb::io::async::task<void> {
            co_await saga.compensate();
            done.store(true);
        });
        auto const deadline = std::chrono::steady_clock::now() + 3s;
        while (!done.load() && std::chrono::steady_clock::now() < deadline) {
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        if (qb::io::async::listener::current.has_coro_scheduler())
            qb::io::async::listener::current.reset_coro_scheduler();
        qb::io::async::listener::current.clear();
    }
    ASSERT_TRUE(done.load()) << "the rollback never ended";
    EXPECT_EQ(ran.load(), 2) << "the rollback stopped at the compensation that threw";
    auto const text = log.drained();
    EXPECT_NE(text.find("[qb-core] a saga's compensation threw: qb1283-saga-tag -- the rollback goes on"), std::string::npos) << text;
#endif
}

// ===========================================================================
// The rollback asks for no memory of its own before it undoes the first step: refused it, the caller heard std::bad_alloc
// in place of the step's failure, and nothing was undone (Huly QB-1284).
// ===========================================================================
namespace saga_cancel_test {
thread_local bool refuse = false; ///< this thread's next allocation is refused, once
struct StepFailed {};
/// A suspension that resumes at once: what is alive across it is in the frame.
struct crossed {
    [[nodiscard]] bool
    await_ready() const noexcept {
        return false;
    }
    bool
    await_suspend(std::coroutine_handle<>) const noexcept {
        return false;
    }
    void
    await_resume() const noexcept {}
};
/// Larger than any coroutine frame that is kept for the next one (4 KiB): the frame that holds one goes back to the allocator.
struct room {
    std::array<unsigned char, 8192> bytes{};
};
} // namespace saga_cancel_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    return !std::exchange(saga_cancel_test::refuse, false);
}

class SagasRolledBack : public qb::Actor {
public:
    static constexpr int count   = 64; ///< each rollback held on its first undo: its frames are given back to no other
    static inline int    undone  = 0;
    static inline int    refused = 0;
    static inline int    told    = 0; ///< the step's own failure heard

    qb::io::async::task<bool>
    onInit() override {
        for (int i = 0; i < count; ++i)
            spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
                try {
                    co_await qb::run_saga(ctx, [](qb::ScopedCoroContext c, qb::SagaScope &saga) -> qb::io::async::task<void> {
                        saga.on_compensate([c]() mutable {
                            refused += !std::exchange(saga_cancel_test::refuse, false);
                            ++undone;
                            return c.sleep(60s); // until the kill
                        });
                        saga_cancel_test::room held;
                        held.bytes[static_cast<std::size_t>(undone)] = 1;
                        co_await saga_cancel_test::crossed{};
                        if (held.bytes[static_cast<std::size_t>(undone)] == 1) {
                            saga_cancel_test::refuse = true;
                            throw saga_cancel_test::StepFailed{};
                        }
                    });
                } catch (saga_cancel_test::StepFailed const &) {
                    ++told;
                } catch (...) {
                    saga_cancel_test::refuse = false;
                }
            });
        spawn([this](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(5ms);
            kill();
        });
        co_return true;
    }
};

TEST(SagaCompensation, TheRollbackAsksForNoMemoryBeforeItUndoes) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none refused";
#if defined(_MSC_VER) && defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    GTEST_SKIP() << "MSVC's debug standard library: an injected failure terminates inside it";
#endif
    SagasRolledBack::undone = SagasRolledBack::refused = SagasRolledBack::told = 0;
    qb::Main main;
    main.addActor<SagasRolledBack>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(SagasRolledBack::undone, SagasRolledBack::count);
    EXPECT_EQ(SagasRolledBack::refused, 0) << "an allocation between the step's failure and its undo";
    EXPECT_EQ(SagasRolledBack::told, SagasRolledBack::count) << "another failure was told in place of the step's";
}
