/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/session/own-end.cpp
 * @brief An object that ends by its own hand: a handler closes its transport, or the program ends its protocol
 *        (Huly QB-1424).
 *
 * A handler that calls `close()`, or `transport().close()`, ends its object as `disconnect()` does: `disconnected` once,
 * with `user_initiated`, its watcher stopped, a session given back to its server. The number its descriptor had belongs to
 * the system from then on: an object that is given it in that very handler is watched, read and written as any other, and
 * nothing of the first reaches it. An object its handler stopped, or connected again, does not end.
 *
 * A protocol ended outside a handler tells `protocol_error` on `io<>` as on `input<>`.
 */

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/tcp.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/transport/saccept.h>
#include <qb/io/transport/stcp.h>
#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_pump.h"
#endif
#include "../../shared/coroutine_test_support.h"

using namespace std::chrono_literals;
using qb::io::test::pump_until;
namespace async     = qb::io::async;
namespace transport = qb::io::transport;

namespace own_end_test {

using texts   = std::vector<std::string>;
using reasons = std::vector<int>;

constexpr int kByItself = static_cast<int>(async::event::disconnect_reason::user_initiated);
constexpr int kProtocol = static_cast<int>(async::event::disconnect_reason::protocol_error);
constexpr int kPeer     = static_cast<int>(async::event::disconnect_reason::peer_closed);

/// The bound of a wait for what must come: one only a hang reaches.
constexpr auto kBound = 10s;

/// What the object of a case saw: a session is gone when the case reads it.
struct seen {
    texts   messages;
    reasons ends;
    texts   hooks;             ///< the notification handlers called, in order
    int     errors    = 0;     ///< ends that told an error of the system's
    bool    connected = false; ///< `is_connected()` in the handler of an end
    void
    ended(async::event::disconnected const &event, bool still_connected) {
        ends.push_back(event.reason);
        errors += event.error_code ? 1 : 0;
        connected = connected || still_connected;
    }
};
seen saw;

template <typename Transport>
inline constexpr bool is_tls = Transport::is_secure();
template <typename Transport>
inline constexpr bool is_datagram = std::is_same_v<Transport, transport::udp>;

template <typename>
struct Nothing {};

/// An object on the base `Io` over `Transport`. Its message handler does what its case asks.
template <template <typename> class Io, typename Transport, template <typename> class OptIn = Nothing>
class Object
    : public Io<Object<Io, Transport, OptIn>>
    , public Transport
    , public OptIn<Object<Io, Transport, OptIn>> {
public:
    using Protocol       = qb::protocol::text::command<Object>;
    using transport_type = Transport;

    static constexpr bool reads_only = std::is_same_v<Io<Object>, async::input<Object>>;

    static inline std::function<void(Object &)> handler;

    Object() {
        static_cast<void>(this->template switch_protocol<Protocol>(*this));
    }
    ~Object() {
        this->_async_event.stop(); // before the transport, a later base, closes the socket
    }

    [[nodiscard]] bool
    watched() const noexcept {
        return this->_async_event.is_active();
    }

    void
    on(typename Protocol::message &&message) {
        saw.messages.emplace_back(message.text);
        if (handler)
            handler(*this);
    }
    void
    on(async::event::disconnected &&event) {
        saw.ended(event, this->is_connected());
    }
};

/// A stream that writes half of what is queued, two octets or more: a write pass that leaves output behind on every
/// platform. A datagram leaves whole.
template <typename Transport>
class Halves : public Transport {
public:
    [[nodiscard]] int
    write() noexcept {
        auto             &queue = this->out();
        const std::size_t part  = queue.size() > 1u ? queue.size() / 2u : queue.size();
        const int         ret   = part ? this->transport().write(queue.begin(), part) : 0;
        if (ret > 0) {
            queue.free_front(static_cast<std::size_t>(ret));
            if (!queue.size())
                queue.reset();
        }
        return ret;
    }
};
template <>
class Halves<transport::udp> : public transport::udp {};

/// An object that declares every notification handler, and closes its transport in the one its case names.
template <template <typename> class Io, typename Transport, template <typename> class OptIn = Nothing>
class Hooked
    : public Io<Hooked<Io, Transport, OptIn>>
    , public Halves<Transport>
    , public OptIn<Hooked<Io, Transport, OptIn>> {
    void
    called(char const *hook) {
        saw.hooks.emplace_back(hook);
        if (closes_in == hook)
            this->transport().close();
    }

public:
    using Protocol       = qb::protocol::text::command<Hooked>;
    using transport_type = Transport;

    static constexpr bool reads_only = std::is_same_v<Io<Hooked>, async::input<Hooked>>;

    static inline std::string closes_in;

    Hooked() {
        static_cast<void>(this->template switch_protocol<Protocol>(*this));
    }
    ~Hooked() {
        this->_async_event.stop();
    }

    [[nodiscard]] bool
    watched() const noexcept {
        return this->_async_event.is_active();
    }

    void
    on(typename Protocol::message &&message) {
        saw.messages.emplace_back(message.text);
        if constexpr (!reads_only)
            *this << "answered" << Protocol::end;
    }
    void
    on(async::event::pending_read &&) {
        called("pending_read");
    }
    void
    on(async::event::eof &&) {
        called("eof");
    }
    void
    on(async::event::pending_write &&) {
        called("pending_write");
    }
    void
    on(async::event::eos &&) {
        called("eos");
    }
    void
    on(async::event::disconnected &&event) {
        saw.ended(event, this->is_connected());
    }
};

/// An object with a timer, whose handler does what its case asks.
template <template <typename> class Io, typename Transport, template <typename> class OptIn = Nothing>
class Timed
    : public Io<Timed<Io, Transport, OptIn>>
    , public Transport
    , public async::with_timeout<Timed<Io, Transport, OptIn>>
    , public OptIn<Timed<Io, Transport, OptIn>> {
public:
    using Protocol       = qb::protocol::text::command<Timed>;
    using transport_type = Transport;

    static inline std::function<void(Timed &)> handler;

    Timed()
        : async::with_timeout<Timed>(qb::duration::zero()) {
        static_cast<void>(this->template switch_protocol<Protocol>(*this));
    }
    ~Timed() {
        this->Io<Timed>::_async_event.stop();
    }

    [[nodiscard]] bool
    watched() const noexcept {
        return this->Io<Timed>::_async_event.is_active();
    }
    /// A readiness the loop had reported before the timer's handler ran, dispatched after it.
    void
    feed_readiness() {
        this->Io<Timed>::_async_event.feed_event(EV_READ);
    }

    void
    on(typename Protocol::message &&message) {
        saw.messages.emplace_back(message.text);
    }
    void
    on(async::event::timer const &) {
        if (handler)
            handler(*this);
    }
    void
    on(async::event::disconnected &&event) {
        saw.ended(event, this->is_connected());
    }
};

/// The connection of an object of a case: it installs the object's socket, and holds the peer's.
template <typename Transport>
class Wire {
    typename Transport::transport_io_type _theirs;
    qb::io::endpoint                      _to; ///< a datagram object's

public:
    template <typename Object>
    [[nodiscard]] ::testing::AssertionResult
    open(Object &object) {
        if constexpr (is_datagram<Transport>) {
            if (object.transport().bind_v4(0, "127.0.0.1") != 0 || !_theirs.init())
                return ::testing::AssertionFailure() << "no datagram socket";
            _to = qb::io::endpoint().as_in("127.0.0.1", object.transport().local_endpoint().port());
        } else if constexpr (is_tls<Transport>) {
#ifdef QB_HAS_SSL
            if (!qb::io::test::require_ssl_files())
                return ::testing::AssertionFailure() << "shipped SSL cert/key not found";
            qb::io::tcp::ssl::listener listener{qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"),
                                                                             qb::io::test::ssl_resource_path("key.pem"))};
            if (listener.listen_v4(0, "127.0.0.1") != 0)
                return ::testing::AssertionFailure() << "no listener";
            qb::io::test::tls_pair pair;
            pair.client.set_insecure(); // self-signed local cert
            if (auto opened = qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair); !opened)
                return opened;
            if (auto shaken = qb::io::test::complete_tls_handshake(pair); !shaken)
                return shaken;
            object.transport() = std::move(pair.server);
            _theirs            = std::move(pair.client);
#endif
        } else {
            qb::io::tcp::listener listener;
            if (listener.listen_v4(0, "127.0.0.1") != 0 || object.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()) != 0
                || listener.accept(_theirs) != 0)
                return ::testing::AssertionFailure() << "no connection";
        }
        _theirs.set_nonblocking(true);
        return ::testing::AssertionSuccess();
    }

    /// The peer writes `octets` at once: one segment, one record, one datagram.
    [[nodiscard]] ::testing::AssertionResult
    send(std::string const &octets) {
        int ret = 0;
        if constexpr (is_datagram<Transport>)
            ret = _theirs.write(octets.data(), octets.size(), _to);
        else
            ret = _theirs.write(octets.data(), octets.size());
        if (ret != static_cast<int>(octets.size()))
            return ::testing::AssertionFailure() << "the peer's write took " << ret << " of " << octets.size() << " octets";
        return ::testing::AssertionSuccess();
    }
};

