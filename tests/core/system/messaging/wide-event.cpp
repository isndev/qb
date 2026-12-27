/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/messaging/wide-event.cpp
 * @brief An event wider than its header can say is walked over, delivered, copied and destroyed as any other (Huly QB-1387).
 *
 * The header of an event holds its width, in buckets of `QB_LOCKFREE_EVENT_BUCKET_BYTES`, in 16 bits. Until 3.4
 * `Pipe::allocated_push` stored there the low 16 bits of a wider one:
 *   - 65 536 buckets read 0: the flush to another core dropped the event and all that was queued behind it, and no walk ran its
 *     destructor;
 *   - 65 537 buckets read 1: the next bucket, the event's own payload, was taken for the header of the next event -- delivered,
 *     published to another core, destroyed.
 *
 * Every case queues such an event between two small ones and reads what became of the three: on the same core and towards
 * another one, answered and forwarded, broadcast, held for an actor in its asynchronous `onInit()`, and left in the pipe when
 * the engine ends. The payload of the wide event is the image of a small one, `Decoy`, repeated in each bucket: whatever takes
 * it for an event is seen, as a `Decoy` received or destroyed that nobody sent.
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>
#include <qb/actor.h>
#include <qb/main.h>

namespace {

using namespace std::chrono_literals;

constexpr std::size_t kBucket = QB_LOCKFREE_EVENT_BUCKET_BYTES;
constexpr std::size_t kRing   = 65535u / kBucket; // what a mailbox ring holds: a wider event crosses to no other core

// --- what became of each event ----------------------------------------------------------------------------------------------

std::array<std::atomic<int>, 8192> g_destroyed; // destructor runs, by serial number
std::atomic<int>                   g_constructed;
std::atomic<int>                   g_forged; // payload octets taken for an event: received, or destroyed

struct Serial {
    int n;
    explicit Serial(int const serial) noexcept
        : n(serial) {
        g_constructed.fetch_add(1, std::memory_order_relaxed);
    }
    Serial(Serial const &)            = delete;
    Serial &operator=(Serial const &) = delete;
    ~Serial() {
        g_destroyed[static_cast<std::size_t>(n)].fetch_add(1, std::memory_order_relaxed);
    }
};

struct Decoy : qb::Event {
    bool forged = false;
    ~Decoy() {
        g_forged.fetch_add(forged, std::memory_order_relaxed);
    }
};

struct Small : qb::Event {
    Serial serial;
    explicit Small(int const n) noexcept
        : serial(n) {}
};

struct Wide : qb::Event {
    Serial      serial;
    int         hops = 0;
    std::size_t payload; // octets behind the event: its header's width does not always say it
    Wide(int const n, std::size_t const bytes) noexcept
        : serial(n)
        , payload(bytes) {}

