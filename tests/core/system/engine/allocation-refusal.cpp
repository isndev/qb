/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <future>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>
#include <qb/core/metrics_registry.h>
#include <qb/core/patterns/aggregate.h>
#include <qb/core/patterns/discovery.h>
#include <qb/core/patterns/request.h>
#include <qb/core/patterns/scatter.h>
#include <qb/core/patterns/spawn.h>
#include <qb/core/patterns/streaming.h>
#include <qb/core/patterns/supervisor.h>
#include <qb/io/async.h>
#include <qb/system/event/router.h>
#include "qb_test_global_allocation.h"
#if defined(__GLIBC__)
#include <pthread.h>
#endif

namespace allocation_refusal_test {

thread_local int  countdown;
thread_local int  denied;
thread_local bool refuse_drain;
thread_local bool refuse_slab;

struct arm {
    explicit arm(int nth) {
        countdown = nth;
        denied    = 0;
    }
    ~arm() {
        countdown = 0;
    }
};

#if defined(__GLIBC__)
/// The system refuses every new thread, the default stack being one that no address space holds: from the nth request of this
/// thread's on, or at once (0).
class refused_threads {
    pthread_attr_t _before;

public:
    static thread_local int until;

    explicit refused_threads(int nth) {
        pthread_getattr_default_np(&_before);
        until = nth;
        if (!nth)
            now();
    }
    ~refused_threads() {
        until = 0;
        pthread_setattr_default_np(&_before);
        pthread_attr_destroy(&_before);
    }
    static void
    now() noexcept {
        pthread_attr_t huge;
        pthread_attr_init(&huge);
        pthread_attr_setstacksize(&huge, std::size_t{1} << 48);
        pthread_setattr_default_np(&huge);
        pthread_attr_destroy(&huge);
    }
};
thread_local int refused_threads::until;
#endif
} // namespace allocation_refusal_test

bool
qb::test::global_allocation::admit([[maybe_unused]] std::size_t size) noexcept {
    using namespace allocation_refusal_test;
#if defined(__GLIBC__)
    if (refused_threads::until && !--refused_threads::until)
        refused_threads::now();
#endif
    if (refuse_drain && size == qb::detail::max_deliverable_buckets * sizeof(EventBucket)) {
        ++denied;
        return false;
    }
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    if (size == sizeof(std::_Container_proxy))
        return true;
#endif
    if (refuse_slab && size == 2 * sizeof(void *)) { // the place of a core's second slab, in its pool's list of them
        ++denied;
        return false;
    }
    if (!countdown || (countdown > 0 && --countdown))
        return true;
    ++denied;
    return false;
}

