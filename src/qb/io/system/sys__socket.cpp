/**
 * @file qb/io/system/sys__socket.cpp
 * @brief Implementation of the socket abstraction layer with cross-platform support
 *
 * @details This file provides a comprehensive socket implementation that abstracts
 * platform-specific socket APIs (Windows Winsock and POSIX sockets) into a unified
 * interface. It includes functions for connection establishment, data transmission,
 * socket configuration, and network address operations. The implementation supports both
 * blocking and non-blocking operations, as well as IPv4 and IPv6.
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

#ifndef QB__SOCKET_CPP
#define QB__SOCKET_CPP
#include <assert.h>
#ifdef _DEBUG
#include <stdio.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstring> // For memset
#include <cstdlib> // For strerror
#include <cstdint>
#include <limits> // For numeric_limits (the longest time poll() is asked for)
#include <memory> // For unique_ptr (native address lists)

#if !defined(QB_HEADER_ONLY)
#include <qb/io/system/sys__socket.h>
#endif

#include <qb/io/system/path_octets.h>
#include <qb/io/system/sys__utils.h>
#include <qb/utility/branch_hints.h> // QB_NOINLINE, QB_COLD

#if !defined(_WIN32)
#include <qb/io/system/sys__ifaddrs.h>
#endif

// For apple bsd socket implemention
#if !defined(TCP_KEEPIDLE)
#define TCP_KEEPIDLE TCP_KEEPALIVE
#endif

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif

#if defined(_WIN32) && !defined(_WINSTORE)
// Three functions Windows gives through a socket, asked for by the first call that has one at hand: open_ex(), and each of
// the calls that need them (Huly QB-1357). One address for the process: two threads that ask at once write the same.
constinit static std::atomic<LPFN_ACCEPTEX>             __accept_ex{nullptr};
constinit static std::atomic<LPFN_GETACCEPTEXSOCKADDRS> __get_accept_ex_sockaddrs{nullptr};
constinit static std::atomic<LPFN_CONNECTEX>            __connect_ex{nullptr};
#endif

namespace qb::io {
QB__NS_INLINE
namespace inet {

struct socket::peer_ip_cache {
    char        text[IN_MAX_ADDRSTRLEN]{};
    std::size_t length = 0;
};

namespace {

// Suppress SIGPIPE for a descriptor this class owns.
//
// Writing to a socket whose peer has closed raises SIGPIPE, whose default
// disposition terminates the process. qb guards that TWICE, deliberately:
//
//   1. Per call, via MSG_NOSIGNAL in `flags`. This is the primary guard and the
//      only one Linux offers, which is why every send/recv wrapper in
//      sys__socket.h defaults `flags` to MSG_NOSIGNAL. It covers any descriptor,
//      however acquired -- but only for calls that actually pass the flag, so a
//      wrapper that defaults `flags` to something else silently disarms it.
//   2. Per descriptor, via the socket-level SO_NOSIGPIPE, which BSD/macOS offer
//      and Linux does not. It covers the descriptor whichever call touches it, so
//      it is the backstop for anything reached outside the wrappers, and the only
//      guard on an SDK too old to define MSG_NOSIGNAL (where sys__socket.h falls
//      back to defining it as 0 and guard 1 is inert). It therefore has to be
//      applied to EVERY descriptor this class takes ownership of, not only the
//      ones ::socket() produced.
//
// Guard 2 is strictly a BACKSTOP and cannot replace guard 1, for a reason that is
// measured rather than assumed: on macOS, setsockopt(SO_NOSIGPIPE) on a socket
// whose peer has ALREADY closed fails with EINVAL and the option reads back 0.
// The option can only be armed while the connection is live, so a descriptor
// adopted after the fact is beyond its help — whereas MSG_NOSIGNAL, being a
// property of the call and not the socket, always works. Hence the return value
// here is deliberately ignored: best effort, on a path where failure is expected
// and harmless. Do not "improve" this into an error.
//
// Windows has no SIGPIPE and neither guard exists there; both collapse to no-ops.
//
// This helper is the single place that knows rule 2, so a new descriptor-producing
// path cannot silently acquire a descriptor without the backstop.
void
suppress_sigpipe(socket_type s) {
#if defined(SO_NOSIGPIPE) && !defined(__linux__) && !defined(_WIN32)
    if (s != invalid_socket) {
        int on = 1;
        ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char *>(&on), sizeof(on));
    }
#else
    (void) s;
#endif
}

#if defined(_WIN32)
// Winsock serves no call before WSAStartup(). Only an object of this file with static storage made it: a global object of the
// program, constructed before that one, opened no socket and resolved no name (10093, WSANOTINITIALISED; Huly QB-1331).
// Each call that needs Winsock asks for its start now: a socket's creation, a name's resolution, the host's own addresses.
// Every other call is about a socket, which says Winsock was started. A constant from the start, never destroyed: a flag any
// thread reads at any moment of the process.
constinit std::atomic<bool> winsock_started{false};

// Out of line and without a lock: two threads that come first both start it, and Winsock counts its starts. A start refused
// is not kept: the next call asks again. Never ended by WSACleanup(), which would close the sockets of an object destroyed
// after this file's: they are the system's to close, with the process.
QB_NOINLINE QB_COLD int
start_winsock() noexcept {
    WSADATA   about;
    const int refused = ::WSAStartup(MAKEWORD(2, 2), &about);
    if (refused == 0)
        winsock_started.store(true, std::memory_order_release);
    else
        ::WSASetLastError(refused); // WSAStartup() returns its error and leaves none
    return refused;
}

// 0 when Winsock is started, by this call when no other did; else why it is not, the thread's last error too.
[[nodiscard]] inline int
winsock_refused() noexcept {
    if (winsock_started.load(std::memory_order_acquire)) [[likely]]
        return 0;
    return start_winsock();
}
#endif

// A socket qb opens or accepts is not given to a program this process launches (Huly QB-1284). A child that had them kept,
// once this process was gone, the port of its listener and the connections of its peers, who did not see their end; on
// Windows it kept the port of a listener this process had closed, too. A socket the program gives qb stays as it is.
//
// Linux and the BSDs take that in the call that makes the descriptor (SOCK_CLOEXEC): no call more, and no moment at which
// another thread's launch finds it unmarked. Windows does for a socket it opens (WSA_FLAG_NO_HANDLE_INHERIT); one it
// accepts is marked as its listener was when it was opened, which may be by the program. macOS does for neither. There it
// is one call after, and a launch between the two still gives the child the socket.
socket_type
open_kept_here(int af, int type, int protocol) {
#if defined(_WIN32)
    if (winsock_refused() != 0) [[unlikely]]
        return invalid_socket;
    return ::WSASocketW(af, type, protocol, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
#elif defined(SOCK_CLOEXEC)
    return ::socket(af, type | SOCK_CLOEXEC, protocol);
#else
    const socket_type s = ::socket(af, type, protocol);
    if (s != invalid_socket)
        ::fcntl(s, F_SETFD, FD_CLOEXEC);
    return s;
#endif
}
socket_type
accept_kept_here(socket_type listening) {
#if defined(SOCK_CLOEXEC)
    return ::accept4(listening, nullptr, nullptr, SOCK_CLOEXEC);
#else
    const socket_type s = ::accept(listening, nullptr, nullptr);
    if (s != invalid_socket) {
#if defined(_WIN32)
        ::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
#else
        ::fcntl(s, F_SETFD, FD_CLOEXEC);
#endif
    }
    return s;
#endif
}

// The native address lists traverse_local_address() walks are owned across the
// caller's handler (Huly QB-324): a handler that throws must not leak them.
#if defined(_WIN32)
struct traverse_addrinfo_free {
    void
    operator()(addrinfo *list) const noexcept {
        ::freeaddrinfo(list);
    }
};
#else
struct traverse_ifaddrs_free {
    void
    operator()(struct ifaddrs *list) const noexcept {
        qb::io::freeifaddrs(list);
    }
};
#endif

// The longest address an endpoint holds. A system may report a longer one than it wrote into the endpoint: Linux, one
// octet past a sockaddr_un for an AF_UNIX socket bound with the whole of sun_path -- the NUL it appends past the
// structure (unix(7), BUGS) --; XNU, the whole length of an AF_UNIX address whose path passes sun_path, up to
// SOCK_MAXADDRLEN, of which it copies what fits. Kept as reported, the endpoint's hash, its equality and the next send
// read past its address (Huly QB-1284).
#if defined(QB_ENABLE_UDS) && QB__HAS_UDS
constexpr std::size_t kUnixAddressSize = sizeof(sockaddr_un);
#else
constexpr std::size_t kUnixAddressSize = 0;
#endif
constexpr socklen_t kLongestHeldAddress =
    static_cast<socklen_t>(std::max({sizeof(sockaddr), sizeof(sockaddr_in), sizeof(sockaddr_in6), kUnixAddressSize}));

// What held_address_length() answers for an address no endpoint holds.
constexpr socklen_t kAddressNotHeld = static_cast<socklen_t>(-1);

// The length at which `ep` holds the address a system call wrote into it and reported `reported` octets long, or
// kAddressNotHeld. An address reported longer than an endpoint holds is held only when what is cut is the NUL the
// system appended: one octet, inside the endpoint object, and zero -- Linux's whole sun_path, all of it in what is
// kept. Any other is not held (Huly QB-1284): cut, XNU's long path would name whatever is bound at its
// prefix -- two such senders one identity, an answer sent to a stranger --, and nothing NUL-terminates it inside the
// object, which endpoint::as_is(const sockaddr *) reads as a string.
[[nodiscard]] socklen_t
held_address_length(const endpoint &ep, socklen_t reported) noexcept {
    if (reported <= kLongestHeldAddress)
        return reported;
    if (reported == kLongestHeldAddress + 1 && static_cast<std::size_t>(reported) <= sizeof(endpoint)
        && reinterpret_cast<const unsigned char *>(&ep)[kLongestHeldAddress] == 0)
        return kLongestHeldAddress;
    return kAddressNotHeld;
}

/// The longest time select() is asked for. macOS refuses a longer one, EINVAL, before it looks at the descriptor: a wait
/// for as long as it takes, `duration::max()`, was not told of what was already there (Huly QB-1284).
constexpr std::chrono::seconds kLongestSelect{100'000'000};

/// socket::select() for a time it is not asked for at once. One longer than kLongestSelect is made of several, and goes on
/// until the descriptor is ready. One below zero asks once: a negative timeval makes ::select fail, EINVAL, on most platforms.
/// Out of line: within select(), its registers are saved by every wait.
[[nodiscard]] QB_NOINLINE QB_COLD int
select_for_any_time(socket_type s, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, qb::duration left) {
    for (; left > kLongestSelect; left -= kLongestSelect)
        if (const int n = socket::select(s, readfds, writefds, exceptfds, kLongestSelect); n != 0)
            return n;
    return socket::select(s, readfds, writefds, exceptfds, std::max(left, qb::duration::zero()));
}

/// What a timed call waits for; `connected`: the end of a connect, made or refused.
enum class readiness { read, write, connected };

#if !defined(_WIN32)
/// The wait of a timed call on a descriptor past FD_SETSIZE, for which an fd_set has no bit: poll(), with select()'s
/// answers -- the count, 0 with ETIMEDOUT once `left` has passed, -1 with the error --, a signal hidden as there. poll()
/// counts whole milliseconds: rounded up, so that no wait ends before its time nor spins through its last one.
[[nodiscard]] int
poll_ready(socket_type s, readiness wanted, qb::duration left) noexcept {
    pollfd one{};
    one.fd     = s;
    one.events = wanted == readiness::read ? POLLIN : wanted == readiness::write ? POLLOUT : POLLIN | POLLOUT;
    for (;;) {
        const auto whole = std::chrono::ceil<std::chrono::milliseconds>(std::max(left, qb::duration::zero())).count();
        const auto start = std::chrono::steady_clock::now();
        const int  n     = ::poll(&one, 1, static_cast<int>(std::min<decltype(whole)>(whole, (std::numeric_limits<int>::max)())));
        if (n > 0 && (one.revents & POLLNVAL)) { // select() refuses a descriptor that is not open
            socket::set_last_errno(EBADF);
            return -1;
        }
        if (n > 0 || (n < 0 && socket::get_last_errno() != EINTR))
            return n;
        left -= std::chrono::duration_cast<qb::duration>(std::chrono::steady_clock::now() - start);
        if (left <= qb::duration::zero()) {
            socket::set_last_errno(ETIMEDOUT);
            return 0;
        }
    }
}
#endif

/// The wait of every timed call: select() where its sets hold the descriptor -- every one on Windows, those under
/// FD_SETSIZE elsewhere --, poll() past it. select() alone refused those (EINVAL): in a process that holds more than a
/// thousand descriptors no timed connect, send, receive nor readiness wait worked (Huly QB-1284).
[[nodiscard]] int
wait_ready(socket_type s, readiness wanted, qb::duration timeout) {
#if !defined(_WIN32)
    if (s >= FD_SETSIZE) [[unlikely]]
        return poll_ready(s, wanted, timeout);
#endif
    fd_set  readfds, writefds;
    fd_set *failed = nullptr;
#if defined(_WIN32)
    // Winsock tells a refused connect in the except set, and in no other: without it the wait lasted its whole time and
    // answered a timeout (Huly QB-1284). SO_ERROR then says which refusal.
    fd_set exceptfds;
    if (wanted == readiness::connected)
        failed = &exceptfds;
#endif
    return socket::select(s, wanted != readiness::write ? &readfds : nullptr, wanted != readiness::read ? &writefds : nullptr, failed, timeout);
}

/// refuse_self_connection(), but for the last error, which it leaves as its questions do when it answers false.
[[nodiscard]] bool
reached_itself(socket_type s, unsigned short port) {
    // Go's test, and its reason: net/tcpsock_posix.go, selfConnect() (go1.25.0, lines 87-145). Go makes the connect again,
    // twice, then hands the connection over, and lets one from a port the program chose be; here it is never one.
    // The two ports first: one system call, which answers for every other connection.
    union address {
        sockaddr     any;
        sockaddr_in  v4;
        sockaddr_in6 v6;
    } local, peer;
    socklen_t length = sizeof(local);
    if (::getsockname(s, &local.any, &length) != 0 || (local.any.sa_family != AF_INET && local.any.sa_family != AF_INET6)
        || local.v4.sin_port != htons(port)) // at the same place in both
        return false;
    length = sizeof(peer);
    if (::getpeername(s, &peer.any, &length) != 0 || peer.any.sa_family != local.any.sa_family || peer.v4.sin_port != local.v4.sin_port
        || (local.any.sa_family == AF_INET ? ::memcmp(&local.v4.sin_addr, &peer.v4.sin_addr, sizeof(in_addr))
                                           : ::memcmp(&local.v6.sin6_addr, &peer.v6.sin6_addr, sizeof(in6_addr)))
               != 0)
        return false;
    int type = 0;
    if (socket::get_optval(s, SOL_SOCKET, SO_TYPE, type) != 0 || type != SOCK_STREAM) // a datagram socket may send to itself
        return false;
#if defined(__linux__)
    // The connection dissolved: the descriptor serves another connect, and a port the system chose is free at once.
    static_cast<void>(socket::disconnect(s));
    int met = 0;
    socket::get_optval(s, SOL_SOCKET, SO_ERROR, met); // the reset it met, that connection's, read away
#else
    ::linger reset{};
    reset.l_onoff = 1; // for no time: the close sends a reset, and the port is free at once
    socket::set_optval(s, SOL_SOCKET, SO_LINGER, reset);
#endif
    socket::set_last_errno(ECONNREFUSED);
    return true;
}

/// The answer of a connect that `s` made to `to`: -1 for one that reached the socket itself.
[[nodiscard]] int
never_itself(socket &s, int answer, const endpoint &to) {
    if (answer != 0 || to.af() == AF_UNIX || !reached_itself(s.native_handle(), to.port())) [[likely]]
        return answer;
#if !defined(__linux__)
    s.close(QB_SD_NONE);
    socket::set_last_errno(ECONNREFUSED); // the close cleared it on Windows
#endif
    return -1;
}

// The answer of a call given an endpoint whose Unix path does not fit (`endpoint::path_too_long()`).
[[nodiscard]] int
refuse_long_path() noexcept {
    socket::set_last_errno(socket_error_name_too_long);
    return -1;
}

} // namespace

int
socket::xpconnect(const char *hostname, u_short port, u_short local_port) {
    auto flags = getipsv();

    int error = -1;

    socket::resolve_i(
        [&](const endpoint &ep) {
            switch (ep.af()) {
                case AF_INET:
                    // The IPv4 twin of the local-scope rule below (Huly QB-319): getipsv()
                    // counts only globally-routable addresses, so a host whose only IPv4 is
                    // 127.0.0.1 (a network namespace, a sandbox, a disconnected machine)
                    // reports no IPv4 -- and a 127/8 or 169.254/16 target must still be
                    // attempted directly, not refused or detoured through a v4-mapped
                    // IPv6 socket the host may not have.
                    if ((flags & ipsv_ipv4) || !is_global_in4_addr(&ep.in4_.sin_addr)) {
                        error = pconnect(ep, local_port);
                    } else if (flags & ipsv_ipv6) {
                        socket::resolve_i([&](const endpoint &ep6) { return 0 == (error = pconnect(ep6, local_port)); }, hostname, port,
                                          AF_INET6, AI_V4MAPPED);
                    }
                    break;
                case AF_INET6:
                    // Attempt IPv6 if the host advertises globally-routable IPv6, OR the
                    // target is a local-scope address (loopback / ULA / link-local).
                    // Reaching a local-scope v6 target needs only the IPv6 stack to be up,
                    // not global v6 routing — but getipsv() counts only globally-routable
                    // addresses, so a host whose only IPv6 is ::1 / ULA (containers, VMs,
                    // IPv4-only networks) reports no IPv6 and we would wrongly refuse even a
                    // ::1 connect. A failed attempt falls through to the next resolved
                    // address.
                    if ((flags & ipsv_ipv6) || !is_global_in6_addr(&ep.in6_.sin6_addr))
                        error = pconnect(ep, local_port);
                    break;
            }

            return error == 0;
        },
        hostname, port, AF_UNSPEC, AI_ALL);

    return error;
}

int
socket::xpconnect_n(const char *hostname, u_short port, const qb::duration &wtimeout, u_short local_port) {
    auto flags = getipsv();
    int  error = -1;
    socket::resolve_i(
        [&](const endpoint &ep) {
            switch (ep.af()) {
                case AF_INET:
                    // See xpconnect(): a local-scope v4 target (127/8, 169.254/16) is
                    // attempted even when getipsv() reports no globally-routable IPv4.
                    if ((flags & ipsv_ipv4) || !is_global_in4_addr(&ep.in4_.sin_addr))
                        error = pconnect_n(ep, wtimeout, local_port);
                    else if (flags & ipsv_ipv6) {
                        socket::resolve_i([&](const endpoint &ep6) { return 0 == (error = pconnect_n(ep6, wtimeout, local_port)); }, hostname,
                                          port, AF_INET6, AI_V4MAPPED);
                    }
                    break;
                case AF_INET6:
                    // See xpconnect(): a local-scope v6 target (loopback / ULA / link-local)
                    // only needs the IPv6 stack up, not the globally-routable address that
                    // getipsv() probes for — otherwise ::1 is refused on hosts with no global
                    // IPv6 (containers, VMs).
                    if ((flags & ipsv_ipv6) || !is_global_in6_addr(&ep.in6_.sin6_addr))
                        error = pconnect_n(ep, wtimeout, local_port);
                    break;
            }

            return error == 0;
        },
        hostname, port, AF_UNSPEC, AI_ALL);

    return error;
}

int
socket::pconnect(const char *hostname, u_short port, u_short local_port) {
    int error = -1;
    socket::resolve_i([&](const endpoint &ep) { return 0 == (error = pconnect(ep, local_port)); }, hostname, port);
    return error;
}

int
socket::pconnect_n(const char *hostname, u_short port, const qb::duration &wtimeout, u_short local_port) {
    int error = -1;
    socket::resolve_i([&](const endpoint &ep) { return 0 == (error = pconnect_n(ep, wtimeout, local_port)); }, hostname, port);
    return error;
}

int
socket::pconnect_n(const char *hostname, u_short port, u_short local_port) {
    int error = -1;
    socket::resolve_i([&](const endpoint &ep) { return 0 == (error = pconnect_n(ep, local_port)); }, hostname, port);
    return error;
}

int
socket::pconnect(const endpoint &ep, u_short local_port) {
    if (this->reopen(ep.af())) {
        if (local_port != 0 && this->bind(QB_ADDR_ANY(ep.af()), local_port) != 0)
            return -1;
        return this->connect(ep);
    }
    return -1;
}

int
socket::pconnect_n(const endpoint &ep, const qb::duration &wtimeout, u_short local_port) {
    if (this->reopen(ep.af())) {
        if (local_port != 0 && this->bind(QB_ADDR_ANY(ep.af()), local_port) != 0)
            return -1;
        return this->connect_n(ep, wtimeout);
    }
    return -1;
}

int
socket::pconnect_n(const endpoint &ep, u_short local_port) {
    if (this->reopen(ep.af())) {
        if (local_port != 0 && this->bind(QB_ADDR_ANY(ep.af()), local_port) != 0)
            return -1;
        return this->connect_n(ep); // the member: it keeps the non-blocking cache (Huly QB-318)
    }
    return -1;
}

int
socket::pserve(const char *addr, u_short port) {
    return this->pserve(endpoint{addr, port});
}
int
socket::pserve(const endpoint &ep, bool share_port) {
    if (!this->reopen(ep.af()))
        return -1;

    // SO_REUSEADDR means different things on POSIX and Windows, so guard it.
    //
    // POSIX: a listener needs SO_REUSEADDR to rebind its port immediately while
    // old connections still linger in TIME_WAIT; without it bind() fails with
    // EADDRINUSE after a restart.
    //
    // Windows: SO_REUSEADDR there has *hijack* semantics — it forcibly binds even
    // when another socket is already actively bound to the port. The bind then
    // succeeds but is silently shadowed by the existing socket, so this listener
    // never accepts (instead of failing fast with WSAEADDRINUSE). Windows already
    // permits rebinding TIME_WAIT ports with no option set, so rather than
    // SO_REUSEADDR we set SO_EXCLUSIVEADDRUSE: an in-use bind fails fast with
    // WSAEADDRINUSE and no other process can hijack the port.
    //
    // Both are about a port, and a Unix socket has none. POSIX ignores the option there; Windows takes it, then
    // refuses that socket's bind() with WSAEOPNOTSUPP: no Unix server could listen (Huly QB-1284).
    if (ep.af() != AF_UNIX) {
#if defined(_WIN32)
        set_optval(SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
        set_optval(SOL_SOCKET, SO_REUSEADDR, 1);
#endif
    }

    // Make IPv6 listeners dual-stack (accept IPv4-mapped clients too). Linux defaults
    // IPV6_V6ONLY to 0, but Windows and the BSDs/macOS default it to 1, so an IPv6
    // server there silently rejects IPv4 clients — e.g. a client resolving "localhost"
    // to 127.0.0.1 cannot reach a listen_v6("::") server. Forcing it off matches the
    // Linux behaviour the tests assume and is a no-op for a specific address like "::1".
    if (ep.af() == AF_INET6)
        set_optval(IPPROTO_IPV6, IPV6_V6ONLY, 0);

    // Sharing the port is asked for by name and refused honestly: where the system cannot share it (Windows),
    // the listen fails with ENOPROTOOPT instead of binding a port nobody else may take (Huly QB-78).
    if (share_port && !this->reuse_port(true)) {
        const int err = get_last_errno();
        this->close();
        set_last_errno(err);
        return -1;
    }

    int n = this->bind(ep);
    if (n != 0)
        return n;

    return this->listen();
}

int
socket::resolve(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port, int socktype) {
    return resolve_i(
        [&](const endpoint &ep) {
            endpoints.push_back(ep);
            return false;
        },
        hostname, port, AF_UNSPEC, AI_ALL, socktype);
}
int
socket::resolve_v4(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port, int socktype) {
    return resolve_i(
        [&](const endpoint &ep) {
            endpoints.push_back(ep);
            return false;
        },
        hostname, port, AF_INET, 0, socktype);
}
int
socket::resolve_v6(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port, int socktype) {
    return resolve_i(
        [&](const endpoint &ep) {
            endpoints.push_back(ep);
            return false;
        },
        hostname, port, AF_INET6, 0, socktype);
}
int
socket::resolve_v4to6(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port, int socktype) {
    return socket::resolve_i(
        [&](const endpoint &ep) {
            endpoints.push_back(ep);
            return false;
        },
        hostname, port, AF_INET6, AI_V4MAPPED, socktype);
}
int
socket::resolve_tov6(std::vector<endpoint> &endpoints, const char *hostname, unsigned short port, int socktype) {
    return resolve_i(
        [&](const endpoint &ep) {
            endpoints.push_back(ep);
            return false;
        },
        hostname, port, AF_INET6, AI_ALL | AI_V4MAPPED, socktype);
}

int
socket::getipsv(void) {
    int flags = 0;
    socket::traverse_local_address([&](const ip::endpoint &ep) -> bool {
        switch (ep.af()) {
            case AF_INET:
                flags |= ipsv_ipv4;
                break;
            case AF_INET6:
                flags |= ipsv_ipv6;
                break;
        }
        return (flags == ipsv_dual_stack);
    });
    //    // QB_LOG("socket::getipsv: flags=%d", flags);
    return flags;
}

void
socket::traverse_local_address(std::function<bool(const ip::endpoint &)> handler) {
    int  family = AF_UNSPEC;
    bool done   = false;
    /* Only windows support use getaddrinfo to get local ip address(not loopback or
      linklocal), Because nullptr same as "localhost": always return loopback address and
      at unix/linux the gethostname always return "localhost"
      */