/// What a stream's peer receives, the loop run until it holds `wanted` octets.
std::string
received(qb::io::tcp::socket &peer, std::size_t wanted) {
    std::string all;
    static_cast<void>(pump_until(
        [&] {
            char      chunk[256];
            const int ret = peer.read(chunk, sizeof chunk);
            if (ret > 0)
                all.append(chunk, static_cast<std::size_t>(ret));
            return all.size() >= wanted;
        },
        kBound));
    return all;
}

/// Another connection's object: it answers each line.
class Other
    : public async::io<Other>
    , public transport::tcp {
public:
    using Protocol = qb::protocol::text::command<Other>;

    texts   messages;
    reasons ends;

    Other() {
        static_cast<void>(this->template switch_protocol<Protocol>(*this));
    }
    ~Other() {
        this->_async_event.stop();
    }

    [[nodiscard]] bool
    watched() const noexcept {
        return this->_async_event.is_active();
    }

    void
    on(Protocol::message &&message) {
        messages.emplace_back(message.text);
        *this << message.text << Protocol::end;
    }
    void
    on(async::event::disconnected &&event) {
        ends.push_back(event.reason);
    }
};

/// The connection that is given the number of a descriptor just closed.
class Successor {
    qb::io::tcp::listener _listener;
    qb::io::tcp::socket   _theirs;
    ::socket_type         _number = qb::io::invalid_socket;

public:
    Other other;
    bool  greets = false; ///< it has output queued when it starts: writability is watched with readability