namespace allocation_refusal_test {
using namespace std::chrono_literals;
using qb::io::async::task;

class AllocationRefusal : public ::testing::Test {
    std::promise<void> finished;
    std::thread        watchdog{[this] {
        if (finished.get_future().wait_for(60s) != std::future_status::ready)
            std::_Exit(EXIT_FAILURE);
    }};

protected:
    ~AllocationRefusal() override {
        finished.set_value();
        watchdog.join();
    }
};

template <typename Run>
void
sweep(Run run) {
    for (int nth = 1; nth <= 256; ++nth) {
        SCOPED_TRACE(nth);
        if (!run(nth)) {
            EXPECT_GT(nth, 1) << "nothing was refused: nothing was tested";
            return;
        }
    }
    FAIL() << "no successful control";
}

struct Count : qb::Actor {
    std::atomic<int> &calls;
    explicit Count(std::atomic<int> *value)
        : calls(*value) {}
    task<bool>
    onInit() override {
        ++calls;
        kill();
        co_return true;
    }
};

TEST_F(AllocationRefusal, StopState) {
    sweep([](int nth) {
        std::optional<qb::Main> main;
        try {
            arm fail(nth);
            main.emplace();
        } catch (std::bad_alloc const &) {
        }
        const bool refused = denied != 0;
        EXPECT_EQ(main.has_value(), !refused);
        if (!main)
            main.emplace();
        EXPECT_FALSE(main->hasError());
        return refused;
    });
}

TEST_F(AllocationRefusal, LaunchKeepsAllFactoriesUntilEveryThreadExists) {
    sweep([](int nth) {
        std::atomic<int> calls{0};
        qb::Main         main;
        main.addActor<Count>(0, &calls);
        main.addActor<Count>(1, &calls);
        main.setLatency(1ms);
        bool threw = false;
        try {
            arm fail(nth);
            main.start();
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool refused = denied != 0;
        EXPECT_EQ(threw, refused);
        if (threw) {
            EXPECT_EQ(calls.load(), 0);
            EXPECT_FALSE(main.hasError());
            main.start();
        }
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(calls.load(), 2);
        return refused;
    });
}

#if defined(__GLIBC__)
// A thread the system refuses, none of the memory: those made before it wait for the launch, and are told that there is none.
TEST_F(AllocationRefusal, AThreadTheSystemRefusesCancelsTheLaunchOfTheOthers) {
    {
        refused_threads all(0);
        bool            refused = false;
        try {
            std::thread([] {}).join();
        } catch (std::system_error const &) {
            refused = true;
        }
        if (!refused)
            GTEST_SKIP() << "threads take another stack than the default here (a sanitizer's): none can be refused";
    }
    int thrown = 0;
    sweep([&thrown](int nth) {
        std::atomic<int> calls{0};
        qb::Main         main;
        for (qb::CoreId core = 0; core < 3; ++core)
            main.addActor<Count>(core, &calls);
        main.setLatency(1ms);
        bool threw = false, reached = false;
        {
            refused_threads from(nth);
            try {
                main.start();
            } catch (std::system_error const &) {
                threw = true;
            }
            reached = refused_threads::until == 0;
        }
        if (threw) {
            ++thrown;
            EXPECT_TRUE(reached);
            EXPECT_EQ(calls.load(), 0);
            EXPECT_FALSE(main.hasError());
            main.start();
        }
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(calls.load(), 3);
        return reached;
    });
    EXPECT_GE(thrown, 3) << "not each of the three threads was refused in its turn";
}
#endif

struct Tag {};
struct Service : qb::ServiceActor<Tag> {
    int &calls;
    explicit Service(int *count, std::string const &text)
        : calls(*count) {
        EXPECT_EQ(text.size(), 120u);
    }
    task<bool>
    onInit() override {
        ++calls;
        kill();
        co_return true;
    }
};

TEST_F(AllocationRefusal, ServiceAdmissionGivesBackTagAndReservation) {
    sweep([](int nth) {
        int               calls = 0;
        qb::Main          main;
        auto             &core = main.core(0);
        const std::string text(120, 'a');
        qb::ActorId       id;
        {
            arm fail(nth);
            id = core.addActor<Service>(&calls, text);
        }
        const bool refused = denied != 0;
        EXPECT_EQ(id.is_valid(), !refused);
        if (refused) {
            EXPECT_TRUE(core.addActor<Service>(&calls, text).is_valid());
        }
        EXPECT_FALSE(core.addActor<Service>(&calls, text).is_valid());
        main.start(false);
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(calls, 1);
        return refused;
    });
}

TEST_F(AllocationRefusal, BuilderNeverPublishesAnUnreportedActor) {
    sweep([](int nth) {
        std::atomic<int> calls{0};
        qb::Main         main;
        auto             builder = main.core(0).builder();
        {
            arm fail(nth);
            builder.addActor<Count>(&calls);
        }
        const bool refused = denied != 0;
        EXPECT_EQ(builder.valid(), !refused);
        if (refused) {
            const auto ids = builder.idList();
            EXPECT_TRUE(ids.empty() || (ids.size() == 1 && !ids[0].is_valid()));
            builder.addActor<Count>(&calls);
        }
        EXPECT_TRUE(builder.idList().back().is_valid());
        main.start(false);
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(calls.load(), 1);
        return refused;
    });
}

TEST_F(AllocationRefusal, AnActorRefusedBeforeTheStartGivesItsPlaceBack) {
    sweep([](int nth) {
        std::atomic<int> calls{0};
        qb::Main         main;
        auto            &core = main.core(0);
        qb::ActorId      first;
        {
            arm fail(nth);
            first = core.addActor<Count>(&calls);
        }
        const bool refused = denied != 0;
        EXPECT_EQ(first.is_valid(), !refused);
        if (refused)
            first = core.addActor<Count>(&calls);
        EXPECT_EQ(first.slot(), 1u);
        EXPECT_EQ(core.addActor<Count>(&calls).slot(), 2u);
        main.start(false);
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(calls.load(), 2);
        return refused;
    });
}

struct Payload : qb::Event {
    ~Payload() {}
};

TEST_F(AllocationRefusal, DisposerAndJoinNeedNoStorage) {
    std::atomic<int> calls{0};
    qb::Main         main;
    main.addActor<Count>(0, &calls);
    main.start();
    {
        arm fail(-1);
        qb::router::ensure_disposer<qb::Event, Payload>();
        main.join();
    }
    EXPECT_EQ(denied, 0);
    EXPECT_EQ(calls.load(), 1);
    EXPECT_FALSE(main.hasError());
}

TEST_F(AllocationRefusal, DrainStorageIsTakenBeforeLaunch) {
    std::atomic<int> calls{0};
    qb::Main         main;
    main.addActor<Count>(0, &calls);
    bool threw   = false;
    refuse_drain = true;
    try {
        main.start();
    } catch (std::bad_alloc const &) {
        threw = true;
    }
    refuse_drain = false;
    EXPECT_TRUE(threw);
    if (threw) {
        EXPECT_EQ(calls.load(), 0);
        main.start();
    }
    main.join();
    EXPECT_EQ(calls.load(), 1);
    EXPECT_FALSE(main.hasError());
}

TEST_F(AllocationRefusal, CallerAndWorkerFailuresAreDistinct) {
    // The calling thread becomes the worker: the refusals reach the construction of the core too.
    sweep([](int nth) {
        std::atomic<int> calls{0};
        qb::Main         main;
        main.addActor<Count>(0, &calls);
        bool threw = false;
        try {
            arm fail(nth);
            main.start(false);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool refused = denied != 0;
        // The frame pool, refused a block, asks for the frame alone.
        if (threw || main.hasError()) {
            EXPECT_TRUE(refused);
            EXPECT_NE(threw, main.hasError());
            EXPECT_EQ(calls.load(), 0);
            if (!threw) {
                EXPECT_TRUE(main.addActor<Count>(0, &calls).is_valid());
            }
            main.start(false);
        }
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(calls.load(), 1);
        return refused;
    });
}

struct State {
    int                     nth;
    bool                    refused   = false;
    int                     delivered = 0;
    int                     ticks     = 0;
    int                     destroyed = 0;
    int                     down      = 0;
    int                     overflow  = 0;
    int                     failed    = 0;
    std::coroutine_handle<> suspended{};
    qb::Actor              *slow = nullptr;
};

/// One engine whose `Driver` refuses the request `nth`; 0 for a driver that chooses its refusals, or has none.
template <typename Driver>
bool
drive(int nth) {
    State    state{nth};
    qb::Main main;
    main.core(0).setDeadLetterHandler([&](qb::DeadLetter const &d) {
        state.overflow += d.reason == qb::DeadLetterReason::stash_overflow;
        state.failed += d.reason == qb::DeadLetterReason::init_failed;
    });
    main.addActor<Driver>(0, &state);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    Driver::check(state);
    return state.refused;
}

template <typename Driver>
void
exercise() {
    sweep([](int nth) { return drive<Driver>(nth); });
}

struct Message : qb::Event {};
struct Target : qb::Actor {};

// The second resolver is built where the first was: a pointer left in the list that unsubscribes would visit it twice, though
// the table holds it once.
struct Resolver final : qb::router::memh<qb::Event>::IEventResolver {
    int &visits;
    explicit Resolver(int &v)
        : visits(v) {}
    static void *
    operator new(std::size_t) {
        alignas(Resolver) static thread_local std::byte slot[sizeof(Resolver)];
        return slot;
    }
    static void
    operator delete(void *) noexcept {}
    void
    resolve(qb::Event &) const override {}
    void
    unsubscribe(qb::ActorId const &) override {
        ++visits;
    }
};

TEST_F(AllocationRefusal, ResolverRollbackRemovesEveryPointer) {
    sweep([](int nth) {
        bool hit = false;
        std::thread([&] {
            qb::router::memh<qb::Event> router;
            int                         visits  = 0;
            const auto                  install = [&] {
                router.install<Message>(std::make_unique<Resolver>(visits));
            };
            bool threw = false;
            try {
                arm fail(nth);
                install();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            hit = denied != 0;
            EXPECT_EQ(threw, hit);
            if (threw)
                install();
            router.unsubscribe(qb::ActorId::from_parts(1, 0, 1));
            EXPECT_EQ(visits, 1);
        }).join();
        return hit;
    });
}

// A router of one handler type: refused its place, a handler is not reached; it subscribes again, and is reached once.
struct Bare {
    using id_type         = std::uint16_t;
    using id_handler_type = std::uint16_t;
    id_type         id    = 1;
    id_handler_type dest  = 40;
    template <typename>
    [[nodiscard]] static id_type
    type_to_id() noexcept {
        return 1;
    }
    [[nodiscard]] id_type
    getID() const noexcept {
        return id;
    }
    [[nodiscard]] id_handler_type
    getDestination() const noexcept {
        return dest;
    }
};
struct Listener {
    int heard = 0;
    [[nodiscard]] std::uint16_t
    id() const noexcept {
        return Bare{}.dest;
    }
    void
    on(Bare const &) {
        ++heard;
    }
};

template <typename Router, typename Subscribe, typename Route>
void
subscribe_refused(Subscribe subscribe, Route route) {
    sweep([&](int nth) {
        Router   router;
        Listener listener;
        bool     threw = false;
        try {
            arm fail(nth);
            subscribe(router, listener);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool refused = denied != 0;
        EXPECT_EQ(threw, refused);
        Bare event;
        route(router, event);
        EXPECT_EQ(listener.heard, threw ? 0 : 1);
        if (threw) {
            subscribe(router, listener);
            route(router, event);
        }
        EXPECT_EQ(listener.heard, 1);
        return refused;
    });
}

TEST_F(AllocationRefusal, AHandlerRefusedItsPlaceInARouterIsNotReached) {
    const auto subscribe = [](auto &router, Listener &listener) {
        router.subscribe(listener);
    };
    const auto route = [](auto &router, Bare &event) {
        router.route(event);
    };
    subscribe_refused<qb::router::semh<Bare, Listener>>(subscribe, route);
    subscribe_refused<qb::router::semh<Bare>>(subscribe, route);
    using Many = qb::router::memh<Bare, true, Listener>;
    subscribe_refused<Many>([](Many &router, Listener &listener) { router.subscribe<Bare>(listener); },
                            [](Many &router, Bare &event) { router.route(event, [](Bare const &) {}); });
}

struct Measure : qb::Actor {
    State &state;
    explicit Measure(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        auto registry = addRefActor<qb::metrics::Registry>(false);
        auto failed   = registry->add_source([](qb::metrics::snapshot &) { throw 1; });
        auto source   = registry->add_source(
            [](qb::metrics::snapshot &s) { s.gauge("sample_from_a_registered_source", "Measure a complete sample.").add({}, 7); });
        std::optional<qb::metrics::snapshot> snapshot;
        try {
            arm fail(state.nth);
            snapshot.emplace(registry->collect());
        } catch (std::bad_alloc const &) {
        }
        state.refused = denied != 0;
        EXPECT_EQ(snapshot.has_value(), !state.refused);
        EXPECT_TRUE(source.active());
        EXPECT_TRUE(failed.active());
        EXPECT_EQ(registry->source_count(), 2u);
        if (!snapshot)
            snapshot.emplace(registry->collect());
        EXPECT_NE(snapshot->find("sample_from_a_registered_source"), nullptr);
        const auto *failures = snapshot->find("qb_metrics_source_failures_total");
        EXPECT_NE(failures, nullptr);
        if (failures && !failures->samples.empty())
            EXPECT_EQ(failures->samples.front().number.integer(), 1u);
        else
            ADD_FAILURE() << "missing source failure count";
        ++state.delivered;
        registry->kill();
        kill();
        co_return true;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, MetricsNeverReturnAPartialSnapshot) {
    exercise<Measure>();
}

struct Local : qb::Event {
    std::string text;
    explicit Local(std::string const &value)
        : text(value) {}
};

struct Build : qb::Actor {
    State &state;
    explicit Build(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        const std::string    input(120, 'b');
        std::optional<Local> event;
        try {
            arm fail(state.nth);
            event.emplace(build_event<Local>(id(), input));
        } catch (std::bad_alloc const &) {
        }
        state.refused = denied != 0;
        EXPECT_EQ(event.has_value(), !state.refused);
        if (!event)
            event.emplace(build_event<Local>(id(), input));
        EXPECT_EQ(event->text, input);
        EXPECT_EQ(event->getDestination(), id());
        ++state.delivered;
        kill();
        co_return true;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, LocalEventConstructionCanBeRetried) {
    exercise<Build>();
}

// An actor the program builds by hand in a core takes its id there. Refused its place, it has none, and the place is the next one's.
struct Tagged {};
struct ByHandService : qb::ServiceActor<Tagged> {};

template <typename Loose>
struct ByHand : qb::Actor {
    State &state;
    explicit ByHand(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        std::optional<Loose> first, next;
        {
            arm fail(state.nth);
            first.emplace();
        }
        state.refused = denied != 0;
        EXPECT_EQ(first->id().is_valid(), !state.refused);
        if (state.refused) {
            next.emplace();
            EXPECT_TRUE(next->id().is_valid()) << "the place refused is not free";
        }
        if constexpr (std::is_same_v<Loose, Target>) {
            EXPECT_EQ((next ? *next : *first).id().slot(), id().slot() + 1u);
        }
        ++state.delivered;
        kill();
        co_return true;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, AnActorBuiltByHandGivesItsPlaceBack) {
    exercise<ByHand<Target>>();
    exercise<ByHand<ByHandService>>();
}

enum class action { callback, event, watch, spawn, spawn_named, spawn_plain, detached, detached_named, detached_plain };

constexpr bool
spawns(action which) {
    return which >= action::spawn;
}

/// A body of its own: what an ordinary callable answers with.
task<void>
deliver(int &delivered) {
    ++delivered;
    co_return;
}

template <action which>
struct Register
    : qb::Actor
    , qb::ICallback {
    State &state;
    explicit Register(State *s)
        : state(*s) {}

    task<bool>
    onInit() override {
        auto target = addRefActor<Target>();
        registerEvent<qb::DownEvent>(*this);
        auto apply = [&] {
            if constexpr (which == action::callback)
                registerCallback(*this);
            if constexpr (which == action::event)
                registerEvent<Message>(*this);
            if constexpr (which == action::watch)
                watch(target.id());
            auto body = [this](qb::CoroContext) -> task<void> {
                ++state.delivered;
                co_return;
            };
            auto plain = [this](qb::CoroContext) {
                return deliver(state.delivered);
            };
            constexpr char const *name = "a name longer than the place a string keeps in itself";
            if constexpr (which == action::detached)
                spawn_detached(body);
            if constexpr (which == action::detached_named)
                spawn_detached(name, body);
            if constexpr (which == action::detached_plain)
                spawn_detached(plain);
            if constexpr (which == action::spawn)
                spawn(body);
            if constexpr (which == action::spawn_named)
                spawn(name, body);
            if constexpr (which == action::spawn_plain)
                spawn(plain);
        };
        bool threw = false;
        try {
            arm fail(state.nth);
            apply();
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        state.refused = denied != 0;
        if constexpr (spawns(which)) {
            EXPECT_EQ(state.delivered, 0) << "a body starts in the loop";
            EXPECT_EQ(active_coroutine_count(), threw ? 0u : 1u);
            if (threw) {
                EXPECT_TRUE(state.refused);
            }
        } else {
            EXPECT_EQ(threw, state.refused);
        }
        if (threw) {
            EXPECT_EQ(active_coroutine_count(), 0u);
            apply();
        }
        if constexpr (which != action::callback)
            registerCallback(*this);
        if constexpr (which == action::event)
            push<Message>(id());
        if constexpr (which != action::watch)
            watch(target.id());
        {
            arm fail(-1);
            target->kill();
        }
        EXPECT_EQ(denied, 0);
        co_return true;
    }

    void
    on(Message const &) {
        ++state.delivered;
    }
    void
    on(qb::DownEvent const &down) {
        EXPECT_EQ(down.reason, qb::DownReason::killed);
        ++state.down;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++state.ticks == 3)
            kill();
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.ticks, 3);
        EXPECT_EQ(s.down, 1);
        EXPECT_EQ(s.delivered, which == action::event || spawns(which) ? 1 : 0);
    }
};

TEST_F(AllocationRefusal, CallbackIndexAndListAgree) {
    exercise<Register<action::callback>>();
}
TEST_F(AllocationRefusal, SubscriptionCanBeRetriedAndRemoved) {
    exercise<Register<action::event>>();
}
TEST_F(AllocationRefusal, WatchHasBothEndsOrNeither) {
    exercise<Register<action::watch>>();
}
TEST_F(AllocationRefusal, SpawnCountsOnlyAcceptedFrames) {
    exercise<Register<action::spawn>>();
    exercise<Register<action::spawn_named>>();
    exercise<Register<action::spawn_plain>>();
}

TEST_F(AllocationRefusal, DetachedSpawnCountsOnlyAcceptedFrames) {
    exercise<Register<action::detached>>();
    exercise<Register<action::detached_named>>();
    exercise<Register<action::detached_plain>>();
}

// Refused its registration, an actor does not tick until it registers again; then it ticks once a pass.
struct Pass : qb::Event {};
struct Silent
    : qb::Actor
    , qb::ICallback {
    State        &state;
    int           passes = 0;
    std::uint64_t last   = 0;
    explicit Silent(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<Pass>(*this);
        bool threw = false;
        try {
            arm fail(state.nth);
            registerCallback(*this);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        state.refused = denied != 0;
        EXPECT_EQ(threw, state.refused);
        push<Pass>(id());
        co_return true;
    }
    void
    on(Pass const &) {
        if (++passes < 4) {
            push<Pass>(id());
            return;
        }
        EXPECT_EQ(state.ticks, state.refused ? 0 : 3) << "one tick a pass, or none";
        state.ticks = 0;
        registerCallback(*this);
    }
    void
    on(qb::LoopEvent const &pass) override {
        EXPECT_NE(pass.iteration, last) << "registered twice";
        last = pass.iteration;
        if (++state.ticks == 3 && passes == 4)
            kill();
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.ticks, 3);
    }
};
TEST_F(AllocationRefusal, ACallbackRefusedDoesNotTick) {
    exercise<Silent>();
}

// Any exception but a refusal is the coroutine's: the call returns, and the loop meets it.
struct Failing
    : qb::Actor
    , qb::ICallback {
    State &state;
    explicit Failing(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        const auto fail = [](qb::CoroContext) -> task<void> {
            throw 1;
        };
        const auto fail_with_no_task = [](qb::CoroContext) {
            throw 1;
            return task<void>{};
        };
        EXPECT_NO_THROW(spawn(fail));
        EXPECT_NO_THROW(spawn(fail_with_no_task));
        EXPECT_NO_THROW(spawn_detached(fail));
        EXPECT_NO_THROW(spawn_detached(fail_with_no_task));
        EXPECT_THROW(spawn([](qb::CoroContext) -> task<void> { throw std::bad_alloc{}; }), std::bad_alloc);
        EXPECT_EQ(active_coroutine_count(), 4u);
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++state.ticks == 3) {
            EXPECT_EQ(active_coroutine_count(), 0u);
            kill();
        }
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.ticks, 3);
    }
};
TEST_F(AllocationRefusal, AnotherExceptionOfASpawnedCallableIsMetInTheLoop) {
    drive<Failing>(0);
}

// What a supervisor is built of may be refused too: it is not admitted, and the next one is.
struct Overseer : qb::Supervisor {
    Overseer()
        : qb::Supervisor(qb::restart_strategy::one_for_one, 0) {}
    qb::ActorId
    spawn_child(std::size_t, std::uint64_t) override {
        return {};
    }
};
struct Overseen : qb::Actor {
    State &state;
    explicit Overseen(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        qb::ActorHandle<Overseer> overseer;
        try {
            arm fail(state.nth);
            overseer = addRefActor<Overseer>();
        } catch (std::bad_alloc const &) {
        }
        state.refused = denied != 0;
        if (!overseer.valid()) {
            EXPECT_TRUE(state.refused);
            overseer = addRefActor<Overseer>();
        }
        EXPECT_TRUE(overseer.valid());
        push<qb::KillEvent>(overseer.id());
        ++state.delivered;
        kill();
        co_return true;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, ASupervisorRefusedIsNotAdmitted) {
    exercise<Overseen>();
}

// An item refused, or refused its window, is not in the batch, and no batch waits without its window.
struct Batching : qb::Actor {
    State                          &state;
    std::optional<qb::batcher<int>> batch;
    explicit Batching(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        batch.emplace(8, 1ms, [this](std::vector<int> &&items) {
            EXPECT_EQ(items, (std::vector{7}));
            ++state.delivered;
            kill();
        });
        spawn([this](qb::ScopedCoroContext ctx) -> task<void> {
            bool threw = false;
            try {
                arm fail(state.nth);
                batch->add(ctx, 7);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            state.refused = denied != 0;
            EXPECT_EQ(batch->pending(), threw ? 0u : 1u);
            if (threw)
                batch->add(ctx, 7);
            co_return;
        });
        co_return true;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, ABatchNeverWaitsWithoutItsWindow) {
    exercise<Batching>();
}

/// The refusals end as the loop resumes, ahead of whatever is spawned from here.
void
disarm_in_the_loop() {
    qb::io::async::coro_scheduler().spawn([]() -> task<void> {
        countdown = 0;
        co_return;
    });
    denied = 0;
}

struct Vote : qb::Request<int> {};
struct Voter : qb::Actor {
    task<bool>
    onInit() override {
        registerEvent<Vote>(*this);
        co_return true;
    }
    void
    on(Vote &e) {
        e.response = 1;
        reply(e);
    }
};
struct Quorum : qb::Actor {
    State &state;
    explicit Quorum(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<Vote>(*this);
        std::vector<qb::ActorId> voters;
        for (int i = 0; i < 3; ++i)
            voters.push_back(addRefActor<Voter>().id());
        spawn([this, voters](qb::ScopedCoroContext ctx) -> task<void> {
            bool threw = false;
            disarm_in_the_loop(); // every ask is made by then
            countdown = state.nth;
            try {
                EXPECT_EQ((co_await qb::ask_quorum(ctx, voters, 2, Vote{}, 1s)).size(), 2u);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            state.refused = denied != 0;
            if (threw) {
                EXPECT_TRUE(state.refused);
                EXPECT_EQ((co_await qb::ask_quorum(ctx, voters, 2, Vote{}, 1s)).size(), 2u);
            }
            ++state.delivered;
            broadcast<qb::KillEvent>();
        });
        co_return true;
    }
    void
    on(Vote &e) {
        resolve_ask(e);
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, AQuorumRefusedAnAskGivesTheHandBack) {
    exercise<Quorum>();
}

// An exchange an actor asks itself for, refused before anything was sent, is still its caller's: moved, awaited again, answered.
struct SelfAsking : qb::Actor {
    State &state;
    explicit SelfAsking(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<Vote>(*this);
        registerEvent<Message>(*this);
        push<Message>(id()); // the pipe to itself holds its memory from there: what is refused below is the exchange's
        co_return true;
    }
    void
    on(Message const &) {
        spawn([this](qb::ScopedCoroContext ctx) -> task<void> {
            auto first    = qb::ask(ctx, id(), Vote{}, 10s);
            int  answered = 0;
            bool threw    = false;
            disarm_in_the_loop();
            countdown = state.nth;
            try {
                answered = (co_await first).response;
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            countdown     = 0;
            state.refused = denied != 0;
            EXPECT_EQ(threw, state.refused);
            if (threw) {
                auto again = std::move(first); // asserts that it was never awaited
                answered   = (co_await again).response;
            }
            EXPECT_EQ(answered, 1);
            ++state.delivered;
            kill();
        });
    }
    void
    on(Vote &e) {
        if (resolve_ask(e))
            return;
        e.response = 1;
        reply(e);
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, AnAskOfItselfRefusedCanBeAwaitedAgain) {
    exercise<SelfAsking>();
}

/// Has no move but its copy, which asks for memory.
struct Costly {
    std::unique_ptr<int> value = std::make_unique<int>(7);
    Costly()                   = default;
    Costly(Costly const &other)
        : value(std::make_unique<int>(*other.value)) {}
    Costly &
    operator=(Costly const &other) {
        *value = *other.value;
        return *this;
    }
};
struct Dear : qb::AskEvent {
    Costly payload;
};
struct Numbers : qb::StreamRequest<int> {};

// What the types of an exchange may throw is told by what moves it and what answers it.
struct Text : qb::Request<std::string> {};
struct Nimble {
    int operator()(Vote const &) const noexcept;
};
struct Clumsy {
    int operator()(Vote const &) const;
};
struct Copied {
    std::string const &operator()(Text const &) const noexcept;
};
template <typename E, typename Fn>
constexpr bool answers_noexcept = noexcept(qb::answer(std::declval<qb::Actor &>(), std::declval<E &>(), std::declval<Fn>()));
static_assert(answers_noexcept<Vote, Nimble>);
static_assert(!answers_noexcept<Vote, Clumsy>);
static_assert(!answers_noexcept<Text, Copied>);
static_assert(std::is_nothrow_move_constructible_v<qb::ask_operation<Vote>>);
static_assert(!std::is_nothrow_move_constructible_v<qb::ask_operation<Dear>>);
static_assert(std::is_nothrow_move_constructible_v<qb::ask_emplace_operation<Vote, int>>);
static_assert(!std::is_nothrow_move_constructible_v<qb::ask_emplace_operation<Vote, Costly>>);

struct Answering : qb::Actor {
    task<bool>
    onInit() override {
        registerEvent<Dear>(*this);
        registerEvent<Numbers>(*this);
        co_return true;
    }
    void
    on(Dear &e) {
        reply(e);
    }
    void
    on(Numbers const &e) {
        qb::yield_answer(*this, e, 7); // no end follows: it would wake the asker in the refusal's place
    }
};

// An answer there is no memory to keep resumes the coroutine that waits for it, at once and with the refusal: not at its window's
// end, ten seconds later.
enum class wait_for { ask, ping, require, stream };
template <wait_for what>
struct Waiting : qb::Actor {
    State &state;
    bool   refusing = true;
    explicit Waiting(State *s)
        : state(*s) {}

    static task<int>
    exchange(qb::ScopedCoroContext ctx, qb::ActorId peer, qb::duration window) {
        if constexpr (what == wait_for::ask) {
            const auto answer = co_await qb::ask(ctx, peer, Dear{}, window);
            co_return *answer.payload.value;
        } else if constexpr (what == wait_for::ping)
            co_return (co_await qb::ping(ctx, peer, window)) ? 7 : 0;
        else if constexpr (what == wait_for::require) {
            const auto found = co_await qb::require<Answering>(ctx, window);
            co_return found.size() == 1 && found.front() == peer ? 7 : 0;
        } else {
            auto numbers = qb::ask_stream(ctx, peer, Numbers{}, window);
            auto first   = co_await numbers.next();
            co_return first ? first->chunk : 0;
        }
    }

    task<bool>
    onInit() override {
        registerEvent<Dear>(*this);
        registerEvent<Numbers>(*this);
        registerEvent<qb::RequireEvent>(*this);
        const auto peer = addRefActor<Answering>().id();
        spawn([this, peer](qb::ScopedCoroContext ctx) -> task<void> {
            const auto asked = qb::mono_now();
            bool       threw = false;
            try {
                (void) co_await exchange(ctx, peer, 10s);
            } catch (std::bad_alloc const &) {
                countdown = 0; // an answer resumes its asker in the handler that has it
                threw     = true;
            } catch (std::exception const &e) {
                ADD_FAILURE() << e.what();
            }
            EXPECT_TRUE(threw);
            EXPECT_TRUE(qb::mono_now() - asked < 5s) << "the refusal waited for the end of the window";
            EXPECT_EQ(co_await exchange(ctx, peer, what == wait_for::require ? qb::duration{300ms} : qb::duration{10s}), 7);
            ++state.delivered;
            broadcast<qb::KillEvent>();
        });
        co_return true;
    }
    template <typename Resolve>
    void
    answered(Resolve resolve) {
        if (!std::exchange(refusing, false)) {
            (void) resolve();
            return;
        }
        bool mine;
        {
            arm fail(-1);
            mine = resolve();
        }
        EXPECT_TRUE(mine);
        state.refused = denied != 0;
    }
    void
    on(Dear &e) {
        answered([&] { return resolve_ask(e); });
    }
    void
    on(Numbers &e) {
        answered([&] { return resolve_ask(e); });
    }
    void
    on(qb::RequireEvent &e) {
        answered([&] { return resolve_require(e); });
    }
    static void
    check(State const &s) {
        EXPECT_TRUE(s.refused) << "nothing was refused: nothing was tested";
        EXPECT_EQ(s.delivered, 1);
    }
};
TEST_F(AllocationRefusal, ARefusedAnswerResumesItsAsker) {
    drive<Waiting<wait_for::ask>>(0);
    drive<Waiting<wait_for::ping>>(0);
    drive<Waiting<wait_for::require>>(0);
    drive<Waiting<wait_for::stream>>(0);
}

// Refused once its actor exists, a Spawner says what the actor is. The refusals start as the actor's onInit() returns and
// end as the loop resumes: what is left of the admission, then of the Spawner's handler.
struct Born : qb::Actor {
    explicit Born(int nth) {
        disarm_in_the_loop();
        countdown = nth;
    }
};
struct Asking : qb::Actor {
    State &state;
    explicit Asking(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<qb::SpawnRequest>(*this);
        spawn([this](qb::ScopedCoroContext ctx) -> task<void> {
            const auto born = co_await qb::spawn_on<Born>(ctx, 0, 1s, state.nth);
            state.refused   = denied != 0;
            if (born)
                ++state.delivered;
            else {
                EXPECT_TRUE(state.refused);
                EXPECT_EQ(born.status, qb::spawn_status::refused);
                ++state.failed;
            }
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(qb::SpawnRequest &e) {
        resolve_ask(e);
    }
};
TEST_F(AllocationRefusal, ASpawnerRefusedItsWaitAnswersWhatTheActorIs) {
    int told = 0;
    sweep([&told](int nth) {
        State    state{nth};
        qb::Main main;
        main.addActor<qb::Spawner>(0);
        main.addActor<Asking>(0, &state);
        main.start(false);
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(state.delivered + state.failed, 1);
        told += state.refused && state.delivered;
        return state.refused;
    });
    EXPECT_GE(told, 2) << "no refusal met the Spawner once its actor existed";
}

// The same of an actor still in its onInit(): it is not ready. Its asker is told once, though the Spawner ends next, which answers
// what still waits.
struct Unready : qb::Actor {
    explicit Unready(int nth) {
        disarm_in_the_loop();
        countdown = nth;
    }
    task<bool>
    onInit() override {
        co_await context().sleep(30s);
        co_return true;
    }
};
struct AskingOnce : qb::Actor {
    State &state;
    int    answers = 0;
    explicit AskingOnce(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<qb::SpawnRequest>(*this);
        registerEvent<qb::DownEvent>(*this);
        spawn([this](qb::ScopedCoroContext ctx) -> task<void> {
            const auto born = co_await qb::spawn_on<Unready>(ctx, 0, 5ms, state.nth);
            state.refused   = denied != 0;
            if (born.id.is_valid()) {
                EXPECT_EQ(born.status, qb::spawn_status::not_ready);
                ++state.delivered;
            } else {
                EXPECT_TRUE(state.refused);
                EXPECT_EQ(born.status, qb::spawn_status::refused);
                ++state.failed;
            }
            const auto spawner = getServiceId<qb::Spawner>(0);
            watch(spawner);
            push<qb::KillEvent>(spawner);
        });
        co_return true;
    }
    void
    on(qb::SpawnRequest &e) {
        ++answers;
        resolve_ask(e);
    }
    void
    on(qb::DownEvent const &) {
        EXPECT_EQ(answers, 1);
        ++state.down;
        broadcast<qb::KillEvent>();
    }
};
TEST_F(AllocationRefusal, ASpawnerRefusedItsWaitAnswersOnce) {
    int told = 0;
    sweep([&told](int nth) {
        State    state{nth};
        qb::Main main;
        main.addActor<qb::Spawner>(0);
        main.addActor<AskingOnce>(0, &state);
        main.start(false);
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(state.delivered + state.failed, 1);
        EXPECT_EQ(state.down, 1);
        told += state.refused && state.delivered;
        return state.refused;
    });
    EXPECT_GE(told, 2) << "no refusal met the Spawner once its actor existed";
}

// The Spawner is refused memory as the loop starts its wait for that actor: the wait is over there and then, and the asker is told
// what the actor is, still in its onInit().
struct Lasting : qb::Actor {
    State &state;
    explicit Lasting(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        // Ahead of the Spawner's own coroutine, spawned once this first part is over, then behind it.
        qb::io::async::coro_scheduler().spawn([&asked = state]() -> task<void> {
            qb::io::async::coro_scheduler().spawn([&asked]() -> task<void> {
                countdown     = 0;
                asked.refused = denied != 0;
                co_return;
            });
            denied    = 0;
            countdown = asked.nth;
            co_return;
        });
        co_await context().sleep(30s);
        co_return true;
    }
};
struct AskingInTime
    : qb::Actor
    , qb::ICallback {
    State              &state;
    qb::mono_time const asked = qb::mono_now();
    explicit AskingInTime(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<qb::SpawnRequest>(*this);
        registerCallback(*this);
        spawn([this](qb::ScopedCoroContext ctx) -> task<void> {
            const auto born = co_await qb::spawn_on<Lasting>(ctx, 0, 5ms, &state);
            EXPECT_TRUE(born.id.is_valid());
            EXPECT_EQ(born.status, qb::spawn_status::not_ready);
            ++state.delivered;
        });
        co_return true;
    }
    void
    on(qb::SpawnRequest &e) {
        resolve_ask(e);
    }
    void
    on(qb::LoopEvent const &) override {
        if (state.delivered || qb::mono_now() - asked > 3s)
            qb::Main::stop();
    }
};
TEST_F(AllocationRefusal, ASpawnerRefusedMemoryAsItsWaitStartsAnswers) {
    int waits = 0;
    sweep([&waits](int nth) {
        State    state{nth};
        qb::Main main;
        main.addActor<qb::Spawner>(0);
        main.addActor<AskingInTime>(0, &state);
        main.start();
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(state.delivered, 1) << "the asker was not told";
        waits += state.refused;
        return state.refused && state.delivered;
    });
    EXPECT_GE(waits, 1) << "no refusal met the wait";
}

struct Gone
    : qb::Actor
    , qb::ICallback {
    State &state;
    explicit Gone(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerCallback(*this);
        registerEvent<qb::DownEvent>(*this);
        const auto missing = qb::ActorId::from_parts(100, id().index(), 1);
        bool       threw   = false;
        try {
            arm fail(state.nth);
            watch(missing);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        state.refused = denied != 0;
        EXPECT_EQ(threw, state.refused);
        if (threw)
            watch(missing);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++state.ticks == 3)
            kill();
    }
    void
    on(qb::DownEvent const &e) {
        EXPECT_EQ(e.reason, qb::DownReason::unknown);
        ++state.down;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.down, 1);
        EXPECT_EQ(s.ticks, 3);
    }
};
TEST_F(AllocationRefusal, MissingTargetWatchRollsBackItsAnswer) {
    exercise<Gone>();
}

struct Announced : qb::Actor {
    int nth;
    explicit Announced(int n)
        : nth(n) {}
    ~Announced() override {
        if (nth) {
            denied    = 0;
            countdown = nth;
        }
    }
};

/// The end of a case that waits for what a core owes, or counts it: a while after the last notice, where one too many would be there,
/// or when none comes. The while is not enough by itself: a pass looks at its deadlines first and calls the actors last, and one that
/// sends all a case filled may last longer than any delay. A tick that finds it over leaves the word to the next one, which comes
/// after a whole pass.
class Quiet {
    qb::mono_time _from   = qb::mono_now();
    bool          _told   = false;
    bool          _lasted = false;

public:
    void
    told() {
        _from   = qb::mono_now();
        _told   = true;
        _lasted = false;
    }
    /// Asked by a tick, once.
    [[nodiscard]] bool
    over() {
        return std::exchange(_lasted, qb::mono_now() - _from > (_told ? qb::duration{10ms} : qb::duration{10s}));
    }
};

struct Observer
    : qb::Actor
    , qb::ICallback {
    State &state;
    explicit Observer(State *s)
        : state(*s) {}
    void
    observe(int nth) {
        auto child = addRefActor<Announced>(nth);
        watch(child.id());
        child->kill();
    }
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        co_return true;
    }
    // Both notices, then ten times the delay of a retry: a notice told twice would be there.
    void
    on(qb::LoopEvent const &) override {
        if (++state.ticks == 1) {
            observe(state.nth);
        } else if (state.ticks == 3) {
            countdown     = 0;
            state.refused = denied != 0;
            observe(0);
        } else if (state.down >= 2 && both.over())
            kill();
    }
    void
    on(qb::DownEvent const &e) {
        EXPECT_EQ(e.reason, qb::DownReason::killed);
        ++state.down;
        both.told();
    }

private:
    Quiet both;
};
TEST_F(AllocationRefusal, RefusedRemovalNoticeArrivesExactlyOnce) {
    sweep([](int nth) {
        State    state{nth};
        qb::Main main;
        main.addActor<Observer>(0, &state);
        main.start();
        main.join();
        EXPECT_EQ(state.down, 2);
        EXPECT_FALSE(main.hasError());
        return state.refused;
    });
}

// Nothing is granted for 50 ms: what the core owes is tried again about once a millisecond, never once a pass.
struct Short : qb::Actor {
    struct Seen {
        int                       refused = 0;
        int                       down    = 0;
        std::chrono::milliseconds lasted{};
    } & seen;
    explicit Short(Seen *s)
        : seen(*s) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        const auto from  = std::chrono::steady_clock::now();
        auto       child = addRefActor<Announced>(-1);
        watch(child.id());
        qb::io::async::callback(
            [this, from] {
                countdown    = 0;
                seen.refused = denied;
                seen.lasted  = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from);
            },
            50ms);
        child->kill();
        co_return true;
    }
    void
    on(qb::DownEvent const &) {
        EXPECT_EQ(countdown, 0) << "told while nothing was granted";
        ++seen.down;
        kill();
    }
};
TEST_F(AllocationRefusal, ANoticeOwedLeavesTheCoreItsRest) {
    Short::Seen seen;
    qb::Main    main;
    main.addActor<Short>(0, &seen);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(seen.down, 1);
    EXPECT_GE(seen.refused, 2) << "the notice was refused, and refused again at a later try";
    EXPECT_LE(seen.refused, 4 * (seen.lasted.count() + 2)) << "over " << seen.lasted.count() << " ms";
}

// Told, the core owes nothing: its passes stop, where one that looked again for what it owes would make one a millisecond.
struct Resting : qb::Actor {
    struct Seen {
        int           refused = 0;
        int           down    = 0;
        std::uint64_t passes  = 0;
    } & seen;
    explicit Resting(Seen *s)
        : seen(*s) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        auto child = addRefActor<Announced>(1);
        watch(child.id());
        child->kill();
        co_return true;
    }
    void
    on(qb::DownEvent const &) {
        seen.refused = denied;
        ++seen.down;
        qb::io::async::callback(
            [this] {
                seen.passes = getCoreStats().loop_passes;
                qb::io::async::callback(
                    [this] {
                        seen.passes = getCoreStats().loop_passes - seen.passes;
                        kill();
                    },
                    100ms);
            },
            20ms);
    }
};
TEST_F(AllocationRefusal, ANoticeToldOwesTheCoreNothing) {
    Resting::Seen seen;
    qb::Main      main;
    main.addActor<Resting>(0, &seen);
    main.setLatency(5s);
    main.setIdleSpin(qb::duration::zero());
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(seen.refused, 1);
    EXPECT_EQ(seen.down, 1);
    EXPECT_LE(seen.passes, 20u) << "over 100 ms";
}

// Nothing is granted from the registration on, for 20 ms: the pass that would tick is refused its list, and the core goes on.
struct Ticking
    : qb::Actor
    , qb::ICallback {
    struct Seen {
        int refused = 0;
        int ticks   = 0;
    } & seen;
    explicit Ticking(Seen *s)
        : seen(*s) {}
    task<bool>
    onInit() override {
        qb::io::async::callback(
            [this] {
                countdown    = 0;
                seen.refused = denied;
            },
            20ms);
        registerCallback(*this);
        denied    = 0;
        countdown = -1;
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++seen.ticks == 3)
            kill();
    }
};
TEST_F(AllocationRefusal, ATickRefusedItsListComesLater) {
    Ticking::Seen seen;
    qb::Main      main;
    main.addActor<Ticking>(0, &seen);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_GE(seen.refused, 1) << "nothing was refused: nothing was tested";
    EXPECT_EQ(seen.ticks, 3);
}

// Activations end, and their deadlines pass, while nothing is granted: each is settled once the memory is back.
struct SlowStart : qb::Actor {
    qb::duration after;
    int         &up;
    SlowStart(qb::duration d, int *count)
        : after(d)
        , up(*count) {}
    task<bool>
    onInit() override {
        co_await context().sleep(after);
        ++up;
        co_return true;
    }
};
struct Settling : qb::Actor {
    struct Seen {
        int refused = 0;
        int up      = 0;
        int killed  = 0;
        int failed  = 0;
    } & seen;
    explicit Settling(Seen *s)
        : seen(*s) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        for (int i = 0; i < 40; ++i)
            watch(addRefActor<SlowStart>(i < 20 ? qb::duration{1ms} : qb::duration{30s}, &seen.up).id());
        qb::io::async::callback(
            [this] {
                countdown    = 0;
                seen.refused = denied;
                broadcast<qb::KillEvent>(); // those that are up; the others have failed, or fail
            },
            60ms);
        denied    = 0;
        countdown = -1;
        co_return true;
    }
    void
    on(qb::DownEvent const &down) {
        ++(down.reason == qb::DownReason::init_failed || down.reason == qb::DownReason::init_threw ? seen.failed : seen.killed);
    }
};
TEST_F(AllocationRefusal, ActivationsAreSettledOnceMemoryIsBack) {
    const auto saved                        = qb::VirtualCore::activation_deadline_ns;
    qb::VirtualCore::activation_deadline_ns = 30u * 1000u * 1000u;
    Settling::Seen seen;
    {
        qb::Main main;
        main.addActor<Settling>(0, &seen);
        main.start();
        main.join();
        EXPECT_FALSE(main.hasError());
    }
    qb::VirtualCore::activation_deadline_ns = saved;
    EXPECT_GE(seen.refused, 1) << "nothing was refused: nothing was tested";
    EXPECT_EQ(seen.up, 20);
}

// The core of `EndingWatcher` ends on an exception; its destructor withdraws a watch it can no longer tell the other core of, and
// opens it again: the end goes on.
struct EndingWatcher
    : qb::Actor
    , qb::ICallback {
    qb::ActorId         remote;
    std::promise<void> &ended;
    EndingWatcher(qb::ActorId target, std::promise<void> *end)
        : remote(target)
        , ended(*end) {}
    ~EndingWatcher() override {
        unwatch(remote);
        EXPECT_NO_THROW(watch(remote));
        unwatch(remote);
        ended.set_value();
    }
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        watch(remote);
        co_return true;
    }
    void
    on(qb::DownEvent const &) {}
    void
    on(qb::LoopEvent const &) override {
        push<qb::KillEvent>(remote);
        throw std::runtime_error("the end of this core");
    }
};
TEST_F(AllocationRefusal, AWatchIsOpenedAgainWhileItsCoreEnds) {
    std::promise<void> ended;
    qb::Main           main;
    const auto         remote = main.addActor<Target>(1);
    main.addActor<EndingWatcher>(0, remote, &ended);
    main.start();
    EXPECT_EQ(ended.get_future().wait_for(10s), std::future_status::ready);
    qb::Main::stop(); // for the other core
    main.join();
    EXPECT_TRUE(main.hasError());
}

struct LastObserver : qb::Actor {
    qb::ActorId target;
    int        &count;
    LastObserver(qb::ActorId remote, int *out)
        : target(remote)
        , count(*out) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(target);
        push<qb::KillEvent>(target);
        co_return true;
    }
    void
    on(qb::DownEvent const &event) {
        EXPECT_EQ(event.watched, target);
        EXPECT_EQ(event.reason, qb::DownReason::core_stopped);
        ++count;
        kill();
    }
};

TEST_F(AllocationRefusal, StopAnswersTheLastRefusedNotice) {
    int      count = 0;
    qb::Main engine;
    auto     target = engine.addActor<Announced>(1, 1);
    engine.addActor<LastObserver>(0, target, &count);
    engine.start();
    engine.join();
    EXPECT_FALSE(engine.hasError());
    EXPECT_EQ(count, 1);
}

// A watch of an actor of another core, refused wherever it is: it is not open, and the next call opens it.
struct Distant
    : qb::Actor
    , qb::ICallback {
    State      &state;
    qb::ActorId target;
    Quiet       quiet;
    Distant(State *s, qb::ActorId remote)
        : state(*s)
        , target(remote) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        bool threw = false;
        try {
            arm fail(state.nth);
            watch(target);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        state.refused = denied != 0;
        EXPECT_EQ(threw, state.refused);
        if (threw)
            watch(target);
        push<qb::KillEvent>(target);
        co_return true;
    }
    void
    on(qb::DownEvent const &down) {
        EXPECT_EQ(down.watched, target);
        EXPECT_EQ(down.reason, qb::DownReason::killed);
        ++state.down;
        quiet.told();
    }
    void
    on(qb::LoopEvent const &) override {
        if (quiet.over())
            kill();
    }
};
TEST_F(AllocationRefusal, AWatchRefusedOnItsWayToAnotherCoreIsOpenedByTheNext) {
    sweep([](int nth) {
        State      state{nth};
        qb::Main   main;
        const auto target = main.addActor<Target>(1);
        main.addActor<Distant>(0, &state, target);
        main.start();
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(state.down, 1);
        return state.refused;
    });
}

// A notice for another core is refused twice, and its core goes on: it is told once there is memory.
struct Told : qb::Event {};
struct Granting
    : qb::Actor
    , qb::ICallback {
    qb::Actor *const &doomed;
    std::atomic<int> &refused;
    bool              watched = false;
    Granting(qb::Actor *const *target, std::atomic<int> *count)
        : doomed(*target)
        , refused(*count) {}
    task<bool>
    onInit() override {
        registerEvent<Told>(*this);
        registerCallback(*this);
        co_return true;
    }
    void
    on(Told const &) {
        watched = true;
    }
    // Nothing is sent from this core before the notice, whose place is the first the core asks for.
    void
    on(qb::LoopEvent const &) override {
        if (std::exchange(watched, false))
            doomed->kill();
        else if (countdown && denied >= 2) {
            countdown = 0;
            refused   = denied;
        }
    }
};
struct Doomed : Announced {
    explicit Doomed(qb::Actor **self)
        : Announced(-1) {
        *self = this;
    }
};
struct Patient
    : qb::Actor
    , qb::ICallback {
    qb::ActorId target, granting;
    int        &down;
    Quiet       quiet;
    Patient(qb::ActorId remote, qb::ActorId other, int *count)
        : target(remote)
        , granting(other)
        , down(*count) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        watch(target);
        push<Told>(granting);
        co_return true;
    }
    void
    on(qb::DownEvent const &event) {
        EXPECT_EQ(event.watched, target);
        EXPECT_EQ(event.reason, qb::DownReason::killed);
        ++down;
        quiet.told();
    }
    void
    on(qb::LoopEvent const &) override {
        if (quiet.over()) {
            push<qb::KillEvent>(granting);
            kill();
        }
    }
};
TEST_F(AllocationRefusal, ANoticeOwedToAnotherCoreIsToldOnce) {
    std::atomic<int> refused{0};
    int              down   = 0;
    qb::Actor       *doomed = nullptr;
    qb::Main         main;
    const auto       target   = main.addActor<Doomed>(1, &doomed);
    const auto       granting = main.addActor<Granting>(1, &doomed, &refused);
    main.addActor<Patient>(0, target, granting, &down);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_GE(refused.load(), 2) << "the notice was not refused, or not tried again";
    EXPECT_EQ(down, 1);
}

struct ReusedTag {};
struct WatchedService : qb::ServiceActor<ReusedTag> {
    bool first;
    explicit WatchedService(bool initial)
        : first(initial) {}
    ~WatchedService() override {
        if (first) {
            denied    = 0;
            countdown = -1;
        }
    }
};

struct WatchOrder {
    std::array<qb::ActorId, 3> wanted{}, received{};
    unsigned                   count    = 0;
    int                        failures = 0;
};

struct Leaving : qb::Actor {
    qb::ActorId target;
    explicit Leaving(qb::ActorId id)
        : target(id) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        watch(target);
        co_return true;
    }
    void
    on(qb::DownEvent const &) {
        ADD_FAILURE() << "delivered to a removed watcher";
    }
};

struct Rewatch
    : qb::Actor
    , qb::ICallback {
    qb::ActorHandle<Leaving> leaving;
    WatchOrder              &order;
    int                      ticks = 0;
    Quiet                    quiet;
    explicit Rewatch(WatchOrder *out)
        : order(*out) {}
    task<bool>
    onInit() override {
        registerCallback(*this);
        registerEvent<qb::DownEvent>(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++ticks == 1) {
            auto       service = addRefActor<WatchedService>(true);
            auto       child   = addRefActor<Announced>(0);
            const auto address = qb::ActorId::service_address(service.id().service_tag(), id().index());
            order.wanted       = {service.id(), child.id(), address};
            leaving            = addRefActor<Leaving>(service.id());
            watch(service.id());
            watch(address);
            watch(child.id());
            service->kill();
            child->kill();
        } else if (ticks == 2) {
            countdown      = 0;
            order.failures = denied;
            leaving->kill();
            unwatch(order.wanted[2]);
            auto replacement = addRefActor<WatchedService>(false);
            ASSERT_NE(replacement.id(), order.wanted[0]);
            watch(order.wanted[2]);
            replacement->kill();
        } else if (quiet.over())
            kill();
    }
    void
    on(qb::DownEvent const &event) {
        EXPECT_EQ(event.reason, qb::DownReason::killed);
        if (order.count < order.received.size())
            order.received[order.count] = event.watched;
        ++order.count;
        quiet.told();
    }
};

TEST_F(AllocationRefusal, RetiredServiceKeepsItsOwnBatchAndTicket) {
    WatchOrder order;
    qb::Main   engine;
    engine.addActor<Rewatch>(0, &order);
    engine.start();
    engine.join();
    EXPECT_FALSE(engine.hasError());
    EXPECT_GT(order.failures, 0);
    EXPECT_EQ(order.count, 3u);
    EXPECT_EQ(order.received, order.wanted);
}

TEST_F(AllocationRefusal, OnlyTheUnsentSuffixIsOwed) {
    using Table = qb::detail::watcher_table<std::uint64_t, std::uint64_t, qb::unordered_map>;
    Table table;
    for (unsigned i = 1; i <= 65; ++i)
        table.open(1, i, 100 + i);
    table.open(2, 66, 166);
    unsigned seen    = 0;
    bool     ordered = true;
    auto     accept  = [&](auto peer, auto ticket) {
        ordered &= peer == ++seen && ticket == 100 + seen;
        return true;
    };
    {
        arm all(-1);
        table.retire(1, qb::DownReason::killed, [&](auto peer, auto ticket) { return peer < 11 && accept(peer, ticket); });
        table.retire(2, qb::DownReason::init_failed, accept);
        table.retry([&](auto, auto, auto peer, auto ticket) { return peer < 22 && accept(peer, ticket); });
    }
    EXPECT_EQ(denied, 0);
    EXPECT_EQ(seen, 21u);
    table.retry([&](auto key, auto reason, auto peer, auto ticket) {
        EXPECT_EQ(key, peer == 66 ? 2u : 1u);
        EXPECT_EQ(reason, peer == 66 ? qb::DownReason::init_failed : qb::DownReason::killed);
        return accept(peer, ticket);
    });
    EXPECT_TRUE(ordered);
    EXPECT_EQ(seen, 66u);
    EXPECT_TRUE(table.empty());
}

struct Fill : qb::Event {};
struct EndFill : qb::Event {};
struct Withdrawal {
    int         refused = 0;
    std::size_t filled = 0, arrived = 0;
};

/// Behind the one watch it opened there, the first event for that core: whole segments of what @p from sends to @p remote, filled.
/// The next event needs a segment the core has no memory for. Returns the events there, the watch being one.
[[nodiscard]] std::size_t
fill(qb::Actor const &from, qb::ActorId remote) {
    using pool = qb::VirtualPipe::pool_type;
    static_assert(sizeof(Fill) <= sizeof(EventBucket));
    static_assert(qb::allocator::getItemSize<qb::detail::WatchRequest, EventBucket>() == 1);
    std::size_t filled = 0;
    for (std::size_t i = 0; i < 2 * pool::segments_per_slab; ++i)
        filled += pool::raw_capacity - pool::stagger_slot(i) * pool::line_items;
    for (std::size_t i = 1; i < filled; ++i)
        from.push<Fill>(remote);
    return filled;
}
struct Remote : qb::Actor {
    Withdrawal &result;
    explicit Remote(Withdrawal *out)
        : result(*out) {}
    task<bool>
    onInit() override {
        registerEvent<Fill>(*this);
        registerEvent<EndFill>(*this);
        co_return true;
    }
    void
    on(Fill const &) {}
    void
    on(EndFill const &) {
        result.arrived = getCoreStats().events_received;
        kill();
    }
};

struct Withdrawing
    : qb::Actor
    , qb::ICallback {
    qb::ActorId remote;
    Withdrawal &result;
    int         tick = 0;
    Quiet       quiet;
    Withdrawing(qb::ActorId target, Withdrawal *out)
        : remote(target)
        , result(*out) {}
    task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++tick == 1) {
            watch(remote);
            result.filled = fill(*this, remote);
            {
                arm all(-1);
                unwatch(remote);
            }
            result.refused = denied;
            quiet.told(); // over past the retry of the withdrawal, a millisecond later
        } else if (quiet.over()) {
            push<EndFill>(remote);
            kill();
        }
    }
};

TEST_F(AllocationRefusal, ARefusedWithdrawalReachesTheRemoteCore) {
    Withdrawal result;
    qb::Main   engine;
    const auto target = engine.addActor<Remote>(1, &result);
    engine.addActor<Withdrawing>(0, target, &result);
    engine.start();
    engine.join();
    EXPECT_FALSE(engine.hasError());
    EXPECT_EQ(result.refused, 1);
    EXPECT_EQ(result.arrived, result.filled + 1);
}

// The same as the watcher ends: its withdrawal outlives it.
struct Leaver
    : qb::Actor
    , qb::ICallback {
    qb::ActorId remote;
    Withdrawal &result;
    Leaver(qb::ActorId target, Withdrawal *out)
        : remote(target)
        , result(*out) {}
    ~Leaver() override {
        denied    = 0;
        countdown = -1;
    }
    task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        watch(remote);
        result.filled = fill(*this, remote);
        kill();
    }
};
struct Heir
    : qb::Actor
    , qb::ICallback {
    qb::ActorId remote;
    Withdrawal &result;
    Quiet       quiet;
    Heir(qb::ActorId target, Withdrawal *out)
        : remote(target)
        , result(*out) {}
    task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (!result.refused && denied) {
            countdown      = 0;
            result.refused = denied;
            quiet.told(); // over past the retry of the withdrawal, a millisecond later
        } else if (quiet.over()) {
            push<EndFill>(remote);
            kill();
        }
    }
};
TEST_F(AllocationRefusal, AWithdrawalRefusedAsItsWatcherEndsReachesTheRemoteCore) {
    Withdrawal result;
    qb::Main   engine;
    const auto target = engine.addActor<Remote>(1, &result);
    engine.addActor<Heir>(0, target, &result);
    engine.addActor<Leaver>(0, target, &result);
    engine.start();
    engine.join();
    EXPECT_FALSE(engine.hasError());
    EXPECT_EQ(result.refused, 1);
    EXPECT_EQ(result.arrived, result.filled + 1);
}

