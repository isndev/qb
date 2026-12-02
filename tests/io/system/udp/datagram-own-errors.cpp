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
 *   - an AF_UNIX peer that does not read: the answer its full queue refuses was retried at once, for ever, and every
 *     answer queued behind it waited -- on Linux too once the socket read unwritable, a quarter of its buffer charged
 *     to what its peers had not read, its sends still succeeding: one datagram a writability that never came;
 *   - the report of an earlier send -- on Windows the ICMP reports (WSAECONNRESET, WSAENETRESET) of a socket that
 *     reports them, on POSIX a connected socket's (ECONNREFUSED): the object ended; a `udp::socket` made from a generic
 *     socket reported them on Windows;
 *   - a read that would block rewrote the source's length (`recvfrom` set it from a length the kernel never wrote), and a
 *     datagram dropped rewrote the source;
 *   - a sender the system reports with an address longer than an endpoint holds: its length was kept, past the
 *     endpoint's storage.
 *
 * Each case is red on the tree before the fix, at its own assertion, or held by a mutant of the fix -- on the platforms
 * its comment names: a connected socket's empty destination is Linux's and macOS's (both measured -- Winsock sent it
 * before), its answer to its peer macOS's (Linux and Windows send to the one named).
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

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#if defined(__linux__)
#include <linux/sockios.h> // SIOCOUTQ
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

/// An async UDP server that records what it is handed and how it ends; it answers its sender "pong" to "reply", 4096
/// octets to "big", 1024 to "big1k", and three datagrams -- "one", "two", "six" -- to "three". It counts the writes the
/// async layer makes (a pass that spins on its queue counts one a pass).
class Server : public qb::io::async::udp::server<Server> {
public:
    using Protocol = WholeDatagram<Server>;

    std::vector<std::string> received;
    std::size_t              disconnected_events = 0;
    int                      disconnect_reason   = 0;
    std::size_t              writes              = 0;

    int
    write() noexcept {
        ++writes;
        return qb::io::transport::udp::write();
    }
    void
    on(Protocol::message &&msg) {
        received.push_back(std::move(msg.payload));
        std::string const &asked = received.back();
        if (asked == "reply")
            static_cast<void>(qb::io::transport::udp::publish("pong", 4));
        else if (asked == "big" || asked == "big1k") {
            const std::string answer(asked == "big" ? 4096u : 1024u, 'b');
            static_cast<void>(qb::io::transport::udp::publish(answer.data(), answer.size()));
        } else if (asked == "three") {
            for (char const *word : {"one", "two", "six"})
                static_cast<void>(qb::io::transport::udp::publish(word, 3));
        }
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

/// A write-only datagram object: `async::output` on `transport::udp`. It counts the writes the async layer makes.
class OutputOnly
    : public qb::io::async::output<OutputOnly>
    , public qb::io::transport::udp {
public:
    std::size_t disconnected_events = 0;
    std::size_t writes              = 0;

    int
    write() noexcept {
        ++writes;
        return qb::io::transport::udp::write();
    }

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

#ifndef _WIN32
/// Raw descriptors of a case, closed with it.
struct descriptors {
    descriptors()                               = default;
    descriptors(const descriptors &)            = delete;
    descriptors &operator=(const descriptors &) = delete;
    ~descriptors() {
        for (const int fd : fds)
            ::close(fd);
    }
    /// Keeps `fd`, to close it, and returns it.
    int
    add(int fd) {
        if (fd >= 0)
            fds.push_back(fd);
        return fd;
    }
    std::vector<int> fds;
};
#endif

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
/// A path for an AF_UNIX socket of this case, removed before and after -- of exactly `length` octets when one is asked,
/// its tail a filler.
struct unix_path {
    explicit unix_path(std::string_view suffix, std::size_t length = 0)
        : path("/tmp/qb-doe-" + std::to_string(::getpid()) + "-" + std::string(suffix)) {
        if (path.size() < length)
            path.append(length - path.size(), 'f');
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

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
/// What is charged to an AF_UNIX socket -- what it sent that no receiver has read yet (`SIOCOUTQ`) --, -1 untold.
inline int
charged_to(int fd) {
    int charged = -1;
    return ::ioctl(fd, SIOCOUTQ, &charged) == 0 ? charged : -1;
}
/// Its send buffer (`SO_SNDBUF`, as the kernel keeps it: twice what was set), -1 untold.
inline int
send_buffer_of(int fd) {
    int       whole = -1;
    socklen_t size  = sizeof(whole);
    return ::getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &whole, &size) == 0 ? whole : -1;
}
/// Whether the system reports `fd` writable -- an AF_UNIX datagram socket, on Linux, only under a quarter of its send
/// buffer charged.
inline bool
reported_writable(int fd) {
    pollfd own{fd, POLLOUT, 0};
    return ::poll(&own, 1, 0) > 0 && (own.revents & POLLOUT) != 0;
}

/// Fills the queue of the AF_UNIX socket at `to` from other sockets -- a few datagrams each, "f", so that a refusal is
/// the destination's queue, never a filler's own buffer -- until one is refused: `full`; not past `most` datagrams (a
/// host's net.unix.max_dgram_qlen this does not fill).
inline void
fill_queue_of(qb::io::endpoint const &to, descriptors &fillers, bool &full, std::size_t most = 4098) {
    full = false;
    for (std::size_t queued = 0; !full && queued < most;) {
        const int filler = fillers.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_GE(filler, 0) << "errno " << errno;
        for (int i = 0; i < 32 && !full; ++i) {
            if (::sendto(filler, "f", 1, MSG_DONTWAIT, &to.sa_, to.len()) == 1) {
                ++queued;
                continue;
            }
            ASSERT_TRUE(errno == EAGAIN || errno == EWOULDBLOCK) << "a datagram to the peer was refused otherwise, errno " << errno;
            full = true;
        }
    }
}
#endif

/// Sends their destinations refuse, on a server bound to the loopback or to every address. Each destination is
/// published and written ALONE first, so that its own outcome -- dropped and counted, or sent -- and the system error
/// of its refusal are read, and asserted where they are measured; then the four again and a datagram that leaves,
/// through the loop: the server goes on, and the datagram after them leaves (review 4, d2: one count over one binding
/// said neither which datagram left nor what refused the others).
inline void
a_server_goes_on_after_sends_their_destinations_refuse(bool every_address) {
    const char *const host = every_address ? "0.0.0.0" : "127.0.0.1";
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_v4(0, host), 0);
        ASSERT_EQ(server.transport().set_broadcast(false), 0);
        server.start();

        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));

        struct destination {
            qb::io::endpoint to;
            std::string_view what;
        };
        const destination destinations[] = {
            {qb::io::endpoint().as_in("::1", 9), "another family"},
            {qb::io::endpoint().as_in("127.0.0.1", 0), "a port 0"},
            {qb::io::endpoint().as_in("255.255.255.255", 9), "a broadcast"},
            {qb::io::endpoint{}, "nowhere"}, // a destination never set
        };
        enum : std::size_t { family, port_zero, broadcast, nowhere, count };
        bool        dropped[count] = {};
        int         error[count]   = {};
        std::size_t refused        = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto &[to, what] = destinations[i];
            ASSERT_NE(server.publish_to(to, what.data(), what.size()), nullptr) << what;
            const int ret = server.write();
            error[i]      = qb::io::socket::get_last_errno();
            ASSERT_TRUE(ret == qb::io::ErrDatagramDropped || ret == static_cast<int>(what.size()))
                << what << ": neither dropped nor sent -- write() answered " << ret << ", error " << error[i];
            dropped[i] = ret == qb::io::ErrDatagramDropped;
            refused += dropped[i] ? 1u : 0u;
            EXPECT_EQ(server.dropped_writes(), refused) << what << ", error " << error[i];
            EXPECT_EQ(server.pendingWrite(), 0u) << what << ": the datagram stayed queued";
        }
#if defined(__linux__)
        // Measured for the loopback binding (the mutants of each entry: U11, U21, U20, U30). udp_sendmsg() refuses
        // another family (EAFNOSUPPORT), a port 0 (EINVAL) and no destination (EDESTADDRREQ) before it looks for a
        // route, whatever the binding; the broadcast is refused once a route is found (EACCES), and a server bound to
        // every address on a host with no route to it is answered ENETUNREACH first.
        EXPECT_TRUE(dropped[family]) << "another family was sent";
        EXPECT_EQ(error[family], EAFNOSUPPORT);
        EXPECT_TRUE(dropped[port_zero]) << "a port 0 was sent";
        EXPECT_EQ(error[port_zero], EINVAL);
        EXPECT_TRUE(dropped[broadcast]) << "a broadcast the socket may not send was sent";
        EXPECT_TRUE(error[broadcast] == EACCES || (every_address && error[broadcast] == ENETUNREACH)) << "error " << error[broadcast];
        EXPECT_TRUE(dropped[nowhere]) << "a datagram with no destination was sent";
        EXPECT_EQ(error[nowhere], EDESTADDRREQ);
#elif defined(_WIN32)
        // Measured for the loopback binding (win-udp-1284): Winsock sends a datagram to a port 0, and refuses the other
        // three -- which error for each is not measured.
        EXPECT_TRUE(dropped[family]) << "another family was sent";
        EXPECT_FALSE(dropped[port_zero]) << "Winsock refused a port 0, error " << error[port_zero];
        EXPECT_TRUE(dropped[broadcast]) << "a broadcast the socket may not send was sent";
        EXPECT_TRUE(dropped[nowhere]) << "a datagram with no destination was sent";
#elif defined(__APPLE__)
        // Measured for both bindings (qb's macOS lane, 2026-12-02), read against XNU's source. udp_output() takes the
        // source of a socket bound to an address as it is: a port 0 is sent, and another family's sockaddr_in6 is read
        // as an IPv4 destination -- its sin6_flowinfo, 0.0.0.0 --, which ip_output() refuses as network zero
        // (EHOSTUNREACH). A socket bound to every address has in_pcbladdr() choose its source first, which refuses
        // another family's length (EINVAL) and a port 0 (EADDRNOTAVAIL). The broadcast depends on the route: EACCES where
        // it reaches an interface that broadcasts (the lane's loopback binding), EHOSTUNREACH where none does or a
        // policy refuses it (its wildcard binding), EADDRNOTAVAIL on an interface that cannot broadcast, and for the
        // wildcard binding ENETUNREACH where no route nor interface reaches it (in_pcbladdr(): review 5, m1). No
        // destination is sosend()'s EDESTADDRREQ either way.
        EXPECT_TRUE(dropped[family]) << "another family was sent";
        EXPECT_EQ(error[family], every_address ? EINVAL : EHOSTUNREACH);
        EXPECT_EQ(dropped[port_zero], every_address) << "a port 0, error " << error[port_zero];
        EXPECT_TRUE(!every_address || error[port_zero] == EADDRNOTAVAIL) << "error " << error[port_zero];
        EXPECT_TRUE(dropped[broadcast]) << "a broadcast the socket may not send was sent";
        EXPECT_TRUE(error[broadcast] == EACCES || error[broadcast] == EHOSTUNREACH || error[broadcast] == EADDRNOTAVAIL
                    || (every_address && error[broadcast] == ENETUNREACH))
            << "error " << error[broadcast];
        EXPECT_TRUE(dropped[nowhere]) << "a datagram with no destination was sent";
        EXPECT_EQ(error[nowhere], EDESTADDRREQ);
#endif