    [[nodiscard]] unsigned char *
    data() noexcept {
        return reinterpret_cast<unsigned char *>(this) + sizeof(Wide);
    }
    // The last octet is the last hop's, so that a copy cut short is not mistaken for a whole one.
    void
    stamp() noexcept {
        data()[payload - 1] = static_cast<unsigned char>(++hops);
    }
    [[nodiscard]] bool
    whole() noexcept {
        auto const *const p = data();
        return p[payload - 1] == static_cast<unsigned char>(hops) && std::memcmp(p, p + kBucket, payload - 2 * kBucket) == 0;
    }
};
static_assert(sizeof(Decoy) == kBucket && sizeof(Small) == kBucket && sizeof(Wide) % kBucket == 0);

// A type cannot be so wide itself: `push`, `send`, `broadcast`, `build_event` and both doors of a `Pipe` refuse it when they are
// compiled (`routing_safe_type_id`). What `allocated_push` adds behind an event is all that takes it past its header's 16 bits.
struct WideByItsType : qb::Event {
    char data[65536 * kBucket + 1];
};
static_assert(qb::allocator::getItemSize<WideByItsType, EventBucket>() > 65535 && !qb::detail::event_fits_ring<WideByItsType>);

// Queues a wide event of `buckets` in all, its payload the image of an event for the same actor.
void
push_wide(qb::Pipe const &pipe, int const serial, std::size_t const buckets) {
    std::array<unsigned char, kBucket> image;
    Decoy                             &sent = pipe.push<Decoy>();
    sent.forged                             = true;
    std::memcpy(image.data(), static_cast<void const *>(&sent), image.size());
    sent.forged               = false;
    const std::size_t payload = buckets * kBucket - sizeof(Wide);
    Wide             &wide    = pipe.allocated_push<Wide>(payload, serial, payload);
    for (std::size_t at = 0; at < payload; at += kBucket)
        std::memcpy(wide.data() + at, image.data(), image.size());
    wide.stamp();
}

void
push_three(qb::Pipe const &pipe, std::size_t const buckets) {
    pipe.push<Small>(1);
    push_wide(pipe, 2, buckets);
    pipe.push<Small>(3);
}

std::mutex                  g_mutex;
std::vector<qb::DeadLetter> g_letters;

void
record(qb::DeadLetter const &letter) {
    std::lock_guard const lock(g_mutex);
    g_letters.push_back(letter);
}
template <typename E>
std::size_t
letters_of(qb::DeadLetterReason const reason) {
    return static_cast<std::size_t>(
        std::ranges::count_if(g_letters, [reason](auto const &l) { return l.reason == reason && l.event_id == qb::Event::type_to_id<E>(); }));
}

// What `Receiver`s saw, each written by its core's thread and read after join().
std::vector<int> g_order;
std::uint64_t    g_buckets; // counted by the core between the first event and the last
bool             g_whole;
bool             g_gave_up;

void
reset() {
    for (auto &n : g_destroyed)
        n.store(0, std::memory_order_relaxed);
    g_constructed.store(0);
    g_forged.store(0);
    g_letters.clear();
    g_order.clear();
    g_buckets = 0;
    g_whole   = true;
    g_gave_up = false;
}

// Every event numbered from 1 to `last` destroyed once, as many as were constructed, and nothing that was no event.
void
expect_destroyed_once(int const last) {
    for (int n = 1; n <= last; ++n)
        ASSERT_EQ(g_destroyed[static_cast<std::size_t>(n)].load(), 1) << "destructor runs of event " << n << " of " << last;
    EXPECT_EQ(g_constructed.load(), last);
    int destroyed = 0;
    for (auto const &n : g_destroyed)
        destroyed += n.load();
    EXPECT_EQ(destroyed, g_constructed.load());
    EXPECT_EQ(g_forged.load(), 0) << "the payload of the wide event was taken for events";
}

// An actor that a lost event cannot keep alive.
class Bounded
    : public qb::Actor
    , public qb::ICallback {
    const qb::mono_time _give_up = qb::mono_now() + 10s;

public:
    void
    on(qb::LoopEvent const &) override {
        if (qb::mono_now() < _give_up)
            return;
        g_gave_up = true;
        kill();
    }
};

// Takes the three events, `_rounds` times, and ends with the last one.
class Receiver : public Bounded {
    int           _rounds;
    std::uint64_t _before = 0;

public:
    explicit Receiver(int const rounds = 1)
        : _rounds(rounds) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Small>(*this);
        registerEvent<Wide>(*this);
        registerEvent<Decoy>(*this);
        registerCallback(*this);
        co_return true;
    }
    using Bounded::on;
    void
    on(Decoy const &event) {
        g_forged.fetch_add(event.forged, std::memory_order_relaxed);
    }
    virtual void
    on(Small &event) {
        g_order.push_back(event.serial.n);
        const auto received = getCoreStats().buckets_received; // this event is not in it yet
        if (event.serial.n == 1)
            _before = received;
        g_buckets = received - _before;
        if (event.serial.n == 3 && --_rounds == 0)
            kill();
    }
    virtual void
    on(Wide &event) {
        g_order.push_back(event.serial.n);
        if (event.getSource().index() == getIndex()) // a wide event of another core has no payload here to be read
            g_whole = g_whole && event.whole();
    }
};

class Sender : public qb::Actor {
    const qb::ActorId _to;
    const std::size_t _buckets;

public:
    Sender(qb::ActorId to, std::size_t buckets)
        : _to(to)
        , _buckets(buckets) {}
    qb::io::async::task<bool>
    onInit() override {
        push_three(getPipe(_to), _buckets);
        kill();
        co_return true;
    }
};

