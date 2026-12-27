/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/engine/dead-letters.cpp
 * @brief Every event that reaches no actor is a dead letter: counted, reported with its reason (Huly QB-163).
 *
 * Until 3.3 the engine logged ONE of the ways an event can reach no actor -- a unicast whose type no
 * actor of the core had registered -- and dropped every other one in silence: a unicast to a dead or
 * unknown id whose type SOME actor of the core handles (the common shape of a stale id), a default
 * event (`KillEvent`, `PingEvent`, ...) to an unknown id,
 * the stash of an actor whose asynchronous `onInit()` failed, the residue queued for a core that had
 * stopped. What this file pins, each through the per-core `DeadLetterHandler` and the core's
 * `CoreStats` counters:
 *
 *   - the reason is exact: `not_found` when no live actor holds the destination id, `unhandled` when
 *     a live one does but handles no event of that type -- whichever router path dropped it;
 *   - a removed actor is `not_found`, and a BROADCAST reports nothing (it is owed to nobody); an
 *     event reaching an actor that handles its type but was killed earlier in the SAME pass, not yet
 *     reaped, is skipped unreported -- the one window the dispatch does not cover, pinned so it
 *     stays a decision;
 *   - a failed asynchronous `onInit()` reports every stashed event as `init_failed`, and a full
 *     stash reports its overflow as `stash_overflow` -- each one disposed, none leaked;
 *   - the residue for a stopped core is `peer_stopped`;
 *   - what a core that keeps running sends to a stopped one is discarded, not held until the sender ends
 *     (Huly QB-1370): reported while the sender lives, destroyed once each, never waited for and not offered
 *     to the full ring one by one; a pass discards for a limited time and no more than it found queued, what
 *     is left does not grow behind it, and a watch queued behind the refused events still has its one answer;
 *   - a broadcast to a core the engine does not run reaches no actor and is `not_found` on the core it
 *     reached, the first one, whatever sent it (Huly QB-268);
 *   - a handler that throws is contained: the core carries on and the letter is still counted.
 *
 * The oversize drop's report is pinned with the drop itself (messaging/oversize-event-probe.cpp), and
 * the stash of an actor killed in the very pass its init completed (init/init-gate-disposal.cpp).
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>

namespace dead_letters_test {

using namespace std::chrono_literals;

std::mutex                  g_mu;
std::vector<qb::DeadLetter> g_letters;

void
record(qb::DeadLetter const &letter) {
    std::lock_guard lk(g_mu);
    g_letters.push_back(letter);
}
std::vector<qb::DeadLetter>
letters() {
    std::lock_guard lk(g_mu);
    return g_letters;
}
void
reset() {
    std::lock_guard lk(g_mu);
    g_letters.clear();
}
std::size_t
count(qb::DeadLetterReason const reason) {
    std::lock_guard lk(g_mu);
    std::size_t     n = 0;
    for (auto const &l : g_letters)
        n += l.reason == reason;
    return n;
}

// A payload that counts its live instances: a dropped event must still be destroyed.
std::atomic<int> g_live{0};
struct Counted {
    Counted() noexcept {
        g_live.fetch_add(1, std::memory_order_relaxed);
    }
    Counted(Counted const &) noexcept {
        g_live.fetch_add(1, std::memory_order_relaxed);
    }
    Counted &operator=(Counted const &) = default;
    ~Counted() {
        g_live.fetch_sub(1, std::memory_order_relaxed);
    }
};

struct Ping : qb::Event {};
struct Orphan : qb::Event {}; // registered by no actor anywhere
struct Done : qb::Event {};
struct Loaded : qb::Event {
    Counted payload;
};

const qb::ActorId kNobody = qb::ActorId::ordinary(9999, 0, 1); // no actor ever holds this instance

// --- 1. the reason, whichever router path dropped it -------------------------------------------

class Holder : public qb::Actor { // makes Ping a registered type on the core
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        co_return true;
    }
    void
    on(Ping const &) {}
};

class Bystander : public qb::Actor { // alive, handles neither Ping nor Orphan
public:
    qb::io::async::task<bool>
    onInit() override {
        co_return true;
    }
};

qb::CoreStats g_stats{};

