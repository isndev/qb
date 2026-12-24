/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/pubsub-subscriber-states.cpp
 * @brief `qb::PubSub<Topic>::subscribe(who)` says whether `who` hears the next publication, whatever `who` is doing
 *        (Huly QB-1284).
 *
 * One actor, the subject, and one state a case: under construction, in its `onInit()`, activating, alive, dying, dead;
 * added before the engine starts or by an actor at run time; named by its id or, a service, by its logical address. In
 * that state someone subscribes it -- itself, or another actor -- and then adds a child that subscribes too, whose
 * subscribe prunes the list (it has doubled). One publication follows. The case checks that `subscribe()`,
 * `is_actor_alive_or_activating()` asked at the same instant, `subscriber_count()` and what the subject heard are one
 * answer, and that the child heard in every case.
 *
 * tier=system. Everything runs on one core; the passes and a gate order the steps, never a time.
 */

#include <cstddef>
#include <optional>
#include <ostream>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>
#include <qb/patterns.h>

#include "../../shared/InitFixtures.h"

namespace pubsub_subscriber_states_test {

struct Tick : qb::Event {};
struct Filler : qb::Event {};
struct Order : qb::Event {};

/// What the subject is doing when it is subscribed, and who asks.
enum class State {
    // the subject asks
    constructing,
    constructing_killed,      ///< it called kill() just before
    constructing_killed_hook, ///< a hook of its scope asks, from inside that kill()
    in_init,                  ///< before any co_await
    in_init_then_awaits,      ///< the same, and its onInit() awaits afterwards
    in_init_killed,
    in_init_killed_hook,       ///< a hook of its scope asks, from inside that kill()
    in_init_that_failed,       ///< a hook of its scope asks: its onInit() has returned false without a co_await
    activating,                ///< its onInit() was resumed after a co_await
    activating_cancelled,      ///< the same, by the activation deadline's cancellation
    activating_killed_hook,    ///< a hook of its scope asks, from inside its kill()
    init_frame_dies,           ///< its onInit(), which awaited, has returned true: a parameter of that coroutine asks as it dies
    init_frame_dies_unawaited, ///< the same, onInit() having awaited nothing
    init_frame_dies_failed,    ///< the same, onInit() having awaited, then returned false
    alive,
    dying,
    // another actor asks
    other_activating,
    other_activating_killed,
    other_failed,     ///< its onInit() returned false after a co_await, the core has not removed it yet
    other_overflowed, ///< the core held as many events for it as it holds: its activation fails
    other_alive,
    other_dying,
    other_dead,
    other_dead_reused, ///< the same, and its slot is another actor's by now
};

struct Case {
    State       state;
    bool        at_start; ///< added before the engine starts, not by an actor at run time
    bool        hears;    ///< the next publication reaches it
    char const *name;
};
void
PrintTo(Case const &c, std::ostream *os) {
    *os << c.name;
}

struct Run { // core 0's thread
    Case                       how;
    bool                       by_address;
    qb::ActorId                subject{};
    std::optional<bool>        answered{};          ///< subscribe()
    bool                       named       = false; ///< is_actor_alive_or_activating(), at the same instant
    bool                       still_named = false; ///< the same, once the child is in
    std::size_t                counted     = 0;     ///< subscriber_count(), then too
    int                        heard       = 0;
    int                        child_heard = 0;
    int                        ticks       = 0;
    qb::io::async::async_event gate{};
};
Run *g_run = nullptr;

class Child final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Tick>(*this);
        EXPECT_TRUE(getService<qb::PubSub<Tick>>()->subscribe(id()));
        co_return true;
    }
    void
    on(Tick const &) {
        ++g_run->child_heard;
    }
};

struct SubjectTag {};

/// A parameter an onInit()'s coroutine takes by value: it dies with the coroutine's frame, its result already read.
template <typename Owner>
class AsksAsItDies {
    Owner *_owner;

public:
    explicit AsksAsItDies(Owner *const owner) noexcept
        : _owner(owner) {}
    AsksAsItDies(AsksAsItDies &&other) noexcept
        : _owner(std::exchange(other._owner, nullptr)) {}
    ~AsksAsItDies() {
        if (_owner != nullptr)
            _owner->asked_by_a_parameter();
    }
};

/// Subscribes the subject, from @p asker, once a run.
template <typename Asker>
void
ask(Asker &asker) {
    if (g_run->answered.has_value())
        return;
    auto *const bus = asker.template getService<qb::PubSub<Tick>>();
    ASSERT_NE(bus, nullptr);
    const auto who     = g_run->by_address ? qb::Actor::getServiceId<SubjectTag>(0) : g_run->subject;
    g_run->named       = asker.is_actor_alive_or_activating(who);
    g_run->answered    = bus->subscribe(who);
    g_run->ticks       = 0;
    const auto child   = asker.template addRefActor<Child>(); // its subscribe prunes
    g_run->still_named = asker.is_actor_alive_or_activating(who);
    g_run->counted     = bus->subscriber_count();
    EXPECT_TRUE(child.valid());
}