    Successor() {
        EXPECT_EQ(_listener.listen_v4(0, "127.0.0.1"), 0);
    }

    /// Whether the system gave the number again: on Windows any handle of the process may have taken it.
    [[nodiscard]] bool
    given() const noexcept {
        return _number != qb::io::invalid_socket;
    }

    /// Called in the handler that closed `number`: connects `other` on it, and starts it there.
    void
    takes(::socket_type const number) {
        std::vector<qb::io::tcp::socket> before; // the free numbers the system gives before that one
        for (int tries = 0; tries < 1024 && !given(); ++tries) {
            qb::io::tcp::socket next;
            ASSERT_EQ(next.init(), 0);
            if (next.native_handle() != number) {
                before.push_back(std::move(next));
                continue;
            }
            next.close();
            ASSERT_EQ(other.transport().connect_v4("127.0.0.1", _listener.local_endpoint().port()), 0);
            ASSERT_EQ(_listener.accept(_theirs), 0);
            if (other.transport().native_handle() == number)
                _number = number;
            else
                before.push_back(std::move(static_cast<qb::io::tcp::socket &>(other.transport())));
        }
        if (!given())
            return;
        _theirs.set_nonblocking(true);
        if (greets)
            other << "hello" << Other::Protocol::end;
        other.start();
    }

    /// Whether `other` has the connection it opened, whole, and is served.
    void
    is_served() {
        ASSERT_TRUE(given()) << "no handler closed anything";
        EXPECT_EQ(other.transport().native_handle(), _number) << "its descriptor was taken from it";
        EXPECT_TRUE(other.watched());
        for (std::string const line : {"first", "second"}) {
            ASSERT_EQ(_theirs.write((line + "\n").data(), line.size() + 1u), static_cast<int>(line.size() + 1u)) << "its connection was closed";
            EXPECT_TRUE(pump_until([&] { return !other.messages.empty() && other.messages.back() == line; }, kBound))
                << "\"" << line << "\" never reached it";
        }
        EXPECT_EQ(other.messages, (texts{"first", "second"}));
        const std::string expected = std::string(greets ? "hello\n" : "") + "first\nsecond\n";
        EXPECT_EQ(received(_theirs, expected.size()), expected) << "its peer received something else than what it wrote";
        EXPECT_EQ(other.ends, reasons{});
        _theirs.close();
        EXPECT_TRUE(pump_until([&] { return !other.ends.empty(); }, kBound)) << "it was never told its peer's end";
        EXPECT_EQ(other.ends, reasons{kPeer});
    }
};

/// Runs `body`, which has the number of a closed descriptor given to its `Successor`, again until the system gave it --
/// once where it asks for no such thing (`wanted`).
template <typename Body>
void
with_a_successor(bool const wanted, Body const &body) {
    for (int tries = 0; tries < 16; ++tries) {
        saw = {};
        Successor successor;
        body(successor);
        if (!wanted || successor.given() || ::testing::Test::HasFatalFailure())
            return;
    }
    FAIL() << "the system never gave the number again: the case proves nothing";
}

/// The loop runs until the object of the case was told an end, then some turns more: it is told one.
void
expect_one_end(int const reason) {
    EXPECT_TRUE(pump_until([] { return !saw.ends.empty(); }, kBound)) << "the object was never told its end";
    async::run_for(20ms);
    EXPECT_EQ(saw.ends, reasons{reason});
    EXPECT_EQ(saw.errors, 0) << "an end of the object's own told an error of the system's";
    EXPECT_FALSE(saw.connected) << "is_connected() in the handler of its end";
}

/// ... and nothing watches for it any more.
template <typename Object>
void
expect_it_ended(Object &object, int const reason = kByItself) {
    ASSERT_NO_FATAL_FAILURE(expect_one_end(reason));
    EXPECT_FALSE(object.is_connected());
    EXPECT_FALSE(object.watched()) << "the loop still watches the number its descriptor had";
}

class Loop : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
        saw = {};
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
};

struct ObjectName {
    template <typename T>
    static std::string
    GetName(int) {
        return T::name;
    }
};

/// A kind of object of these cases, over a transport.
template <template <typename> class Io, typename Transport, template <typename> class OptIn>
struct Kind {
    using object         = Object<Io, Transport, OptIn>;
    using hooked         = Hooked<Io, Transport, OptIn>;
    using timed          = Timed<Io, Transport, OptIn>;
    using transport_type = Transport;
};
#define OWN_END_KIND(Name, Io, Transport, OptIn)                 \
    struct Name : Kind<async::Io, transport::Transport, OptIn> { \
        static constexpr const char *name = #Name;               \
    }