bool
one_cpu() {
    return std::thread::hardware_concurrency() < 2u;
}

class WideEvent : public testing::TestWithParam<std::size_t> {
protected:
    void
    SetUp() override {
        reset();
    }
};

INSTANTIATE_TEST_SUITE_P(Buckets, WideEvent, testing::Values(65535u, 65536u, 65537u, 131072u + 3u),
                         [](auto const &width) { return std::to_string(width.param); });

const std::vector<int> kAll{1, 2, 3};
const std::vector<int> kSmallOnes{1, 3};

// --- the same core: nothing there limits the width of an event --------------------------------------------------------------

TEST_P(WideEvent, IsDeliveredOnItsOwnCore) {
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto to = main.addActor<Receiver>(0);
        main.addActor<Sender>(0, to, GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up);
    EXPECT_EQ(g_order, kAll);
    EXPECT_TRUE(g_whole);
    EXPECT_EQ(g_buckets, GetParam() + 2) << "the first event, the image of the payload, the wide event";
    EXPECT_EQ(g_letters.size(), 0u);
    expect_destroyed_once(3);
}

TEST_P(WideEvent, IsBroadcastOnItsOwnCore) {
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        main.addActor<Receiver>(0);
        main.addActor<Receiver>(0);
        main.addActor<Sender>(0, qb::BroadcastId(0), GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up);
    EXPECT_EQ(g_order, (std::vector{1, 1, 2, 2, 3, 3}));
    EXPECT_TRUE(g_whole);
    EXPECT_EQ(g_letters.size(), 0u);
    expect_destroyed_once(3);
}

// --- another core: too wide for its mailbox, as from `kRing + 1` buckets on -------------------------------------------------

TEST_P(WideEvent, IsReportedOversizeTowardsAnotherCore) {
    if (one_cpu())
        GTEST_SKIP() << "requires-multicore: the event must leave its core";
    qb::ActorId to;
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        to = main.addActor<Receiver>(1);
        main.addActor<Sender>(0, to, GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up) << "what was queued behind the wide event is lost";
    EXPECT_EQ(g_order, kSmallOnes);
    ASSERT_EQ(g_letters.size(), 1u);
    EXPECT_EQ(letters_of<Wide>(qb::DeadLetterReason::oversize), 1u);
    EXPECT_EQ(g_letters.front().destination, to);
    expect_destroyed_once(3);
}

// --- an event on its way again: the copy is as wide as what it copies -------------------------------------------------------

enum class Again { reply, push_reply, forward, push_forward };

// Sends each event on, once: back to who sent it, or to `_next`.
class Relay : public Receiver {
    const Again       _how;
    const qb::ActorId _next;

    template <typename E>
    void
    pass_on(E &event) {
        switch (_how) {
            case Again::reply:
                return reply(event);
            case Again::push_reply:
                return push_reply(event);
            case Again::forward:
                return forward(_next, event);
            case Again::push_forward:
                return push_forward(_next, event);
        }
    }

public:
    Relay(Again how, qb::ActorId next)
        : _how(how)
        , _next(next) {}
    void
    on(Small &event) override {
        if (event.serial.n == 3)
            kill();
        pass_on(event);
    }
    void
    on(Wide &event) override {
        g_whole = g_whole && event.whole();
        event.stamp();
        pass_on(event);
    }
};

class Asker : public Receiver {
    const qb::ActorId _to;
    const std::size_t _buckets;

public:
    Asker(qb::ActorId to, std::size_t buckets)
        : _to(to)
        , _buckets(buckets) {}
    qb::io::async::task<bool>
    onInit() override {
        push_three(getPipe(_to), _buckets);
        co_return co_await Receiver::onInit();
    }
};

TEST_P(WideEvent, IsAnsweredAndForwardedOnItsOwnCore) {
    for (auto const how : {Again::reply, Again::push_reply, Again::forward, Again::push_forward}) {
        SCOPED_TRACE(static_cast<int>(how));
        reset();
        {
            qb::Main main;
            main.core(0).setDeadLetterHandler(&record);
            if (how == Again::reply || how == Again::push_reply) {
                const auto relay = main.addActor<Relay>(0, how, qb::ActorId{});
                main.addActor<Asker>(0, relay, GetParam());
            } else {
                const auto to    = main.addActor<Receiver>(0);
                const auto relay = main.addActor<Relay>(0, how, to);
                main.addActor<Sender>(0, relay, GetParam());
            }
            main.start(false);
            main.join();
            ASSERT_FALSE(main.hasError());
        }
        EXPECT_FALSE(g_gave_up);
        EXPECT_EQ(g_order, kAll);
        EXPECT_TRUE(g_whole);
        EXPECT_EQ(g_letters.size(), 0u);
        expect_destroyed_once(3);
    }
}

