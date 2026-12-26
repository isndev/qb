/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/engine/core-stats.cpp
 * @brief `Actor::getCoreStats()`: what a core counts, and that every count conserves (Huly QB-162).
 *
 * The counters existed before 3.3 as per-pass values the idle policy read and then cleared, so a
 * cumulative figure did not exist to read; two of them also said something false. A cross-core
 * `send` / `reply` / `forward` goes straight into the peer's ring and no flush ever sees it, so it
 * was never counted as sent -- every reply of a two-core ping-pong was invisible -- and an
 * `EventQOS0` the flush dropped on backpressure was counted as SENT. What this file pins, each
 * count exact rather than "some":
 *
 *   - a two-core exchange: every `push` (published by the flush) and every `reply` (published
 *     directly) is counted sent once, every arrival received once, with its width in buckets;
 *   - the same exchange on ONE core sends nothing: same-core traffic is received, never sent;
 *   - an `EventQOS0` burst into a full mailbox conserves: published + dropped == produced, the
 *     peer receives exactly what was published, and each drop met a full mailbox once
 *     (`sends_blocked`) -- no system test covered the QoS-0 drop at all before this one;
 *   - a QoS-2 burst into a full mailbox loses nothing and reports the backpressure it met;
 *   - a `send`, `forward` or `reply` whose direct publication finds the peer's mailbox full is ONE
 *     blocked attempt, and the event, kept in the pipe, is delivered (Huly QB-356);
 *   - io callbacks are counted (a `defer()`ed one included), and only the core's own -- not those its
 *     thread's loop ran for an engine before it (Huly QB-357) -- and `loop_passes` is the pass number
 *     a `LoopEvent` carries.
 *
 * A counter moves AFTER the event it counts was handled, so a snapshot taken inside the handler
 * of the k-th arrival reads k - 1 received. The snapshots are written to globals and read after
 * `join()`, which orders them.
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/main.h>

namespace core_stats_test {

using namespace std::chrono_literals;

struct Ball : qb::Event {};
constexpr std::uint64_t kBallWidth = qb::allocator::getItemSize<Ball, EventBucket>();

qb::CoreStats g_initiator{};
qb::CoreStats g_responder{};

// Answers each ball in place: `reply()` publishes it straight into the initiator's ring when the
// initiator is on another core, and into this core's own queue when it is not.
class Responder : public qb::Actor {
    std::uint64_t _rounds;
    std::uint64_t _seen = 0;

public:
    explicit Responder(std::uint64_t rounds) noexcept
        : _rounds(rounds) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ball>(*this);
        co_return true;
    }
    void
    on(Ball &ball) {
        reply(ball);
        if (++_seen == _rounds) {
            g_responder = getCoreStats();
            kill();
        }
    }
};

// Serves each ball with a fresh `push` -- published by the flush on the next pass.
class Initiator : public qb::Actor {
    qb::ActorId   _peer;
    std::uint64_t _rounds;
    std::uint64_t _returned = 0;

public:
    Initiator(qb::ActorId peer, std::uint64_t rounds) noexcept
        : _peer(peer)
        , _rounds(rounds) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Ball>(*this);
        push<Ball>(_peer);
        co_return true;
    }
    void
    on(Ball const &) {
        if (++_returned == _rounds) {
            g_initiator = getCoreStats();
            kill();
            return;
        }
        push<Ball>(_peer);
    }
};

