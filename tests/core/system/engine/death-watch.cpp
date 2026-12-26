/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/engine/death-watch.cpp
 * @brief `Actor::watch()`: one `qb::DownEvent` when a watched actor is really gone (Huly QB-51).
 *
 * Before 3.3 an actor could learn that another one had died only if the dying one said so (the
 * `Supervisor`'s cooperative `ChildDown`) or by a health check with a timeout. What this file pins:
 *
 *   - a same-core and a cross-core watch each deliver ONE `DownEvent{watched, killed}`, after the
 *     watched actor's destructor ran;
 *   - watching an id that holds no actor answers at once (`unknown`), on this core, on another,
 *     and on a core the engine does not run;
 *   - an `onInit()` that fails or throws is reported as `init_failed` / `init_threw`;
 *   - watching twice delivers once; `unwatch()` delivers nothing -- not even an answer already on
 *     its way when it is called, on the same core and across cores;
 *   - a watcher that dies first is never notified -- its watch is withdrawn, so the watched
 *     actor's core reports no dead letter when it later dies -- on the same core and across cores;
 *   - a watch reaches a target still in its `onInit()`, on another core, and is answered when that
 *     init fails -- and one still on its way when the target's core stops is answered `core_stopped`
 *     (Huly QB-1072); an answer reaching a watcher still in its own `onInit()` waits for its activation,
 *     and dies with it, unreported, when that init fails;
 *   - a recycled id can be watched again after its `DownEvent`; and unwatched, then watched again
 *     as its next holder's while the answer about its previous one is still on its way, it waits
 *     for the answer about the next one;
 *   - an id whose core has stopped answers `core_stopped`, and so does a core that ends on an
 *     exception, after its actors' destructors; a watch opened during a blocked exceptional
 *     destructor gets no early answer; every watch is answered while its target's core stops,
 *     whichever side of the stop it lands on;
 *   - the engine shuts down cleanly, without a dead letter, with watches in place across cores;
 *   - a core that stops tells the cores that watched one of its actors and no other: after one cross-core watch, a
 *     core that never talked to anyone takes in no event when the watched core stops (Huly QB-203).
 *   - many watchers of one actor, on its core and another, each told once, and none that withdrew; opening a watch
 *     and withdrawing one read that watch whatever the actor's other watchers, a second request replaces the ticket,
 *     and the last withdrawal leaves no entry (Huly QB-1284).
 *
 * Results are written on the cores' threads and read after `join()`, which orders them.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/DeathWatch.h>
#include <qb/main.h>
#include <qb/system/container/unordered_map.h>

#include "../../shared/InitFixtures.h"

namespace death_watch_test {

using namespace std::chrono_literals;

/// A first-incarnation ordinary actor address, including for deliberate missing targets.
qb::ActorId
id_on(qb::CoreId const core, qb::ServiceId const sid) {
    return qb::ActorId::ordinary(sid, core, 1);
}

struct Seen {
    qb::ActorId    watched{};
    qb::DownReason reason                 = qb::DownReason::killed;
    bool           target_destroyed_first = false;
};

std::atomic<bool> g_target_destroyed{false};
std::vector<Seen> g_seen; // written by the watcher's core only
std::atomic<int>  g_downs{0};

void
reset() {
    g_target_destroyed = false;
    g_seen.clear();
    g_downs = 0;
}

struct Go : qb::Event {};

// A target whose destructor flags itself, so a watcher can tell it ran BEFORE the DownEvent.
class Target : public qb::Actor {
public:
    ~Target() override {
        g_target_destroyed = true;
    }
};

// Watches `target`, then kills it; records every DownEvent; leaves after the first.
class Watcher : public qb::Actor {
    const qb::ActorId _target;
    const int         _watch_times;

public:
    explicit Watcher(qb::ActorId target, int watch_times = 1)
        : _target(target)
        , _watch_times(watch_times) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        for (int i = 0; i < _watch_times; ++i)
            watch(_target);
        push<qb::KillEvent>(_target);
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, g_target_destroyed.load()});
        ++g_downs;
        if (g_downs == 1)
            push<Go>(id()); // a few passes for a duplicate to show, then stop
    }
    void
    on(Go const &) {
        if (++_settle < 20) {
            push<Go>(id());
            return;
        }
        qb::Main::stop();
        kill();
    }

private:
    int _settle = 0;
};

TEST(DeathWatch, SameCoreDownArrivesOnceAfterTheDestructor) {
    reset();
    qb::Main   engine;
    const auto target = engine.addActor<Target>(0);
    engine.addActor<Watcher>(0, target);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].watched, target);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::killed);
    EXPECT_TRUE(g_seen[0].target_destroyed_first) << "the DownEvent comes after the destructor";
}

TEST(DeathWatch, CrossCoreDownArrivesOnceAfterTheDestructor) {
    reset();
    qb::Main   engine;
    const auto target = engine.addActor<Target>(1);
    engine.addActor<Watcher>(0, target);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].watched, target);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::killed);
    EXPECT_TRUE(g_seen[0].target_destroyed_first);
}

TEST(DeathWatch, WatchingTwiceDeliversOnce) {
    reset();
    qb::Main   engine;
    const auto target = engine.addActor<Target>(1);
    engine.addActor<Watcher>(0, target, /*watch_times*/ 3);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    EXPECT_EQ(g_seen.size(), 1u) << "three watches, one registration, one DownEvent";
}

// --- an id that holds no actor --------------------------------------------------------------------

class Prober : public qb::Actor {
    const std::vector<qb::ActorId> _ids;

public:
    explicit Prober(std::vector<qb::ActorId> ids)
        : _ids(std::move(ids)) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        for (auto const id : _ids)
            watch(id);
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
        if (g_seen.size() == _ids.size()) {
            qb::Main::stop();
            kill();
        }
    }
};

class Idle : public qb::Actor {}; // keeps core 1 running

TEST(DeathWatch, AnIdWithNoActorAnswersUnknownAtOnce) {
    reset();
    qb::Main engine;
    engine.addActor<Idle>(1);
    const auto here    = id_on(0, 900);
    const auto there   = id_on(1, 900);
    const auto nowhere = id_on(7, 900); // core 7 is not one of the engine's
    engine.addActor<Prober>(0, std::vector<qb::ActorId>{here, there, nowhere});
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_EQ(g_seen.size(), 3u);
    for (auto const &s : g_seen)
        EXPECT_EQ(s.reason, qb::DownReason::unknown) << "watched " << s.watched;
}

// --- init failures --------------------------------------------------------------------------------

class FailsInit : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(1ms);
        co_return false;
    }
};

class ThrowsInit : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await context().sleep(1ms);
        throw std::runtime_error("init threw on purpose");
    }
};

class InitWatcher : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(addRefActor<FailsInit>().id());
        watch(addRefActor<ThrowsInit>().id());
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
        if (g_seen.size() == 2) {
            qb::Main::stop();
            kill();
        }
    }
};

TEST(DeathWatch, AnInitThatFailsOrThrowsIsReportedAsSuch) {
    reset();
    qb::Main engine;
    engine.addActor<InitWatcher>(0);
    engine.start();
    engine.join();
    ASSERT_EQ(g_seen.size(), 2u);
    std::vector<qb::DownReason> reasons{g_seen[0].reason, g_seen[1].reason};
    EXPECT_NE(std::find(reasons.begin(), reasons.end(), qb::DownReason::init_failed), reasons.end());
    EXPECT_NE(std::find(reasons.begin(), reasons.end(), qb::DownReason::init_threw), reasons.end());
}

// --- unwatch, and a watcher that dies first -------------------------------------------------------

qb::CoreStats g_target_core_stats{};
qb::CoreStats g_watcher_core_stats{};

// On the target's core: kills the target 50 passes after it is told -- long after a withdrawal sent
// in the same breath has arrived -- then reads its core's counters 20 passes later and stops.
class Executioner : public qb::Actor {
    const qb::ActorId _target;
    int               _pass = 0;

public:
    explicit Executioner(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Go>(*this);
        co_return true;
    }
    void
    on(Go const &) {
        ++_pass;
        if (_pass == 50)
            push<qb::KillEvent>(_target);
        if (_pass < 70) {
            push<Go>(id());
            return;
        }
        g_target_core_stats = getCoreStats();
        qb::Main::stop();
        kill();
    }
};

// Keeps the watcher's core alive and reads its counters at shutdown: a DownEvent sent to a dead
// watcher would be a dead letter HERE.
class CoreWitness : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::SignalEvent>(*this);
        co_return true;
    }
    void
    on(qb::SignalEvent const &) {
        g_watcher_core_stats = getCoreStats();
        kill();
    }
};

// Watches the target, then either unwatches it or dies, then starts the executioner.
class Quitter : public qb::Actor {
    const qb::ActorId _target;
    const qb::ActorId _executioner;
    const bool        _die;

public:
    Quitter(qb::ActorId target, qb::ActorId executioner, bool die)
        : _target(target)
        , _executioner(executioner)
        , _die(die) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(_target);
        if (_die) {
            push<Go>(_executioner);
            kill();
        } else {
            unwatch(_target);
            push<Go>(_executioner);
        }
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
    }
};