#if defined(_WIN32)
    if (winsock_refused() != 0)
        return;
    char hostname[256] = {0};
    ::gethostname(hostname, sizeof(hostname));

    // ipv4 & ipv6
    addrinfo hint, *ailist = nullptr;
    ::memset(&hint, 0x0, sizeof(hint));

    endpoint ep;
#if defined(_DEBUG)
    // QB_LOG("socket::traverse_local_address: localhost=%s", hostname);
#endif
    int iret = getaddrinfo(hostname, nullptr, &hint, &ailist);
    // Owned from here, across the handler (Huly QB-324).
    const std::unique_ptr<addrinfo, traverse_addrinfo_free> ailist_owner(ailist);

    const char *errmsg = nullptr;
    if (ailist != nullptr) {
        for (auto aip = ailist; aip != NULL; aip = aip->ai_next) {
            family = aip->ai_family;
            if (family == AF_INET || family == AF_INET6) {
                ep.as_is(aip);
                // QB_LOGV("socket::traverse_local_address: ip=%s",
                // ep.ip().c_str());
                switch (ep.af()) {
                    case AF_INET:
                        if (!IN4_IS_ADDR_LOOPBACK(&ep.in4_.sin_addr) && !IN4_IS_ADDR_LINKLOCAL(&ep.in4_.sin_addr))
                            done = handler(ep);
                        break;
                    case AF_INET6:
                        if (IN6_IS_ADDR_GLOBAL(&ep.in6_.sin6_addr))
                            done = handler(ep);
                        break;
                }
                if (done)
                    break;
            }
        }
    } else {
        errmsg = socket::gai_strerror(iret);
    }