TEST(CoreStats, ACrossCoreExchangeCountsEveryPushAndEveryReply) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the exchange must cross a mailbox";
    constexpr std::uint64_t kRounds = 1000;
    g_initiator                     = {};
    g_responder                     = {};

    qb::Main   main;
    const auto responder = main.addActor<Responder>(1, kRounds);
    main.addActor<Initiator>(0, responder, kRounds);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    // The initiator, inside the handler of the last ball back: kRounds pushes published, the
    // returning balls received but for the one being handled.
    EXPECT_EQ(g_initiator.events_sent, kRounds);
    EXPECT_EQ(g_initiator.buckets_sent, kRounds * kBallWidth);
    EXPECT_EQ(g_initiator.events_received, kRounds - 1);
    EXPECT_EQ(g_initiator.buckets_received, (kRounds - 1) * kBallWidth);
    // The responder, after its last reply: every reply went straight into the initiator's ring
    // (one ball in flight cannot fill it), and none of them was counted before 3.3.
    EXPECT_EQ(g_responder.events_sent, kRounds) << "a direct cross-core reply must be counted as sent";
    EXPECT_EQ(g_responder.buckets_sent, kRounds * kBallWidth);
    EXPECT_EQ(g_responder.events_received, kRounds - 1);
    for (auto const *s : {&g_initiator, &g_responder}) {
        EXPECT_EQ(s->sends_blocked, 0u);
        EXPECT_EQ(s->events_dropped, 0u);
        EXPECT_GT(s->loop_passes, 0u);
    }
}

TEST(CoreStats, SameCoreTrafficIsReceivedAndNeverSent) {
    constexpr std::uint64_t kRounds = 1000;
    g_initiator                     = {};

    qb::Main   main;
    const auto responder = main.addActor<Responder>(0, kRounds);
    main.addActor<Initiator>(0, responder, kRounds);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    // Both actors share core 0: every ball the core handled is counted received -- kRounds to
    // the responder, kRounds - 1 back to the initiator so far -- and none of them left the core.
    EXPECT_EQ(g_initiator.events_sent, 0u);
    EXPECT_EQ(g_initiator.buckets_sent, 0u);
    EXPECT_EQ(g_initiator.events_received, 2 * kRounds - 1);
    EXPECT_EQ(g_initiator.buckets_received, (2 * kRounds - 1) * kBallWidth);
}

// --- a burst into a mailbox its consumer is not draining ----------------------------------------
// The sink blocks its own core inside the handler of `Hold`; the source, seeing it hold, pushes a
// burst four times the ring's capacity, then a self-addressed `Check`. The flush of the next pass
// meets the burst first and the `Check` is received after it, in the same pass: at `Check` the
// whole burst has been published or dropped. `Tally` then tells the sink how many were published.

// A producer's ring in a peer's mailbox holds `max_deliverable_buckets` (1023 with 64-byte buckets).
constexpr std::uint64_t kRing  = qb::detail::max_deliverable_buckets;
constexpr std::uint64_t kBurst = 4 * kRing;

struct Hold : qb::Event {};
struct Spark : qb::EventQOS0 {};
struct Load : qb::Event {};
struct Check : qb::Event {};
struct Tally : qb::Event {
    std::uint64_t published;
    explicit Tally(std::uint64_t n) noexcept
        : published(n) {}
};

std::atomic<bool> g_sink_holding{false};
std::atomic<bool> g_burst_checked{false}; // the source has read its counters after the burst: the sink lets its core go
std::uint64_t     g_sink_received = 0;
std::uint64_t     g_tally         = 0;
qb::CoreStats     g_burst_before{};
qb::CoreStats     g_burst_after{};

template <typename Burst>
class Sink : public qb::Actor {
    std::uint64_t _received = 0;

public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Hold>(*this);
        registerEvent<Burst>(*this);
        registerEvent<Tally>(*this);
        co_return true;
    }
    void
    on(Hold const &) {
        g_sink_holding.store(true, std::memory_order_release);
        // Blocks this core until the source has read its counters: its mailbox fills, and nothing drains it meanwhile.
        const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!g_burst_checked.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < give_up)
            std::this_thread::yield();
    }
    void
    on(Burst const &) {
        ++_received;
    }
    void
    on(Tally const &tally) {
        g_sink_received = _received;
        g_tally         = tally.published;
        kill();
    }
};

