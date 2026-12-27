/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/aggregate-batcher.cpp
 * @brief Size/time-windowed batching: `qb::batcher<T>` count trigger, window trigger, scope-bound
 *        cancel, and manual `flush()` drain.
 *
 * `batcher` coalesces a stream of items and flushes the whole vector when EITHER `max` items
 * accumulate OR `window` elapses since the first buffered item — whichever comes first. The window
 * timer is a cancellation-aware coroutine bound to the actor scope, so a killed actor drops the
 * pending flush (buffered items are NOT flushed) unless a shutdown handler calls `flush()`. Proven
 * here against the running engine:
 *   - COUNT trigger: 7 items with max 3 flush at 3 and at 6 (exactly 2 flushes, 6 items), item #7
 *     stays buffered (the long window never fires) — `pending()` proves the residue;
 *   - WINDOW trigger: 2 items below the count threshold flush once when the time window elapses;
 *   - KILL: items are genuinely buffered (pending == 2) and the actor is killed before the long
 *     window → the scope-bound timer is cancelled → ZERO flushes (dropped, not flushed) and join()
 *     does not hang;
 *   - MANUAL flush(): drains the buffer immediately and a second flush() on an empty buffer is a
 *     no-op (no double-flush).
 *   - ENDED by its own flush: an `on_flush` that destroys its batcher (one per key, erased as it
 *     flushes) runs to its end, its captures whole, by the count trigger and by flush().
 *   - REFUSED: an `add()` that throws, for want of memory, buffers nothing and arms nothing: the next one is flushed by
 *     the window. A window refused the memory of its wait flushes at once.
 *   - LATE: a handler that lasts longer than the window it opened: the batch leaves as soon as the core is free.
 *
 * De-flaked vs the monolith: each run's shutdown is event-driven — the count/window/manual cases
 * stop the engine from inside the flush callback (the observable completion), and the kill cases
 * self-kill (the engine empties and stops naturally). No fixed wall-clock `stop()` offset is the
 * oracle. The window length is the SUT itself, not an ordering oracle, with a generous ctest
 * timeout as the only wall-clock backstop.
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>
#include <qb/io/async.h>
#include <qb/io/async/coroutine.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <new>
#include <optional>
#include <thread>
#include <utility>
#include <vector>
#include "qb_test_global_allocation.h"

using namespace qb;
using namespace std::chrono_literals;

namespace {
std::atomic<int> g_batch_flushes{0};
std::atomic<int> g_batch_items{0};
std::atomic<int> g_batch_pending{-1};

void
reset_batch() {
    g_batch_flushes.store(0);
    g_batch_items.store(0);
    g_batch_pending.store(-1);
}
} // namespace

namespace aggregate_batcher_test {
thread_local std::size_t refuse = 0; ///< n: this thread's n-th allocation from now is refused; 0: none is, or it was
} // namespace aggregate_batcher_test

bool
qb::test::global_allocation::admit(std::size_t) noexcept {
    return aggregate_batcher_test::refuse == 0 || --aggregate_batcher_test::refuse != 0;
}

// ===========================================================================
// Count trigger: flushes synchronously every `max` items.
// ===========================================================================
class BatchCountActor : public qb::Actor {
    qb::batcher<int> _batch{3, 60s, [](std::vector<int> &&b) {
                                g_batch_flushes.fetch_add(1);
                                g_batch_items.fetch_add(static_cast<int>(b.size()));
                            }};

public:
    qb::io::async::task<bool>
    onInit() override {
        for (int i = 0; i < 7; ++i)
            _batch.add(context(), i); // flushes synchronously at 3 and at 6
        g_batch_pending.store(static_cast<int>(_batch.pending()));
        kill(); // synchronous count flushes already happened → engine empties and stops
        co_return true;
    }
};

TEST(Batcher, FlushesOnCount) {
    reset_batch();
    qb::Main main;
    main.addActor<BatchCountActor>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_batch_flushes.load(), 2) << "7 items, max 3 → flush at 3 and at 6";
    EXPECT_EQ(g_batch_items.load(), 6);
    EXPECT_EQ(g_batch_pending.load(), 1) << "item #7 still buffered (the 60s window did not fire)";
}