void
run_quitter(qb::CoreId const watcher_core, bool const die) {
    reset();
    g_target_core_stats  = {};
    g_watcher_core_stats = {};
    qb::Main   engine;
    const auto target      = engine.addActor<Target>(1);
    const auto executioner = engine.addActor<Executioner>(1, target);
    engine.addActor<Quitter>(watcher_core, target, executioner, die);
    if (watcher_core != 1)
        engine.addActor<CoreWitness>(watcher_core);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    EXPECT_TRUE(g_target_destroyed.load()) << "the target did die";
    EXPECT_TRUE(g_seen.empty()) << "no DownEvent after unwatch";
    EXPECT_EQ(g_target_core_stats.dead_letters, 0u) << "nothing sent to a dead watcher on the target's core";
    EXPECT_EQ(g_watcher_core_stats.dead_letters, 0u) << "nothing sent to a dead watcher on its own core";
}

TEST(DeathWatch, UnwatchSameCoreDeliversNothing) {
    run_quitter(1, false);
}
TEST(DeathWatch, UnwatchCrossCoreDeliversNothing) {
    run_quitter(0, false);
}
TEST(DeathWatch, AWatcherThatDiesFirstSameCoreIsNeverNotified) {
    run_quitter(1, true);
}
TEST(DeathWatch, AWatcherThatDiesFirstCrossCoreIsNeverNotified) {
    run_quitter(0, true);
}

struct Die : qb::Event {};

// Dies on `Die`.
class Dier : public Target {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Die>(*this);
        co_return true;
    }
    void
    on(Die const &) {
        kill();
    }
};

// Dies on `Die`, telling its sender first: that `Go` precedes the answer to the sender's watch,
// which leaves only once the target is reaped, at the end of the pass.
class TellingTarget : public Target {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Die>(*this);
        co_return true;
    }
    void
    on(Die const &e) {
        push<Go>(e.getSource());
        kill();
    }
};

// Watches the target and has it die; unwatches on the target's `Go`, with the answer behind it.
class LateQuitter : public qb::Actor {
    const qb::ActorId _target;
    bool              _unwatched = false;
    int               _settle    = 0;

public:
    explicit LateQuitter(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        watch(_target);
        push<Die>(_target);
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
    }
    void
    on(Go const &) {
        if (!_unwatched) {
            _unwatched = true;
            unwatch(_target);
        }
        if (++_settle < 20) {
            push<Go>(id());
            return;
        }
        qb::Main::stop();
        kill();
    }
};

void
run_late_quitter(qb::CoreId const watcher_core) {
    reset();
    std::atomic<int> letters{0};
    qb::Main         engine;
    for (qb::CoreId const core : {watcher_core, qb::CoreId{1}})
        engine.core(core).setDeadLetterHandler([&letters](qb::DeadLetter const &) { ++letters; });
    const auto target = engine.addActor<TellingTarget>(1);
    engine.addActor<LateQuitter>(watcher_core, target);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    EXPECT_TRUE(g_target_destroyed.load()) << "the target did die";
    EXPECT_TRUE(g_seen.empty()) << "the answer, on its way when unwatch() was called, found the watch closed";
    EXPECT_EQ(letters.load(), 0) << "and was no letter";
}

TEST(DeathWatch, UnwatchDropsAnAnswerAlreadyOnItsWaySameCore) {
    run_late_quitter(1);
}
TEST(DeathWatch, UnwatchDropsAnAnswerAlreadyOnItsWayCrossCore) {
    run_late_quitter(0);
}

// Watches a child that tells it before dying; on that word -- the answer to its watch behind it --
// unwatches it, spawns a successor in the reused slot with a new incarnation, and watches that one. The answer about
// the first must not close the watch of the second: the only DownEvent comes once the second dies.
std::atomic<bool> g_slot_reused{false};
std::atomic<bool> g_incarnation_changed{false};
qb::ActorId       g_successor_id{};

class Successor : public qb::Actor {
    qb::ActorId _first{};
    qb::ActorId _second{};
    int         _settle = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        _first = addRefActor<TellingTarget>().id();
        watch(_first);
        push<Die>(_first);
        co_return true;
    }
    void
    on(Go const &e) {
        if (!_second.is_valid() && e.getSource() == _first) {
            unwatch(_first);
            _second               = addRefActor<Dier>().id();
            g_slot_reused         = _second.slot() == _first.slot();
            g_incarnation_changed = _second != _first && _second.generation() > _first.generation();
            g_successor_id        = _second;
            watch(_second);
            push<Go>(id());
            return;
        }
        if (++_settle < 20)
            push<Go>(id()); // passes enough for the first's answer to arrive, and be dropped
        else if (_settle == 20)
            push<Die>(_second);
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, _settle >= 20});
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, AWatchOfAReusedSlotWaitsForItsNewIncarnation) {
    reset();
    g_slot_reused         = false;
    g_incarnation_changed = false;
    g_successor_id        = {};
    qb::Main engine;
    engine.addActor<Successor>(0);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_TRUE(g_slot_reused.load()) << "the case needs the successor to reuse the slot";
    ASSERT_TRUE(g_incarnation_changed.load()) << "a recycled slot must carry a different incarnation";
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].watched, g_successor_id);
    EXPECT_TRUE(g_seen[0].target_destroyed_first) << "the answer is the second's, sent once it was told to die";
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::killed);
}

// --- activation, on either side --------------------------------------------------------------------

struct Release : qb::Event {};

// Fails its onInit(), but only once released. `Release` is a broadcast, which passes the activation gate, and its
// watcher sends it behind its watch request through the same ordered pipe: the watch is registered on this core
// while this actor is still activating, whatever the schedule. Its first form failed after a 50 ms sleep, and a
// watcher's core that ran its first pass later than that -- an MSVC run on a loaded host -- found the target's core
// stopped and was answered `core_stopped`, rightly (Huly QB-1072; the schedule is pinned below).
class ReleasedFailsInit : public qb::Actor {
    qb::io::async::async_event _released;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Release>(*this);
        co_await _released.wait(); // still activating when the watch arrives
        co_return false;
    }
    void
    on(Release const &) {
        _released.set();
    }
};

// Watches `target` -- and releases it, when asked to -- with a deadline: an unanswered watch fails the test instead
// of hanging it.
class PatientWatcher : public qb::Actor {
    const qb::ActorId _target;
    const bool        _release;

public:
    explicit PatientWatcher(qb::ActorId target, bool release = false)
        : _target(target)
        , _release(release) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        watch(_target);
        if (_release)
            push<Release>(qb::BroadcastId(_target.index())); // behind the watch request: one ordered pipe
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(30s);
            ctx.push<Go>();
        });
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
        qb::Main::stop();
        kill();
    }
    void
    on(Go const &) { // the deadline: no answer
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, AWatchReachesATargetStillInItsInitAcrossCores) {
    reset();
    qb::Main   engine;
    const auto target = engine.addActor<ReleasedFailsInit>(1);
    engine.addActor<PatientWatcher>(0, target, true);
    engine.start();
    engine.join();
    ASSERT_EQ(g_seen.size(), 1u) << "the watch reached the activating target, and its failure answered it";
    EXPECT_EQ(g_seen[0].watched, target);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::init_failed);
}

std::atomic<bool> g_active_when_down{false};

// A watcher's onInit() that lasts until the target is destroyed, and a timer more: the answer to its watch, sent when
// the target is reaped, is received on the next pass, while the watcher is activating.
qb::io::async::task<void>
until_the_answer_is_stashed(qb::ScopedCoroContext ctx) {
    const auto give_up = qb::mono_now() + 30s;
    while (!g_target_destroyed.load() && qb::mono_now() < give_up)
        co_await ctx.sleep(1ms);
    co_await ctx.sleep(1ms);
}

// Watches a target that dies at once, then stays in its own onInit(): the answer arrives while it
// is activating, waits in its stash, and is delivered once it is active.
class SlowWatcher : public qb::Actor {
    const qb::ActorId _target;
    bool              _active = false;

public:
    explicit SlowWatcher(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(_target);
        push<Die>(_target);
        co_await until_the_answer_is_stashed(context());
        _active = true;
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, g_target_destroyed.load()});
        g_active_when_down = _active;
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, AnAnswerToAnActivatingWatcherWaitsForItsActivation) {
    const qb::test::ScopedDeadline an_init_may_take_long(600'000'000'000ull); // it waits for a condition, however slow the host
    reset();
    g_active_when_down = false;
    qb::Main   engine;
    const auto target = engine.addActor<Dier>(0);
    engine.addActor<SlowWatcher>(0, target);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::killed);
    EXPECT_TRUE(g_seen[0].target_destroyed_first);
    EXPECT_TRUE(g_active_when_down.load()) << "delivered once the watcher is active, not before";
}

// --- a recycled id, and a stopped core ------------------------------------------------------------

