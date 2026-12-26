/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/patterns/streaming-ask-stream.cpp
 * @brief Multi-reply streaming over the mailbox: `qb::ask_stream` / `yield_answer` / `end_stream`.
 *
 * The `ask` pattern is single-reply; `ask_stream` lets a responder push MANY chunks for one request,
 * drained one at a time via `co_await stream.next()` until an end marker (or a terminal condition).
 * Chunks are `AskEvent`s routed through the same per-core continuation registry as `ask`. Proven
 * here against the running engine:
 *   - HAPPY PATH: 5 chunks drain in FIFO order — `next()` yields each in turn then `std::nullopt` at
 *     end-of-stream; the gathered sum (0+10+20+30+40 = 100) proves order AND that none is dropped;
 *   - TIMEOUT: a producer that emits one chunk then never ends → `next()` times out after the first
 *     chunk (got exactly 1, then `timeout_error`);
 *   - CANCEL: killed while parked on `next()` → `cancelled_error` (no hang);
 *   - OVERFLOW: a producer floods past a tiny buffer while the consumer stalls → `next()` throws
 *     `stream_overflow_error` (a LOUD failure, not a silent drop), having drained at most the buffer.
 *
 * Outcomes are mirrored to atomics behind a "ran" flag asserted after join(); shutdown is
 * event-driven from the consumer the instant the stream resolves / is cancelled. The kill test arms
 * only a generous backstop stop so a cancel-path regression fails loudly rather than hanging.
 *
 * LeakSanitizer runs it in the `sanitize` lane, like the rest of the suite (Huly QB-1246).
 */

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/core/patterns.h>
#include <qb/main.h>
#include <qb/io/async.h>
#include <atomic>
#include <chrono>

using namespace qb;
using namespace std::chrono_literals;

namespace {
std::atomic<int>  g_stream_n{0};
std::atomic<int>  g_stream_sum{0};
std::atomic<bool> g_stream_timeout{false};
std::atomic<bool> g_stream_cancelled{false};
std::atomic<bool> g_stream_ran{false}; // the consumer coroutine reached a terminal state
} // namespace

// Streaming exchange event: the responder fills `chunk` per reply; `count` is a request field.
struct Feed : qb::StreamRequest<int> {
    int count{0};
};

class StreamProducer : public qb::Actor {
    bool _end;

public:
    explicit StreamProducer(bool end = true)
        : _end(end) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Feed>(*this);
        co_return true;
    }
    void
    on(Feed &e) {
        for (int i = 0; i < e.count; ++i)
            qb::yield_answer(*this, e, i * 10); // chunks 0,10,20,…
        if (_end)
            qb::end_stream(*this, e);
    }
};

class StreamConsumer : public qb::Actor {
    qb::ActorId  _prod;
    int          _count;
    qb::duration _to;

public:
    StreamConsumer(qb::ActorId prod, int count, qb::duration to)
        : _prod(prod)
        , _count(count)
        , _to(to) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Feed>(*this);
        auto prod  = _prod;
        auto count = _count;
        auto to    = _to;
        spawn([prod, count, to](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            Feed f;
            f.count = count;
            auto s  = qb::ask_stream(c, prod, f, to);
            int  n = 0, sum = 0;
            try {
                while (auto chunk = co_await s.next()) {
                    EXPECT_EQ(chunk->chunk, n * 10) << "stream chunk order";
                    ++n;
                    sum += chunk->chunk;
                }
            } catch (const qb::io::async::timeout_error &) {
                g_stream_timeout.store(true);
            } catch (const qb::io::async::cancelled_error &) {
                g_stream_cancelled.store(true);
            }
            g_stream_n.store(n);
            g_stream_sum.store(sum);
            g_stream_ran.store(true);
            qb::Main::stop(); // event-driven: stop the instant the stream resolves
        });
        co_return true;
    }
    void
    on(Feed &e) {
        (void) resolve_ask(e); // chunks are AskEvents → routed via the continuation registry
    }
};

TEST(AskStream, StreamsAllChunksInOrder) {
    g_stream_n.store(0);
    g_stream_sum.store(0);
    g_stream_timeout.store(false);
    g_stream_ran.store(false);
    qb::Main   main;
    const auto prod = main.addActor<StreamProducer>(0, /*end=*/true);
    main.addActor<StreamConsumer>(0, prod, 5, qb::duration{60s}); // the end marker ends the stream
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_stream_ran.load()) << "the consumer coroutine must have run";
    EXPECT_EQ(g_stream_n.load(), 5) << "all five chunks drained";
    EXPECT_EQ(g_stream_sum.load(), 100) << "0+10+20+30+40 — FIFO order preserved";
    EXPECT_FALSE(g_stream_timeout.load());
}

