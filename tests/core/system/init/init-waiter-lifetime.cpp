/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/init/init-waiter-lifetime.cpp
 * @brief A wait on an actor's activation that ends while the core ends that activation (Huly QB-1284).
 *
 * `ActorHandle::ready_async()` links a node that lives in the waiting coroutine's frame on the activation it waits for.
 * The core ends an activation in steps that run the program's code -- the destructor of what `onInit()` threw, the
 * dead-letter hook, the payloads of the events held for the actor, the hooks of its scope, its destructor, the handlers
 * the held events are replayed to -- and any of them may destroy a waiting frame: a `cancellable()` wait ends with its
 * scope, a frame an object owns dies with it. A frame that dies there leaves nothing behind in the core:
 *
 *   - `...WhileItsActor...` and `...WhileTheCore...` -- three waits on one actor, one of which leaves in the named
 *     step, whichever of the three it is. The node is linked and unlinked by the two calls the awaiter makes, in memory
 *     the case keeps and gives another use at once: the core never calls through it nor writes to it, and each of the
 *     other two is answered once, with what the actor did -- or, the core torn down, by nothing, unlinked;
 *   - `TheOtherWaits...` -- the real awaiter: an actor waits for its own activation through a cancellable wait, which
 *     ends inside the step, and another actor's wait is told all the same;
 *   - `AWaitBegunAsAnotherEnds...` -- the frame of a wait that ends in the step is the memory of the next one, on
 *     another actor: the second is answered by its own actor.
 *
 * tier=system. The steps are ordered by the core's passes and by gates, never by a time. In an AddressSanitizer build the
 * test runs with every coroutine frame given back to the allocator (tests/core/shared/UnpooledFrames.cpp), so that a use
 * of a dead one is a report; the assertions hold with the frames pooled too, and fail there on a core that keeps the node.
 */

#include <array>
#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>
#include <qb/patterns.h>

using namespace std::chrono_literals;

namespace init_waiter_lifetime_test {

/// The step of an activation's end in which one of the three waits leaves.
enum class Step {
    dead_letter,       ///< the init returned false: the hook is told of an event held
    payload,           ///< the same: the payload of an event held is destroyed
    scope_hook,        ///< the same: the actor's scope is cancelled
    actor_destructor,  ///< the same: the actor is destroyed
    exception,         ///< the init threw: what it threw is destroyed, with the init's frame
    exception_in_reap, ///< the same, the core removing the actor, killed as its init ended, before its next pump
    replay,            ///< the init returned true: an event held is replayed
    replay_throws,     ///< the same, its handler throwing: the payload of the next one held is destroyed
    teardown           ///< the core is torn down, the init suspended: the payload of an event held is destroyed
};

/// A wait as the awaiter makes one -- its node, what fires it -- in memory the case owns.
struct Wait {
    qb::detail::activation_waiter node{};
    int                           answers = 0;
    bool                          answer  = false;
    static void
    answered(void *self, bool const ok) noexcept {
        auto *const wait = static_cast<Wait *>(self);
        ++wait->answers;
        wait->answer = ok;
    }
};

/// One run, on core 0's thread (`start(false)`: the test's).
struct Run {
    Step                       step;
    std::size_t                leaving; ///< which of the waits leaves
    std::array<Wait, 3>        waits{};
    qb::ActorId                target{};
    bool                       left    = false;
    int                        reached = 0; ///< calls through the memory the wait that left gave back
    qb::io::async::async_event gate{};
};
Run *g_run = nullptr;

void
reached(void *, bool) noexcept {
    ++g_run->reached;
}

/// What the awaiter does as its frame dies, and what becomes of the memory: something else is in it at once.
void
leave() noexcept {
    if (g_run == nullptr || g_run->left)
        return;
    g_run->left = true;
    auto &node  = g_run->waits[g_run->leaving].node;
    qb::detail::activation_unwait(g_run->target, node);
    node.fire = &reached;
    node.ctx  = g_run;
}

/// Owns the frame of the wait that leaves: `leave()` runs as the last copy dies.
[[nodiscard]] std::shared_ptr<void>
owner_of_the_wait() {
    return {nullptr, [](void *) { leave(); }};
}

struct Held : qb::Event { // held for the actor while its init runs
    std::shared_ptr<void> owned;
    bool                  throws;
    explicit Held(std::shared_ptr<void> what = {}, bool const throwing = false)
        : owned(std::move(what))
        , throws(throwing) {}
};
struct Question : qb::AskEvent {};
struct Thrown { // by the init
    std::shared_ptr<void> owned;
};

class Target final : public qb::Actor { // the actor waited for
    const qb::ActorId _parent;

public:
    explicit Target(qb::ActorId const parent)
        : _parent(parent) {}
    ~Target() override {
        if (g_run->step == Step::actor_destructor)
            leave();
    }
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Held>(*this);
        if (g_run->step == Step::scope_hook)
            context().token().on_cancel([] { leave(); });
        if (g_run->step == Step::exception_in_reap) {
            // The answer is delivered in the pass that receives it, right before the kill sent after it.
            (void) co_await qb::ask(context(), _parent, Question{}, 30s);
            throw Thrown{owner_of_the_wait()};
        }
        co_await g_run->gate.wait();
        if (g_run->step == Step::exception)
            throw Thrown{owner_of_the_wait()};
        co_return g_run->step == Step::replay || g_run->step == Step::replay_throws;
    }
    void
    on(Held const &event) {
        if (event.throws)
            throw std::runtime_error("the core ends here, replaying what it held");
        if (g_run->step == Step::replay)
            leave();
    }
};