// A watch opened over a withdrawal still owed waits for it: refused with it, it is not open; opened next, behind the withdrawal,
// it is answered once.
struct Reopening
    : qb::Actor
    , qb::ICallback {
    struct Seen {
        std::size_t filled  = 0;
        int         refused = 0;
        int         threw   = 0;
        int         down    = 0;
    } & seen;
    qb::ActorId remote;
    Quiet       quiet;
    bool        opened = false;
    Reopening(Seen *s, qb::ActorId target)
        : seen(*s)
        , remote(target) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (!std::exchange(opened, true)) {
            watch(remote);
            seen.filled = fill(*this, remote);
            {
                arm all(-1);
                unwatch(remote);
                try {
                    watch(remote);
                } catch (std::bad_alloc const &) {
                    ++seen.threw;
                }
            }
            seen.refused = denied;
            watch(remote);
            push<EndFill>(remote);
        } else if (quiet.over())
            kill();
    }
    void
    on(qb::DownEvent const &down) {
        EXPECT_EQ(down.watched, remote);
        EXPECT_EQ(down.reason, qb::DownReason::killed);
        ++seen.down;
        quiet.told();
    }
};
TEST_F(AllocationRefusal, AWatchFollowsTheWithdrawalItsCoreOwes) {
    Reopening::Seen seen;
    Withdrawal      result;
    qb::Main        main;
    const auto      target = main.addActor<Remote>(1, &result);
    main.addActor<Reopening>(0, &seen, target);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(seen.refused, 2) << "the withdrawal, then the withdrawal again";
    EXPECT_EQ(seen.threw, 1);
    EXPECT_EQ(seen.down, 1);
    EXPECT_EQ(result.arrived, seen.filled + 2) << "the withdrawal, then the watch";
}