template <typename Base>
class Subject final : public Base {
    [[nodiscard]] static bool
    in(State const state) {
        return g_run->how.state == state;
    }

public:
    Subject() {
        g_run->subject = this->id();
        if (in(State::constructing_killed_hook))
            this->context().token().on_cancel([this] { ask(*this); });
        if (in(State::constructing_killed) || in(State::constructing_killed_hook))
            this->kill();
        if (in(State::constructing) || in(State::constructing_killed))
            ask(*this);
    }
    qb::io::async::task<bool>
    onInit() override {
        if (in(State::init_frame_dies) || in(State::init_frame_dies_unawaited) || in(State::init_frame_dies_failed))
            return init(AsksAsItDies<Subject>{this});
        return init(AsksAsItDies<Subject>{nullptr});
    }
    void
    asked_by_a_parameter() {
        ask(*this);
    }
    qb::io::async::task<bool>
    init(AsksAsItDies<Subject>) {
        this->template registerEvent<Tick>(*this);
        this->template registerEvent<Filler>(*this);
        this->template registerEvent<Order>(*this);
        switch (g_run->how.state) {
            case State::in_init_killed_hook:
            case State::activating_killed_hook:
                this->context().token().on_cancel([this] { ask(*this); });
                if (in(State::activating_killed_hook))
                    co_await this->context().cancellation_point();
                this->kill();
                break;
            case State::init_frame_dies:
            case State::init_frame_dies_failed:
                co_await this->context().cancellation_point();
                co_return in(State::init_frame_dies);
            case State::in_init_killed:
                this->kill();
                [[fallthrough]];
            case State::in_init:
                ask(*this);
                break;
            case State::in_init_then_awaits:
                ask(*this);
                co_await g_run->gate.wait();
                break;
            case State::in_init_that_failed:
                this->context().token().on_cancel([this] { ask(*this); }); // called while this actor stands
                co_return false;
            case State::activating:
                co_await this->context().cancellation_point();
                ask(*this);
                co_await g_run->gate.wait();
                break;
            case State::activating_cancelled:
                this->context().token().on_cancel([this] { ask(*this); });
                co_await this->context().until_cancelled();
                break;
            case State::other_activating:
            case State::other_activating_killed:
            case State::other_failed:
            case State::other_overflowed:
                co_await g_run->gate.wait();
                co_return !in(State::other_failed);
            default:
                break;
        }
        co_return true;
    }
    void
    on(Order const &) {
        if (in(State::dying) || in(State::other_dying))
            this->kill();
        if (in(State::alive) || in(State::dying))
            ask(*this);
    }
    void
    on(Tick const &) {
        ++g_run->heard;
    }
    void
    on(Filler const &) {}
};
using Plain   = Subject<qb::Actor>;
using Service = Subject<qb::ServiceActor<SubjectTag>>;

class Placeholder final : public qb::Actor {};

class Driver final
    : public qb::Actor
    , public qb::ICallback {
    int  _passes    = 0;
    bool _published = false;

    void
    add_subject() {
        if (g_run->by_address)
            addRefActor<Service>();
        else
            addRefActor<Plain>();
    }

    /// The states in which this actor asks.
    void
    step() {
        const auto subject = g_run->subject;
        switch (g_run->how.state) {
            case State::alive:
            case State::dying:
                if (_passes == 3)
                    push<Order>(subject);
                break;
            case State::other_activating:
                if (_passes == 3)
                    ask(*this);
                break;
            case State::other_activating_killed: // the kill it was sent on the pass before is delivered, its frame parked
                if (_passes == 3)
                    push<qb::KillEvent>(subject);
                if (_passes == 4)
                    ask(*this);
                break;
            case State::other_failed: // both wait for the gate, the subject first: this resumes before the core's next step
                if (_passes == 3)
                    spawn([this](qb::ScopedCoroContext) -> qb::io::async::task<void> {
                        co_await g_run->gate.wait();
                        ask(*this); // this actor outlives it: it ends itself after the answer
                    });
                if (_passes == 5)
                    g_run->gate.set();
                break;
            case State::other_overflowed: // received in the pass whose ticks come next
                if (_passes == 3)
                    for (std::size_t k = 0; k <= qb::VirtualCore::kActivationStashCap; ++k)
                        push<Filler>(subject);
                if (_passes == 4)
                    ask(*this);
                break;
            case State::other_alive:
                if (_passes == 3)
                    ask(*this);
                break;
            case State::other_dying: // killed by its handler in this pass, removed at its end
                if (_passes == 3)
                    push<Order>(subject);
                if (_passes == 4)
                    ask(*this);
                break;
            case State::other_dead:
            case State::other_dead_reused:
                if (_passes == 3)
                    push<qb::KillEvent>(subject);
                if (_passes == 6) {
                    if (g_run->how.state == State::other_dead_reused) {
                        const auto next = addRefActor<Placeholder>();
                        EXPECT_EQ(next.id().slot(), subject.slot()) << "the slot was not reused: the case is vacuous";
                    }
                    ask(*this);
                }
                break;
            default:
                break;
        }
    }

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        ++_passes;
        if (_passes == 1 && !g_run->how.at_start)
            add_subject();
        if (!g_run->answered.has_value())
            step();
        if (!g_run->answered.has_value()) {
            if (_passes == 1024) { // an activation deadline is a pass or two; the loop does not park
                ADD_FAILURE() << "the state was not reached";
                broadcast<qb::KillEvent>();
            }
            return;
        }
        if (!_published) { // the next publication, the subject where the subscribe left it or further on its way
            _published = true;
            getService<qb::PubSub<Tick>>()->publish();
        }
        if (++g_run->ticks == 4)
            g_run->gate.set(); // an onInit() still waiting ends: what the core held is delivered
        if (g_run->ticks == 16)
            broadcast<qb::KillEvent>();
    }
};

