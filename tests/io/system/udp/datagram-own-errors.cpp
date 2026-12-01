/**
 * @file qb/tests/io/system/udp/datagram-own-errors.cpp
 * @brief What concerns ONE datagram never ends a UDP object (Huly QB-1284).
 *
 * A UDP object serves every peer through one socket, and several conditions that concern a single datagram ended it --
 * `dispose()`, `on(event::disconnected)` -- or delivered a datagram that was not whole:
 *
 *   - an IPv6 datagram past IPv4's 65507 octets (up to 65527): a read took 65507, so Linux and macOS truncated it in
 *     silence and Windows refused it (WSAEMSGSIZE), which ended the object;
 *   - a datagram longer than the largest UDP payload (an AF_UNIX one): truncated and delivered as if whole;
 *   - a datagram longer than the room under `max_read_buffer_size()`: dropped by the transport, then the object ended
 *     with `buffer_overflow`;
 *   - a send its destination refuses (another family, an AF_UNIX peer gone, an unreachable host): the object ended;
 *   - on Windows, the ICMP reports of an earlier send (WSAECONNRESET, WSAENETRESET) on a socket that reports them: the
 *     object ended; a `udp::socket` made from a generic socket reported them;
 *   - a read that would block rewrote the source's length (`recvfrom` set it from a length the kernel never wrote), and a
 *     datagram dropped rewrote the source.
 *
 * Each case is red on the tree before the fix, at its own assertion.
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
#include <climits>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/udp/server.h>
#include <qb/io/stream.h>
#include <qb/io/system/sys__socket.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>

using namespace std::chrono_literals;

namespace datagram_own_errors_test {

using steady = std::chrono::steady_clock;

/// `read_within()` found no datagram.
constexpr int kNeverReady = INT_MIN;

/// The loop, run until `done()` or the budget.
template <typename Done>
[[nodiscard]] bool
pump_until(Done &&done, std::chrono::milliseconds budget = 5000ms) {
    const auto deadline = steady::now() + budget;
    while (!done()) {
        if (steady::now() >= deadline)
            return false;
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    return true;
}

/// The loop, run for `span`: what must NOT happen has had the time to.
inline void
pump_for(std::chrono::milliseconds span) {
    const auto end = steady::now() + span;
    while (steady::now() < end) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
}

/// One read of the transport once its socket is readable, within the budget: what read() returned, or kNeverReady.
inline int
read_within(qb::io::transport::udp &receiver, std::chrono::milliseconds budget = 2000ms) {
    const auto deadline = steady::now() + budget;
    do {
        if (qb::io::socket::handle_read_ready(receiver.transport().native_handle(), 5ms) > 0)
            return receiver.read();
    } while (steady::now() < deadline);
    return kNeverReady;
}

/// `size` octets that tell a truncation and a shift apart.
inline std::string
pattern(std::size_t size) {
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i)
        out[i] = static_cast<char>('a' + static_cast<int>((i * 7u + i / 251u) % 26u));
    return out;
}

[[nodiscard]] inline bool
ipv6_loopback_available() {
    qb::io::udp::socket probe;
    return probe.bind_v6(0, "::1") == 0;
}

/// A socket that sends from the loopback of `af`, with buffers a 64 KiB datagram fits in (Windows' default is 64 KiB).
inline void
open_sender(qb::io::udp::socket &sender, int af) {
    ASSERT_TRUE(sender.init(af));
    ASSERT_EQ(sender.bind(af == AF_INET6 ? qb::io::endpoint().as_in("::1", 0) : qb::io::endpoint().as_in("127.0.0.1", 0)), 0);
    ASSERT_EQ(sender.set_buffer_size(1u << 20), 0);
}

/// A port of the loopback no socket is bound to (bound, read back, closed).
inline unsigned short
closed_port_v4() {
    qb::io::udp::socket probe;
    if (probe.bind_v4(0, "127.0.0.1") != 0)
        return 0;
    const auto port = probe.local_endpoint().port();
    probe.close();
    return port;
}

/// A protocol that frames a datagram whole: its message is everything the read put in the input buffer.
template <typename IO>
class WholeDatagram : public qb::io::async::AProtocol<IO> {
public:
    struct message {
        std::string payload;
    };

    explicit WholeDatagram(IO &io) noexcept
        : qb::io::async::AProtocol<IO>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        return this->_io.in().size();
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{std::string(this->_io.in().begin(), size)});
    }
    void
    reset() noexcept final {}
};

/// An async UDP server that records what it is handed and how it ends; it answers a datagram reading "reply" with
/// "pong" to its sender.
class Server : public qb::io::async::udp::server<Server> {
public:
    using Protocol = WholeDatagram<Server>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;
    int                      disconnect_reason   = 0;

    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
        if (received.back() == "reply")
            static_cast<void>(qb::io::transport::udp::publish("pong", 4));
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++disconnected_events;
        disconnect_reason = event.reason;
    }
};

/// A read-only datagram object: `async::input` on `transport::udp`.
class InputOnly
    : public qb::io::async::input<InputOnly>
    , public qb::io::transport::udp {
public:
    using Protocol = WholeDatagram<InputOnly>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;

    InputOnly() {
        this->template switch_protocol<Protocol>(*this);
    }
    ~InputOnly() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }

    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

/// A write-only datagram object: `async::output` on `transport::udp`.
class OutputOnly
    : public qb::io::async::output<OutputOnly>
    , public qb::io::transport::udp {
public:
    std::size_t disconnected_events = 0;

    ~OutputOnly() {
        this->_async_event.stop();
    }

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
    }
};

#ifdef _WIN32
/// Turns the port-unreachable report back on, as a socket made outside `udp::socket` has it.
inline void
report_port_unreachable(socket_type handle) {
    BOOL  on    = TRUE;
    DWORD bytes = 0;
    ASSERT_EQ(::WSAIoctl(handle, SIO_UDP_CONNRESET, &on, sizeof(on), nullptr, 0, &bytes, nullptr, nullptr), 0);
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
struct unix_socket_file {
    explicit unix_socket_file(std::string_view suffix)
        : path("/tmp/qb-datagram-own-errors-" + std::to_string(::getpid()) + "-" + std::string(suffix) + ".sock") {
        ::unlink(path.c_str());
    }
    unix_socket_file(const unix_socket_file &)            = delete;
    unix_socket_file &operator=(const unix_socket_file &) = delete;
    ~unix_socket_file() {
        ::unlink(path.c_str());
    }
    std::string path;
};
#endif

} // namespace datagram_own_errors_test

using namespace datagram_own_errors_test;

// ---- the read: a datagram is taken whole, or dropped -- never truncated ----------------------------------------------

// The largest UDP payload is an IPv6 datagram's, 65527 octets: read whole. Red before: Linux and macOS read 65507 of
// them, the rest lost; Windows refused the read (WSAEMSGSIZE).
TEST(UdpDatagramOwnErrors, AnIpv6DatagramOfTheLargestUdpPayloadIsReadWhole) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    static_assert(qb::io::udp::socket::MaxReceivedDatagramSize == 65527, "the largest UDP payload: 65535 less the 8-octet header");

    qb::io::transport::udp receiver;
    ASSERT_TRUE(receiver.transport().init(AF_INET6));
    ASSERT_EQ(receiver.transport().bind_v6(0, "::1"), 0);
    ASSERT_EQ(receiver.transport().set_buffer_size(1u << 20), 0);
    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET6));

    const auto payload = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
    ASSERT_EQ(sender.write(payload.data(), payload.size(), qb::io::endpoint().as_in("::1", receiver.transport().local_endpoint().port())),
              static_cast<int>(payload.size()))
        << "the host refused to send a 65527-octet IPv6 datagram";

    ASSERT_EQ(read_within(receiver), static_cast<int>(payload.size())) << "the datagram was not read whole";
    ASSERT_EQ(receiver.pendingRead(), payload.size());
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), payload);
    EXPECT_EQ(receiver.getSource().port(), sender.local_endpoint().port());
}

// A datagram longer than the room left under the cap is taken off the socket and dropped: the read says so with
// ErrDatagramDropped, the source and the reply target stay the last delivered datagram's, and the next datagram that fits
// is read. Red before: ErrBufferLimitExceeded, which the async components turn into the object's end, and the source
// moved to the dropped datagram's sender.
TEST(UdpDatagramOwnErrors, ADatagramLongerThanTheRoomUnderTheCapIsDroppedAndMovesNothing) {
    qb::io::transport::udp receiver;
    ASSERT_TRUE(receiver.transport().init());
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
    receiver.set_max_read_buffer_size(16);
    const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", receiver.transport().local_endpoint().port());

    qb::io::udp::socket first, second;
    ASSERT_NO_FATAL_FAILURE(open_sender(first, AF_INET));
    ASSERT_NO_FATAL_FAILURE(open_sender(second, AF_INET));

    ASSERT_EQ(first.write("hello", 5, to), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity first_sender = receiver.getSource();
    ASSERT_EQ(first_sender.port(), first.local_endpoint().port());

    const auto too_long = pattern(32);
    ASSERT_EQ(second.write(too_long.data(), too_long.size(), to), 32);
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a datagram past the room under the cap must be dropped";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(receiver.pendingRead(), 5u) << "a dropped datagram adds nothing";
    EXPECT_TRUE(receiver.getSource() == first_sender) << "a dropped datagram's sender became the source";

    ASSERT_EQ(first.write("abc", 3, to), 3);
    EXPECT_EQ(read_within(receiver), 3) << "the next datagram that fits is read";
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), "helloabc");
}

// A read that would block leaves the source as the last datagram made it: recvfrom set the endpoint's length from
// `addrlen` though the kernel wrote none -- sizeof(endpoint), no address's --, so the source no longer compared equal to
// its own sender (its hash and its equality read past the address). Red before, on the socket and on the transport.
TEST(UdpDatagramOwnErrors, AReadThatWouldBlockLeavesTheSenderAsItWas) {
    qb::io::udp::socket socket;
    ASSERT_EQ(socket.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(socket.set_nonblocking(true), 0);

    const qb::io::endpoint known = qb::io::endpoint().as_in("127.0.0.1", 4242);
    qb::io::endpoint       peer  = known;
    char                   buffer[16];
    ASSERT_LT(socket.read(buffer, sizeof(buffer), peer), 0);
    ASSERT_TRUE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno())) << "the empty socket's read must would-block";
    EXPECT_EQ(peer.len(), known.len()) << "a read that would block rewrote the endpoint's length";
    EXPECT_TRUE(qb::io::transport::udp::identity(peer) == qb::io::transport::udp::identity(known));

    qb::io::transport::udp receiver;
    ASSERT_TRUE(receiver.transport().init());
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET));
    ASSERT_EQ(sender.write("x", 1, qb::io::endpoint().as_in("127.0.0.1", receiver.transport().local_endpoint().port())), 1);
    ASSERT_EQ(read_within(receiver), 1);
    const qb::io::transport::udp::identity source = receiver.getSource();

    ASSERT_EQ(receiver.transport().set_nonblocking(true), 0);
    ASSERT_LT(receiver.read(), 0);
    ASSERT_TRUE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()));
    EXPECT_EQ(receiver.getSource().len(), source.len()) << "a read that would block rewrote the source's length";
    EXPECT_TRUE(receiver.getSource() == source) << "the source no longer equals its own sender";
}

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Past the largest UDP payload -- only an AF_UNIX datagram can be (macOS caps one at 2048 octets by default) -- a
// datagram is dropped, never delivered truncated; one of the largest UDP payload is read whole. Red before: both were
// delivered as 65507 octets, as if whole.
TEST(UdpDatagramOwnErrors, ADatagramPastTheLargestUdpPayloadIsDroppedNotTruncated) {
    unix_socket_file       path{"past-the-largest"};
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(path.path), 0);
    ASSERT_EQ(receiver.transport().set_buffer_size(1u << 20), 0);
    qb::io::udp::socket sender;
    ASSERT_TRUE(sender.init(AF_UNIX));
    ASSERT_EQ(sender.set_buffer_size(1u << 20), 0);
    const auto to = qb::io::endpoint().as_un(path.path.c_str());

    const auto longest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize + 1u);
    ASSERT_EQ(sender.write(longest.data(), longest.size(), to), static_cast<int>(longest.size()));
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a datagram past the largest UDP payload must be dropped";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(receiver.pendingRead(), 0u) << "nothing of it is delivered";

    const auto largest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
    ASSERT_EQ(sender.write(largest.data(), largest.size(), to), static_cast<int>(largest.size()));
    ASSERT_EQ(read_within(receiver), static_cast<int>(largest.size())) << "the largest UDP payload is read whole";
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), largest);
}
#endif

#ifdef _WIN32
// What Windows reports of one datagram on a socket that reports it -- here the ICMP port unreachable of an earlier send,
// WSAECONNRESET -- is that datagram's: the read drops it, and the next datagram is read. Red before: the read failed with
// WSAECONNRESET, which the async components took for the socket's end.
TEST(UdpDatagramOwnErrors, AnIcmpReportOfAnEarlierSendIsDroppedNotTheSocketsEnd) {
    qb::io::transport::udp receiver;
    ASSERT_TRUE(receiver.transport().init());
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
    ASSERT_NO_FATAL_FAILURE(report_port_unreachable(receiver.transport().native_handle()));
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);

    ASSERT_EQ(receiver.transport().write("lost", 4, qb::io::endpoint().as_in("127.0.0.1", closed)), 4);
    const int first = read_within(receiver);
    ASSERT_NE(first, kNeverReady) << "Windows sent no port unreachable for a closed loopback port";
    EXPECT_EQ(first, qb::io::ErrDatagramDropped) << "the port unreachable is the earlier datagram's, not the socket's";

    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET));
    ASSERT_EQ(sender.write("next", 4, qb::io::endpoint().as_in("127.0.0.1", receiver.transport().local_endpoint().port())), 4);
    EXPECT_EQ(read_within(receiver), 4) << "the read goes on";
}

// A `udp::socket` made from a generic socket gets what init() gives one: no ICMP report -- its read of a closed port's
// answer would-blocks. Red before: the conversion left SIO_UDP_CONNRESET on, and the read failed with WSAECONNRESET.
TEST(UdpDatagramOwnErrors, AUdpSocketMadeFromAGenericSocketReportsNoPortUnreachable) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    for (const bool assigned : {false, true}) {
        SCOPED_TRACE(assigned ? "converting assignment" : "converting constructor");
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
        qb::io::udp::socket socket;
        if (assigned)
            socket = std::move(generic);
        else
            socket = qb::io::udp::socket(std::move(generic));
        ASSERT_EQ(socket.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(socket.write("lost", 4, qb::io::endpoint().as_in("127.0.0.1", closed)), 4);
        std::this_thread::sleep_for(100ms); // the port unreachable, had it been reported, is queued by now
        ASSERT_EQ(socket.set_nonblocking(true), 0);
        char             buffer[16];
        qb::io::endpoint peer;
        EXPECT_LT(socket.read(buffer, sizeof(buffer), peer), 0);
        EXPECT_EQ(qb::io::socket::get_last_errno(), WSAEWOULDBLOCK) << "the socket reported the closed port";
    }
}
#endif

// ---- the async components: one datagram never ends the object -------------------------------------------------------

// A datagram longer than the cap is dropped and the server goes on: the next one is handed over. Red before: the server
// ended (buffer_overflow) at the first.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterADatagramLongerThanItsCap) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.set_max_read_buffer_size(64);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));
        const auto too_long = pattern(200);
        ASSERT_EQ(peer.write(too_long.data(), too_long.size(), to), 200);
        ASSERT_EQ(peer.write("ok", 2, to), 2);

        EXPECT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on one datagram, reason " << server.disconnect_reason;
        EXPECT_EQ(server.received, std::vector<std::string>{"ok"});
    }
    qb::io::async::listener::current.clear();
}

// An IPv6 datagram of the largest UDP payload is handed over whole. Red before: Linux and macOS handed 65507 octets of
// it; Windows ended the server (WSAEMSGSIZE).
TEST(UdpDatagramOwnErrors, AServerHandsOverAnIpv6DatagramOfTheLargestUdpPayloadWhole) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    qb::io::async::init();
    {
        Server server;
        ASSERT_TRUE(server.transport().init(AF_INET6));
        ASSERT_EQ(server.transport().bind_v6(0, "::1"), 0);
        ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("::1", server.transport().local_endpoint().port());

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET6));
        const auto largest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
        ASSERT_EQ(peer.write(largest.data(), largest.size(), to), static_cast<int>(largest.size()));
        ASSERT_EQ(peer.write("ok", 2, to), 2);

        EXPECT_TRUE(pump_until([&] { return server.received.size() >= 2u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        ASSERT_EQ(server.received.size(), 2u);
        EXPECT_EQ(server.received[0].size(), largest.size());
        EXPECT_TRUE(server.received[0] == largest) << "the datagram was not handed over whole";
        EXPECT_EQ(server.received[1], "ok");
    }
    qb::io::async::listener::current.clear();
}

// A send the destination refuses -- another family than the socket's (EAFNOSUPPORT on Linux, EINVAL on macOS,
// WSAEAFNOSUPPORT or WSAEFAULT on Windows) -- drops that datagram, and the next one leaves. Red before: the server ended
// at the first, and the second never left.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterASendItsDestinationRefuses) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.start();

        qb::io::transport::udp client;
        ASSERT_TRUE(client.transport().init());
        ASSERT_EQ(client.transport().bind_v4(0, "127.0.0.1"), 0);

        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("::1", 9), "refused", 7), nullptr);
        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("127.0.0.1", client.transport().local_endpoint().port()), "left", 4), nullptr);
        server.ready_to_write();

        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on one refused send, reason " << server.disconnect_reason;
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused one never left";
        EXPECT_EQ(std::string_view(client.in().begin(), client.pendingRead()), "left");
    }
    qb::io::async::listener::current.clear();
}

// A read-only datagram object (`async::input` on `transport::udp`) goes on after a datagram longer than its cap. Red
// before: it ended at the first.
TEST(UdpDatagramOwnErrors, AnInputOnlyDatagramObjectGoesOnAfterADatagramLongerThanItsCap) {
    qb::io::async::init();
    {
        InputOnly reader;
        ASSERT_EQ(reader.transport().bind_v4(0, "127.0.0.1"), 0);
        reader.set_max_read_buffer_size(64);
        reader.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", reader.transport().local_endpoint().port());

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));
        const auto too_long = pattern(200);
        ASSERT_EQ(peer.write(too_long.data(), too_long.size(), to), 200);
        ASSERT_EQ(peer.write("ok", 2, to), 2);

        EXPECT_TRUE(pump_until([&] { return !reader.received.empty() || reader.disconnected_events > 0; }));
        EXPECT_EQ(reader.disconnected_events, 0u) << "the reader ended on one datagram";
        EXPECT_EQ(reader.received, std::vector<std::string>{"ok"});
    }
    qb::io::async::listener::current.clear();
}

// A write-only datagram object (`async::output` on `transport::udp`) goes on after a send its destination refuses. Red
// before: it ended at the first, and the second never left.
TEST(UdpDatagramOwnErrors, AnOutputOnlyDatagramObjectGoesOnAfterASendItsDestinationRefuses) {
    qb::io::async::init();
    {
        qb::io::transport::udp client;
        ASSERT_TRUE(client.transport().init());
        ASSERT_EQ(client.transport().bind_v4(0, "127.0.0.1"), 0);

        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        ASSERT_NE(writer.publish_to(qb::io::endpoint().as_in("::1", 9), "refused", 7), nullptr);
        ASSERT_NE(writer.publish_to(qb::io::endpoint().as_in("127.0.0.1", client.transport().local_endpoint().port()), "left", 4), nullptr);
        writer.start();

        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
        EXPECT_EQ(writer.disconnected_events, 0u) << "the writer ended on one refused send";
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused one never left";
    }
    qb::io::async::listener::current.clear();
}

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An AF_UNIX server answers a client that has gone -- its path removed: ENOENT -- and goes on serving the next. Red
// before: the answer's refusal ended the server.
TEST(UdpDatagramOwnErrors, AnAfUnixServerGoesOnAfterAnsweringAClientThatHasGone) {
    unix_socket_file server_path{"server"}, gone_path{"gone"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const auto to = qb::io::endpoint().as_un(server_path.path.c_str());
        {
            qb::io::udp::socket gone;
            ASSERT_EQ(gone.bind_un(gone_path.path), 0);
            ASSERT_EQ(gone.write("reply", 5, to), 5); // the server answers "pong" to it -- once it is gone
        }
        ::unlink(gone_path.path.c_str());
        ASSERT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
        pump_for(50ms); // the answer is written, and refused

        qb::io::udp::socket next;
        ASSERT_TRUE(next.init(AF_UNIX));
        ASSERT_EQ(next.write("ok", 2, to), 2);
        EXPECT_TRUE(pump_until([&] { return server.received.size() >= 2u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on an answer to a client that has gone";
        EXPECT_EQ(server.received, (std::vector<std::string>{"reply", "ok"}));
    }
    qb::io::async::listener::current.clear();
}
#endif