        for (const auto &[to, what] : destinations)
            ASSERT_NE(server.publish_to(to, what.data(), what.size()), nullptr) << what;
        ASSERT_NE(server.publish_to(loopback_of(client), "left", 4), nullptr);
        server.ready_to_write();

        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended on a refused send, reason " << server.disconnect_reason;
        EXPECT_EQ(server.dropped_writes(), 2u * refused) << "the loop did not drop what the writes made alone dropped";
        EXPECT_EQ(read_within(client, 1000ms), 4) << "the datagram after the refused ones never left";
        EXPECT_EQ(std::string_view(client.in().begin(), client.pendingRead()), "left");
    }
    qb::io::async::listener::current.clear();
}

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
/// Bound AF_UNIX sockets that ask a server for 4 KiB answers ("big") and never read them: what they hold stays charged
/// to the server, until its socket reads unwritable -- Linux reports an AF_UNIX datagram socket writable only under a
/// quarter of its send buffer charged, while its sends succeed up to the whole. Ten answers a holder at most (a socket
/// not connected to its sender holds net.unix.max_dgram_qlen + 1 datagrams, 11 by default), sixteen holders.
struct holders {
    explicit holders(std::string name)
        : prefix(std::move(name)) {}
    void
    charge(Server &server, qb::io::endpoint const &server_at) {
        const int fd = server.transport().native_handle();
        for (int h = 0; h < 16 && reported_writable(fd); ++h) {
            paths.push_back(std::make_unique<unix_path>(prefix + "-" + std::to_string(h)));
            sockets.push_back(std::make_unique<qb::io::udp::socket>());
            ASSERT_EQ(sockets.back()->bind_un(paths.back()->path), 0);
            for (int i = 0; i < 10 && reported_writable(fd); ++i) {
                const std::size_t asked = server.received.size();
                ASSERT_EQ(sockets.back()->write("big", 3, server_at), 3);
                ASSERT_TRUE(pump_until([&] {
                    return (server.received.size() > asked && server.pendingWrite() == 0u) || server.disconnected_events > 0;
                })) << "an answer to a holder neither left nor was dropped";
            }
        }
    }
    std::string                                       prefix;
    std::vector<std::unique_ptr<unix_path>>           paths;
    std::vector<std::unique_ptr<qb::io::udp::socket>> sockets;
};

/// Reads every datagram `s` holds now, in order.
inline std::vector<std::string>
drain(qb::io::udp::socket &s) {
    std::vector<std::string> got;
    char                     buffer[8192];
    qb::io::endpoint         from;
    while (qb::io::socket::handle_read_ready(s.native_handle(), 1ms) > 0) {
        const int n = s.read(buffer, sizeof(buffer), from);
        if (n < 0)
            break;
        got.emplace_back(buffer, static_cast<std::size_t>(n));
    }
    return got;
}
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
// peer: an empty destination names no address. Red before on Linux and on macOS, measured (macOS: a red branch of qb's
// lane, U29): it was passed as an address of length 0, refused (EINVAL; XNU's getsockaddr refuses a length under 2).
// Winsock sent it to the peer before too (measured, win-udp-1284-8).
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

