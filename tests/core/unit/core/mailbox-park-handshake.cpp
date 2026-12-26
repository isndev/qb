/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/mailbox-park-handshake.cpp
 * @brief `SharedCoreCommunication::Mailbox::wait()` / `notify()` — the park/unpark handshake.
 *
 * The 3.0 form was `cv.wait_for(lk, latency)` with no predicate and `notify_all()` without the
 * mutex. An enqueue landing between the consumer's empty drain and its registration on the
 * condition variable was never seen, and the core slept the whole `latency`: measured on a
 * two-core ping-pong, 246–293 lost wakeups per 300 000 messages on Linux (1 ms each) and
 * 48–2849 on Windows, where MSVC's `wait_for` rounds up to the 15.6 ms scheduler tick (~13 ms
 * each, 50–95 % of all wait time). The handshake is now a Dekker pair over a `_parked` flag with
 * `seq_cst` fences on both sides, the producer taking the mutex before it notifies, and the
 * wait re-checking `has_data()` as its predicate. What this file pins:
 *
 *   - `wait()` returns at once when data is already published, and after `latency` when nothing
 *     arrives (bounded on both sides: the timeout is a real timeout, not a spin);
 *   - at latency 0 `wait()` returns at once and `notify()` is only its fence — a spin-mode
 *     mailbox never parks and never touches the mutex;
 *   - `mpsc::has_data()` sees an item on ANY producer ring and nothing on an empty set;
 *   - two threads bouncing one item between two mailboxes, parking on EVERY hop (the most
 *     adversarial cadence for the race) with a latency far above the cost of a hop, never leave
 *     a published item unread for half that latency: a lost wakeup leaves it the whole of it;
 *   - one park lasts a second at most, whatever the latency, on the condition variable and in the io loop (QB-1227).
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>
#include <qb/main.h>