// A core stops while the one that watched it has no memory for the news: its watcher is told once there is some.
struct Blocked : qb::Actor {
    std::atomic<bool> &open;
    explicit Blocked(std::atomic<bool> *gate)
        : open(*gate) {}
    task<bool>
    onInit() override {
        registerEvent<Fill>(*this);
        registerEvent<EndFill>(*this);
        co_return true;
    }
    void
    on(Fill const &) {
        while (!open.load())
            std::this_thread::yield();
    }
    void
    on(EndFill const &) {
        kill();
    }
};
struct Starved
    : qb::Actor
    , qb::ICallback {
    struct Seen {
        int refused = 0;
        int down    = 0;
    } & seen;
    qb::ActorId        target, blocked;
    std::atomic<bool> &open;
    Quiet              quiet;
    int                tick = 0;
    Starved(Seen *s, qb::ActorId remote, qb::ActorId other, std::atomic<bool> *gate)
        : seen(*s)
        , target(remote)
        , blocked(other)
        , open(*gate) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerCallback(*this);
        watch(target);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++tick == 1) {
            // Every segment this core has carved but the one the watch is in, filled for a core that reads two rings of it at
            // most: the notice, the first event this core has for itself, needs memory.
            using pool = qb::VirtualPipe::pool_type;
            for (std::size_t i = 0; i <= (pool::segments_per_slab - 2) * pool::raw_capacity; ++i)
                push<Fill>(blocked);
        } else if (tick == 2) {
            push<qb::KillEvent>(target);
            denied    = 0;
            countdown = -1;
        } else if (countdown && (denied >= 2 || quiet.over())) {
            countdown    = 0;
            seen.refused = denied;
        } else if (!countdown && quiet.over()) {
            open.store(true);
            push<EndFill>(blocked);
            kill();
        }
    }
    void
    on(qb::DownEvent const &down) {
        EXPECT_EQ(down.watched, target);
        EXPECT_EQ(down.reason, qb::DownReason::core_stopped);
        ++seen.down;
        quiet.told();
    }
};
TEST_F(AllocationRefusal, TheStopOfACoreIsToldOnceThereIsMemory) {
    Starved::Seen     seen;
    std::atomic<bool> open{false};
    qb::Main          main;
    const auto        target  = main.addActor<Announced>(1, 1);
    const auto        blocked = main.addActor<Blocked>(2, &open);
    main.addActor<Starved>(0, &seen, target, blocked, &open);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_GE(seen.refused, 2) << "the notice was not refused, or not tried again";
    EXPECT_EQ(seen.down, 1);
}

