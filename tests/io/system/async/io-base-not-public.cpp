/**
 * @file qb/tests/io/system/async/io-base-not-public.cpp
 * @brief An object whose io base is private or protected is served as one whose base is public (Huly QB-1284).
 *
 * A class keeps its io base from its own callers -- `disconnect()`, `publish()`, the watcher are not theirs -- and
 * befriends that base, which calls the class back. The async loop, the framers, a publish and the object's timer each
 * reach one of qb's bases from the class: every one of them is run here, on each of the bases a program builds on
 * directly, over sockets of the loopback. The unit is always built with warnings as errors: so does a program's.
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

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/tcp.h>
#include <qb/io/transport/udp.h>

#include "../../shared/coroutine_test_support.h"

using namespace std::chrono_literals;
namespace async = qb::io::async;
using qb::io::test::pump_until;

namespace io_base_not_public_test {

constexpr int kHandlerError = static_cast<int>(async::event::disconnect_reason::handler_error);

/// Its socket's address, as a peer writes to it.
template <typename Datagram>
[[nodiscard]] qb::io::endpoint
address_of(Datagram &object) {
    return qb::io::endpoint().as_in("127.0.0.1", object.transport().local_endpoint().port());
}

/// A datagram socket of the case, and all it was sent.
class Peer {
    qb::io::transport::udp _udp;

public:
    std::string received;

    Peer() {
        EXPECT_TRUE(_udp.transport().init());
        EXPECT_EQ(_udp.transport().bind_v4(0, "127.0.0.1"), 0);
    }
    [[nodiscard]] qb::io::endpoint
    at() {
        return address_of(_udp);
    }
    void
    drain() {
        while (qb::io::socket::handle_read_ready(_udp.transport().native_handle(), 0ms) > 0) {
            if (_udp.read() > 0)
                received.append(_udp.in().begin(), _udp.pendingRead());
            _udp.in().reset();
        }
    }
    void
    send(std::string_view text, qb::io::endpoint const &to) {
        EXPECT_EQ(_udp.transport().write(text.data(), text.size(), to), static_cast<int>(text.size()));
    }
};

/// What a class says to give an io base that is not public the class back.
#define QB_TEST_BEFRIENDS(BASE) \
    friend BASE;                \
    friend async::base<BASE, async::event::io>

/// Writes datagrams, on an `output<>` its callers do not see; its timer's handler may throw.
#define QB_TEST_SPEAKER(NAME, ACCESS)                            \
    class NAME                                                   \
        : ACCESS async::output<NAME>                             \
        , public async::with_timeout<NAME>                       \
        , public qb::io::transport::udp {                        \
        using wire_t = async::output<NAME>;                      \
        QB_TEST_BEFRIENDS(wire_t);                               \
                                                                 \
    public:                                                      \
        static constexpr bool has_server = false;                \
        int                   fires      = 0;                    \
                                                                 \
        NAME()                                                   \
            : async::with_timeout<NAME>(10ms) {}                 \
        ~NAME() {                                                \
            this->wire_t::_async_event.stop();                   \
        }                                                        \
        void                                                     \
        say(std::string_view text, qb::io::endpoint const &to) { \
            ASSERT_TRUE(transport().init());                     \
            wire_t::start();                                     \
            setDestination(to);                                  \
            static_cast<wire_t &>(*this) << text;                \
        }                                                        \
        [[nodiscard]] bool                                       \
        ended() const {                                          \
            return !wire_t::is_connected();                      \
        }                                                        \
        void                                                     \
        on(async::event::timer &) {                              \
            ++fires;                                             \
            throw std::runtime_error("the timer's handler");     \
        }                                                        \
    }

/// Reads the lines datagrams bring, on an `input<>`.
#define QB_TEST_LISTENER(NAME, ACCESS)                                           \
    class NAME                                                                   \
        : ACCESS async::input<NAME>                                              \
        , public qb::io::transport::udp {                                        \
        using wire_t = async::input<NAME>;                                       \
        QB_TEST_BEFRIENDS(wire_t);                                               \
                                                                                 \
    public:                                                                      \
        using Protocol                   = qb::protocol::text::command<NAME>;    \
        static constexpr bool has_server = false;                                \
        std::string           received;                                          \
                                                                                 \
        ~NAME() {                                                                \
            this->wire_t::_async_event.stop();                                   \
        }                                                                        \
        void                                                                     \
        hear() {                                                                 \
            ASSERT_EQ(transport().bind_v4(0, "127.0.0.1"), 0);                   \
            ASSERT_NE(this->template switch_protocol<Protocol>(*this), nullptr); \
            wire_t::start();                                                     \
        }                                                                        \
        void                                                                     \
        on(Protocol::message &&line) {                                           \
            received += line.text;                                               \
        }                                                                        \
        void                                                                     \
        on(async::event::disconnected &&) {}                                     \
    }

/// Echoes the lines of a connection, on BASES; what its timer's handler throws ends it.
#define QB_TEST_CONNECTION(NAME, READS, WRITES, ...)                             \
    class NAME                                                                   \
        : __VA_ARGS__                                                            \
        , public async::with_timeout<NAME>                                       \
        , public qb::io::transport::tcp {                                        \
        using in_t  = async::READS<NAME>;                                        \
        using out_t = async::WRITES<NAME>;                                       \
        friend async::io<NAME>;                                                  \
        friend async::input<NAME>;                                               \
        friend async::output<NAME>;                                              \
        friend async::base<in_t, async::event::io>;                              \
        friend async::base<async::output<NAME>, async::event::io>;               \
                                                                                 \
    public:                                                                      \
        using Protocol                   = qb::protocol::text::command<NAME>;    \
        static constexpr bool has_server = false;                                \
        std::string           received;                                          \
        std::vector<int>      reasons; /* of each end it was told */             \
                                                                                 \
        NAME()                                                                   \
            : async::with_timeout<NAME>(qb::duration::zero()) {}                 \
        ~NAME() {                                                                \
            this->in_t::_async_event.stop();                                     \
            this->out_t::_async_event.stop();                                    \
        }                                                                        \
        void                                                                     \
        serve() {                                                                \
            ASSERT_NE(in_t::template switch_protocol<Protocol>(*this), nullptr); \
            in_t::start();                                                       \
            if constexpr (!std::is_same_v<in_t, out_t>)                          \
                out_t::start();                                                  \
        }                                                                        \
        void                                                                     \
        on(Protocol::message &&line) {                                           \
            received += line.text;                                               \
            static_cast<out_t &>(*this) << line.text << Protocol::end;           \
        }                                                                        \
        void                                                                     \
        on(async::event::timer &) {                                              \
            throw std::runtime_error("the timer's handler");                     \
        }                                                                        \
        void                                                                     \
        on(async::event::disconnected &&event) {                                 \
            reasons.push_back(event.reason);                                     \
        }                                                                        \
    }