// The same over IPv6 (::1): on macOS and the BSDs the answer is refused named (EISCONN), and the source recvfrom()
// named is the peer getpeername() names by family, port, address and scope -- never by the whole sockaddr_in6, whose
// sin6_flowinfo neither call promises (review 4, m2: nothing ran that branch). Where a named destination is refused,
// the peer's address and port named with ANOTHER scope are another destination: never sent to the peer (mutant U35).
TEST(UdpDatagramOwnErrors, AConnectedIpv6SocketAnswersTheSourceOfWhatItRead) {
    if (!ipv6_loopback_available())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    qb::io::transport::udp peer;
    ASSERT_TRUE(peer.transport().init(AF_INET6));
    ASSERT_EQ(peer.transport().bind_v6(0, "::1"), 0);
    qb::io::socket generic;
    ASSERT_TRUE(generic.open(AF_INET6, SOCK_DGRAM, 0));
    ASSERT_EQ(generic.connect(qb::io::endpoint().as_in("::1", peer.transport().local_endpoint().port())), 0);
    qb::io::transport::udp connected;
    connected.transport() = qb::io::udp::socket(std::move(generic));
    const auto local      = connected.transport().local_endpoint();
    ASSERT_NE(local.port(), 0);

    ASSERT_EQ(peer.transport().write("ask", 3, qb::io::endpoint().as_in("::1", local.port())), 3);
    ASSERT_EQ(read_within(connected), 3);
    ASSERT_NE(connected.publish("answer", 6), nullptr); // to the reply target: the source, named
    EXPECT_EQ(connected.write(), 6) << "the answer to the connected peer was refused, error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 0u);
    EXPECT_EQ(read_within(peer, 1000ms), 6);
    EXPECT_EQ(std::string_view(peer.in().begin(), peer.pendingRead()), "answer");

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    // The refusal of a named destination comes before any look at its scope: udp6_output() answers EISCONN once its
    // port is not 0 (measured on macOS, qb's lane, 2026-12-02): dropped, and nothing reaches the peer.
    qb::io::endpoint elsewhere = connected.getSource();
    elsewhere.in6_.sin6_scope_id += 1;
    ASSERT_NE(connected.publish_to(elsewhere, "scoped", 6), nullptr);
    const int ret   = connected.write();
    const int error = qb::io::socket::get_last_errno();
    EXPECT_EQ(ret, qb::io::ErrDatagramDropped) << "a datagram named to the peer's address with another scope: error " << error;
    EXPECT_EQ(error, EISCONN);
    EXPECT_EQ(connected.dropped_writes(), 1u);
    EXPECT_EQ(read_within(peer, 200ms), kNeverReady) << "a datagram named with another scope reached the connected peer";
#endif
}

// A connected socket sends a datagram named to ANOTHER destination: never to its peer. Linux and Windows send it to the
// one named; macOS and the BSDs refuse it (EISCONN) and drop it -- only a datagram named to the peer goes there unnamed
// (review 3, m2: nothing held the comparison that tells them apart). Another port of the peer's address first, then the
// peer's PORT at another address (127.0.0.2): the address is compared, never the port alone (review 4, m2; mutant U34).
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

    const auto at_another_address = qb::io::endpoint().as_in("127.0.0.2", peer.transport().local_endpoint().port());
    ASSERT_NE(connected.publish_to(at_another_address, "elsewhere", 9), nullptr);
    const int second = connected.write();
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
    EXPECT_EQ(second, qb::io::ErrDatagramDropped) << "error " << qb::io::socket::get_last_errno();
    EXPECT_EQ(connected.dropped_writes(), 2u);
#else
    // Sent to the one named, where nothing listens, or refused for it: that datagram's alone either way.
    EXPECT_TRUE(second == 9 || second == qb::io::ErrDatagramDropped)
        << "write() answered " << second << ", error " << qb::io::socket::get_last_errno();
#endif
    EXPECT_EQ(read_within(peer, 200ms), kNeverReady) << "a datagram named to the peer's port at another address reached the peer";
}

#if !defined(_WIN32) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A server on one end of a socket pair answers the other end. An unbound AF_UNIX socket has no address: Linux reports
// its datagrams with no sender at all -- the answer's destination is empty, and goes to the connected peer --; XNU and
// the BSDs report the nameless address they give every unbound socket (sun_noname), refuse it named to a connected
// socket (EISCONN), and report the same for the peer: it names the peer of a socket bound to no path itself. Red on
// macOS alone: before the lot that refusal ended the object, and at round 5 the rule refused every nameless destination
// -- every answer was dropped (review 4, m2; mutant U33).
TEST(UdpDatagramOwnErrors, AServerOnOneEndOfASocketPairAnswersTheOther) {
    int pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    descriptors    raw;
    const int      other = raw.add(pair[1]);
    qb::io::socket generic(pair[0]);
    qb::io::async::init();
    {
        Server server;
        server.transport() = qb::io::udp::socket(std::move(generic));
        server.start();
        ASSERT_EQ(::send(other, "reply", 5, 0), 5);

        char buffer[16] = {};
        int  got        = 0;
        EXPECT_TRUE(pump_until([&] {
            if (qb::io::socket::handle_read_ready(other, 1ms) > 0)
                got = static_cast<int>(::recv(other, buffer, sizeof(buffer), 0));
            return got != 0 || server.dropped_writes() > 0 || server.disconnected_events > 0;
        })) << "the pair's other end was neither answered nor its answer dropped";
        EXPECT_EQ(got, 4) << "the server did not answer the other end of its socket pair";
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}
#endif

#if (defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)) \
    && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A socket pair's end BOUND to a path hears a third socket, which an unbound one never does; that third socket,
// unbound, is as nameless as the pair's other end. The answer to it is refused (EISCONN, a destination named to a
// connected socket) and must not go to the pair instead: a nameless destination names the peer only for a socket that
// is bound to no path itself (review 4, m2). Dropped, counted, and the pair's other end reads nothing. macOS and the
// BSDs only: on Linux a connected AF_UNIX datagram socket hears its peer alone -- the third socket's send is refused
// (EPERM).
TEST(UdpDatagramOwnErrors, ABoundEndOfASocketPairNeverAnswersItsPairForAThirdSocket) {
    unix_path at{"pair-bound"};
    int       pair[2] = {-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, pair), 0) << "errno " << errno;
    descriptors            raw;
    const int              other = raw.add(pair[1]);
    qb::io::socket         generic(pair[0]);
    const qb::io::endpoint name = at.endpoint();
    ASSERT_EQ(::bind(generic.native_handle(), &name.sa_, name.len()), 0) << "errno " << errno;
    const int third = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(third, 0);
    qb::io::async::init();
    {
        Server server;
        server.transport() = qb::io::udp::socket(std::move(generic));
        server.start();
        ASSERT_EQ(::sendto(third, "reply", 5, 0, &name.sa_, name.len()), 5) << "errno " << errno;

        ASSERT_TRUE(pump_until([&] { return !server.received.empty() || server.disconnected_events > 0; }))
            << "the bound end never heard the third socket";
        EXPECT_TRUE(pump_until([&] { return server.pendingWrite() == 0u || server.disconnected_events > 0; }, 2000ms));
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        EXPECT_EQ(server.dropped_writes(), 1u) << "the answer to a third, unbound socket was not dropped";
        EXPECT_LE(qb::io::socket::handle_read_ready(other, 200ms), 0) << "the answer to a third socket reached the pair's other end";
    }
    qb::io::async::listener::current.clear();
}
#endif