class Driver : public qb::Actor {
    qb::ActorId _holder, _bystander;

public:
    Driver(qb::ActorId holder, qb::ActorId bystander) noexcept
        : _holder(holder)
        , _bystander(bystander) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Done>(*this);
        push<Ping>(kNobody);            // registered type, no such id      -> not_found
        push<Orphan>(kNobody);          // unregistered type, no such id    -> not_found
        push<Ping>(_bystander);         // registered type, live non-holder -> unhandled
        push<Orphan>(_bystander);       // unregistered type, live actor    -> unhandled
        push<qb::KillEvent>(kNobody);   // a default event, no such id      -> not_found
        push<Ping>(qb::BroadcastId(0)); // a broadcast: the holder takes it, nobody else is owed it
        push<Done>(id());               // FIFO: handled after all of the above
        co_return true;
    }
    void
    on(Done const &) {
        g_stats = getCoreStats();
        push<qb::KillEvent>(_holder);
        push<qb::KillEvent>(_bystander);
        kill();
    }
};

TEST(DeadLetters, EveryUnicastThatReachesNoActorIsReportedWithItsReason) {
    reset();
    g_stats = {};
    qb::Main main;
    main.core(0).setDeadLetterHandler(&record);
    const auto holder    = main.addActor<Holder>(0);
    const auto bystander = main.addActor<Bystander>(0);
    const auto driver    = main.addActor<Driver>(0, holder, bystander);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    const auto got = letters();
    ASSERT_EQ(got.size(), 5u) << "five unicasts reached no actor; the broadcast reached the holder";
    struct Want {
        qb::EventId          type;
        qb::ActorId          dest;
        qb::DeadLetterReason reason;
    };
    const Want want[] = {
        {qb::Event::type_to_id<Ping>(), kNobody, qb::DeadLetterReason::not_found},
        {qb::Event::type_to_id<Orphan>(), kNobody, qb::DeadLetterReason::not_found},
        {qb::Event::type_to_id<Ping>(), bystander, qb::DeadLetterReason::unhandled},
        {qb::Event::type_to_id<Orphan>(), bystander, qb::DeadLetterReason::unhandled},
        {qb::Event::type_to_id<qb::KillEvent>(), kNobody, qb::DeadLetterReason::not_found}
    };
    for (std::size_t i = 0; i < 5; ++i) {
        SCOPED_TRACE(i);
        EXPECT_EQ(got[i].event_id, want[i].type);
        EXPECT_EQ(got[i].destination, want[i].dest);
        EXPECT_EQ(got[i].source, driver);
        EXPECT_EQ(got[i].core, 0);
        EXPECT_EQ(got[i].reason, want[i].reason) << qb::dead_letter_reason_name(got[i].reason);
    }
    EXPECT_EQ(g_stats.dead_letters, 5u);
    EXPECT_EQ(g_stats.dead_letters_by_reason[static_cast<std::size_t>(qb::DeadLetterReason::not_found)], 3u);
    EXPECT_EQ(g_stats.dead_letters_by_reason[static_cast<std::size_t>(qb::DeadLetterReason::unhandled)], 2u);
}

// --- 2. a removed actor is not_found; the same-pass window; a broadcast reports nothing --------

class Victim : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        co_return true;
    }
    void
    on(Ping const &) {
        ADD_FAILURE() << "a killed actor received an event";
    }
};

struct Next : qb::Event {};

class Executioner : public qb::Actor {
    qb::ActorId _victim;

public:
    explicit Executioner(qb::ActorId victim) noexcept
        : _victim(victim) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Next>(*this);
        registerEvent<Done>(*this);
        push<qb::KillEvent>(_victim); // pass 1: the victim kills itself; its reap waits for the pass end
        push<Ping>(_victim);          // pass 1, same batch: skipped by the dispatch -- and NOT reported
        push<Next>(id());
        co_return true;
    }
    void
    on(Next const &) {
        push<Ping>(_victim);            // pass 2: the victim is gone -> not_found
        push<Ping>(qb::BroadcastId(0)); // a broadcast is owed to nobody: never a dead letter
        push<Done>(id());
    }
    void
    on(Done const &) {
        kill();
    }
};

