/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/pubsub-dead-subscribers.cpp
 * @brief `qb::PubSub<Topic>` must not accumulate subscribers that are already dead.
 *
 * The bus keeps a plain `std::vector<qb::ActorId>` and only ever removes an entry through an
 * explicit `unsubscribe()`. A subscriber that is simply killed — the normal way an actor ends —
 * leaves its id behind forever, and every later `publish()` still constructs a `Topic` event for
 * it, routes it, finds no handler and disposes it.
 *
 * That matters because the framework prunes its *own* equivalent map: `VirtualCore::removeActor`
 * calls `unregisterEvents(id)`, which drops the actor from every event's handler map in the
 * router. A user-space mirror of that map with no such hook grows without bound in any system
 * whose subscribers churn (a bus per connection, per session, per request), and each publish pays
 * for every corpse.
 *
 * This pins the behaviour a bus owes its users: after a subscriber dies, it must stop being
 * counted and stop being published to.
 */

#include <array>
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstddef>
#include <functional>
#include <set>
#include <string>
#include <utility>
#include <gtest/gtest.h>
#include <vector>
#include <qb/actor.h>
#include <qb/main.h>
#include <qb/io/async/coroutine.h>
#include <qb/core/patterns/pubsub.h>

#include "../../shared/InitFixtures.h"
#include "../../../io/shared/own_log.h"

namespace {

// An init waits here for a condition, however slow the host: the bound on an init is init-deadline.cpp's subject.
[[maybe_unused]] const qb::test::ScopedDeadline kInitsMayTakeLong{600'000'000'000ull};

constexpr std::size_t kSubscribers = 8; ///< half are killed before the publish

std::atomic<int>         g_delivered{0};
std::atomic<std::size_t> g_count_after_deaths{0};

struct Tick : public qb::Event {
    int seq;
    explicit Tick(int s)
        : seq(s) {}
};

/// Subscribes on init; the odd-indexed ones kill themselves as soon as they are told to.
class Sub final : public qb::Actor {
    const bool _dies;

public:
    explicit Sub(bool dies)
        : _dies(dies) {}

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Tick>(*this);
        this->getService<qb::PubSub<Tick>>()->subscribe(id());
        if (_dies)
            kill(); // dies WITHOUT unsubscribing — the ordinary actor ending
        co_return true;
    }
    void
    on(Tick const &) {
        g_delivered.fetch_add(1, std::memory_order_relaxed);
    }
};

/// Runs one loop pass after the deaths, then publishes and records what the bus believes.
class Publisher final
    : public qb::Actor
    , public qb::ICallback {
    int _tick = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        ++_tick;
        if (_tick == 3) { // give the reap phase time to destroy the killed subscribers
            auto *bus = this->getService<qb::PubSub<Tick>>();
            g_count_after_deaths.store(bus->subscriber_count(), std::memory_order_relaxed);
            bus->publish(42);
        } else if (_tick > 6) {
            // The bus is a ServiceActor and never kills itself, so the core would otherwise
            // never empty `_actors`. Stop the engine the way the other pubsub tests do.
            qb::Main::stop();
        }
    }
};

} // namespace

TEST(PubSubDeadSubscribers, KilledSubscribersAreNeitherCountedNorPublishedTo) {
    g_delivered          = 0;
    g_count_after_deaths = 0;

    {
        qb::Main main;
        main.addActor<qb::PubSub<Tick>>(0);
        for (std::size_t i = 0; i < kSubscribers; ++i)
            main.addActor<Sub>(0, /*dies=*/(i % 2) == 1);
        main.addActor<Publisher>(0);
        main.start(false);
        main.join();
    }

    const auto expected_live = static_cast<std::size_t>(kSubscribers / 2);

    EXPECT_EQ(g_count_after_deaths.load(), expected_live)
        << "the bus still counts subscribers that have already been destroyed: its vector only "
           "shrinks on an explicit unsubscribe(), so a killed subscriber leaks its slot forever "
           "and every publish keeps building a Topic event for it";
    EXPECT_EQ(g_delivered.load(), static_cast<int>(expected_live)) << "only live subscribers may receive a publication";
}

// ---------------------------------------------------------------------------------------------
// The invariant the prune actually exists for — and why the obvious test for it is degenerate.
//
// The first test passes even with EVERY prune removed: `subscriber_count()` filters by liveness,
// and a dead id cannot receive anything because the router finds no handler for it. So it pins
// correctness, not boundedness.
//
// The obvious boundedness test — churn generations of subscribers and watch the list grow — was
// ALSO degenerate with 32-bit ids, and it took a measurement to see why: `VirtualCore` recycled
// actor ids (the smallest free one), so a subscriber that died freed its id for the next one, which
// then hit `subscribe()`'s duplicate check and never grew the list. Measured peak with and without
// the prune: 1 slot over 64 generations, identical. Since 3.3 a recycled slot comes back under a
// new generation (QB-970): the duplicate check misses, and the prune is what bounds the list.
//
// What this pins instead is exactly what the design guarantees: `_subscribers` only grows in
// `subscribe()` — pruning on every publish cost a measured 10-14% of dispatch throughput and was
// moved out — so a later `subscribe()` must reclaim the slots of subscribers that died while
// others stayed alive (their ids are NOT recycled, since the survivors still hold theirs).
// Since 3.4 the subscribe that prunes is the one that finds the list doubled since the last prune
// (Huly QB-1284): the eight ids were kept by the prune the fifth subscribe made at four, so the
// next is due at eight -- the late subscriber's. `SubscriberList.*` below holds the bound itself.
// ---------------------------------------------------------------------------------------------

namespace {

std::atomic<std::size_t> g_slots_before{0};
std::atomic<std::size_t> g_slots_after{0};
std::vector<qb::ActorId> g_reclaim_ids;

/// Subscribes and STAYS ALIVE through init, so every id is in the list before any death.
class StableSub final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Tick>(*this);
        this->getService<qb::PubSub<Tick>>()->subscribe(id());
        g_reclaim_ids.push_back(id());
        co_return true;
    }
    void
    on(Tick const &) {}
};

class LateSub final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Tick>(*this);
        this->getService<qb::PubSub<Tick>>()->subscribe(id());
        co_return true;
    }
    void
    on(Tick const &) {}
};

/// tick 1: kill half. tick 3: record slots (deaths reaped, nothing subscribed since).
/// tick 4: subscribe one more — the growth point, which must reclaim. tick 6: record again.
class ReclaimDriver final
    : public qb::Actor
    , public qb::ICallback {
    int _tick = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        auto *bus = this->getService<qb::PubSub<Tick>>();
        ++_tick;
        if (_tick == 1) {
            for (std::size_t i = 1; i < g_reclaim_ids.size(); i += 2)
                this->template push<qb::KillEvent>(g_reclaim_ids[i]);
        } else if (_tick == 3) {
            g_slots_before.store(bus->tracked_slot_count(), std::memory_order_relaxed);
        } else if (_tick == 4) {
            this->template addRefActor<LateSub>(); // the growth point — must prune first
        } else if (_tick == 6) {
            g_slots_after.store(bus->tracked_slot_count(), std::memory_order_relaxed);
        } else if (_tick > 7) {
            qb::Main::stop();
        }
    }
};

} // namespace