#else // __APPLE__ or linux with <ifaddrs.h>
    struct ifaddrs *ifaddr, *ifa;
    /*
    The value of ifa->ifa_name:
     Android:
      wifi: "w"
      cellular: "r"
     iOS:
      wifi: "en0"
      cellular: "pdp_ip0"
    */

    if (qb::io::getifaddrs(&ifaddr) == -1) {
        // QB_LOG("socket::traverse_local_address: getifaddrs fail!");
        return;
    }
    const std::unique_ptr<struct ifaddrs, traverse_ifaddrs_free> ifaddr_owner(ifaddr);

    endpoint ep;
    /* Walk through linked list*/
    for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == NULL)
            continue;
        family = ifa->ifa_addr->sa_family;
        if (family == AF_INET || family == AF_INET6) {
            ep.as_is(ifa->ifa_addr);
            // QB_LOGV("socket::traverse_local_address: ip=%s", ep.ip().c_str());
            switch (ep.af()) {
                case AF_INET:
                    if (!IN4_IS_ADDR_LOOPBACK(&ep.in4_.sin_addr) && !IN4_IS_ADDR_LINKLOCAL(&ep.in4_.sin_addr))
                        done = handler(ep);
                    break;
                case AF_INET6:
                    if (IN6_IS_ADDR_GLOBAL(&ep.in6_.sin6_addr))
                        done = handler(ep);
                    break;
            }
            if (done)
                break;
        }
    }