TEST_P(WideEvent, IsReportedOversizeWhenForwardedToAnotherCore) {
    if (one_cpu())
        GTEST_SKIP() << "requires-multicore: the event must leave its core";
    for (auto const how : {Again::forward, Again::push_forward}) {
        SCOPED_TRACE(static_cast<int>(how));
        reset();
        {
            qb::Main main;
            main.core(0).setDeadLetterHandler(&record);
            const auto to    = main.addActor<Receiver>(1);
            const auto relay = main.addActor<Relay>(0, how, to);
            main.addActor<Sender>(0, relay, GetParam());
            main.start(false);
            main.join();
            ASSERT_FALSE(main.hasError());
        }
        EXPECT_FALSE(g_gave_up) << "what was queued behind the wide event is lost";
        EXPECT_EQ(g_order, kSmallOnes);
        EXPECT_TRUE(g_whole);
        ASSERT_EQ(g_letters.size(), 1u);
        EXPECT_EQ(letters_of<Wide>(qb::DeadLetterReason::oversize), 1u);
        expect_destroyed_once(3);
    }
}

// The two forms that copy an event and leave it to its owner. `Plain` has nothing to destroy: both copies are the engine's.
struct Plain : qb::Event {
    int         hops = 0;
    std::size_t payload;
    explicit Plain(std::size_t const bytes) noexcept
        : payload(bytes) {}
    [[nodiscard]] unsigned char *
    last() noexcept {
        return reinterpret_cast<unsigned char *>(this) + sizeof(Plain) + payload - 1;
    }
};
static_assert(std::is_trivially_destructible_v<Plain>);

class CopiesItself : public Bounded {
    const std::size_t _payload;

public:
    static inline std::vector<int> hops;

    explicit CopiesItself(std::size_t const buckets)
        : _payload(buckets * kBucket - sizeof(Plain)) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Plain>(*this);
        registerCallback(*this);
        auto &event   = getPipe(id()).allocated_push<Plain>(_payload, _payload);
        *event.last() = 0;
        co_return true;
    }
    using Bounded::on;
    void
    on(Plain &event) {
        g_whole = g_whole && *event.last() == static_cast<unsigned char>(event.hops);
        hops.push_back(event.hops++);
        *event.last() = static_cast<unsigned char>(event.hops);
        if (event.hops == 1) {
            EXPECT_FALSE(try_send(event)) << "no mailbox takes it";
            send(event);
        } else if (event.hops == 2)
            push(event);
        else {
            EXPECT_EQ(getCoreStats().buckets_sent, 0u) << "it never left its core";
            kill();
        }
    }
};

TEST_P(WideEvent, IsCopiedWhole) {
    CopiesItself::hops.clear();
    {
        qb::Main main;
        main.addActor<CopiesItself>(0, GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up);
    EXPECT_EQ(CopiesItself::hops, (std::vector{0, 1, 2}));
    EXPECT_TRUE(g_whole);
}

// --- an actor still in its asynchronous onInit(): the event is kept aside, then delivered or dropped with it ----------------

struct AllSent : qb::Event {}; // a broadcast is not kept aside

class Late : public Receiver {
    const bool        _succeeds;
    const qb::ActorId _next;
    bool              _all_sent = false;

public:
    Late(bool succeeds, qb::ActorId next)
        : _succeeds(succeeds)
        , _next(next) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<AllSent>(*this);
        co_await Receiver::onInit();
        for (auto const give_up = qb::mono_now() + 10s; !_all_sent && qb::mono_now() < give_up;)
            co_await context().sleep(1ms);
        co_return _succeeds;
    }
    void
    on(AllSent const &) {
        _all_sent = true;
    }
    using Receiver::on;
    void
    on(Small &event) override {
        if (event.serial.n == 3)
            kill();
        push_forward(_next, event);
    }
    void
    on(Wide &event) override { // out of the copy that was kept aside
        g_whole = g_whole && event.whole();
        event.stamp();
        push_forward(_next, event);
    }
};