// ===========================================================================
// Window trigger: items below max flush when the time window elapses.
// ===========================================================================
class BatchWindowActor : public qb::Actor {
    qb::batcher<int> _batch{100, 30ms, [](std::vector<int> &&b) {
                                g_batch_flushes.fetch_add(1);
                                g_batch_items.fetch_add(static_cast<int>(b.size()));
                                qb::Main::stop(); // event-driven: the window flush IS the completion
                            }};

public:
    qb::io::async::task<bool>
    onInit() override {
        _batch.add(context(), 1); // arms the 30ms window timer
        _batch.add(context(), 2); // same batch, count (2) below max (100)
        co_return true;
    }
};

TEST(Batcher, FlushesOnWindow) {
    reset_batch();
    qb::Main main;
    main.addActor<BatchWindowActor>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_batch_flushes.load(), 1) << "count never hit → the time window flushed exactly once";
    EXPECT_EQ(g_batch_items.load(), 2);
}

// ===========================================================================
// Kill before the window: the scope-bound timer is cancelled → buffered items dropped.
// ===========================================================================
class BatchKillActor : public qb::Actor {
    qb::batcher<int> _batch{100, 60s, [](std::vector<int> &&b) {
                                g_batch_flushes.fetch_add(1);
                                g_batch_items.fetch_add(static_cast<int>(b.size()));
                            }};

public:
    qb::io::async::task<bool>
    onInit() override {
        _batch.add(context(), 1); // arms a 60s scope-bound timer
        _batch.add(context(), 2);
        g_batch_pending.store(static_cast<int>(_batch.pending())); // proof: 2 items really buffered
        // Self-kill before the window: the actor dies → the scope-bound timer is cancelled → engine
        // empties and stops. No lingering stop-callback that could fire into a later test.
        //
        // Deliberate, and NOT the `[this]`-outlives-the-actor hazard: this callback is the actor's
        // ONLY death, so the core loop cannot empty — and the listener cannot tear the pending
        // Timeout down — before it fires; `is_alive()` never reads freed memory here. The trigger
        // also stays deliberately OUT-OF-BAND: what this test measures is the scope-bound batcher
        // timer dying with the actor, so the kill is kept outside that scope. Do not convert.
        qb::io::async::callback(
            [this] {
                if (is_alive())
                    kill();
            },
            40ms);
        co_return true;
    }
};

TEST(Batcher, KillCancelsPendingFlush) {
    reset_batch();
    qb::Main main;
    main.addActor<BatchKillActor>(0);
    main.start(false);
    main.join(); // must not hang; the scope-bound window timer is cancelled on kill
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_batch_pending.load(), 2) << "items were buffered (teeth: not a no-op)";
    EXPECT_EQ(g_batch_flushes.load(), 0) << "killed before the window → dropped, not flushed";
}

// ===========================================================================
// Manual flush(): documented shutdown-drain path; a second flush() is an empty no-op.
// ===========================================================================
class BatchManualFlushActor : public qb::Actor {
    qb::batcher<int> _batch{100, 60s, [](std::vector<int> &&b) {
                                g_batch_flushes.fetch_add(1);
                                g_batch_items.fetch_add(static_cast<int>(b.size()));
                            }};

public:
    qb::io::async::task<bool>
    onInit() override {
        _batch.add(context(), 1); // below the count threshold, long window → no auto-flush
        _batch.add(context(), 2);
        _batch.add(context(), 3);
        _batch.flush(); // manual drain — flushes the 3 buffered items now
        _batch.flush(); // no-op on an empty buffer (must not double-flush)
        kill();         // drains already happened → engine empties and stops
        co_return true;
    }
};

TEST(Batcher, ManualFlushDrains) {
    reset_batch();
    qb::Main main;
    main.addActor<BatchManualFlushActor>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(g_batch_flushes.load(), 1) << "exactly one flush (the second flush() was an empty no-op)";
    EXPECT_EQ(g_batch_items.load(), 3) << "all three buffered items drained";
}