OWN_END_KIND(io_tcp, io, tcp, Nothing);
OWN_END_KIND(destructible_io_tcp, io, tcp, async::destructible_in_handlers);
OWN_END_KIND(input_tcp, input, tcp, Nothing);
OWN_END_KIND(io_udp, io, udp, Nothing);
OWN_END_KIND(destructible_io_udp, io, udp, async::destructible_in_handlers);
OWN_END_KIND(input_udp, input, udp, Nothing);
#ifdef QB_HAS_SSL
OWN_END_KIND(io_tls, io, stcp, Nothing);
OWN_END_KIND(destructible_io_tls, io, stcp, async::destructible_in_handlers);
OWN_END_KIND(input_tls, input, stcp, Nothing);
#endif
#undef OWN_END_KIND

using Kinds = ::testing::Types<io_tcp, destructible_io_tcp, input_tcp, io_udp, destructible_io_udp, input_udp
#ifdef QB_HAS_SSL
                               ,
                               io_tls, destructible_io_tls, input_tls
#endif
                               >;

template <typename Of>
class AnObject : public Loop {
protected:
    using object_t = typename Of::object;
    using Closes   = std::pair<char const *, void (*)(object_t &)>;

    void
    TearDown() override {
        object_t::handler  = nullptr;
        Of::timed::handler = nullptr;
        Of::hooked::closes_in.clear();
        Loop::TearDown();
    }

    /// The ways a handler lets its transport go: the stream, which empties its buffers, or the socket alone.
    static std::vector<Closes>
    ways() {
        return {{"close()", [](object_t &object) { object.close(); }}, {"transport().close()", [](object_t &object) {
                                                                            object.transport().close();
                                                                        }}};
    }
};
TYPED_TEST_SUITE(AnObject, Kinds, ObjectName);

/**
 * @test A handler that closes its transport ends its object, once.
 * @brief The object was left with no end: never told, `is_connected()` for good, its watcher on the number of a closed
 *        descriptor.
 */
TYPED_TEST(AnObject, WhoseHandlerClosesItsTransportEndsOnce) {
    using object_t = typename TypeParam::object;
    for (auto const &[way, closes] : TestFixture::ways()) {
        SCOPED_TRACE(way);
        saw               = {};
        object_t::handler = [closes](object_t &object) {
            if (saw.messages.size() == 1u)
                closes(object);
        };
        object_t                                 object;
        Wire<typename TypeParam::transport_type> wire;
        ASSERT_TRUE(wire.open(object));
        object.start();
        ASSERT_TRUE(wire.send("one\n"));
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(object));
        EXPECT_EQ(saw.messages, texts{"one"});
        EXPECT_FALSE(object.transport().is_open());
    }
}

/**
 * @test The number of the descriptor a handler closed, given to another object in that handler, is that object's.
 * @brief It is watched, read and written as any other's: neither the end of the first, nor what the first had queued, nor
 *        a TLS session that knew the number, reaches it.
 */
TYPED_TEST(AnObject, WhoseDescriptorIsGivenToAnotherNeverTouchesIt) {
    using object_t = typename TypeParam::object;
    for (auto const &[way, closes] : TestFixture::ways())
        for (const bool greets : {false, true})
            for (const bool queued : {false, true}) {
                if (queued && object_t::reads_only)
                    continue;
                SCOPED_TRACE(std::string(way) + (greets ? ", the other has output queued" : "") + (queued ? ", its own output queued" : ""));
                with_a_successor(true, [&, closes = closes](Successor &successor) {
                    successor.greets  = greets;
                    object_t::handler = [&, closes](object_t &object) {
                        if constexpr (!object_t::reads_only) {
                            if (queued)
                                object << "never sent" << object_t::Protocol::end;
                        }
                        const auto number = object.transport().native_handle();
                        closes(object);
                        successor.takes(number);
                    };
                    object_t                                 object;
                    Wire<typename TypeParam::transport_type> wire;
                    ASSERT_TRUE(wire.open(object));
                    object.start();
                    ASSERT_TRUE(wire.send("one\n"));
                    ASSERT_NO_FATAL_FAILURE(expect_it_ended(object));
                    if (successor.given()) {
                        ASSERT_NO_FATAL_FAILURE(successor.is_served());
                    }
                    EXPECT_EQ(saw.ends, reasons{kByItself}) << "what reached the other object was dispatched to the first";
                });
                if (::testing::Test::HasFatalFailure())
                    return;
            }
}

/**
 * @test A transport closed from elsewhere, its number given to another object: that object is served whole all the same.
 * @brief The first is still watched under the number: what the other receives dispatches both. The first ends there, at its
 *        own closed socket, or by the `disconnect()` its program owes it: once.
 */
TYPED_TEST(AnObject, WhoseTransportIsClosedFromElsewhereNeverTouchesWhoIsGivenItsNumber) {
    using object_t = typename TypeParam::object;
    for (auto const &[way, closes] : TestFixture::ways())
        for (const bool queued : {false, true}) {
            if (queued && object_t::reads_only)
                continue;
            SCOPED_TRACE(std::string(way) + (queued ? ", its own output queued" : ""));
            with_a_successor(true, [&, closes = closes](Successor &successor) {
                object_t                                 object;
                Wire<typename TypeParam::transport_type> wire;
                ASSERT_TRUE(wire.open(object));
                object.start();
                async::run_for(5ms);
                if constexpr (!object_t::reads_only) {
                    if (queued)
                        object << "never sent" << object_t::Protocol::end;
                }
                const auto number = object.transport().native_handle();
                closes(object);
                successor.takes(number);
                if (successor.given()) {
                    ASSERT_NO_FATAL_FAILURE(successor.is_served());
                }
                object.disconnect();
                EXPECT_TRUE(pump_until([] { return !saw.ends.empty(); }, kBound));
                async::run_for(20ms);
                EXPECT_EQ(saw.ends.size(), 1u);
                EXPECT_EQ(saw.messages, texts{});
                EXPECT_FALSE(object.watched());
            });
            if (::testing::Test::HasFatalFailure())
                return;
        }
}