template <typename Burst>
class Source
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorId _sink;
    bool        _fired = false;

public:
    explicit Source(qb::ActorId sink) noexcept
        : _sink(sink) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Check>(*this);
        push<Hold>(_sink);
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &) override {
        if (_fired || !g_sink_holding.load(std::memory_order_acquire))
            return;
        _fired = true;
        unregisterCallback();
        g_burst_before = getCoreStats();
        for (std::uint64_t i = 0; i < kBurst; ++i)
            push<Burst>(_sink);
        push<Check>(id());
    }
    void
    on(Check const &) {
        g_burst_after = getCoreStats();
        g_burst_checked.store(true, std::memory_order_release);
        push<Tally>(_sink, g_burst_after.events_sent - g_burst_before.events_sent);
        kill();
    }
};

TEST(CoreStats, AQoS0BurstIntoAFullMailboxIsPublishedOrDroppedNeverBoth) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the burst must cross a mailbox";
    g_sink_holding.store(false);
    g_burst_checked.store(false);
    g_sink_received = g_tally = 0;
    g_burst_before = g_burst_after = {};

    qb::Main   main;
    const auto sink = main.addActor<Sink<Spark>>(1);
    main.addActor<Source<Spark>>(0, sink);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    const auto published = g_burst_after.events_sent - g_burst_before.events_sent;
    const auto dropped   = g_burst_after.events_dropped - g_burst_before.events_dropped;
    const auto blocked   = g_burst_after.sends_blocked - g_burst_before.sends_blocked;
    EXPECT_EQ(published + dropped, kBurst) << "every QoS-0 event is published or dropped, and counted once";
    EXPECT_GT(dropped, 0u) << "a burst four rings deep into a blocked core must overflow";
    EXPECT_LE(published, kRing) << "no more than one ring's worth can have been published into a blocked core";
    EXPECT_EQ(blocked, dropped) << "each drop met a full mailbox exactly once";
    EXPECT_EQ(g_tally, published);
    EXPECT_EQ(g_sink_received, published) << "the sink receives exactly what was counted published";
}

TEST(CoreStats, AQoS2BurstIntoAFullMailboxLosesNothingAndReportsTheBackpressure) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the burst must cross a mailbox";
    g_sink_holding.store(false);
    g_burst_checked.store(false);
    g_sink_received = g_tally = 0;
    g_burst_before = g_burst_after = {};

    qb::Main   main;
    const auto sink = main.addActor<Sink<Load>>(1);
    main.addActor<Source<Load>>(0, sink);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    // A QoS-2 event is retried until it goes: at `Check` some of the burst may still be queued,
    // so the conservation is read at the sink, which drains everything before `Tally`.
    EXPECT_EQ(g_sink_received, kBurst) << "nothing is dropped on backpressure but an EventQOS0";
    EXPECT_EQ(g_burst_after.events_dropped - g_burst_before.events_dropped, 0u);
    EXPECT_GT(g_burst_after.sends_blocked - g_burst_before.sends_blocked, 0u)
        << "a burst four rings deep into a blocked core must meet a full mailbox";
}

// --- a direct publication into a full mailbox (Huly QB-356) ---------------------------------------
// `send`, `reply` and `forward` publish straight into the peer's ring; when that ring is full, the
// event goes to the outbound pipe and the flush delivers it later. The refused attempt met a full
// mailbox exactly as a refused flush does, and `sends_blocked` counts every such attempt -- until 3.3 it
// counted the flush's alone. The sink holds its core while the source fills the ring with a QoS-0
// burst (the flush drops what does not fit), then the source measures each direct path around its one
// call. The sink lets its core go only after the last measurement, so the ring stays full throughout;
// the two QoS-2 events that waited in the pipe -- the forward and the reply -- are delivered after.

struct Relay : qb::Event {};
struct Volley : qb::Event {};