TEST(DeadLetters, ARemovedActorIsNotFoundAndABroadcastReportsNothing) {
    reset();
    qb::Main main;
    main.core(0).setDeadLetterHandler(&record);
    const auto victim = main.addActor<Victim>(0);
    main.addActor<Executioner>(0, victim);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    // ONE letter: the Ping of pass 2. The Ping of pass 1 reached an actor killed earlier in the same
    // pass and not yet reaped; the dispatch skips it without a report -- the documented window (a
    // call in that branch, which every event runs through, cost +4 % on the one-core pass probe).
    const auto got = letters();
    ASSERT_EQ(got.size(), 1u);
    EXPECT_EQ(got[0].reason, qb::DeadLetterReason::not_found);
    EXPECT_EQ(got[0].destination, victim);
    EXPECT_EQ(got[0].event_id, qb::Event::type_to_id<Ping>());
}

// --- 3. a failed asynchronous onInit; a full stash ------------------------------------------------

struct AllLoaded : qb::Event {}; // broadcast behind the loads: a broadcast passes the activation gate

// Its init fails once every load is in: whatever the host does, it was Activating when each arrived, and stashed it.
class FailsItsInit : public qb::Actor {
    bool _all_loaded = false;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Loaded>(*this);
        registerEvent<AllLoaded>(*this);
        const auto give_up = qb::mono_now() + 30s;
        while (!_all_loaded && qb::mono_now() < give_up)
            co_await context().sleep(1ms);
        co_return false;
    }
    void
    on(AllLoaded const &) {
        _all_loaded = true;
    }
    void
    on(Loaded const &) {
        ADD_FAILURE() << "an actor whose init failed received a stashed event";
    }
};

class Loader : public qb::Actor {
    qb::ActorId _target;
    int         _n;

public:
    Loader(qb::ActorId target, int n) noexcept
        : _target(target)
        , _n(n) {}
    qb::io::async::task<bool>
    onInit() override {
        for (int i = 0; i < _n; ++i)
            push<Loaded>(_target);
        push<AllLoaded>(qb::BroadcastId(_target.index()));
        kill();
        co_return true;
    }
};

TEST(DeadLetters, AFailedAsyncInitReportsEveryStashedEventAndDisposesIt) {
    reset();
    g_live.store(0);
    constexpr int kStashed = 7;
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto target = main.addActor<FailsItsInit>(0);
        main.addActor<Loader>(0, target, kStashed);
        main.start(false);
        main.join();
    }
    EXPECT_EQ(count(qb::DeadLetterReason::init_failed), static_cast<std::size_t>(kStashed));
    EXPECT_EQ(letters().size(), static_cast<std::size_t>(kStashed));
    EXPECT_EQ(g_live.load(), 0) << "every stashed event is destroyed";
}

TEST(DeadLetters, AFullStashOverflowsFailsTheActivationAndLosesNothingUnreported) {
    reset();
    g_live.store(0);
    constexpr int kSent = 5000; // past the per-actor stash cap (VirtualCore::kActivationStashCap, 4096)
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto target = main.addActor<FailsItsInit>(0);
        main.addActor<Loader>(0, target, kSent);
        main.start(false);
        main.join();
    }
    const auto overflow = count(qb::DeadLetterReason::stash_overflow);
    const auto failed   = count(qb::DeadLetterReason::init_failed);
    EXPECT_GT(overflow, 0u) << "a stash that full must overflow";
    EXPECT_GT(failed, 0u) << "the stash held before the overflow dies with the failed activation";
    EXPECT_EQ(overflow + failed, static_cast<std::size_t>(kSent)) << "every event sent is reported once, by one reason";
    EXPECT_EQ(g_live.load(), 0) << "every event is destroyed, overflowed or stashed";
}

// --- 4. the residue for a stopped core ------------------------------------------------------------

constexpr std::uint64_t kRing = qb::detail::max_deliverable_buckets;
std::atomic<int>        g_peer_stopped{0};

class Gone : public qb::Actor { // core 1's only actor: its core stops at once
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        kill();
        co_return true;
    }
    void
    on(Ping const &) {}
};

struct Again : qb::Event {};

// Watches `gone` until the answer is that its core has stopped, then calls `core_stopped()`, whose burst that core receives none
// of: it answers for its actors until its last drain.
class Outlives : public qb::Actor {
    const qb::mono_time _give_up = qb::mono_now() + 30s;