/// @test A reason the handler gave before it closed its transport is the one told.
TYPED_TEST(AnObject, WhoseHandlerGaveAReasonThenClosedTellsThatReason) {
    using object_t = typename TypeParam::object;
    for (auto const &[way, closes] : TestFixture::ways()) {
        SCOPED_TRACE(way);
        saw               = {};
        object_t::handler = [closes](object_t &object) {
            object.disconnect(7);
            closes(object);
        };
        object_t                                 object;
        Wire<typename TypeParam::transport_type> wire;
        ASSERT_TRUE(wire.open(object));
        object.start();
        ASSERT_TRUE(wire.send("one\n"));
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(object, 7));
    }
}

/// @test An object its handler stopped before it closed is told nothing: `stop()` is what lets an object go in silence.
TYPED_TEST(AnObject, WhoseHandlerStoppedItThenClosedIsToldNothing) {
    using object_t = typename TypeParam::object;
    for (auto const &[way, closes] : TestFixture::ways()) {
        SCOPED_TRACE(way);
        saw               = {};
        object_t::handler = [closes](object_t &object) {
            object.stop();
            closes(object);
        };
        object_t                                 object;
        Wire<typename TypeParam::transport_type> wire;
        ASSERT_TRUE(wire.open(object));
        object.start();
        ASSERT_TRUE(wire.send("one\n"));
        ASSERT_TRUE(pump_until([] { return !saw.messages.empty(); }, kBound));
        async::run_for(20ms);
        EXPECT_EQ(saw.ends, reasons{});
        EXPECT_FALSE(object.watched());
    }
}

/// @test An object its handler closed, opened again and started goes on: the connection it has is not the one it closed.
TYPED_TEST(AnObject, WhoseHandlerOpenedItsTransportAgainGoesOn) {
    using object_t = typename TypeParam::object;
    using wire_t   = Wire<typename TypeParam::transport_type>;
    for (auto const &[way, closes] : TestFixture::ways()) {
        SCOPED_TRACE(way);
        saw = {};
        wire_t second;
        object_t::handler = [&, closes](object_t &object) {
            if (saw.messages.size() != 1u)
                return;
            closes(object);
            object.in().reset();
            ASSERT_TRUE(second.open(object));
            object.start();
        };
        object_t object;
        wire_t   first;
        ASSERT_TRUE(first.open(object));
        object.start();
        ASSERT_TRUE(first.send("one\n"));
        ASSERT_TRUE(pump_until([] { return !saw.messages.empty(); }, kBound));
        ASSERT_TRUE(second.send("two\n"));
        EXPECT_TRUE(pump_until([] { return saw.messages.size() == 2u; }, kBound)) << "the connection its handler opened is not served";
        EXPECT_EQ(saw.messages, (texts{"one", "two"}));
        EXPECT_EQ(saw.ends, reasons{});
        EXPECT_TRUE(object.is_connected());
        EXPECT_TRUE(object.watched());
    }
}

/**
 * @test A notification handler that closes the transport ends the object too, and is the last one called.
 * @brief `eof`, `pending_read`, and on an object that writes `eos` and `pending_write`.
 */
TYPED_TEST(AnObject, WhoseNotificationHandlerClosesItsTransportEndsOnce) {
    using object_t = typename TypeParam::hooked;
    struct closing {
        std::string hook, octets;
        texts       hooks; ///< all that are called
    };
    std::vector<closing> cases{{"eof", "one\n", {"eof"}}, {"pending_read", "one\ntw", {"pending_read"}}};
    if constexpr (!object_t::reads_only) {
        if constexpr (!is_datagram<typename TypeParam::transport_type>) {
            cases.push_back({"pending_write", "one\n", {"eof", "pending_write"}});
            cases.push_back({"eos", "one\n", {"eof", "pending_write", "pending_write", "pending_write", "pending_write", "eos"}});
        } else
            cases.push_back({"eos", "one\n", {"eof", "eos"}});
    }
    for (auto const &[hook, octets, hooks] : cases) {
        SCOPED_TRACE(hook);
        saw                 = {};
        object_t::closes_in = hook;
        object_t                                 object;
        Wire<typename TypeParam::transport_type> wire;
        ASSERT_TRUE(wire.open(object));
        object.start();
        ASSERT_TRUE(wire.send(octets));
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(object));
        EXPECT_EQ(saw.messages, texts{"one"});
        EXPECT_EQ(saw.hooks, hooks);
    }
}

/**
 * @test A timer's handler that closes the transport of its object ends it too -- the way an idle connection is let go.
 * @brief A readiness reported before that handler ran reads nothing: not the closed socket, nor who was given its number.
 */