#if defined(__APPLE__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// A sender no endpoint holds -- XNU binds an AF_UNIX path past sun_path, up to SOCK_MAXADDRLEN, reports its whole
// length and copies what fits -- is never delivered. Cut to what an endpoint holds (round 5), its address named
// whatever is bound at that prefix: two such senders were one identity, an answer went to a stranger, and nothing
// NUL-terminated the path inside the endpoint. Its datagram is taken off the socket and dropped, counted, and neither
// the source nor what is buffered moves; the next sender, of a path an endpoint holds, is delivered (review 4, d1;
// mutant U32). Red before the lot: the source kept the length reported, past its storage (review 3, m1).
TEST(UdpDatagramOwnErrors, ASenderAnEndpointCannotHoldIsDroppedNotDelivered) {
    unix_path              at{"held-at"}, short_path{"held-short"}, long_path{"held-long", 150}; // past sun_path's 104
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at.path), 0);
    qb::io::udp::socket held_sender;
    ASSERT_EQ(held_sender.bind_un(short_path.path), 0);
    descriptors raw;
    const int   sender = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(sender, 0);
    alignas(sockaddr_un) unsigned char name[offsetof(sockaddr_un, sun_path) + 151] = {};
    const auto                         length = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + long_path.path.size() + 1);
    name[0]                                   = static_cast<unsigned char>(length); // sun_len
    name[1]                                   = AF_UNIX;
    std::memcpy(name + offsetof(sockaddr_un, sun_path), long_path.path.data(), long_path.path.size());
    if (::bind(sender, reinterpret_cast<const sockaddr *>(name), length) != 0) {
        const int error = errno;
        GTEST_SKIP() << "this system refused a path past sun_path (errno " << error << "): the case proves nothing here";
    }
    const qb::io::endpoint to = at.endpoint();

    ASSERT_EQ(held_sender.write("first", 5, to), 5);
    ASSERT_EQ(read_within(receiver), 5);
    const qb::io::transport::udp::identity held = receiver.getSource();
    receiver.flush(receiver.pendingRead());

    ASSERT_EQ(::sendto(sender, "x", 1, 0, &to.sa_, to.len()), 1);
    EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a sender no endpoint holds was delivered";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    EXPECT_EQ(receiver.dropped_reads(), 1u);
    EXPECT_EQ(receiver.pendingRead(), 0u) << "nothing of it is delivered";
    EXPECT_TRUE(receiver.getSource() == held) << "the dropped datagram's sender became the source";
    EXPECT_LE(receiver.getSource().len(), sizeof(sockaddr_un)) << "the source's length passed what an endpoint holds";

    ASSERT_EQ(held_sender.write("next", 4, to), 4);
    EXPECT_EQ(read_within(receiver), 4) << "the read goes on";
    EXPECT_TRUE(receiver.getSource() == held) << "a delivered datagram's sender is the source";

    // What getsockname() and getpeername() report of such a socket is not held either: an empty endpoint, ENAMETOOLONG
    // -- and a plain read of its datagram empties its peer (review 5, m2: no case asked them).
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(qb::io::socket::local_endpoint(sender).len(), 0u) << "getsockname()'s address no endpoint holds was kept";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    const int connected = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(connected, 0);
    ASSERT_EQ(::connect(connected, reinterpret_cast<const sockaddr *>(name), length), 0) << "errno " << errno;
    qb::io::socket::set_last_errno(0);
    EXPECT_EQ(qb::io::socket::peer_endpoint(connected).len(), 0u) << "getpeername()'s address no endpoint holds was kept";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    unix_path           plain_at{"held-plain"};
    qb::io::udp::socket plain;
    ASSERT_EQ(plain.bind_un(plain_at.path), 0);
    const qb::io::endpoint plain_to = plain_at.endpoint();
    ASSERT_EQ(::sendto(sender, "y", 1, 0, &plain_to.sa_, plain_to.len()), 1);
    ASSERT_GT(qb::io::socket::handle_read_ready(plain.native_handle(), 1000ms), 0);
    char             octet = 0;
    qb::io::endpoint peer  = to; // a peer the read must not leave
    EXPECT_EQ(plain.read(&octet, 1, peer), -1) << "a plain read delivered a sender no endpoint holds";
    EXPECT_EQ(qb::io::socket::get_last_errno(), ENAMETOOLONG);
    EXPECT_EQ(peer.len(), 0u) << "a plain read left its peer holding an address";

    // A path of 105 octets, bound with no NUL: XNU reports 107 octets, one past a sockaddr_un, the last of them its path's
    // -- never a NUL the system appended: not held, dropped, never delivered under its first 104 octets (review 5, m2:
    // the NUL test had no witness; mutant U38).
    unix_path long105{"held-105", 105};
    ASSERT_EQ(long105.path.size(), 105u);
    const int sender105 = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(sender105, 0);
    alignas(sockaddr_un) unsigned char name105[offsetof(sockaddr_un, sun_path) + 105] = {};
    const auto                         length105                                      = static_cast<socklen_t>(sizeof(name105));
    name105[0] = static_cast<unsigned char>(length105); // sun_len, no NUL counted
    name105[1] = AF_UNIX;
    std::memcpy(name105 + offsetof(sockaddr_un, sun_path), long105.path.data(), 105);
    if (::bind(sender105, reinterpret_cast<const sockaddr *>(name105), length105) == 0) {
        ASSERT_EQ(::sendto(sender105, "z", 1, 0, &to.sa_, to.len()), 1);
        EXPECT_EQ(read_within(receiver), qb::io::ErrDatagramDropped) << "a 105-octet path was delivered cut to 104";
        EXPECT_EQ(receiver.dropped_reads(), 2u);
        EXPECT_TRUE(receiver.getSource() == held) << "the dropped datagram's sender became the source";
    } else {
        ADD_FAILURE() << "this system refused a path of 105 octets (errno " << errno << "), where it bound one of 150";
    }
}
#endif