// The same of as many watches as an activating watcher may be told of: its core has memory for some of the notices at a time, and
// posts each of them once, though the watches stay open until their watcher is active.
struct Everywhere {
    static constexpr std::size_t watches = qb::VirtualCore::kActivationStashCap;
    using pool                           = qb::VirtualPipe::pool_type;
    static_assert(pool::raw_capacity < watches, "one segment holds every notice");

    std::vector<qb::ActorId>   targets;
    std::vector<int>           told     = std::vector<int>(watches);
    int                        refused  = 0;
    int                        down     = 0;
    bool                       watching = false;
    bool                       ended    = false; ///< the watcher
    qb::io::async::async_event go;
    std::atomic<bool>          read{false}, open{false};
};
struct Condemned : qb::Actor {
    std::atomic<bool> &read;
    explicit Condemned(std::atomic<bool> *asked)
        : read(*asked) {}
    task<bool>
    onInit() override {
        registerEvent<Told>(*this);
        co_return true;
    }
    void
    on(Told const &) {
        if (read.exchange(true))
            throw std::runtime_error("the end of this core");
    }
};
struct Activating : qb::Actor {
    Everywhere &seen;
    qb::ActorId doomed;
    Activating(Everywhere *s, qb::ActorId last)
        : seen(*s)
        , doomed(last) {}
    ~Activating() override {
        seen.ended = true;
    }
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        for (auto const target : seen.targets)
            watch(target);
        push<Told>(doomed); // read once they are
        seen.watching = true;
        co_await seen.go.wait(); // asks for no memory while it is refused
        co_return true;
    }
    void
    on(qb::DownEvent const &down) {
        EXPECT_EQ(down.reason, qb::DownReason::core_stopped);
        const auto at = down.watched.slot() - seen.targets.front().slot();
        ASSERT_LT(at, seen.told.size());
        ++seen.told[at];
        ++seen.down;
    }
};
struct Starving
    : qb::Actor
    , qb::ICallback {
    Everywhere   &seen;
    qb::ActorId   watcher, doomed, blocked;
    int           step = 0;
    qb::mono_time since{};
    Starving(Everywhere *s, qb::ActorId w, qb::ActorId d, qb::ActorId b)
        : seen(*s)
        , watcher(w)
        , doomed(d)
        , blocked(b) {}
    task<bool>
    onInit() override {
        registerEvent<Fill>(*this);
        registerCallback(*this);
        push<Fill>(id()); // this core's own pipe has its one segment
        co_return true;
    }
    void
    on(Fill const &) {}
    void
    on(qb::LoopEvent const &) override {
        const bool waited = qb::mono_now() - since > 50ms;
        switch (step) {
            case 0:
                if (seen.watching && seen.read.load()) // one pass later the requests have left their pipe
                    ++step;
                return;
            case 1:
                // This core's pipe and the one to the core that ends keep a segment each: every other one is filled.
                for (std::size_t i = 0; i <= (Everywhere::pool::segments_per_slab - 3) * Everywhere::pool::raw_capacity; ++i)
                    push<Fill>(blocked);
                push<Told>(doomed);
                denied      = 0;
                refuse_slab = true;
                since       = qb::mono_now();
                ++step;
                return;
            case 2:
                if (!seen.ended && (denied == 0 ? qb::mono_now() - since < 10s : !waited))
                    return;
                refuse_slab  = false;
                seen.refused = denied;
                seen.go.set();
                since = qb::mono_now();
                ++step;
                return;
            default:
                if (!seen.ended && (seen.down < static_cast<int>(Everywhere::watches) ? qb::mono_now() - since < 10s : !waited))
                    return;
                seen.open.store(true);
                push<EndFill>(blocked);
                push<qb::KillEvent>(watcher);
                kill();
        }
    }
};
TEST_F(AllocationRefusal, TheStopOfACoreIsPostedOnceForEachWatch) {
    Everywhere seen;
    qb::Main   main;
    for (std::size_t i = 0; i < Everywhere::watches; ++i)
        seen.targets.push_back(main.addActor<Target>(1));
    const auto doomed  = main.addActor<Condemned>(1, &seen.read);
    const auto blocked = main.addActor<Blocked>(2, &seen.open);
    const auto watcher = main.addActor<Activating>(0, &seen, doomed);
    main.addActor<Starving>(0, &seen, watcher, doomed, blocked);
    main.start();
    main.join();
    EXPECT_TRUE(main.hasError());
    EXPECT_GE(seen.refused, 1) << "every notice was posted at once";
    EXPECT_EQ(seen.down, static_cast<int>(Everywhere::watches)) << "notices posted already filled the watcher's stash again";
    EXPECT_EQ(std::count(seen.told.begin(), seen.told.end(), 1), static_cast<std::ptrdiff_t>(Everywhere::watches));
}