// Spawns a child, watches it, kills it; on its DownEvent spawns another (the pool hands the same id
// back) and watches again: the second watch must reach the second actor.
class Recycler : public qb::Actor {
    int _round = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        next();
        co_return true;
    }
    void
    next() {
        const auto child = addRefActor<Target>().id();
        watch(child);
        push<qb::KillEvent>(child);
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
        if (++_round < 3) {
            next();
            return;
        }
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, ARecycledIdCanBeWatchedAgain) {
    reset();
    qb::Main engine;
    engine.addActor<Recycler>(0);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_EQ(g_seen.size(), 3u);
    for (auto const &s : g_seen)
        EXPECT_EQ(s.reason, qb::DownReason::killed);
}

class Ephemeral : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        kill(); // core 1's only actor: the core stops once it is reaped
        co_return true;
    }
};

// Watches the dead id until the answer is `core_stopped`: first `unknown` (or `killed`, if the
// watch beat the reap), then -- once core 1 has left its loop -- `core_stopped`, answered here.
class StoppedCoreProber : public qb::Actor {
    const qb::ActorId _gone;

public:
    explicit StoppedCoreProber(qb::ActorId gone)
        : _gone(gone) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        watch(_gone);
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
        if (e.reason == qb::DownReason::core_stopped || g_seen.size() > 2000) {
            qb::Main::stop();
            kill();
            return;
        }
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(1ms);
            ctx.push<Go>();
        });
    }
    void
    on(Go const &) {
        watch(_gone);
    }
};

TEST(DeathWatch, AnIdOnAStoppedCoreAnswersCoreStopped) {
    reset();
    qb::Main   engine;
    const auto gone = engine.addActor<Ephemeral>(1);
    engine.addActor<StoppedCoreProber>(0, gone);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    ASSERT_FALSE(g_seen.empty());
    EXPECT_EQ(g_seen.back().reason, qb::DownReason::core_stopped);
    for (std::size_t i = 0; i + 1 < g_seen.size(); ++i)
        EXPECT_TRUE(g_seen[i].reason == qb::DownReason::unknown || g_seen[i].reason == qb::DownReason::killed);
}

// Like SlowWatcher, but its init fails: the answer waits in its stash, and is dropped with it -- the
// watch dies with its watcher, so no DownEvent, and no letter for the drop.
class FailingWatcher : public qb::Actor {
    const qb::ActorId _target;

public:
    explicit FailingWatcher(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(_target);
        push<Die>(_target);
        co_await until_the_answer_is_stashed(context());
        co_return false;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
    }
};

TEST(DeathWatch, AnAnswerToAWatcherWhoseInitFailsDiesWithIt) {
    const qb::test::ScopedDeadline an_init_may_take_long(600'000'000'000ull); // it waits for a condition, however slow the host
    reset();
    std::atomic<int> letters{0};
    qb::Main         engine;
    engine.core(0).setDeadLetterHandler([&letters](qb::DeadLetter const &) { ++letters; });
    const auto target = engine.addActor<Dier>(0);
    engine.addActor<FailingWatcher>(0, target);
    engine.start();
    engine.join();
    EXPECT_TRUE(g_target_destroyed.load()) << "the target did die";
    EXPECT_TRUE(g_seen.empty());
    EXPECT_EQ(letters.load(), 0) << "the stashed answer is the death watch's own: no letter when the stash is dropped";
}

// --- a core that ends on an exception --------------------------------------------------------------

struct Boom : qb::Event {};

// Throws from its per-pass callback once told to: the exception unwinds its core's thread, which
// takes it along. A throwing routed event handler also stops its VirtualCore; a throw from
// event construction inside noexcept push/send still terminates the process.
// Its destructor takes its time, so an answer sent before it ran would be seen to be.
class Bomb
    : public Target
    , public qb::ICallback {
public:
    ~Bomb() override {
        std::this_thread::sleep_for(20ms);
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Boom>(*this);
        co_return true;
    }
    void
    on(Boom const &) {
        registerCallback(*this);
    }
    void
    on(qb::LoopEvent const &) override {
        throw std::runtime_error("boom, on purpose");
    }
};

// Watches the bomb from another core and sets it off, with a deadline.
class BombWatcher : public qb::Actor {
    const qb::ActorId _bomb;

public:
    explicit BombWatcher(qb::ActorId bomb)
        : _bomb(bomb) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        watch(_bomb);
        push<Boom>(_bomb);
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(30s);
            ctx.push<Go>();
        });
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, g_target_destroyed.load()});
        qb::Main::stop();
        kill();
    }
    void
    on(Go const &) { // the deadline: no answer
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, ACoreThatEndsOnAnExceptionAnswersCoreStopped) {
    reset();
    qb::Main   engine;
    const auto bomb = engine.addActor<Bomb>(1);
    engine.addActor<BombWatcher>(0, bomb);
    engine.start();
    engine.join();
    EXPECT_TRUE(engine.hasError()) << "core 1 ended on the exception";
    ASSERT_EQ(g_seen.size(), 1u) << "the watch was answered all the same";
    EXPECT_EQ(g_seen[0].watched, bomb);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::core_stopped);
    EXPECT_TRUE(g_seen[0].target_destroyed_first) << "after the destructor, as for any end";
}

// A watch opened while the target's exceptional teardown is inside its destructor must not
// observe core_stopped until that destructor completes. Each stage is acknowledged by the
// owning thread; timeouts below are only deadlock guards, never the ordering oracle.
struct LateWatchGate {
    std::mutex              mutex;
    std::condition_variable cv;
    bool                    destructor_entered = false;
    bool                    release_destructor = false;
    bool                    pass_after_watch   = false;
    bool                    settled_after_down = false;
    int                     downs              = 0;
    qb::ActorId             watched{};
    qb::DownReason          reason                 = qb::DownReason::killed;
    bool                    target_destroyed_first = false;
};

class GatedBomb
    : public Target
    , public qb::ICallback {
    LateWatchGate *_gate;

public:
    explicit GatedBomb(LateWatchGate *gate)
        : _gate(gate) {}

    ~GatedBomb() override {
        std::unique_lock lock(_gate->mutex);
        _gate->destructor_entered = true;
        _gate->cv.notify_all();
        _gate->cv.wait(lock, [this] { return _gate->release_destructor; });
        // Target::~Target() sets g_target_destroyed only after this returns.
    }

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Boom>(*this);
        co_return true;
    }
    void
    on(Boom const &) {
        registerCallback(*this);
    }
    void
    on(qb::LoopEvent const &) override {
        throw std::runtime_error("boom, on purpose");
    }
};

class LateWatchProbe
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorId    _target;
    LateWatchGate *_gate;
    bool           _watch_opened      = false;
    bool           _pass_seen         = false;
    int            _passes_after_down = 0;

public:
    LateWatchProbe(qb::ActorId target, LateWatchGate *gate)
        : _target(target)
        , _gate(gate) {}

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        push<Boom>(_target);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (!_watch_opened) {
            {
                std::lock_guard lock(_gate->mutex);
                if (!_gate->destructor_entered)
                    return;
            }
            watch(_target);
            _watch_opened = true;
            return;
        }
        if (!_pass_seen) {
            _pass_seen = true;
            {
                std::lock_guard lock(_gate->mutex);
                _gate->pass_after_watch = true;
            }
            _gate->cv.notify_all();
        }
        // Reception runs before callbacks on each pass. Two more passes after the first
        // answer let any duplicate answer already in the self pipe surface before join.
        bool has_down = false;
        {
            std::lock_guard lock(_gate->mutex);
            has_down = _gate->downs != 0;
        }
        if (has_down && ++_passes_after_down == 2) {
            {
                std::lock_guard lock(_gate->mutex);
                _gate->settled_after_down = true;
            }
            _gate->cv.notify_all();
        }
    }
    void
    on(qb::DownEvent const &event) {
        {
            std::lock_guard lock(_gate->mutex);
            ++_gate->downs;
            _gate->watched                = event.watched;
            _gate->reason                 = event.reason;
            _gate->target_destroyed_first = g_target_destroyed.load();
        }
        _gate->cv.notify_all();
    }
};

