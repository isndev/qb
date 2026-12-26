/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 * Licensed under the Apache License, Version 2.0 (the "License").
 */

/**
 * @file io/unit/coroutine/wait-refusal.cpp
 * @brief A wait whose start is refused an allocation has not begun (Huly QB-1306).
 *
 * The awaiter is kept in a local, so it outlives the `std::bad_alloc` that its `co_await` threw. What it had begun is
 * undone: no branch runs, no list and no queue holds the coroutine, whose next wait ends for its own reason only, and
 * the same awaiter, awaited again, waits as if for the first time. Each allocation is refused in turn, to a `task` and to
 * a coroutine of the program's own type, which also asks for the place of its wake.
 */

#include <chrono>
#include <coroutine>
#include <cstddef>
#include <new>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <qb/io/async/coroutine.h>
#include "qb_test_global_allocation.h"
#include "qb_test_own_coroutine.h"

namespace wait_refusal_test {
thread_local int nth;
thread_local int denied;
} // namespace wait_refusal_test

bool
qb::test::global_allocation::admit([[maybe_unused]] std::size_t size) noexcept {
    using namespace wait_refusal_test;
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    if (size == sizeof(std::_Container_proxy))
        return true;
#endif
    if (!nth || --nth)
        return true;
    ++denied;
    return false;
}