TEST(AskStream, TimeoutBetweenChunks) {
    // The timeout covers the first chunk too: a host that stops the core for its length ends the stream before that chunk.
    // Such a stream is asked again, five times at most; a chunk that is never delivered is missing every time.
    g_stream_n.store(0);
    for (int i = 0; i < 5 && g_stream_n.load() == 0; ++i) {
        g_stream_sum.store(0);
        g_stream_timeout.store(false);
        g_stream_ran.store(false);
        qb::Main   main;
        const auto prod = main.addActor<StreamProducer>(0, /*end=*/false); // emits, never ends
        main.addActor<StreamConsumer>(0, prod, 1, qb::duration{100ms});
        main.start(false);
        main.join();
        EXPECT_FALSE(main.hasError());
        EXPECT_TRUE(g_stream_ran.load());
    }
    EXPECT_EQ(g_stream_n.load(), 1) << "got the one chunk";
    EXPECT_TRUE(g_stream_timeout.load()) << "…then next() timed out (no end marker)";
}

// Kills `_victim` while it is parked on next(), then arms a generous backstop stop so a regression
// of the cancel path fails loudly via the assertion rather than hanging.
class StreamKiller : public qb::Actor {
    qb::ActorId _victim;

public:
    explicit StreamKiller(qb::ActorId v)
        : _victim(v) {}
    qb::io::async::task<bool>
    onInit() override {
        auto v = _victim;
        // Deliberate, and NOT the `[this]`-outlives-the-actor hazard: this helper is never a kill
        // target and never kills itself, so `this` is live whenever the timer fires; and a timer still
        // pending at teardown is reclaimed by listener::clear() WITHOUT firing. Must stay out-of-band:
        // it triggers the cancel under test. Do not convert to spawn + ctx.sleep.
        qb::io::async::callback([this, v] { push<qb::KillEvent>(v); }, 40ms); // kill while parked
        qb::io::async::callback([] { qb::Main::stop(); }, 2s);                // backstop only
        co_return true;
    }
};

TEST(AskStream, CancelledOnKill) {
    g_stream_cancelled.store(false);
    g_stream_ran.store(false);
    qb::Main   main;
    const auto prod   = main.addActor<StreamProducer>(0, /*end=*/false);
    const auto victim = main.addActor<StreamConsumer>(0, prod, 1, qb::duration{60s});
    main.addActor<StreamKiller>(0, victim);
    main.start(false);
    main.join(); // must not hang — kill wakes the parked next(), which throws cancelled
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_stream_ran.load());
    EXPECT_TRUE(g_stream_cancelled.load()) << "a kill while parked on next() must surface as cancelled";
}

// ===========================================================================
// Overflow: a producer outruns a tiny buffer while the consumer stalls → next() throws loudly.
// ===========================================================================
namespace {
std::atomic<bool> g_stream_overflow{false};
std::atomic<int>  g_stream_overflow_n{-1};
std::atomic<bool> g_overflow_ran{false};
} // namespace

class OverflowConsumer : public qb::Actor {
    qb::ActorId _prod;

public:
    explicit OverflowConsumer(qb::ActorId prod)
        : _prod(prod) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Feed>(*this);
        auto prod = _prod;
        spawn([prod](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            Feed f;
            f.count = 20;                                              // flood
            auto s  = qb::ask_stream(c, prod, f, 60s, /*capacity=*/2); // tiny buffer
            co_await c.sleep(60ms);                                    // stall: let the producer overrun the buffer
            int n = 0;
            try {
                while (auto chunk = co_await s.next())
                    ++n;
            } catch (const qb::stream_overflow_error &) {
                g_stream_overflow.store(true); // loud failure, not a silent drop
            }
            g_stream_overflow_n.store(n);
            g_overflow_ran.store(true);
            qb::Main::stop(); // event-driven: stop when the stream surfaces the overflow
        });
        co_return true;
    }
    void
    on(Feed &e) {
        (void) resolve_ask(e);
    }
};

TEST(AskStream, OverflowThrows) {
    g_stream_overflow.store(false);
    g_stream_overflow_n.store(-1);
    g_overflow_ran.store(false);
    qb::Main   main;
    const auto prod = main.addActor<StreamProducer>(0, /*end=*/false); // emits 20, never ends
    main.addActor<OverflowConsumer>(0, prod);
    main.start(false);
    main.join();
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_overflow_ran.load());
    EXPECT_TRUE(g_stream_overflow.load()) << "overflow must surface as a stream_overflow_error";
    EXPECT_LE(g_stream_overflow_n.load(), 2) << "at most the buffered chunks drained before it threw";
}