void
check(Case const &how, bool const by_address) {
    SCOPED_TRACE(std::string(how.name) + (by_address ? ", by its service address" : ""));
    // The deadline is off, or -- the case it makes -- already past when the core first asks.
    qb::test::ScopedDeadline const deadline(how.state == State::activating_cancelled ? 1 : 0);
    Run                            run{.how = how, .by_address = by_address};
    g_run = &run;
    qb::Main main;
    main.addActor<qb::PubSub<Tick>>(0);
    if (how.at_start) {
        if (by_address)
            main.addActor<Service>(0);
        else
            main.addActor<Plain>(0);
    }
    main.addActor<Driver>(0);
    main.start(false);
    main.join();
    g_run = nullptr;
    EXPECT_FALSE(main.hasError());
    ASSERT_TRUE(run.answered.has_value());
    EXPECT_EQ(*run.answered, how.hears) << "what subscribe() answered";
    EXPECT_EQ(run.heard, how.hears ? 1 : 0) << "what the subject heard of the publication";
    EXPECT_EQ(run.named, how.hears) << "is_actor_alive_or_activating() at the subscribe";
    EXPECT_EQ(run.still_named, how.hears) << "is_actor_alive_or_activating() once the child subscribed";
    EXPECT_EQ(run.counted, how.hears ? 2u : 1u) << "subscriber_count(), the child's included";
    EXPECT_EQ(run.child_heard, 1) << "the child subscribes in every case";
}

constexpr Case kCases[] = {
    {State::constructing, false, true, "constructing"},
    {State::constructing_killed, false, false, "constructing, killed"},
    {State::constructing_killed_hook, false, false, "constructing, killed, its scope's hook asks"},
    {State::in_init, false, true, "in its onInit()"},
    {State::in_init_then_awaits, false, true, "in its onInit(), which awaits afterwards"},
    {State::in_init_killed, false, false, "in its onInit(), killed"},
    {State::in_init_killed_hook, false, false, "in its onInit(), killed, its scope's hook asks"},
    {State::in_init_that_failed, false, false, "in its onInit(), which returned false"},
    {State::activating, false, true, "activating"},
    {State::activating_cancelled, false, false, "activating, past the deadline"},
    {State::activating_killed_hook, false, false, "activating, killed, its scope's hook asks"},
    {State::init_frame_dies, false, true, "its onInit() returned true, its frame dies"},
    {State::init_frame_dies_unawaited, false, true, "its onInit() returned true and awaited nothing, its frame dies"},
    {State::init_frame_dies_failed, false, false, "its onInit() returned false, its frame dies"},
    {State::alive, false, true, "alive"},
    {State::dying, false, false, "dying"},
    {State::other_activating, false, true, "activating, another asks"},
    {State::other_activating_killed, false, false, "activating, killed, another asks"},
    {State::other_failed, false, false, "its onInit() returned false, another asks"},
    {State::other_overflowed, false, false, "activating, its held events overflowed, another asks"},
    {State::other_alive, false, true, "alive, another asks"},
    {State::other_dying, false, false, "dying, another asks"},
    {State::other_dead, false, false, "dead, another asks"},
    {State::other_dead_reused, false, false, "dead, its slot reused, another asks"},
    {State::constructing, true, true, "constructing before the start"},
    {State::in_init, true, true, "in its onInit() at the start"},
    {State::in_init_then_awaits, true, true, "in its onInit() at the start, which awaits afterwards"},
    {State::in_init_killed, true, false, "in its onInit() at the start, killed"},
    {State::in_init_killed_hook, true, false, "in its onInit() at the start, killed, its scope's hook asks"},
    {State::init_frame_dies, true, true, "its onInit() returned true, its frame dies, added before the start"},
    {State::init_frame_dies_unawaited, true, true, "its onInit() returned true at the start, its frame dies"},
    {State::activating, true, true, "activating since the start"},
    {State::activating_cancelled, true, false, "activating since the start, past the deadline"},
    {State::alive, true, true, "alive since the start"},
    {State::dying, true, false, "dying, added before the start"},
    {State::other_activating, true, true, "activating since the start, another asks"},
    {State::other_dead, true, false, "dead, added before the start, another asks"},
};

