/**
 * @file qb/io/tcp/socket.cpp
 * @brief Implementation of TCP socket functionality
 *
 * This file contains the implementation of TCP socket operations in the QB framework,
 * including connection establishment, reading, writing, and socket state management.
 * It provides reliable stream-based communication with support for both IPv4 and IPv6.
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

#include <algorithm>
#include <chrono>
#include <limits>
#include <qb/io/async/lingering_close.h> /* async::detail::out_of_descriptors, release_closing_sockets */
#include <qb/io/tcp/socket.h>
#include <qb/utility/branch_hints.h> // QB_NOINLINE, QB_COLD

namespace qb::io::tcp {

namespace {
// An open socket takes `ep` unless its family is KNOWN and different. getsockname() of a socket that is open but
// not yet bound fails on Windows (WSAEINVAL), so its family reads AF_UNSPEC: that is no mismatch, and taking it
// for one made the synchronous bind() / connect() refuse an initialised socket (Huly QB-310) -- n_connect()'s rule,
// now the one rule of the four. A genuine incompatibility is still reported, by the call itself. A refusal sets
// EAFNOSUPPORT, as `connect(uri)` does for a family it does not connect: its getsockname() succeeded, and the -1 told
// whatever the thread held -- 0, another connection's reset, a would-block on which the connector watched a socket no
// connect was made on until its deadline (Huly QB-1284).
bool
tcp_open_family_refuses(socket const &self, qb::io::endpoint const &ep) noexcept {
    const int local_af = self.local_endpoint().af();
    if (local_af == AF_UNSPEC || local_af == ep.af())
        return false;
    io::socket::set_last_errno(ep.path_too_long() ? socket_error_name_too_long : EAFNOSUPPORT);
    return true;
}

// No descriptor left for `self`. The sockets this thread's loop is closing after their peer hold some, as a courtesy to
// those peers: they are closed at once, oldest first, and the socket is asked for again -- the loop's cap must never cost
// the process a descriptor it needs (Huly QB-1270). Out of line: in line, every init() kept a frame for it.
[[nodiscard]] QB_NOINLINE QB_COLD bool
opened_in_a_closing_sockets_place(io::socket &self, int af) noexcept {
    return async::detail::out_of_descriptors(io::socket::get_last_errno()) && async::detail::release_closing_sockets() != 0
           && self.open(af, SOCK_STREAM, 0);
}
} // namespace

socket::socket(io::socket &&sock) noexcept
    : io::socket(std::move(sock)) {}

socket &
socket::operator=(io::socket &&sock) noexcept {
    if (static_cast<io::socket *>(this) == &sock)
        return *this;
    close();
    static_cast<io::socket &>(*this) = std::move(sock);
    return *this;
}

int
socket::init(int af) noexcept {
    if (!io::socket::open(af, SOCK_STREAM, 0) && !opened_in_a_closing_sockets_place(*this, af)) [[unlikely]]
        return -1;
    if (af != AF_UNIX) // a Unix socket has no TCP option: refused on every system
        set_optval<int>(IPPROTO_TCP, TCP_NODELAY, 1);
    return 0;
}

int
socket::bind(qb::io::endpoint const &ep) noexcept {
    if (is_open()) {
        if (tcp_open_family_refuses(*this, ep))
            return -1;
    } else if (init(ep.af()))
        return -1;

    return qb::io::socket::bind(ep);
}

int
socket::bind(io::uri const &u) noexcept try {
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            return bind(io::endpoint().as_in(std::string(u.host()).c_str(), u.u_port()));
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return bind(io::endpoint().as_un(path.c_str()));
    }
    return -1;
} catch (...) {
    return qb::detail::no_memory_for_a_name();
}

std::vector<qb::io::endpoint>
resolve_endpoints(int const af, std::string const &host, uint16_t const port) {
    std::error_code ignored;
    return resolve_endpoints(af, host, port, ignored);
}

std::vector<qb::io::endpoint>
resolve_endpoints(int const af, std::string const &host, uint16_t const port, std::error_code &ec) {
    std::vector<qb::io::endpoint> endpoints;
    const int                     answer = qb::io::socket::resolve_i(
        [&](const auto &ep) {
            if (ep.af() == af)
                endpoints.push_back(ep);
            return false; // every address of the family, in the resolver's order
        },
        host.c_str(), port, af, SOCK_STREAM);
    ec.clear();
    if (!endpoints.empty())
        return endpoints;
#ifdef _WIN32
    ec = std::error_code(answer != 0 ? answer : EADDRNOTAVAIL, std::system_category()); // the answer is a system code there
#else
    if (answer == EAI_SYSTEM)
        ec = std::error_code(errno, std::system_category());
    else if (answer != 0)
        ec = std::error_code(answer, qb::io::resolver_category());
    else
        ec = std::error_code(EADDRNOTAVAIL, std::system_category()); // resolved, no address of the family
#endif
    return endpoints;
}