class Early : public qb::Actor {
    const qb::ActorId _to;
    const std::size_t _buckets;

public:
    Early(qb::ActorId to, std::size_t buckets)
        : _to(to)
        , _buckets(buckets) {}
    qb::io::async::task<bool>
    onInit() override {
        push_three(getPipe(_to), _buckets);
        push<AllSent>(qb::BroadcastId(0));
        kill();
        co_return true;
    }
};

TEST_P(WideEvent, IsKeptForAnActorThatIsNotReady) {
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto next = main.addActor<Receiver>(0);
        const auto late = main.addActor<Late>(0, true, next);
        main.addActor<Early>(0, late, GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up);
    EXPECT_EQ(g_order, kAll);
    EXPECT_TRUE(g_whole);
    EXPECT_EQ(g_letters.size(), 0u);
    expect_destroyed_once(3);
}

TEST_P(WideEvent, IsDroppedWithAnActorWhoseInitFails) {
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto late = main.addActor<Late>(0, false, qb::ActorId{});
        main.addActor<Early>(0, late, GetParam());
        main.start(false);
        main.join();
    }
    EXPECT_FALSE(g_gave_up);
    EXPECT_EQ(g_order.size(), 0u);
    EXPECT_EQ(letters_of<Wide>(qb::DeadLetterReason::init_failed), 1u);
    EXPECT_EQ(letters_of<Small>(qb::DeadLetterReason::init_failed), 2u);
    expect_destroyed_once(3);
}

// --- the engine ends with the event still in the pipe -----------------------------------------------------------------------

class FailsToStart : public qb::Actor {
    const qb::ActorId _to; // none: itself
    const std::size_t _buckets;

public:
    FailsToStart(qb::ActorId to, std::size_t buckets)
        : _to(to)
        , _buckets(buckets) {}
    qb::io::async::task<bool>
    onInit() override {
        push_three(getPipe(_to.is_valid() ? _to : id()), _buckets);
        co_return false;
    }
};

TEST_P(WideEvent, IsDestroyedWithACoreThatNeverRan) {
    {
        qb::Main main;
        main.addActor<FailsToStart>(0, qb::ActorId{}, GetParam());
        main.start(false);
        main.join();
        ASSERT_TRUE(main.hasError());
    }
    expect_destroyed_once(3);
}

TEST_P(WideEvent, IsDestroyedInThePipeToAnotherCoreThatNeverRan) {
    if (one_cpu())
        GTEST_SKIP() << "requires-multicore: the event must be queued for another core";
    {
        qb::Main   main;
        const auto to = main.addActor<Receiver>(1);
        main.addActor<FailsToStart>(0, to, GetParam());
        main.start(false);
        main.join();
        ASSERT_TRUE(main.hasError());
    }
    EXPECT_EQ(g_order.size(), 0u);
    expect_destroyed_once(3);
}

class ThrowsAtOnce : public Receiver {
public:
    using Receiver::on;
    void
    on(Small &) override {
        throw std::runtime_error("wide-event: the pass ends here");
    }
};

TEST_P(WideEvent, IsDestroyedAfterAHandlerThrew) {
    {
        qb::Main   main;
        const auto to = main.addActor<ThrowsAtOnce>(0);
        main.addActor<Sender>(0, to, GetParam());
        main.start(false);
        main.join();
        ASSERT_TRUE(main.hasError());
    }
    EXPECT_EQ(g_order.size(), 0u);
    expect_destroyed_once(3);
}

// --- a core that has stopped: what is queued for it goes with the flush, or with the last drain of the sender's core --------

class Gone : public qb::Actor {
public:
    qb::io::async::task<bool>
    onInit() override {
        kill();
        co_return true;
    }
};

struct Retry : qb::Event {};

// Calls `core_stopped()` once core 1 has: a watch is answered so by a core that reads nothing any more.
class Outlives : public qb::Actor {
    const qb::mono_time _give_up = qb::mono_now() + 10s;