std::atomic<bool> g_direct_filled{false}; // send<> and forward() are measured: the sink serves its volley
std::atomic<bool> g_direct_done{false};   // the reply is measured: the sink lets its core go
std::atomic<bool> g_direct_stuck{false};  // a handshake never came: reported, never waited on forever
std::uint64_t     g_dropped_at_fill       = 0;
std::uint64_t     g_send_blocked_delta    = 0;
std::uint64_t     g_forward_blocked_delta = 0;
std::uint64_t     g_reply_blocked_delta   = 0;
int               g_sink_relays           = 0;
int               g_sink_volleys          = 0;

// The handshakes are deadlock guards, never an ordering oracle: the order is the pass's.
void
await_flag(std::atomic<bool> const &flag) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!flag.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() > deadline) {
            g_direct_stuck.store(true);
            return;
        }
        std::this_thread::yield();
    }
}

class DirectSink : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Hold>(*this);
        registerEvent<Spark>(*this);
        registerEvent<Relay>(*this);
        registerEvent<Volley>(*this);
        co_return true;
    }
    void
    on(Hold const &hold) {
        g_sink_holding.store(true, std::memory_order_release);
        await_flag(g_direct_filled);
        send<Volley>(hold.getSource()); // into the source's own ring, which is empty: published at once
        await_flag(g_direct_done);      // this core drains nothing until the reply is measured
    }
    void
    on(Spark const &) {}
    void
    on(Relay const &) {
        ++g_sink_relays;
        leave_when_served();
    }
    void
    on(Volley const &) {
        ++g_sink_volleys;
        leave_when_served();
    }

private:
    void
    leave_when_served() {
        if (g_sink_relays >= 1 && g_sink_volleys >= 1)
            kill();
    }
};

class DirectSource
    : public qb::Actor
    , public qb::ICallback {
    qb::ActorId _sink;
    int         _step = 0;

public:
    explicit DirectSource(qb::ActorId sink) noexcept
        : _sink(sink) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Relay>(*this);
        registerEvent<Volley>(*this);
        push<Hold>(_sink);
        registerCallback(*this);
        co_return true;
    }
    // Pass k: the burst and a self-addressed Relay. Pass k+1: the flush fills the sink's ring and drops
    // the rest of the burst, the receive hands over the Relay (forwarded), then this tick sends.
    void
    on(qb::LoopEvent const &) override {
        if (_step == 0) {
            if (!g_sink_holding.load(std::memory_order_acquire))
                return;
            for (std::uint64_t i = 0; i < kRing + 64; ++i)
                push<Spark>(_sink);
            push<Relay>(id());
            _step = 1;
            return;
        }
        if (_step != 1)
            return;
        _step             = 2;
        g_dropped_at_fill = getCoreStats().events_dropped;
        const auto before = getCoreStats().sends_blocked;
        send<Spark>(_sink);
        g_send_blocked_delta = getCoreStats().sends_blocked - before;
        unregisterCallback();
        g_direct_filled.store(true, std::memory_order_release);
    }
    void
    on(Relay &relay) {
        const auto before = getCoreStats().sends_blocked;
        forward(_sink, relay);
        g_forward_blocked_delta = getCoreStats().sends_blocked - before;
    }
    void
    on(Volley &volley) {
        const auto before = getCoreStats().sends_blocked;
        reply(volley);
        g_reply_blocked_delta = getCoreStats().sends_blocked - before;
        g_direct_done.store(true, std::memory_order_release);
        kill(); // the forward and the reply wait in this core's pipe: its shutdown drain delivers them
    }
};