    virtual void core_stopped() = 0;

protected:
    const qb::ActorId _gone;

public:
    explicit Outlives(qb::ActorId gone) noexcept
        : _gone(gone) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Again>(*this);
        watch(_gone);
        co_return true;
    }
    void
    on(Again const &) {
        watch(_gone);
    }
    void
    on(qb::DownEvent const &down) {
        if (down.reason != qb::DownReason::core_stopped && qb::mono_now() < _give_up) {
            spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
                co_await ctx.sleep(1ms);
                ctx.push<Again>();
            });
            return;
        }
        EXPECT_EQ(down.reason, qb::DownReason::core_stopped) << "core 1 has no actor and still runs";
        core_stopped();
    }
};

class Survivor : public Outlives {
    void
    core_stopped() override {
        for (std::uint64_t i = 0; i < 4 * kRing; ++i) // four rings deep: the stopped core's ring takes one
            push<Ping>(_gone);
        kill(); // this core's shutdown drain finds the rest queued for a stopped core
    }

public:
    using Outlives::Outlives;
};

TEST(DeadLetters, TheResidueForAStoppedCoreIsPeerStopped) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the residue must target another core";
    reset();
    qb::Main main;
    main.core(0).setDeadLetterHandler(&record);
    const auto gone = main.addActor<Gone>(1);
    main.addActor<Survivor>(0, gone);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    const auto stopped = count(qb::DeadLetterReason::peer_stopped);
    EXPECT_GE(stopped, 3 * kRing - 1) << "what the stopped core's ring could not take is reported at shutdown";
    EXPECT_LE(stopped, 4 * kRing);
    for (auto const &l : letters()) {
        EXPECT_EQ(l.reason, qb::DeadLetterReason::peer_stopped);
        EXPECT_EQ(l.destination, gone);
        EXPECT_EQ(l.core, 0);
    }
}

// --- 4b. a core that keeps running and sending to a stopped one (Huly QB-1370) --------------------
// Until 3.4 what a stopped core's full ring refused stayed queued, and grew, until the sender's own end; every pass of
// the sender waited for that ring to empty, up to 512 attempts, as if somebody still read it.

constexpr std::uint32_t kPerRound = static_cast<std::uint32_t>(2 * kRing);
constexpr std::uint32_t kSerials  = 1u << 17; // more than any case sends

std::vector<std::atomic<std::uint8_t>> g_destroyed; // destructor runs, by serial number
std::atomic<std::uint32_t>             g_nb_destroyed{0};

struct Serial {
    std::uint32_t n;
    explicit Serial(std::uint32_t const serial) noexcept
        : n(serial) {}
    Serial(Serial const &)            = delete;
    Serial &operator=(Serial const &) = delete;
    ~Serial() {
        g_destroyed[n].fetch_add(1, std::memory_order_relaxed);
        g_nb_destroyed.fetch_add(1, std::memory_order_relaxed);
    }
};
struct Numbered : qb::Event {
    Serial serial;
    explicit Numbered(std::uint32_t const n) noexcept
        : serial(n) {}
};
struct Round : qb::Event {};

void
reset_serials() {
    g_nb_destroyed.store(0);
    g_destroyed = std::vector<std::atomic<std::uint8_t>>(kSerials);
}
std::uint32_t
not_destroyed_once(std::uint32_t const sent) {
    std::uint32_t wrong = 0;
    for (std::uint32_t n = 0; n < sent; ++n)
        wrong += g_destroyed[n].load() != 1;
    return wrong;
}

// `kPerRound` events for the stopped core and one for itself, `rounds` times. The event to itself is received after a flush met
// everything the round before pushed: what is alive then is what the engine still holds.
class KeepsSending : public Outlives {
    std::uint32_t _rounds;

    void
    core_stopped() override {
        registerEvent<Round>(*this);
        self = this;
        round();
    }
    void
    round() {
        in_this_pass = 0;
        for (std::uint32_t i = 0; i < kPerRound; ++i)
            push<Numbered>(_gone, sent++);
        push<Round>(id());
    }

public:
    // Written by one core's thread, read by the test after join().
    static inline KeepsSending *self         = nullptr; // whom a dead-letter handler sends as
    static inline std::uint32_t sent         = 0;
    static inline std::uint32_t most_alive   = 0;
    static inline std::uint32_t in_this_pass = 0; // letters counted by the handler since the last round
    static inline qb::CoreStats stats{};