TEST(DeathWatch, AWatchOpenedDuringExceptionalDestructorWaitsForIt) {
    reset();
    LateWatchGate gate;
    qb::Main      engine;
    const auto    target = engine.addActor<GatedBomb>(1, &gate);
    engine.addActor<LateWatchProbe>(0, target, &gate);
    engine.start();

    // The second observer tick follows one complete receive phase after watch(). On the old
    // ordering, __watch__ saw stopped and queued a local WatchDown, delivered in that phase.
    bool ready                    = false;
    bool early_down               = false;
    bool destroyed_before_release = false;
    {
        std::unique_lock lock(gate.mutex);
        ready                    = gate.cv.wait_for(lock, 10s, [&] { return gate.pass_after_watch; });
        early_down               = gate.downs != 0;
        destroyed_before_release = g_target_destroyed.load();
        gate.release_destructor  = true; // also release on timeout, before stop/join
    }
    gate.cv.notify_all();

    bool settled = false;
    if (ready && !early_down) {
        std::unique_lock lock(gate.mutex);
        settled = gate.cv.wait_for(lock, 10s, [&] { return gate.settled_after_down; });
    }
    qb::Main::stop();
    engine.join();

    ASSERT_TRUE(ready) << "the watcher did not finish a pass after opening the watch";
    EXPECT_FALSE(early_down) << "DownEvent arrived while the target destructor was blocked";
    EXPECT_FALSE(destroyed_before_release) << "the target destructor passed its barrier before release";
    if (!early_down) {
        EXPECT_TRUE(settled) << "the watch was not answered after destructor release";
    }
    EXPECT_TRUE(engine.hasError()) << "the target core ended on its callback exception";
    EXPECT_TRUE(g_target_destroyed.load());
    std::lock_guard lock(gate.mutex);
    EXPECT_EQ(gate.downs, 1);
    EXPECT_EQ(gate.watched, target);
    EXPECT_EQ(gate.reason, qb::DownReason::core_stopped);
    EXPECT_TRUE(gate.target_destroyed_first);
}

// Core 1's only actor dies in its onInit, so core 1 stops at once. Round after round, the watch from
// core 0 lands on every side of that stop: registered before the reap (`killed`), answered by core 1
// after it (`unknown`), or seen stopped here or announced by core 1 (`core_stopped`) -- any of them
// right, no answer the defect.
TEST(DeathWatch, EveryWatchIsAnsweredWhileItsTargetCoreStops) {
    int by_reason[qb::DownReasons] = {};
    for (int round = 0; round < 200; ++round) {
        reset();
        qb::Main   engine;
        const auto gone = engine.addActor<Ephemeral>(1);
        engine.addActor<PatientWatcher>(0, gone);
        engine.start();
        engine.join();
        ASSERT_EQ(g_seen.size(), 1u) << "round " << round << ": the watch went unanswered";
        const auto reason = g_seen[0].reason;
        ASSERT_TRUE(reason == qb::DownReason::killed || reason == qb::DownReason::unknown || reason == qb::DownReason::core_stopped)
            << "round " << round << ": " << qb::down_reason_name(reason);
        ++by_reason[static_cast<std::size_t>(reason)];
    }
    std::printf("answers over 200 rounds: killed %d, unknown %d, core_stopped %d\n",
                by_reason[static_cast<std::size_t>(qb::DownReason::killed)], by_reason[static_cast<std::size_t>(qb::DownReason::unknown)],
                by_reason[static_cast<std::size_t>(qb::DownReason::core_stopped)]);
}

// --- shutdown with watches in place ---------------------------------------------------------------

std::atomic<int> g_mutual_up{0};
std::atomic<int> g_mutual_wired{0}; // the actors that have opened their watches

class Mutual : public qb::Actor {
    std::vector<qb::ActorId> _peers;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        ++g_mutual_up;
        co_return true;
    }
    void
    watch_all(std::vector<qb::ActorId> const &peers) {
        for (auto const p : peers)
            if (p != id())
                watch(p);
    }
    void
    on(qb::DownEvent const &) {}
};

struct Wire : qb::Event {
    std::vector<qb::ActorId> peers;
    explicit Wire(std::vector<qb::ActorId> p)
        : peers(std::move(p)) {}
};

class WiredMutual : public Mutual {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Wire>(*this);
        co_return co_await Mutual::onInit();
    }
    void
    on(Wire const &w) {
        watch_all(w.peers);
        ++g_mutual_wired;
    }
};

class Conductor : public qb::Actor {
    const std::vector<qb::ActorId> _all;

public:
    explicit Conductor(std::vector<qb::ActorId> all)
        : _all(std::move(all)) {}
    qb::io::async::task<bool>
    onInit() override {
        for (auto const a : _all)
            push<Wire>(a, _all);
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            const auto give_up = qb::mono_now() + 30s;
            while (g_mutual_wired.load() < 8 && qb::mono_now() < give_up)
                co_await ctx.sleep(1ms);
            co_await ctx.sleep(20ms); // every watch is open; its request has reached the other core by then
            qb::Main::stop();
        });
        co_return true;
    }
};

TEST(DeathWatch, TheEngineShutsDownCleanlyWithWatchesInPlace) {
    g_mutual_up    = 0;
    g_mutual_wired = 0;
    std::atomic<int>         letters{0};
    qb::Main                 engine;
    std::vector<qb::ActorId> all;
    for (qb::CoreId core = 0; core < 2; ++core)
        engine.core(core).setDeadLetterHandler([&letters](qb::DeadLetter const &) { ++letters; });
    for (qb::CoreId c = 0; c < 2; ++c)
        for (int i = 0; i < 4; ++i)
            all.push_back(engine.addActor<WiredMutual>(c));
    engine.addActor<Conductor>(0, all);
    engine.start();
    engine.join();
    EXPECT_FALSE(engine.hasError());
    EXPECT_EQ(g_mutual_up.load(), 8);
    EXPECT_EQ(g_mutual_wired.load(), 8) << "every actor watched its seven peers before the stop";
    EXPECT_EQ(letters.load(), 0) << "the death watch's own traffic is never a letter, and every DownEvent is handled";
}

// --- a stop is told to the cores that watched, and to no other (Huly QB-203) ---------------------------------------------

// Up once the target's core thread has returned from its work: a thread_local's destructor runs after the thread's
// function, so after `Main::start_thread` sent that core's stop notices -- each one is in its core's mailbox.
std::atomic<bool> g_target_core_exited{false};

struct CoreExitSentinel {
    ~CoreExitSentinel() {
        g_target_core_exited = true;
        g_target_core_exited.notify_all();
    }
};

// Called on the target's core thread: one sentinel per thread, destroyed when that thread exits.
void
arm_core_exit_sentinel() {
    static thread_local CoreExitSentinel sentinel;
    (void) sentinel;
}

// The watched actor, alone on its core: the core stops when it dies.
class SentinelTarget : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        arm_core_exit_sentinel();
        co_return true;
    }
};

// Watches `target` across cores and kills it; stays up until the engine stops.
class QuietWatcher : public qb::Actor {
    const qb::ActorId _target;

public:
    explicit QuietWatcher(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(_target);
        push<qb::KillEvent>(_target);
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, false});
        ++g_downs;
        g_downs.notify_all();
    }
};

constexpr qb::CoreId kStopCores = 6; // core 0 watches core 1; cores 2 to 5 never talk to anyone

// What a bystander's core has done, published by that core at the end of every pass: the pass, then what it took in.
struct BystanderView {
    std::atomic<std::uint64_t> passes{0};
    std::atomic<std::uint64_t> received{0};
};
std::array<BystanderView, kStopCores> g_bystanders;

// Neither watches nor is watched, and never sends: no event has any business reaching its core. Every pass it publishes
// what its core has taken in so far -- a stop notice would be one.
class Bystander
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &loop) override {
        auto &view = g_bystanders[getIndex()];
        view.received.store(getCoreStats().events_received, std::memory_order_relaxed);
        view.passes.store(loop.iteration, std::memory_order_release); // after `received`: read in that order
    }
};

TEST(DeathWatch, AStoppingCoreTellsTheCoresThatWatchedItAndNoOther) {
    reset();
    g_target_core_exited = false;
    for (auto &view : g_bystanders) {
        view.passes   = 0;
        view.received = 0;
    }
    std::array<std::uint64_t, kStopCores> received{};
    bool                                  drained = true;
    {
        qb::Main engine;
        for (qb::CoreId core = 0; core < kStopCores; ++core)
            engine.core(core).setAffinity(qb::CoreIdSet{qb::NoAffinity}).setLatency(1ms);
        const auto target = engine.addActor<SentinelTarget>(1);
        engine.addActor<QuietWatcher>(0, target);
        for (qb::CoreId core = 2; core < kStopCores; ++core)
            engine.addActor<Bystander>(core);
        engine.start();
        // The watcher has its answer -- stopped before it, it could be killed with the answer still on its way -- and
        // core 1 has stopped: every notice it sent is in its core's mailbox. A bystander's pass that STARTS after this
        // point drains its mailbox before its callback runs: the second pass published after the first reading below
        // is one -- it started after the first, whose callback came after that reading.
        for (int downs = g_downs.load(); downs == 0; downs = g_downs.load())
            g_downs.wait(downs);
        g_target_core_exited.wait(false);
        auto const deadline = std::chrono::steady_clock::now() + 30s;
        for (qb::CoreId core = 2; core < kStopCores; ++core) {
            auto         &view = g_bystanders[core];
            std::uint64_t seen = view.passes.load(std::memory_order_acquire);
            for (int published = 0; published < 2;) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    drained = false;
                    break;
                }
                if (std::uint64_t const now = view.passes.load(std::memory_order_acquire); now != seen) {
                    seen = now;
                    ++published;
                } else
                    std::this_thread::sleep_for(50us);
            }
            received[core] = view.received.load(std::memory_order_relaxed);
        }
        engine.stop();
        engine.join();
        ASSERT_FALSE(engine.hasError());
    }
    ASSERT_TRUE(drained) << "a bystander's core ran no two passes in 30 s after the watched core stopped";
    ASSERT_EQ(g_seen.size(), 1u);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::killed);
    for (qb::CoreId core = 2; core < kStopCores; ++core)
        EXPECT_EQ(received[core], 0u) << "core " << core << " watched nothing and nobody sends to it, yet it took in " << received[core]
                                      << " event(s) once core 1 had stopped: a stopping core told a core that never watched it "
                                         "(Huly QB-203)";
}