// A core that ends on an exception takes back the watches it holds on another, which counts what reaches it: a request and its
// withdrawal more than from a core that watched nothing. A withdrawal asked for just before, still in the pipe, is one of them.
enum class watches { none, open, withdrawn };
struct Ending : qb::Actor {
    qb::ActorId remote;
    watches     what;
    Ending(qb::ActorId target, watches kind)
        : remote(target)
        , what(kind) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Told>(*this);
        if (what != watches::none)
            watch(remote);
        push<Told>(remote); // its core's id for the other: it knows none before the start
        co_return true;
    }
    void
    on(Told const &) {
        if (what == watches::withdrawn)
            unwatch(remote);
        throw std::runtime_error("the end of this core");
    }
    void
    on(qb::DownEvent const &) {}
};
struct Counting : qb::Actor {
    std::uint64_t &events;
    explicit Counting(std::uint64_t *count)
        : events(*count) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Told>(*this);
        co_return true;
    }
    void
    on(Told const &told) {
        watch(told.getSource());
        push<Told>(told.getSource());
    }
    void
    on(qb::DownEvent const &down) {
        EXPECT_EQ(down.reason, qb::DownReason::core_stopped);
        events = getCoreStats().events_received;
        kill();
    }
};
TEST_F(AllocationRefusal, ACoreThatEndsTakesItsWatchesBack) {
    std::array<std::uint64_t, 3> events{};
    for (const auto what : {watches::none, watches::open, watches::withdrawn}) {
        qb::Main   main;
        const auto remote = main.addActor<Counting>(1, &events[static_cast<std::size_t>(what)]);
        main.addActor<Ending>(0, remote, what);
        main.start();
        main.join();
        EXPECT_TRUE(main.hasError());
    }
    EXPECT_GT(events[0], 0u);
    EXPECT_EQ(events[1], events[0] + 2);
    EXPECT_EQ(events[2], events[0] + 2) << "a withdrawal left with its pipe";
}