#if defined(__APPLE__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// An AF_UNIX peer that does not read, on macOS: XNU answers a datagram its receive buffer cannot take ENOBUFS (4096
// octets by default, the datagram freed), and the sender stays writable: retried, the answer came back at once, for
// ever, and the next peer was never answered. Dropped, counted, and the next peer answered (review 5: the ENOBUFS arm
// had no witness; red before; mutant U43).
TEST(UdpDatagramOwnErrors, AnAfUnixServerDropsTheAnswersAFullPeerRefusesOnMacOs) {
    unix_path           server_path{"enobufs-srv"}, deaf_path{"enobufs-deaf"}, next_path{"enobufs-next"};
    qb::io::udp::socket deaf, next;
    ASSERT_EQ(deaf.bind_un(deaf_path.path), 0);
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        for (std::size_t i = 0; i < 16; ++i) {
            ASSERT_EQ(deaf.write("big1k", 5, to), 5);
            ASSERT_TRUE(pump_until([&] {
                return (server.received.size() > i && server.pendingWrite() == 0u) || server.disconnected_events > 0;
            })) << "answer "
                << i << " to the peer that does not read was neither sent nor dropped";
        }
        ASSERT_EQ(next.write("reply", 5, to), 5);
        char             buffer[16] = {};
        qb::io::endpoint from;
        int              got = 0;
        EXPECT_TRUE(pump_until(
            [&] {
                if (qb::io::socket::handle_read_ready(next.native_handle(), 1ms) > 0)
                    got = next.read(buffer, sizeof(buffer), from);
                return got != 0 || server.disconnected_events > 0;
            },
            2000ms))
            << "the next peer was never answered";
        EXPECT_EQ(got, 4);
        EXPECT_GE(server.dropped_writes(), 1u) << "no answer to the peer that does not read was refused: the case proves nothing";
        EXPECT_LT(server.dropped_writes(), 16u) << "every answer was refused: the peer's buffer took none";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// A datagram object connected to an AF_UNIX peer whose queue is full, on macOS: dropped, counted, and the object goes
// on -- never a wait. XNU refuses every send to that peer ENOBUFS while its write filter reports the socket writable:
// measured on qb's macOS lane (2026-12-02, run 46975270465), a socket pair's end and a socket connected one way alike,
// full after 7 datagrams of 512 octets, the filter fired ~40000 times in 200 ms and every send then was refused; once
// the peer read one, the next send was taken. A wait for writability would spin a core: the wait for a connected peer
// is Linux's alone (review 5, M2(b); round 7b, the measure turned into this assertion). Its datagrams go with no
// destination, to the peer the socket is connected to -- the path that kept ENOBUFS as the socket's own and spun until
// round 7c (red before; held by U43 and U47).
TEST(UdpDatagramOwnErrors, AnAfUnixObjectConnectedToAFullPeerDropsOnMacOsNeverSpins) {
    for (const bool pair : {true, false}) {
        SCOPED_TRACE(pair ? "a socket pair's end" : "a socket connected one way");
        descriptors fds;
        unix_path   peer_path{pair ? "full-pair" : "full-peer"};
        int         ends[2] = {-1, -1};
        if (pair) {
            ASSERT_EQ(::socketpair(AF_UNIX, SOCK_DGRAM, 0, ends), 0) << "errno " << errno;
        } else {
            ends[0] = ::socket(AF_UNIX, SOCK_DGRAM, 0);
            ends[1] = ::socket(AF_UNIX, SOCK_DGRAM, 0);
        }
        qb::io::socket generic(ends[0]); // the object's end, owned from here on
        const int      peer = fds.add(ends[1]);
        ASSERT_TRUE(generic.is_open());
        ASSERT_GE(peer, 0);
        if (!pair) {
            const qb::io::endpoint at = peer_path.endpoint();
            ASSERT_EQ(::bind(peer, &at.sa_, at.len()), 0) << "errno " << errno;
            ASSERT_EQ(generic.connect(at), 0) << "errno " << errno;
        }
        qb::io::async::init();
        {
            OutputOnly              writer;
            qb::io::transport::udp &datagrams = writer; // its queue: publish() without a destination, the connected peer
            writer.transport()                = qb::io::udp::socket(std::move(generic));
            ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
            // filled with datagrams of the size of the ones asserted, 512 octets: XNU counts what a datagram takes
            // of the peer's buffer -- a smaller one still fits where 512 octets were refused --, and a peer full of
            // these reports its sender writable while it refuses it (the measure above); one full of tiny datagrams
            // reports nothing
            const std::string chunk(512, 'm'), held(512, 'h'), next(512, 'n');
            int               sent = 0;
            while (sent < 10000
                   && ::send(writer.transport().native_handle(), chunk.data(), chunk.size(), 0) == static_cast<ssize_t>(chunk.size()))
                ++sent;
            ASSERT_EQ(errno, ENOBUFS) << "XNU refused the full peer otherwise, after " << sent << " datagrams: the case's premise moved";

            ASSERT_NE(datagrams.publish(held.data(), held.size()), nullptr); // to its peer: no destination, the connected one
            writer.start();
            const std::size_t writes = writer.writes;
            const auto        until  = steady::now() + 200ms;
            while (steady::now() < until) {
                qb::io::async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_EQ(writer.dropped_writes(), 1u) << "the datagram to a full connected peer was not dropped";
            EXPECT_LE(writer.writes - writes, 2u) << "the writer spun on a peer XNU reports writable while it refuses every send";
            EXPECT_EQ(writer.pendingWrite(), 0u);
            EXPECT_EQ(writer.disconnected_events, 0u);

            char buffer[1024];
            ASSERT_EQ(::recv(peer, buffer, sizeof(buffer), 0), static_cast<ssize_t>(chunk.size())); // the peer reads one
            ASSERT_NE(datagrams.publish(next.data(), next.size()), nullptr);
            writer.ready_to_write(); // the transport's publish queues it; the object is told to write, as its own publish would
            EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }, 2000ms))
                << "the object did not go on once its peer read";
            std::vector<std::string> got;
            for (ssize_t n; (n = ::recv(peer, buffer, sizeof(buffer), MSG_DONTWAIT)) >= 0;)
                got.emplace_back(buffer, static_cast<std::size_t>(n));
            ASSERT_FALSE(got.empty());
            EXPECT_EQ(got.back(), next) << "the datagram sent once the peer read never arrived";
            EXPECT_EQ(std::count(got.begin(), got.end(), held), 0) << "the dropped datagram arrived";
            EXPECT_EQ(writer.dropped_writes(), 1u);
            EXPECT_EQ(writer.disconnected_events, 0u);
        }
        qb::io::async::listener::current.clear();
    }
}
#endif

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Linux reports an AF_UNIX address one octet longer than a sockaddr_un for a socket bound with the whole of sun_path --
// 108 octets, none of them a NUL: the NUL it appends past the structure (unix(7), BUGS). Held at that length, the
// address is one the system itself refuses (EINVAL: longer than a sockaddr_un) -- the answer to such a sender ended the
// server before the lot --, and the endpoint's hash and equality read an octet past the address. Cut by that one NUL
// the path is whole: the sender is answered, and what getsockname() and getpeername() report of its socket is held the
// same (review 4, m1: the cut had no Linux witness; mutant U31).
TEST(UdpDatagramOwnErrors, ASenderBoundToTheWholeOfSunPathIsHeldWholeAndAnswered) {
    unix_path server_path{"whole-srv"}, whole{"whole", sizeof(sockaddr_un::sun_path)};
    ASSERT_EQ(whole.path.size(), sizeof(sockaddr_un::sun_path));
    sockaddr_un name{};
    name.sun_family = AF_UNIX;
    std::memcpy(name.sun_path, whole.path.data(), sizeof(name.sun_path)); // the whole of sun_path: no NUL
    descriptors raw;
    const int   sender = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(sender, 0);
    ASSERT_EQ(::bind(sender, reinterpret_cast<const sockaddr *>(&name), sizeof(name)), 0) << "errno " << errno;

    const qb::io::endpoint local = qb::io::socket::local_endpoint(sender);
    EXPECT_EQ(local.af(), AF_UNIX) << "getsockname()'s answer was not held";
    EXPECT_LE(local.len(), sizeof(sockaddr_un)) << "the local address's length passed what an endpoint holds";
    EXPECT_EQ(std::string_view(local.un_.sun_path, sizeof(local.un_.sun_path)), whole.path);

    const int connected = raw.add(::socket(AF_UNIX, SOCK_DGRAM, 0));
    ASSERT_GE(connected, 0);
    ASSERT_EQ(::connect(connected, reinterpret_cast<const sockaddr *>(&name), sizeof(name)), 0) << "errno " << errno;
    const qb::io::endpoint peer = qb::io::socket::peer_endpoint(connected);
    EXPECT_EQ(peer.af(), AF_UNIX) << "getpeername()'s answer was not held";
    EXPECT_LE(peer.len(), sizeof(sockaddr_un)) << "the peer address's length passed what an endpoint holds";
    EXPECT_EQ(std::string_view(peer.un_.sun_path, sizeof(peer.un_.sun_path)), whole.path);

    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        ASSERT_EQ(::sendto(sender, "reply", 5, 0, &to.sa_, to.len()), 5);

        char buffer[16] = {};
        int  got        = 0;
        EXPECT_TRUE(pump_until([&] {
            if (qb::io::socket::handle_read_ready(sender, 1ms) > 0)
                got = static_cast<int>(::recv(sender, buffer, sizeof(buffer), 0));
            return got != 0 || server.dropped_writes() > 0 || server.disconnected_events > 0;
        })) << "the sender was neither answered nor its answer dropped";
        EXPECT_EQ(got, 4) << "the answer to a sender bound to the whole of sun_path never came";
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), 0u) << "the answer was refused: its destination's length is none the system takes";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        EXPECT_LE(server.getSource().len(), sizeof(sockaddr_un)) << "the source's length passed what an endpoint holds";
        EXPECT_EQ(std::string_view(server.getSource().un_.sun_path, sizeof(sockaddr_un::sun_path)), whole.path);
    }
    qb::io::async::listener::current.clear();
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
// (EAFNOSUPPORT on Linux, EHOSTUNREACH on macOS; WSAEAFNOSUPPORT or WSAEFAULT on Windows), a port 0 (EINVAL on Linux --
// a port a spoofed sender's datagram makes the reply target; macOS and Winsock send it), a broadcast the socket may not
// send (EACCES on Linux, and on macOS through an interface that broadcasts), a destination never set (EDESTADDRREQ on
// Linux and macOS). Red before: the server ended at the first, and the last never left.
TEST(UdpDatagramOwnErrors, AServerGoesOnAfterSendsTheirDestinationsRefuse) {
    a_server_goes_on_after_sends_their_destinations_refuse(false);
}