#endif
}

socket::socket(void)
    : fd(invalid_socket) {}
socket::socket(socket_type h)
    : fd(h) {
    // Adopting a descriptor this class did not create with open(): it still has to
    // carry the SIGPIPE guard, or a write to a peer that closed kills the process on
    // BSD/macOS. This is the path socket::accept() takes, and tcp::listener::accept()
    // by it (accept_n() guards its own descriptor, which accept_into() hands over as
    // it is); before this, the plain accept() ones were not protected.
    suppress_sigpipe(this->fd);
}
socket::socket(socket &&right)
    : fd(invalid_socket) {
    swap(right);
}
socket::socket(int af, int type, int protocol)
    : fd(invalid_socket) {
    open(af, type, protocol);
}
socket::~socket(void) {
    close();
}

socket &
socket::operator=(socket_type handle) {
    // Take ownership of `handle` (per the documented contract). If a different
    // descriptor was already held, close it first instead of silently dropping
    // `handle` — the previous guard leaked the incoming fd when *this was open
    // (e.g. re-accepting into an already-open socket, move-assign from
    // tcp::socket / udp::socket via release_handle()).
    if (this->fd != handle) {
        this->close();
        this->fd = handle;
#if defined(_WIN32)
        // New (externally created) handle: assume the OS default (blocking).
        this->_nonblocking = 0;
#endif
        // Same reasoning as the socket(socket_type) constructor: taking ownership
        // means taking responsibility for the SIGPIPE guard.
        suppress_sigpipe(this->fd);
    }
    return *this;
}
socket &
socket::operator=(socket &&right) {
    return swap(right);
}

socket &
socket::swap(socket &rhs) {
    std::swap(this->fd, rhs.fd);
    this->_peer_ip.swap(rhs._peer_ip);
#if defined(_WIN32)
    std::swap(this->_nonblocking, rhs._nonblocking);
#endif
    return *this;
}

bool
socket::open(int af, int type, int protocol) {
    if (invalid_socket == this->fd) {
        invalidate_peer_ip();
        this->fd = open_kept_here(af, type, protocol);
#if defined(_WIN32)
        // A freshly created socket is in blocking mode on Windows.
        this->_nonblocking = 0;
#endif
        suppress_sigpipe(this->fd);
    }
    return is_open();
}

bool
socket::reopen(int af, int type, int protocol) {
    this->close();
    return this->open(af, type, protocol);
}

#if defined(_WIN32) && !defined(_WINSTORE)
#if !defined(WP8)
namespace {
// The function @p which names, asked for through @p s unless the process has it; null when Windows does not give it, and the
// thread's last error says why.
template <typename Function>
[[nodiscard]] Function
given_by_winsock(std::atomic<Function> &kept, SOCKET const s, GUID which) noexcept {
    Function function = kept.load(std::memory_order_relaxed);
    if (function != nullptr) [[likely]]
        return function;
    DWORD written = 0;
    if (::WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &which, sizeof(which), &function, sizeof(function), &written, nullptr, nullptr) != 0)
        return nullptr;
    kept.store(function, std::memory_order_relaxed);
    return function;
}
} // namespace
#endif

bool
socket::open_ex(int af, int type, int protocol) {
#if !defined(WP8)
    if (invalid_socket == this->fd) {
        invalidate_peer_ip();
        SOCKET sock = open_kept_here(af, type, protocol);
        if (sock == INVALID_SOCKET) // the questions below would replace the error that says why (Huly QB-1331)
            return false;

        // One refused here is asked for again by the call that needs it, which says so.
        (void) given_by_winsock(__accept_ex, sock, WSAID_ACCEPTEX);
        (void) given_by_winsock(__connect_ex, sock, WSAID_CONNECTEX);
        (void) given_by_winsock(__get_accept_ex_sockaddrs, sock, WSAID_GETACCEPTEXSOCKADDRS);

        this->fd = sock;
    }
    return is_open();
#else
    return false;
#endif
}

#if !defined(WP8)
bool
socket::accept_ex(SOCKET sockfd_listened, SOCKET sockfd_prepared, PVOID lpOutputBuffer, DWORD dwReceiveDataLength, DWORD dwLocalAddressLength,
                  DWORD dwRemoteAddressLength, LPDWORD lpdwBytesReceived, LPOVERLAPPED lpOverlapped) {
    // The reader of the addresses this accept writes, while there is a socket to ask it through.
    (void) given_by_winsock(__get_accept_ex_sockaddrs, sockfd_listened, WSAID_GETACCEPTEXSOCKADDRS);
    const auto accept = given_by_winsock(__accept_ex, sockfd_listened, WSAID_ACCEPTEX);
    return accept != nullptr
           && accept(sockfd_listened, sockfd_prepared, lpOutputBuffer, dwReceiveDataLength, dwLocalAddressLength, dwRemoteAddressLength,
                     lpdwBytesReceived, lpOverlapped)
                  != FALSE;
}

bool
socket::connect_ex(SOCKET s, const struct sockaddr *name, int namelen, PVOID lpSendBuffer, DWORD dwSendDataLength, LPDWORD lpdwBytesSent,
                   LPOVERLAPPED lpOverlapped) {
    const auto connect = given_by_winsock(__connect_ex, s, WSAID_CONNECTEX);
    return connect != nullptr && connect(s, name, namelen, lpSendBuffer, dwSendDataLength, lpdwBytesSent, lpOverlapped) != FALSE;
}

void
socket::translate_sockaddrs(PVOID lpOutputBuffer, DWORD dwReceiveDataLength, DWORD dwLocalAddressLength, DWORD dwRemoteAddressLength,
                            sockaddr **LocalSockaddr, LPINT LocalSockaddrLength, sockaddr **RemoteSockaddr, LPINT RemoteSockaddrLength) {
    const auto read = __get_accept_ex_sockaddrs.load(std::memory_order_relaxed);
    if (read == nullptr) { // no accept_ex() and no open_ex() before: nothing qb accepted to read
        *LocalSockaddr = *RemoteSockaddr = nullptr;
        *LocalSockaddrLength = *RemoteSockaddrLength = 0;
        return;
    }
    read(lpOutputBuffer, dwReceiveDataLength, dwLocalAddressLength, dwRemoteAddressLength, LocalSockaddr, LocalSockaddrLength, RemoteSockaddr,
         RemoteSockaddrLength);
}
#endif

