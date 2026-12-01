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
 *   - a send its destination refuses (another family, a port 0, a broadcast the socket may not send, an AF_UNIX peer
 *     gone or unnamed, a datagram past the socket's buffer): the object ended;
 *   - the report of an earlier send -- on Windows the ICMP reports (WSAECONNRESET, WSAENETRESET) of a socket that
 *     reports them, on POSIX a connected socket's (ECONNREFUSED): the object ended; a `udp::socket` made from a generic
 *     socket reported them on Windows;
 *   - a read that would block rewrote the source's length (`recvfrom` set it from a length the kernel never wrote), and a
 *     datagram dropped rewrote the source.
 *
 * Each case is red on the tree before the fix, at its own assertion, or held by a mutant of the fix -- on the platforms
 * its comment names: a connected socket's empty destination is Linux's and macOS's (Winsock sent it before), its answer
 * to its peer macOS's (Linux and Windows send to the one named).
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
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <sys/socket.h>
#include <sys/un.h>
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

/// A transport bound on the IPv4 loopback, to receive what an object sends.
inline void
open_receiver(qb::io::transport::udp &receiver) {
    ASSERT_TRUE(receiver.transport().init());
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
}

inline qb::io::endpoint
loopback_of(qb::io::transport::udp &t) {
    return qb::io::endpoint().as_in("127.0.0.1", t.transport().local_endpoint().port());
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
/// A path for an AF_UNIX socket of this case, removed before and after.
struct unix_path {
    explicit unix_path(std::string_view suffix)
        : path("/tmp/qb-doe-" + std::to_string(::getpid()) + "-" + std::string(suffix)) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    unix_path(const unix_path &)            = delete;
    unix_path &operator=(const unix_path &) = delete;
    ~unix_path() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    [[nodiscard]] qb::io::endpoint
    endpoint() const {
        return qb::io::endpoint().as_un(path.c_str());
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
    if (sender.write(payload.data(), payload.size(), qb::io::endpoint().as_in("::1", receiver.transport().local_endpoint().port()))
        != static_cast<int>(payload.size()))
        GTEST_SKIP() << "this host sends no 65527-octet IPv6 datagram (error " << qb::io::socket::get_last_errno() << ")";

    ASSERT_EQ(read_within(receiver), static_cast<int>(payload.size())) << "the datagram was not read whole";
    ASSERT_EQ(receiver.pendingRead(), payload.size());
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), payload);
    EXPECT_EQ(receiver.getSource().port(), sender.local_endpoint().port());
}

// A datagram longer than the room left under the cap is taken off the socket and dropped: the read says so with
// ErrDatagramDropped and counts it, the source and the reply target stay the last delivered datagram's, and a datagram
// that fills the room exactly is read. Red before: ErrBufferLimitExceeded, which the async components turn into the
// object's end, and the source moved to the dropped datagram's sender.
TEST(UdpDatagramOwnErrors, ADatagramLongerThanTheRoomUnderTheCapIsDroppedAndMovesNothing) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    receiver.set_max_read_buffer_size(16);
    const qb::io::endpoint to = loopback_of(receiver);

    qb::io::transport::udp first;
    ASSERT_NO_FATAL_FAILURE(open_receiver(first));
    qb::io::udp::socket second;
    ASSERT_NO_FATAL_FAILURE(open_sender(second, AF_INET));

    ASSERT_EQ(first.transport().write("hello", 5, to), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity first_sender = receiver.getSource();
    ASSERT_EQ(first_sender.port(), first.transport().local_endpoint().port());

    const auto too_long = pattern(32);
    ASSERT_EQ(second.write(too_long.data(), too_long.size(), to), 32);
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a datagram past the room under the cap must be dropped";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(receiver.dropped_reads(), 1u);
    EXPECT_EQ(receiver.pendingRead(), 5u) << "a dropped datagram adds nothing";
    EXPECT_TRUE(receiver.getSource() == first_sender) << "a dropped datagram's sender became the source";
    ASSERT_NE(receiver.publish("r", 1), nullptr);
    ASSERT_EQ(receiver.write(), 1);
    EXPECT_EQ(read_within(first, 1000ms), 1) << "a dropped datagram's sender became the reply target";

    const auto exact = pattern(11); // the room left: 16 less the 5 kept
    ASSERT_EQ(first.transport().write(exact.data(), exact.size(), to), 11);
    EXPECT_EQ(read_within(receiver), 11) << "a datagram that fills the room exactly is read";
    EXPECT_EQ(receiver.pendingRead(), 16u);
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
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET));
    ASSERT_EQ(sender.write("x", 1, loopback_of(receiver)), 1);
    ASSERT_EQ(read_within(receiver), 1);
    const qb::io::transport::udp::identity source = receiver.getSource();

    ASSERT_EQ(receiver.transport().set_nonblocking(true), 0);
    ASSERT_LT(receiver.read(), 0);
    ASSERT_TRUE(qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()));
    EXPECT_EQ(receiver.getSource().len(), source.len()) << "a read that would block rewrote the source's length";
    EXPECT_TRUE(receiver.getSource() == source) << "the source no longer equals its own sender";
}