// Two cores that end together owe each other more withdrawals than a mailbox holds, and neither reads its own any more.
struct Both {
    std::array<qb::ActorId, 2> ids; ///< by their cores
    std::atomic<int>           ready{0};
};
struct EndingTogether : qb::Actor {
    Both &both;
    explicit EndingTogether(Both *b)
        : both(*b) {}
    task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Told>(*this);
        co_return true;
    }
    void
    on(Told const &) {
        const auto other = both.ids[1 - getIndex()];
        for (int i = 0; i < 3000; ++i) {
            watch(other);
            unwatch(other);
        }
        ++both.ready;
        while (both.ready.load() != 2)
            std::this_thread::yield();
        throw std::runtime_error("the end of this core");
    }
    void
    on(qb::DownEvent const &) {}
};
TEST_F(AllocationRefusal, TwoCoresThatEndTogetherDoNotWaitForEachOther) {
    struct Starter : qb::Actor {
        Both &both;
        explicit Starter(Both *b)
            : both(*b) {}
        task<bool>
        onInit() override {
            for (auto const id : both.ids)
                push<Told>(id);
            kill();
            co_return true;
        }
    };
    Both     both;
    qb::Main main;
    for (qb::CoreId core = 0; core < 2; ++core)
        both.ids[core] = main.addActor<EndingTogether>(core, &both);
    main.addActor<Starter>(2, &both);
    main.start();
    main.join();
    EXPECT_TRUE(main.hasError());
    EXPECT_EQ(both.ready.load(), 2);
}

struct Pause {
    State &state;
    bool
    await_ready() const noexcept {
        return false;
    }
    void
    await_suspend(std::coroutine_handle<> frame) noexcept {
        state.suspended = frame;
    }
    void
    await_resume() const noexcept {}
    ~Pause() {
        state.suspended = {};
    }
};

struct Held : qb::Event {
    int *destroyed;
    explicit Held(int *count)
        : destroyed(count) {}
    ~Held() {
        ++*destroyed;
    }
};

struct Child : qb::Actor {
    State &state;
    explicit Child(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<Held>(*this);
        co_await Pause{state};
        co_return true;
    }
    void
    on(Held const &) {
        if (++state.delivered == state.ticks)
            kill();
    }
};