#endif

socket_type
socket::release_handle(void) {
    socket_type result = this->fd;
    this->fd           = invalid_socket;
    invalidate_peer_ip();
    return result;
}

int
socket::set_nonblocking(bool nonblocking) const {
    const int r = set_nonblocking(this->fd, nonblocking);
#if defined(_WIN32)
    // Track the mode we just set so test_nonblocking() can report it without an
    // (impossible on Winsock) kernel query.
    if (r == 0)
        _nonblocking = nonblocking ? 1 : 0;
#endif
    return r;
}
int
socket::set_nonblocking(socket_type s, bool nonblocking) {
#if defined(_WIN32)
    u_long argp = nonblocking;
    return ::QB_IOCTLSOCKET(s, FIONBIO, &argp);
#else
    // One call, FIONBIO, where fcntl() takes two (F_GETFL, F_SETFL), as libuv and nginx's ngx_nonblocking() set it:
    // the descriptor's O_NONBLOCK, which test_nonblocking() reads back. fcntl() for a descriptor that answers ENOTTY
    // (Huly QB-1284): none of the sockets that alone reach this function does; on macOS a kqueue, which does, refuses
    // F_SETFL alike (measured).
    int on = nonblocking ? 1 : 0;
    if (::ioctl(s, FIONBIO, &on) == 0)
        return 0;
    if (errno != ENOTTY)
        return -1;
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return ::fcntl(s, F_SETFL, nonblocking ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK));
#endif
}

int
socket::test_nonblocking() const {
#if defined(_WIN32)
    // Winsock has no FIONBIO getter (see below): the mode this object's own calls set, -1 once closed.
    return this->fd == invalid_socket ? -1 : _nonblocking;
#else
    return socket::test_nonblocking(this->fd);
#endif
}
int
socket::test_nonblocking(socket_type s) {
#if defined(_WIN32)
    // Winsock cannot be asked a descriptor's mode (Huly QB-1003). The zero-length recv() this
    // probed with BLOCKED on a blocking socket with nothing to read, answered 0 in both modes
    // when data was pending, and read WSAEWOULDBLOCK -- the one unambiguous answer,
    // non-blocking -- as "blocking". The mode of a raw descriptor is unknown here: -1.
    (void) s;
    return -1;
#else
    // 1 or 0 as documented, not the raw flag bit (2048 on Linux); a failed fcntl() is not a
    // mode -- `-1 & O_NONBLOCK` read as non-blocking (Huly QB-1003).
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0)
        return -1;
    return (flags & O_NONBLOCK) ? 1 : 0;
#endif
}

int
socket::bind(const char *addr, unsigned short port) const {
    return this->bind(endpoint(addr, port));
}
int
socket::bind(const endpoint &ep) const {
    if (ep.path_too_long()) [[unlikely]]
        return refuse_long_path();
    return ::bind(this->fd, &ep.sa_, ep.len());
}
int
socket::bind_any(bool ipv6) const {
    return this->bind(endpoint(!ipv6 ? "0.0.0.0" : "::", 0));
}

int
socket::listen(int backlog) const {
    return ::listen(this->fd, backlog);
}

socket
socket::accept() const {
    // The raw descriptor is adopted by socket(socket_type), which applies the
    // SIGPIPE guard — the same one accept_n() applies to its out-parameter.
    return accept_kept_here(this->fd);
}
int
socket::accept_n(socket_type &new_sock) const {
    for (;;) {
        // Accept the waiting connection.
        new_sock = accept_kept_here(this->fd);

        // Check if operation succeeded.
        if (new_sock != invalid_socket) {
            socket::set_nonblocking(new_sock, true);
            // Accepted sockets are created by ::accept, not open().
            suppress_sigpipe(new_sock);
            return 0;
        }

        auto error = get_last_errno();
        // Retry operation if interrupted by signal.
        if (error == EINTR)
            continue;

        /* Operation failed.
         ** The error maybe EWOULDBLOCK, EAGAIN, ECONNABORTED, EPROTO,
         ** Simply Fall through to retry operation.
         */
        return error;
    }
}

int
socket::connect(const char *addr, u_short port) {
    return connect(endpoint(addr, port));
}
int
socket::connect(const endpoint &ep) {
    invalidate_peer_ip();
    return never_itself(*this, socket::connect(fd, ep), ep);
}
int
socket::connect(socket_type s, const char *addr, u_short port) {
    endpoint peer(addr, port);

    return socket::connect(s, peer);
}
int
socket::connect(socket_type s, const endpoint &ep) {
    if (ep.path_too_long()) [[unlikely]]
        return refuse_long_path();
    return ::connect(s, &ep.sa_, ep.len());
}

int
socket::connect_n(const char *addr, u_short port, const qb::duration &wtimeout) {
    return connect_n(ip::endpoint(addr, port), wtimeout);
}
// Windows cannot be asked a socket's FIONBIO mode, so test_nonblocking() answers from _nonblocking. The static
// helpers below switch the mode on the raw descriptor, out of reach of that cache: every MEMBER that forwards to
// one records the mode the helper leaves behind (Huly QB-318) -- before, test_nonblocking() kept answering the
// mode set_nonblocking() last set, and udp::socket's restore paths trusted it. The one path that leaves the mode
// untouched is a failed first ioctl, which happens only to a descriptor that is not an open socket.
int
socket::connect_n(const endpoint &ep, const qb::duration &wtimeout) {
    invalidate_peer_ip();
    const int r = this->connect_n(this->fd, ep, wtimeout);
#if defined(_WIN32)
    _nonblocking = 0; // the timed connect leaves the socket blocking, connected or not
#endif
    return never_itself(*this, r, ep);
}
int
socket::connect_n(socket_type s, const endpoint &ep, const qb::duration &wtimeout) {
    if (set_nonblocking(s, true) != 0)
        return -1;

    const int n = socket::connect(s, ep);
    if (n == 0) {
        if (set_nonblocking(s, false) != 0)
            return -1;
        return 0;
    }

    const int connect_errno = socket::get_last_errno();
    if (!connect_in_progress(connect_errno)) {
        // set_nonblocking() issues an QB_IOCTLSOCKET() on Windows, which resets
        // WSAGetLastError() to 0 — wiping the connect error before the caller can
        // read it. Restore it so callers still see the real reason, in particular
        // EISCONN when re-connecting an already-connected socket for a synchronous
        // TLS upgrade (the SSL layer keys off EISCONN to skip the redundant TCP
        // connect and proceed to the handshake). POSIX fcntl() leaves errno intact;
        // this makes Windows behave identically.
        set_nonblocking(s, false);
        socket::set_last_errno(connect_errno);
        return -1;
    }

    auto remaining = qb::duration(std::max<qb::duration::rep>(wtimeout.count(), 0));

    const int sel = wait_ready(s, readiness::connected, remaining);
    if (sel <= 0) {
        // The deadline (ETIMEDOUT), or the wait's own failure: kept across set_nonblocking(), which clears the last error
        // on Windows -- a timed connect whose deadline elapsed told 0 there (Huly QB-1284).
        const int wait_errno = sel == 0 ? ETIMEDOUT : socket::get_last_errno();
        set_nonblocking(s, false);
        socket::set_last_errno(wait_errno);
        return -1;
    }

    int       so_error = 0;
    socklen_t len      = static_cast<socklen_t>(sizeof(so_error));
    if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&so_error), &len) != 0) {
        const int getsockopt_errno = socket::get_last_errno(); // kept across set_nonblocking(), as above
        set_nonblocking(s, false);
        socket::set_last_errno(getsockopt_errno);
        return -1;
    }
    if (so_error != 0) {
        set_nonblocking(s, false);
        socket::set_last_errno(so_error); // after set_nonblocking: it clears WSAGetLastError() on Windows
        return -1;
    }

    if (set_nonblocking(s, false) != 0)
        return -1;
    return 0;
}

int
socket::connect_n(const endpoint &ep) {
    invalidate_peer_ip();
    const int r = socket::connect_n(this->fd, ep);
#if defined(_WIN32)
    _nonblocking = 1; // the untimed connect leaves the socket non-blocking (its connect is in progress)
#endif
    return never_itself(*this, r, ep);
}
int
socket::connect_n(socket_type s, const endpoint &ep) {
    if (set_nonblocking(s, true) != 0)
        return -1;
    return socket::connect(s, ep);
}

bool
socket::refuse_self_connection(socket_type s, unsigned short port) {
#if defined(_WIN32)
    const int found = get_last_errno(); // a question that fails leaves its own, and Winsock clears it for one that succeeds
    if (reached_itself(s, port)) [[unlikely]]
        return true;
    set_last_errno(found);
#else
    int      &last  = errno; // a question that fails leaves its own; the thread's address for it, asked once
    const int found = last;
    if (reached_itself(s, port)) [[unlikely]]
        return true;
    last = found;
#endif
    return false;
}

