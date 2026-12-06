/**
 * @file system/async/contained-exception-log.cpp
 * @brief What the event loop contains, it says: a deferred callable's exception, a callback's on its timer and inline,
 *        a pipeline transform's -- each one WARN line with its `what()` (Huly QB-1283, review 28, m4).
 *
 * The loop contains what these callables throw -- an exception unwinding through libev's C frames is undefined -- and
 * contained it WITHOUT A WORD: a deferred start that failed left its object closed in silence (review 27, m1). The line
 * is the whole observable effect, so this binary reads it: the logger is pointed at a file of the case's own, the
 * callables run, the logger is replaced -- which drains the old one's queue to disk -- and the file is searched for
 * each line, as qb-core's engine-io-smoke reads its own. Without logging (`QB_WITH_LOGGING` off) there is no line to
 * read: not built.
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
 */

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>

#include <gtest/gtest.h>
#include <qb/io.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/own_log.h"

using namespace std::chrono_literals;

namespace contained_exception_log_test {

/// The loop, run until `done()` or 3 s.
template <typename Done>
bool
pump(Done &&done) {
    auto const deadline = std::chrono::steady_clock::now() + 3s;
    while (!done() && std::chrono::steady_clock::now() < deadline) {
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    return done();
}

} // namespace contained_exception_log_test

/**
 * @test Each exception the loop contains is logged with its what()
 * @brief A deferred callable (std and non-std), a callback on its timer, a scoped callback on its timer and inline, a
 *        Timeout built with no delay, and a pipeline transform each throw a tagged exception: each tag reaches the log
 *        in its own line, with what followed; so does a transform that throws a `channel_closed` of its own (review 29,
 *        d3: taken for a downstream close, it said nothing). Red before (review 28, m4): every one was contained
 *        without a word -- the defer drain's `catch (...) {}`, the timeouts' `catch (...) {}`, the pipeline worker's.
 */
TEST(ContainedExceptionLog, EachExceptionTheLoopContainsIsLoggedWithItsWhat) {
#ifndef QB_WITH_LOGGING
    GTEST_SKIP() << "built without logging: no line to read";
#else
    qb::io::test::own_log log;
    std::atomic<int>      ran{0};
    std::atomic<bool>     drained{false}; // borrowed by the frames: declared before the cleanup
    std::atomic<bool>     second_drained{false};
    qb::io::test::reset_async_context();
    qb::io::test::coroutine_scope_cleanup const cleanup; // the scheduler reset and the loop cleared, whatever happens

    qb::io::async::defer([&ran] {
        ++ran;
        throw std::runtime_error("qb1283-deferred-tag");
    });
    qb::io::async::defer([&ran] {
        ++ran;
        throw 42; // not a std::exception
    });
    qb::io::async::callback(
        [&ran] {
            ++ran;
            throw std::runtime_error("qb1283-callback-tag");
        },
        1ms);
    auto scoped = qb::io::async::scoped_callback(
        [&ran] {
            ++ran;
            throw std::runtime_error("qb1283-scoped-tag");
        },
        1ms);
    auto inline_scoped = qb::io::async::scoped_callback(
        [&ran] {
            ++ran;
            throw std::runtime_error("qb1283-scoped-inline-tag");
        },
        0ms); // run in this frame: contained, this caller goes on
    EXPECT_EQ(ran.load(), 1) << "the inline scoped callback did not run at once";
    // A Timeout built with no delay runs its callable in this frame -- callback() never builds one so (it calls an
    // inline callable itself): reached only directly. It deletes itself once its zero-delay timer fires.
    auto const inline_tag = [&ran] {
        ++ran;
        throw std::runtime_error("qb1283-timeout-inline-tag");
    };
    new qb::io::async::Timeout<std::decay_t<decltype(inline_tag)>>(inline_tag, qb::duration::zero());
    EXPECT_EQ(ran.load(), 2) << "the inline Timeout did not run at once";

    auto [in, out] = qb::io::async::make_pipeline<int, int>(
        [](int v) -> int {
            if (v == 2)
                throw std::runtime_error("qb1283-pipeline-tag");
            return v;
        },
        4);
    qb::io::async::coro_scheduler().spawn([in = in.get()]() -> qb::io::async::task<void> {
        try {
            for (int v = 1; v <= 3; ++v)
                co_await in->send(v);
        } catch (qb::io::async::channel_closed const &) {
        }
    });
    qb::io::async::coro_scheduler().spawn([out = out.get(), &drained]() -> qb::io::async::task<void> {
        while (auto v = co_await out->recv()) {
        }
        drained.store(true);
    });
    // A transform that throws a channel_closed of its own: a failure, said, not a downstream close.
    auto [second_in, second_out] = qb::io::async::make_pipeline<int, int>([](int) -> int { throw qb::io::async::channel_closed(); }, 4);
    qb::io::async::coro_scheduler().spawn([in = second_in.get()]() -> qb::io::async::task<void> {
        try {
            co_await in->send(1);
        } catch (qb::io::async::channel_closed const &) {
        }
    });
    qb::io::async::coro_scheduler().spawn([out = second_out.get(), &second_drained]() -> qb::io::async::task<void> {
        while (auto v = co_await out->recv()) {
        }
        second_drained.store(true);
    });

    ASSERT_TRUE(contained_exception_log_test::pump([&] { return ran.load() == 6 && drained.load() && second_drained.load(); }))
        << "the callables ran " << ran.load() << " of 6 times, the pipelines " << (drained.load() ? "ended" : "did not end") << " and "
        << (second_drained.load() ? "ended" : "did not end");

    auto const text = log.drained();
    EXPECT_NE(text.find("[qb-io] a deferred callable threw: qb1283-deferred-tag -- contained by the event loop"), std::string::npos) << text;
    EXPECT_NE(text.find("[qb-io] a deferred callable threw a non-std exception -- contained by the event loop"), std::string::npos) << text;
    EXPECT_NE(text.find("[qb-io] a callback threw: qb1283-callback-tag -- contained, the loop goes on"), std::string::npos) << text;
    EXPECT_NE(text.find("[qb-io] a callback threw: qb1283-scoped-tag -- contained, the loop goes on"), std::string::npos) << text;
    EXPECT_NE(text.find("[qb-io] a callback threw: qb1283-scoped-inline-tag -- contained, its caller goes on"), std::string::npos) << text;
    EXPECT_NE(text.find("[qb-io] a callback threw: qb1283-timeout-inline-tag -- contained, its caller goes on"), std::string::npos) << text;
    EXPECT_NE(text.find("[qb-io] a pipeline's transform or its send threw: qb1283-pipeline-tag -- the pipeline ends, both channels closed"),
              std::string::npos)
        << text;
    EXPECT_NE(text.find("[qb-io] a pipeline's transform or its send threw: Channel is closed -- the pipeline ends, both channels closed"),
              std::string::npos)
        << text;
#endif
}