TYPED_TEST(AnObject, WhoseTimerClosesItsTransportEndsOnce) {
    using object_t = typename TypeParam::timed;
    for (const bool ready : {false, true})
        for (const bool given : {false, true}) {
            SCOPED_TRACE(std::string(ready ? "a readiness reported" : "nothing reported") + (given ? ", its number given to another" : ""));
            with_a_successor(given, [&](Successor &successor) {
                object_t::handler = [&](object_t &object) {
                    const auto number = object.transport().native_handle();
                    if (ready)
                        object.feed_readiness();
                    object.transport().close();
                    if (given)
                        successor.takes(number);
                };
                object_t                                 object;
                Wire<typename TypeParam::transport_type> wire;
                ASSERT_TRUE(wire.open(object));
                object.start();
                object.setTimeout(1ms);
                ASSERT_NO_FATAL_FAILURE(expect_it_ended(object));
                if (successor.given()) {
                    ASSERT_NO_FATAL_FAILURE(successor.is_served());
                }
                EXPECT_EQ(saw.ends, reasons{kByItself});
            });
            if (::testing::Test::HasFatalFailure())
                return;
        }
}

/// @test A timer's handler that closes nothing leaves its object as it is, connected and served.
TYPED_TEST(AnObject, WhoseTimerClosesNothingGoesOn) {
    using object_t    = typename TypeParam::timed;
    int fired         = 0;
    object_t::handler = [&](object_t &object) {
        if (++fired < 3)
            object.setTimeout(1ms);
    };
    object_t                                 object;
    Wire<typename TypeParam::transport_type> wire;
    ASSERT_TRUE(wire.open(object));
    object.start();
    object.setTimeout(1ms);
    ASSERT_TRUE(pump_until([&] { return fired == 3; }, kBound));
    async::run_for(20ms);
    EXPECT_EQ(saw.ends, reasons{});
    ASSERT_TRUE(wire.send("one\n"));
    EXPECT_TRUE(pump_until([] { return !saw.messages.empty(); }, kBound));
    EXPECT_EQ(saw.messages, texts{"one"});
    EXPECT_TRUE(object.is_connected());
}

/**
 * @test A protocol the program ended outside a handler ends its object with `protocol_error`, whichever base it is on.
 * @brief `io<>` told 0, the peer's end, where `input<>` told -1. `close_after_deliver()` still tells 0, and so does an
 *        object that delivered what it had queued.
 */
TYPED_TEST(AnObject, WhoseProtocolIsEndedOutsideItsHandlersTellsAProtocolError) {
    using object_t = typename TypeParam::object;
    struct ending {
        char const *name;
        void (*end)(object_t &);
        int reason;
    };
    std::vector<ending> cases{
        {"not_ok()", [](object_t &object) { object.protocol()->not_ok(); }, kProtocol},
        {"clear_protocols()", [](object_t &object) { object.clear_protocols(); }, kProtocol}
    };
    if constexpr (!object_t::reads_only) {
        cases.push_back({"close_after_deliver()", [](object_t &object) { object.close_after_deliver(); }, kPeer});
        if constexpr (!is_datagram<typename TypeParam::transport_type>)
            cases.push_back(
                {"not_ok() with output queued",
                 [](object_t &object) {
                     object << "delivered" << object_t::Protocol::end;
                     object.protocol()->not_ok();
                 },
                 kPeer});
    }
    for (auto const &[name, end, reason] : cases) {
        SCOPED_TRACE(name);
        saw = {};
        object_t                                 object;
        Wire<typename TypeParam::transport_type> wire;
        ASSERT_TRUE(wire.open(object));
        object.start();
        async::run_for(5ms);
        end(object);
        ASSERT_TRUE(wire.send("one\n"));
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(object, reason));
        EXPECT_EQ(saw.messages, texts{});
    }
}

/// @test A handler that asks for the end of the delivery tells the same clean end whether output is queued or not; a protocol
///       it ends tells `protocol_error`, on every base.
TYPED_TEST(AnObject, WhoseHandlerEndsItsProtocolTellsWhatItAsked) {
    using object_t = typename TypeParam::object;
    struct ending {
        char const *name;
        void (*end)(object_t &);
        int reason;
    };
    std::vector<ending> cases{{"not_ok()", [](object_t &object) { object.protocol()->not_ok(); }, kProtocol}};
    if constexpr (!object_t::reads_only) {
        cases.push_back({"close_after_deliver(), nothing queued", [](object_t &object) { object.close_after_deliver(); }, kPeer});
        cases.push_back(
            {"close_after_deliver(), output queued",
             [](object_t &object) {
                 object << "delivered" << object_t::Protocol::end;
                 object.close_after_deliver();
             },
             kPeer});
    }
    for (auto const &[name, end, reason] : cases) {
        SCOPED_TRACE(name);
        saw               = {};
        object_t::handler = end;
        object_t                                 object;
        Wire<typename TypeParam::transport_type> wire;
        ASSERT_TRUE(wire.open(object));
        object.start();
        ASSERT_TRUE(wire.send("one\n"));
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(object, reason));
        EXPECT_EQ(saw.messages, texts{"one"});
    }
}

// ---- a server's sessions, and the server ---------------------------------------------------------------------------

template <typename Transport, typename Accept>
class Server;