TEST(PubSubDeadSubscribers, ALaterSubscribeReclaimsDeadSlots) {
    g_slots_before.store(0, std::memory_order_relaxed);
    g_slots_after.store(0, std::memory_order_relaxed);
    g_reclaim_ids.clear();

    {
        qb::Main main;
        main.addActor<qb::PubSub<Tick>>(0);
        for (std::size_t i = 0; i < kSubscribers; ++i)
            main.addActor<StableSub>(0);
        main.addActor<ReclaimDriver>(0);
        main.start(false);
        main.join();
    }

    const auto live = static_cast<std::size_t>(kSubscribers / 2);

    ASSERT_EQ(g_slots_before.load(), kSubscribers)
        << "precondition: all " << kSubscribers << " ids are in the list, and nothing has subscribed since the deaths";
    EXPECT_EQ(g_slots_after.load(), live + 1) << "after a new subscribe the bus holds " << g_slots_after.load() << " ids instead of "
                                              << (live + 1) << " (the " << live
                                              << " survivors plus the newcomer): `subscribe()` is not reclaiming the slots of "
                                                 "subscribers that died, so the list grows without bound as subscribers churn";
}

namespace pubsub_service_address_test {

struct SubscriberTag {};
std::atomic<int>         g_service_constructed{0};
std::atomic<int>         g_service_destroyed{0};
std::atomic<int>         g_service_delivered{0};
std::atomic<bool>        g_logical_alive{false};
std::atomic<bool>        g_old_instance_dead{false};
std::atomic<bool>        g_replacement_alive{false};
std::atomic<bool>        g_replacement_distinct{false};
std::atomic<std::size_t> g_count_initial{0};
std::atomic<std::size_t> g_count_after_prune{0};
std::atomic<std::size_t> g_slots_after_prune{0};
std::atomic<std::size_t> g_count_after_replacement{0};

class ServiceSubscriber : public qb::ServiceActor<SubscriberTag> {
public:
    ServiceSubscriber() {
        ++g_service_constructed;
    }
    ~ServiceSubscriber() override {
        ++g_service_destroyed;
    }
    qb::io::async::task<bool>
    onInit() final {
        registerEvent<Tick>(*this);
        co_return true;
    }
    void
    on(Tick const &) {
        ++g_service_delivered;
    }
};

class Driver
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorId _original;
    int         _pass = 0;

public:
    explicit Driver(qb::ActorId original)
        : _original(original) {}
    qb::io::async::task<bool>
    onInit() final {
        registerEvent<Tick>(*this);
        registerCallback(*this);
        co_return true;
    }
    void
    on(Tick const &) {}
    void
    on(qb::LoopEvent const &) final {
        ++_pass;
        if (_pass == 1) {
            const auto address = getServiceId<SubscriberTag>(getIndex());
            auto      *bus     = getService<qb::PubSub<Tick>>();
            bus->subscribe(address);
            g_logical_alive.store(is_actor_alive(address));
            g_count_initial.store(bus->subscriber_count());
            bus->subscribe(id()); // a second subscribe invokes pruning of the logical service
            g_count_after_prune.store(bus->subscriber_count());
            g_slots_after_prune.store(bus->tracked_slot_count());
            bus->publish(17);
        } else if (_pass == 3) {
            push<qb::KillEvent>(_original);
        } else if (_pass == 5) {
            const auto replacement = addRefActor<ServiceSubscriber>();
            g_replacement_distinct.store(replacement.valid() && replacement.id() != _original && replacement.id().slot() == _original.slot());
            g_old_instance_dead.store(!is_actor_alive(_original));
            g_replacement_alive.store(replacement.valid() && is_actor_alive(replacement.id())
                                      && is_actor_alive(getServiceId<SubscriberTag>(getIndex())));
            auto *bus = getService<qb::PubSub<Tick>>();
            g_count_after_replacement.store(bus->subscriber_count());
            bus->publish(99); // the retained logical subscription follows this instance
        } else if (_pass == 8) {
            push<qb::KillEvent>(qb::BroadcastId(getIndex()));
        }
    }
};

} // namespace pubsub_service_address_test

TEST(PubSubDeadSubscribers, LogicalServiceSubscriberSurvivesPruningAndFollowsTheCurrentInstance) {
    using namespace pubsub_service_address_test;
    g_service_constructed.store(0);
    g_service_destroyed.store(0);
    g_service_delivered.store(0);
    g_logical_alive.store(false);
    g_old_instance_dead.store(false);
    g_replacement_alive.store(false);
    g_replacement_distinct.store(false);
    g_count_initial.store(0);
    g_count_after_prune.store(0);
    g_slots_after_prune.store(0);
    g_count_after_replacement.store(0);
    qb::Main main;
    main.addActor<qb::PubSub<Tick>>(0);
    const auto original = main.addActor<ServiceSubscriber>(0);
    ASSERT_TRUE(original.is_service_instance());
    main.addActor<Driver>(0, original);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());
    EXPECT_EQ(g_service_constructed.load(), 2);
    EXPECT_EQ(g_service_destroyed.load(), 2);
    EXPECT_TRUE(g_logical_alive.load());
    EXPECT_EQ(g_count_initial.load(), 1u);
    EXPECT_EQ(g_count_after_prune.load(), 2u);
    EXPECT_EQ(g_slots_after_prune.load(), 2u);
    EXPECT_TRUE(g_replacement_distinct.load());
    EXPECT_TRUE(g_old_instance_dead.load());
    EXPECT_TRUE(g_replacement_alive.load());
    EXPECT_EQ(g_count_after_replacement.load(), 2u);
    EXPECT_EQ(g_service_delivered.load(), 2) << "both service instances must receive the retained logical subscription";
}

// ---------------------------------------------------------------------------------------------
// What a subscribe and an unsubscribe read (Huly QB-1284). The bus's list (`qb::detail::subscriber_list`) finds a
// subscriber by its id, and reclaims the dead in a prune that a subscribe runs only once the list has doubled since
// the last one: no subscribe walks the others unless it pays for itself, and the list stays within twice what the
// last prune kept, plus one. An unsubscribe leaves a hole, packed once the holes outnumber the subscribers or by the
// next prune -- a publication packs nothing; the subscribers keep the order they subscribed in. Run on ids and an alive
// check of the test's own, which count; no clock is read.
// ---------------------------------------------------------------------------------------------
namespace pubsub_subscriber_list_test {

std::uint64_t g_ids    = 0; ///< ids hashed or compared
std::uint64_t g_checks = 0; ///< alive checks asked

std::uint64_t g_moved = 0; ///< ids copied or moved

struct CountedId {
    std::uint64_t value = 0;
    CountedId()         = default;
    CountedId(std::uint64_t const v) noexcept // NOLINT: an id is built from its number, as the cases write it
        : value(v) {}
    CountedId(CountedId const &other) noexcept
        : value(other.value) {
        ++g_moved;
    }
    CountedId &
    operator=(CountedId const &other) noexcept {
        value = other.value;
        ++g_moved;
        return *this;
    }
    friend bool
    operator==(CountedId const &a, CountedId const &b) noexcept {
        ++g_ids;
        return a.value == b.value;
    }
};

} // namespace pubsub_subscriber_list_test

template <>
struct std::hash<pubsub_subscriber_list_test::CountedId> {
    std::size_t
    operator()(pubsub_subscriber_list_test::CountedId const &id) const noexcept {
        ++pubsub_subscriber_list_test::g_ids;
        return std::hash<std::uint64_t>{}(id.value);
    }
};

