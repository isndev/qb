/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/init/init-stress.cpp
 * @brief Async-init at scale: many concurrent activations, dependency trees, and stash overflow.
 *
 * The Activating phase is a per-core map keyed by actor id; this file stresses it with breadth:
 *
 *   - MultipleActorsActivateConcurrently — three independent staggered inits all activate;
 *   - ManyConcurrentAsyncInits           — N=40 actors suspend then activate on one core (the map
 *                                          must track and drain all of them — exact count check);
 *   - TreeOfAsyncInitActors              — an async-initing parent spawns two async-initing children
 *                                          mid-init (a dependency tree: root + 2 leaves all activate);
 *   - StashOverflowFailsActivation       — a flood beyond `kActivationStashCap` (4096) forces the
 *                                          victim's activation to FAIL and removes it.
 *
 * tier=system. Every count is an EXACT post-`join()` assertion (no `> 0` looseness), so partial
 * activation or a silently dropped actor fails loudly. The stash-overflow case asserts the victim
 * was actually destroyed (the overflow forced a real failure), not merely that the engine survived.
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <atomic>
#include <chrono>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>

#include "../../shared/InitFixtures.h"

using namespace std::chrono_literals;
using qb::test::Tick;

namespace {

// ===========================================================================
// 1. A handful of independent staggered inits all activate concurrently.
// ===========================================================================
std::atomic<int> g_multi_activated{0};

class ConcurrentInitActor : public qb::Actor {
    int _ms;

public:
    explicit ConcurrentInitActor(int ms)
        : _ms(ms) {}
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(std::chrono::milliseconds(_ms));
        g_multi_activated.fetch_add(1);
        kill();
        co_return true;
    }
};

TEST(InitStress, MultipleActorsActivateConcurrently) {
    g_multi_activated.store(0);
    qb::Main main;
    main.addActor<ConcurrentInitActor>(0, 10);
    main.addActor<ConcurrentInitActor>(0, 25);
    main.addActor<ConcurrentInitActor>(0, 40);
    main.start(false);
    main.join();
    EXPECT_EQ(g_multi_activated.load(), 3);
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 2. Many concurrent async inits on one core — the Activating map drains all N.
// ===========================================================================
std::atomic<int> g_n_activated{0};

class OneShotAsync : public qb::Actor {
    int _ms;

public:
    explicit OneShotAsync(int ms)
        : _ms(ms) {}
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(std::chrono::milliseconds(_ms));
        g_n_activated.fetch_add(1);
        kill();
        co_return true;
    }
};

TEST(InitStress, ManyConcurrentAsyncInits) {
    g_n_activated.store(0);
    constexpr int N = 40;
    qb::Main      main;
    for (int i = 0; i < N; ++i)
        main.addActor<OneShotAsync>(0, 1 + (i % 30));
    main.start(false);
    main.join();
    EXPECT_EQ(g_n_activated.load(), N); // every one of the N activated — none stranded in the map
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 3. Dependency tree: an async-initing parent spawns two async-initing children
//    mid-init (root + 2 leaves all activate).
// ===========================================================================
std::atomic<int> g_tree_activated{0};

class TreeLeaf : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(15ms);
        g_tree_activated.fetch_add(1);
        kill();
        co_return true;
    }
};

class TreeRoot : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        // Parent itself async-inits while spawning two async-init children.
        addRefActor<TreeLeaf>();
        co_await context().sleep(10ms);
        addRefActor<TreeLeaf>();
        g_tree_activated.fetch_add(1);
        kill();
        co_return true;
    }
};

TEST(InitStress, TreeOfAsyncInitActors) {
    g_tree_activated.store(0);
    qb::Main main;
    main.addActor<TreeRoot>(0);
    main.start(false);
    main.join();
    EXPECT_EQ(g_tree_activated.load(), 3); // root + 2 leaves all activated
    EXPECT_FALSE(main.hasError());
}

// ===========================================================================
// 4. Stash overflow: a flood beyond kActivationStashCap forces the activation to FAIL.
// ===========================================================================
std::atomic<bool> g_overflow_destroyed{false};
std::atomic<int>  g_overflow_handler_calls{0};
std::atomic<bool> g_overflow_victim_activated{false};