// The same for a server bound to every address -- what `bind_v4(port)` binds by default, and where a system may answer
// otherwise: macOS chooses such a socket's source before it sends, and refuses another family (EINVAL) and a port 0
// (EADDRNOTAVAIL) there (measured, as the loopback binding's). Linux and Windows are asserted as for the loopback binding.
TEST(UdpDatagramOwnErrors, AServerBoundToEveryAddressGoesOnAfterSendsTheirDestinationsRefuse) {
    a_server_goes_on_after_sends_their_destinations_refuse(true);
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

// An IP datagram object still writes one datagram a pass: only a head named to an AF_UNIX destination writes on (review
// 5, M1) -- an IP socket's writability comes back at every pass (held by mutant U42: every family written on).
TEST(UdpDatagramOwnErrors, AnIpDatagramObjectStillWritesOneDatagramAPass) {
    qb::io::async::init();
    {
        qb::io::transport::udp client;
        ASSERT_NO_FATAL_FAILURE(open_receiver(client));
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init());
        for (char const *word : {"one", "two", "six"})
            ASSERT_NE(writer.publish_to(loopback_of(client), word, 3), nullptr);
        writer.start();
        for (int pass = 0; pass < 100 && writer.writes == 0u; ++pass)
            qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_EQ(writer.writes, 1u) << "a pass wrote more than one datagram of an IP object";
        EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }));
        EXPECT_EQ(writer.writes, 3u);
        EXPECT_EQ(writer.disconnected_events, 0u);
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
// An AF_UNIX server's answers its peers refuse -- an unnamed sender's (ENOTCONN: Linux reports an unbound sender with
// no address), the empty one of a reply target never set (ENOTCONN), a path gone (ENOENT), a path through a file
// (ENOTDIR), a symlink loop (ELOOP), a socket closed (ECONNREFUSED), a stream listener's (EPROTOTYPE), a datagram past
// the socket's buffer (EMSGSIZE) -- each drop one datagram, counted, and the server answers the next. Red before: the
// first refusal ended the server.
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

// An AF_UNIX peer that does not read. Linux refuses a datagram to a destination whose queue is full with a would-block,
// and the sender stays writable -- its own buffer has room --: the answer was retried at once, for ever, and every
// answer queued behind it waited. That refusal concerns its destination alone: the answer is dropped, counted, and the
// next peer is answered. The peer's queue is filled here by other sockets, a few datagrams each -- few enough that a
// refusal is the destination's queue, never the filler's own buffer --, until one is refused: whatever the host's
// net.unix.max_dgram_qlen, every answer to that peer is then refused, and none sits charged to the server's own buffer.
// Red before: the answer to the next peer never left (review 4, outside the lot; mutant U36).
TEST(UdpDatagramOwnErrors, AnAfUnixServerDropsItsAnswersToAPeerThatDoesNotRead) {
    constexpr std::size_t kMostQueued = 4098; // past it the host's queue is one this case does not fill
    constexpr std::size_t kAsked      = 16;
    unix_path             server_path{"deaf-srv"}, deaf_path{"deaf"}, next_path{"deaf-next"};
    qb::io::udp::socket   deaf, next;
    ASSERT_EQ(deaf.bind_un(deaf_path.path), 0);
    ASSERT_EQ(next.bind_un(next_path.path), 0);

    const qb::io::endpoint deaf_at = deaf_path.endpoint();
    descriptors            fillers;
    bool                   full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(deaf_at, fillers, full, kMostQueued));
    if (!full)
        GTEST_SKIP() << "this host queues more than " << kMostQueued << " datagrams at an AF_UNIX socket (net.unix.max_dgram_qlen)";

    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        for (std::size_t i = 0; i < kAsked; ++i) {
            ASSERT_EQ(deaf.write("reply", 5, to), 5);
            ASSERT_TRUE(pump_until([&] { return server.received.size() > i || server.disconnected_events > 0; }));
        }
        ASSERT_EQ(next.write("reply", 5, to), 5);

        char             buffer[16] = {};
        qb::io::endpoint from;
        int              got = 0;
        EXPECT_TRUE(pump_until(
            [&] {
                if (qb::io::socket::handle_read_ready(next.native_handle(), 1ms) > 0)
                    got = next.read(buffer, sizeof(buffer), from);
                return got != 0 || server.disconnected_events > 0;
            },
            2000ms))
            << "the answer to the next peer never left: it waited behind the answers to the peer that does not read";
        EXPECT_EQ(got, 4);
        EXPECT_EQ(std::string_view(buffer, 4), "pong");
        EXPECT_EQ(server.dropped_writes(), kAsked) << "an answer to a peer that does not read is dropped, each one";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
        EXPECT_LE(server.writes, 3 * kAsked) << "the server's writes spun on the peer that does not read";

        // One more, written alone: dropped, and the send's own error left (review 5, d6 of the study's case 6).
        ASSERT_NE(server.publish_to(deaf_at, "late", 4), nullptr);
        EXPECT_EQ(server.write(), qb::io::ErrDatagramDropped);
        EXPECT_TRUE(qb::io::socket::get_last_errno() == EAGAIN || qb::io::socket::get_last_errno() == EWOULDBLOCK)
            << "the send's error was not left as the send's: errno " << qb::io::socket::get_last_errno();
    }
    qb::io::async::listener::current.clear();
}

