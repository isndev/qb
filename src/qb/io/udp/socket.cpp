/**
 * @file qb/io/udp/socket.cpp
 * @brief Implementation of UDP socket functionality
 *
 * This file contains the implementation of UDP socket operations in the QB framework,
 * including initialization, reading, writing, and binding operations for UDP sockets.
 * It provides cross-platform socket handling with support for IPv4, IPv6, and Unix
 * domains.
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
 * @ingroup IO
 */

#include <qb/io/udp/socket.h>
#include <qb/utility/branch_hints.h>
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <limits>
#include <cstring>
#include <string_view>
#if !defined(_WIN32)
#include <net/if.h>
#include <sys/ioctl.h>
#endif
#if defined(__linux__)
#include <linux/sockios.h> // SIOCOUTQ
#endif

namespace qb::io::udp {

namespace {
// Clamp a caller-supplied byte count to what the `int`-taking `recvfrom`/`sendto`
// wrappers can represent, exactly as `tcp::socket::read`/`write` already do.
// Without it, a `len > INT_MAX` narrows to a NEGATIVE `int`, which the POSIX
// `recvfrom(2)` prototype then widens back to a huge `size_t` — the kernel would
// write far past the caller's buffer. `qb::io::udp::socket` is public API, so the
// bound belongs here rather than at each of its call sites.
[[nodiscard]] inline int
clamp_io_len(std::size_t len) noexcept {
    constexpr auto kMax = static_cast<std::size_t>(std::numeric_limits<int>::max());
    return static_cast<int>(len > kMax ? kMax : len);
}

#if !defined(_WIN32)
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
// Whether an AF_UNIX address names no socket: what XNU and the BSDs report for every unbound one (sun_noname, a family
// and no path). On Linux a first octet of '\0' with a length past it is an ABSTRACT name, which names its socket as a
// path does -- recvfrom() reports one for every autobound sender --: only an address that stops at its family names
// nothing there (Huly QB-1284: taken for no name once names_peer() ran on Linux, the peer a
// socket bound to a path is connected to was not its peer, and a third socket was).
[[nodiscard]] bool
is_nameless(const qb::io::endpoint &address) noexcept {
#if defined(__linux__)
    return address.len() <= offsetof(sockaddr_un, sun_path);
#else
    return address.len() <= offsetof(sockaddr_un, sun_path) || address.un_.sun_path[0] == '\0';
#endif
}

// The name an AF_UNIX address carries, as the system resolves it -- never its spelling as a sockaddr (Huly QB-1284).
// A path is a C string that ends at its first NUL or at the address's length, whichever comes first:
// Linux binds a path as its octets and one NUL whatever length bind() was given, XNU keeps the address as bind()
// passed it -- the whole of a sockaddr_un, or SUN_LEN() with no NUL counted --, and both take any of those lengths
// from a sender. Compared with its length, a peer bound one way was not the peer of a socket that named it another:
// on Linux the peer's full queue was a third socket's, and the datagram dropped where it is waited for; on macOS
// every datagram named to it was refused (EISCONN) and dropped. On Linux a first octet of '\0' under a length past
// it is an abstract name: every octet to the address's length, NULs among them. Empty for an address that names
// nothing (is_nameless()), and for that one alone.
[[nodiscard]] std::string_view
unix_name(const qb::io::endpoint &address) noexcept {
    if (is_nameless(address))
        return {};
    const std::size_t held = std::min<std::size_t>(address.len(), sizeof(sockaddr_un)) - offsetof(sockaddr_un, sun_path);
    const char *const name = address.un_.sun_path;
#if defined(__linux__)
    if (name[0] == '\0')
        return {name, held};
#endif
    return {name, ::strnlen(name, held)};
}
#endif

// Whether `to` names the peer `s` is connected to: the same family, address and port -- and IPv6 scope --, the same
// AF_UNIX name (unix_name(): a path as the system resolves it, or on Linux an abstract name, whose every octet
// counts), or the same address byte for byte in another family. Never the whole sockaddr compared: getpeername() and
// recvfrom() fill the same fields, but neither promises the rest of one (sin6_flowinfo, the padding, the length an
// AF_UNIX path was bound or sent with). A NAME, never the socket: what it designates now may be another socket than
// the one connected -- a peer that restarted and bound its path again, or one still alive whose path another socket
// has bound since --, so what is decided for "the peer" is sent to it unnamed (write(), write_again()); and two
// spellings of one path -- relative, through a symbolic link -- are two names.
[[nodiscard]] bool
names_peer(const udp::socket &s, const qb::io::endpoint &to) noexcept {
    const qb::io::endpoint peer = s.peer_endpoint();
    if (!peer.len() || peer.af() != to.af())
        return false;
    switch (to.af()) {
        case AF_INET:
            return peer.in4_.sin_port == to.in4_.sin_port && peer.in4_.sin_addr.s_addr == to.in4_.sin_addr.s_addr;
        case AF_INET6:
            return peer.in6_.sin6_port == to.in6_.sin6_port && peer.in6_.sin6_scope_id == to.in6_.sin6_scope_id
                   && std::memcmp(&peer.in6_.sin6_addr, &to.in6_.sin6_addr, sizeof(in6_addr)) == 0;
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
        case AF_UNIX:
            // XNU gives every unbound AF_UNIX socket the same nameless address (sun_noname): a destination that names
            // no socket names the peer only when the peer has no name AND this socket has none either. An unbound
            // socket has no address to be sent to at: only its pair -- a socketpair's other end -- can have sent what
            // it read, and the answer is its pair's. A bound one may hear an unbound third socket, as nameless as its
            // peer: that answer must not go to the peer (Huly QB-1284: refusing every nameless
            // destination would drop a socket pair's every answer on macOS). Linux reports an unbound sender
            // with no address at all: an empty destination, the connected peer's, which is not compared here.
            if (is_nameless(to)) {
                const qb::io::endpoint local = s.local_endpoint();
                return is_nameless(peer) && local.af() == AF_UNIX && is_nameless(local);
            }
            return unix_name(peer) == unix_name(to);
#endif
        default:
            return peer.len() == to.len() && std::memcmp(&peer.sa_, &to.sa_, static_cast<std::size_t>(to.len())) == 0;
    }
}

// A datagram sent through the association, unnamed. The system's call: no empty endpoint is made for it, which every
// write() would keep room for on its frame.
[[nodiscard]] int
send_to_the_peer(socket_type s, const void *data, std::size_t len) noexcept {
    return static_cast<int>(::send(s, data, static_cast<std::size_t>(clamp_io_len(len)), MSG_NOSIGNAL));
}
#endif

#if defined(__linux__)
// Whether `to` names `peer`, the AF_UNIX peer a socket was adopted connected to, by the name that peer had or took since.
// An empty `to` does not, nor one whose path does not fit: neither has a name.
[[nodiscard]] bool
names_adopted_peer(const qb::io::endpoint &peer, const qb::io::endpoint &to) noexcept {
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
    if (peer.len() == 0 || to.af() != AF_UNIX)
        return false;
    const std::string_view name = unix_name(peer);
    return !name.empty() && unix_name(to) == name;
#else
    static_cast<void>(peer);
    static_cast<void>(to);
    return false;
#endif
}

// write() on a socket adopted connected to the AF_UNIX `peer`: through the association for a datagram named to it, to its
// destination for any other. Out of line, and the last thing write() does: no other socket's send keeps a frame for it.
[[nodiscard]] QB_NOINLINE int
send_beside_peer(const qb::io::socket &s, const qb::io::endpoint &peer, const void *data, std::size_t len,
                 const qb::io::endpoint &to) noexcept {
    if (names_adopted_peer(peer, to))
        return send_to_the_peer(s.native_handle(), data, len);
    return s.sendto(data, clamp_io_len(len), to);
}
#endif

// Resolves an interface specification (numeric index or name like "eth0") to
// an interface index in a noexcept-safe way. The previous implementation used
// std::stoi(iface), which throws on non-numeric input — fatal here because
// join/leave_multicast_group are declared noexcept (terminate() on throw).
// Returns 0 ("any interface") when the spec is empty or cannot be resolved.
unsigned int
resolve_iface_index(const std::string &iface) noexcept {
    if (iface.empty())
        return 0;

    unsigned int idx   = 0;
    const char  *first = iface.data();
    const char  *last  = first + iface.size();
    auto [ptr, ec]     = std::from_chars(first, last, idx);
    if (ec == std::errc{} && ptr == last)
        return idx;

#if !defined(_WIN32)
    // POSIX: translate "eth0" / "wlan0" / "en0" / ... to its kernel index.
    return ::if_nametoindex(iface.c_str());
#else
    // Windows: callers must supply a numeric index; fall back to "any".
    return 0;
#endif
}

#if defined(_WIN32) && !defined(SIO_UDP_NETRESET)
#define SIO_UDP_NETRESET _WSAIOW(IOC_VENDOR, 15) // mswsock.h's value, for a header set that lacks it (an older MinGW-w64)
#endif

// Turns off the two ICMP reports Windows delivers on a UDP socket in place of a datagram, both on by default: a "port
// unreachable" answering a datagram this socket sent (SIO_UDP_CONNRESET: the next recvfrom() fails with WSAECONNRESET)
// and a "time to live expired" (SIO_UDP_NETRESET: WSAENETRESET). A connectionless socket has no connection to reset --
// POSIX reports neither on an unconnected socket -- and each one failed the read of a healthy UDP or QUIC object: a
// closing peer's port, or anyone on the path, ended it (Huly QB-1284: only the first was turned off, and only by init()).
// A handle that is not a UDP socket refuses both, harmlessly -- the thread's last error kept as it was, so that a refusal
// never reads as the failure of the call that made the socket. Nothing to do elsewhere.
void
stop_icmp_reports([[maybe_unused]] socket_type handle) noexcept {
#if defined(_WIN32)
    if (handle == qb::io::invalid_socket)
        return;
    const int last  = ::WSAGetLastError();
    BOOL      off   = FALSE;
    DWORD     bytes = 0;
    ::WSAIoctl(handle, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &bytes, nullptr, nullptr);
    ::WSAIoctl(handle, SIO_UDP_NETRESET, &off, sizeof(off), nullptr, 0, &bytes, nullptr, nullptr);
    ::WSASetLastError(last);
#endif
}
} // namespace

#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
namespace {
// The AF_UNIX peer `s` is connected to -- getpeername(), the last error left as it was --, with its name or with none
// (a socket pair's other end, unbound: Linux answers the family alone); empty when it is connected to none or to
// another family (Huly QB-1284).
[[nodiscard]] qb::io::endpoint
unix_peer_of(const udp::socket &s) noexcept {
    const int              error = errno;
    const qb::io::endpoint peer  = s.peer_endpoint();
    errno                        = error;
    return peer.af() == AF_UNIX ? peer : qb::io::endpoint{};
}
} // namespace
#endif

socket::socket(io::socket &&sock) noexcept
    : io::socket(sock.release_handle()) {
    stop_icmp_reports(native_handle());
#if defined(__linux__) && defined(QB_ENABLE_UDS) && QB__HAS_UDS
    _peer = unix_peer_of(*this); // read once: what it is connected to when it is adopted
#endif
}

socket &
socket::operator=(io::socket &&sock) noexcept {
    static_cast<io::socket &>(*this) = sock.release_handle();
    stop_icmp_reports(native_handle());
#if defined(__linux__)
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
    _peer = unix_peer_of(*this);
#else
    _peer = {};
#endif
#endif
    return *this;
}

bool
socket::init(int af) noexcept {
#if defined(__linux__)
    // The peer is the DESCRIPTOR's. open() below makes one only for a socket that has none, and keeps an open one as
    // it is, connected to what it was connected to: its peer is kept with it (Huly QB-1284: a second init() forgot
    // the AF_UNIX peer of a descriptor it kept -- a datagram named to that peer then went by name, to whatever socket
    // its path designates now, where write() sends it through the association).
    if (!is_open())
        _peer = {};
#endif
    auto ret = open(af, SOCK_DGRAM, 0);

    if (ret) {
        // Enable broadcasting by default, where there is such a thing: not for a Unix socket. Asked of a socket that was
        // not opened, it replaced the error that says why (Huly QB-1284).
        if (af != AF_UNIX)
            set_optval(SOL_SOCKET, SO_BROADCAST, 1);
        stop_icmp_reports(native_handle());
    }

    return ret;
}

int
socket::read(void *dest, std::size_t len, qb::io::endpoint &peer) const noexcept {
    return recvfrom(dest, clamp_io_len(len), peer);
}

/// The blocking mode a read took away, given back; the thread's last error stays the read's, which Winsock's call clears.
static void
blocking_again(socket const &sock) noexcept {
    const int error = qb::io::socket::get_last_errno();
    sock.set_nonblocking(false);
    qb::io::socket::set_last_errno(error);
}

int
socket::read_timeout(void *dest, std::size_t len, qb::io::endpoint &peer, const qb::duration &timeout) const noexcept {
    if (!is_open()) {
        return -1;
    }

    // Set temporary non-blocking mode
    bool was_blocking = (test_nonblocking() == 0);
    if (was_blocking && set_nonblocking(true) != 0)
        return -1; // the read could wait

    // Wait for data availability
    int result = handle_read_ready(timeout);
    if (result <= 0) {
        if (was_blocking)
            blocking_again(*this);
        return (result == 0) ? -ETIMEDOUT : -1;
    }

    // Read the data
    result = recvfrom(dest, clamp_io_len(len), peer);

    if (was_blocking)
        blocking_again(*this);

    return result;
}

int
socket::try_read(void *dest, std::size_t len, qb::io::endpoint &peer) const noexcept {
    if (!is_open()) {
        return -1;
    }

    // Set temporary non-blocking mode
    bool was_blocking = (test_nonblocking() == 0);
    if (was_blocking && set_nonblocking(true) != 0)
        return -1; // the read could wait

    // Try to read without waiting
    int result = recvfrom(dest, clamp_io_len(len), peer);

    if (was_blocking)
        blocking_again(*this);

    return result;
}

int
socket::write(const void *data, std::size_t len, qb::io::endpoint const &to) const noexcept {
#if defined(__linux__)
    // A datagram named to the AF_UNIX peer this socket was adopted connected to goes through the association, unnamed
    // (Huly QB-1284): sent by name, it reached whatever socket the path designates now -- a
    // server bound there again, whose answers the kernel refused (EPERM: this socket still connected to the one that
    // exited) --, the client told nothing; through the association, a peer gone answers ECONNREFUSED. In memory: this
    // const member reads `_peer` and writes nothing -- a name the peer took after the adoption is learned by the
    // object's transport, on its thread, before it sends (`learn_peer_name()`). `_peer` is asked first, here: no
    // socket but one adopted connected to an AF_UNIX peer keeps one, and a datagram of any other pays that test and
    // nothing of the comparison, which is made out of this function (`send_beside_peer()`).
    if (_peer.len() != 0) [[unlikely]]
        return send_beside_peer(*this, _peer, data, len, to);
#endif
#if defined(_WIN32) || defined(__linux__)
    return sendto(data, clamp_io_len(len), to);
#else
    // A CONNECTED socket of macOS or a BSD refuses any destination named, its own peer's too (EISCONN), where Linux and
    // Windows send to the one named. A datagram to that peer -- an answer to what this socket read, whose source is its
    // peer -- goes to it unnamed; one named to another destination stays refused (Huly QB-1284).
    const int ret = sendto(data, clamp_io_len(len), to);
    if (ret < 0 && errno == EISCONN && to.len()) [[unlikely]] {
        if (names_peer(*this, to))
            return send_to_the_peer(native_handle(), data, len);
        errno = EISCONN; // getpeername() or getsockname() may have moved it: the refusal reported is the send's
    }
    return ret;
#endif
}

#if defined(__linux__)
bool
socket::is_its_peer(qb::io::endpoint const &to) const noexcept {
    return names_adopted_peer(_peer, to);
}

void
socket::learn_peer_name() noexcept {
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
    if (const qb::io::endpoint now = unix_peer_of(*this); !is_nameless(now))
        _peer = now; // the peer's name now: compared in memory from here on
#endif
}
#endif

#if defined(__linux__)
namespace {
// Whether what `handle` has sent that no receiver has read yet fills its send buffer -- the kernel's own test for an
// AF_UNIX datagram socket (sock_alloc_send_pskb()), made before it looks at any destination. False when a reading
// fails: a send then tells. Neither call that succeeds moves the system error.
[[nodiscard]] bool
send_buffer_full(socket_type handle) noexcept {
    int       charged = 0, whole = 0;
    socklen_t size = sizeof(whole);
    return ::ioctl(handle, SIOCOUTQ, &charged) == 0 && ::getsockopt(handle, SOL_SOCKET, SO_SNDBUF, &whole, &size) == 0 && charged >= whole;
}
} // namespace

bool
socket::send_buffer_has_room() const noexcept {
    return !send_buffer_full(native_handle());
}

int
socket::write_again(const void *data, std::size_t len, qb::io::endpoint const &to, bool &its_destination) const noexcept {
    its_destination = false;
    // Charged to the whole, the refusal was this socket's own buffer, filled by what no receiver has read yet --
    // waited for, and the two calls that succeeded left the system error the refused send's.
    if (send_buffer_full(native_handle()))
        return -1;
    // Under the whole now -- and what is charged to a socket only falls between two of its own sends: its receivers
    // read, nobody else sends on it --, so the send made here is not refused for this socket's buffer, and what it
    // answers is its destination's. One reading of the charge said less: a receiver that read one datagram between
    // the refusal and the reading made the socket's own buffer a destination's queue. The peer this
    // socket is connected to is sent to UNNAMED, the socket itself: what its name designates now may be another one.
    // Never a wait: a blocking socket with a send timeout waited it a second time here.
    const bool peer = !to.len() || names_peer(*this, to);
    const int  ret  = sendto(data, clamp_io_len(len), peer ? qb::io::endpoint{} : to, MSG_NOSIGNAL | MSG_DONTWAIT);
    its_destination = ret < 0 && !peer && (errno == EAGAIN || errno == EWOULDBLOCK);
    return ret;
}
#endif

int
socket::set_buffer_size(std::size_t size) noexcept {
    if (!is_open()) {
        return -1;
    }

    // Set both send and receive buffer sizes
    int recv_result = set_optval(SOL_SOCKET, SO_RCVBUF, static_cast<int>(size));
    int send_result = set_optval(SOL_SOCKET, SO_SNDBUF, static_cast<int>(size));

    return (recv_result != 0 || send_result != 0) ? -1 : 0;
}

int
socket::set_broadcast(bool enable) noexcept {
    if (!is_open()) {
        return -1;
    }

    return set_optval(SOL_SOCKET, SO_BROADCAST, enable ? 1 : 0);
}

int
socket::join_multicast_group(const std::string &group, const std::string &iface) noexcept {
    if (!is_open()) {
        return -1;
    }

    int af = address_family();

    if (af == AF_INET) {
        // IPv4 multicast
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));