    KeepsSending(qb::ActorId gone, std::uint32_t rounds) noexcept
        : Outlives(gone)
        , _rounds(rounds) {
        sent = most_alive = in_this_pass = 0;
        stats                            = {};
    }
    ~KeepsSending() override {
        self = nullptr;
    }
    void
    on(Round const &) {
        most_alive = std::max(most_alive, sent - g_nb_destroyed.load(std::memory_order_relaxed));
        if (--_rounds == 0) {
            stats = getCoreStats();
            kill();
        } else {
            round();
        }
    }
};

TEST(DeadLetters, WhatAStoppedCoreRefusesIsDiscardedWhileItsSenderRuns) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: a core must stop while another one runs";
    constexpr std::uint32_t kSent = 32 * kPerRound;
    reset();
    reset_serials();
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto gone = main.addActor<Gone>(1);
        main.addActor<KeepsSending>(0, gone, 32u);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
        for (auto const &l : letters()) {
            ASSERT_EQ(l.reason, qb::DeadLetterReason::peer_stopped);
            ASSERT_EQ(l.destination, gone);
            ASSERT_EQ(l.core, 0);
        }
    }
    ASSERT_EQ(KeepsSending::sent, kSent);
    // What the ring took, and what a pass whose time was up may have left of a round.
    EXPECT_LE(KeepsSending::most_alive, kRing + kPerRound) << "the sender holds what the stopped core's ring did not take";
    const auto &stats   = KeepsSending::stats;
    const auto  stopped = stats.dead_letters_by_reason[static_cast<std::size_t>(qb::DeadLetterReason::peer_stopped)];
    EXPECT_GE(stopped, kSent - kRing - kPerRound) << "reported while the sender lives";
    EXPECT_GT(stats.sends_blocked, 0u) << "the stopped core's ring was never full: nothing was tested";
    EXPECT_LT(stats.sends_blocked, stopped / 16) << "nobody reads that ring: it is tried once a pass, not once an event";
    EXPECT_EQ(stats.events_dropped, 0u) << "no best-effort event was sent";
    EXPECT_GE(letters().size(), kSent - kRing) << "every event is reported but those the ring took";
    EXPECT_EQ(not_destroyed_once(kSent), 0u) << "every event is destroyed once, refused or taken by the ring";
}

// A handler that answers every letter with another event for the stopped core: each is refused in its turn. The pass that
// discards the first ones ends all the same, and the next one meets the answers.
TEST(DeadLetters, WhatAHandlerSendsBackToAStoppedCoreDoesNotHoldThePass) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: a core must stop while another one runs";
    constexpr std::uint32_t kRounds = 8;
    reset_serials();
    static bool held;
    held = false;
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler([](qb::DeadLetter const &letter) {
            if (KeepsSending::self == nullptr || held)
                return;
            // A pass discards what it found queued: at most the events of every round so far, each sent or answered once.
            held = ++KeepsSending::in_this_pass > kRounds * kPerRound;
            if (!held)
                KeepsSending::self->push<Numbered>(letter.destination, KeepsSending::sent++);
        });
        const auto gone = main.addActor<Gone>(1);
        main.addActor<KeepsSending>(0, gone, kRounds);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_GT(KeepsSending::sent, kRounds * kPerRound) << "no letter was answered: nothing was tested";
    EXPECT_FALSE(held) << "one flush went on discarding what its own discards had the program send";
    EXPECT_EQ(not_destroyed_once(KeepsSending::sent), 0u) << "every event is destroyed once, the answers included";
}

// A dead-letter handler that takes 20 us at least: the millisecond a pass gives to a stopped core (`kFlushYieldTime`,
// VirtualCore.cpp) is over after 50 letters, and the clock is read every 64 events. A loaded host makes it fewer, never more.
void
slow_letter() {
    for (const auto since = qb::mono_now(); qb::mono_now() - since < 20us;)
        ;
}