#ifndef _WIN32
// A connected socket -- one converted from a generic socket -- reports an earlier send's ICMP port unreachable at its next
// read (ECONNREFUSED): that report is the earlier datagram's, not the socket's. Red before: the read failed with
// ECONNREFUSED, which the async components took for the socket's end.
TEST(UdpDatagramOwnErrors, AConnectedSocketsReportOfAnEarlierSendIsDropped) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("127.0.0.1", closed)), 0);
    qb::io::transport::udp receiver;
    receiver.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_EQ(::send(receiver.transport().native_handle(), "lost", 4, 0), 4);
    const int first = read_within(receiver);
    if (first == kNeverReady)
        GTEST_SKIP() << "no port unreachable came back for a closed loopback port: the case proves nothing here";
    EXPECT_EQ(first, qb::io::ErrDatagramDropped) << "a connected socket's report of an earlier send is not the socket's";
    EXPECT_EQ(receiver.dropped_reads(), 1u);
}
#endif

// A connected socket -- one converted from a generic socket -- sends a datagram whose destination was never set to its
// peer: an empty destination names no address. Red before on Linux and macOS: it was passed as an address of length 0,
// refused (EINVAL). Winsock sent it to the peer before too (measured, win-udp-1284-8): a Linux and macOS witness.
TEST(UdpDatagramOwnErrors, AConnectedSocketSendsToItsPeerWhenNoDestinationIsSet) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    qb::io::transport::udp sender;
    sender.transport() = qb::io::udp::socket(std::move(generic));
    ASSERT_NE(sender.publish("x", 1), nullptr); // no destination set: the empty one
    EXPECT_EQ(sender.write(), 1) << "an empty destination did not name the connected peer";
    EXPECT_EQ(read_within(peer, 1000ms), 1);
}

// A connected socket answers what it read: the reply target is the datagram's source, its peer, named. Red before on
// macOS and the BSDs, whose connected socket refuses any destination named (EISCONN): the first answer ended the object.
// Linux and Windows send to the one named.
TEST(UdpDatagramOwnErrors, AConnectedSocketAnswersTheSourceOfWhatItRead) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));
    const auto local      = connected.transport().local_endpoint();
    ASSERT_NE(local.port(), 0);

    ASSERT_EQ(peer.transport().write("ask", 3, qb::io::endpoint().as_in("127.0.0.1", local.port())), 3);
    ASSERT_EQ(read_within(connected), 3);
    ASSERT_NE(connected.publish("answer", 6), nullptr); // to the reply target: the source, named
    EXPECT_EQ(connected.write(), 6) << "the answer to the connected peer was refused, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 0u);
    EXPECT_EQ(read_within(peer, 1000ms), 6);
    EXPECT_EQ(std::string_view(peer.in().begin(), peer.pendingRead()), "answer");
}

// A connected socket sends a datagram named to ANOTHER destination: never to its peer. Linux and Windows send it to the
// one named; macOS and the BSDs refuse it (EISCONN) and drop it -- only a datagram named to the peer goes there unnamed
// (review 3, m2: nothing held the comparison that tells them apart).
TEST(UdpDatagramOwnErrors, AConnectedSocketNeverSendsToItsPeerWhatWasNamedToAnother) {
    qb::io::transport::udp peer;
    ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
    qb::io::transport::udp other;
    ASSERT_NO_FATAL_FAILURE(open_receiver(other));
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(loopback_of(peer)), 0);
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));

    ASSERT_NE(connected.publish_to(loopback_of(other), "elsewhere", 9), nullptr);
    const int ret = connected.write();
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    EXPECT_EQ(ret, qb::io::ErrDatagramDropped) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 1u);
#else
    EXPECT_EQ(ret, 9) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(read_within(other, 1000ms), 9) << "the datagram never reached the destination it named";
