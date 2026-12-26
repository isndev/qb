/**
 * @file qb/tests/core/system/engine/actor-udp-datagrams.cpp
 * @brief An actor that IS a UDP object, on a VirtualCore: one datagram an event, however many events one pass of its
 *        core delivers (Huly QB-1284).
 *
 * A core runs its loop once a pass, at most -- under its io cadence (`setIoPollInterval`, one microsecond by default)
 * a pass with nothing pending runs none -- and then dispatches every actor event the pass received, with no loop
 * between them. A datagram was once what an async object publishes in one ITERATION of its loop: the events of
 * one pass published ONE datagram, and one message too long cut every other message of the pass, in silence, an
 * `event::eos` handed for a queue nothing had left. A datagram of an async object is now what one
 * publish expression appends: one event, one statement, one datagram -- the message too long is refused alone.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup Core
 */

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include <qb/actor.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>
#include <qb/main.h>

using namespace std::chrono_literals;

namespace actor_udp_datagrams_test {

/// The events one pass delivers, and the one among them whose message is too long for a datagram.
constexpr int kEvents  = 64;
constexpr int kTooLong = 17;

/// The message of event `index`.
inline std::string
message_of(int index) {
    return "message-" + std::to_string(index);
}

struct Start : qb::Event {};
struct Publish : qb::Event {
    int index;
    explicit Publish(int i)
        : index(i) {}
};
/// The second phase: a message too long, published ALONE in its pass, once the first phase's datagrams have left.
struct PublishAlone : qb::Event {};
/// Pushed to itself a thousand times, once a pass, behind the second phase: what that phase would have written, or been
/// handed, has come by the last.
struct Settle : qb::Event {
    int left;
    explicit Settle(int l)
        : left(l) {}
};

std::atomic<std::size_t> g_writes{0};
std::atomic<std::size_t> g_eos{0};
std::atomic<int>         g_handled{0};
std::atomic<bool>        g_one_iteration{false};
std::atomic<bool>        g_alone_published{false};
std::atomic<bool>        g_settled{false};
std::atomic<std::size_t> g_eos_at_alone{0};
std::atomic<std::size_t> g_writes_at_alone{0};
std::atomic<std::size_t> g_disconnected{0};

void
reset_counters() {
    g_writes          = 0;
    g_eos             = 0;
    g_handled         = 0;
    g_one_iteration   = false;
    g_alone_published = false;
    g_settled         = false;
    g_eos_at_alone    = 0;
    g_writes_at_alone = 0;
    g_disconnected    = 0;
}

/// An actor that IS a UDP object -- `async::io` over `transport::udp`, as `qb::io::use<Sender>::udp::client` composes
/// them, built on the two directly so that the class is its own component and counts the writes of its loop in a
/// `write()` of its own --, its destination the case's peer: its `Start`
/// pushes `kEvents` `Publish` events to itself, which the next pass of its core delivers together; each publishes ONE
/// message, `*this << message`. It counts the writes the async layer makes and the `event::eos` it is handed, and
/// records the loop's iteration at each `Publish`.
class Sender
    : public qb::Actor
    , public qb::io::async::io<Sender>
    , public qb::io::transport::udp {
    std::uint16_t             _port;
    std::vector<unsigned int> _iterations;

public:
    /// A protocol, as an object that reads has: an io object with none is ended once its queue has drained.
    using Protocol = qb::protocol::text::command<Sender>;

    using qb::io::async::io<Sender>::publish;

    explicit Sender(std::uint16_t port)
        : _port(port) {
        this->switch_protocol<Protocol>(*this);
    }
    ~Sender() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }

    void
    on(Protocol::message &&) {}

    /// Counts the writes its loop makes: the class is its own component, so this is the `write()` the loop calls.
    int
    write() noexcept {
        ++g_writes;
        return qb::io::transport::udp::write();
    }

    qb::io::async::task<bool>
    onInit() override {
        registerEvent<Start>(*this);
        registerEvent<Publish>(*this);
        registerEvent<PublishAlone>(*this);
        registerEvent<Settle>(*this);
        if (!this->transport().init(AF_INET))
            co_return false;
        this->setDestination(qb::io::endpoint().as_in("127.0.0.1", _port));
        this->start();
        push<Start>(id());
        co_return true;
    }

    void
    on(Start const &) {
        for (int i = 0; i < kEvents; ++i)
            push<Publish>(id(), i);
    }

    void
    on(Publish const &event) {
        _iterations.push_back(qb::io::async::listener::current.loop().iteration());
        if (event.index == kTooLong)
            *this << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
        else
            *this << message_of(event.index);
        if (++g_handled == kEvents)
            g_one_iteration = std::all_of(_iterations.begin(), _iterations.end(), [&](unsigned int i) { return i == _iterations.front(); });
    }