namespace wait_refusal_test {

using namespace qb::io::async;
using namespace std::chrono_literals;
using qb::test::own_coroutine;

/// Something a wait runs: it says that it did.
task<int>
runs(int &ran) {
    ++ran;
    co_await sleep(0ms);
    co_return ran;
}
task<void>
runs_void(int &ran) {
    ++ran;
    co_await sleep(0ms);
}
std::vector<task<int>>
two(int &ran) {
    std::vector<task<int>> tasks;
    tasks.push_back(runs(ran));
    tasks.push_back(runs(ran));
    return tasks;
}

// The waits: `make()` gives the awaitable, `end()` lets it end where it does not by itself, `ran` counts the tasks it ran.
// `kept()`, where what is waited for has one owner: a wait that did not begin gives nothing back, one that ended keeps it.
struct all_of_two {
    static constexpr int runs_in_all = 2;
    int                  ran         = 0;
    auto
    make() {
        return when_all(runs(ran), runs_void(ran));
    }
    void
    end() {}
};
struct all_of_a_vector : all_of_two {
    auto
    make() {
        return when_all(two(ran));
    }
};
struct any_of_two {
    static constexpr int runs_in_all = 2;
    int                  ran         = 0;
    auto
    make() {
        return when_any(runs(ran), runs(ran));
    }
    void
    end() {}
};
struct any_of_a_vector : any_of_two {
    auto
    make() {
        return when_any(two(ran));
    }
};
struct timed {
    static constexpr int runs_in_all = 1;
    int                  ran         = 0;
    auto
    make() {
        return coro_with_timeout(runs(ran), 1h);
    }
    void
    end() {}
};
struct timed_void : timed {
    auto
    make() {
        return coro_with_timeout(runs_void(ran), 1h);
    }
};
struct cancellable : timed {
    cancellation_token token;
    auto
    make() {
        return make_cancellable(runs(ran), token);
    }
};
struct cancellable_void : cancellable {
    auto
    make() {
        return make_cancellable(runs_void(ran), token);
    }
};

/// The operation kept in a local, not its awaiter: each `co_await` makes one of its own, which ends with the refusal.
struct cancellable_kept : cancellable {
    static constexpr bool awaited_itself = true;
};
struct cancellable_void_kept : cancellable_void {
    static constexpr bool awaited_itself = true;
};

struct runs_nothing {
    static constexpr int runs_in_all = 0;
    int                  ran         = 0;
};
struct received : runs_nothing {
    static constexpr bool asks_nothing = true; // the place its value may come back to is the channel's own first one
    channel<int>          values{1};
    auto
    make() {
        return values.recv();
    }
    void
    end() {
        EXPECT_TRUE(values.try_send(7));
    }
};
/// The same with that place taken: another wait of the channel has it, and this one asks for its own.
struct received_behind_another : received {
    static constexpr bool      asks_nothing = false;
    channel<int>::recv_awaiter holder{values, 9};
};
struct sent : runs_nothing {
    static constexpr bool asks_nothing = true; // its place in the channel's list is in the awaiter
    channel<int>          values{1};
    sent() {
        EXPECT_TRUE(values.try_send(7));
    }
    auto
    make() {
        return values.send(8);
    }
    void
    end() {
        EXPECT_EQ(values.try_recv(), 7);
    }
};
// The timed waits of a channel are tasks: refused, one has ended, and the call is made again.
struct received_in_time : received {
    static constexpr bool asks_nothing = false;
    auto
    make() {
        return values.recv_for(1h);
    }
};
struct sent_in_time : sent {
    static constexpr bool asks_nothing = false;
    auto
    make() {
        return values.send_for(8, 1h);
    }
};
struct selected : runs_nothing {
    static constexpr bool asks_nothing = true; // its places in the channels' lists are in the awaiter
    channel<int>          first{1}, second{1};
    auto
    make() {
        return select(first, second);
    }
    void
    end() {
        EXPECT_TRUE(second.try_send(7));
    }
};
struct selected_vector : selected {
    static constexpr bool asks_nothing = false;
    auto
    make() {
        return select(std::vector<channel<int> *>{&first, &second});
    }
};
struct permit : runs_nothing {
    semaphore one{1};
    permit() {
        EXPECT_TRUE(one.try_acquire());
    }
    auto
    make() {
        return one.acquire();
    }
    void
    end() {
        one.release();
    }
};
struct permit_or_cancel : permit {
    cancellation_token token;
    auto
    make() {
        return one.acquire(token);
    }
};
struct locked : runs_nothing {
    async_mutex mutex;
    locked() {
        EXPECT_TRUE(mutex.try_lock());
    }
    auto
    make() {
        return mutex.lock();
    }
    void
    end() {
        mutex.unlock();
    }
    void
    kept() const {
        EXPECT_TRUE(mutex.is_locked()) << "its holder has not unlocked it";
    }
};
struct locked_for_reading : runs_nothing {
    async_rw_lock lock;
    locked_for_reading() {
        EXPECT_TRUE(lock.lock_write().await_ready());
    }
    auto
    make() {
        return lock.lock_read();
    }
    void
    end() {
        lock.unlock_write();
    }
    void
    kept() {
        auto writer = lock.lock_write();
        EXPECT_FALSE(writer.await_ready()) << "its holder has not unlocked it";
    }
};
struct locked_for_writing : locked_for_reading {
    auto
    make() {
        return lock.lock_write();
    }
    void
    kept() {
        auto reader = lock.lock_read();
        EXPECT_FALSE(reader.await_ready()) << "its writer has not unlocked it";
    }
};
/// A reader holds the lock and a writer waits for it, so that one more reader waits behind that writer.
struct locked_behind_a_writer : runs_nothing {
    async_rw_lock lock;
    int           written = 0;
    bool          over    = false;

