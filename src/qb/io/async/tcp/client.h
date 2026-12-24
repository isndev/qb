/**
 * @file qb/io/async/tcp/client.h
 * @brief Asynchronous TCP client implementation for the QB IO library
 *
 * This file defines the client template class which provides functionality
 * for asynchronous TCP client connections. It supports both server-associated
 * clients (typically created when a connection is accepted by a server) and
 * standalone clients (for outgoing connections).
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

#ifndef QB_IO_ASYNC_TCP_CLIENT_H
#define QB_IO_ASYNC_TCP_CLIENT_H

#include "../../../uuid.h"
#include "../io.h"
#include <concepts>
#include <memory>
#include <string>

namespace qb::io::async {
template <typename Derived, typename Session>
class io_handler;
}

namespace qb::io::async::detail {

/// Whether a class built on `_Transport` reaches what a `tcp::client` names of it: public there, or protected.
template <typename _Transport>
struct its_names_reached : _Transport {
    static constexpr bool
    value() noexcept {
        return requires(its_names_reached &self) {
            self._Transport::in();
            self._Transport::out();
            self._Transport::transport();
            typename _Transport::transport_io_type;
        };
    }
};
template <typename _Transport>
concept names_reached = its_names_reached<_Transport>::value();
template <typename _Transport>
concept with_buffer_caps = names_reached<_Transport> && requires(_Transport &transport, std::size_t size) {
    transport.max_read_buffer_size();
    transport.set_max_read_buffer_size(size);
    transport.max_write_buffer_size();
    transport.set_max_write_buffer_size(size);
};

/// The transport of a `tcp::client`: a base out of its session's reach, but for the names a session calls. `_Io`, the io
/// base of the client, asks it the others. Its name is qb's: every session inherits it, and a program's own
/// `client_transport` is not to be found behind it. This one is of a transport that keeps those names private: only the
/// client, its friend, may name them.
template <typename _Transport, typename _Io>
class qb_client_transport : _Transport {
    friend _Io;
    template <typename, typename, typename>
    friend class qb::io::async::tcp::client;
};
template <names_reached _Transport, typename _Io>
class qb_client_transport<_Transport, _Io> : _Transport {
    friend _Io;

public:
    using _Transport::in;                         /**< The input buffer */
    using _Transport::out;                        /**< The output buffer */
    using _Transport::transport;                  /**< The socket */
    using typename _Transport::transport_io_type; /**< The type of the socket */
};
/// The four names of the buffer caps too (Huly QB-86), of a transport that has them, as every one of qb's has. Of one
/// that has not, the session gets none, and may take each from itself or from another base, as in 3.3.0.
template <with_buffer_caps _Transport, typename _Io>
class qb_client_transport<_Transport, _Io> : _Transport {
    friend _Io;

public:
    using _Transport::in;                         /**< The input buffer */
    using _Transport::max_read_buffer_size;       /**< The cap read() enforces */
    using _Transport::max_write_buffer_size;      /**< The cap publish() enforces */
    using _Transport::out;                        /**< The output buffer */
    using _Transport::set_max_read_buffer_size;   /**< Its setter: a session sets its own */
    using _Transport::set_max_write_buffer_size;  /**< Its setter: a session sets its own */
    using _Transport::transport;                  /**< The socket */
    using typename _Transport::transport_io_type; /**< The type of the socket */
};

/// What a `tcp::client` names the transport's members of.
template <typename _Transport, typename _Io>
using transport_names = std::conditional_t<names_reached<_Transport>, qb_client_transport<_Transport, _Io>, _Transport>;

} // namespace qb::io::async::detail