// ===========================================================================
// An on_flush may end the batcher it belongs to -- a batcher per key, erased from its map as it flushes: the callable that
// runs, and what it captured, last until it has returned (Huly QB-1284). The token is held by the callable alone.
// ===========================================================================
class BatchEndedByItsFlushActor : public qb::Actor {
    std::optional<qb::batcher<int>> _batch;
    std::weak_ptr<int>              _token;
    bool                            _by_count;

public:
    static inline int  items = 0;
    static inline bool whole = false;

    explicit BatchEndedByItsFlushActor(bool by_count)
        : _by_count(by_count) {}

    qb::io::async::task<bool>
    onInit() override {
        auto token = std::make_shared<int>(7);
        _token     = token;
        _batch.emplace(_by_count ? 2u : 100u, qb::duration::zero(), [this, token = std::move(token)](std::vector<int> &&b) {
            auto *self = this; // read before the end: the closure may be gone after it
            items += static_cast<int>(b.size());
            self->_batch.reset();
            whole = !self->_token.expired();
        });
        _batch->add(context(), 1);
        if (_by_count)
            _batch->add(context(), 2);
        else
            _batch->flush();
        EXPECT_FALSE(_batch.has_value());
        EXPECT_TRUE(_token.expired()) << "nothing keeps the callable once it has returned";
        kill();
        co_return true;
    }
};

TEST(Batcher, AFlushMayEndItsBatcher) {
    for (const bool by_count : {true, false}) {
        SCOPED_TRACE(by_count ? "by the count" : "by flush()");
        BatchEndedByItsFlushActor::items = 0;
        BatchEndedByItsFlushActor::whole = false;
        qb::Main main;
        main.addActor<BatchEndedByItsFlushActor>(0, by_count);
        main.start(false);
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_EQ(BatchEndedByItsFlushActor::items, by_count ? 2 : 1);
        EXPECT_TRUE(BatchEndedByItsFlushActor::whole) << "the captures of the callable ended while it was running";
    }
}

// ===========================================================================
// An add() refused its memory throws, the batcher as it was: nothing buffered, no window counted as running. The next
// add() is the first of its batch, and the window flushes it (Huly QB-1284).
// ===========================================================================
class BatchRefusedActor : public qb::Actor {
    struct one {
        std::vector<int>                  flushed;
        std::unique_ptr<qb::batcher<int>> batch;
        int                               expected = 1; ///< the item the window flushes: the second add()'s, once the first threw
    };
    std::vector<std::unique_ptr<one>> _tried;

public:
    static inline int refused = 0;

    qb::io::async::task<bool>
    onInit() override {
        // The item's own allocation, then the window's: its coroutine takes a frame kept from an earlier one while there
        // is any, so batchers are made, each with its window running, until one has to allocate.
        try_refused(1);
        for (int made = 0; made < 4096 && refused < 2; ++made)
            try_refused(2);
        spawn([this](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            for (int turn = 0; turn < 400 && !all_flushed(); ++turn)
                co_await ctx.sleep(5ms);
            for (std::size_t i = 0; i < _tried.size(); ++i)
                EXPECT_EQ(_tried[i]->flushed, std::vector<int>{_tried[i]->expected}) << "batcher " << i;
            kill();
        });
        co_return true;
    }

private:
    /// One batcher whose first add() has its @p nth allocation refused, if it makes that many; a second add() after a refusal.
    void
    try_refused(std::size_t const nth) {
        SCOPED_TRACE(::testing::Message() << "batcher " << _tried.size() << ", allocation " << nth);
        auto &tried = *_tried.emplace_back(std::make_unique<one>());
        tried.batch = std::make_unique<qb::batcher<int>>(100u, 5ms, [&tried](std::vector<int> &&b) { tried.flushed = std::move(b); });
        bool threw  = false;
        aggregate_batcher_test::refuse = nth;
        try {
            tried.batch->add(context(), 1);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        bool const reached = std::exchange(aggregate_batcher_test::refuse, 0) == 0;
        // A refusal that does not throw was met by a reserve of the scheduler, which the cases run before may have left:
        // the item is buffered then, and its window flushes it as any other (Huly QB-1405).
        EXPECT_TRUE(reached || !threw) << "nothing was refused, and add() threw";
        EXPECT_EQ(tried.batch->pending(), threw ? 0u : 1u);
        if (!threw)
            return;
        ++refused;
        tried.expected = 2;
        tried.batch->add(context(), 2);
    }

    [[nodiscard]] bool
    all_flushed() const {
        return std::all_of(_tried.begin(), _tried.end(), [](auto const &tried) { return !tried->flushed.empty(); });
    }
};

TEST(Batcher, AnAddThatThrowsBuffersNothingAndTheWindowOfTheNextRuns) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none refused";
#if defined(_MSC_VER) && defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    GTEST_SKIP() << "MSVC's debug standard library: an injected failure terminates inside it";
#endif
    BatchRefusedActor::refused = 0;
    qb::Main main;
    main.addActor<BatchRefusedActor>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(BatchRefusedActor::refused, 2) << "the item's allocation, and one of the window's";
}