namespace pubsub_subscriber_list_test {

using List = qb::detail::subscriber_list<CountedId>;

/// An alive check over the ids the test killed.
struct Alive {
    std::set<std::uint64_t> const *dead;
    bool
    operator()(CountedId const &id) const noexcept {
        ++g_checks;
        return dead->count(id.value) == 0;
    }
};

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

// n subscribers, all alive, subscribe one by one, then unsubscribe oldest first, newest first or in a seeded order,
// for n = 1 000 and 16 000; then n subscribers again, and n steps that each unsubscribe a seeded one and subscribe a
// new one. The subscribes ask a few alive checks each on the whole (a prune runs each time the list has doubled) and
// read a few ids each -- a rehash when the index grows reads them all once, as a hash map does --, and the
// unsubscribes a few ids each, amortized: one of them packs the list once the holes outnumber the subscribers, a walk
// paid for by the unsubscribes before it. Pruning first and scanning for a duplicate on every subscribe asked n^2/2
// checks; the removal read n^2/2.
TEST(SubscriberList, ASubscribeAndAnUnsubscribeReadTheirOwnEntryWhateverTheOtherSubscribers) {
    constexpr std::uint64_t       kPer = 16;
    const std::set<std::uint64_t> none;
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        for (const int order : {0, 1, 2}) { // oldest first, newest first, seeded
            List list;
            g_ids    = 0;
            g_checks = 0;
            for (std::uint64_t i = 1; i <= n; ++i)
                ASSERT_TRUE(list.add(CountedId{i}, Alive{&none}));
            const std::uint64_t ids_subscribe = g_ids;
            const std::uint64_t checks        = g_checks;
            g_ids                             = 0;
            ASSERT_FALSE(list.add(CountedId{1}, Alive{&none})) << "a subscribe is idempotent";
            const std::uint64_t ids_duplicate = g_ids;
            ASSERT_EQ(list.size(), n);
            std::vector<std::uint64_t> leaving(n);
            for (std::uint64_t k = 0; k < n; ++k)
                leaving[k] = order == 1 ? n - k : k + 1;
            Seeded random{n};
            if (order == 2)
                for (std::uint64_t k = n; k > 1; --k)
                    std::swap(leaving[k - 1], leaving[random.next() % k]);
            g_ids = 0;
            for (const std::uint64_t id : leaving)
                ASSERT_TRUE(list.remove(CountedId{id}));
            const std::uint64_t ids_unsubscribe = g_ids;
            EXPECT_EQ(list.size(), 0u);
            EXPECT_EQ(list.slots(), 0u);
            std::printf("        [%llu subscribers, %s] subscribes: %llu alive checks, %llu ids; a duplicate %llu ids; the unsubscribes "
                        "%llu ids\n",
                        static_cast<unsigned long long>(n),
                        order == 0   ? "oldest first"
                        : order == 1 ? "newest first"
                                     : "seeded",
                        static_cast<unsigned long long>(checks), static_cast<unsigned long long>(ids_subscribe),
                        static_cast<unsigned long long>(ids_duplicate), static_cast<unsigned long long>(ids_unsubscribe));
            EXPECT_LE(checks, 2 * n) << n << " subscribes: the prunes asked more than they are paid for";
            EXPECT_LE(ids_subscribe, kPer * n) << n << " subscribes";
            EXPECT_LE(ids_duplicate, kPer) << n << " subscribers: a duplicate subscribe read more than its own entry";
            EXPECT_LE(ids_unsubscribe, kPer * n) << n << " subscribers: the unsubscribes read more than their own entries";
        }
        List                       list;
        std::vector<std::uint64_t> live;
        for (std::uint64_t i = 1; i <= n; ++i) {
            list.add(CountedId{i}, Alive{&none});
            live.push_back(i);
        }
        Seeded        random{3 * n};
        std::uint64_t next = n + 1;
        std::size_t   most = 0;
        g_ids              = 0;
        g_checks           = 0;
        for (std::uint64_t step = 0; step < n; ++step) {
            const std::size_t at = random.next() % live.size();
            ASSERT_TRUE(list.remove(CountedId{live[at]}));
            live[at] = next;
            ASSERT_TRUE(list.add(CountedId{next++}, Alive{&none}));
            most = std::max(most, list.slots());
        }
        std::printf("        [%llu subscribers] %llu unsubscribes and as many subscribes, mixed: %llu ids, %llu alive checks, at most %zu "
                    "slots\n",
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(n), static_cast<unsigned long long>(g_ids),
                    static_cast<unsigned long long>(g_checks), most);
        EXPECT_EQ(list.size(), n);
        EXPECT_LE(g_ids, 2 * kPer * n) << n << " subscribers: a mix of unsubscribes and subscribes read more than their own entries";
        EXPECT_LE(g_checks, 4 * n) << n << " subscribers: the prunes asked more than the subscribes pay for";
        EXPECT_LE(most, 2 * n) << n << " subscribers: the holes outnumber them";
    }
}

// The dead are still reclaimed: 64 subscribers alive at all times, one killed and one new subscribed at each of 20 000
// steps, nobody unsubscribing. The list never holds more than twice the live ones plus one (2 x 64 + 1), every id at
// most once, every live subscriber, and only ids that subscribed; the checks stay a few per subscribe. Without the
// prune the list would hold all 20 064.
TEST(SubscriberList, TheDeadAreReclaimedAndTheListStaysWithinTwiceTheLiveOnesPlusOne) {
    constexpr std::uint64_t    kLive  = 64;
    constexpr int              kSteps = 20'000;
    std::set<std::uint64_t>    dead;
    std::vector<std::uint64_t> live;
    List                       list;
    std::uint64_t              next = 1;
    for (; next <= kLive; ++next) {
        list.add(CountedId{next}, Alive{&dead});
        live.push_back(next);
    }
    g_checks           = 0;
    std::uint64_t seed = 0x9e3779b97f4a7c15ull;
    std::size_t   most = 0;
    for (int step = 0; step < kSteps; ++step) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        const std::size_t victim = seed % live.size();
        dead.insert(live[victim]);
        live[victim] = next;
        list.add(CountedId{next++}, Alive{&dead});
        std::vector<CountedId> ids;
        list.for_each([&ids](CountedId const &id) { ids.push_back(id); });
        most = std::max(most, ids.size());
        ASSERT_LE(ids.size(), 2 * kLive + 1) << "step " << step << ": the dead are not reclaimed";
        ASSERT_EQ(list.slots(), ids.size()) << "step " << step << ": a hole with nobody unsubscribing";
        if (step % 256 == 0 || step == kSteps - 1) {
            std::set<std::uint64_t> seen;
            for (auto const &id : ids) {
                ASSERT_TRUE(seen.insert(id.value).second) << "step " << step << ": " << id.value << " twice";
                ASSERT_LT(id.value, next) << "step " << step << ": an id that never subscribed";
            }
            for (auto const id : live)
                ASSERT_EQ(seen.count(id), 1u) << "step " << step << ": the live subscriber " << id << " is missing";
        }
    }
    std::printf("        [churn] %d steps: at most %zu ids held for %llu alive, %llu alive checks\n", kSteps, most,
                static_cast<unsigned long long>(kLive), static_cast<unsigned long long>(g_checks));
    EXPECT_LE(g_checks, 4u * kSteps) << "the prunes asked more than the subscribes pay for";
}