// --- a watch still on its way when its target's core stops (Huly QB-1072) --------------------------------------------------
// The schedule that answered `AWatchReachesATargetStillInItsInitAcrossCores` with `core_stopped` on a loaded MSVC host,
// when its target failed its init after a 50 ms sleep: the watcher's core ran its first pass -- the one that flushes the
// watch request -- after the target's core had already stopped. Forced here: the watcher's core holds that pass, in an io
// callback (the io phase runs before the flush), until the target's core thread has exited. The target failed its init
// meanwhile with no watch registered on its core; the request then reaches a stopped core, and the stop notice that core
// sent -- the watcher's core had set its bit in watch() -- answers the watch: `core_stopped`. Right, and deterministic:
// the watched actor's own end was never seen by the watch.

// Fails its onInit() after one wait, and marks its core thread so that the thread's exit can be awaited.
class ExitingFailsInit : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        arm_core_exit_sentinel();
        co_await context().sleep(1ms);
        co_return false;
    }
};

// Watches `target`, then holds its core's first pass until the target's core thread has exited; with a deadline.
class HeldWatcher : public qb::Actor {
    const qb::ActorId _target;

public:
    explicit HeldWatcher(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Go>(*this);
        watch(_target);
        // Captures nothing the actor owns. The poll ends the hold early; the deadline only bounds a broken run.
        qb::io::async::defer([] {
            const auto deadline = std::chrono::steady_clock::now() + 30s;
            while (!g_target_core_exited.load() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(100us);
        });
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(35s);
            ctx.push<Go>();
        });
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_seen.push_back({e.watched, e.reason, g_target_core_exited.load()});
        qb::Main::stop();
        kill();
    }
    void
    on(Go const &) { // the deadline: no answer
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, AWatchStillOnItsWayWhenItsTargetsCoreStopsIsAnsweredCoreStopped) {
    reset();
    g_target_core_exited = false;
    qb::Main   engine;
    const auto target = engine.addActor<ExitingFailsInit>(1);
    engine.addActor<HeldWatcher>(0, target);
    engine.start();
    engine.join();
    ASSERT_EQ(g_seen.size(), 1u) << "the watch went unanswered";
    EXPECT_EQ(g_seen[0].watched, target);
    EXPECT_EQ(g_seen[0].reason, qb::DownReason::core_stopped)
        << "the request reached a stopped core, whose stop notice answers it: " << qb::down_reason_name(g_seen[0].reason);
    EXPECT_TRUE(g_seen[0].target_destroyed_first) << "answered once the target's core had exited, as forced";
}

} // namespace death_watch_test

// ---------------------------------------------------------------------------------------------------------------------
// Many watchers of one actor, many watches of one watcher (Huly QB-1284). A core holds its actors' watchers by watched
// actor, then by watcher (`qb::detail::watcher_table`), and the watches its actors hold open by watcher, then by target
// (`qb::detail::open_watches`), each in the order it came (`qb::detail::ordered_table`): opening a watch, withdrawing
// one and the answer that closes one read that watch, amortized, whatever the number of the others -- where vectors
// were searched before each push and walked whole by each withdrawal and each answer. The order stays theirs.
// ---------------------------------------------------------------------------------------------------------------------
namespace death_watch_table_test {

/// The ids the table hashed or compared.
std::uint64_t g_reads = 0;

/// An actor id whose every comparison is counted.
struct CountedId {
    std::uint64_t value = 0;
    friend bool
    operator==(CountedId const &a, CountedId const &b) noexcept {
        ++g_reads;
        return a.value == b.value;
    }
};

} // namespace death_watch_table_test

template <>
struct std::hash<death_watch_table_test::CountedId> {
    std::size_t
    operator()(death_watch_table_test::CountedId const &id) const noexcept {
        ++death_watch_table_test::g_reads;
        return std::hash<std::uint64_t>{}(id.value);
    }
};

namespace death_watch_table_test {

using Table = qb::detail::watcher_table<CountedId, std::uint64_t, qb::unordered_map>;
using Open  = qb::detail::open_watches<CountedId, std::uint64_t, qb::unordered_map>;

/// The watches `open` holds, read by its walk.
std::size_t
held_watches(Open const &open) {
    std::size_t n = 0;
    open.for_each([&n](CountedId const &, CountedId const &, std::uint64_t) { ++n; });
    return n;
}

/// Whether `open` holds a watch of @p target by @p watcher, read by its walk.
bool
holds_watch(Open const &open, std::uint64_t const watcher, std::uint64_t const target) {
    bool held = false;
    open.for_each([&](CountedId const &w, CountedId const &t, std::uint64_t) { held = held || (w.value == watcher && t.value == target); });
    return held;
}

/// The watchers `table` tells of the end of @p target, as a core that lost the actor does: `told(watcher, ticket)` for each.
template <typename Told>
void
tell(Table &table, CountedId const target, Told told) {
    table.retire(target, qb::DownReason::killed, [&told](CountedId const &watcher, std::uint64_t const ticket) {
        told(watcher, ticket);
        return true;
    });
}

/// The watches `open` gives back for @p watcher, as a core that lost the watcher does: `held(target, ticket)` for each.
template <typename Held>
void
give_back(Open &open, CountedId const watcher, Held held) {
    open.remove_if(watcher, [&held](CountedId const &target, std::uint64_t const ticket) noexcept {
        held(target, ticket);
        return true;
    });
}

/// A seeded sequence (xorshift64).
struct Seeded {
    std::uint64_t state;
    std::uint64_t
    next() noexcept {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return state;
    }
};

enum class Order { oldest_first, newest_first, seeded };

char const *
order_name(Order const order) {
    return order == Order::oldest_first ? "oldest first" : order == Order::newest_first ? "newest first" : "seeded";
}

/// The positions 0..n-1 in the order given.
std::vector<std::uint64_t>
positions(std::uint64_t const n, Order const order, std::uint64_t const seed) {
    std::vector<std::uint64_t> out(n);
    for (std::uint64_t k = 0; k < n; ++k)
        out[k] = order == Order::newest_first ? n - 1 - k : k;
    if (order == Order::seeded) {
        Seeded random{seed};
        for (std::uint64_t k = n; k > 1; --k)
            std::swap(out[k - 1], out[random.next() % k]);
    }
    return out;
}

// No clock: the case counts the ids the table reads. n watchers of one actor open their watches, then withdraw them,
// oldest first, newest first or in a seeded order, for n = 1 000 and 16 000; then n watchers again, and n steps that
// each withdraw a seeded one and open a new one. Each step reads a few ids, amortized: one open rehashes the
// actor's watchers when their index grows, as a hash map does, and one withdrawal packs them once the withdrawn
// outnumber the others -- each a walk of them all, paid for by the steps before it. The vector read n^2/2 ids for the
// opens and as many for the withdrawals.
TEST(WatcherTable, OpeningAndWithdrawingAWatchReadThatWatchWhateverTheActorsOtherWatchers) {
    constexpr std::uint64_t kPerWatch = 16; // a lookup of the actor and one of the watcher, with room for collisions and packs
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        for (const Order order : {Order::oldest_first, Order::newest_first, Order::seeded}) {
            Table           table;
            const CountedId target{1};
            g_reads = 0;
            for (std::uint64_t w = 1; w <= n; ++w)
                table.open(target, CountedId{1000 + w}, w);
            const std::uint64_t opens = g_reads;
            g_reads                   = 0;
            for (const std::uint64_t at : positions(n, order, n))
                table.withdraw(target, CountedId{1001 + at});
            const std::uint64_t withdrawals = g_reads;
            EXPECT_TRUE(table.empty()) << "the last withdrawal drops the actor's entry";
            std::printf("        [%llu watchers, %s] opens read %llu ids, withdrawals %llu\n", static_cast<unsigned long long>(n),
                        order_name(order), static_cast<unsigned long long>(opens), static_cast<unsigned long long>(withdrawals));
            EXPECT_LE(opens, kPerWatch * n) << n << " watchers: the opens read more than their own watches";
            EXPECT_LE(withdrawals, kPerWatch * n)
                << n << " watchers, " << order_name(order) << ": the withdrawals read more than their own watches";
        }
        Table                      table;
        const CountedId            target{1};
        std::vector<std::uint64_t> live;
        for (std::uint64_t w = 1; w <= n; ++w) {
            table.open(target, CountedId{w}, w);
            live.push_back(w);
        }
        Seeded        random{n};
        std::uint64_t next = n + 1;
        g_reads            = 0;
        for (std::uint64_t step = 0; step < n; ++step) {
            const std::size_t at = random.next() % live.size();
            table.withdraw(target, CountedId{live[at]});
            live[at] = next;
            table.open(target, CountedId{next}, next);
            ++next;
        }
        std::printf("        [%llu watchers] %llu withdrawals and as many opens, mixed, read %llu ids\n", static_cast<unsigned long long>(n),
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(g_reads));
        EXPECT_LE(g_reads, 2 * kPerWatch * n) << n << " watchers: a mix of withdrawals and opens read more than their own watches";
        std::uint64_t told = 0;
        tell(table, target, [&told](CountedId const &, std::uint64_t) { ++told; });
        EXPECT_EQ(told, n);
    }
}