template <typename Transport, typename Accept>
class Session
    : public async::tcp::client<Session<Transport, Accept>, Transport, Server<Transport, Accept>>
    , public async::with_timeout<Session<Transport, Accept>> {
    using base_t = async::tcp::client<Session<Transport, Accept>, Transport, Server<Transport, Accept>>;

public:
    using Protocol = qb::protocol::text::command<Session>;

    static inline std::function<void(Session &)> handler, on_timer;

    explicit Session(Server<Transport, Accept> &server)
        : base_t(server)
        , async::with_timeout<Session>(qb::duration::zero()) {}

    [[nodiscard]] bool
    watched() const noexcept {
        return this->async::io<Session>::_async_event.is_active();
    }

    void
    on(typename Protocol::message &&message) {
        saw.messages.emplace_back(message.text);
        if (handler)
            handler(*this);
    }
    void
    on(async::event::timer const &) {
        if (on_timer)
            on_timer(*this);
    }
    void
    on(async::event::disconnected &&event) {
        saw.ended(event, this->is_connected());
    }
};

template <typename Transport, typename Accept>
class Server : public async::tcp::server<Server<Transport, Accept>, Session<Transport, Accept>, Accept> {
public:
    reasons ends;                          ///< of the server itself
    bool    closes_when_accepting = false; ///< its handler of a new session closes the listening socket

    [[nodiscard]] bool
    watched() const noexcept {
        return this->_async_event.is_active();
    }

    void
    on(Session<Transport, Accept> &) {
        if (closes_when_accepting)
            this->transport().close();
    }
    void
    on(async::event::disconnected &&event) {
        ends.push_back(event.reason);
    }
};

template <typename Transport, typename Accept>
struct Of {
    using transport_type = Transport;
    using session        = Session<Transport, Accept>;
    using server         = Server<Transport, Accept>;
};
struct tcp : Of<transport::tcp, transport::accept> {
    static constexpr const char *name = "tcp";
};
#ifdef QB_HAS_SSL
struct tls : Of<transport::stcp, transport::saccept> {
    static constexpr const char *name = "tls";
};
#endif

template <typename Of>
class ASession : public Loop {
protected:
    using session_t = typename Of::session;

    typename Of::server                            server;
    typename Of::transport_type::transport_io_type peer;
    std::shared_ptr<session_t>                     held; ///< somebody still holds the session once its server let it go

    void
    SetUp() override {
        Loop::SetUp();
#ifdef QB_HAS_SSL
        if constexpr (is_tls<typename Of::transport_type>) {
            ASSERT_TRUE(qb::io::test::require_ssl_files());
            server.transport().init(
                qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem")));
        }
#endif
        ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), 0);
        server.start();
    }
    void
    TearDown() override {
        session_t::handler = session_t::on_timer = nullptr;
        held.reset();
        Loop::TearDown();
    }

    /// A client connects, and its session is up.
    void
    connect() {
        const auto port = server.transport().local_endpoint().port();
        if constexpr (is_tls<typename Of::transport_type>) {
            peer.set_insecure(); // self-signed local cert
            const int ret = peer.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
            ASSERT_TRUE(ret == 0 || qb::io::socket_no_error(qb::io::socket::get_last_errno()));
        } else {
            ASSERT_EQ(peer.connect_v4("127.0.0.1", port), 0);
            peer.set_nonblocking(true);
        }
        ASSERT_TRUE(pump_until(
            [&] {
                bool up = server.session_count() == 1u;
                if constexpr (is_tls<typename Of::transport_type>) {
                    if (!peer.handshake_complete() && peer.handshake_status() < 0)
                        return true;
                    up = up && peer.handshake_complete() && !server.sessions().begin()->second->transport().handshaking();
                }
                return up;
            },
            kBound));
        ASSERT_EQ(server.session_count(), 1u);
        held = server.sessions().begin()->second;
    }
    void
    send(std::string const &octets) {
        ASSERT_EQ(peer.write(octets.data(), octets.size()), static_cast<int>(octets.size()));
    }
    void
    expect_it_went_back() {
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(*held));
        EXPECT_EQ(server.session_count(), 0u) << "its server still has it";
        EXPECT_EQ(server.ends, reasons{});
        EXPECT_TRUE(server.watched());
    }
};
using Servers = ::testing::Types<tcp
#ifdef QB_HAS_SSL
                                 ,
                                 tls
#endif
                                 >;
TYPED_TEST_SUITE(ASession, Servers, ObjectName);

/// @test A session whose handler closes its transport ends once, and its server lets it go; its number is the next owner's.
TYPED_TEST(ASession, WhoseHandlerClosesItsTransportIsGivenBackToItsServer) {
    using session_t = typename TypeParam::session;
    for (const bool given : {false, true})
        for (const bool queued : {false, true}) {
            SCOPED_TRACE(std::string(given ? "its number given to another" : "its number free") + (queued ? ", its own output queued" : ""));
            with_a_successor(given, [&](Successor &successor) {
                session_t::handler = [&](session_t &session) {
                    if (queued)
                        session << "never sent" << session_t::Protocol::end;
                    const auto number = session.transport().native_handle();
                    session.transport().close();
                    if (given)
                        successor.takes(number);
                };
                this->peer = typename TypeParam::transport_type::transport_io_type{};
                ASSERT_NO_FATAL_FAILURE(this->connect());
                ASSERT_NO_FATAL_FAILURE(this->send("one\n"));
                ASSERT_NO_FATAL_FAILURE(this->expect_it_went_back());
                EXPECT_EQ(saw.messages, texts{"one"});
                this->held.reset(); // the session is destroyed: that is no end of what has its number now
                if (successor.given()) {
                    ASSERT_NO_FATAL_FAILURE(successor.is_served());
                }
            });
            if (::testing::Test::HasFatalFailure())
                return;
        }
}