    static task<void>
    writes(async_rw_lock &lock, int &written) {
        co_await lock.lock_write();
        ++written;
        lock.unlock_write();
    }
    locked_behind_a_writer() {
        EXPECT_TRUE(lock.lock_read().await_ready());
        coro_scheduler().spawn(writes(lock, written));
        coro_scheduler().run_ready();
    }
    auto
    make() {
        return lock.lock_read();
    }
    void
    end() {
        over = true;
        lock.unlock_read();
    }
    void
    kept() {
        EXPECT_EQ(written, over ? 1 : 0) << "a writer beside a reader";
        auto writer = lock.lock_write();
        EXPECT_FALSE(writer.await_ready()) << "its reader has not unlocked it";
    }
};
struct signaled : runs_nothing {
    async_event event;
    auto
    make() {
        return event.wait();
    }
    void
    end() {
        event.set();
    }
};
/// Every `set()` ends one wait: none is left over.
struct signaled_once : runs_nothing {
    async_event event{true};
    auto
    make() {
        return event.wait();
    }
    void
    end() {
        event.set();
    }
    void
    kept() const {
        EXPECT_FALSE(event.is_set()) << "a signal nobody gave";
    }
};
struct counted_down : runs_nothing {
    async_latch counter{1};
    auto
    make() {
        return counter.wait();
    }
    void
    end() {
        counter.count_down();
    }
};
struct met : runs_nothing {
    barrier both{2};
    auto
    make() {
        return both.arrive_and_wait();
    }
    void
    end() {
        coro_scheduler().spawn([](barrier &there) -> task<void> {
            co_await there.arrive_and_wait();
        }(both));
    }
};
struct shared : runs_nothing {
    async_event      event;
    shared_task<int> result = make_shared_task(answers(event));

