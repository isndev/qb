/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

/**
 * @file io/unit/coroutine/spawn-refusal.cpp
 * @brief What `spawn(callable)` does with the memory it is refused, at each door of qb-io (Huly QB-1306).
 *
 * The callable is called in the call: refused an allocation anywhere, its own coroutine's frame included, `spawn()`
 * throws `std::bad_alloc` and everything is as it was -- the callable destroyed once, nothing queued, nothing counted.
 * Any other exception is the coroutine's, met in the loop, where the body starts as it always did, in spawn order. The
 * doors of qb-core (`Actor::spawn`, `spawn_detached`) are in core/system/engine/allocation-refusal.cpp.
 */

#include <array>
#include <chrono>
#include <coroutine>
#include <cstddef>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async/coroutine/scope.h>
#include <qb/io/async/coroutine/sync.h>
#include <qb/io/async/coroutine/utils.h>
#include "qb_test_global_allocation.h"

namespace spawn_refusal_test {

thread_local int nth;
thread_local int denied;

/// Refuses the one request it is told, from its construction to its end.
struct refusal {
    explicit refusal(int which) noexcept {
        nth    = which;
        denied = 0;
    }
    ~refusal() {
        nth = 0;
    }
};
} // namespace spawn_refusal_test

bool
qb::test::global_allocation::admit([[maybe_unused]] std::size_t size) noexcept {
    using namespace spawn_refusal_test;
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    if (size == sizeof(std::_Container_proxy))
        return true;
#endif
    if (!nth || --nth)
        return true;
    ++denied;
    return false;
}