/// @test The same of the handler of a session's timer.
TYPED_TEST(ASession, WhoseTimerClosesItsTransportIsGivenBackToItsServer) {
    using session_t     = typename TypeParam::session;
    session_t::on_timer = [](session_t &session) {
        session.transport().close();
    };
    ASSERT_NO_FATAL_FAILURE(this->connect());
    this->held->setTimeout(1ms);
    ASSERT_NO_FATAL_FAILURE(this->expect_it_went_back());
}

/// @test A session whose timer's handler takes it out of its server, and with it its life, is not read afterwards.
TYPED_TEST(ASession, WhoseTimerEndsItIsNotReadAfterwards) {
    using session_t     = typename TypeParam::session;
    int fired           = 0;
    session_t::on_timer = [&](session_t &session) {
        ++fired;
        auto [io, taken] = session.server().extractSession(session.id()); // the last reference: the session is destroyed here
        EXPECT_TRUE(taken);
    };
    ASSERT_NO_FATAL_FAILURE(this->connect());
    this->held->setTimeout(1ms);
    this->held.reset();
    ASSERT_TRUE(pump_until([&] { return fired == 1; }, kBound));
    async::run_for(20ms);
    EXPECT_EQ(fired, 1);
    EXPECT_EQ(this->server.session_count(), 0u);
    EXPECT_EQ(saw.ends, reasons{});
}

/// @test A session its handler takes out of its server, its transport with it, is told no end: it was handed over.
TYPED_TEST(ASession, WhoseHandlerHandsItsTransportOverIsToldNothing) {
    using session_t = typename TypeParam::session;
    std::optional<typename TypeParam::transport_type::transport_io_type> taken;
    session_t::handler = [&](session_t &session) {
        auto [io, extracted] = session.server().extractSession(session.id());
        EXPECT_TRUE(extracted);
        taken.emplace(std::move(io));
    };
    ASSERT_NO_FATAL_FAILURE(this->connect());
    ASSERT_NO_FATAL_FAILURE(this->send("one\n"));
    ASSERT_TRUE(pump_until([&] { return taken.has_value(); }, kBound));
    async::run_for(20ms);
    EXPECT_EQ(saw.ends, reasons{});
    EXPECT_TRUE(taken->is_open());
    EXPECT_FALSE(this->held->watched());
}

/// @test A server whose handler of a new session closes the listening socket ends as well; the session it accepted goes on.
TYPED_TEST(ASession, WhoseServerClosesItsListeningSocketGoesOn) {
    this->server.closes_when_accepting = true;
    ASSERT_NO_FATAL_FAILURE(this->connect());
    EXPECT_TRUE(pump_until([&] { return !this->server.ends.empty(); }, kBound)) << "the server was never told its end";
    async::run_for(20ms);
    EXPECT_EQ(this->server.ends, reasons{kByItself});
    EXPECT_FALSE(this->server.watched());
    ASSERT_NO_FATAL_FAILURE(this->send("one\n"));
    EXPECT_TRUE(pump_until([] { return !saw.messages.empty(); }, kBound));
    EXPECT_EQ(saw.messages, texts{"one"});
    EXPECT_EQ(saw.ends, reasons{});
}

// ---- an object that only writes ------------------------------------------------------------------------------------

/// An `output<>` over TCP, which closes its transport in the handler its case names.
class Writer
    : public async::output<Writer>
    , public Halves<transport::tcp> {
    void
    called(char const *hook) {
        saw.hooks.emplace_back(hook);
        if (closes_in == hook)
            this->transport().close();
    }

public:
    std::string closes_in;

    ~Writer() {
        this->_async_event.stop();
    }
    [[nodiscard]] bool
    watched() const noexcept {
        return this->_async_event.is_active();
    }
    void
    on(async::event::pending_write &&) {
        called("pending_write");
    }
    void
    on(async::event::eos &&) {
        called("eos");
    }
    void
    on(async::event::disconnected &&event) {
        saw.ended(event, this->is_connected());
    }
};

using AWriter = Loop;

/// @test An object that only writes ends the same way, by each handler it has.
TEST_F(AWriter, WhoseHandlerClosesItsTransportEndsOnce) {
    for (std::string const hook : {"pending_write", "eos"}) {
        SCOPED_TRACE(hook);
        saw = {};
        Writer               writer;
        Wire<transport::tcp> wire;
        writer.closes_in = hook;
        ASSERT_TRUE(wire.open(writer));
        writer.start();
        writer << "ab";
        ASSERT_NO_FATAL_FAILURE(expect_it_ended(writer));
        EXPECT_EQ(saw.hooks, hook == "eos" ? (texts{"pending_write", "eos"}) : (texts{"pending_write"}));
    }
}

} // namespace own_end_test