qb::duration
connect_attempt_budget(qb::duration const remaining, std::size_t const left) noexcept {
    if (remaining <= qb::duration::zero())
        return qb::duration::zero();
    if (left <= 1)
        return remaining;
    constexpr qb::duration floor = std::chrono::seconds{2};
    return std::min(remaining, std::max(remaining / static_cast<qb::duration::rep>(left), floor));
}

namespace {
/// The answer of a connect. One that failed on the descriptor it opened itself (`own`) closes it, as between two addresses of
/// a list: the socket holds none, as before the call, and its owner is told so by `is_open()` (Huly QB-1424). The error left
/// is the connect's. One under way keeps its descriptor: how it ends is the caller's to ask.
int
answered(socket &connecting, bool const own, int const answer) noexcept {
    if (answer != 0 && own) {
        const int error = qb::io::socket::get_last_errno();
        if (!qb::io::socket::connect_in_progress(error)) {
            connecting.close();
            qb::io::socket::set_last_errno(error);
        }
    }
    return answer;
}
} // namespace

// The three connects by name fall back through every address of the family (Huly QB-164): one that
// refuses, does not route or does not answer in its share of the time is closed and the next is tried.
// Only a descriptor this socket opens itself is replaced -- one that was already open when the connect
// began may carry options (a bind, a socket option) a fresh descriptor would not, so it gets the one
// attempt it always had. A name that resolves to nothing leaves -1, as before.

int
socket::connect(std::vector<qb::io::endpoint> const &endpoints) noexcept {
    const bool own_fd = !is_open();
    auto       ret    = -1;
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        if (i > 0) {
            if (!own_fd)
                break;
            close(); // a failed connect leaves the descriptor unusable: the next attempt opens its own
        }
        ret = connect(endpoints[i]);
        if (ret == 0)
            break;
    }
    return ret;
}

int
socket::connect(std::vector<qb::io::endpoint> const &endpoints, qb::duration wtimeout) noexcept {
    const bool own_fd   = !is_open();
    auto const deadline = qb::mono_now() + wtimeout;
    auto       ret      = -1;
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        if (i > 0) {
            if (!own_fd || qb::mono_now() >= deadline)
                break;
            close();
        }
        ret = connect(endpoints[i], connect_attempt_budget(deadline - qb::mono_now(), endpoints.size() - i));
        if (ret == 0)
            break;
    }
    return ret;
}

int
socket::connect_in(int af, std::string const &host, uint16_t port) noexcept {
    try {
        return connect(resolve_endpoints(af, host, port));
    } catch (...) {
        return qb::detail::no_memory_for_a_name(); // the address list could not be allocated
    }
}

int
socket::connect_in(int af, std::string const &host, uint16_t port, qb::duration wtimeout) noexcept {
    try {
        return connect(resolve_endpoints(af, host, port), wtimeout);
    } catch (...) {
        return qb::detail::no_memory_for_a_name();
    }
}

int
socket::connect(qb::io::endpoint const &ep) noexcept {
    const bool own = !is_open();
    if (!own) {
        if (tcp_open_family_refuses(*this, ep))
            return -1;
    } else if (init(ep.af()))
        return -1;

    return answered(*this, own, qb::io::socket::connect(ep));
}

int
socket::connect(qb::io::endpoint const &ep, qb::duration wtimeout) noexcept {
    const bool own = !is_open();
    if (!own) {
        if (tcp_open_family_refuses(*this, ep))
            return -1;
    } else if (init(ep.af()))
        return -1;

    return answered(*this, own, qb::io::socket::connect_n(ep, wtimeout));
}

int
socket::connect(uri const &u) noexcept try {
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            return connect_in(u.af(), std::string(u.host()), u.u_port());
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return connect(qb::io::endpoint().as_un(path.c_str())); // its octets as they are: no path reads them
    }
    return -1;
} catch (...) {
    return qb::detail::no_memory_for_a_name();
}

int
socket::connect(uri const &u, qb::duration wtimeout) noexcept try {
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            return connect_in(u.af(), std::string(u.host()), u.u_port(), wtimeout);
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return connect(qb::io::endpoint().as_un(path.c_str()), wtimeout);
    }
    return -1;
} catch (...) {
    return qb::detail::no_memory_for_a_name();
}

int
socket::connect_v4(std::string const &host, uint16_t port) noexcept {
    return connect_in(AF_INET, host, port);
}

int
socket::connect_v6(std::string const &host, uint16_t port) noexcept {
    return connect_in(AF_INET6, host, port);
}