#endif
    EXPECT_EQ(read_within(peer, 200ms), kNeverReady) << "a datagram named to another destination reached the connected peer";
}

#if defined(__APPLE__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A sender XNU reports with an address longer than an endpoint holds -- an AF_UNIX path past sun_path, which its bind()
// takes up to SOCK_MAXADDRLEN -- is held cut to what an endpoint holds. Red before: the source kept the length reported,
// past its storage, and its hash, its equality and an answer's send read past it (review 3, m1).
TEST(UdpDatagramOwnErrors, ASenderReportedLongerThanAnEndpointHoldsIsCutToIt) {
    const std::string at  = "/tmp/qb-doe-" + std::to_string(::getpid()) + "-cut";
    std::string       far = "/tmp/qb-doe-" + std::to_string(::getpid()) + "-";
    far.append(150 - far.size(), 'l'); // past sun_path's 104 octets
    ::unlink(at.c_str());
    ::unlink(far.c_str());
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at), 0);
    const int sender = ::socket(AF_UNIX, SOCK_DGRAM, 0);
    ASSERT_GE(sender, 0);
    alignas(sockaddr_un) unsigned char name[offsetof(sockaddr_un, sun_path) + 151] = {};
    const auto                         length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + far.size() + 1);
    name[0]                                   = static_cast<unsigned char>(length); // sun_len
    name[1]                                   = AF_UNIX;
    std::memcpy(name + offsetof(sockaddr_un, sun_path), far.data(), far.size());
    if (::bind(sender, reinterpret_cast<const sockaddr *>(name), length) != 0) {
        const int error = errno;
        ::close(sender);
        GTEST_SKIP() << "this system refused a path past sun_path (errno " << error << "): the case proves nothing here";
    }
    const qb::io::endpoint to = qb::io::endpoint().as_un(at.c_str());
    ASSERT_EQ(::sendto(sender, "x", 1, 0, &to.sa_, to.len()), 1);
    EXPECT_EQ(read_within(receiver), 1);
    EXPECT_LE(receiver.getSource().len(), sizeof(sockaddr_un)) << "the source's length passed what an endpoint holds";
    ::close(sender);
    ::unlink(far.c_str());
    ::unlink(at.c_str());
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Past the largest UDP payload -- only an AF_UNIX datagram can be (macOS caps one at 2048 octets by default) -- a
// datagram is dropped, never delivered truncated, and the source stays the last delivered one's; one of the largest UDP
// payload is read whole. Red before: both were delivered as 65507 octets, as if whole.
TEST(UdpDatagramOwnErrors, ADatagramPastTheLargestUdpPayloadIsDroppedNotTruncated) {
    unix_path              at{"past-the-largest"}, a_path{"past-a"}, b_path{"past-b"};
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at.path), 0);
    ASSERT_EQ(receiver.transport().set_buffer_size(1u << 20), 0);
    qb::io::udp::socket a, b;
    ASSERT_EQ(a.bind_un(a_path.path), 0);
    ASSERT_EQ(b.bind_un(b_path.path), 0);
    ASSERT_EQ(b.set_buffer_size(1u << 20), 0);

    ASSERT_EQ(a.write("first", 5, at.endpoint()), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity a_identity = receiver.getSource();
    receiver.flush(receiver.pendingRead());

    const auto longest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize + 1u);
    ASSERT_EQ(b.write(longest.data(), longest.size(), at.endpoint()), static_cast<int>(longest.size()));
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a datagram past the largest UDP payload must be dropped";
    EXPECT_EQ(qb::io::socket::get_last_errno(), EMSGSIZE);
    EXPECT_EQ(receiver.pendingRead(), 0u) << "nothing of it is delivered";
    EXPECT_TRUE(receiver.getSource() == a_identity) << "the dropped datagram's sender became the source";

    const auto largest = pattern(qb::io::udp::socket::MaxReceivedDatagramSize);
    ASSERT_EQ(b.write(largest.data(), largest.size(), at.endpoint()), static_cast<int>(largest.size()));
    ASSERT_EQ(read_within(receiver), static_cast<int>(largest.size())) << "the largest UDP payload is read whole";
    EXPECT_EQ(std::string_view(receiver.in().begin(), receiver.pendingRead()), largest);
    EXPECT_FALSE(receiver.getSource() == a_identity) << "a delivered datagram's sender is the source";
}
#endif