// An AF_UNIX server reported unwritable -- what its peers have not read charged past a quarter of its send buffer, its
// sends still succeeding -- still drops its answers to a peer whose queue is full, and answers the next peer. Linux
// answers a full destination with a would-block as it answers the socket's own buffer full: told apart by writability,
// those answers were kept for a writability that never came, and the next peer was never answered (review 5, M1; red
// before the lot and at round 6).
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableStillDropsTheAnswersAFullPeerRefuses) {
    constexpr std::size_t kAsked = 16;
    unix_path             server_path{"band-srv"}, deaf_path{"band-deaf"}, next_path{"band-next"};
    qb::io::udp::socket   deaf, next;
    ASSERT_EQ(deaf.bind_un(deaf_path.path), 0);
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    descriptors fillers;
    bool        full = false;
    ASSERT_NO_FATAL_FAILURE(fill_queue_of(deaf_path.endpoint(), fillers, full));
    if (!full)
        GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(65536), 0); // a quarter a few 4 KiB answers pass
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        holders                held{"band-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";
        const std::size_t dropped = server.dropped_writes();

        for (std::size_t i = 0; i < kAsked; ++i) {
            const std::size_t asked = server.received.size();
            ASSERT_EQ(deaf.write("reply", 5, to), 5);
            ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }));
        }
        ASSERT_EQ(next.write("reply", 5, to), 5);
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return !got.empty() || server.disconnected_events > 0;
            },
            2000ms))
            << "the answer to the next peer never left: it waited behind the answers to the peer that does not read";
        EXPECT_EQ(got, std::vector<std::string>{"pong"});
        EXPECT_EQ(server.dropped_writes() - dropped, kAsked) << "an answer the full peer refused was not dropped, each one";
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// In the same band, an answer that is not the first of its pass leaves in it: a handler that publishes three to a peer
// that reads -- one request -- has the three delivered. One datagram a pass, the others waited for a writability that
// never came (review 5, M1: red before the lot and at round 6; mutant U41).
TEST(UdpDatagramOwnErrors, AnAfUnixServerReportedUnwritableWritesOnInTheSamePass) {
    unix_path           server_path{"on-srv"}, next_path{"on-next"};
    qb::io::udp::socket next;
    ASSERT_EQ(next.bind_un(next_path.path), 0);
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(65536), 0);
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        holders                held{"on-hold"};
        ASSERT_NO_FATAL_FAILURE(held.charge(server, to));
        const int fd = server.transport().native_handle();
        ASSERT_FALSE(reported_writable(fd)) << "the server's socket never read unwritable: the case proves nothing";
        ASSERT_LT(charged_to(fd), send_buffer_of(fd)) << "its own buffer is full: not the band where the defect was";

        ASSERT_EQ(next.write("three", 5, to), 5);
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= 3u || server.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the three answers left: the others waited for a writability that never came";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));
        EXPECT_EQ(server.dropped_writes(), 0u);
    }
    qb::io::async::listener::current.clear();
}

// The write-only twin: an `async::output` object whose burst charges its socket past a quarter of its buffer -- eight
// 4 KiB datagrams to a socket that does not read -- then three to one that does: the three are delivered. One datagram
// a writability event, it stopped where the socket read unwritable (review 5, M1: red before the lot and at round 6;
// mutant U44).
TEST(UdpDatagramOwnErrors, AnOutputOnlyAfUnixObjectWritesOnPastAQuarterOfItsBuffer) {
    unix_path           holder_path{"out-holder"}, reader_path{"out-reader"};
    qb::io::udp::socket holder, reader;
    ASSERT_EQ(holder.bind_un(holder_path.path), 0);
    ASSERT_EQ(reader.bind_un(reader_path.path), 0);
    qb::io::async::init();
    {
        OutputOnly writer;
        ASSERT_TRUE(writer.transport().init(AF_UNIX));
        ASSERT_EQ(writer.transport().set_buffer_size(65536), 0);
        const std::string big(4096, 'b');
        for (int i = 0; i < 8; ++i)
            ASSERT_NE(writer.publish_to(holder_path.endpoint(), big.data(), big.size()), nullptr);
        for (char const *word : {"one", "two", "six"})
            ASSERT_NE(writer.publish_to(reader_path.endpoint(), word, 3), nullptr);
        writer.start();
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(reader);
                got.insert(got.end(), now.begin(), now.end());
                return got.size() >= 3u || writer.disconnected_events > 0;
            },
            2000ms))
            << "only " << got.size() << " of the three datagrams left: the burst stopped where the socket read unwritable";
        EXPECT_EQ(got, (std::vector<std::string>{"one", "two", "six"}));
        const int fd = writer.transport().native_handle();
        EXPECT_FALSE(reported_writable(fd)) << "the writer's socket never read unwritable: the case proves nothing";
        EXPECT_LT(charged_to(fd), send_buffer_of(fd));
        EXPECT_EQ(writer.dropped_writes(), 0u);
        EXPECT_EQ(writer.disconnected_events, 0u);
    }
    qb::io::async::listener::current.clear();
}