// Queues four rings for the stopped core at once, then counts at each tick what the flush of that pass discarded.
class LongQueue
    : public Outlives
    , public qb::ICallback {
    const qb::mono_time _end_at = qb::mono_now() + 60s;

    void
    core_stopped() override {
        for (std::uint32_t n = 0; n < kQueued; ++n)
            push<Numbered>(_gone, n);
        registerCallback(*this);
    }

public:
    static constexpr std::uint32_t kQueued  = static_cast<std::uint32_t>(4 * kRing);
    static inline std::uint32_t    reported = 0, in_this_pass = 0, most_in_a_pass = 0;
    static inline std::uint64_t    blocked = 0;

    using Outlives::Outlives;

    void
    on(qb::LoopEvent const &) override {
        most_in_a_pass = std::max(most_in_a_pass, std::exchange(in_this_pass, 0u));
        if (reported < kQueued - kRing && qb::mono_now() < _end_at)
            return;
        blocked = getCoreStats().sends_blocked;
        kill();
    }
};

TEST(DeadLetters, APassDiscardsALongQueueForAStoppedCoreInTurns) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: a core must stop while another one runs";
    reset_serials();
    LongQueue::reported = LongQueue::in_this_pass = LongQueue::most_in_a_pass = 0;
    LongQueue::blocked                                                        = 0;
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler([](qb::DeadLetter const &) {
            ++LongQueue::reported;
            ++LongQueue::in_this_pass;
            slow_letter();
        });
        const auto gone = main.addActor<Gone>(1);
        main.addActor<LongQueue>(0, gone);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_GE(LongQueue::reported, LongQueue::kQueued - kRing) << "every event is reported but those the ring took";
    EXPECT_GT(LongQueue::most_in_a_pass, 0u) << "no pass discarded anything: nothing was tested";
    EXPECT_LE(LongQueue::most_in_a_pass, 128u) << "one pass went on past its time, with the rest of the core's work behind it";
    EXPECT_LT(LongQueue::blocked, LongQueue::kQueued / 16) << "the full ring was tried for each event";
    EXPECT_EQ(not_destroyed_once(LongQueue::kQueued), 0u) << "every event is destroyed once, discarded or taken by the ring";
}

// A core that queues more for a stopped one, at each pass, than the time of a pass discards: 40 ms of letters against 1 ms. The
// pass then takes the time it needs, so that what is left does not grow with each of them.
TEST(DeadLetters, WhatAPassLeavesForAStoppedCoreDoesNotGrow) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: a core must stop while another one runs";
    constexpr std::uint32_t kRounds = 8;
    reset_serials();
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler([](qb::DeadLetter const &) { slow_letter(); });
        const auto gone = main.addActor<Gone>(1);
        main.addActor<KeepsSending>(0, gone, kRounds);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    ASSERT_EQ(KeepsSending::sent, kRounds * kPerRound);
    EXPECT_LE(KeepsSending::most_alive, kRing + kPerRound) << "each pass left more than the one before";
    EXPECT_EQ(not_destroyed_once(KeepsSending::sent), 0u) << "every event is destroyed once";
}

// The core of a watched actor stops with the watch's request still queued behind the events it refused: the request goes with
// them, unreported, and the watch has the answer of the stop, once. So does the next watch, asked of a stopped core.
std::atomic<bool> g_queued{false};

class Busy : public qb::Actor { // holds its core until everything is queued for it, then ends with it
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ping>(*this);
        co_return true;
    }
    void
    on(Ping const &) {
        for (const auto give_up = qb::mono_now() + 30s; !g_queued.load(std::memory_order_acquire) && qb::mono_now() < give_up;)
            std::this_thread::yield();
        kill();
    }
};

class WatchesBehind : public qb::Actor {
    qb::ActorId _busy;
    int         _quiet = 0;

public:
    static constexpr std::uint32_t            kSent = static_cast<std::uint32_t>(16 * kRing); // a core that ends reads few rings
    static inline std::vector<qb::DownReason> answers;