struct Slow : qb::Actor {
    State &state;
    explicit Slow(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        state.slow = this;
        co_await Pause{state};
        co_return true;
    }
    ~Slow() override {
        EXPECT_FALSE(state.suspended);
        ++state.destroyed;
    }
};
struct Reap
    : qb::Actor
    , qb::ICallback {
    State &state;
    explicit Reap(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerCallback(*this);
        registerEvent<qb::DownEvent>(*this);
        auto child = addRefActor<Slow>(&state);
        watch(child.id());
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (++state.ticks == 1) {
            state.slow->kill();
            denied    = 0;
            countdown = -1;
        } else if (state.ticks == 2) {
            countdown = 0;
            EXPECT_EQ(denied, 0);
            EXPECT_EQ(state.destroyed, 0);
            EXPECT_TRUE(state.suspended);
            if (state.suspended)
                state.suspended.resume();
        } else if (state.ticks == 6)
            kill();
    }
    void
    on(qb::DownEvent const &e) {
        EXPECT_EQ(e.reason, qb::DownReason::killed);
        ++state.down;
    }
    static void
    check(State const &s) {
        EXPECT_EQ(s.destroyed, 1);
        EXPECT_EQ(s.down, 1);
    }
};
TEST_F(AllocationRefusal, SuspendedKillWaitsForItsFrameWithoutAllocating) {
    drive<Reap>(0);
}

struct Begin : qb::Event {};
struct End : qb::Event {};

template <bool stash>
struct Activation : qb::Actor {
    State &state;
    explicit Activation(State *s)
        : state(*s) {}
    task<bool>
    onInit() override {
        registerEvent<Begin>(*this);
        registerEvent<End>(*this);
        state.ticks = stash ? 2 : 1;
        qb::ActorHandle<Child> child;
        if constexpr (!stash) {
            try {
                arm fail(state.nth);
                child = addRefActor<Child>(&state);
            } catch (std::bad_alloc const &) {
            }
            state.refused = denied != 0;
            if (child.valid()) {
                EXPECT_TRUE(state.suspended);
                EXPECT_EQ(qb::detail::activation_slots(), 1u);
            } else {
                EXPECT_TRUE(state.refused);
                EXPECT_FALSE(state.suspended);
                EXPECT_EQ(qb::detail::activation_slots(), 0u);
            }
        }
        if (!child.valid())
            child = addRefActor<Child>(&state);
        EXPECT_TRUE(child.valid());
        EXPECT_FALSE(child.ready());
        if (!state.suspended) {
            ADD_FAILURE() << "admitted child has no initializer";
            co_return false;
        }
        push<Held>(child.id(), &state.destroyed);
        if constexpr (stash) {
            push<Begin>(id());
            push<Held>(child.id(), &state.destroyed);
        }
        push<End>(id());
        co_return true;
    }
    void
    on(Begin const &) {
        denied    = 0;
        countdown = state.nth;
    }
    void
    on(End const &) {
        if constexpr (stash) {
            countdown = 0;
            if (state.ticks == 2)
                state.refused = denied != 0;
        }
        ASSERT_TRUE(state.suspended);
        state.suspended.resume();
        if (state.refused && stash && state.ticks == 2) {
            state.ticks = 1;
            auto next   = addRefActor<Child>(&state);
            push<Held>(next.id(), &state.destroyed);
            push<End>(id());
            return;
        }
        kill();
    }
    static void
    check(State const &s) {
        EXPECT_FALSE(s.suspended);
        EXPECT_EQ(s.overflow, stash && s.refused ? 1 : 0);
        EXPECT_EQ(s.failed, stash && s.refused ? 1 : 0);
        EXPECT_EQ(s.destroyed, stash ? (s.refused ? 3 : 2) : 1);
        EXPECT_EQ(s.delivered, stash && !s.refused ? 2 : 1);
    }
};

TEST_F(AllocationRefusal, FailedAdmissionLeavesNoFrame) {
    exercise<Activation<false>>();
}
TEST_F(AllocationRefusal, StashReportsEveryLostPayload) {
    exercise<Activation<true>>();
}

TEST_F(AllocationRefusal, AskGrowthPreservesLiveIdsAndSelfDelivery) {
    sweep([](int nth) {
        bool hit = false;
        // A thread that never asked: no directory yet, and no free list.
        std::thread worker([&] {
            std::array<qb::detail::ask_slot, 66> slots{};
            std::array<std::uint64_t, 66>        ids{};
            int                                  delivered = 0;
            for (std::size_t i = 0; i < slots.size(); ++i) {
                auto &slot   = slots[i];
                slot.owner   = qb::ActorId::from_parts(i == 64 ? 4096 : 1, i == 65 ? 1 : 0, 1);
                slot.self    = &delivered;
                slot.deliver = [](void *p, qb::Event &) noexcept {
                    ++*static_cast<int *>(p);
                };
            }
            std::size_t index        = 0;
            const auto  register_all = [&] {
                for (; index < slots.size(); ++index)
                    ids[index] = qb::detail::ask_take(slots[index].owner, &slots[index]);
                return qb::detail::ask_self_begin(ids[0], slots[0]);
            };
            bool ok = false;
            try {
                arm fail(nth);
                ok = register_all();
            } catch (std::bad_alloc const &) {
            }
            hit = denied != 0;
            EXPECT_EQ(ok, !hit);
            if (!ok) {
                if (index < slots.size()) {
                    EXPECT_EQ(slots[index].queue, nullptr);
                }
                ASSERT_NE(slots[0].deliver, nullptr);
                ASSERT_TRUE(register_all());
            }
            Message request, reply;
            EXPECT_FALSE(qb::detail::ask_deliver(ids[0], slots[0].owner, request));
            for (std::size_t i = 0; i < slots.size(); ++i) {
                EXPECT_TRUE(qb::detail::ask_deliver(ids[i], slots[i].owner, reply));
                qb::detail::ask_unregister(ids[i]);
            }
            EXPECT_EQ(delivered, static_cast<int>(slots.size()));
        });
        worker.join();
        return hit;
    });
}

struct SharedReply : qb::AskEvent {};

struct Gate : qb::Actor {
    task<bool>
    onInit() override {
        qb::detail::ask_slot slot{};
        int                  delivered = 0;
        slot.owner                     = id();
        slot.self                      = &delivered;
        slot.deliver                   = [](void *p, qb::Event &) noexcept {
            ++*static_cast<int *>(p);
        };
        auto reply           = build_event<SharedReply>(id());
        reply.correlation_id = qb::detail::ask_take(id(), &slot);
        EXPECT_FALSE(qb::detail::ask_try_deliver_reply(reply, qb::ActorId::ordinary(2, id().index(), 1)));
        EXPECT_TRUE(qb::detail::ask_try_deliver_reply(reply, id()));
        qb::detail::ask_unregister(reply.correlation_id);
        EXPECT_EQ(delivered, 1);
        kill();
        co_return true;
    }
};

TEST_F(AllocationRefusal, ReplyTypeIsSharedButTheSlotBelongsToItsOwner) {
    std::thread([] { qb::detail::ask_awaiter<SharedReply> ask(qb::ActorId::ordinary(1, 1, 1), 1s, {}); }).join();
    qb::Main main;
    main.addActor<Gate>(0);
    main.start();
    main.join();
    EXPECT_FALSE(main.hasError());
}

struct Expensive : qb::AskEvent {
    std::string text             = std::string(200, 'a');
    Expensive()                  = default;
    Expensive(Expensive const &) = default;
};

TEST_F(AllocationRefusal, ReplyFailureReachesTheAsker) {
    const auto                        owner = qb::ActorId::from_parts(1, 0, 1);
    qb::io::async::cancellation_token token;
    Expensive                         reply;
    sweep([&](int nth) {
        qb::detail::ask_awaiter<Expensive> waiter(owner, 1s, token);
        bool                               delivered;
        {
            arm fail(nth);
            delivered = qb::detail::ask_deliver(waiter.id, owner, reply);
        }
        const bool hit = denied != 0;
        EXPECT_TRUE(delivered);
        if (hit) {
            EXPECT_THROW((void) waiter.await_resume(), std::bad_alloc);
            qb::detail::ask_awaiter<Expensive> retry(owner, 1s, token);
            EXPECT_TRUE(qb::detail::ask_deliver(retry.id, owner, reply));
            EXPECT_EQ(retry.await_resume().text, reply.text);
        } else {
            EXPECT_EQ(waiter.await_resume().text, reply.text);
        }
        return hit;
    });
}

TEST_F(AllocationRefusal, DiscoveryNeverReturnsAPrefix) {
    const auto owner = qb::ActorId::from_parts(1, 0, 1);
    sweep([&](int nth) {
        auto                          st = std::make_shared<qb::detail::discovery_state>();
        const auto                    id = qb::detail::take_discovery(*st, owner);
        qb::detail::discovery_awaiter wait(st, 1s, id);
        qb::RequireEvent              reply(5);
        {
            arm fail(nth);
            for (int i = 0; i < 10; ++i)
                qb::detail::ask_deliver(id, owner, reply);
        }
        const bool hit = denied != 0;
        if (hit) {
            EXPECT_TRUE(wait.await_ready());
            EXPECT_THROW(wait.await_resume(), std::bad_alloc);
            auto                          retry = std::make_shared<qb::detail::discovery_state>();
            const auto                    next  = qb::detail::take_discovery(*retry, owner);
            qb::detail::discovery_awaiter again(retry, 1s, next);
            for (int i = 0; i < 10; ++i)
                qb::detail::ask_deliver(next, owner, reply);
            again.await_resume();
            EXPECT_EQ(retry->found.size(), 10u);
        } else {
            wait.await_resume();
            EXPECT_EQ(st->found.size(), 10u);
        }
        return hit;
    });
}

TEST_F(AllocationRefusal, StreamKeepsAcceptedChunksThenFails) {
    using Chunk = qb::StreamRequest<int>;
    using State = qb::detail::stream_state<Chunk>;
    using Next  = qb::detail::stream_next_awaiter<Chunk>;
    sweep([](int nth) {
        auto  st = std::make_shared<State>(20);
        Chunk item;
        {
            arm fail(nth);
            for (int i = 0; i < 18; ++i) {
                item.chunk = i;
                State::deliver_thunk(st.get(), item);
            }
        }
        const bool hit = denied != 0;
        int        n   = 0;
        while (!st->queue.empty()) {
            auto chunk = Next(st, 1s).await_resume();
            EXPECT_EQ(chunk->chunk, n++);
        }
        if (hit) {
            EXPECT_LT(n, 18);
            EXPECT_TRUE(Next(st, 1s).await_ready());
            EXPECT_THROW((void) Next(st, 1s).await_resume(), std::bad_alloc);
            auto retry = std::make_shared<State>(20);
            State::deliver_thunk(retry.get(), item);
            auto chunk = Next(retry, 1s).await_resume();
            EXPECT_EQ(chunk->chunk, 17);
        } else {
            EXPECT_EQ(n, 18);
        }
        return hit;
    });
}
} // namespace allocation_refusal_test