// One registration per watcher, a second request replacing its ticket where it stands; a withdrawal of a watch never
// opened, or of an actor nobody watches, changes nothing; the end of the actor tells every watcher once, in the order they
// registered, then the actor has no entry.
TEST(WatcherTable, ASecondRequestReplacesTheTicketAndTheLastWithdrawalLeavesNoEntry) {
    Table           table;
    const CountedId target{1};
    table.open(target, CountedId{11}, 1);
    table.open(target, CountedId{10}, 2);
    table.open(target, CountedId{11}, 3);        // the same watcher again: its ticket replaced, its place kept
    table.withdraw(target, CountedId{12});       // never opened
    table.withdraw(CountedId{2}, CountedId{10}); // an actor nobody watches
    tell(table, CountedId{2}, [](CountedId const &, std::uint64_t) { ADD_FAILURE() << "an actor nobody watches has watchers"; });
    std::vector<std::pair<std::uint64_t, std::uint64_t>> told;
    tell(table, target, [&told](CountedId const &w, std::uint64_t const ticket) { told.emplace_back(w.value, ticket); });
    EXPECT_EQ(told, (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{11, 3}, {10, 2}}));
    EXPECT_TRUE(table.empty());
    tell(table, target, [](CountedId const &, std::uint64_t) { ADD_FAILURE() << "told twice"; });
    table.open(target, CountedId{10}, 4);
    table.withdraw(target, CountedId{10});
    EXPECT_TRUE(table.empty()) << "the last withdrawal leaves nothing for an actor nobody watches";
}

// The watchers of one actor are handed over in the order they registered, whatever was withdrawn: 1 000 watchers with
// seeded ids register; a seeded 700 of them withdraw, in a seeded order -- past the point where the withdrawn outnumber
// the others and the table packs --, some of those left request again (their tickets replaced where they stand) and 200
// new ones register after them. Compared, in order, with a vector that erases in place.
TEST(WatcherTable, AnActorsWatchersAreHandedOverInTheOrderTheyRegisteredWhateverWasWithdrawn) {
    Table                                                table;
    const CountedId                                      target{1};
    std::vector<std::pair<std::uint64_t, std::uint64_t>> model; // watcher, ticket
    Seeded                                               random{0x9e3779b97f4a7c15ull};
    std::uint64_t                                        ticket = 0;
    const auto                                           join   = [&](std::uint64_t const w) {
        table.open(target, CountedId{w}, ++ticket);
        model.emplace_back(w, ticket);
    };
    for (int k = 0; k < 1000; ++k)
        join(random.next() | 1); // odd: never 0, never one of the late ones below
    for (int k = 0; k < 700; ++k) {
        const std::size_t at = random.next() % model.size();
        table.withdraw(target, CountedId{model[at].first});
        model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
        if (k % 7 == 0) { // a second request of one still registered
            auto &again  = model[random.next() % model.size()];
            again.second = ++ticket;
            table.open(target, CountedId{again.first}, again.second);
        }
    }
    for (std::uint64_t w = 2; w <= 400; w += 2)
        join(w);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> told;
    tell(table, target, [&told](CountedId const &w, std::uint64_t const t) { told.emplace_back(w.value, t); });
    EXPECT_EQ(told, model) << "the watchers are handed over in the order they registered";
    EXPECT_TRUE(table.empty());
}

// Whatever the number of an actor's peers -- one, a few, one more than the few the table reads in full, many --, they stand
// in the order they came, each with its own ticket, and the last one to leave leaves nothing: for each n, n watchers of
// one actor and n watches of one watcher come, leave in a seeded order, one in three coming back after the others, and
// every step is compared with a vector that erases in place. One peer that comes and goes reads six ids at most.
TEST(WatcherTable, FewOrManyPeersKeepTheirOrderTheirTicketsAndLeaveNothing) {
    using Peers = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    for (const std::uint64_t n : {1u, 2u, 3u, 7u, 8u, 9u, 31u, 32u, 33u, 34u, 64u, 65u, 66u, 200u}) {
        SCOPED_TRACE(testing::Message() << n << " peers");
        Table           watchers;
        Open            watches;
        const CountedId one{1};
        Peers           model;
        Seeded          random{n};
        std::uint64_t   ticket = 0;
        const auto      come   = [&](std::uint64_t const peer) {
            watchers.open(one, CountedId{peer}, ++ticket);
            ASSERT_TRUE(watches.open(one, CountedId{peer}, ticket));
            model.emplace_back(peer, ticket);
        };
        const auto as_model = [&] {
            Peers walked;
            watches.for_each([&walked](CountedId const &, CountedId const &t, std::uint64_t const tk) { walked.emplace_back(t.value, tk); });
            ASSERT_EQ(walked, model);
        };
        for (std::uint64_t peer = 100; peer < 100 + n; ++peer) {
            come(peer);
            ASSERT_NO_FATAL_FAILURE(as_model());
        }
        for (std::uint64_t step = 0; !model.empty(); ++step) {
            const std::size_t   at   = random.next() % model.size();
            const std::uint64_t peer = model[at].first;
            ASSERT_FALSE(watches.open(one, CountedId{peer}, 9999)) << "open already";
            ASSERT_FALSE(watches.close(one, CountedId{peer}, 9999)) << "another ticket";
            ASSERT_FALSE(watches.withdraw(one, CountedId{99})) << "never opened";
            watchers.withdraw(one, CountedId{99});
            watchers.withdraw(one, CountedId{peer});
            if (step % 2 == 0)
                ASSERT_TRUE(watches.withdraw(one, CountedId{peer}));
            else
                ASSERT_TRUE(watches.close(one, CountedId{peer}, model[at].second));
            model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
            if (step < n && step % 3 == 0)
                come(peer);
            else if (!model.empty() && step % 3 == 1) { // a second request of the oldest: its ticket replaced where it stands
                model.front().second = ++ticket;
                watchers.open(one, CountedId{model.front().first}, ticket);
                ASSERT_TRUE(watches.withdraw(one, CountedId{model.front().first}));
                ASSERT_TRUE(watches.open(one, CountedId{model.front().first}, ticket)); // here it stands last
                Peers told;
                tell(watchers, one, [&told](CountedId const &w, std::uint64_t const tk) { told.emplace_back(w.value, tk); });
                ASSERT_EQ(told, model);
                for (auto const &[w, tk] : told)
                    watchers.open(one, CountedId{w}, tk);
                std::rotate(model.begin(), model.begin() + 1, model.end());
                watchers.withdraw(one, CountedId{model.back().first});
                watchers.open(one, CountedId{model.back().first}, ticket);
            }
            ASSERT_NO_FATAL_FAILURE(as_model());
        }
        EXPECT_TRUE(watchers.empty());
        EXPECT_TRUE(watches.empty());
    }
    Open watches;
    g_reads = 0;
    ASSERT_TRUE(watches.open(CountedId{1}, CountedId{2}, 1));
    ASSERT_TRUE(watches.withdraw(CountedId{1}, CountedId{2}));
    EXPECT_LE(g_reads, 6u) << "one peer: its watcher hashed and compared once to open and once to withdraw, and itself";
}