#ifdef _WIN32
// What Windows reports of one datagram on a socket that reports it -- here the ICMP port unreachable of an earlier send,
// WSAECONNRESET -- is that datagram's: the read drops it, and the next datagram is read. Red before: the read failed with
// WSAECONNRESET, which the async components took for the socket's end.
TEST(UdpDatagramOwnErrors, AnIcmpReportOfAnEarlierSendIsDroppedNotTheSocketsEnd) {
    qb::io::transport::udp receiver;
    ASSERT_NO_FATAL_FAILURE(open_receiver(receiver));
    ASSERT_NO_FATAL_FAILURE(report_port_unreachable(receiver.transport().native_handle()));
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);

    ASSERT_EQ(receiver.transport().write("lost", 4, qb::io::endpoint().as_in("127.0.0.1", closed)), 4);
    const int first = read_within(receiver);
    if (first == kNeverReady)
        GTEST_SKIP() << "Windows sent no port unreachable for a closed loopback port: the case proves nothing here";
    EXPECT_EQ(first, qb::io::ErrDatagramDropped) << "the port unreachable is the earlier datagram's, not the socket's";
    EXPECT_EQ(receiver.dropped_reads(), 1u);

    qb::io::udp::socket sender;
    ASSERT_NO_FATAL_FAILURE(open_sender(sender, AF_INET));
    ASSERT_EQ(sender.write("next", 4, loopback_of(receiver)), 4);
    EXPECT_EQ(read_within(receiver), 4) << "the read goes on";
}

// A `udp::socket` made from a generic socket gets what init() gives one: no ICMP report. A socket that reports them gets
// its port unreachable within the window first -- else the case proves nothing on this host and is skipped. Red before:
// the conversion left SIO_UDP_CONNRESET on, and the read failed with WSAECONNRESET.
TEST(UdpDatagramOwnErrors, AUdpSocketMadeFromAGenericSocketReportsNoPortUnreachable) {
    const auto closed = closed_port_v4();
    ASSERT_NE(closed, 0);
    const auto to = qb::io::endpoint().as_in("127.0.0.1", closed);
    {
        qb::io::udp::socket reporting;
        ASSERT_TRUE(reporting.init());
        ASSERT_EQ(reporting.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_NO_FATAL_FAILURE(report_port_unreachable(reporting.native_handle()));
        ASSERT_EQ(reporting.write("lost", 4, to), 4);
        if (qb::io::socket::handle_read_ready(reporting.native_handle(), 500ms) <= 0)
            GTEST_SKIP() << "no port unreachable came back within 500 ms on this host: the window proves nothing";
    }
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
        ASSERT_EQ(socket.write("lost", 4, to), 4);
        if (qb::io::socket::handle_read_ready(socket.native_handle(), 500ms) > 0) {
            char             buffer[16];
            qb::io::endpoint peer;
            EXPECT_LT(socket.read(buffer, sizeof(buffer), peer), 0);
            EXPECT_NE(qb::io::socket::get_last_errno(), WSAECONNRESET) << "the converted socket reported the closed port";
        }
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
        EXPECT_EQ(server.dropped_reads(), 1u);
        EXPECT_EQ(server.bytes_read(), 2u) << "a dropped datagram was counted as read -- (size_t)-3 octets";
    }
    qb::io::async::listener::current.clear();
}

// A run of datagrams the server drops does not hold its answers back: a dispatch whose read dropped one is served, and
// its write half runs. Red before: the server ended at the first; on the fix's first round, a dispatch that dropped its
// datagram returned before writing, and the answer waited for the run to end.
TEST(UdpDatagramOwnErrors, AServerAnswersWhileItDropsARunOfDatagrams) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        server.set_max_read_buffer_size(64);
        server.start();
        const qb::io::endpoint to = qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

        qb::io::udp::socket flood;
        ASSERT_NO_FATAL_FAILURE(open_sender(flood, AF_INET));
        const auto too_long = pattern(200);
        for (int i = 0; i < 50; ++i)
            ASSERT_EQ(flood.write(too_long.data(), too_long.size(), to), 200);
        qb::io::transport::udp peer;
        ASSERT_NO_FATAL_FAILURE(open_receiver(peer));
        // The run is queued at the server before its answer is: the verdict watches the server's own write queue, never
        // when the loopback delivers the answer (review 3, m4: the peer's readiness raced the run on macOS and Windows).
        ASSERT_GT(qb::io::socket::handle_read_ready(server.transport().native_handle(), std::chrono::seconds(1)), 0)
            << "the run never reached the server";
        ASSERT_NE(server.publish_to(loopback_of(peer), "late", 4), nullptr);
        server.ready_to_write();

        const auto deadline = steady::now() + 5s;
        while (server.pendingWrite() != 0u && server.dropped_reads() < 50u && server.disconnected_events == 0 && steady::now() < deadline)
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        EXPECT_EQ(server.pendingWrite(), 0u) << "the answer never left";
        EXPECT_LT(server.dropped_reads(), 50u) << "the answer waited for the whole run of datagrams the server dropped";
        EXPECT_EQ(read_within(peer, 1000ms), 4);
        EXPECT_GE(server.dropped_reads(), 1u) << "the server read none of the run: the case proves nothing";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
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
        if (peer.write(largest.data(), largest.size(), to) != static_cast<int>(largest.size()))
            GTEST_SKIP() << "this host sends no 65527-octet IPv6 datagram (error " << qb::io::socket::get_last_errno() << ")";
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