    void
    on(PublishAlone const &) {
        g_eos_at_alone    = g_eos.load();
        g_writes_at_alone = g_writes.load();
        *this << std::string(qb::io::udp::socket::MaxDatagramSize + 1u, 'x');
        g_alone_published = true;
        push<Settle>(id(), 1000);
    }

    void
    on(Settle const &event) {
        if (event.left > 0)
            push<Settle>(id(), event.left - 1);
        else
            g_settled = true;
    }

    void
    on(qb::io::async::event::eos &&) {
        if (++g_eos == 1)
            push<PublishAlone>(id()); // the first phase's queue has drained
    }

    void
    on(qb::io::async::event::disconnected &&) {
        ++g_disconnected;
    }
};

/// Waits (the engine runs on its own threads) until `pred` holds or `budget` elapses.
template <typename Pred>
bool
wait_for(Pred pred, std::chrono::milliseconds budget) {
    const auto until = std::chrono::steady_clock::now() + budget;
    while (!pred()) {
        if (std::chrono::steady_clock::now() >= until)
            return false;
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// The datagrams `peer` reads, each within `budget` of the one before, until `count` were read or none comes.
std::vector<std::string>
read_datagrams(qb::io::udp::socket &peer, std::size_t count, std::chrono::milliseconds budget) {
    std::vector<std::string> got;
    char                     buffer[256];
    qb::io::endpoint         from;
    while (got.size() < count && qb::io::socket::handle_read_ready(peer.native_handle(), budget) > 0) {
        const int n = peer.read(buffer, sizeof(buffer), from);
        if (n < 0)
            break;
        got.emplace_back(buffer, static_cast<std::size_t>(n));
    }
    return got;
}

} // namespace actor_udp_datagrams_test

using namespace actor_udp_datagrams_test;

// The events of one core pass -- 64, in one iteration of the core's loop, its io cadence the default one -- each
// publish one datagram: 63 leave, each alone and in order; the one too long is refused alone; one write a datagram and
// one `event::eos`, for the queue the 63 emptied. Then a message too long published ALONE in its pass: nothing is
// written and no `eos` handed for it. Sent as one datagram, the 64 were cut by the 18th: the peer read NOTHING, one
// write ran over the empty queue, and the `eos` it handed was for nothing (red on that code).
TEST(ActorUdpDatagrams, TheEventsOfOneCorePassPublishOneDatagramEach) {
    reset_counters();
    qb::io::udp::socket peer;
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.set_buffer_size(1u << 20), 0);
    const std::uint16_t port = peer.local_endpoint().port();

    qb::Main engine;
    ASSERT_TRUE(engine.addActor<Sender>(0, port).is_valid());
    engine.start();
    const auto        got     = read_datagrams(peer, kEvents - 1, 30000ms);
    const bool        alone   = wait_for([] { return g_alone_published.load(); }, 60000ms); // the eos of the first phase, then the second phase
    const bool        settled = wait_for([] { return g_settled.load(); }, 60000ms);         // what the second phase would have written
    const auto        after   = read_datagrams(peer, 1, 200ms);
    const std::size_t disconnected = g_disconnected.load(); // before the stop, which ends the actor and its object
    qb::Main::stop();
    engine.join();
    EXPECT_FALSE(engine.hasError());

    ASSERT_EQ(g_handled.load(), kEvents) << "the actor did not handle every event";
    ASSERT_TRUE(g_one_iteration.load()) << "the events were not dispatched in one iteration of the core's loop: the case proves nothing";
    std::vector<std::string> expected;
    for (int i = 0; i < kEvents; ++i)
        if (i != kTooLong)
            expected.push_back(message_of(i));
    EXPECT_EQ(got, expected) << "the events of one pass did not publish one datagram each";
    EXPECT_TRUE(after.empty()) << "a datagram followed them";
    EXPECT_TRUE(settled) << "the actor's core stopped turning";
    EXPECT_TRUE(alone) << "no eos came for the first phase's datagrams";
    EXPECT_EQ(g_eos_at_alone.load(), 1u) << "not one eos for the queue the first phase emptied";
    EXPECT_EQ(g_writes_at_alone.load(), static_cast<std::size_t>(kEvents - 1)) << "not one write a datagram";
    EXPECT_EQ(g_eos.load(), 1u) << "an eos was handed for the message refused alone";
    EXPECT_EQ(g_writes.load(), static_cast<std::size_t>(kEvents - 1)) << "a write ran for the message refused alone";
    EXPECT_EQ(disconnected, 0u) << "the actor's UDP object ended before the engine was stopped";
}