TEST(CoreStats, ADirectPublicationRefusedByAFullMailboxIsOneBlockedAttempt) {
    if (std::thread::hardware_concurrency() < 2u)
        GTEST_SKIP() << "requires-multicore: the publications must cross a mailbox";
    g_sink_holding.store(false);
    g_direct_filled.store(false);
    g_direct_done.store(false);
    g_direct_stuck.store(false);
    g_dropped_at_fill = g_send_blocked_delta = g_forward_blocked_delta = g_reply_blocked_delta = 0;
    g_sink_relays = g_sink_volleys = 0;

    qb::Main   main;
    const auto sink = main.addActor<DirectSink>(1);
    main.addActor<DirectSource>(0, sink);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());
    ASSERT_FALSE(g_direct_stuck.load()) << "a handshake between the two cores never came";

    EXPECT_GE(g_dropped_at_fill, 64u) << "the burst must have filled the sink's ring before the measurements";
    EXPECT_EQ(g_send_blocked_delta, 1u) << "send<E>() whose direct publication found the mailbox full is one blocked attempt";
    EXPECT_EQ(g_forward_blocked_delta, 1u) << "forward() into a full mailbox is one blocked attempt";
    EXPECT_EQ(g_reply_blocked_delta, 1u) << "reply() into a full mailbox is one blocked attempt";
    EXPECT_EQ(g_sink_relays, 1) << "the refused forward waited in the pipe and was delivered";
    EXPECT_EQ(g_sink_volleys, 1) << "the refused reply waited in the pipe and was delivered";
}

// --- io callbacks and passes --------------------------------------------------------------------

std::atomic<bool> g_deferred_ran{false};
qb::CoreStats     g_io_before{};
qb::CoreStats     g_io_after{};
std::uint64_t     g_io_iteration = 0;

class IoProbe
    : public qb::Actor
    , public qb::ICallback {
public:
    qb::io::async::task<bool>
    onInit() override {
        g_io_before = getCoreStats();
        // Captures nothing the actor owns: it only flips a global.
        qb::io::async::defer([] { g_deferred_ran.store(true, std::memory_order_relaxed); });
        registerCallback(*this);
        co_return true;
    }
    void
    on(qb::LoopEvent const &ev) override {
        if (!g_deferred_ran.load(std::memory_order_relaxed))
            return;
        g_io_after     = getCoreStats();
        g_io_iteration = ev.iteration;
        kill();
    }
};

TEST(CoreStats, IoCallbacksAndPassesAreCounted) {
    g_deferred_ran.store(false);
    g_io_before = g_io_after = {};
    g_io_iteration           = 0;

    qb::Main main;
    main.addActor<IoProbe>(0);
    main.start(false);
    main.join();
    ASSERT_FALSE(main.hasError());

    EXPECT_GE(g_io_after.io_events, g_io_before.io_events + 1) << "the deferred callback is an io event of this core";
    EXPECT_EQ(g_io_after.loop_passes, g_io_iteration) << "loop_passes is the pass number a LoopEvent carries";
    EXPECT_GT(g_io_after.loop_passes, g_io_before.loop_passes);
}

// A synchronous engine's last core runs on the calling thread, whose io loop outlives the engine: the
// loop's lifetime count is the THREAD's history, and until 3.3 `io_events` copied it (Huly QB-357), so
// every engine after the first on a thread reported the io callbacks of those before it. The count is
// the core's own: none before its first io callback, whatever the thread ran earlier. The second round
// is the witness, whatever ran on this thread before the test; the asynchronous round, on a fresh
// worker thread, is the control that always held.
TEST(CoreStats, ACoreCountsOnlyItsOwnIoCallbacksOnAReusedThread) {
    for (int round = 0; round < 3; ++round) {
        g_deferred_ran.store(false);
        g_io_before = g_io_after = {};
        qb::Main main;
        main.addActor<IoProbe>(0);
        main.start(round == 2); // the last round on a worker thread
        main.join();
        ASSERT_FALSE(main.hasError());
        EXPECT_EQ(g_io_before.io_events, 0u) << "round " << round << ": a core that has run no io callback yet counts none";
        EXPECT_GE(g_io_after.io_events, 1u) << "round " << round << ": the deferred callback is counted";
    }
}

} // namespace core_stats_test