// Every removal removes its own subscriber and no other, and the others keep the order they subscribed in: 64
// subscribers removed in a seeded order, the rest compared, in order, with a vector that erases in place after each --
// past the point where the holes outnumber them and the list is packed --; then 64 more, half of them dead, a sweep,
// and the rest removed the same way. A position recorded wrongly shows as a wrong id removed, a move as a wrong order.
TEST(SubscriberList, ARemovalAndASweepRemoveTheirOwnSubscribersAndLeaveTheOthersInOrder) {
    std::set<std::uint64_t>    dead;
    List                       list;
    std::vector<std::uint64_t> model; // in the order they subscribed
    const auto                 held = [&list] {
        std::vector<std::uint64_t> out;
        list.for_each([&out](CountedId const &id) { out.push_back(id.value); });
        return out;
    };
    const auto packed = [&list, &held] {
        EXPECT_EQ(list.slots(), list.size()) << "no hole: nobody unsubscribed since the last pack";
        return held();
    };
    Seeded     random{0x2545f4914f6cdd1dull};
    const auto drain = [&] {
        while (!model.empty()) {
            const std::size_t   at     = random.next() % model.size();
            const std::uint64_t victim = model[at];
            model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
            ASSERT_TRUE(list.remove(CountedId{victim})) << victim;
            ASSERT_EQ(held(), model) << "after the removal of " << victim;
            ASSERT_FALSE(list.remove(CountedId{victim})) << victim << " removed twice";
            ASSERT_LE(list.slots(), 2 * list.size()) << "after the removal of " << victim << ": the holes outnumber the subscribers";
        }
    };
    for (std::uint64_t i = 1; i <= 64; ++i) {
        const std::uint64_t id = random.next() | 1; // the order they subscribe in is not the order of their ids
        list.add(CountedId{id}, Alive{&dead});
        model.push_back(id);
    }
    ASSERT_EQ(packed(), model);
    drain();
    if (HasFatalFailure())
        return; // a list a wrong removal broke is not swept: the sweep could loop on it
    for (std::uint64_t i = 1; i <= 64; ++i) {
        const std::uint64_t id = random.next() | 1;
        list.add(CountedId{id}, Alive{&dead});
        model.push_back(id);
        if (i % 2 == 0)
            dead.insert(id);
    }
    for (std::uint64_t k = 0; k < 8; ++k) { // holes before the sweep
        const std::size_t at = random.next() % model.size();
        ASSERT_TRUE(list.remove(CountedId{model[at]}));
        model.erase(model.begin() + static_cast<std::ptrdiff_t>(at));
    }
    list.prune(Alive{&dead});
    std::erase_if(model, [&dead](std::uint64_t const id) { return dead.count(id) != 0; });
    ASSERT_EQ(held(), model) << "the sweep removes the dead and no other, and leaves the others in order";
    ASSERT_EQ(list.slots(), model.size()) << "the sweep packs as it goes";
    for (std::uint64_t i = 1; i <= 8; ++i) { // subscribed after the sweep: after the others
        const std::uint64_t id = random.next() | 1;
        list.add(CountedId{id}, Alive{&dead});
        model.push_back(id);
    }
    ASSERT_EQ(packed(), model);
    drain();
    EXPECT_EQ(list.size(), 0u);
}

// n subscribers, for n = 1 000 and 16 000; then n times the oldest unsubscribes and a publication walks the list, as
// `publish()` does. The walks hash nothing and pack nothing, one test a slot; the unsubscribes pack the holes once they
// outnumber the subscribers, so the ids every pack moved come to O(n) in all. When a publication packed the list at
// each hole, the walks moved and hashed n^2/2 ids.
TEST(SubscriberList, APublicationAfterAnUnsubscribeHashesNothingAndTheIdsMovedStayLinear) {
    const std::set<std::uint64_t> none;
    for (const std::uint64_t n : {std::uint64_t{1000}, std::uint64_t{16000}}) {
        List list;
        for (std::uint64_t i = 1; i <= n; ++i)
            ASSERT_TRUE(list.add(CountedId{i}, Alive{&none}));
        std::uint64_t walk_ids = 0;
        std::uint64_t reached  = 0;
        g_moved                = 0;
        for (std::uint64_t k = 1; k <= n; ++k) {
            ASSERT_TRUE(list.remove(CountedId{k}));
            const std::uint64_t before = g_ids;
            list.for_each([&reached](CountedId const &) { ++reached; });
            walk_ids += g_ids - before;
        }
        std::printf("        [%llu subscribers, the oldest unsubscribed before each publication] the walks hashed or compared %llu "
                    "ids, every pack moved %llu, %llu reached\n",
                    static_cast<unsigned long long>(n), static_cast<unsigned long long>(walk_ids), static_cast<unsigned long long>(g_moved),
                    static_cast<unsigned long long>(reached));
        EXPECT_EQ(walk_ids, 0u) << n << " subscribers: a publication hashed or compared an id";
        EXPECT_LE(g_moved, 2 * n) << n << " subscribers: the packs moved more than the unsubscribes pay for";
        EXPECT_EQ(reached, n * (n - 1) / 2) << n << " subscribers: each publication reaches the subscribers left, once each";
    }
}

// The same with the publication itself: it packs the list once eight of them have tested the slots since the last pack,
// so the ids the packs move, and look up, come to one for each eight events or so.
TEST(SubscriberList, APublicationOverAHoleMovesAnIdForEachEightItReaches) {
    const std::set<std::uint64_t> none;
    for (const std::uint64_t n : {std::uint64_t{16}, std::uint64_t{1000}, std::uint64_t{4000}}) {
        List list;
        for (std::uint64_t i = 1; i <= n; ++i)
            ASSERT_TRUE(list.add(CountedId{i}, Alive{&none}));
        std::uint64_t ids     = 0;
        std::uint64_t reached = 0;
        g_moved               = 0;
        for (std::uint64_t k = 1; k <= n; ++k) {
            ASSERT_TRUE(list.remove(CountedId{k}));
            const std::uint64_t before = g_ids;
            list.publish([&reached](CountedId const &) { ++reached; }, Alive{&none});
            ids += g_ids - before;
        }
        EXPECT_EQ(reached, n * (n - 1) / 2) << n;
        EXPECT_LE(g_moved, reached / 8 + 2 * n) << n;
        EXPECT_LE(ids, 3 * (reached / 8 + 2 * n)) << n;
    }
    List list;
    for (std::uint64_t i = 1; i <= 16; ++i)
        list.add(CountedId{i}, Alive{&none});
    list.remove(CountedId{8});
    for (int publication = 1; publication <= 12; ++publication) {
        list.publish([](CountedId const &) {}, Alive{&none});
        EXPECT_EQ(list.slots(), publication <= 8 ? 16u : 15u) << "publication " << publication;
    }
}

// The publication that reclaims the dead is the 1,024th since the last that did, whether slots were empty in between,
// packed since or not, and whatever is subscribed or removed by the callback of one on the way.
TEST(SubscriberList, TheDeadAreReclaimedByTheSamePublicationWhateverWasUnsubscribedMeanwhile) {
    struct Way {
        char const *what;
        int         hole_before; // the publication before which one unsubscribes, 0: none
        int         change_in;   // the one in which the callback unsubscribes one and subscribes another, 0: none
    };
    for (Way const &way :
         {Way{"nothing", 0, 0}, Way{"a hole at once", 1, 0}, Way{"a hole packed long since", 500, 0}, Way{"a hole the nine before", 1016, 0},
          Way{"a hole not packed yet", 1020, 0}, Way{"a hole just before", 1024, 0}, Way{"a change in one", 0, 77},
          Way{"a change over a hole", 70, 73}, Way{"a change as the hole is packed", 70, 78}, Way{"a change in the last but one", 0, 1023},
          Way{"a change over a hole, in the last but one", 1021, 1023}}) {
        SCOPED_TRACE(way.what);
        std::set<std::uint64_t> dead;
        List                    list;
        for (std::uint64_t i = 1; i <= 32; ++i)
            list.add(CountedId{i}, Alive{&dead});
        dead = {3, 30};
        for (int publication = 1; publication <= 2 * 1024; ++publication) {
            if (publication == way.hole_before) {
                ASSERT_TRUE(list.remove(CountedId{10}));
            }
            bool changed = publication != way.change_in;
            list.publish(
                [&](CountedId const &) {
                    if (std::exchange(changed, true))
                        return;
                    EXPECT_TRUE(list.remove(CountedId{12}));
                    EXPECT_TRUE(list.add(CountedId{100}, Alive{&dead}));
                },
                Alive{&dead});
            std::set<std::uint64_t> held;
            list.for_each([&held](CountedId const &id) { held.insert(id.value); });
            ASSERT_EQ(held.count(3) + held.count(30), publication < 1024 ? 2u : 0u) << "publication " << publication;
        }
    }
}