        // Set multicast group
        if (inet_pton(AF_INET, group.c_str(), &mreq.imr_multiaddr) != 1) {
            return -1;
        }

        // Set interface
        if (iface.empty()) {
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, iface.c_str(), &mreq.imr_interface) != 1) {
            return -1;
        }

        return set_optval(IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    } else if (af == AF_INET6) {
        // IPv6 multicast
        struct ipv6_mreq mreq6;
        memset(&mreq6, 0, sizeof(mreq6));

        // Set multicast group
        if (inet_pton(AF_INET6, group.c_str(), &mreq6.ipv6mr_multiaddr) != 1) {
            return -1;
        }

        // Set interface index (0 means any interface).
        // Accepts both numeric indices and POSIX interface names (e.g. "eth0").
        mreq6.ipv6mr_interface = resolve_iface_index(iface);

        return set_optval(IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq6, sizeof(mreq6));
    }

    return -1;
}

int
socket::leave_multicast_group(const std::string &group, const std::string &iface) noexcept {
    if (!is_open()) {
        return -1;
    }

    int af = address_family();

    if (af == AF_INET) {
        // IPv4 multicast
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));

        // Set multicast group
        if (inet_pton(AF_INET, group.c_str(), &mreq.imr_multiaddr) != 1) {
            return -1;
        }

        // Set interface
        if (iface.empty()) {
            mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        } else if (inet_pton(AF_INET, iface.c_str(), &mreq.imr_interface) != 1) {
            return -1;
        }

        return set_optval(IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
    } else if (af == AF_INET6) {
        // IPv6 multicast
        struct ipv6_mreq mreq6;
        memset(&mreq6, 0, sizeof(mreq6));

        // Set multicast group
        if (inet_pton(AF_INET6, group.c_str(), &mreq6.ipv6mr_multiaddr) != 1) {
            return -1;
        }

        // Set interface index (0 means any interface).
        // Accepts both numeric indices and POSIX interface names (e.g. "eth0").
        mreq6.ipv6mr_interface = resolve_iface_index(iface);

        return set_optval(IPPROTO_IPV6, IPV6_LEAVE_GROUP, &mreq6, sizeof(mreq6));
    }

    return -1;
}