namespace qb::io::async::tcp {

/**
 * @class client
 * @brief Server-associated asynchronous TCP client
 *
 * This specialization of the client template is used for clients that are
 * associated with a server, typically created when a connection is accepted.
 * It maintains a reference to the server and has a unique identifier.
 *
 * @tparam _Derived The derived class type (CRTP pattern)
 * @tparam _Transport The transport class type
 * @tparam _Server The server class type
 */
template <typename _Derived, typename _Transport, typename _Server = void>
class client
    : public io<_Derived>
    , public async::detail::qb_client_transport<_Transport, io<_Derived>> {
    friend std::type_identity<client>
    qb_part_found(qb::detail::part_tag<client>, const volatile void *) {
        return {};
    }
    using base_t = io<_Derived>;
    friend base_t;

public:
    using base_io_t         = io<_Derived>;                                                                   /**< Base I/O type */
    using transport_io_type = typename async::detail::transport_names<_Transport, base_t>::transport_io_type; /**< Transport I/O type */
    using async::detail::transport_names<_Transport, base_t>::in;        /**< Import the in method from the transport */
    using async::detail::transport_names<_Transport, base_t>::out;       /**< Import the out method from the transport */
    using async::detail::transport_names<_Transport, base_t>::transport; /**< Import the transport method from the transport */
    using base_t::publish;                                               /**< Import the publish method from the base class */

protected:
    /// Its unique identifier: drawn as it is made, and the key it is registered under from its registration on, where its
    /// class names an id() of its own (`detail::registry_key`).
    uuid     _uuid;
    _Server &_server; /**< Reference to the associated server */

public:
    using IOServer                         = _Server; /**< Type alias for the server type */
    constexpr static const bool has_server = true;    /**< Flag indicating server association */

    /** @brief Default constructor (deleted) */
    client() = delete;

    /**
     * @brief Constructor with server reference
     *
     * Creates a new client associated with the given server. If the derived class defines a Protocol type that is not
     * void, an instance of that protocol is created and attached to the client: it is handed `_Derived`, which is under
     * construction here, and only keeps the reference.
     * @param server Reference to the associated server
     */
    QB_NO_SANITIZE_VPTR explicit client(_Server &server)
        : _uuid(generate_random_uuid())
        , _server(server) {
        if constexpr (qb::has_type_Protocol<_Derived>) {
            if constexpr (!std::is_void_v<typename _Derived::Protocol>) {
                this->template switch_protocol<typename _Derived::Protocol>(static_cast<_Derived &>(*this));
            }
        }
    }

    /**
     * @brief Destructor
     *
     * Stops the I/O event watcher while the transport socket is still open.
     * See the standalone `client<_Derived, _Transport, void>` destructor for the
     * full rationale: `_Transport` is a sibling base listed after `io<_Derived>`,
     * so it is destroyed first (closing the fd) — the watcher must therefore be
     * stopped here, in the destructor body, before any base is torn down.
     * Server-associated sessions are especially exposed: one destroyed while still connected --
     * its server torn down under it -- has had no `dispose()` to stop its watcher, which would
     * outlive its fd (`dispose()` stops a session's watcher since 3.4, Huly QB-1270). Stopping
     * an already-stopped (or never-started) watcher is a no-op.
     */
    ~client() {
        this->_async_event.stop();
    }

    /**
     * @brief Get the associated server
     * @return Reference to the associated server
     */
    [[nodiscard]] inline _Server &
    server() noexcept {
        return _server;
    }

    /**
     * @brief Get the associated server (const version)
     * @return Const reference to the associated server
     */
    [[nodiscard]] inline _Server const &
    server() const noexcept {
        return _server;
    }

    /**
     * @brief Get the client's unique identifier
     * @return Const reference to the UUID
     */
    [[nodiscard]] inline uuid const &
    id() const noexcept {
        return _uuid;
    }

    /**
     * @brief Get the client as a shared pointer
     * @return Shared pointer to the client
     *
     * The server is asked by name, as in 3.3.0: one that has a `session(id)` of its own -- it keeps sessions elsewhere
     * than in the registry's table -- gives the owner the dispatch of an event holds. A server whose `session` is
     * something else is asked as the registry it is.
     */
    [[nodiscard]] inline auto
    shared() {
        using keys = qb::io::async::detail::registry_key;
        if constexpr (requires {
                          { server().session(id()) } -> std::convertible_to<std::shared_ptr<_Derived>>;
                      })
            return keys::owner<std::remove_cvref_t<decltype(server().session(id()))>>(server(), static_cast<_Derived &>(*this), *this);
        else {
            auto &registry = qb::detail::part<qb::io::async::io_handler>(server());
            return keys::owner<std::remove_cvref_t<decltype(registry.session(id()))>>(registry, static_cast<_Derived &>(*this), *this);
        }
    }

    /**
     * @brief Get the client's IP address
     * @return IP address
     */
    [[nodiscard]] inline std::string
    ip() const {
        if constexpr (requires { std::string{transport().peer_ip()}; })
            return std::string{transport().peer_ip()};
        else
            return transport().peer_endpoint().ip();
    }

    /**
     * @brief Get the client's port
     * @return Port
     */
    [[nodiscard]] inline auto
    port() const {
        return transport().peer_endpoint().port();
    }

private:
    friend struct qb::io::async::detail::registry_link_access;
    friend struct qb::io::async::detail::registry_key;
    qb::io::async::detail::registry_link<client> __registry_link__; /**< Its place on its registry's list (io_handler) */
};

/**
 * @class client
 * @brief Standalone asynchronous TCP client specialization without server association
 * @details
 * This specialization of the client template is used for standalone clients that are not
 * associated with any server, typically for outgoing connections. It includes all the
 * basic functionality of the generic client but without server-specific features.
 *
 * @tparam _Derived The derived class type (CRTP pattern)
 * @tparam _Transport The transport layer implementation type
 *
 * @ingroup TCP
 */
template <typename _Derived, typename _Transport>
class client<_Derived, _Transport, void>
    : public io<_Derived>
    , public async::detail::qb_client_transport<_Transport, io<_Derived>> {
    friend std::type_identity<client>
    qb_part_found(qb::detail::part_tag<client>, const volatile void *) {
        return {};
    }
    using base_t = io<_Derived>;
    friend base_t;

protected:
    const uuid _uuid; /**< Unique identifier for this client */

public:
    using base_io_t         = io<_Derived>;                                                                   /**< Base I/O type */
    using transport_io_type = typename async::detail::transport_names<_Transport, base_t>::transport_io_type; /**< Transport I/O type */
    using async::detail::transport_names<_Transport, base_t>::in;        /**< Import the in method from the transport */
    using async::detail::transport_names<_Transport, base_t>::out;       /**< Import the out method from the transport */
    using async::detail::transport_names<_Transport, base_t>::transport; /**< Import the transport method from the transport */
    using base_t::publish;                                               /**< Import the publish method from the base class */

    /**
     * @brief Default constructor: attaches an instance of the Protocol type the derived class defines, unless void.
     * @details The protocol is handed `_Derived`, which is under construction here, and only keeps the reference.
     */
    QB_NO_SANITIZE_VPTR
    client() noexcept {
        if constexpr (qb::has_type_Protocol<_Derived>) {
            if constexpr (!std::is_void_v<typename _Derived::Protocol>) {
                this->template switch_protocol<typename _Derived::Protocol>(static_cast<_Derived &>(*this));
            }
        }
    }

    /**
     * @brief Destructor
     *
     * Stops the I/O event watcher while the transport socket is still open.
     *
     * @warning Base destruction order is the reverse of the base list above:
     *          `_Transport` (the socket fd owner) is destroyed BEFORE the
     *          `io<_Derived>` base (which owns the libev watcher). If the watcher
     *          were left active until the `io<_Derived>` base destructor, libev's
     *          `ev_io_stop` would run against an already-closed fd and corrupt its
     *          per-fd bookkeeping (`anfds[fd]`), an intermittent
     *          use-after-close that surfaces as a later crash in `clear_pending`/
     *          `fd_change`. This destructor body runs *before* any base
     *          destructor, i.e. while `_Transport` is still alive and the fd is
     *          still valid, so stopping the watcher here is the only safe point.
     *          Stopping an already-stopped (or never-started) watcher is a no-op.
     */
    ~client() {
        this->_async_event.stop();
    }
};

} // namespace qb::io::async::tcp

#endif // QB_IO_ASYNC_TCP_CLIENT_H