// A publication for a callback that walks the ids itself (Huly QB-1455) hands them to it in runs, each in the order they
// subscribed: all of them in one run while the list needs no look, and the same ids in the same order when it does --
// inside another publication, over an empty slot. A run is read where the list kept it when the publication began,
// whatever the callback changes first: here it subscribes as many again, which grows the list elsewhere, and
// unsubscribes the older half.
TEST(SubscriberList, APublicationHandsTheIdsInRunsThatStayWhatTheyWereWhateverTheCallbackChanges) {
    using Runs = std::vector<std::vector<std::uint64_t>>;
    const std::set<std::uint64_t> none;
    auto const                    numbers = [](std::uint64_t first, std::uint64_t const last) {
        std::vector<std::uint64_t> ids;
        for (; first <= last; ++first)
            ids.push_back(first);
        return ids;
    };
    auto const all = [](Runs const &runs) {
        std::vector<std::uint64_t> ids;
        for (auto const &run : runs)
            ids.insert(ids.end(), run.begin(), run.end());
        return ids;
    };
    auto const into = [](Runs &runs) {
        return [&runs](CountedId const *id, CountedId const *const last) {
            auto &run = runs.emplace_back();
            for (; id != last; ++id)
                run.push_back(id->value);
        };
    };

    List list;
    for (std::uint64_t i = 1; i <= 64; ++i)
        ASSERT_TRUE(list.add(CountedId{i}, Alive{&none}));

    Runs runs;
    list.publish_in_runs(into(runs), Alive{&none});
    ASSERT_EQ(runs.size(), 1u) << "a list that needs no look: every id in one run";
    EXPECT_EQ(runs.front(), numbers(1, 64));

    runs.clear();
    list.publish_in_runs(
        [&](CountedId const *const first, CountedId const *const last) {
            for (std::uint64_t i = 65; i <= 128; ++i)
                EXPECT_TRUE(list.add(CountedId{i}, Alive{&none}));
            for (std::uint64_t i = 1; i <= 32; ++i)
                EXPECT_TRUE(list.remove(CountedId{i}));
            into(runs)(first, last);
        },
        Alive{&none});
    ASSERT_EQ(runs.size(), 1u);
    EXPECT_EQ(runs.front(), numbers(1, 64)) << "the ids the list held when the publication began";

    runs.clear();
    Runs inside;
    list.publish_in_runs(
        [&](CountedId const *const first, CountedId const *const last) {
            list.publish_in_runs(into(inside), Alive{&none});
            into(runs)(first, last);
        },
        Alive{&none});
    ASSERT_EQ(runs.size(), 1u) << "what the last one changed is this one's";
    EXPECT_EQ(runs.front(), numbers(33, 128));
    EXPECT_EQ(all(inside), numbers(33, 128)) << "a publication inside another";

    ASSERT_TRUE(list.remove(CountedId{50}));
    auto left = numbers(33, 128);
    left.erase(std::find(left.begin(), left.end(), std::uint64_t{50}));
    runs.clear();
    list.publish_in_runs(into(runs), Alive{&none});
    EXPECT_EQ(all(runs), left) << "over an empty slot";
}

// A publication reaches what the list held when it began, once each, in the order they subscribed, whatever its callback
// does -- subscribe, unsubscribe, publish again, and so on inside --, and leaves the list as those calls made it. A model
// beside it, a vector, for 8 000 seeded publications, dead subscribers among them; what is held of the dead is the prunes'.
TEST(SubscriberList, APublicationReachesTheListItFoundWhateverItsCallbackDoes) {
    std::set<std::uint64_t>    dead;
    List                       list;
    std::vector<std::uint64_t> model;
    std::uint64_t              next = 1;
    Seeded                     random{0x6a09e667f3bcc909ull};
    std::uint64_t              nested = 0, changes = 0;

    auto const subscribe = [&] {
        list.add(CountedId{next}, Alive{&dead});
        model.push_back(next++);
    };
    auto const unsubscribe = [&] {
        if (model.empty())
            return;
        const auto at = model.begin() + static_cast<std::ptrdiff_t>(random.next() % model.size());
        EXPECT_TRUE(list.remove(CountedId{*at}) || dead.count(*at) != 0);
        model.erase(at);
    };
    auto const live = [](std::vector<std::uint64_t> ids, std::set<std::uint64_t> const &without) {
        std::erase_if(ids, [&without](std::uint64_t const id) { return without.count(id) != 0; });
        return ids;
    };
    std::function<void(int)> const publication = [&](int const depth) {
        const std::vector<std::uint64_t> found = model;
        const std::set<std::uint64_t>    gone  = dead;
        std::vector<std::uint64_t>       reached;
        list.publish(
            [&](CountedId const &id) {
                reached.push_back(id.value);
                if (random.next() % (depth == 0 ? 6 : 24) != 0)
                    return;
                ++changes;
                switch (random.next() % 5) {
                    case 0:
                        subscribe();
                        break;
                    case 1:
                        unsubscribe();
                        break;
                    case 2:
                        if (!model.empty())
                            dead.insert(model[random.next() % model.size()]);
                        break;
                    case 3:
                        EXPECT_FALSE(list.remove(CountedId{0}));
                        break;
                    default:
                        if (depth < 3) {
                            ++nested;
                            publication(depth + 1);
                        }
                }
            },
            Alive{&dead});
        ASSERT_EQ(live(std::move(reached), gone), live(found, gone)) << "depth " << depth;
    };
    for (int round = 0; round < 8'000; ++round) {
        while (model.size() > 40 || (random.next() % 4 == 0 && !model.empty()))
            unsubscribe();
        while (model.size() < 4 || random.next() % 3 == 0)
            subscribe();
        publication(0);
        if (HasFatalFailure())
            FAIL() << "round " << round;
        std::vector<std::uint64_t> held;
        list.for_each([&held](CountedId const &id) { held.push_back(id.value); });
        ASSERT_EQ(live(std::move(held), dead), live(model, dead)) << "round " << round;
        ASSERT_LE(list.slots(), 2 * list.size() + 1) << "round " << round;
        std::erase_if(model, [&dead](std::uint64_t const id) { return dead.count(id) != 0; });
        std::set<std::uint64_t> tracked; // of the dead, those a prune has not met yet
        list.for_each([&](CountedId const &id) {
            if (dead.count(id.value) != 0)
                tracked.insert(id.value);
        });
        dead = std::move(tracked);
    }
    EXPECT_GT(nested, 3'000u);
    EXPECT_GT(changes, 15'000u);
}

} // namespace pubsub_subscriber_list_test

// ---------------------------------------------------------------------------------------------
// On the engine, one core: a publication reaches the subscribers in the order they subscribed (Huly QB-1284). 64
// subscribe in a seeded order; a seeded 16 unsubscribe and 16 others are killed; 20 more subscribe later -- the
// seventeenth finds the list doubled since the last prune, which reclaims the 16 dead -- and 2 unsubscribe; then one
// publication. The pushes of one core are handled in the order they were made, so each subscriber's place in what it
// heard is its place in the publication.
// ---------------------------------------------------------------------------------------------
namespace pubsub_order_test {

constexpr std::size_t kFirst = 64;
constexpr std::size_t kLate  = 20;

struct Note : public qb::Event {};

std::vector<std::size_t>                g_heard;    // written by core 0 only, as the two below
std::vector<std::size_t>                g_expected; // the subscribers alive, in the order they subscribed
std::size_t                             g_slots_after_reclaim = 0;
std::array<qb::ActorId, kFirst + kLate> g_ids{};

class OrderedSub final : public qb::Actor {
    const std::size_t _n;

public:
    explicit OrderedSub(std::size_t const n)
        : _n(n) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Note>(*this);
        co_return true;
    }
    void
    on(Note const &) {
        g_heard.push_back(_n);
    }
};

/// The seeded order of the positions 0..n-1 (xorshift64).
std::vector<std::size_t>
shuffled(std::size_t const n, std::uint64_t seed) {
    std::vector<std::size_t> out(n);
    for (std::size_t k = 0; k < n; ++k)
        out[k] = k;
    for (std::size_t k = n; k > 1; --k) {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        std::swap(out[k - 1], out[seed % k]);
    }
    return out;
}

class OrderDriver final
    : public qb::Actor
    , public qb::ICallback {
    int                      _pass = 0;
    std::vector<std::size_t> _model; // in the order they subscribed
    std::vector<std::size_t> _dead;

    void
    leave(std::size_t const n) {
        getService<qb::PubSub<Note>>()->unsubscribe(g_ids[n]);
        _model.erase(std::find(_model.begin(), _model.end(), n));
    }

public:
    qb::io::async::task<bool>
    onInit() final {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        ++_pass;
        auto *bus = getService<qb::PubSub<Note>>();
        if (_pass == 1) {
            const auto order = shuffled(kFirst, 0x9e3779b97f4a7c15ull);
            for (const auto n : order) {
                bus->subscribe(g_ids[n]);
                _model.push_back(n);
            }
            const auto picked = shuffled(kFirst, 0x2545f4914f6cdd1dull);
            for (std::size_t k = 0; k < 16; ++k)
                leave(picked[k]);
            for (std::size_t k = 16; k < 32; ++k) { // killed without unsubscribing
                push<qb::KillEvent>(g_ids[picked[k]]);
                _dead.push_back(picked[k]);
            }
        } else if (_pass == 4) { // the killed are gone
            for (const auto k : shuffled(kLate, 0x5851f42d4c957f2dull)) {
                bus->subscribe(g_ids[kFirst + k]);
                _model.push_back(kFirst + k);
            }
            g_slots_after_reclaim = bus->tracked_slot_count();
            std::erase_if(_model, [this](std::size_t const n) { return std::find(_dead.begin(), _dead.end(), n) != _dead.end(); });
            leave(_model[3]);
            leave(_model[_model.size() - 5]);
            g_expected = _model;
            bus->publish();
        } else if (_pass == 8) {
            push<qb::KillEvent>(qb::BroadcastId(getIndex()));
        }
    }
};

} // namespace pubsub_order_test