int
socket::disconnect() const {
    invalidate_peer_ip();
    return socket::disconnect(this->fd);
}
int
socket::disconnect(socket_type s) {
    sockaddr addr_unspec;
    std::memset(&addr_unspec, 0, sizeof(addr_unspec));
    addr_unspec.sa_family = AF_UNSPEC;
    return ::connect(s, &addr_unspec, sizeof(addr_unspec));
}

int
socket::send_n(const void *buf, int len, const qb::duration &wtimeout, int flags) {
    const int r = this->send_n(this->fd, buf, len, wtimeout, flags);
#if defined(_WIN32)
    _nonblocking = 0; // the timed send leaves the socket blocking
#endif
    return r;
}
int
socket::send_n(socket_type s, const void *buf, int len, qb::duration wtimeout, int flags) {
    int bytes_transferred = 0;
    int n;
    int error = 0;

    if (socket::set_nonblocking(s, true) != 0)
        return -1;

    for (; bytes_transferred < len;) {
        n = socket::send(s, (const char *) buf + bytes_transferred, len - bytes_transferred, flags);
        if (n > 0) {
            bytes_transferred += n;
            continue;
        }

        error = socket::get_last_errno();
        if (n == -1 && socket::not_send_error(error)) {
            // The bound limits the waits: a thread held past it in one -- not scheduled, its process stopped, in a signal
            // handler -- looks again, and writes what there is room for.
            if (wtimeout.count() > 0) {
                const auto start = std::chrono::steady_clock::now();
                int const  rtn   = handle_write_ready(s, wtimeout);
                wtimeout -= std::chrono::duration_cast<qb::duration>(std::chrono::steady_clock::now() - start);

                if (rtn != -1)
                    continue; // whatever the time
                error = socket::get_last_errno();
            } else
                error = ETIMEDOUT;
        }

        socket::set_nonblocking(s, false);
        socket::set_last_errno(error); // after set_nonblocking(), which clears it on Windows
        return bytes_transferred;
    }

    socket::set_nonblocking(s, false);
    return bytes_transferred;
}

int
socket::recv_n(void *buf, int len, const qb::duration &wtimeout, int flags) const {
    const int r = this->recv_n(this->fd, buf, len, wtimeout, flags);
#if defined(_WIN32)
    _nonblocking = 0; // the timed receive leaves the socket blocking
#endif
    return r;
}
int
socket::recv_n(socket_type s, void *buf, int len, qb::duration wtimeout, int flags) {
    int bytes_transferred = 0;
    int n;
    int error = 0;

    if (socket::set_nonblocking(s, true) != 0)
        return -1;

    for (; bytes_transferred < len;) {
        n = socket::recv(s, static_cast<char *>(buf) + bytes_transferred, len - bytes_transferred, flags);
        if (n > 0) {
            bytes_transferred += n;
            continue;
        }

        error = n == 0 ? 0 : socket::get_last_errno(); // the peer's end is no error: a wait before it left its EAGAIN there
        if (n == -1 && socket::not_recv_error(error)) {
            if (wtimeout.count() > 0) {
                const auto start = std::chrono::steady_clock::now();
                int const  rtn   = handle_read_ready(s, wtimeout);
                wtimeout -= std::chrono::duration_cast<qb::duration>(std::chrono::steady_clock::now() - start);

                if (rtn != -1)
                    continue; // whatever the time, as in send_n()
                error = socket::get_last_errno();
            } else
                error = ETIMEDOUT;
        }

        socket::set_nonblocking(s, false);
        socket::set_last_errno(error); // after set_nonblocking(), as above
        return bytes_transferred;
    }

    socket::set_nonblocking(s, false);
    return bytes_transferred;
}

int
socket::send(const void *buf, int len, int flags) const {
    return send_native(buf, len, flags);
}
int
socket::send(socket_type s, const void *buf, int len, int flags) {
    return static_cast<int>(::send(s, (const char *) buf, len, flags));
}

int
socket::recv(void *buf, int len, int flags) const {
    return static_cast<int>(this->recv(this->fd, buf, len, flags));
}
int
socket::recv(socket_type s, void *buf, int len, int flags) {
    return static_cast<int>(::recv(s, (char *) buf, len, flags));
}

int
socket::sendto(const void *buf, int len, const endpoint &to, int flags) const {
    // An empty `to` names no address -- a connected socket's peer, if any. Passed as the address it is not, it was refused
    // on a connected IP socket too (Huly QB-1284): EINVAL on Linux and on macOS, measured (XNU's getsockaddr refuses an
    // address length under 2). A path that did not fit is no such `to`: the peer is another socket than the one asked for.
    const sockaddr *address = &to.sa_;
    if (!to.len()) [[unlikely]] {
        if (to.path_too_long())
            return refuse_long_path();
        address = nullptr;
    }
    return static_cast<int>(::sendto(this->fd, (const char *) buf, len, flags, address, to.len()));
}

int
socket::recvfrom(void *buf, int len, endpoint &from, int flags) const {
    socklen_t addrlen{sizeof(from)};
    int       n = static_cast<int>(::recvfrom(this->fd, (char *) buf, len, flags, &from.sa_, &addrlen));
    // The length of an address an endpoint holds: what a datagram brings, but for the cases below.
    static_assert(sizeof(endpoint) > static_cast<std::size_t>(kLongestHeldAddress));
    if (addrlen > 0 && addrlen <= kLongestHeldAddress) [[likely]] {
        from.len(addrlen);
        return n;
    }
    // The sender's length when the call reported one -- a datagram, or a failure that names its sender (WSAEMSGSIZE on
    // Windows). A failure that names none -- a read that would block among them -- leaves `addrlen` at sizeof(from), which
    // no address has: set all the same, it made the endpoint's hash and equality read past its address (Huly QB-1284).
#if defined(_WIN32)
    // Winsock leaves it there for a read that succeeds too, on a connection-oriented socket, whose `from` it ignores:
    // no sender is reported, and none is looked for -- the rule below would take that length for an address no endpoint
    // holds, and fail a read that took its octets.
    if (addrlen == static_cast<socklen_t>(sizeof(from)))
        return n;
#else
    // A datagram always reports its sender's length, were it sizeof(from): XNU's 108 octets are an AF_UNIX path past
    // sun_path, which the rule below does not hold.
    if (n < 0 && addrlen == static_cast<socklen_t>(sizeof(from)))
        return n;
#endif
    const socklen_t held = held_address_length(from, addrlen);
    if (held == kAddressNotHeld) [[unlikely]] {
        // A sender no endpoint holds. This call took its datagram off the socket -- unless it only
        // peeked --, and a datagram is never delivered under an address that is not its sender's: the endpoint is
        // emptied and the call answers a failure, ENAMETOOLONG -- that datagram's, not the socket's (`transport::udp`
        // drops it and reads on). A failure that named such a sender keeps its own error.
        from.zeroset();
        if (n >= 0) {
            socket::set_last_errno(ENAMETOOLONG);
            n = -1;
        }
        return n;
    }
    if (held == 0) [[unlikely]] {
        // No address reported -- an AF_UNIX sender bound to nothing, on Linux --: the kernel wrote none, and the endpoint
        // is emptied, never left holding the previous sender's family and path under a length of 0.
        from.zeroset();
        return n;
    }
    from.len(held);
    return n;
}

int
socket::handle_write_ready(const qb::duration &wtimeout) const {
    return handle_write_ready(this->fd, wtimeout);
}
int
socket::handle_write_ready(socket_type s, const qb::duration &wtimeout) {
    return wait_ready(s, readiness::write, wtimeout);
}

int
socket::handle_read_ready(const qb::duration &wtimeout) const {
    return handle_read_ready(this->fd, wtimeout);
}
int
socket::handle_read_ready(socket_type s, const qb::duration &wtimeout) {
    return wait_ready(s, readiness::read, wtimeout);
}