int
socket::set_multicast_ttl(int ttl) noexcept {
    if (!is_open()) {
        return -1;
    }

    int af = address_family();

    if (af == AF_INET) {
        // Clamped to [0, 255]: 0 is a legal TTL -- it keeps the datagrams on this host, as the header documents --
        // and the clamp started at 1, so a host-local multicast went out on the subnet (Huly QB-311).
        unsigned char ttl_value = static_cast<unsigned char>(std::max(0, std::min(255, ttl)));
        return set_optval(IPPROTO_IP, IP_MULTICAST_TTL, ttl_value);
    } else if (af == AF_INET6) {
        // For IPv6, the option is different
        unsigned int hop_limit = static_cast<unsigned int>(std::max(0, std::min(255, ttl))); // [0, 255], as IPv4
        return set_optval(IPPROTO_IPV6, IPV6_MULTICAST_HOPS, hop_limit);
    }

    return -1;
}

int
socket::set_multicast_loopback(bool enable) noexcept {
    if (!is_open()) {
        return -1;
    }

    int af = address_family();

    if (af == AF_INET) {
        unsigned char loop = enable ? 1 : 0;
        return set_optval(IPPROTO_IP, IP_MULTICAST_LOOP, loop);
    } else if (af == AF_INET6) {
        unsigned int loop = enable ? 1 : 0;
        return set_optval(IPPROTO_IPV6, IPV6_MULTICAST_LOOP, loop);
    }

    return -1;
}