TEST(PubSubDeadSubscribers, APublicationReachesTheSubscribersInTheOrderTheySubscribed) {
    using namespace pubsub_order_test;
    g_heard.clear();
    g_expected.clear();
    g_slots_after_reclaim = 0;
    qb::Main main;
    main.addActor<qb::PubSub<Note>>(0);
    for (std::size_t n = 0; n < kFirst + kLate; ++n)
        g_ids[n] = main.addActor<OrderedSub>(0, n);
    main.addActor<OrderDriver>(0);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());
    EXPECT_EQ(g_slots_after_reclaim, kFirst - 32 + kLate) << "the late subscribe that found the list doubled reclaimed the dead";
    ASSERT_EQ(g_expected.size(), kFirst - 32 + kLate - 2);
    EXPECT_EQ(g_heard, g_expected) << "each subscriber alive hears the publication once, in the order they subscribed";
}

// ---------------------------------------------------------------------------------------------
// A subscriber that subscribes in its own onInit() and then awaits is Activating, and a prune keeps it (Huly
// QB-1284): it receives every publication made after its subscribe, once it has activated. One core: A, B, C
// subscribe and B is killed; three passes later D subscribes, or not; publication 1, then a marker the driver pushes
// itself behind it; at the marker E subscribes itself in its onInit() and awaits; G subscribes meanwhile -- without
// D, G's subscribe is the one that finds the list doubled and prunes, with D an earlier one did --; then the driver
// releases E, which activates; publications 2, 3 and 4. Under 3.3.0's rule (a prune at every subscribe, an
// Activating actor taken for dead) E received none of them, with D or without. Nothing here waits on a clock: E slept
// 50 ms before its subscribe and 100 ms after it, and a pass slow enough let it subscribe before publication 1, or
// activate before G's subscribe -- which the prune then saw nothing Activating in.
// ---------------------------------------------------------------------------------------------
namespace pubsub_activating_test {

struct Note : public qb::Event {
    int n;
    explicit Note(int const x)
        : n(x) {}
};
struct Marker : public qb::Event {};

enum : std::size_t { A, B, C, D, E, G, kSubs };

std::array<std::vector<int>, kSubs> g_heard; // written by core 0 only, as the six below
std::array<qb::ActorId, kSubs>      g_ids{};
bool                                g_e_subscribed             = false;
bool                                g_e_active                 = false;
bool                                g_e_activating_at_prune    = false;
std::size_t                         g_count_while_e_activating = 0;
qb::io::async::async_event          g_after_first; ///< set at the marker that follows publication 1: E subscribes
qb::io::async::async_event          g_release;     ///< set once G has subscribed: E activates

class PhaseSub final : public qb::Actor {
    const std::size_t _n;

public:
    explicit PhaseSub(std::size_t const n)
        : _n(n) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Note>(*this);
        if (_n == E) {
            co_await g_after_first.wait();                   // after publication 1 ...
            getService<qb::PubSub<Note>>()->subscribe(id()); // the documented pattern: subscribe in onInit() ...
            g_e_subscribed = true;
            co_await g_release.wait(); // ... then await something: Activating until G has subscribed
            g_e_active = true;
        }
        co_return true;
    }
    void
    on(Note const &note) {
        g_heard[_n].push_back(note.n);
    }
};

class PhaseDriver final
    : public qb::Actor
    , public qb::ICallback {
    const bool _with_d;
    int        _pass  = 0;
    int        _state = 0;
    int        _at    = 0;

public:
    explicit PhaseDriver(bool const with_d)
        : _with_d(with_d) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Marker>(*this);
        registerCallback(*this);
        co_return true;
    }
    void
    on(Marker const &) {
        g_after_first.set(); // publication 1 reached A, C and D before this marker; E subscribes on a later pass
    }
    void
    on(qb::LoopEvent const &) final {
        auto *bus = getService<qb::PubSub<Note>>();
        ++_pass;
        if (_pass == 1) {
            bus->subscribe(g_ids[A]);
            bus->subscribe(g_ids[B]);
            bus->subscribe(g_ids[C]);
            push<qb::KillEvent>(g_ids[B]);
        } else if (_pass == 4) {
            if (_with_d)
                bus->subscribe(g_ids[D]);
        } else if (_pass == 5) {
            bus->publish(1);
            push<Marker>(id()); // behind publication 1, on the same core
        } else if (_state == 0 && g_e_subscribed) {
            _state                  = 1;
            g_e_activating_at_prune = !is_actor_alive(g_ids[E]) && is_actor_alive_or_activating(g_ids[E]);
            bus->subscribe(g_ids[G]); // E is Activating
            g_count_while_e_activating = bus->subscriber_count();
            g_release.set();
        } else if (_state == 1 && g_e_active) {
            _state = 2;
            _at    = _pass;
            bus->publish(2);
        } else if (_state == 2 && _pass == _at + 10) {
            bus->publish(3);
        } else if (_state == 2 && _pass == _at + 20) {
            bus->publish(4);
        } else if (_state == 2 && _pass == _at + 30) {
            push<qb::KillEvent>(qb::BroadcastId(getIndex()));
        }
    }
};

} // namespace pubsub_activating_test

