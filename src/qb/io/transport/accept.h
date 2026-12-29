/**
 * @file qb/io/transport/accept.h
 * @brief TCP connection acceptance transport implementation for the QB IO library.
 *
 * This file provides a transport implementation for accepting incoming
 * TCP connections, wrapping the `qb::io::tcp::listener` functionality.
 * It is used by asynchronous acceptor components (e.g., `qb::io::async::tcp::acceptor`).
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
 * @ingroup TCP
 */

#ifndef QB_IO_TRANSPORT_ACCEPT_H_
#define QB_IO_TRANSPORT_ACCEPT_H_
#include "../tcp/listener.h"

namespace qb::io::async::tcp {
template <typename _Derived, typename _Prot>
class acceptor; // reads `qb_accept_waits` of its listening transport
} // namespace qb::io::async::tcp

namespace qb::detail {

/// What the error of an accept() is about, for an acceptor that has to go on or to end (`accept_error_of()`).
enum class accept_error : unsigned char {
    of_the_listener,   ///< the listening socket's, or an error no page below gives to a connection: the acceptor ends
    of_one_connection, ///< one pending connection's, which left the backlog with it: the next accept is worth making now
    refused_for_now    ///< no descriptor, no memory, or a rule that forbids it: the connection may wait in the backlog
};

/**
 * @brief Whether the listening socket is still sound after `error`, the error of its accept(), and what to do next.
 * @details The one judge of `transport::accept` and `transport::saccept` (Huly QB-1383). What each system documents:
 *          - POSIX, accept(): ECONNABORTED "a connection has been aborted", EPROTO a protocol error; EMFILE, ENFILE, ENOBUFS and
 *            ENOMEM a want of descriptors or memory. macOS's accept(2) lists the same but EPROTO and ENOBUFS.
 *          - Linux, accept(2), "Error handling": the network errors already pending on the new socket are passed as errors of
 *            accept(), to be treated like EAGAIN -- for TCP/IP ENETDOWN, EPROTO, ENOPROTOOPT, EHOSTDOWN, ENONET, EHOSTUNREACH,
 *            EOPNOTSUPP and ENETUNREACH --; and EPERM, firewall rules forbid the connection.
 *          - Windows, "accept function (winsock2.h)": WSAECONNRESET, the peer ended the connection before it was accepted;
 *            WSAEMFILE, no descriptor is left for a queue that is not empty; WSAENOBUFS. Its WSAENETDOWN is the network
 *            subsystem's failure, not a connection's. The C runtime's EMFILE is another number, which no socket call tells.
 *          ECONNABORTED is also what a TLS listener tells of a connection whose session it refused, on each system.
 */
[[nodiscard]] constexpr accept_error
accept_error_of(int const error) noexcept {
    switch (error) {
        case ECONNABORTED:
#if defined(_WIN32)
        case WSAECONNRESET:
#elif defined(EPROTO)
        case EPROTO:
#endif
#if defined(__linux__)
        case ENETDOWN:
        case ENOPROTOOPT:
        case EHOSTDOWN:
        case ENONET:
        case EHOSTUNREACH:
        case EOPNOTSUPP:
        case ENETUNREACH:
#endif
            return accept_error::of_one_connection;
        case ENOBUFS:
#if defined(_WIN32)
        case WSAEMFILE:
#else
        case EMFILE:
        case ENFILE:
        case ENOMEM:
#endif
#if defined(__linux__)
        case EPERM:
#endif
            return accept_error::refused_for_now;
        default:
            return accept_error::of_the_listener;
    }
}

} // namespace qb::detail

namespace qb::io::transport {

/**
 * @class accept
 * @ingroup Transport
 * @brief Connection acceptance transport for TCP connections.
 *
 * This class implements a transport layer specific to accepting incoming TCP connections.
 * It wraps a `qb::io::tcp::listener` and is primarily used as the IO type (`_IO_`)
 * for stream classes (like `qb::io::istream`) when building acceptor components
 * (e.g., `qb::io::async::tcp::acceptor`).
 *
 * Its `read()` method attempts to accept a new connection via the listener, and
 * `getAccepted()` provides access to the newly accepted `qb::io::tcp::socket`.
 */
class accept {
    io::tcp::listener _io;                     /**< TCP listener for accepting connections */
    io::tcp::socket   _accepted_io;            /**< Socket for the accepted connection */
    bool              qb_accept_waits = false; /**< The last refused accept may have left its connection in the backlog. */
    template <typename _Derived, typename _Prot>
    friend class async::tcp::acceptor;

public:
    /** @brief Indicates that this transport implementation is not secure */
    static constexpr bool
    is_secure() noexcept {
        return false;
    }
    /** @brief Type of the underlying transport I/O */
    using transport_io_type = io::tcp::listener;

    /** @brief Type of the accepted socket */
    using socket_type = io::tcp::socket;

    /**
     * @brief Every message is ONE connection, and the object serves every peer that connects through this one socket: a
     *        handler that throws must not take the service from all the others (Huly QB-1283;
     *        `qb::io::async::detail::serves_every_peer`). Declared, never inferred from a member's name.
     */
    static constexpr bool accepts_connections = true;

    /**
     * @brief Get the underlying TCP listener
     * @return Reference to the TCP listener
     */
    io::tcp::listener &
    transport() noexcept {
        return _io;
    }

    /**
     * @brief Accept a new connection
     * @return Native handle of the accepted socket, or -1 on failure
     *
     * Attempts to accept a new connection. If successful, returns the
     * native handle of the accepted socket which can be used for
     * further communication.
     *
     * @note **An error that is not the listener's.** One pending connection's error -- its peer gave up before the accept,
     *       the network failed it -- and a want of descriptors or memory leave the listener sound
     *       (`qb::detail::accept_error_of()`): they are told as `EWOULDBLOCK`, so that the acceptor goes on. After a want of
     *       descriptors or memory it rests first, since the connection may still wait in the backlog
     *       (`qb::io::async::tcp::acceptor`). Any other error is left as it came, and ends the acceptor.
     */
    std::size_t
    read() noexcept {
        const auto ret = _io.accept(_accepted_io);
        if (ret == io::SocketStatus::Done)
            return static_cast<std::size_t>(_accepted_io.native_handle());
        const auto about = qb::detail::accept_error_of(ret);
        qb_accept_waits  = about == qb::detail::accept_error::refused_for_now;
        if (about != qb::detail::accept_error::of_the_listener)
            qb::io::socket::set_last_errno(EWOULDBLOCK);
        return static_cast<std::size_t>(-1);
    }

    /**
     * @brief Release the accepted socket handle
     * The transport passes a byte count. This operation ignores it.
     *
     * Releases the handle of the last accepted socket to prevent
     * it from being closed when the socket object is destroyed.
     */
    void
    flush(std::size_t) noexcept {
        _accepted_io.release_handle();
    }

    /**
     * @brief End-of-file handling (no-op)
     *
     * The listener accepts connections. Each accepted socket
     * handles the end of its own byte stream.
     */
    void
    eof() const noexcept {}

    /**
     * @brief Close the listener
     *
     * Closes the underlying TCP listener, stopping the acceptance
     * of new connections.
     */
    void
    close() noexcept {
        _io.close();
    }

    /**
     * @brief Get the accepted socket
     * @return Reference to the last accepted socket
     *
     * Returns a reference to the socket object representing
     * the last accepted connection.
     */
    io::tcp::socket &
    getAccepted() noexcept {
        return _accepted_io;
    }
};

} // namespace qb::io::transport

#endif // QB_IO_TRANSPORT_ACCEPT_H_