// ===========================================================================
// Destroy-while-parked: a stream::next() awaiter is reclaimed (loses a when_any race) while the
// owning `stream` lives on in an outer frame keeping the registry slot alive. A later chunk must NOT
// resume the freed next() frame. Pre-fix this was a heap-use-after-free in stream_state::wake()
// (st->waiter still held the dead handle); the awaiter dtor now clears st->waiter. The vulnerable
// frame is the small wrapper frame (pooled → ASan masked in this build); the definitive ASan proof
// is the pool-disabled standalone repro. This test pins the path + that nothing hangs or misbehaves.
// ===========================================================================
namespace {
std::atomic<bool> g_reclaim_ran{false};
// Witness that the chunk actually LANDED while nobody was parked — i.e. that `stream_state::wake()`
// really ran against the reclaimed waiter, which is the entire subject of the case. Left at -1 the
// chunk never arrived and the run proved nothing (see the drain below).
std::atomic<int>  g_reclaim_chunk{-1};
std::atomic<bool> g_reclaim_delivered{false};
} // namespace

struct TriggerYield : qb::Event {};

class DeferredProducer : public qb::Actor {
    std::optional<Feed> _pending;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Feed>(*this);
        registerEvent<TriggerYield>(*this);
        co_return true;
    }
    void
    on(Feed &e) {
        _pending = e; // store; do NOT answer yet (so the consumer parks, then loses the race)
    }
    void
    on(TriggerYield &) {
        if (_pending) {
            qb::yield_answer(*this, *_pending, 42);
            qb::end_stream(*this, *_pending);
        }
    }
};

class ReclaimConsumer : public qb::Actor {
    qb::ActorId _prod;

public:
    explicit ReclaimConsumer(qb::ActorId prod)
        : _prod(prod) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Feed>(*this);
        auto prod = _prod;
        spawn([prod](qb::ScopedCoroContext c) -> qb::io::async::task<void> {
            Feed f;
            f.count = 1;
            auto s  = qb::ask_stream(c, prod, f, 60s); // s OWNED here; the registry slot lives with it
            // Await s.next() in a SEPARATE (wrapper) frame, raced against a faster timer: the wrapper
            // loses, is reclaimed while parked (st->waiter would dangle without the dtor fix).
            auto one = [](qb::stream<Feed> &st) -> qb::io::async::task<int> {
                auto chunk = co_await st.next();
                co_return chunk ? chunk->chunk : -1;
            };
            auto winner = [c]() -> qb::io::async::task<int> {
                co_await c.sleep(5ms);
                co_return 99;
            };
            (void) co_await qb::io::async::when_any(one(s), winner());
            c.template push_to<TriggerYield>(prod);
            // Wait for the consumer's handler to confirm that the chunk was resolved.
            // Do not install another next() waiter before that receive phase ran.
            const auto deadline = qb::mono_now() + 30s;
            while (!g_reclaim_delivered.load() && qb::mono_now() < deadline)
                co_await c.sleep(1ms);
            if (!g_reclaim_delivered.load()) {
                qb::Main::stop();
                co_return;
            }
            try {
                if (auto chunk = co_await s.next())
                    g_reclaim_chunk.store(chunk->chunk);
            } catch (const std::exception &) {
                // leave the witness at -1: the assertion after join() reports it
            }
            g_reclaim_ran.store(true);
            qb::Main::stop();
        });
        co_return true;
    }
    void
    on(Feed &e) {
        (void) resolve_ask(e);
        g_reclaim_delivered.store(true);
    }
};

TEST(AskStream, ReclaimedWhileParkedNoUAF) {
    g_reclaim_ran.store(false);
    g_reclaim_delivered.store(false);
    g_reclaim_chunk.store(-1);
    qb::Main   main;
    const auto prod = main.addActor<DeferredProducer>(0);
    main.addActor<ReclaimConsumer>(0, prod);
    main.start(false);
    main.join(); // must not hang or crash — the reclaimed next() frame is never resumed by the chunk
    EXPECT_FALSE(main.hasError());
    EXPECT_TRUE(g_reclaim_ran.load()) << "the consumer coroutine must have run to completion";
    EXPECT_EQ(g_reclaim_chunk.load(), 42)
        << "the chunk never landed while the reclaimed frame was the registered waiter — the UAF path was not exercised";
}

// Every member of stream_next_awaiter<E> compiles: an explicit instantiation definition instantiates them all, the
// hook it links on the token included (QB-1284).
template struct qb::detail::stream_next_awaiter<Feed>;