// Sends their destinations refuse drop each datagram, counted, and the next one leaves: another family than the socket's
// (EAFNOSUPPORT on Linux, EINVAL on macOS, WSAEAFNOSUPPORT or WSAEFAULT on Windows), a port 0 (EINVAL on Linux -- a port
// a spoofed sender's datagram makes the reply target; Winsock sends it), a broadcast the socket may not send (EACCES), a
// destination never set. Red before: the server ended at the first, and the last never left.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterSendsTheirDestinationsRefuse) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(server.transport().set_broadcast(false), 0);
        server.start();

        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));

        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("::1", 9), "family", 6), nullptr);
        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("127.0.0.1", 0), "port 0", 6), nullptr);
        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("255.255.255.255", 9), "broadcast", 9), nullptr);
        ASSERT_NE(server.publish_to(qb::io::endpoint{}, "nowhere", 7), nullptr); // a destination never set
        ASSERT_NE(server.publish_to(loopback_of(client), "left", 4), nullptr);
        server.ready_to_write();

        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on a refused send, reason " << server.disconnect_reason;
#if defined(__linux__)
        EXPECT_EQ(server.dropped_writes(), 4u);
#elif defined(__APPLE__)
        EXPECT_EQ(server.dropped_writes(), 3u); // measured on qb's macOS lane (2026-12-01): one of the four leaves
#else
        EXPECT_GE(server.dropped_writes(), 3u); // Winsock sends a datagram to a port 0 (measured): the other three are refused
#endif
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused ones never left";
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
        EXPECT_EQ(reader.bytes_read(), 2u) << "a dropped datagram was counted as read -- (size_t)-3 octets";
    }
    qb::io::async::listener::current.clear();
}

// A write-only datagram object (`async::output` on `transport::udp`) goes on after a send its destination refuses. Red
// before: it ended at the first, and the second never left.
TEST(UdpDatagramOwnErrors, AnOutputOnlyDatagramObjectGoesOnAfterASendItsDestinationRefuses) {
    qb::io::async::init();
    {
        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));

        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        ASSERT_NE(writer.publish_to(qb::io::endpoint().as_in("::1", 9), "refused", 7), nullptr);
        ASSERT_NE(writer.publish_to(loopback_of(client), "left", 4), nullptr);
        writer.start();

        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
        EXPECT_EQ(writer.disconnected_events, 0u) << "the writer ended on one refused send";
        EXPECT_EQ(writer.dropped_writes(), 1u);
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused one never left";
    }
    qb::io::async::listener::current.clear();
}