// One watcher opens n watches, for n = 1 000 and 16 000, as `__watch__` does; then answers
// close them, oldest first, newest first or in a seeded order -- or the watcher withdraws them, in a seeded order. Each
// step reads a few ids, amortized (a rehash as the index grows, a pack once the closed outnumber the others). The
// vector of the watcher's watches read n^2/2 ids to open them and as many to close them.
TEST(OpenWatches, OpeningClosingAndWithdrawingAWatchReadThatWatchWhateverTheWatchersOtherWatches) {
    constexpr std::uint64_t kPerWatch = 16;
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        for (const int mode : {0, 1, 2, 3}) { // closed oldest first, newest first, seeded; withdrawn, seeded
            const Order     order = mode == 0 ? Order::oldest_first : mode == 1 ? Order::newest_first : Order::seeded;
            Open            open;
            const CountedId watcher{1};
            g_reads = 0;
            for (std::uint64_t t = 1; t <= n; ++t)
                ASSERT_TRUE(open.open(watcher, CountedId{1000 + t}, t));
            const std::uint64_t opens = g_reads;
            ASSERT_EQ(held_watches(open), n);
            g_reads = 0;
            for (const std::uint64_t at : positions(n, order, n + mode)) {
                if (mode == 3)
                    ASSERT_TRUE(open.withdraw(watcher, CountedId{1001 + at}));
                else
                    ASSERT_TRUE(open.close(watcher, CountedId{1001 + at}, at + 1));
            }
            const std::uint64_t closes = g_reads;
            EXPECT_TRUE(open.empty()) << "the last one drops the watcher's entry";
            std::printf("        [%llu watches, %s %s] opens read %llu ids, the %s %llu\n", static_cast<unsigned long long>(n),
                        mode == 3 ? "withdrawn" : "closed", order_name(order), static_cast<unsigned long long>(opens),
                        mode == 3 ? "withdrawals" : "answers", static_cast<unsigned long long>(closes));
            EXPECT_LE(opens, kPerWatch * n) << n << " watches: the opens read more than their own watches";
            EXPECT_LE(closes, kPerWatch * n) << n << " watches, " << (mode == 3 ? "withdrawn " : "closed ") << order_name(order)
                                             << ": they read more than their own watches";
        }
    }
}

// An answer closes a watch only when both its target and its ticket are the open watch's; a watch opened twice is
// opened once, its ticket the first; a withdrawal or an answer leaves the others in the order they were opened, and
// what reads them all -- a core's stop, the watcher's removal -- reads them in that order: 1 000 watches opened, a
// seeded 700 closed or withdrawn, past the point where the table packs, 200 opened after them.
TEST(OpenWatches, AnAnswerClosesOnlyTheWatchOfItsTargetAndTicketAndTheOthersKeepTheirOrder) {
    Open            open;
    const CountedId watcher{1};
    for (std::uint64_t t = 1; t <= 6; ++t)
        ASSERT_TRUE(open.open(watcher, CountedId{100 + t}, t));
    EXPECT_FALSE(open.open(watcher, CountedId{103}, 9)) << "a watch open already is not opened again";
    EXPECT_FALSE(open.close(watcher, CountedId{103}, 9)) << "its ticket is the first";
    EXPECT_FALSE(open.close(watcher, CountedId{102}, 3)) << "another watch's ticket";
    EXPECT_FALSE(open.close(CountedId{2}, CountedId{102}, 2)) << "another watcher";
    EXPECT_FALSE(open.close(watcher, CountedId{107}, 2)) << "a target not watched";
    EXPECT_EQ(held_watches(open), 6u);
    EXPECT_TRUE(open.close(watcher, CountedId{102}, 2));
    EXPECT_FALSE(open.close(watcher, CountedId{102}, 2)) << "closed twice";
    EXPECT_TRUE(open.withdraw(watcher, CountedId{104}));
    EXPECT_FALSE(open.withdraw(watcher, CountedId{104})) << "withdrawn twice";
    EXPECT_FALSE(holds_watch(open, watcher.value, 104));
    EXPECT_TRUE(holds_watch(open, watcher.value, 103));
    std::vector<std::pair<std::uint64_t, std::uint64_t>> held;
    give_back(open, watcher, [&held](CountedId const &t, std::uint64_t const ticket) { held.emplace_back(t.value, ticket); });
    EXPECT_EQ(held, (std::vector<std::pair<std::uint64_t, std::uint64_t>>{{101, 1}, {103, 3}, {105, 5}, {106, 6}}));
    EXPECT_TRUE(open.empty());

    std::vector<std::pair<std::uint64_t, std::uint64_t>> model; // target, ticket
    Seeded                                               random{0x2545f4914f6cdd1dull};
    std::uint64_t                                        ticket = 0;
    const auto                                           start  = [&](std::uint64_t const t) {
        ASSERT_TRUE(open.open(watcher, CountedId{t}, ++ticket));
        model.emplace_back(t, ticket);
    };
    for (int k = 0; k < 1000; ++k)
        start(random.next() | 1);
    for (int k = 0; k < 700; ++k) {
        const std::size_t at = random.next() % model.size();
        if (k % 2 == 0)
            ASSERT_TRUE(open.close(watcher, CountedId{model[at].first}, model[at].second));
        else
            ASSERT_TRUE(open.withdraw(watcher, CountedId{model[at].first}));
        model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
        for (int probe = 0; probe < 3; ++probe) { // the others are still found, each by its own ticket
            auto const &[t, tk] = model[random.next() % model.size()];
            ASSERT_TRUE(holds_watch(open, watcher.value, t)) << t;
            ASSERT_FALSE(open.close(watcher, CountedId{t}, tk + 1)) << t << ": closed by another ticket";
        }
    }
    for (std::uint64_t t = 2; t <= 400; t += 2)
        start(t);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> walked;
    open.for_each([&](CountedId const &w, CountedId const &t, std::uint64_t const tk) {
        EXPECT_EQ(w.value, watcher.value);
        walked.emplace_back(t.value, tk);
    });
    EXPECT_EQ(walked, model) << "a walk of every watch reads them in the order they were opened";
    held.clear();
    give_back(open, watcher, [&held](CountedId const &t, std::uint64_t const tk) { held.emplace_back(t.value, tk); });
    EXPECT_EQ(held, model) << "the watcher's removal reads them in the order they were opened";
    EXPECT_TRUE(open.empty());
}

// On the engine: 64 watchers of one actor on its core and 64 on another core open their watches, half of each withdraw
// theirs, and the actor is killed. Each watcher that kept its watch hears one DownEvent; each that withdrew hears none.
// Every step is ordered by the one pipe between two cores: a watcher's ack follows its request, so the conductor kills
// the actor once every watch and every withdrawal has reached its core, and its last word to each watcher follows any
// answer that core sent it.
constexpr int kPerCore = 64;

struct Ready : qb::Event {
    int n = 0;
    explicit Ready(int const number)
        : n(number) {}
};
struct Leave : qb::Event {};
struct Left : qb::Event {};
struct Told : qb::Event {};
struct End : qb::Event {};

std::atomic<int> g_heard[2 * kPerCore];
std::atomic<int> g_ended{0};

class Watched : public qb::Actor {};

class ManyWatcher : public qb::Actor {
    const qb::ActorId _target;
    const qb::ActorId _conductor;
    const int         _n;

public:
    ManyWatcher(qb::ActorId target, qb::ActorId conductor, int n)
        : _target(target)
        , _conductor(conductor)
        , _n(n) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Leave>(*this);
        registerEvent<End>(*this);
        watch(_target);
        push<Ready>(_conductor, _n); // behind the watch request, in the one pipe to the target's core
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        if (e.watched == _target)
            ++g_heard[_n];
        push<Told>(_conductor);
    }
    void
    on(Leave const &) {
        unwatch(_target);
        push<Left>(_conductor); // behind the withdrawal
    }
    void
    on(End const &) {
        ++g_ended;
        kill();
    }
};

class WatchConductor : public qb::Actor {
    const qb::ActorId                     _target;
    std::array<qb::ActorId, 2 * kPerCore> _watchers{};
    int                                   _ready = 0;
    int                                   _left  = 0;
    int                                   _told  = 0;

public:
    explicit WatchConductor(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ready>(*this);
        registerEvent<Left>(*this);
        registerEvent<Told>(*this);
        co_return true;
    }
    void
    on(Ready const &e) {
        _watchers[static_cast<std::size_t>(e.n)] = e.getSource();
        if (++_ready < 2 * kPerCore)
            return;
        for (int n = 1; n < 2 * kPerCore; n += 2) // the odd ones withdraw
            push<Leave>(_watchers[static_cast<std::size_t>(n)]);
    }
    void
    on(Left const &) {
        if (++_left == kPerCore)
            push<qb::KillEvent>(_target); // every watch and every withdrawal has reached the target's core
    }
    void
    on(Told const &) {
        if (++_told < kPerCore)
            return;
        for (auto const w : _watchers) // behind every answer the target's core sent
            push<End>(w);
        kill();
    }
};

TEST(DeathWatch, EachOfManyWatchersOfOneActorIsToldOnceAndAWithdrawnOneIsNot) {
    for (auto &heard : g_heard)
        heard = 0;
    g_ended = 0;
    qb::Main   engine;
    const auto target    = engine.addActor<Watched>(0);
    const auto conductor = engine.addActor<WatchConductor>(0, target);
    for (int n = 0; n < 2 * kPerCore; ++n)
        engine.addActor<ManyWatcher>(n < kPerCore ? 0 : 1, target, conductor, n);
    engine.start();
    engine.join();
    ASSERT_FALSE(engine.hasError());
    EXPECT_EQ(g_ended.load(), 2 * kPerCore);
    for (int n = 0; n < 2 * kPerCore; ++n)
        EXPECT_EQ(g_heard[n].load(), n % 2 == 0 ? 1 : 0)
            << "watcher " << n << " on core " << (n < kPerCore ? 0 : 1) << (n % 2 == 0 ? ": kept its watch" : ": withdrew its watch");
}