int
socket::select(socket_type s, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, qb::duration wtimeout) {
    int n = 0;

#if !defined(_WIN32)
    // On POSIX an `fd_set` is a fixed FD_SETSIZE-bit stack bitmap, so `FD_SET(s)`
    // with `s >= FD_SETSIZE` (a server easily holds > 1024 fds) is an
    // out-of-bounds stack write (CWE-787). Fail loudly instead of corrupting the
    // stack: the caller's sets cannot hold the answer. The timed calls wait for such
    // a descriptor with poll() (wait_ready()). (Windows' `fd_set` is a count+array of
    // sockets, unaffected by the fd value.)
    if (s < 0 || s >= FD_SETSIZE) {
        socket::set_last_errno(EINVAL);
        return -1;
    }
#endif

    // Below zero and past the longest, seen in one comparison.
    constexpr qb::duration longest = kLongestSelect;
    if (static_cast<std::uint64_t>(wtimeout.count()) > static_cast<std::uint64_t>(longest.count())) [[unlikely]]
        return select_for_any_time(s, readfds, writefds, exceptfds, wtimeout);

    for (;;) {
        reregister_descriptor(s, readfds);
        reregister_descriptor(s, writefds);
        reregister_descriptor(s, exceptfds);

        // Convert at the syscall boundary: timeval needs whole seconds + the
        // sub-second remainder expressed in microseconds.
        const auto us       = static_cast<std::uint64_t>(wtimeout.count()) / 1000; // not below zero here
        timeval    waitd_tv = {
            static_cast<decltype(timeval::tv_sec)>(us / std::micro::den), // 32 bits on Windows: they hold kLongestSelect
            static_cast<decltype(timeval::tv_usec)>(us % std::micro::den)
        };
        const auto start = std::chrono::steady_clock::now();
#if defined(_WIN32)
        n = ::select(0, readfds, writefds, exceptfds, &waitd_tv);
        if (n > 0) // ready: nobody asks for the time left, and the clock is not read for it
            break;
#else
        n = ::select(s + 1, readfds, writefds, exceptfds, &waitd_tv);
#endif
        wtimeout -= std::chrono::duration_cast<qb::duration>(std::chrono::steady_clock::now() - start);

        if (n < 0 && socket::get_last_errno() == EINTR) {
            if (wtimeout.count() > 0)
                continue;
            n = 0;
        }
#if defined(_WIN32)
        // Windows counts a wait from its last timer tick and ends it up to one tick before its time: one of 2 ms came
        // back after 1.03 ms (Huly QB-1284). What is left is waited for, as after a signal: the timeout is told once the
        // time asked for has passed on the clock it is measured on. Less than a microsecond left is a wait of nothing,
        // asked again until the clock has passed it. Elsewhere the system's answer is the end of the wait, as it was.
        if (n == 0 && wtimeout.count() > 0)
            continue;
#endif

        if (n == 0)
            socket::set_last_errno(ETIMEDOUT);
        break;
    }

    return n;
}

void
socket::reregister_descriptor(socket_type s, fd_set *fds) {
    if (fds) {
        FD_ZERO(fds);
        FD_SET(s, fds);
    }
}

endpoint
socket::local_endpoint(void) const {
    return local_endpoint(this->fd);
}
endpoint
socket::local_endpoint(socket_type fd) {
    endpoint  ep;
    socklen_t socklen = sizeof(ep);
    if (::getsockname(fd, &ep.sa_, &socklen) != 0)
        return {};
    const socklen_t held = held_address_length(ep, socklen);
    if (held == kAddressNotHeld) [[unlikely]] {
        socket::set_last_errno(ENAMETOOLONG); // an address no endpoint holds: none is answered, as for a failure
        return {};
    }
    ep.len(held);
    return ep;
}

endpoint
socket::peer_endpoint(void) const {
    return peer_endpoint(this->fd);
}
endpoint
socket::peer_endpoint(socket_type fd) {
    endpoint  ep;
    socklen_t socklen = sizeof(ep);
    if (::getpeername(fd, &ep.sa_, &socklen) != 0)
        return {};
    const socklen_t held = held_address_length(ep, socklen);
    if (held == kAddressNotHeld) [[unlikely]] {
        socket::set_last_errno(ENAMETOOLONG); // an address no endpoint holds: none is answered, as for a failure
        return {};
    }
    ep.len(held);
    return ep;
}

std::string
socket::peer_ip() const {
    if (!_peer_ip) {
        const auto peer = peer_endpoint();
        if (!peer)
            return {};
        peer_ip_cache cached;
        const auto    text = peer.inaddr_to_string(cached.text, [](const in_addr *) { return true; }, [](const in6_addr *) { return true; });
        if (!text)
            return {};
        cached.length = std::strlen(text);
        _peer_ip      = std::make_unique<peer_ip_cache>(cached);
    }
    return std::string(_peer_ip->text, _peer_ip->length);
}

void
socket::invalidate_peer_ip() const noexcept {
    _peer_ip.reset();
}

int
socket::set_keepalive(int flag, int idle, int interval, int probes) {
    return set_keepalive(this->fd, flag, idle, interval, probes);
}
int
socket::set_keepalive(socket_type s, int flag, int idle, int interval, int probes) {
#if defined(_WIN32) && !defined(WP8) && !defined(_WINSTORE)
    tcp_keepalive buffer_in;
    buffer_in.onoff             = flag;
    buffer_in.keepalivetime     = idle * 1000;
    buffer_in.keepaliveinterval = interval * 1000;

    return WSAIoctl(s, SIO_KEEPALIVE_VALS, &buffer_in, sizeof(buffer_in), nullptr, 0, (DWORD *) &probes, nullptr, nullptr);
#else
    int n = set_optval(s, SOL_SOCKET, SO_KEEPALIVE, flag);
    n += set_optval(s, IPPROTO_TCP, TCP_KEEPIDLE, idle);
    n += set_optval(s, IPPROTO_TCP, TCP_KEEPINTVL, interval);
    n += set_optval(s, IPPROTO_TCP, TCP_KEEPCNT, probes);
    return n;
#endif
}

void
socket::reuse_address(bool reuse) {
    // All operating systems have 'SO_REUSEADDR'. SO_REUSEPORT is reuse_port()'s: sharing a port is asked for by name.
    this->set_optval(SOL_SOCKET, SO_REUSEADDR, reuse ? 1 : 0);
}

bool
socket::reuse_port(bool reuse) {
#if defined(SO_REUSEPORT) && !defined(_WIN32) // linux, android, macos, ios, the BSDs
    return this->set_optval(SOL_SOCKET, SO_REUSEPORT, reuse ? 1 : 0) == 0;
#else
    (void) reuse;
    set_last_errno(ENOPROTOOPT);
    return false;
#endif
}

void
socket::exclusive_address(bool exclusive) {
#if defined(SO_EXCLUSIVEADDRUSE)
    this->set_optval(SOL_SOCKET, SO_EXCLUSIVEADDRUSE, exclusive ? 1 : 0);
#elif defined(SO_EXCLBIND)
    this->set_optval(SOL_SOCKET, SO_EXCLBIND, exclusive ? 1 : 0);
#else
    (void) exclusive;
#endif
}

socket::
operator socket_type(void) const {
    return this->fd;
}

int
socket::shutdown(int how) const {
    if (!is_open())
        return -1;
#if defined(__APPLE__)
    // XNU shuts the receiving side first, and refuses SHUT_RDWR with ENOTCONN when it is shut already -- once the
    // peer's FIN has arrived, read or not -- without shutting the sending side: no FIN leaves, and a peer that waits
    // for one waits until the descriptor is closed (measured on macOS 26, Huly QB-1270). Linux and Windows send it.
    // The sending side alone then; XNU's own call stays the call wherever it is taken. A fallback that succeeds leaves
    // the thread's error as it found it: the call it replaced is no error of this one.
    if (how == SHUT_RDWR) {
        const int before = errno;
        if (::shutdown(this->fd, SHUT_RDWR) == 0)
            return 0;
        if (::shutdown(this->fd, SHUT_WR) != 0)
            return -1;
        errno = before;
        return 0;
    }
#endif
    return ::shutdown(this->fd, how);
}

void
socket::close(int shut_how) {
    invalidate_peer_ip();
    if (is_open()) {
        if (shut_how >= 0)
            ::shutdown(this->fd, shut_how);
        ::QB_CLOSESOCKET(this->fd);
        this->fd = invalid_socket;
    }
}

unsigned int
socket::tcp_rtt() const {
    return socket::tcp_rtt(this->fd);
}
unsigned int
socket::tcp_rtt(socket_type s) {
#if defined(_WIN32)
#if defined(NTDDI_WIN10_RS2) && NTDDI_VERSION >= NTDDI_WIN10_RS2
    TCP_INFO_v0 info;
    DWORD       tcpi_ver = 0, bytes_transferred = 0;
    int         status = WSAIoctl(s, SIO_TCP_INFO,
                                  (LPVOID) &tcpi_ver,           // lpvInBuffer pointer to a DWORD, version of tcp info
                                  (DWORD) sizeof(tcpi_ver),     // size, in bytes, of the input buffer
                                  (LPVOID) &info,               // pointer to a TCP_INFO_v0 structure
                                  (DWORD) sizeof(info),         // size of the output buffer
                                  (LPDWORD) &bytes_transferred, // number of bytes returned
                                  (LPWSAOVERLAPPED) nullptr,    // OVERLAPPED structure
                                  (LPWSAOVERLAPPED_COMPLETION_ROUTINE) nullptr);
    /*
    info.RttUs: The current estimated round-trip time for the connection, in
    microseconds. info.MinRttUs: The minimum sampled round trip time, in microseconds.
    */
    if (status == 0)
        return info.RttUs;
#endif
#elif defined(__linux__)
    struct tcp_info info;
    // int length = sizeof(struct tcp_info);
    if (0 == socket::get_optval(s, IPPROTO_TCP, TCP_INFO, info))
        return info.tcpi_rtt;
#elif defined(__APPLE__)
    struct tcp_connection_info info;
    /*
    info.tcpi_srtt: average RTT in ms
    info.tcpi_rttcur: most recent RTT in ms
    */
    if (0 == socket::get_optval(s, IPPROTO_TCP, TCP_CONNECTION_INFO, info))
        return info.tcpi_srtt * std::milli::den;
#endif
    return 0;
}