    virtual void core_stopped() = 0;

protected:
    const qb::ActorId _gone;
    const std::size_t _buckets;

public:
    Outlives(qb::ActorId gone, std::size_t buckets) noexcept
        : _gone(gone)
        , _buckets(buckets) {}
    qb::io::async::task<bool>
    onInit() override {
        registerEvent<qb::DownEvent>(*this);
        registerEvent<Retry>(*this);
        watch(_gone);
        co_return true;
    }
    void
    on(Retry const &) {
        watch(_gone);
    }
    void
    on(qb::DownEvent const &down) {
        if (down.reason == qb::DownReason::core_stopped)
            return core_stopped();
        if (qb::mono_now() >= _give_up) {
            g_gave_up = true;
            return kill();
        }
        spawn([](qb::ScopedCoroContext ctx) -> qb::io::async::task<void> {
            co_await ctx.sleep(1ms);
            ctx.push<Retry>();
        });
    }
};

// Several wide ones: a pass discards one, and the last drain has the rest.
class EndsAtOnce : public Outlives {
    void
    core_stopped() override {
        auto pipe = getPipe(_gone);
        for (int n = 1; n < kSent; ++n)
            push_wide(pipe, n, _buckets);
        pipe.push<Small>(kSent);
        kill();
    }

public:
    static constexpr int kSent = 8;
    using Outlives::Outlives;
};

TEST_P(WideEvent, IsDiscardedByTheLastDrainOfItsCore) {
    if (one_cpu())
        GTEST_SKIP() << "requires-multicore: a core must stop while another one runs";
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto gone = main.addActor<Gone>(1);
        main.addActor<EndsAtOnce>(0, gone, GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up);
    const auto oversize = letters_of<Wide>(qb::DeadLetterReason::oversize), stopped = letters_of<Wide>(qb::DeadLetterReason::peer_stopped);
    EXPECT_EQ(oversize + stopped, static_cast<std::size_t>(EndsAtOnce::kSent - 1));
    EXPECT_GT(oversize, 0u) << "no flush met a wide event: nothing was tested";
    EXPECT_GT(stopped, 0u) << "no wide event was left for the last drain: nothing was tested";
    expect_destroyed_once(EndsAtOnce::kSent);
}

// The ring of the stopped core is full before the wide event is met.
class LivesOn
    : public Outlives
    , public qb::ICallback {
    static constexpr int kFull  = static_cast<int>(2 * kRing);
    const qb::mono_time  _until = qb::mono_now() + 10s;

    void
    core_stopped() override {
        auto pipe = getPipe(_gone);
        for (int n = 1; n <= kFull; ++n)
            pipe.push<Small>(n);
        push_wide(pipe, kFull + 1, _buckets);
        for (int n = kFull + 2; n <= kSent; ++n)
            pipe.push<Small>(n);
        registerCallback(*this);
    }

public:
    static constexpr int kSent = 2 * kFull;
    using Outlives::on;
    using Outlives::Outlives;
    void
    on(qb::LoopEvent const &) override {
        if (g_destroyed[kSent].load(std::memory_order_relaxed) == 0 && qb::mono_now() < _until)
            return;
        g_gave_up = g_destroyed[kSent].load(std::memory_order_relaxed) == 0;
        kill();
    }
};

TEST_P(WideEvent, IsDiscardedAmongWhatAStoppedCoreRefused) {
    if (one_cpu())
        GTEST_SKIP() << "requires-multicore: a core must stop while another one runs";
    static_assert(LivesOn::kSent < g_destroyed.size());
    {
        qb::Main main;
        main.core(0).setDeadLetterHandler(&record);
        const auto gone = main.addActor<Gone>(1);
        main.addActor<LivesOn>(0, gone, GetParam());
        main.start(false);
        main.join();
        ASSERT_FALSE(main.hasError());
    }
    EXPECT_FALSE(g_gave_up);
    EXPECT_EQ(letters_of<Wide>(qb::DeadLetterReason::oversize), 1u);
    EXPECT_GE(letters_of<Small>(qb::DeadLetterReason::peer_stopped), static_cast<std::size_t>(LivesOn::kSent) - 1 - kRing);
    expect_destroyed_once(LivesOn::kSent);
}

} // namespace