// On the engine, one core: 64 watchers of one actor register their watches in a seeded order -- each when the
// conductor tells it to, and the pushes of one core are handled in the order they were made --, a seeded half withdraw
// theirs in a seeded order, and the actor is killed. The others are told, once each, in the order they registered.
constexpr int kOrdered = 64;

std::vector<int> g_pushed_order; // the conductor's; written by core 0 only, as the three below
std::vector<int> g_registered;   // as the watchers registered
std::vector<int> g_withdrawn;
std::vector<int> g_told_order;

struct WatchIt : qb::Event {};

class OrderedWatcher : public qb::Actor {
    const qb::ActorId _target;
    const qb::ActorId _conductor;
    const int         _n;

public:
    OrderedWatcher(qb::ActorId target, qb::ActorId conductor, int n)
        : _target(target)
        , _conductor(conductor)
        , _n(n) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<WatchIt>(*this);
        registerEvent<Leave>(*this);
        registerEvent<End>(*this);
        push<Ready>(_conductor, _n);
        co_return true;
    }
    void
    on(WatchIt const &) {
        watch(_target); // same core: registered on the target's table now
        g_registered.push_back(_n);
    }
    void
    on(Leave const &) {
        unwatch(_target);
        g_withdrawn.push_back(_n);
    }
    void
    on(qb::DownEvent const &e) {
        if (e.watched == _target)
            g_told_order.push_back(_n);
        push<Told>(_conductor);
    }
    void
    on(End const &) {
        kill();
    }
};

class OrderConductor : public qb::Actor {
    const qb::ActorId                 _target;
    std::array<qb::ActorId, kOrdered> _watchers{};
    int                               _ready = 0;
    int                               _told  = 0;

public:
    explicit OrderConductor(qb::ActorId target)
        : _target(target) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ready>(*this);
        registerEvent<Told>(*this);
        co_return true;
    }
    void
    on(Ready const &e) {
        _watchers[static_cast<std::size_t>(e.n)] = e.getSource();
        if (++_ready < kOrdered)
            return;
        for (const auto at : positions(kOrdered, Order::seeded, 0x5851f42d4c957f2dull)) {
            push<WatchIt>(_watchers[at]);
            g_pushed_order.push_back(static_cast<int>(at));
        }
        const auto leaving = positions(kOrdered, Order::seeded, 0x14057b7ef767814full);
        for (std::size_t k = 0; k < kOrdered / 2; ++k)
            push<Leave>(_watchers[leaving[k]]);
        push<qb::KillEvent>(_target); // behind every registration and every withdrawal
    }
    void
    on(Told const &) {
        if (++_told < kOrdered / 2)
            return;
        for (auto const w : _watchers)
            push<End>(w);
        kill();
    }
};

TEST(DeathWatch, TheWatchersOfOneActorAreToldInTheOrderTheyRegisteredWhateverWasWithdrawn) {
    g_pushed_order.clear();
    g_registered.clear();
    g_withdrawn.clear();
    g_told_order.clear();
    {
        qb::Main   engine;
        const auto target    = engine.addActor<Watched>(0);
        const auto conductor = engine.addActor<OrderConductor>(0, target);
        for (int n = 0; n < kOrdered; ++n)
            engine.addActor<OrderedWatcher>(0, target, conductor, n);
        engine.start();
        engine.join();
        ASSERT_FALSE(engine.hasError());
    }
    ASSERT_EQ(g_registered, g_pushed_order) << "the watchers registered in the order the conductor told them to";
    ASSERT_EQ(g_withdrawn.size(), static_cast<std::size_t>(kOrdered / 2));
    std::vector<int> expected;
    for (const int n : g_registered)
        if (std::find(g_withdrawn.begin(), g_withdrawn.end(), n) == g_withdrawn.end())
            expected.push_back(n);
    EXPECT_EQ(g_told_order, expected) << "the watchers that kept their watch are told once each, in the order they registered";
}

// On the engine, the watcher's side: one watcher opens watches of 64 actors on its core and 64 on another, in a seeded
// order, and withdraws a seeded half of each, in a seeded order. It kills the actors of its core, then sets off a
// throw that ends the other core with its actors alive: its own core then answers each watch still open there, in
// the order the watcher opened them (`core_stopped`). Each watch kept is answered once; a withdrawn one is not.
constexpr int kSide = 64;

using namespace std::chrono_literals;

struct SetOff : qb::Event {};
struct Due : qb::Event {};

class SideBomb
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<SetOff>(*this);
        co_return true;
    }
    void
    on(SetOff const &) {
        registerCallback(*this);
    }
    void
    on(qb::LoopEvent const &) override {
        throw std::runtime_error("ends its core, on purpose");
    }
};

struct Heard {
    qb::ActorId    watched{};
    qb::DownReason reason = qb::DownReason::killed;
};

std::vector<Heard>       g_heard_by_one; // written by core 0 only
std::vector<qb::ActorId> g_opened;       // in the order opened
std::vector<qb::ActorId> g_kept;

class OneWatcherOfMany : public qb::Actor {
    const std::vector<qb::ActorId> _here;
    const std::vector<qb::ActorId> _there;
    const qb::ActorId              _bomb;

public:
    OneWatcherOfMany(std::vector<qb::ActorId> here, std::vector<qb::ActorId> there, qb::ActorId bomb)
        : _here(std::move(here))
        , _there(std::move(there))
        , _bomb(bomb) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Due>(*this);
        std::vector<qb::ActorId> all(_here);
        all.insert(all.end(), _there.begin(), _there.end());
        for (const auto at : positions(all.size(), Order::seeded, 0xda942042e4dd58b5ull)) {
            watch(all[at]);
            g_opened.push_back(all[at]);
        }
        for (auto const *side : {&_here, &_there}) {
            const auto               leaving = positions(side->size(), Order::seeded, side == &_here ? 0x1ull : 0x2ull);
            std::vector<qb::ActorId> gone;
            for (std::size_t k = 0; k < side->size() / 2; ++k) {
                unwatch((*side)[leaving[k]]);
                gone.push_back((*side)[leaving[k]]);
            }
            for (auto const id : g_opened)
                if (id.index() == side->front().index() && std::find(gone.begin(), gone.end(), id) == gone.end())
                    g_kept.push_back(id);
        }
        for (const auto at : positions(_here.size(), Order::seeded, 0x3ull))
            push<qb::KillEvent>(_here[at]);
        push<SetOff>(_bomb); // behind every request and withdrawal sent to its core
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(30s);
            ctx.push<Due>();
        });
        co_return true;
    }
    void
    on(qb::DownEvent const &e) {
        g_heard_by_one.push_back({e.watched, e.reason});
        if (g_heard_by_one.size() == g_kept.size())
            finish(); // every watch kept was answered
    }
    void
    on(Due const &) { // the deadline: answers are missing
        finish();
    }

private:
    void
    finish() {
        qb::Main::stop();
        kill();
    }
};

TEST(DeathWatch, OneWatcherOfManyActorsOnTwoCoresIsAnsweredOnceForEachWatchItKept) {
    g_heard_by_one.clear();
    g_opened.clear();
    g_kept.clear();
    qb::Main                 engine;
    std::vector<qb::ActorId> here;
    std::vector<qb::ActorId> there;
    for (int n = 0; n < kSide; ++n) {
        here.push_back(engine.addActor<Watched>(0));
        there.push_back(engine.addActor<Watched>(1));
    }
    const auto bomb = engine.addActor<SideBomb>(1);
    engine.addActor<OneWatcherOfMany>(0, here, there, bomb);
    engine.start();
    engine.join();
    EXPECT_TRUE(engine.hasError()) << "the other core ended on the throw";
    ASSERT_EQ(g_kept.size(), static_cast<std::size_t>(kSide));
    std::vector<qb::ActorId> heard_here;
    std::vector<qb::ActorId> heard_there;
    for (auto const &h : g_heard_by_one) {
        if (h.watched.index() == 0) {
            EXPECT_EQ(h.reason, qb::DownReason::killed) << qb::down_reason_name(h.reason);
            heard_here.push_back(h.watched);
        } else {
            EXPECT_EQ(h.reason, qb::DownReason::core_stopped) << qb::down_reason_name(h.reason);
            heard_there.push_back(h.watched);
        }
    }
    std::vector<qb::ActorId> kept_here;
    std::vector<qb::ActorId> kept_there;
    for (auto const id : g_kept)
        (id.index() == 0 ? kept_here : kept_there).push_back(id);
    std::sort(heard_here.begin(), heard_here.end());
    std::vector<qb::ActorId> sorted_here = kept_here;
    std::sort(sorted_here.begin(), sorted_here.end());
    EXPECT_EQ(heard_here, sorted_here) << "each watch kept on its own core is answered once, a withdrawn one never";
    EXPECT_EQ(heard_there, kept_there) << "the stopped core's watches are answered once each, in the order they were opened";
}

} // namespace death_watch_table_test