TEST(PubSubDeadSubscribers, ASubscriberActivatingAfterItsSubscribeIsKeptAndReceivesWhatFollows) {
    using namespace pubsub_activating_test;
    for (const bool with_d : {true, false}) {
        SCOPED_TRACE(with_d ? "D subscribed" : "D not subscribed: G's subscribe prunes");
        for (auto &heard : g_heard)
            heard.clear();
        g_e_subscribed             = false;
        g_e_active                 = false;
        g_e_activating_at_prune    = false;
        g_count_while_e_activating = 0;
        g_after_first.reset();
        g_release.reset();
        ASSERT_EQ(g_after_first.waiters_count() + g_release.waiters_count(), 0u);
        qb::Main main;
        main.addActor<qb::PubSub<Note>>(0);
        for (std::size_t n = 0; n < kSubs; ++n)
            g_ids[n] = main.addActor<PhaseSub>(0, n);
        main.addActor<PhaseDriver>(0, with_d);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
        EXPECT_TRUE(g_e_activating_at_prune) << "G subscribed while E was Activating";
        EXPECT_EQ(g_heard[E], (std::vector<int>{2, 3, 4})) << "E, subscribed in its onInit() and Activating, receives what follows";
        EXPECT_EQ(g_heard[A], (std::vector<int>{1, 2, 3, 4}));
        EXPECT_EQ(g_heard[C], (std::vector<int>{1, 2, 3, 4}));
        EXPECT_EQ(g_heard[G], (std::vector<int>{2, 3, 4}));
        EXPECT_EQ(g_heard[D], with_d ? (std::vector<int>{1, 2, 3, 4}) : std::vector<int>{});
        EXPECT_TRUE(g_heard[B].empty());
        EXPECT_EQ(g_count_while_e_activating, with_d ? 5u : 4u) << "subscriber_count() counts E while it is Activating";
    }
}

// ---------------------------------------------------------------------------------------------
// What an Activating subscriber is sent waits for it, up to the core's bound (Huly QB-1284). E subscribes in its
// onInit() and awaits; meanwhile the publisher makes N publications at once, then pushes itself a marker, which reaches
// it after them. With N = VirtualCore::kActivationStashCap the core holds them all: the marker releases E, which
// activates and hears 1..N in order, and no dead letter is reported. With one more, the activation fails, loudly,
// however E's onInit() ends: E never activates nor hears a note, its watcher is told `init_failed`, the publication past
// the bound is a `stash_overflow` dead letter and each one held an `init_failed` one, the core logs its CRIT line.
// Released by the marker, E's onInit() returns true in the pass after the overflow, before the core has cancelled it:
// until 3.4 the core activated E there, delivered what it held and lost the one past the bound. Never released, it is
// unwound by that cancellation, whose WARN line names the overflow -- until 3.4 it said the deadline had expired.
// Nothing here waits on a clock: E slept 150 ms, and a pass slow enough (MSVC Debug on a loaded host) ended that sleep
// before the notes arrived, or right after the overflow.
// ---------------------------------------------------------------------------------------------
namespace pubsub_bound_test {

struct Note : public qb::Event {
    std::size_t n;
    explicit Note(std::size_t const x)
        : n(x) {}
};
struct Marker : public qb::Event {};

struct Seen {
    bool                     subscribed    = false;
    bool                     init_returned = false; ///< E's onInit() reached its co_return
    bool                     down          = false;
    qb::DownReason           down_reason   = qb::DownReason::killed;
    std::vector<std::size_t> heard;
    std::size_t              stash_overflow = 0;
    std::size_t              init_failed    = 0;
    std::size_t              other          = 0;
};
Seen                       g_seen; // written by core 0 only, as the two below
qb::ActorId                g_e;
qb::io::async::async_event g_release; // set by the marker's handler, when the run releases E

class Awaiting final : public qb::Actor {
    const bool _released;

public:
    explicit Awaiting(bool const released)
        : _released(released) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Note>(*this);
        getService<qb::PubSub<Note>>()->subscribe(id());
        g_seen.subscribed = true;
        if (_released)
            co_await g_release.wait(); // Activating until the marker: it returns in the pass that follows
        else
            co_await context().until_cancelled(); // Activating until the core cancels it
        g_seen.init_returned = true;
        co_return true;
    }
    void
    on(Note const &note) {
        g_seen.heard.push_back(note.n);
    }
};

class Burst final
    : public qb::Actor
    , public qb::ICallback {
    const std::size_t _n;
    const bool        _release;
    bool              _published = false;
    bool              _ended     = false;

public:
    Burst(std::size_t const n, bool const release)
        : _n(n)
        , _release(release) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Marker>(*this);
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        watch(g_e);
        co_return true;
    }
    void
    on(Marker const &) {
        if (_release)
            g_release.set(); // every note was routed before this marker: held, or past the bound
    }
    void
    on(qb::DownEvent const &down) {
        g_seen.down        = true;
        g_seen.down_reason = down.reason;
    }
    void
    on(qb::LoopEvent const &) final {
        if (!_published && g_seen.subscribed) {
            auto *bus = getService<qb::PubSub<Note>>();
            for (std::size_t k = 1; k <= _n; ++k)
                bus->publish(k);
            push<Marker>(id()); // behind the notes, on the same core
            _published = true;
        } else if (_published && !_ended && (g_seen.down || is_actor_alive(g_e))) {
            _ended = true; // E's activation has ended: failed, or active with what was held delivered
            unwatch(g_e);  // its death in the kill below is no news
            push<qb::KillEvent>(qb::BroadcastId(getIndex()));
        }
    }
};

} // namespace pubsub_bound_test

TEST(PubSubDeadSubscribers, AnActivatingSubscriberIsHeldUpToTheCoresBoundAndOneMoreFailsItsActivation) {
    using namespace pubsub_bound_test;
    const std::size_t bound = qb::VirtualCore::kActivationStashCap;
    struct Run {
        std::size_t n;
        bool        released;
    };
#ifdef QB_WITH_LOGGING
    qb::io::test::own_log log; // what the core says of each run, at WARN and above
    std::size_t           said_before = 0;
#endif
    for (const Run run : {Run{bound, true}, Run{bound + 1, true}, Run{bound + 1, false}}) {
        SCOPED_TRACE(std::string(run.n == bound ? "at the bound" : "one past the bound")
                     + (run.released ? ", E released by the marker" : ", E unwound by the cancellation"));
        g_seen = {};
        g_release.reset();
        ASSERT_EQ(g_release.waiters_count(), 0u);
        qb::Main main;
        main.core(0).setDeadLetterHandler([](qb::DeadLetter const &d) {
            if (d.destination != g_e)
                ++g_seen.other;
            else if (d.reason == qb::DeadLetterReason::stash_overflow)
                ++g_seen.stash_overflow;
            else if (d.reason == qb::DeadLetterReason::init_failed)
                ++g_seen.init_failed;
            else
                ++g_seen.other;
        });
        main.addActor<qb::PubSub<Note>>(0);
        g_e = main.addActor<Awaiting>(0, run.released);
        main.addActor<Burst>(0, run.n, run.released);
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
        EXPECT_EQ(g_seen.init_returned, run.released) << "how E's onInit() ended";
        if (run.n == bound) {
            ASSERT_EQ(g_seen.heard.size(), bound) << "every publication held is heard once the onInit() completes";
            for (std::size_t k = 0; k < bound; ++k)
                ASSERT_EQ(g_seen.heard[k], k + 1) << "in order";
            EXPECT_EQ(g_seen.stash_overflow + g_seen.init_failed, 0u);
        } else {
            EXPECT_TRUE(g_seen.heard.empty()) << "the publication past the bound fails the activation";
            EXPECT_TRUE(g_seen.down) << "E's watcher is told";
            EXPECT_EQ(g_seen.down_reason, qb::DownReason::init_failed);
            EXPECT_EQ(g_seen.stash_overflow, 1u);
            EXPECT_EQ(g_seen.init_failed, bound) << "each publication held is reported";
        }
        EXPECT_EQ(g_seen.other, 0u);
#ifdef QB_WITH_LOGGING
        auto const all  = log.drained();
        auto const said = all.substr(said_before);
        said_before     = all.size();
        auto const says = [&said](char const *text) {
            return said.find(text) != std::string::npos;
        };
        EXPECT_FALSE(says("activation deadline expired")) << "no deadline expired here:\n" << said;
        EXPECT_EQ(says("async onInit failed"), run.n != bound) << "the CRIT line of a failed activation:\n" << said;
        EXPECT_EQ(says("activation stash overflowed"), run.n != bound && !run.released)
            << "the cancellation that follows an overflow names it:\n"
            << said;
#endif
    }
}