// A datagram object made from a socket connected to an AF_UNIX peer waits for that peer when its queue is full, and is
// woken as it reads: Linux wakes a connected sender's writability for its peer's reads. Never dropped (review 5, M2(b):
// told apart by a writability test, it was dropped whenever the peer read one between the send and the test). Held by
// mutant U40 (the connected peer not waited for).
TEST(UdpDatagramOwnErrors, AnAfUnixObjectConnectedToItsPeerWaitsForItAndIsWokenAsItReads) {
    // the peer named, then the empty destination that sends to it (round 7c: held by U48)
    for (const bool named : {true, false}) {
        SCOPED_TRACE(named ? "the destination named" : "no destination");
        unix_path           peer_path{named ? "conn-peer" : "conn-peer-empty"};
        qb::io::udp::socket peer;
        ASSERT_EQ(peer.bind_un(peer_path.path), 0);
        descriptors fillers;
        bool        full = false;
        ASSERT_NO_FATAL_FAILURE(fill_queue_of(peer_path.endpoint(), fillers, full));
        if (!full)
            GTEST_SKIP() << "this host queues more datagrams at an AF_UNIX socket than this case fills (net.unix.max_dgram_qlen)";
        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.connect(peer_path.endpoint()), 0);
        qb::io::async::init();
        {
            OutputOnly              writer;
            qb::io::transport::udp &datagrams = writer; // its queue: publish() without a destination, the connected peer
            writer.transport()                = qb::io::udp::socket(std::move(generic));
            // non-blocking, as start() makes it: a blocking send to a connected peer whose queue is full waits for it
            ASSERT_EQ(writer.transport().set_nonblocking(true), 0);
            if (named)
                ASSERT_NE(writer.publish_to(peer_path.endpoint(), "held", 4), nullptr); // named to its own peer
            else
                ASSERT_NE(datagrams.publish("held", 4), nullptr); // no destination: its own peer
            const int ret   = writer.write();
            const int error = qb::io::socket::get_last_errno();
            EXPECT_EQ(ret, -1) << "the peer's full queue did not refuse it: the case proves nothing";
            EXPECT_TRUE(error == EAGAIN || error == EWOULDBLOCK) << "errno " << error;
            EXPECT_EQ(writer.dropped_writes(), 0u) << "a datagram to the object's own peer was dropped";
            ASSERT_GT(writer.pendingWrite(), 0u);
            writer.start();
            char             octet = 0;
            qb::io::endpoint from;
            ASSERT_EQ(peer.read(&octet, 1, from), 1) << "the peer read none of what filled its queue";
            EXPECT_TRUE(pump_until([&] { return writer.pendingWrite() == 0u || writer.disconnected_events > 0; }, 2000ms))
                << "the writer was not woken as its peer read";
            const auto got = drain(peer);
            ASSERT_FALSE(got.empty());
            EXPECT_EQ(got.back(), "held") << "the datagram to the object's own peer never arrived";
            EXPECT_EQ(writer.dropped_writes(), 0u);
            EXPECT_EQ(writer.disconnected_events, 0u);
        }
        qb::io::async::listener::current.clear();
    }
}

// A peer connected to an AF_UNIX server has no queue limit there: the answers it does not read stay charged to the
// server until they fill its send buffer, and every send then waits -- whoever it is for, without spinning, never a
// drop -- until that peer reads; then everything leaves, in order. The server's own buffer, told apart from a full
// destination by what is charged to it (review 5, M1; the design study's R1: the first case of the kept arm). Held by
// mutant U39 (the own buffer taken for a destination's).
TEST(UdpDatagramOwnErrors, AnAfUnixServerWhoseBufferAConnectedPeerHoldsWaitsWithoutSpinning) {
    unix_path server_path{"own-srv"}, hog_path{"own-hog"}, next_path{"own-next"};
    qb::io::async::init();
    {
        Server server;
        ASSERT_EQ(server.transport().bind_un(server_path.path), 0);
        ASSERT_EQ(server.transport().set_buffer_size(16384), 0); // a buffer a few 4 KiB answers fill
        server.start();
        const qb::io::endpoint to = server_path.endpoint();
        const int              fd = server.transport().native_handle();

        qb::io::socket generic;
        ASSERT_TRUE(generic.open(AF_UNIX, SOCK_DGRAM, 0));
        ASSERT_EQ(generic.bind(hog_path.endpoint()), 0);
        ASSERT_EQ(generic.connect(to), 0); // connected to the server: no queue limit for what the server sends it
        qb::io::udp::socket hog(std::move(generic));
        for (int i = 0; i < 64 && server.pendingWrite() == 0u; ++i) {
            const std::size_t asked = server.received.size();
            ASSERT_EQ(hog.write("big", 3, qb::io::endpoint{}), 3);
            ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }));
        }
        ASSERT_GT(server.pendingWrite(), 0u) << "the hog never filled the server's buffer: the case proves nothing";
        ASSERT_GE(charged_to(fd), send_buffer_of(fd)) << "an answer was kept below the whole of the buffer";
        EXPECT_EQ(server.dropped_writes(), 0u) << "an answer the server's own buffer refused was dropped";

        qb::io::udp::socket next;
        ASSERT_EQ(next.bind_un(next_path.path), 0);
        const std::size_t asked = server.received.size();
        ASSERT_EQ(next.write("reply", 5, to), 5);
        ASSERT_TRUE(pump_until([&] { return server.received.size() > asked || server.disconnected_events > 0; }));
        const std::size_t writes = server.writes;
        const auto        until  = steady::now() + 200ms;
        while (steady::now() < until) {
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_LE(server.writes - writes, 2u) << "the server's writes spun on its own full buffer";
        EXPECT_TRUE(drain(next).empty()) << "an answer left while the server's buffer was full";

        const auto held = drain(hog); // the hog reads: everything kept leaves, in order
        EXPECT_FALSE(held.empty());
        std::vector<std::string> got;
        EXPECT_TRUE(pump_until(
            [&] {
                auto now = drain(next);
                got.insert(got.end(), now.begin(), now.end());
                return !got.empty() || server.disconnected_events > 0;
            },
            2000ms))
            << "the kept answers never left once the hog read";
        EXPECT_EQ(got, std::vector<std::string>{"pong"});
        EXPECT_EQ(server.dropped_writes(), 0u);
        EXPECT_EQ(server.disconnected_events, 0u) << "the server ended, reason " << server.disconnect_reason;
    }
    qb::io::async::listener::current.clear();
}

// A sender reported with no address -- an AF_UNIX socket bound to nothing, on Linux --: the kernel writes none, and the
// source is empty, never the previous sender's family and path under a length of 0 (review 5, d3; red before).
TEST(UdpDatagramOwnErrors, AnUnboundAfUnixSenderLeavesAnEmptySourceNeverThePreviousOne) {
    unix_path              at{"unbound-at"}, bound_path{"unbound-bound"};
    qb::io::transport::udp receiver;
    ASSERT_EQ(receiver.transport().bind_un(at.path), 0);
    qb::io::udp::socket bound;
    ASSERT_EQ(bound.bind_un(bound_path.path), 0);
    ASSERT_EQ(bound.write("one", 3, at.endpoint()), 3);
    ASSERT_EQ(read_within(receiver), 3);
    ASSERT_EQ(receiver.getSource().af(), AF_UNIX);
    receiver.flush(receiver.pendingRead());

    qb::io::udp::socket unbound;
    ASSERT_TRUE(unbound.init(AF_UNIX));
    ASSERT_EQ(unbound.write("two", 3, at.endpoint()), 3);
    ASSERT_EQ(read_within(receiver), 3);
    EXPECT_EQ(receiver.getSource().len(), 0u);
    EXPECT_NE(receiver.getSource().af(), AF_UNIX) << "the source kept the previous sender's family";
    EXPECT_EQ(receiver.getSource().un_.sun_path[0], '\0') << "the source kept the previous sender's path";
}
#endif
