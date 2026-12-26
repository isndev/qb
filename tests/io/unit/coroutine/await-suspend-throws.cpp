/**
 * @file unit/coroutine/await-suspend-throws.cpp
 * @brief An exception that leaves an `await_suspend` ends each object of the coroutine it began, and no other
 *        (Huly QB-1284).
 *
 * `co_await a` that throws from `a.await_suspend(h)` resumes the coroutine with the exception. MSVC 19.51, optimising,
 * unwinds it wrongly where that `await_suspend` returns `void`: it can destroy objects declared after the `co_await`,
 * which nothing had constructed -- an access violation for a `std::string` or a `std::shared_ptr`. An `await_suspend`
 * that returns `bool` is unwound rightly, and `return true` means what `void` does: every awaiter of qb-io whose
 * suspension can throw has that form.
 *
 * - `AnOperationThatThrows` waits twice on `async_awaiter`, its first or its second operation throwing, and counts each
 *   object of the coroutine.
 * - `TheVoidFormUnderMsvc` is its witness: the same coroutine over the same awaiter in the `void` form destroys what was
 *   not constructed under the one compiler known to do it, and nothing elsewhere. Without it the first case could pass on
 *   a coroutine no compiler gets wrong: the fault depends on what the coroutine holds.
 * - `ASharedTaskWithNoState` waits on an awaiter that throws by itself.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Tests
 */

#include <coroutine>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <new>
#include <qb/io/async/coroutine/offload.h>
#include <qb/io/async/coroutine/shared_task.h>
#include <qb/io/async/listener.h>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>

namespace await_suspend_throws_test {

namespace async = qb::io::async;

int destroyed_unmade = 0; ///< destructors run on what no constructor made
int alive            = 0;
int before_throw     = 0; ///< the waits that go through before one throws

/// A value that knows whether it was constructed: its destructor touches nothing else first.
struct Tracked {
    static constexpr std::uint64_t constructed = 0x600d600d600d600d;

    std::uint64_t        mark = constructed;
    std::shared_ptr<int> value;

    explicit Tracked(int v)
        : value(std::make_shared<int>(v)) {
        ++alive;
    }
    Tracked(Tracked const &) = delete;
    ~Tracked() {
        if (mark != constructed) {
            ++destroyed_unmade;
            ::new (static_cast<void *>(&value)) std::shared_ptr<int>; // what the member's own destructor needs
            return;
        }
        mark = 0;
        --alive;
    }
};

using value_awaiter = async::async_awaiter<std::shared_ptr<int>>;

/// The same awaiter, as `co_await` saw it when its `await_suspend` returned `void`.
struct void_form : value_awaiter {
    using value_awaiter::value_awaiter;
    void
    await_suspend(std::coroutine_handle<> h) override {
        value_awaiter::await_suspend(h);
    }
};

template <typename Awaiter>
async::task<int>
two_operations(std::shared_ptr<int> answer) {
    auto const operation = [](std::string const &name, std::shared_ptr<int> const &value) {
        return Awaiter([name = name, value = value](auto const &done) {
            if (before_throw-- == 0)
                throw std::runtime_error(name);
            done(std::make_shared<int>(*value));
        });
    };
    Tracked   first(*co_await operation("the first operation", answer));
    int const n = *first.value;
    Tracked   second(*co_await operation("the second operation", answer));
    co_return n + *second.value;
}

struct outcome {
    std::string failure;
    int         answer = 0;
};

async::task<void>
record(async::task<int> run, outcome &out) {
    try {
        out.answer = co_await std::move(run);
    } catch (std::exception const &e) {
        out.failure = e.what();
    }
}

outcome
outcome_of(async::task<int> run) {
    outcome out;
    auto   &scheduler = async::listener::current.coro_scheduler();
    scheduler.spawn(record(std::move(run), out));
    for (int turns = 0; turns < 64 && scheduler.has_work(); ++turns)
        async::listener::current.run(EVRUN_NOWAIT);
    return out;
}

template <typename Awaiter>
outcome
two_operations_with_throw_at(int nth) {
    before_throw = nth;
    return outcome_of(two_operations<Awaiter>(std::make_shared<int>(1)));
}

template <typename Awaiter>
void
each_wait_throws_in_turn() {
    destroyed_unmade = alive = 0;
    EXPECT_EQ(two_operations_with_throw_at<Awaiter>(0).failure, "the first operation");
    EXPECT_EQ(two_operations_with_throw_at<Awaiter>(1).failure, "the second operation");
    EXPECT_EQ(two_operations_with_throw_at<Awaiter>(2).answer, 2);
    EXPECT_EQ(destroyed_unmade, 0);
    EXPECT_EQ(alive, 0);
}

TEST(AwaitSuspendThrows, AnOperationThatThrows) {
    each_wait_throws_in_turn<value_awaiter>();
}

TEST(AwaitSuspendThrows, TheVoidFormUnderMsvc) {
#if defined(_MSC_VER) && !defined(__clang__)
#if _MSC_VER == 1951 && defined(NDEBUG)
    // In a process of its own: what is destroyed unmade may end it.
    EXPECT_EXIT(
        {
            (void) two_operations_with_throw_at<void_form>(0);
            (void) two_operations_with_throw_at<void_form>(1);
            std::_Exit(destroyed_unmade == 0 ? 0 : 1);
        },
        [](int status) { return status != 0; }, "")
        << "this compiler unwinds the void form rightly now: the rule on await_suspend may go";
#else
    GTEST_SKIP() << "read on MSVC 19.51, optimising: this compiler, or this build, is not judged";
#endif
#else
    each_wait_throws_in_turn<void_form>();
#endif
}

async::task<std::shared_ptr<int>>
value(int v) {
    co_return std::make_shared<int>(v);
}

async::task<int>
two_shared_tasks(async::shared_task<std::shared_ptr<int>> one, async::shared_task<std::shared_ptr<int>> other) {
    std::shared_ptr<int> const first  = co_await one;
    int const                  n      = *first;
    std::shared_ptr<int> const second = co_await other;
    co_return n + *second;
}

TEST(AwaitSuspendThrows, ASharedTaskWithNoState) {
    EXPECT_EQ(outcome_of(two_shared_tasks(async::make_shared_task(value(1)), async::make_shared_task(value(2)))).answer, 3);
    EXPECT_NE(outcome_of(two_shared_tasks(async::make_shared_task(value(1)), {})).failure, "");
    EXPECT_NE(outcome_of(two_shared_tasks({}, async::make_shared_task(value(2)))).failure, "");
}

/// What `co_await` gets from an awaiter: not `void`, whichever overload it takes.
template <typename Awaiter>
constexpr bool answers =
    !std::is_void_v<decltype(std::declval<Awaiter &>().await_suspend(std::coroutine_handle<async::task<int>::promise_type>()))>;

static_assert(answers<async::timer_awaiter>);
static_assert(answers<async::socket_awaiter>);
static_assert(answers<async::async_awaiter<int>>);
static_assert(answers<async::offload_awaiter<int>>);
static_assert(!answers<void_form>);

} // namespace await_suspend_throws_test