namespace spawn_refusal_test {

using namespace qb::io::async;
using namespace std::chrono_literals;

/// Counts its live copies.
class held {
    int *_live;

public:
    explicit held(int &live) noexcept
        : _live(&live) {
        ++*_live;
    }
    held(held const &other) noexcept
        : held(*other._live) {}
    held &operator=(held const &) = delete;
    ~held() {
        --*_live;
    }
};

struct plain_door {
    static constexpr char const *name = "spawn(callable)";
    template <typename F>
    void
    operator()(F fn) {
        coro_scheduler().spawn(std::move(fn));
    }
};
struct named_door {
    static constexpr char const *name = "spawn(name, callable)";
    template <typename F>
    void
    operator()(F fn) {
        coro_scheduler().spawn("a name longer than the place a string keeps in itself", std::move(fn));
    }
};
struct scope_door {
    static constexpr char const *name = "scope.spawn(callable)";
    coroutine_scope              scope{coroutine_scope::cleanup_policy::join_all};
    template <typename F>
    void
    operator()(F fn) {
        scope.spawn(std::move(fn));
    }
};

template <typename Door>
class SpawnDoor : public ::testing::Test {
protected:
    void
    SetUp() override {
        if (!qb::test::global_allocation::replaced)
            GTEST_SKIP() << "the runtime owns the global allocation functions";
    }
};
struct door_name {
    template <typename Door>
    static std::string
    GetName(int) {
        return std::is_same_v<Door, plain_door> ? "Plain" : std::is_same_v<Door, named_door> ? "Named" : "Scope";
    }
};
using doors = ::testing::Types<plain_door, named_door, scope_door>;
TYPED_TEST_SUITE(SpawnDoor, doors, door_name);

task<void> QB_NOINLINE
count(int &ran, std::byte ballast = {}) {
    std::array<std::byte, 700> own{ballast}; // a frame of a size of its own: the pool has none
    ++ran;
    co_await sleep(0ms);
    ran += static_cast<int>(own[0]) + 1;
}

/// One fresh thread, so one fresh frame pool and one fresh scheduler, per refused request, until none is refused.
/// @p make gives the callable to spawn. Returns how many of the refusals came out of the call.
template <typename Door, typename Make>
int
refuse_each(Make make) {
    int  thrown  = 0;
    bool refused = true;
    for (int which = 1; refused && which < 64; ++which)
        std::thread([&] {
            SCOPED_TRACE(std::string(Door::name) + ", request " + std::to_string(which));
            int        live = 0, ran = 0;
            held       own{live};
            long const frames = detail::CoroutineFrameAllocator::live_frames;
            {
                Door door;
                bool threw = false;
                {
                    auto    callable = make(own, ran);
                    refusal one(which);
                    try {
                        door(std::move(callable));
                    } catch (std::bad_alloc const &) {
                        threw = true;
                    }
                }
                refused = denied != 0;
                EXPECT_EQ(ran, 0) << "a body starts in the loop";
                if (threw) {
                    ++thrown;
                    EXPECT_TRUE(refused);
                    EXPECT_EQ(live, 1) << "the callable goes with the refusal";
                    EXPECT_EQ(detail::CoroutineFrameAllocator::live_frames, frames) << "and what it made";
                    EXPECT_EQ(coro_scheduler().pending_count(), 0u);
                    EXPECT_EQ(coro_scheduler().active_count(), 0u);
                    EXPECT_FALSE(coro_scheduler().has_work());
                    if constexpr (std::is_same_v<Door, scope_door>) {
                        EXPECT_EQ(door.scope.active_count(), 0u);
                        EXPECT_EQ(door.scope.total_count(), 0u);
                    }
                    door(make(own, ran));
                }
                EXPECT_EQ(live, 2) << "the spawned one";
                while (coro_scheduler().has_ready())
                    coro_scheduler().run_ready();
                if constexpr (std::is_same_v<Door, scope_door>) {
                    EXPECT_EQ(door.scope.active_count(), 0u);
                    run_sync(door.scope.join_all());
                }
            }
            EXPECT_EQ(ran, 2);
            EXPECT_EQ(live, 1);
        }).join();
    EXPECT_FALSE(refused) << "no run without a refusal";
    return thrown;
}

TYPED_TEST(SpawnDoor, ACoroutineRefusedAnyAllocationIsNotSpawned) {
    const int thrown = refuse_each<TypeParam>([](held const &own, int &ran) {
        return [own = own, &ran]() -> task<void> {
            co_await count(ran);
        };
    });
    EXPECT_GE(thrown, 2) << "the frame that keeps the callable, and the callable's own";
}

TYPED_TEST(SpawnDoor, AnOrdinaryCallableRefusedAnyAllocationIsNotSpawned) {
    const int thrown = refuse_each<TypeParam>([](held const &own, int &ran) {
        return [own = own, &ran] {
            return count(ran);
        };
    });
    EXPECT_GE(thrown, 2);
}

/// The callable is called in the call, once; what it answers starts in the loop, in the order of the spawns.
TYPED_TEST(SpawnDoor, TheCallIsMadeInTheCallAndTheBodiesRunInTheLoopInOrder) {
    TypeParam        door;
    std::vector<int> calls, bodies;
    auto             body = [](std::vector<int> &out, int n) -> task<void> {
        out.push_back(n);
        co_return;
    };
    door([&] {
        calls.push_back(1);
        return body(bodies, 1);
    });
    coro_scheduler().spawn(body(bodies, 2));
    door([&bodies]() -> task<void> {
        bodies.push_back(3);
        co_return;
    });
    door([&] {
        calls.push_back(4);
        return body(bodies, 4);
    });
    EXPECT_EQ(calls, (std::vector{1, 4}));
    EXPECT_TRUE(bodies.empty());
    coro_scheduler().run_ready();
    EXPECT_EQ(calls, (std::vector{1, 4}));
    EXPECT_EQ(bodies, (std::vector{1, 2, 3, 4}));
    EXPECT_FALSE(coro_scheduler().has_work());
}

/// A `std::bad_alloc` the callable throws itself is a refusal like another. One its body throws is the coroutine's.
TYPED_TEST(SpawnDoor, ABadAllocOutOfTheCallableGoesToTheCaller) {
    TypeParam door;
    int       live = 0;
    EXPECT_THROW(door([own = held{live}]() -> task<void> { throw std::bad_alloc{}; }), std::bad_alloc);
    EXPECT_EQ(live, 0);
    EXPECT_FALSE(coro_scheduler().has_work());
}

/// Spawned and never run: what the callable made, and the callable, go with the scheduler that holds them.
TYPED_TEST(SpawnDoor, AnUnrunCoroutineGoesWithItsScheduler) {
    int live = 0, ran = 0;
    {
        TypeParam door;
        door([own = held{live}, &ran]() -> task<void> { co_await count(ran); });
        door([own = held{live}, &ran] { return count(ran); });
        EXPECT_EQ(live, 2);
        coro_scheduler().recycle();
        EXPECT_EQ(live, 0);
        EXPECT_EQ(coro_scheduler().pending_count(), 0u);
    }
    EXPECT_EQ(ran, 0);
}

/// What a callable throws, its memory apart, is its coroutine's: in the log where nobody waits for that one.
TYPED_TEST(SpawnDoor, AnotherExceptionOfTheCallableIsToldInTheLoop) {
    TypeParam door;
    int       live = 0;
    EXPECT_NO_THROW(door([own = held{live}]() -> task<void> { throw std::runtime_error("said by the callable"); }));
    EXPECT_EQ(live, 1);
    if constexpr (std::is_same_v<TypeParam, scope_door>) {
        EXPECT_THROW(run_sync(door.scope.join_all()), std::runtime_error);
    } else {
        testing::internal::CaptureStderr();
        coro_scheduler().run_ready();
        EXPECT_NE(testing::internal::GetCapturedStderr().find("said by the callable"), std::string::npos);
    }
    EXPECT_EQ(live, 0);
    EXPECT_FALSE(coro_scheduler().has_work());
}

// The callable is its coroutine's, called while its scheduler spawns it: a reset asked from there is refused, as it is from
// the body, and so is a recycle (Huly QB-1306).
TYPED_TEST(SpawnDoor, ACallableDoesNotResetTheSchedulerItIsSpawnedOn) {
    TypeParam door;
    int       ran = 0;
    coro_scheduler().spawn(count(ran));
    auto *const scheduler = &coro_scheduler();
    testing::internal::CaptureStderr();
    door([&ran] {
        listener::current.reset_coro_scheduler();
        return count(ran);
    });
    EXPECT_NE(testing::internal::GetCapturedStderr().find("IGNORED"), std::string::npos) << "the reset was served";
    ASSERT_EQ(&coro_scheduler(), scheduler);
    door([&ran] {
        listener::current.recycle_coro_scheduler();
        return count(ran);
    });
    EXPECT_EQ(coro_scheduler().pending_count(), 3u) << "what was spawned first is gone";
    while (coro_scheduler().has_work())
        listener::current.run(EVRUN_ONCE);
    EXPECT_EQ(ran, 6);
    listener::current.reset_coro_scheduler();
    EXPECT_FALSE(listener::current.has_coro_scheduler()) << "the call is over";
}

class SpawnRefusal : public ::testing::Test {};

/// Called with `call()`, it makes a task; the scheduler keeps it and calls it as an lvalue, which makes something else.
struct two_answers {
    int &ran;
    task<void>
    operator()() && {
        return {};
    }
    auto
    operator()() & {
        ++ran;
        return sleep(5ms);
    }
};
TEST_F(SpawnRefusal, WhatTheKeptCallableAnswersIsAwaited) {
    int       ran      = 0;
    const int awaiting = static_cast<int>(coro_scheduler().active_count());
    coro_scheduler().spawn(two_answers{ran});
    EXPECT_EQ(ran, 1);
    coro_scheduler().run_ready();
    EXPECT_EQ(static_cast<int>(coro_scheduler().active_count()), awaiting + 1) << "its answer, a timer, is not waited for";
    while (coro_scheduler().has_work())
        listener::current.run(EVRUN_ONCE);
}

// Refused its memory after it spawned in the scope itself, a callable takes its own task out, not the one it spawned.
TEST_F(SpawnRefusal, ACallableThatSpawnedFirstTakesItsOwnTaskOut) {
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    int             ran = 0;
    EXPECT_THROW(scope.spawn([&]() -> task<void> {
        scope.spawn([&ran] { return count(ran); });
        throw std::bad_alloc{};
    }),
                 std::bad_alloc);
    EXPECT_EQ(scope.active_count(), 1u);
    EXPECT_EQ(scope.total_count(), 1u);
    EXPECT_EQ(run_sync(scope.join_any()), 0u);
    EXPECT_EQ(ran, 2);
    scope.prune_completed();
    EXPECT_EQ(scope.total_count(), 0u);
}

// A callable may end the scope it is spawned in, and be refused its memory then.
TEST_F(SpawnRefusal, ACallableMayEndItsScope) {
    int  ran   = 0;
    auto scope = std::make_optional<coroutine_scope>(coroutine_scope::cleanup_policy::detach);
    EXPECT_THROW(scope->spawn([&]() -> task<void> {
        scope.reset();
        throw std::bad_alloc{};
    }),
                 std::bad_alloc);
    EXPECT_FALSE(coro_scheduler().has_work());
    scope.emplace(coroutine_scope::cleanup_policy::detach);
    scope->spawn([&] {
        scope.reset();
        return count(ran);
    });
    EXPECT_FALSE(scope);
    while (coro_scheduler().has_work())
        listener::current.run(EVRUN_ONCE);
    EXPECT_EQ(ran, 2);
}

// Refused its memory after it ran the loop, a callable takes the scope's last task out: whoever joins the scope is told,
// as by the end of a task (Huly QB-1306).
TEST_F(SpawnRefusal, ACallableRefusedAfterItRanTheLoopEndsTheJoinsOfItsScope) {
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    int             ran     = 0;
    bool            all     = false;
    std::size_t     any     = 7;
    bool            in_time = false;
    scope.spawn([&ran]() -> task<void> {
        ++ran;
        co_return;
    });
    const auto join = [&]() -> task<void> {
        co_await scope.join_all();
        all = true;
    };
    const auto join_in_time = [&]() -> task<void> {
        in_time = co_await scope.join_all_for(1h);
    };
    auto joins = join(), joins_in_time = join_in_time();
    joins.handle().resume();
    joins_in_time.handle().resume();
    EXPECT_THROW(scope.spawn([]() -> task<void> {
        coro_scheduler().run_ready(); // the other task ends here
        throw std::bad_alloc{};
    }),
                 std::bad_alloc);
    EXPECT_EQ(ran, 1);
    EXPECT_EQ(scope.active_count(), 0u);
    coro_scheduler().run_ready();
    EXPECT_TRUE(all) << "join_all() waits for a task that is not there";
    EXPECT_TRUE(in_time) << "join_all_for() too";

    // The only task there is: join_any() answers as in a scope without one.
    scope.prune_completed();
    ASSERT_EQ(scope.total_count(), 0u);
    const auto join_any = [&]() -> task<void> {
        any = co_await scope.join_any();
    };
    auto joins_any = join_any();
    EXPECT_THROW(scope.spawn([&]() -> task<void> {
        joins_any.handle().resume();
        throw std::bad_alloc{};
    }),
                 std::bad_alloc);
    EXPECT_EQ(any, 7u);
    coro_scheduler().run_ready();
    EXPECT_EQ(any, 0u) << "join_any() waits for a task that is not there";
}

// The other exceptions of a callable are its coroutine's: the call returns, the loop meets them.
TEST_F(SpawnRefusal, AnotherExceptionOfTheCallableIsTheTasksForJoinAll) {
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    int             live = 0;
    EXPECT_NO_THROW(scope.spawn([own = held{live}]() -> task<void> { throw std::runtime_error("said by the callable"); }));
    EXPECT_NO_THROW(scope.spawn([own = held{live}] {
        throw std::runtime_error("the second one");
        return task<void>{};
    }));
    EXPECT_EQ(scope.active_count(), 2u);
    try {
        run_sync(scope.join_all());
        FAIL() << "join_all() said nothing";
    } catch (std::runtime_error const &e) {
        EXPECT_STREQ(e.what(), "said by the callable");
    }
    EXPECT_EQ(live, 0);
}

TEST_F(SpawnRefusal, ABadAllocOfTheBodyIsTheTasksForJoinAll) {
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    EXPECT_NO_THROW(scope.spawn([]() -> task<void> {
        co_await sleep(0ms);
        throw std::bad_alloc{};
    }));
    EXPECT_THROW(run_sync(scope.join_all()), std::bad_alloc);
}

// A scope takes a callable that answers anything `co_await` takes: it is awaited in the loop, by the frame that has it.
TEST_F(SpawnRefusal, AnAnswerThatIsNoTaskIsAwaitedInTheLoop) {
    struct pinned {
        std::vector<int> &log;
        explicit pinned(std::vector<int> &out)
            : log(out) {}
        pinned(pinned const &)            = delete;
        pinned &operator=(pinned const &) = delete;
        bool
        await_ready() {
            log.push_back(2);
            return true;
        }
        void
        await_suspend(std::coroutine_handle<>) noexcept {}
        void
        await_resume() {
            log.push_back(3);
        }
    };
    coroutine_scope  scope{coroutine_scope::cleanup_policy::join_all};
    std::vector<int> log;
    scope.spawn([&log] {
        log.push_back(1);
        return pinned{log};
    });
    int  ran  = 0;
    auto kept = count(ran);
    scope.spawn([&kept]() -> task<void> & { return kept; }); // a task of the caller's: borrowed, not taken
    scope.spawn([] { return sleep(0ms); });
    scope.spawn([]() -> std::suspend_never const { return {}; });
    EXPECT_EQ(log, (std::vector{1}));
    run_sync(scope.join_all());
    EXPECT_EQ(log, (std::vector{1, 2, 3}));
    EXPECT_EQ(ran, 2);
    EXPECT_TRUE(kept.done());
}

// It may answer an rvalue reference, to a task or to anything else: borrowed too (Huly QB-1306).
TEST_F(SpawnRefusal, AnRvalueReferenceIsAnAnswerToo) {
    struct says {
        int &ran;
        bool
        await_ready() const noexcept {
            return true;
        }
        void
        await_suspend(std::coroutine_handle<>) const noexcept {}
        void
        await_resume() noexcept {
            ++ran;
        }
    };
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    int             ran = 0, said = 0;
    auto            kept = count(ran);
    says            one{said};
    scope.spawn([&kept]() -> task<void> && { return std::move(kept); });
    scope.spawn([&one]() -> says && { return std::move(one); });
    scope.spawn([&one]() -> says && {
        if (one.ran == 0)
            throw std::runtime_error("said by the callable");
        return std::move(one);
    });
    EXPECT_EQ(ran + said, 0);
    EXPECT_THROW(run_sync(scope.join_all()), std::runtime_error);
    EXPECT_EQ(ran, 2);
    EXPECT_EQ(said, 1);
}

// What such a callable throws follows the same rule: refused its memory, its caller is told; the rest is the task's.
TEST_F(SpawnRefusal, ACallableThatAnswersNoTaskThrowsAsAnother) {
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    const auto      throws = [](auto thrown) {
        return [thrown] {
            throw thrown;
            return sleep(0ms);
        };
    };
    EXPECT_THROW(scope.spawn(throws(std::bad_alloc{})), std::bad_alloc);
    EXPECT_EQ(scope.total_count(), 0u);
    EXPECT_NO_THROW(scope.spawn(throws(std::runtime_error("said by the callable"))));
    EXPECT_EQ(scope.active_count(), 1u);
    EXPECT_THROW(run_sync(scope.join_all()), std::runtime_error);
}

// An empty task, or one that has already run, is an answer like another: told in the loop as `co_await` tells it.
TEST_F(SpawnRefusal, AnEmptyTaskAndAFinishedOneAreToldInTheLoop) {
    coroutine_scope scope{coroutine_scope::cleanup_policy::join_all};
    int             ran = 0;
    scope.spawn([&ran] {
        auto once = [](int &n) -> task<void> {
            ++n;
            co_return;
        }(ran);
        once.handle().resume();
        return once;
    });
    EXPECT_EQ(ran, 1);
    run_sync(scope.join_all());
    EXPECT_EQ(ran, 1);
    scope.spawn([] { return task<void>{}; });
    EXPECT_THROW(run_sync(scope.join_all()), std::logic_error);
}

// What spawns inside qb-io gives the hand back too: run_sync() throws what it was refused, and the next one runs.
TEST_F(SpawnRefusal, RunSyncRefusedAnyAllocationThrowsAndCanBeCalledAgain) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "the runtime owns the global allocation functions";
    int  thrown  = 0;
    bool refused = true;
    for (int which = 1; refused && which < 64; ++which)
        std::thread([&] {
            SCOPED_TRACE(which);
            (void) qb::io::async::listener::current.loop(); // the loop exists: what is refused below is the call's
            (void) coro_scheduler();
            auto answer = [](int n) -> task<int> {
                co_await sleep(0ms);
                co_return n + 1;
            };
            int got = 0;
            try {
                refusal one(which);
                got = run_sync(answer(41));
            } catch (std::bad_alloc const &) {
                ++thrown;
            }
            refused = denied != 0;
            EXPECT_TRUE(got == 42 || refused);
            EXPECT_FALSE(coro_scheduler().has_work());
            EXPECT_EQ(run_sync(answer(1)), 2);
        }).join();
    EXPECT_FALSE(refused);
    EXPECT_GE(thrown, 2);
}

} // namespace spawn_refusal_test