    static task<int>
    answers(async_event &when) {
        co_await when.wait();
        co_return 1;
    }
    static task<void>
    waits(shared_task<int> task) {
        co_await task;
    }
    shared() { // the four waiters whose places a shared_task keeps ready: the one refused comes after them
        for (int i = 0; i < 4; ++i)
            coro_scheduler().spawn(waits(result));
        while (coro_scheduler().has_ready())
            coro_scheduler().run_ready();
    }
    auto &
    make() {
        return result;
    }
    void
    end() {
        event.set();
    }
};

struct seen {
    int  begun   = 0;
    bool refused = false;
    bool ended   = false;
};

template <typename Wait, typename Awaitable>
decltype(auto)
awaiter_of(Awaitable &awaitable) {
    if constexpr (!requires { Wait::awaited_itself; } && requires { awaitable.operator co_await(); })
        return awaitable.operator co_await();
    else
        return (awaitable);
}

template <typename Wait>
void
kept(Wait &wait) {
    if constexpr (requires { wait.kept(); })
        wait.kept();
}

/// Waits once, again where the first was refused; between the two, for the test alone to resume it.
template <typename Coroutine, typename Wait>
Coroutine
keeps(Wait &wait, seen &saw) {
    auto &&awaitable = wait.make();
    auto &&awaiter   = awaiter_of<Wait>(awaitable);
    co_await std::suspend_always{};
    try {
        ++saw.begun;
        static_cast<void>(co_await awaiter);
    } catch (std::bad_alloc const &) {
        saw.refused = true;
    }
    if (saw.refused) {
        co_await std::suspend_always{};
        ++saw.begun;
        static_cast<void>(co_await awaiter);
    }
    saw.ended = true;
}

inline std::coroutine_handle<>
handle_of(task<void> const &coroutine) {
    return coroutine.handle();
}
inline std::coroutine_handle<>
handle_of(own_coroutine const &coroutine) {
    return coroutine.handle;
}
inline void
destroy(task<void> &coroutine) {
    coroutine = task<void>{};
}
inline void
destroy(own_coroutine &coroutine) {
    coroutine.end();
}

/// Waits once; refused, queues itself and leaves the awaiter behind: that wake is its own.
template <typename Coroutine, typename Wait>
Coroutine
gives_up(Wait &wait, seen &saw) {
    {
        auto &&awaitable = wait.make();
        auto &&awaiter   = awaiter_of<Wait>(awaitable);
        co_await std::suspend_always{};
        try {
            ++saw.begun;
            static_cast<void>(co_await awaiter);
        } catch (std::bad_alloc const &) {
            saw.refused = true;
        }
        if (saw.refused)
            schedule_via_current(co_await qb::test::own_handle{});
    }
    if (saw.refused)
        co_await std::suspend_always{};
    saw.ended = true;
}

/// All that can go on without the test resuming the coroutine.
inline void
settle() {
    while (coro_scheduler().has_ready())
        coro_scheduler().run_ready();
}

/// @p drive(which, thrown) on a fresh thread, so with a fresh frame pool and a fresh scheduler, per request refused, until
/// none is. How many of them came out of the wait.
template <typename Drive>
int
refuse_each(Drive drive) {
    int  thrown  = 0;
    bool refused = true;
    for (int which = 1; refused && which < 64; ++which)
        std::thread([&] {
            SCOPED_TRACE("request " + std::to_string(which));
            refused = drive(which, thrown);
            settle();
        }).join();
    EXPECT_FALSE(refused) << "no run without a refusal";
    EXPECT_EQ(own_coroutine::resumed_after_end, 0);
    own_coroutine::forget_frames();
    return thrown;
}

/// The coroutine goes as far as its wait, then into it, request number @p which refused there. Whether one was.
inline bool
refuse(std::coroutine_handle<> coroutine, int which) {
    coroutine.resume();
    denied = 0;
    nth    = which;
    coroutine.resume();
    nth = 0;
    return denied != 0;
}

template <typename Coroutine, typename Wait>
int
awaited_again() {
    return refuse_each([](int which, int &thrown) {
        Wait       wait;
        seen       saw;
        Coroutine  coroutine = keeps<Coroutine>(wait, saw);
        bool const refused   = refuse(handle_of(coroutine), which);
        EXPECT_EQ(saw.begun, 1);
        EXPECT_EQ(wait.ran, 0) << "the loop starts what a wait runs";
        if (saw.refused) {
            ++thrown;
            EXPECT_FALSE(coro_scheduler().has_ready()) << "what the wait had spawned is taken back";
            wait.end();
            settle();
            EXPECT_EQ(wait.ran, 0);
            EXPECT_EQ(saw.begun, 1) << "resumed by a wait it no longer makes";
            handle_of(coroutine).resume();
        } else
            wait.end();
        // A wait that never ends fails the case: a timer of an hour keeps the loop at work whatever happens.
        for (auto const late = std::chrono::steady_clock::now() + 5s; !saw.ended && std::chrono::steady_clock::now() < late;)
            listener::current.run_once_for(10ms);
        settle();
        EXPECT_TRUE(saw.ended);
        EXPECT_EQ(wait.ran, Wait::runs_in_all);
        destroy(coroutine);
        kept(wait);
        return refused;
    });
}

template <typename Coroutine, typename Wait>
int
left_behind() {
    return refuse_each([](int which, int &thrown) {
        Wait       wait;
        seen       saw;
        Coroutine  coroutine = gives_up<Coroutine>(wait, saw);
        bool const refused   = refuse(handle_of(coroutine), which);
        if (saw.refused) {
            ++thrown;
            settle();
            EXPECT_TRUE(saw.ended) << "the wait took the coroutine's own wake with it";
            EXPECT_EQ(wait.ran, 0);
        }
        destroy(coroutine);
        settle();
        kept(wait);
        return refused;
    });
}

/// The same with a scheduler of the program's current: the branches are the thread's, which gives them back.
template <typename Wait>
int
under_another_scheduler() {
    return refuse_each([](int which, int &thrown) {
        CoroutineScheduler &own = coro_scheduler();
        CoroutineScheduler  other;
        Wait                wait;
        seen                saw;
        auto                coroutine = keeps<task<void>>(wait, saw);
        CoroutineScheduler::set_current(&other);
        bool const refused = refuse(coroutine.handle(), which);
        CoroutineScheduler::set_current(&own);
        if (saw.refused) {
            ++thrown;
            EXPECT_FALSE(own.has_ready()) << "a branch of the refused wait is still to run";
            settle();
            EXPECT_EQ(wait.ran, 0);
        }
        destroy(coroutine);
        return refused;
    });
}

template <typename Wait>
class WaitRefusal : public ::testing::Test {
protected:
    void
    SetUp() override {
        if (!qb::test::global_allocation::replaced)
            GTEST_SKIP() << "the runtime owns the global allocation functions";
    }
};
using waits = ::testing::Types<all_of_two, all_of_a_vector, any_of_two, any_of_a_vector, timed, timed_void, cancellable, cancellable_void,
                               cancellable_kept, cancellable_void_kept, received, received_behind_another, sent, selected, selected_vector,
                               permit, permit_or_cancel, locked, locked_for_reading, locked_for_writing, locked_behind_a_writer, signaled,
                               signaled_once, counted_down, met, shared>;
struct wait_name {
    template <typename Wait>
    static std::string
    GetName(int) {
        constexpr char const *names[] = {
            "WhenAll",
            "WhenAllVector",
            "WhenAny",
            "WhenAnyVector",
            "Timeout",
            "TimeoutVoid",
            "Cancellable",
            "CancellableVoid",
            "CancellableKept",
            "CancellableVoidKept",
            "Recv",
            "RecvBehindAnother",
            "Send",
            "Select",
            "SelectVector",
            "Semaphore",
            "SemaphoreToken",
            "Mutex",
            "ReadLock",
            "WriteLock",
            "ReadLockBehindAWriter",
            "Event",
            "EventAutoReset",
            "Latch",
            "Barrier",
            "SharedTask"
        };
        return []<typename... Ts>(::testing::Types<Ts...> *, char const *const *all) {
            std::size_t at = 0;
            static_cast<void>(((std::is_same_v<Wait, Ts> ? true : (++at, false)) || ...));
            return std::string(all[at]);
        }(static_cast<waits *>(nullptr), names);
    }
};
TYPED_TEST_SUITE(WaitRefusal, waits, wait_name);

/// A wait of a `task` whose requests were refused in turn, @p refusals of them: none where it asks for nothing as it starts,
/// one at least anywhere else, or the case has refused nothing. A coroutine of the program's own type asks for its wake too.
template <typename Wait>
void
expect_refusals(int refusals) {
    if constexpr (requires { requires Wait::asks_nothing; })
        EXPECT_EQ(refusals, 0) << "this wait asked for nothing as it started";
    else
        EXPECT_GE(refusals, 1);
}

TYPED_TEST(WaitRefusal, ATaskAwaitsItAgain) {
    expect_refusals<TypeParam>(awaited_again<task<void>, TypeParam>());
}
TYPED_TEST(WaitRefusal, ACoroutineOfTheProgramAwaitsItAgain) {
    EXPECT_GE((awaited_again<own_coroutine, TypeParam>()), 1);
}
TYPED_TEST(WaitRefusal, UnderAnotherSchedulerItIsUndoneToo) {
    expect_refusals<TypeParam>(under_another_scheduler<TypeParam>());
}
TYPED_TEST(WaitRefusal, ATaskThatLeavesItKeepsItsOwnWake) {
    expect_refusals<TypeParam>(left_behind<task<void>, TypeParam>());
}
TYPED_TEST(WaitRefusal, ACoroutineOfTheProgramThatLeavesItKeepsItsOwnWake) {
    EXPECT_GE((left_behind<own_coroutine, TypeParam>()), 1);
}

template <typename Wait>
class TimedWaitRefusal : public WaitRefusal<Wait> {};
using timed_waits = ::testing::Types<received_in_time, sent_in_time>;
TYPED_TEST_SUITE(TimedWaitRefusal, timed_waits);

TYPED_TEST(TimedWaitRefusal, ATaskThatLeavesItKeepsItsOwnWake) {
    expect_refusals<TypeParam>(left_behind<task<void>, TypeParam>());
}
TYPED_TEST(TimedWaitRefusal, ACoroutineOfTheProgramThatLeavesItKeepsItsOwnWake) {
    EXPECT_GE((left_behind<own_coroutine, TypeParam>()), 1);
}

} // namespace wait_refusal_test