int
socket::connect_un(std::filesystem::path const &path) noexcept {
    qb::io::endpoint at;
    return qb::detail::unix_address(path, at) ? connect(at) : -1;
}

// non blocking version

// Non-blocking: an address is left for the next only when its connect fails AT ONCE (a refusal Windows
// reports synchronously on loopback, a family or route the host cannot reach); one in progress is the
// caller's to complete -- `async::tcp::connector` falls back on a later failure itself.
int
socket::n_connect_in(int af, std::string const &host, uint16_t port) noexcept {
    try {
        const bool own_fd    = !is_open();
        auto const endpoints = resolve_endpoints(af, host, port);
        auto       ret       = -1;
        for (std::size_t i = 0; i < endpoints.size(); ++i) {
            if (i > 0) {
                if (!own_fd)
                    break;
                close(); // a failed connect leaves the descriptor unusable: the next attempt opens its own
            }
            ret = n_connect(endpoints[i]);
            if (ret == 0 || connect_in_progress(qb::io::socket::get_last_errno()))
                break; // connected, or in progress: the errno is the caller's to read
        }
        return ret;
    } catch (...) {
        return qb::detail::no_memory_for_a_name();
    }
}

int
socket::n_connect(qb::io::endpoint const &ep) noexcept {
    const bool own = !is_open();
    if (!own) {
        // Only a KNOWN family mismatch is refused (tcp_open_family_refuses): without that, connecting through an
        // existing unbound socket (connect_with_socket) always failed on Windows.
        if (tcp_open_family_refuses(*this, ep))
            return -1;
    } else if (init(ep.af()))
        return -1;

    return answered(*this, own, qb::io::socket::connect_n(ep));
}

int
socket::n_connect(uri const &u) noexcept try {
    switch (u.af()) {
        case AF_INET:
        case AF_INET6:
            return n_connect_in(u.af(), std::string(u.host()), u.u_port());
        case AF_UNIX:
            const auto path = std::string(u.path()) + std::string(u.host());
            return n_connect(qb::io::endpoint().as_un(path.c_str()));
    }
    return -1;
} catch (...) {
    return qb::detail::no_memory_for_a_name();
}

int
socket::n_connect_v4(std::string const &host, uint16_t port) noexcept {
    return n_connect_in(AF_INET, host, port);
}

int
socket::n_connect_v6(std::string const &host, uint16_t port) noexcept {
    return n_connect_in(AF_INET6, host, port);
}

int
socket::n_connect_un(std::filesystem::path const &path) noexcept {
    qb::io::endpoint at;
    return qb::detail::unix_address(path, at) ? n_connect(at) : -1;
}

int
socket::read(void *dest, std::size_t len) const noexcept {
    if (len > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        len = static_cast<std::size_t>(std::numeric_limits<int>::max());
    int ret = recv(dest, static_cast<int>(len));
    if (ret > 0)
        return ret;
    if (ret == 0) {
        // Peer closed the connection gracefully.
        // recv() == 0 does not set errno / WSAGetLastError(), so clear it explicitly;
        // otherwise io::on() will capture a stale error code from a previous syscall
        // and misreport a graceful close as an error in on(event::disconnected).
#ifdef _WIN32
        WSASetLastError(0);
#else
        errno = 0;
#endif
    }
    return -1;
}

int
socket::write(const void *data, std::size_t size) const noexcept {
    // Keep the clamp on the oversized path. Ordinary writes go straight to the same native send.
    if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) [[unlikely]]
        return send(data, std::numeric_limits<int>::max());
    return send_native(data, static_cast<int>(size), MSG_NOSIGNAL);
}

int
socket::disconnect() const noexcept {
    return shutdown();
}

} // namespace qb::io::tcp

namespace qb::io {

namespace {

/// The resolver's category: `gai_strerror()`'s sentence for an `EAI_*` code.
class resolver_category_t final : public std::error_category {
public:
    [[nodiscard]] const char *
    name() const noexcept override {
        return "qb.resolver";
    }

    [[nodiscard]] std::string
    message(int value) const override {
#ifdef _WIN32
        return "resolver error " + std::to_string(value); // unused there: gai_strerror() is not thread-safe on Windows
#else
        return ::gai_strerror(value);
#endif
    }
};

/// Never destroyed, as the TLS categories' storage (`ssl/error.cpp`): usable from any static's constructor or destructor.
union immortal_resolver_category {
    resolver_category_t category;

    constexpr immortal_resolver_category() noexcept
        : category() {}
    ~immortal_resolver_category() {}
};

} // namespace

std::error_category const &
resolver_category() noexcept {
    static immortal_resolver_category instance;
    return instance.category;
}

} // namespace qb::io