class StashOverflowVictim : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Tick>(*this);
        // Stay Activating while the flood arrives. This is an UPPER BOUND, not a delay: the
        // stash overflow fails the activation and cancels the sleep, so the case still completes
        // in ~170 ms whatever the number here — widening it costs nothing.
        //
        // It has to be generous, because the margin is what makes losing this race unlikely: if the
        // 6000 pushes do not all land before the victim finishes activating, the victim activates
        // SUCCESSFULLY and the case has tested nothing. A minute, under the longer activation deadline
        // the case sets, is reached by nothing but a hang.
        co_await context().sleep(60s);
        // REACHED ONLY ON THE LOST RACE. The sleep is cancelled when the stash overflow fails the
        // activation, so arriving here means the flood did not overflow in time. Record it and
        // kill() so the engine still comes down: without the kill nothing ever kills this actor and
        // `main.join()` never returns, which is how a lost race used to present — a tier timeout
        // rather than the assertion below. Margin keeps the race won; this keeps losing it LOUD.
        g_overflow_victim_activated.store(true);
        kill();
        co_return true;
    }
    void
    on(Tick &) {
        g_overflow_handler_calls.fetch_add(1); // never reached: the stash overflows + fails the init first
    }
    ~StashOverflowVictim() override {
        g_overflow_destroyed.store(true);
    }
};

class Flooder : public qb::Actor {
    qb::ActorId _t;

public:
    explicit Flooder(qb::ActorId t)
        : _t(t) {}
    qb::io::async::task<bool>
    onInit() override {
        for (int i = 0; i < 6000; ++i) // > kActivationStashCap (4096) → activation fails
            push<Tick>(_t, i);
        kill();
        co_return true;
    }
};

TEST(InitStress, StashOverflowFailsActivation) {
    const qb::test::ScopedDeadline dl(600'000'000'000ull); // nothing but the overflow may fail the init
    g_overflow_destroyed.store(false);
    g_overflow_handler_calls.store(0);
    g_overflow_victim_activated.store(false);
    qb::Main   main;
    const auto victim = main.addActor<StashOverflowVictim>(0);
    main.addActor<Flooder>(0, victim);
    main.start(false);
    main.join();
    // The race is the precondition, so assert it FIRST: a victim that activated never overflowed,
    // and every assertion after this one would be describing a different scenario.
    EXPECT_FALSE(g_overflow_victim_activated.load())
        << "the victim finished activating before the flood overflowed the stash — the case did not test the overflow path";
    EXPECT_TRUE(g_overflow_destroyed.load());      // overflow forced the activation to fail + remove it
    EXPECT_EQ(g_overflow_handler_calls.load(), 0); // the flood was never replayed (the actor failed init)
    EXPECT_FALSE(main.hasError());
}

} // namespace

// ---------------------------------------------------------------------------------------------
// What a pass walks of a core's activations is what is in flight NOW (Huly QB-1284). N actors whose onInit() suspends
// are spawned and all activate; then ONE more suspends, and while it is in flight the core's table of activations
// holds one slot -- for N = 16 as for N = 4 096. The table the activations were held in before kept every slot it
// ever grew to, and a pass walked them all while one activation was in flight.
// ---------------------------------------------------------------------------------------------
namespace activation_walk_test {

using namespace std::chrono_literals;

std::size_t g_activated  = 0; // written by core 0 only, as the two below
bool        g_long_ready = false;
std::size_t g_slots      = ~std::size_t{0};

class Brief final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(1ms);
        ++g_activated;
        co_return true;
    }
};

class Long final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        const auto give_up = qb::mono_now() + 30s;
        while (g_slots == ~std::size_t{0} && qb::mono_now() < give_up) // in flight until the slots are read
            co_await context().sleep(1ms);
        g_long_ready = true;
        co_return true;
    }
};

class Spawning final
    : public qb::Actor
    , public qb::ICallback {
    const std::size_t _n;
    int               _phase  = 0;
    int               _settle = 0;

public:
    explicit Spawning(std::size_t const n)
        : _n(n) {}
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        if (_phase == 0) {
            for (std::size_t k = 0; k < _n; ++k)
                addRefActor<Brief>();
            _phase = 1;
        } else if (_phase == 1 && g_activated == _n && ++_settle == 3) { // the pump has ended them all
            addRefActor<Long>();                                         // its onInit() suspends: the one activation in flight
            _phase = 2;
        } else if (_phase == 2) {
            g_slots = qb::detail::activation_slots();
            _phase  = 3;
        } else if (_phase == 3 && g_long_ready) {
            push<qb::KillEvent>(qb::BroadcastId(getIndex()));
            _phase = 4;
        }
    }
};

} // namespace activation_walk_test

TEST(InitStress, APassWalksTheActivationsInFlightNotWhatTheTableOnceHeld) {
    const qb::test::ScopedDeadline an_init_may_take_long(600'000'000'000ull); // it waits for a condition, however slow the host
    using namespace activation_walk_test;
    for (const std::size_t n : {std::size_t{16}, std::size_t{4096}}) {
        SCOPED_TRACE(n);
        g_activated  = 0;
        g_long_ready = false;
        g_slots      = ~std::size_t{0};
        qb::Main main;
        main.addActor<Spawning>(0, n);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
        EXPECT_EQ(g_activated, n);
        EXPECT_TRUE(g_long_ready);
        EXPECT_EQ(g_slots, 1u) << "one activation in flight, one slot walked, whatever " << n << " activations before left";
    }
}