// ---------------------------------------------------------------------------------------------
// An id the bus does not keep is refused at subscribe() (Huly QB-1284): another core's id, a broadcast id, an invalid
// one -- subscribe() answers false, the list is unchanged, and a publication reaches none of them. The id of an actor
// of the bus's core is accepted, once. Before, another core's id was added and heard every publication until the next
// prune, then silently nothing, while subscriber_count() said 0.
// ---------------------------------------------------------------------------------------------
namespace pubsub_foreign_test {

struct Note : public qb::Event {};

std::atomic<int> g_remote_heard{0};
std::atomic<int> g_local_heard{0};
qb::ActorId      g_remote, g_local;
struct Answers {
    bool        remote = true, broadcast = true, invalid = true, local = false, local_again = false;
    std::size_t slots_after_remote = 1, slots = 0;
};
Answers g_answers; // written by core 0 only

class Hearer final : public qb::Actor {
    std::atomic<int> &_heard;

public:
    explicit Hearer(std::atomic<int> &heard)
        : _heard(heard) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Note>(*this);
        co_return true;
    }
    void
    on(Note const &) {
        ++_heard;
    }
};

class Asker final
    : public qb::Actor
    , public qb::ICallback {
    int _pass = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        auto *bus = getService<qb::PubSub<Note>>();
        if (++_pass == 1) {
            g_answers.remote             = bus->subscribe(g_remote);
            g_answers.slots_after_remote = bus->tracked_slot_count();
            bus->publish(); // to the other core's id alone, if it were kept
            g_answers.broadcast   = bus->subscribe(qb::BroadcastId(getIndex()));
            g_answers.invalid     = bus->subscribe(qb::ActorId{});
            g_answers.local       = bus->subscribe(g_local);
            g_answers.local_again = bus->subscribe(g_local);
            g_answers.slots       = bus->tracked_slot_count();
            bus->publish();
        } else if (_pass == 50) {
            qb::Main::stop();
        }
    }
};

} // namespace pubsub_foreign_test

TEST(PubSubDeadSubscribers, AnIdThatNamesNoActorOfTheBussCoreIsRefusedAndHearsNothing) {
    using namespace pubsub_foreign_test;
    g_remote_heard = 0;
    g_local_heard  = 0;
    g_answers      = {};
    qb::Main main;
    main.addActor<qb::PubSub<Note>>(0);
    g_remote = main.addActor<Hearer>(1, std::ref(g_remote_heard));
    g_local  = main.addActor<Hearer>(0, std::ref(g_local_heard));
    main.addActor<Asker>(0);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());
    EXPECT_FALSE(g_answers.remote) << "another core's id is refused";
    EXPECT_EQ(g_answers.slots_after_remote, 0u) << "the list unchanged";
    EXPECT_FALSE(g_answers.broadcast) << "a broadcast id is refused";
    EXPECT_FALSE(g_answers.invalid) << "an invalid id is refused";
    EXPECT_TRUE(g_answers.local);
    EXPECT_TRUE(g_answers.local_again) << "subscribed already";
    EXPECT_EQ(g_answers.slots, 1u) << "only the local subscriber is in the list";
    EXPECT_EQ(g_remote_heard.load(), 0) << "a refused id hears nothing";
    EXPECT_EQ(g_local_heard.load(), 1);
}

// ---------------------------------------------------------------------------------------------
// A registry of bare ids kept by an ordinary actor -- not a service -- with the recipe of Actor's doc:
// std::erase_if(registry, !is_actor_alive_or_activating(s)) (Huly QB-1284). E registers itself from its onInit() and
// then awaits: the registry prunes on each of the kPrunes passes after the registration arrived, while E is Activating
// -- is_actor_alive(E) false --, then releases E, and E stays registered until it activates. A prune by
// is_actor_alive() dropped it at the first pass. E awaits the registry, not a clock: its 100 ms sleep held only because
// the first prune comes a pass before E can resume, whatever the clock says by then.
// ---------------------------------------------------------------------------------------------
namespace registry_recipe_test {

struct Register : public qb::Event {};

constexpr int kPrunes = 3; ///< the prunes the registry makes while E is Activating, before it releases E

struct Seen {
    int  prunes_while_activating  = 0; ///< prunes that ran while is_actor_alive(E) was false
    bool registered_at_activation = false;
    bool activated                = false;
};
Seen                       g_seen; // written by core 0 only, as the two below
qb::ActorId                g_registry;
qb::io::async::async_event g_release; ///< set by the registry after its kPrunes prunes: E activates

class Registrant final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        push<Register>(g_registry);
        co_await g_release.wait(); // Activating until the registry has pruned kPrunes times
        g_seen.activated = true;
        co_return true;
    }
};

class Registry final
    : public qb::Actor
    , public qb::ICallback {
    std::vector<qb::ActorId> _registry;
    bool                     _registered = false;
    int                      _prunes     = 0;
    int                      _after      = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Register>(*this);
        registerCallback(*this);
        co_return true;
    }
    void
    on(Register const &r) {
        _registry.push_back(r.getSource());
        _registered = true;
    }
    void
    on(qb::LoopEvent const &) final {
        if (g_seen.activated) {
            if (_after++ == 0)
                g_seen.registered_at_activation = !_registry.empty();
            else if (_after == 10)
                push<qb::KillEvent>(qb::BroadcastId(getIndex()));
            return;
        }
        if (!_registered)
            return;
        if (!_registry.empty() && !is_actor_alive(_registry.front()))
            ++g_seen.prunes_while_activating;
        std::erase_if(_registry, [this](qb::ActorId const s) { return !is_actor_alive_or_activating(s); }); // the recipe
        if (++_prunes == kPrunes)
            g_release.set();
    }
};

} // namespace registry_recipe_test

TEST(ActorRegistry, ARegistrantStillInItsOnInitIsKeptByTheRecipeOfIsActorAliveOrActivating) {
    using namespace registry_recipe_test;
    g_seen = {};
    g_release.reset();
    ASSERT_EQ(g_release.waiters_count(), 0u);
    qb::Main main;
    g_registry = main.addActor<Registry>(0);
    main.addActor<Registrant>(0);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());
    EXPECT_TRUE(g_seen.activated);
    EXPECT_EQ(g_seen.prunes_while_activating, kPrunes) << "the registry pruned while the registrant was Activating";
    EXPECT_TRUE(g_seen.registered_at_activation) << "the registrant was kept until it activated";
}