#ifdef _WIN32
// The ICMP report of a server's own answer to a closed port, on a socket that reports it, is dropped as the earlier
// datagram's, and the server reads on. Red before: its read failed with WSAECONNRESET, and the server ended.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterAnIcmpReportOfItsOwnAnswer) {
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
        ASSERT_NO_FATAL_FAILURE(report_port_unreachable(server.transport().native_handle()));
        server.start();
        const auto closed = closed_port_v4();
        ASSERT_NE(closed, 0);
        ASSERT_NE(server.publish_to(qb::io::endpoint().as_in("127.0.0.1", closed), "lost", 4), nullptr);
        server.ready_to_write();
        if (!pump_until([&] { return server.dropped_reads() > 0u || server.disconnected_events > 0; }, 2000ms))
            GTEST_SKIP() << "Windows reported no port unreachable: the case proves nothing here";

        qb::io::udp::socket peer;
        ASSERT_NO_FATAL_FAILURE(open_sender(peer, AF_INET));
        ASSERT_EQ(peer.write("ok", 2, qb::io::endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port())), 2);
        EXPECT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on the report of its own answer";
        EXPECT_EQ(server.received, std::vector<std::string>{"ok"});
    }
    qb::io::async::listener::current.clear();
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An AF_UNIX server's answers its peers refuse -- an unnamed sender's (ENOTCONN: Linux reports
// an unbound sender with no address), the empty one of a reply target
// never set (ENOTCONN), a path gone (ENOENT), a path through a file (ENOTDIR), a symlink loop (ELOOP), a socket closed
// (ECONNREFUSED), a stream listener's (EPROTOTYPE), a datagram past the socket's buffer (EMSGSIZE) -- each drop one
// datagram, counted, and the server answers the next. Red before: the first refusal ended the server.
TEST(UdpDatagramOwnErrors, AnAfUnixServerGoesOnAfterAnswersItsPeersRefuse) {
    unix_path server_path{"srv"}, gone{"gone"}, file{"file"}, loop_a{"loop-a"}, loop_b{"loop-b"}, closed{"closed"}, stream{"stream"},
        named{"named"};
    {
        std::ofstream{file.path} << "x";
    }
    std::filesystem::create_symlink(loop_b.path, loop_a.path);
    std::filesystem::create_symlink(loop_a.path, loop_b.path);
    {
        qb::io::udp::socket s;
        ASSERT_EQ(s.bind_un(closed.path), 0); // its path stays, no socket behind it
    }
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(listener, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strncpy(address.sun_path, stream.path.c_str(), sizeof(address.sun_path) - 1);
    ASSERT_EQ(::bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    ASSERT_EQ(::listen(listener, 1), 0);

    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        std::size_t refused = 0;
        const auto  check   = [&](char const *what) {
            ++refused;
            EXPECT_TRUE(pump_until([&] { return server.dropped_writes() >= refused || server.disconnected_events > 0; }, 2000ms))
                << what << ": the answer was neither refused nor sent";
            EXPECT_EQ(server.disconnected_events, 0u) << what << ": the server ended, reason " << server.disconnect_reason;
            EXPECT_EQ(server.dropped_writes(), refused) << what;
        };

        {
            qb::io::udp::socket unnamed;
            ASSERT_TRUE(unnamed.init(AF_UNIX));
            ASSERT_EQ(unnamed.write("reply", 5, server_path.endpoint()), 5);
            ASSERT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }));
            check("an unnamed sender");
        }
        const auto refuse = [&](qb::io::endpoint const &to, std::size_t size, char const *what) {
            ASSERT_NE(server.publish_to(to, std::string(size, 'r').data(), size), nullptr) << what;
            server.ready_to_write();
            check(what);
        };
        refuse(qb::io::endpoint{}, 1, "a reply target never set");
        refuse(gone.endpoint(), 1, "a path gone");
        refuse(qb::io::endpoint().as_un((file.path + "/x").c_str()), 1, "a path through a file");
        refuse(loop_a.endpoint(), 1, "a symlink loop");
        refuse(closed.endpoint(), 1, "a socket closed");
        refuse(stream.endpoint(), 1, "a stream listener");

        qb::io::udp::socket peer;
        ASSERT_EQ(peer.bind_un(named.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(4096), 0); // an AF_UNIX datagram fits the sender's buffer, or EMSGSIZE
        refuse(named.endpoint(), 16384, "a datagram past the socket's buffer");
        ASSERT_EQ(server.transport().set_buffer_size(1u << 20), 0);

        // The next peer that asks is answered.
        ASSERT_EQ(peer.write("reply", 5, server_path.endpoint()), 5);
        char             buffer[16] = {};
        qb::io::endpoint from;
        int              got = 0;
        EXPECT_TRUE(pump_until([&] {
            if (qb::io::socket::handle_read_ready(peer.native_handle(), 1ms) > 0)
                got = peer.read(buffer, sizeof(buffer), from);
            return got != 0 || server.disconnected_events > 0;
        }));
        EXPECT_EQ(got, 4) << "the server did not answer the next peer";
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), 8u);
        EXPECT_EQ(server.disconnected_events, 0u);
    }
    ::close(listener);
    qb::io::async::listener::current.clear();
}
#endif