class Parent final
    : public qb::Actor
    , public qb::ICallback {
    int _ticks = 0;

    void
    begin() {
        const auto target = addRefActor<Target>(id());
        g_run->target     = target.id();
        for (auto &wait : g_run->waits)
            EXPECT_EQ(qb::detail::activation_wait(target.id(), wait.node, &Wait::answered, &wait), qb::detail::activation_state::activating);
        switch (g_run->step) {
            case Step::payload:
            case Step::teardown:
                push<Held>(target.id(), owner_of_the_wait());
                break;
            case Step::replay_throws:
                push<Held>(target.id(), std::shared_ptr<void>{}, true);
                push<Held>(target.id(), owner_of_the_wait());
                break;
            default:
                push<Held>(target.id());
        }
    }

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Question>(*this);
        registerCallback(*this);
        co_return true;
    }
    void
    on(Question &question) {
        reply(question);
        push<qb::KillEvent>(g_run->target);
    }
    void
    on(qb::LoopEvent const &) final {
        ++_ticks;
        if (_ticks == 1) {
            begin();
        } else if (_ticks == 2) { // what `begin()` pushed is held: this pass received it
            if (g_run->step == Step::teardown)
                throw std::runtime_error("the core ends here, the init suspended");
            g_run->gate.set();
        } else if (_ticks == 16) { // the activation ended on the pass after the gate
            if (is_actor_alive(g_run->target))
                push<qb::KillEvent>(g_run->target);
            kill();
        }
    }
};

/// One run a wait: each of the three leaves in turn. @p answer is what the others are told; none: the core's teardown
/// tells nothing.
void
check(Step const step, std::optional<bool> const answer) {
    for (std::size_t leaving = 0; leaving < 3; ++leaving) {
        SCOPED_TRACE("the wait that leaves: " + std::to_string(leaving));
        Run run{.step = step, .leaving = leaving};
        g_run = &run;
        {
            qb::Main main;
            main.core(0).setDeadLetterHandler([](qb::DeadLetter const &letter) {
                if (g_run->step == Step::dead_letter && letter.reason == qb::DeadLetterReason::init_failed)
                    leave();
            });
            main.addActor<Parent>(0);
            main.start(false);
            main.join();
            EXPECT_EQ(main.hasError(), step == Step::replay_throws || step == Step::teardown);
        }
        g_run = nullptr;
        EXPECT_TRUE(run.left) << "the step was not reached";
        EXPECT_EQ(run.reached, 0) << "the core called through the memory of a wait that had left";
        for (std::size_t k = 0; k < 3; ++k) {
            SCOPED_TRACE("the wait " + std::to_string(k));
            auto const &wait = run.waits[k];
            if (k == leaving) {
                EXPECT_EQ(wait.answers, 0) << "a wait that had left was answered";
                EXPECT_TRUE(wait.node.next == nullptr && wait.node.fire == &reached && wait.node.ctx == &run)
                    << "the core wrote to the memory of a wait that had left";
                continue;
            }
            EXPECT_FALSE(wait.node.linked()) << "the core is gone, and the wait still says it is linked";
            EXPECT_EQ(wait.answers, answer.has_value() ? 1 : 0);
            if (answer.has_value() && wait.answers != 0) {
                EXPECT_EQ(wait.answer, *answer) << "answered with what the actor did not do";
            }
        }
    }
}

TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorsFailedInitIsReported) {
    check(Step::dead_letter, false);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorsHeldEventsAreDropped) {
    check(Step::payload, false);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorsScopeIsCancelled) {
    check(Step::scope_hook, false);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorIsDestroyed) {
    check(Step::actor_destructor, false);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorsExceptionIsDestroyed) {
    check(Step::exception, false);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileTheCoreRemovesItsActorBeforeItsNextPump) {
    check(Step::exception_in_reap, false);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorIsReplayedItsHeldEvents) {
    check(Step::replay, true);
}
TEST(InitWaiterLifetime, AWaitLeavesWhileItsActorsReplayThrows) {
    check(Step::replay_throws, true); // the actor is active: its init returned true
}
TEST(InitWaiterLifetime, AWaitLeavesWhileTheCoreIsTornDown) {
    check(Step::teardown, std::nullopt);
}

// ---------------------------------------------------------------------------------------------
// The awaiter itself. An actor waits for its own activation -- work that begins once it is active -- in a wait that is
// cancelled inside the step: with the actor's scope when its init fails, by the handler of an event held when it
// succeeds. Its frame dies there and then. Another actor waits for the same activation, from before.
// ---------------------------------------------------------------------------------------------
struct Halt : qb::Event {};

struct Waits { // core 0's thread
    bool                                             healthy   = false;
    bool                                             own_ended = false; ///< the actor's own wait was cancelled
    int                                              answers   = 0;     ///< the other actor's wait
    bool                                             answer    = false;
    std::optional<qb::io::async::cancellation_token> stop{}; ///< what the held event cancels
    qb::io::async::async_event                       begin_own{};
    qb::io::async::async_event                       end_init{};
};
Waits *g_waits = nullptr;

class Worker final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Halt>(*this);
        co_await g_waits->begin_own.wait();
        spawn([me = qb::ActorHandle<Worker>(this)](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            try {
                (void) co_await qb::io::async::make_cancellable(me.ready_async(ctx, 30s), g_waits->healthy ? *g_waits->stop : ctx.token());
            } catch (qb::io::async::cancelled_error const &) {
                g_waits->own_ended = true;
            }
        });
        co_await g_waits->end_init.wait();
        co_return g_waits->healthy;
    }
    void
    on(Halt const &) {
        g_waits->stop->cancel(); // told, while it was starting, not to begin that work
    }
};

class Other final
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorHandle<Worker> _worker;
    int                     _step = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) final {
        const auto waiting = _worker.valid() ? qb::detail::activation_waiters(_worker.id()) : 0;
        if (_step == 0) {
            _worker = addRefActor<Worker>();
            push<Halt>(_worker.id());
            spawn([worker = _worker](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
                try {
                    const bool ok = co_await worker.ready_async(ctx, 30s);
                    ++g_waits->answers;
                    g_waits->answer = ok;
                } catch (qb::io::async::cancelled_error const &) {
                }
            });
            _step = 1;
        } else if (_step == 1) {
            if (waiting != 1)
                return;
            g_waits->begin_own.set(); // the worker's own wait after this actor's
            _step = 2;
        } else if (_step == 2) {
            if (waiting != 2)
                return;
            g_waits->end_init.set();
            _step = 3;
        } else if (++_step == 32) { // passes, the activation ended on the first of them
            if (auto *const worker = _worker.get())
                worker->kill();
            kill();
        }
    }
};