    explicit WatchesBehind(qb::ActorId busy) noexcept
        : _busy(busy) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Round>(*this);
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> { // a watch left unanswered must not hang the test
            co_await ctx.sleep(60s);
            (void) ctx;
            qb::Main::stop();
        });
        push<Ping>(_busy);
        for (std::uint32_t i = 0; i < kSent; ++i)
            push<Numbered>(_busy, i);
        watch(_busy);
        g_queued.store(true, std::memory_order_release);
        co_return true;
    }
    void
    on(qb::DownEvent const &down) {
        answers.push_back(down.reason);
        if (answers.size() == 1)
            watch(_busy);
        else
            push<Round>(id());
    }
    void
    on(Round const &) { // a few passes more, for an answer too many
        if (++_quiet == 16)
            kill();
        else
            push<Round>(id());
    }
};

TEST(DeadLetters, AWatchQueuedBehindWhatAStoppedCoreRefusedHasItsOneAnswer) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the watched actor ends with its own core";
    reset();
    reset_serials();
    g_queued.store(false);
    WatchesBehind::answers.clear();
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto busy = main.addActor<Busy>(1);
        main.addActor<WatchesBehind>(0, busy);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_EQ(WatchesBehind::answers, (std::vector{qb::DownReason::core_stopped, qb::DownReason::core_stopped}))
        << "two watches, one answer each";
    EXPECT_GT(letters().size(), 0u) << "the core refused nothing: nothing was tested";
    for (auto const &l : letters()) {
        ASSERT_EQ(l.reason, qb::DeadLetterReason::peer_stopped);
        ASSERT_EQ(l.event_id, qb::Event::type_to_id<Numbered>()) << "a watch's own events are never dead letters";
    }
    EXPECT_EQ(not_destroyed_once(WatchesBehind::kSent), 0u) << "every event is destroyed once, received, refused or left in the ring";
}

// --- 5. a handler that throws ---------------------------------------------------------------------

std::atomic<int> g_thrown{0};
qb::CoreStats    g_after_throw{};

class ThrowingDriver : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Done>(*this);
        push<Orphan>(kNobody);
        push<Orphan>(kNobody);
        push<Done>(id());
        co_return true;
    }
    void
    on(Done const &) {
        g_after_throw = getCoreStats();
        kill();
    }
};

// --- 6. a broadcast to a core the engine does not run (Huly QB-268) --------------------------------
// Every id outside the core set aliases the first core's pipe and mailbox (`CoreSet::resolve` gives it
// index 0), so an event to a core the engine does not run lands on the first core. A unicast found no
// actor there and was a `not_found` letter; a BROADCAST was fanned out to every actor of that core: on an
// engine of cores 1 and 3, a `Hello` to `BroadcastId(2)` reached core 1's actors, and a `KillEvent` so
// addressed killed them all. It now reaches no actor and is reported once, `not_found`, by the core it
// reached, its payload disposed -- whatever primitive sent it and whatever router path meets it. A core id past
// qb::MaxCores is not a core at all: an identity carries 8 bits of core (QB-970), so `BroadcastId(300)` is the
// invalid id, never a broadcast to another core, and what it carries is a unicast to NotFound.

struct Hello : qb::Event {
    Counted payload;
};
struct Sync : qb::Event {};

constexpr qb::CoreId kLowCore = 1, kHighCore = 3; // cores 0, 2 and 5 are absent, and 300 is past qb::MaxCores
std::atomic<int>     g_misaddressed{0};           // a Hello whose BroadcastId names another core than its receiver's
std::atomic<int>     g_hello_on[4]{};             // valid Hello receptions, by core
std::atomic<bool>    g_synced{false};

class Listener : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Hello>(*this);
        registerEvent<Ping>(*this);
        registerEvent<Sync>(*this);
        co_return true;
    }
    void
    on(Hello const &hello) {
        if (hello.getDestination().is_broadcast() && hello.getDestination().index() != getIndex())
            g_misaddressed.fetch_add(1);
        else
            g_hello_on[getIndex()].fetch_add(1);
    }
    void
    on(Ping const &) {}
    void
    on(Sync const &) { // behind everything the driver queued for this core: all of it has been received
        g_synced.store(true);
        qb::Main::stop();
    }
};