namespace mailbox_park_handshake_test {

using namespace std::chrono_literals;
using Mailbox = qb::SharedCoreCommunication::Mailbox;
using Clock   = std::chrono::steady_clock;

constexpr std::size_t kProducers = 2;

EventBucket
bucket(std::uint32_t const tag) {
    EventBucket b{};
    b.__raw__[0] = tag;
    return b;
}

/// How long `call()` lasts: the shortest of up to three calls, the first one below `bound` being the last. A host that
/// stops this thread lengthens one call; a call that blocks past `bound` does so every time.
template <typename Call>
Clock::duration
shortest(Clock::duration const bound, Call &&call) {
    auto best = Clock::duration::max();
    for (int i = 0; i < 3 && best >= bound; ++i) {
        const auto t0 = Clock::now();
        call();
        best = std::min<Clock::duration>(best, Clock::now() - t0);
    }
    return best;
}

// ---- the two halves, alone ------------------------------------------------------------------

TEST(MailboxParkHandshake, WaitReturnsAtOnceWhenDataIsAlreadyPublished) {
    Mailbox    mb(kProducers, 200ms, 0us);
    const auto b = bucket(1);
    ASSERT_EQ(mb.enqueue(1, &b, 1), 1u);
    EXPECT_TRUE(mb.has_data());
    EXPECT_LT(shortest(100ms, [&] { mb.wait(); }), 100ms) << "a wait with data published must not block";
}

TEST(MailboxParkHandshake, WaitTimesOutAtLatencyWhenNothingArrives) {
    Mailbox    mb(kProducers, 30ms, 0us);
    const auto elapsed = shortest(2s, [&] { mb.wait(); });
    EXPECT_GE(elapsed, 25ms) << "the wait is a real park, not a spin"; // MSVC rounds to ms
    EXPECT_LT(elapsed, 2s) << "and the timeout is honoured";
}

TEST(MailboxParkHandshake, ZeroLatencyIsSpinModeAndNeverParks) {
    Mailbox mb(kProducers, 0ns, 0us);
    EXPECT_EQ(mb.getLatency(), 0ns);
    const auto elapsed = shortest(100ms, [&] {
        for (int i = 0; i < 1000; ++i) {
            mb.wait();
            mb.notify(); // only the fence: no park was announced, nothing to wake
        }
    });
    EXPECT_LT(elapsed, 100ms) << "a spin-mode mailbox never parks";
}

TEST(MailboxParkHandshake, ConfigIsCarried) {
    Mailbox mb(kProducers, 250us, 50us);
    EXPECT_EQ(mb.getLatency(), 250us);
    EXPECT_EQ(mb.getIdleSpin(), 50us);
}

TEST(MailboxParkHandshake, HasDataSeesAnyProducerRing) {
    Mailbox mb(kProducers, 1ms, 0us);
    EXPECT_FALSE(mb.has_data());
    const auto b = bucket(7);
    ASSERT_EQ(mb.enqueue(kProducers - 1, &b, 1), 1u); // the LAST ring, not the first
    EXPECT_TRUE(mb.has_data());
    EventBucket out[1];
    ASSERT_EQ(mb.dequeue(out, 1), 1u);
    EXPECT_FALSE(mb.has_data());
}

// ---- the race, hammered -----------------------------------------------------------------------

/// One ping-pong of 40 000 hops each way, both threads parking on every empty poll. Returns how many items stood published
/// for half the latency or more before their consumer read them. The age is taken from the item's own stamp, so a
/// producer that is late makes no wait look long.
int
late_reads() {
    constexpr auto kLatency = 250ms;
    constexpr int  kHops    = 40000;

    Mailbox to_b(kProducers, kLatency, 0us); // A → B
    Mailbox to_a(kProducers, kLatency, 0us); // B → A

    std::atomic<std::int64_t> sent_to_b{0}, sent_to_a{0}; // when the item in flight was published
    std::atomic<int>          reads{0}, late{0};
    auto const                now = [] {
        return Clock::now().time_since_epoch().count();
    };
    auto const send = [&](Mailbox &out, std::atomic<std::int64_t> &sent, std::size_t const producer, std::uint32_t const tag) {
        const auto b = bucket(tag);
        sent.store(now(), std::memory_order_relaxed); // the ring's release publishes it with the item
        ASSERT_EQ(out.enqueue(producer, &b, 1), 1u);
        out.notify();
    };
    auto const read = [&](Mailbox &in, std::atomic<std::int64_t> const &sent) {
        EventBucket item[1];
        while (in.dequeue(item, 1) == 0) {
            if (late.load(std::memory_order_relaxed) < 3)
                in.wait(); // park on EVERY empty poll: the adversarial cadence
            else
                std::this_thread::yield(); // the verdict is in: end without a park a hop
        }
        ++reads;
        if (Clock::duration{now() - sent.load(std::memory_order_relaxed)} >= kLatency / 2)
            ++late;
    };

    std::thread b([&] {
        for (int i = 0; i < kHops; ++i) {
            read(to_b, sent_to_b);
            send(to_a, sent_to_a, 1, static_cast<std::uint32_t>(i));
        }
    });
    for (int i = 0; i < kHops; ++i) {
        send(to_b, sent_to_b, 0, static_cast<std::uint32_t>(i));
        read(to_a, sent_to_a);
    }
    b.join();

    EXPECT_EQ(reads.load(), 2 * kHops);
    return late.load();
}

TEST(MailboxParkHandshake, PingPongParkingOnEveryHopNeverLosesAWakeup) {
    // A lost wakeup leaves the item unread for the whole latency; a hop costs microseconds. A thread the host stops with an
    // item on its way leaves it unread too, once a stop: one late read or two ask for the ping-pong again, and a round
    // without any is the verdict. A handshake that loses wakeups loses scores of them a round: no round of it is clean.
    int late = late_reads();
    for (int again = 0; again < 2 && late > 0 && late < 3; ++again)
        late = late_reads();
    EXPECT_EQ(late, 0) << "an item stood published for half the latency with its consumer parked: a lost wakeup";
}

// ---- one park's ceiling (Huly QB-1227) ----------------------------------------------------------

// `Main::stop()` wakes no parked core: it only advances counters, to stay safe in a signal handler. A park longer than a
// second would hold a stop for its whole length, so one park lasts a second at most, whatever the latency.
TEST(MailboxParkHandshake, AParkLastsASecondAtMostWhateverTheLatency) {
    Mailbox    mb(kProducers, 20s, 0us);
    const auto elapsed = shortest(3s, [&] { mb.wait(); });
    EXPECT_GE(elapsed, 900ms) << "the park is a real one, a second long";
    EXPECT_LT(elapsed, 3s) << "a park of a 20 s latency outlasted a second";
}

TEST(MailboxParkHandshake, AParkOfTheLongestLatencyLastsASecondInsteadOfReturningAtOnce) {
    // `qb::duration::max()`: the park's end overflowed the clock and it returned at once -- a core given that latency
    // polled, 28 million passes a second on an M4.
    Mailbox    mb(kProducers, qb::duration::max(), 0us);
    const auto elapsed = shortest(3s, [&] { mb.wait(); });
    EXPECT_GE(elapsed, 900ms) << "the park returned at once: a core with this latency polls";
    EXPECT_LT(elapsed, 3s);
}

TEST(MailboxParkHandshake, AParkUnderASecondLastsItsLatency) {
    // The positive control: the ceiling leaves a latency under a second alone.
    Mailbox    mb(kProducers, 300ms, 0us);
    const auto elapsed = shortest(900ms, [&] { mb.wait(); });
    EXPECT_GE(elapsed, 250ms) << "a 300 ms park ended early"; // MSVC rounds to ms
    EXPECT_LT(elapsed, 900ms) << "a 300 ms park lasted the ceiling instead";
}

TEST(MailboxParkHandshake, ALoopParkLastsASecondAtMostWhateverTheLatency) {
    // The park inside the io loop. libev bounds one blocking poll at 0.743 s of its own, except where it watches for time
    // jumps with a timerfd (Linux, `QB_EV_USE_TIMERFD`): there the poll blocked up to the cap, 20 s here.
    Mailbox    mb(kProducers, 20s, 0us);
    auto      &loop    = qb::io::async::listener::current;
    const auto elapsed = shortest(3s, [&] { (void) mb.wait(loop); });
    EXPECT_GE(elapsed, 500ms) << "the loop park is a real one: libev's own bound is 0.743 s, the ceiling 1 s";
    EXPECT_LT(elapsed, 3s) << "a loop park of a 20 s latency outlasted a second";
}

} // namespace mailbox_park_handshake_test