void
check_the_other_wait(bool const healthy) {
    Waits waits{.healthy = healthy};
    waits.stop.emplace();
    g_waits = &waits;
    qb::Main main;
    main.addActor<Other>(0);
    main.start(false);
    main.join();
    g_waits = nullptr;
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(waits.own_ended) << "the wait that ends in the step did not";
    EXPECT_EQ(waits.answers, 1) << "a wait behind the one that ended was never told";
    EXPECT_EQ(waits.answer, healthy);
}

TEST(InitWaiterLifetime, TheOtherWaitsAreToldWhenAFailedActorCancelsItsOwn) {
    check_the_other_wait(false);
}
TEST(InitWaiterLifetime, TheOtherWaitsAreToldWhenAHeldEventCancelsOne) {
    check_the_other_wait(true);
}

// ---------------------------------------------------------------------------------------------
// A parent owns the frame of its wait. The actor waited for fails; its destructor tells the parent, which drops that
// wait and begins another, on an actor whose init is in flight. The frame pool gives the second wait the memory of the
// first. The second is answered once, by its own actor: true, once that one's init returned.
// ---------------------------------------------------------------------------------------------
class Failover;
struct Failovers { // core 0's thread
    Failover                  *parent  = nullptr;
    int                        answers = 0; ///< the wait on the second actor
    bool                       answer  = false;
    bool                       healthy = false; ///< the second actor's init returned
    bool                       early   = false; ///< answered before that
    qb::io::async::async_event fail{};
    qb::io::async::async_event succeed{};
};
Failovers *g_failovers = nullptr;

class Failing final : public qb::Actor {
public:
    ~Failing() override;
    qb::io::async::task<bool>
    onInit() override {
        co_await g_failovers->fail.wait();
        co_return false;
    }
};

class Healthy final : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        co_await g_failovers->succeed.wait();
        g_failovers->healthy = true;
        co_return true;
    }
};

class Failover final
    : public qb::Actor
    , public qb::ICallback {
    qb::io::async::task<void> _wait; ///< the wait in flight, started by hand
    qb::ActorHandle<Healthy>  _second;
    int                       _ticks = 0;

    template <class Handle>
    static qb::io::async::task<void>
    wait_for(Handle const actor, qb::ScopedCoroContext ctx, bool const second) {
        const bool ok = co_await actor.ready_async(ctx, 30s);
        if (second) {
            ++g_failovers->answers;
            g_failovers->answer = ok;
            g_failovers->early  = !g_failovers->healthy;
        }
    }

public:
    qb::io::async::task<bool>
    onInit() override {
        g_failovers->parent = this;
        registerCallback(*this);
        co_return true;
    }
    void
    the_first_died() {
        _second   = addRefActor<Healthy>();
        auto next = wait_for(_second, context(), true);
        _wait     = {};              // the wait on the first actor, dropped: its frames die here
        _wait     = std::move(next); // the wait on the second
        _wait.handle().resume();
    }
    void
    on(qb::LoopEvent const &) final {
        switch (++_ticks) {
            case 1:
                _wait = wait_for(addRefActor<Failing>(), context(), false);
                _wait.handle().resume();
                break;
            case 2:
                g_failovers->fail.set(); // the first fails on the next pass
                break;
            case 16:
                g_failovers->succeed.set(); // the second activates on the next one
                break;
            case 32:
                g_failovers->parent = nullptr;
                _wait               = {};
                if (auto *const second = _second.get())
                    second->kill();
                kill();
                break;
            default:
                break;
        }
    }
};

Failing::~Failing() {
    if (g_failovers->parent != nullptr)
        g_failovers->parent->the_first_died();
}

TEST(InitWaiterLifetime, AWaitBegunAsAnotherEndsIsAnsweredByItsOwnActor) {
    Failovers failovers;
    g_failovers = &failovers;
    qb::Main main;
    main.addActor<Failover>(0);
    main.start(false);
    main.join();
    g_failovers = nullptr;
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(failovers.healthy) << "the second actor's init returned true";
    EXPECT_EQ(failovers.answers, 1);
    EXPECT_FALSE(failovers.early) << "the wait on the second actor was answered before that actor's init returned";
    EXPECT_TRUE(failovers.answer) << "the wait on the second actor was answered with what the first one did";
}

} // namespace init_waiter_lifetime_test