QB_TEST_SPEAKER(PrivateSpeaker, private);
QB_TEST_SPEAKER(ProtectedSpeaker, protected);
QB_TEST_LISTENER(PrivateListener, private);
QB_TEST_LISTENER(ProtectedListener, protected);
QB_TEST_CONNECTION(PrivateConnection, io, io, private async::io<PrivateConnection>);
QB_TEST_CONNECTION(ProtectedConnection, io, io, protected async::io<ProtectedConnection>);
QB_TEST_CONNECTION(PrivateHalves, input, output, private async::input<PrivateHalves>, private async::output<PrivateHalves>);
QB_TEST_CONNECTION(OnePublicHalf, input, output, public async::input<OnePublicHalf>, protected async::output<OnePublicHalf>);

/// A `tcp::client` its callers do not see: its lines, which the framer reads in that base's buffer.
#define QB_TEST_CLIENT(NAME, ACCESS)                                                          \
    class NAME : ACCESS async::tcp::client<NAME, qb::io::transport::tcp> {                    \
        using net_t = async::tcp::client<NAME, qb::io::transport::tcp>;                       \
        friend net_t;                                                                         \
        QB_TEST_BEFRIENDS(async::io<NAME>);                                                   \
                                                                                              \
    public:                                                                                   \
        using Protocol = qb::protocol::text::command<NAME>;                                   \
        std::string      received;                                                            \
        std::vector<int> reasons;                                                             \
                                                                                              \
        void                                                                                  \
        call(std::uint16_t port) {                                                            \
            ASSERT_EQ(transport().connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done); \
            net_t::start();                                                                   \
        }                                                                                     \
        void                                                                                  \
        on(Protocol::message &&line) {                                                        \
            received += line.text;                                                            \
            static_cast<net_t &>(*this) << line.text << Protocol::end;                        \
        }                                                                                     \
        void                                                                                  \
        on(async::event::disconnected &&event) {                                              \
            reasons.push_back(event.reason);                                                  \
        }                                                                                     \
    }
QB_TEST_CLIENT(PrivateClient, private);
QB_TEST_CLIENT(ProtectedClient, protected);