int
socket::init_ws32_lib(void) {
#if defined(_WIN32)
    return winsock_refused();
#else
    return 0;
#endif
}

int
socket::get_last_errno(void) {
#if defined(_WIN32)
    return ::WSAGetLastError();
#else
    return errno;
#endif
}
void
socket::set_last_errno(int error) {
#if defined(_WIN32)
    ::WSASetLastError(error);
#else
    errno = error;
#endif
}

bool
socket::not_send_error(int error) {
    return (error == EWOULDBLOCK || error == EAGAIN || error == EINTR ||
#ifdef _WIN32
            // WSAGetLastError() reports WSAEINTR (10004), not the CRT EINTR (4).
            error == WSAEINTR ||
#endif
            error == ENOBUFS);
}
bool
socket::not_recv_error(int error) {
    return (error == EWOULDBLOCK || error == EAGAIN || error == EINTR
#ifdef _WIN32
            || error == WSAEINTR
#endif
    );
}

const char *
socket::strerror(int error) {
#if defined(_MSC_VER) && !defined(_WINSTORE)
    // thread_local (not static): each VirtualCore thread gets its own buffer so
    // concurrent error formatting on different cores cannot race on a shared
    // buffer. Valid until the next strerror() call on the same thread.
    thread_local char error_msg[256];
    ZeroMemory(error_msg, sizeof(error_msg));
    ::FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS
                         | FORMAT_MESSAGE_MAX_WIDTH_MASK /* remove line-end charactors \r\n */,
                     NULL, error, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), // english language
                     error_msg, sizeof(error_msg), NULL);

    return error_msg;
#else
    return std::strerror(error);
#endif
}

const char *
socket::gai_strerror(int error) {
#if defined(_WIN32)
    return socket::strerror(error);
#else
    return ::gai_strerror(error);
#endif
}
} // namespace inet
} // namespace qb::io

namespace qb::detail {
bool
unix_address(const std::filesystem::path &path, qb::io::endpoint &at) noexcept {
#if defined(_WIN32)
    std::string octets;
    if (const std::errc refused = path_octets(path, path_reader::unix_socket, octets); refused != std::errc{}) {
        qb::io::socket::set_last_errno(refused == std::errc::not_enough_memory ? WSA_NOT_ENOUGH_MEMORY : WSAEINVAL);
        return false;
    }
    at.as_un(octets.c_str());
#else
    at.as_un(path.c_str()); // its own octets: no copy, nothing to refuse
#endif
    return true;
}

int
no_memory_for_a_name() noexcept {
    qb::io::socket::set_last_errno(qb::io::socket_error_no_memory);
    return -1;
}
} // namespace qb::detail

// initialize win32 socket library
#ifdef _WIN32
#include <timeapi.h> // timeBeginPeriod / timeEndPeriod (1ms timer resolution)
#pragma comment(lib, "winmm.lib")
namespace {
// processthreadsapi.h's PROCESS_POWER_THROTTLING_STATE, its ProcessPowerThrottling class (4 in PROCESS_INFORMATION_CLASS),
// PROCESS_POWER_THROTTLING_CURRENT_VERSION and PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, spelled here: an SDK
// that has none of them builds the same request (the values are the system's ABI; the SDK's, where it has them, are
// checked against these below).
struct power_throttling_state {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
};
constexpr int   process_power_throttling      = 4;
constexpr ULONG power_throttling_version      = 1;
constexpr ULONG power_throttling_ignore_timer = 0x4;
using process_information_t                   = BOOL(WINAPI *)(HANDLE, int, LPVOID, DWORD);
#ifdef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
static_assert(sizeof(power_throttling_state) == sizeof(PROCESS_POWER_THROTTLING_STATE)
                  && process_power_throttling == static_cast<int>(ProcessPowerThrottling)
                  && power_throttling_version == PROCESS_POWER_THROTTLING_CURRENT_VERSION
                  && power_throttling_ignore_timer == PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
              "the power-throttling names spelled here differ from the SDK's");
#endif

// Windows 11 honours a timer-resolution request only for a process the user can see: one that is fully occluded,
// minimized or otherwise invisible -- a process with no window, a headless server, a CI job, a console process behind
// another window -- is not guaranteed a resolution finer than the system's default, 15.625 ms, unless it opts out of
// that power throttling. Measured on Windows 11 24H2 (10.0.26100), from about 3 s into such a process's life: Sleep(1)
// 15.9 ms and a 1 ms timer of the loop 16.0 ms, where they took 2 ms before (Huly QB-1283). The opt-out is the
// timer-resolution bit alone, set in the control mask and cleared in the state mask -- the request below is honoured --
// in the process's state as read first: a call REPLACES the whole state (a mechanism left out of its control mask goes
// back to the system), so the execution-speed throttling (EcoQoS) stays as it was -- the system's, or what a launcher
// set on this process before it started. A state whose control mask holds the bit already was decided explicitly -- by
// a launcher that set it on this process before it ran (the bit in both masks: its timer requests ignored on purpose)
// -- and is kept: nothing is written. A process does not start with the state of the process that created it (measured
// on 10.0.26100: a child of a process that opted out reads control 0 / state 0, suspended and once running): a qb
// process's children hold the opt-out only if they make it. Where GetProcessInformation does not answer the class
// (Windows 11 before 22H2), the bit is written alone, and a launcher's choice -- its EcoQoS included -- is dropped. A
// Windows that does not know the bit (before Windows 11, which honoured the request anyway) refuses the call: its
// failure is ignored. Both functions are resolved at run time, as ev_win32.c resolves
// GetSystemTimePreciseAsFileTime, so the library still loads where kernel32 lacks them. A process-wide policy kept for
// the process's life: ~windows_process ends the period, not the opt-out. A program that writes its own power throttling after
// qb-io's static initialisation replaces this one unless its control mask carries the bit.
void
opt_out_of_timer_resolution_throttling() noexcept {
    HMODULE const kernel32 = ::GetModuleHandleW(L"kernel32.dll");
    if (kernel32 == nullptr)
        return;
    auto const resolve = [kernel32](char const *name) {
        return reinterpret_cast<process_information_t>(reinterpret_cast<void (*)()>(::GetProcAddress(kernel32, name)));
    };
    auto const set = resolve("SetProcessInformation");
    if (set == nullptr)
        return;
    auto const             get   = resolve("GetProcessInformation");
    power_throttling_state state = {power_throttling_version, 0, 0};
    if (get == nullptr || !get(::GetCurrentProcess(), process_power_throttling, &state, sizeof(state)))
        state = {power_throttling_version, 0, 0}; // not answered: the bit alone, as before
    else if ((state.ControlMask & power_throttling_ignore_timer) != 0)
        return; // the timer's throttling decided already, explicitly: kept as it is
    state.Version = power_throttling_version;
    state.ControlMask |= power_throttling_ignore_timer;
    state.StateMask &= ~power_throttling_ignore_timer;
    (void) set(::GetCurrentProcess(), process_power_throttling, &state, sizeof(state));
}

// What qb-io asks of the process as it is initialized, in a program that opens no socket too.
struct windows_process {
    windows_process() noexcept {
        // qb's own calls start Winsock when they come first; a program that calls it by itself finds it started from main()
        // on, as it always did. Refused here, it is refused again to the first call that needs it, which says so.
        (void) qb::io::socket::init_ws32_lib();
        // Raise the system timer resolution to 1ms. By default Windows quantizes
        // timers, Sleep() and the wait timeouts used by the event loop (select /
        // GetQueuedCompletionStatusEx) to ~15.6ms. That coarse granularity rounds
        // every short ev_timer / async sleep up to the next ~15.6ms tick, which
        // both slows the whole async stack down and makes sub-15ms timing
        // (coroutine sleeps, timeouts) wildly imprecise versus Linux/macOS. 1ms
        // matches the behaviour the rest of the framework assumes -- and on
        // Windows 11 only once the process opted out of the throttling above.
        opt_out_of_timer_resolution_throttling();
        timeBeginPeriod(1);
    }
    ~windows_process() {
        timeEndPeriod(1); // and Winsock stays started: start_winsock() says why
    }
};

windows_process this_windows_process;
} // namespace
#endif

#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#endif