TEST(PubSubSubscriberStates, SubscribeSaysWhetherTheSubscriberHearsTheNextPublication) {
    for (auto const &how : kCases)
        check(how, false);
}

TEST(PubSubSubscriberStates, SubscribeSaysTheSameOfAServiceNamedByItsAddress) {
    for (auto const &how : kCases)
        if (how.state != State::other_dead_reused) // the address names whoever holds it: no slot to reuse
            check(how, true);
}

// An actor subscribed since its onInit(), which has returned true; its frame dies, and a parameter of that coroutine makes
// the bus prune -- by subscribing another actor, by publishing until the bus's own sweep. The actor is active from there on:
// the prune keeps it, and it hears the publication that follows, once.
TEST(PubSubSubscriberStates, APruneMadeAsAnInitsFrameDiesKeepsTheActorItActivates) {
    enum class Prune { by_subscribe, by_publications };
    struct Sweep { // one run
        Prune                      prune;
        bool                       awaits;
        int                        died  = 0;
        int                        heard = 0;
        bool                       kept  = false;
        std::optional<qb::ActorId> subject{};
    };
    static Sweep *sweep = nullptr;
    struct Last : qb::Event {};
    class Other final : public qb::Actor {
    public:
        qb::io::async::task<bool>
        onInit() override {
            registerEvent<Tick>(*this);
            registerEvent<Last>(*this);
            EXPECT_TRUE(getService<qb::PubSub<Last>>()->subscribe(id()));
            co_return true;
        }
        void
        on(Tick const &) {}
        void
        on(Last const &) {}
    };
    class Subscribed final : public qb::Actor {
    public:
        qb::io::async::task<bool>
        onInit() override {
            registerEvent<Last>(*this);
            sweep->subject = id();
            EXPECT_TRUE(getService<qb::PubSub<Last>>()->subscribe(id()));
            return init(AsksAsItDies<Subscribed>{this});
        }
        qb::io::async::task<bool>
        init(AsksAsItDies<Subscribed>) {
            if (sweep->awaits)
                co_await context().cancellation_point();
            co_return true;
        }
        void
        asked_by_a_parameter() {
            ++sweep->died;
            auto *const bus = getService<qb::PubSub<Last>>();
            if (sweep->prune == Prune::by_subscribe)
                (void) addRefActor<Other>();
            else
                for (int i = 0; i < 1024; ++i) // one sweep, whatever the bus has published
                    bus->publish();
            sweep->kept = bus->subscriber_count() == (sweep->prune == Prune::by_subscribe ? 2u : 1u);
        }
        void
        on(Last const &) {
            ++sweep->heard;
        }
    };
    class Root final
        : public qb::Actor
        , public qb::ICallback {
        int _passes = 0;

    public:
        qb::io::async::task<bool>
        onInit() override {
            registerCallback(*this);
            co_return true;
        }
        void
        on(qb::LoopEvent const &) override {
            if (++_passes == 1)
                (void) addRefActor<Subscribed>();
            if (_passes == 8) { // what its frame's death published was delivered
                sweep->heard = 0;
                getService<qb::PubSub<Last>>()->publish();
            }
            if (_passes == 12)
                broadcast<qb::KillEvent>();
        }
    };
    for (const Prune prune : {Prune::by_subscribe, Prune::by_publications})
        for (const bool awaits : {true, false}) {
            SCOPED_TRACE(std::string(prune == Prune::by_subscribe ? "another actor subscribed" : "1024 publications")
                         + (awaits ? ", an onInit() that awaited" : ", an onInit() that awaited nothing"));
            Sweep run{.prune = prune, .awaits = awaits};
            sweep = &run;
            qb::Main main;
            main.addActor<qb::PubSub<Last>>(0);
            main.addActor<Root>(0);
            main.start(false);
            main.join();
            EXPECT_EQ(run.died, 1);
            EXPECT_TRUE(run.kept) << "the bus dropped an actor that is active";
            EXPECT_EQ(run.heard, 1) << "one publication, the actor active for passes";
        }
}

} // namespace pubsub_subscriber_states_test