int
socket::address_family() const noexcept {
    if (!is_open()) {
        return -1;
    }

    // Read whole from the system, never through local_endpoint(): that one empties an address an endpoint cannot hold
    // (an AF_UNIX path past sun_path) and sets the error -- and the family is asked on the path of a refused send too,
    // whose error its caller reads next (Huly QB-1284).
    const int        error = qb::io::socket::get_last_errno();
    sockaddr_storage name{};
    socklen_t        size   = sizeof(name);
    const int        family = ::getsockname(native_handle(), reinterpret_cast<sockaddr *>(&name), &size) == 0 ? name.ss_family : AF_UNSPEC;
    qb::io::socket::set_last_errno(error);
    return family;
}

bool
socket::is_bound() const noexcept {
    if (!is_open()) {
        return false;
    }

    try {
        auto local = local_endpoint();
        return local.port() != 0;
    } catch (...) {
        return false;
    }
}

int
socket::bind(qb::io::endpoint const &ep) noexcept {
    if (ep.path_too_long())
        return qb::io::inet::socket::bind(ep); // refused there, whatever this socket is, and none opened for it
    if (!is_open()) {
        if (!init(ep.af()))
            return -1; // the open's own error: on Windows WSAEAFNOSUPPORT for a Unix datagram socket, which it has not
    } else {
        const auto local = local_endpoint();
        // On Windows an open-but-not-yet-bound UDP socket reports an empty
        // local endpoint. Treat that as "family unknown" so the first bind is
        // accepted instead of rejected as a mismatched address family.
        if (local.af() != AF_UNSPEC && local.af() != ep.af()) {
            // The getsockname() above succeeded and set no error: the refusal's own, as tcp::socket's (Huly QB-1284).
            qb::io::socket::set_last_errno(EAFNOSUPPORT);
            return -1;
        }
    }

    return qb::io::inet::socket::bind(ep);
}

int
socket::bind(io::uri const &u) noexcept try {
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            return bind(io::endpoint().as_in(std::string(u.host()).c_str(), u.u_port()));
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return bind(qb::io::endpoint().as_un(path.c_str())); // its octets as they are: no path reads them
    }
    return -1;
} catch (...) {
    return qb::detail::no_memory_for_a_name();
}

int
socket::bind_v4(uint16_t port, std::string const &host) noexcept {
    return bind(qb::io::endpoint().as_in(host.c_str(), port));
}

int
socket::bind_v6(uint16_t port, std::string const &host) noexcept {
    return bind(qb::io::endpoint().as_in(host.c_str(), port));
}

int
socket::bind_un(const std::filesystem::path &path) noexcept {
    qb::io::endpoint at;
    return qb::detail::unix_address(path, at) ? bind(at) : -1;
}

int
socket::disconnect() const noexcept {
    return shutdown();
}

#if !defined(_WIN32)
bool
socket::names_its_peer(qb::io::endpoint const &to) const noexcept {
    return names_peer(*this, to);
}
#endif

} // namespace qb::io::udp