class MisaddressingDriver : public qb::Actor {
    qb::ActorId _low_listener;

public:
    explicit MisaddressingDriver(qb::ActorId low_listener) noexcept
        : _low_listener(low_listener) {}
    qb::io::async::task<bool>
    onInit() override {
        // A deadlock guard, never the oracle: a listener the defect kills never stops the engine.
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(10s);
            (void) ctx;
            qb::Main::stop();
        });
        broadcast<Hello>();                              // control: every listener, once
        push<Hello>(qb::BroadcastId(kHighCore));         // control: this core's listener, once
        push<Hello>(qb::BroadcastId(2));                 // absent, between the two
        push<Hello>(qb::BroadcastId(0));                 // absent, below
        push<Hello>(qb::BroadcastId(5));                 // absent, above
        push<Hello>(qb::BroadcastId(300));               // past qb::MaxCores: names no core, a unicast to NotFound
        push<Orphan>(qb::BroadcastId(2));                // a type nobody subscribed: the router's other path
        push<qb::KillEvent>(qb::BroadcastId(2));         // a default event: kills nobody
        send<Ping>(qb::BroadcastId(2));                  // send: straight into the first core's ring
        push<Ping>(qb::ActorId::ordinary(9999u, 2, 1u)); // control: a unicast to an absent core is not_found
        push<Sync>(_low_listener);                       // FIFO behind all of the above, to the first core
        co_return true;
    }
};

TEST(DeadLetters, ABroadcastToACoreTheEngineDoesNotRunReachesNoActor) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the misaddressed events cross from core 3 to core 1";
    reset();
    g_live.store(0);
    g_misaddressed.store(0);
    for (auto &n : g_hello_on)
        n.store(0);
    g_synced.store(false);
    {
        qb::Main main;
        main.core(kLowCore).setDeadLetterHandler(&record);
        main.core(kHighCore).setDeadLetterHandler(&record);
        const auto low = main.addActor<Listener>(kLowCore);
        main.addActor<Listener>(kHighCore);
        main.addActor<MisaddressingDriver>(kHighCore, low);
        main.start();
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(qb::BroadcastId(300).is_valid()) << "a core past qb::MaxCores is no core: never wrapped onto 300 % 256";
    EXPECT_TRUE(g_synced.load()) << "the first core's listener was killed by a KillEvent addressed to core 2";
    EXPECT_EQ(g_misaddressed.load(), 0) << "a broadcast to a core the engine does not run reached the first core's actors";
    EXPECT_EQ(g_hello_on[kLowCore].load(), 1) << "control: broadcast<Hello>() reaches core 1 once";
    EXPECT_EQ(g_hello_on[kHighCore].load(), 2) << "control: broadcast<Hello>() and BroadcastId(3) reach core 3";
    EXPECT_EQ(g_live.load(), 0) << "every Hello payload is destroyed, the dropped ones included";

    const auto  got        = letters();
    std::size_t broadcasts = 0, unicasts = 0;
    for (auto const &l : got) {
        SCOPED_TRACE(qb::event_type_name(l.event_id));
        EXPECT_EQ(l.reason, qb::DeadLetterReason::not_found);
        EXPECT_EQ(l.core, kLowCore) << "reported by the core the event reached";
        EXPECT_NE(l.destination.index(), kLowCore);
        EXPECT_NE(l.destination.index(), kHighCore);
        (l.destination.is_broadcast() ? broadcasts : unicasts) += 1;
    }
    EXPECT_EQ(broadcasts, 6u) << "three Hello, the Orphan, the KillEvent and the sent Ping, each reported once";
    EXPECT_EQ(unicasts, 2u) << "control: the unicast to core 2, and the Hello to BroadcastId(300), which is NotFound";
}

TEST(DeadLetters, AHandlerThatThrowsIsContainedAndTheLetterStillCounted) {
    g_thrown.store(0);
    g_after_throw = {};
    qb::Main main;
    main.core(0).setDeadLetterHandler([](qb::DeadLetter const &) {
        g_thrown.fetch_add(1);
        throw std::runtime_error("dead-letter handler failure");
    });
    main.addActor<ThrowingDriver>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError()) << "the throw stays in the dead-letter path";
    EXPECT_EQ(g_thrown.load(), 2);
    EXPECT_EQ(g_after_throw.dead_letters, 2u);
}

} // namespace dead_letters_test