// ===========================================================================
// The window counts from the first item, not from the moment its coroutine is first run: a handler that lasts longer than
// the window leaves a batch that is due (Huly QB-1284).
// ===========================================================================
class BatchLateActor : public qb::Actor {
    int              _flushed = 0;
    qb::batcher<int> _batch{100u, 20ms, [this](std::vector<int> &&) { ++_flushed; }};

public:
    static inline int flushed_at_first = -1; ///< once the coroutines queued by the handler have each run once

    qb::io::async::task<bool>
    onInit() override {
        _batch.add(context(), 1);
        std::this_thread::sleep_for(40ms);
        spawn([this](qb::ScopedCoroContext) -> qb::io::async::task<void> {
            flushed_at_first = _flushed;
            kill();
            co_return;
        });
        co_return true;
    }
};

TEST(Batcher, TheWindowCountsFromTheFirstItem) {
    BatchLateActor::flushed_at_first = -1;
    qb::Main main;
    main.addActor<BatchLateActor>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_EQ(BatchLateActor::flushed_at_first, 1) << "a window past already was waited for once more";
}

// ===========================================================================
// The window's coroutine, refused the memory of its wait, flushes at once: its items would have waited for the count, or
// for ever (Huly QB-1284).
// ===========================================================================
class BatchWaitRefusedActor : public qb::Actor {
    struct one {
        std::vector<int>                  flushed;
        std::unique_ptr<qb::batcher<int>> batch;
    };
    std::vector<std::unique_ptr<one>> _tried;

    static qb::io::async::task<void>
    arm() {
        aggregate_batcher_test::refuse = 1;
        co_return;
    }
    static qb::io::async::task<void>
    look(one const &tried) {
        if (std::exchange(aggregate_batcher_test::refuse, 0) == 0) {
            reached = true;
            left    = tried.flushed == std::vector<int>{1};
        }
        co_return;
    }

public:
    static inline bool reached = false;
    static inline bool left    = false;

    qb::io::async::task<bool>
    onInit() override {
        spawn([this](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            // A wait takes a frame kept from an earlier one while there is any: windows are left waiting until one asks for memory.
            for (int made = 0; made < 4096 && !reached; ++made) {
                auto &tried = *_tried.emplace_back(std::make_unique<one>());
                tried.batch = std::make_unique<qb::batcher<int>>(100u, 60s, [&tried](std::vector<int> &&b) { tried.flushed = std::move(b); });
                auto &queue = qb::io::async::coro_scheduler(); // each runs once, in this order
                queue.spawn(arm());
                tried.batch->add(context(), 1);
                queue.spawn(look(tried));
                co_await ctx.sleep(1ms);
            }
            kill();
        });
        co_return true;
    }
};

TEST(Batcher, AWindowThatCannotWaitFlushesAtOnce) {
    if (!qb::test::global_allocation::replaced)
        GTEST_SKIP() << "this sanitizer's runtime defines every global allocation form: none is replaced, none refused";
#if defined(_MSC_VER) && defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    GTEST_SKIP() << "MSVC's debug standard library: an injected failure terminates inside it";
#endif
    BatchWaitRefusedActor::reached = BatchWaitRefusedActor::left = false;
    qb::Main main;
    main.addActor<BatchWaitRefusedActor>(0);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(BatchWaitRefusedActor::reached) << "the case proves nothing: no window asked for memory";
    EXPECT_TRUE(BatchWaitRefusedActor::left) << "the batch stayed behind, without a window";
}