/// Runs the loop with nothing of a case left in it.
class IoBaseNotPublic : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }

    template <typename Speaker>
    static void
    speaks() {
        Peer    peer;
        Speaker object;
        ASSERT_NO_FATAL_FAILURE(object.say("hush", peer.at()));
        EXPECT_TRUE(pump_until(
            [&] {
                peer.drain();
                return peer.received.size() >= 4 && object.fires >= 3;
            },
            5s))
            << "sent [" << peer.received << "], " << object.fires << " fires";
        EXPECT_EQ(peer.received, "hush");
        EXPECT_FALSE(object.ended()) << "an object that serves every peer ended on what its timer's handler threw";
    }
    template <typename Listener>
    static void
    listens() {
        Peer     peer;
        Listener object;
        ASSERT_NO_FATAL_FAILURE(object.hear());
        peer.send("ab\ncd\n", address_of(object));
        EXPECT_TRUE(pump_until([&] { return object.received.size() >= 4; }, 5s));
        EXPECT_EQ(object.received, "abcd");
    }
    template <typename Client>
    static void
    calls() {
        qb::io::tcp::listener listener;
        qb::io::tcp::socket   peer;
        Client                object;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        ASSERT_NO_FATAL_FAILURE(object.call(listener.local_endpoint().port()));
        ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
        peer.set_nonblocking(true);
        ASSERT_EQ(peer.write("ab\ncd\n", 6), 6);
        std::string back;
        EXPECT_TRUE(pump_until(
            [&] {
                char      octets[16];
                const int got = peer.read(octets, sizeof octets);
                if (got > 0)
                    back.append(octets, static_cast<std::size_t>(got));
                return back.size() >= 6;
            },
            5s));
        EXPECT_EQ(object.received, "abcd");
        EXPECT_EQ(back, "ab\ncd\n");
        peer.close();
        EXPECT_TRUE(pump_until([&] { return !object.reasons.empty(); }, 5s)) << "its peer's end was not told";
    }
    /// Lines echoed; then its timer's handler throws, and it ends on each of its io bases.
    template <typename Connection>
    static void
    echoes_and_ends(std::vector<int> const &reasons) {
        qb::io::tcp::listener listener;
        qb::io::tcp::socket   peer;
        Connection            object;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
        ASSERT_EQ(listener.accept(object.transport()), qb::io::SocketStatus::Done);
        object.transport().set_nonblocking(true);
        peer.set_nonblocking(true);
        ASSERT_NO_FATAL_FAILURE(object.serve());
        ASSERT_EQ(peer.write("ab\ncd\n", 6), 6);
        std::string back;
        EXPECT_TRUE(pump_until(
            [&] {
                char      octets[16];
                const int got = peer.read(octets, sizeof octets);
                if (got > 0)
                    back.append(octets, static_cast<std::size_t>(got));
                return back.size() >= 6;
            },
            5s));
        EXPECT_EQ(object.received, "abcd");
        EXPECT_EQ(back, "ab\ncd\n");
        EXPECT_TRUE(object.reasons.empty()) << "it ended before its timer";
        object.setTimeout(10ms);
        EXPECT_TRUE(pump_until([&] { return object.reasons.size() >= reasons.size(); }, 5s)) << "it was served on";
        EXPECT_EQ(object.reasons, reasons);
        EXPECT_FALSE(object.transport().is_open());
    }
};

} // namespace io_base_not_public_test

using namespace io_base_not_public_test;

TEST_F(IoBaseNotPublic, AnOutputWritesAndItsTimerRunsOn) {
    speaks<PrivateSpeaker>();
    speaks<ProtectedSpeaker>();
}

TEST_F(IoBaseNotPublic, AnInputReadsItsLines) {
    listens<PrivateListener>();
    listens<ProtectedListener>();
}

TEST_F(IoBaseNotPublic, ATcpClientReadsAndWritesItsLines) {
    calls<PrivateClient>();
    calls<ProtectedClient>();
}

TEST_F(IoBaseNotPublic, AConnectionIsReadWrittenAndEndedByWhatItsTimerThrows) {
    echoes_and_ends<PrivateConnection>({kHandlerError});
    echoes_and_ends<ProtectedConnection>({kHandlerError});
}

TEST_F(IoBaseNotPublic, AConnectionOnAnInputAndAnOutputIsEndedOnBoth) {
    echoes_and_ends<PrivateHalves>({kHandlerError, kHandlerError});
    echoes_and_ends<OnePublicHalf>({kHandlerError, kHandlerError});
}
