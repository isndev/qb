/**
 * @file qb/io/async/quic/client.h
 * @brief Async QUIC client facade.
 */

#ifndef QB_IO_ASYNC_QUIC_CLIENT_H_
#define QB_IO_ASYNC_QUIC_CLIENT_H_

#include "endpoint.h"
#include "io_handler.h"

namespace qb::io::async::quic {

template <typename Derived, typename StreamSession = void>
class connector;

template <typename Derived>
class connector<Derived, void> : public endpoint {
public:
    using endpoint::endpoint;

    bool
    connect(qb::io::uri const &remote_uri, std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        return endpoint::connect(remote_uri, alpn_protocols);
    }

    /// Braced-ALPN overload — see `endpoint::connect(uri, std::initializer_list<std::string>)`.
    /// Required HERE too: these declarations HIDE the base's overload set, so without it
    /// `connect(uri, {"h3"})` on a connector is again ambiguous against the `tls_config` overload.
    bool
    connect(qb::io::uri const &remote_uri, std::initializer_list<std::string> alpn_protocols) {
        return endpoint::connect(remote_uri, std::vector<std::string>(alpn_protocols));
    }

    bool
    connect(qb::io::uri const &remote_uri, qb::io::quic::tls_config tls,
            std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        return endpoint::connect(remote_uri, std::move(tls), alpn_protocols);
    }

protected:
    void
    dispatch(event::connected const &ev) override {
        if constexpr (requires(Derived &derived, event::connected const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::connection_closed const &ev) override {
        if constexpr (requires(Derived &derived, event::connection_closed const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_started const &ev) override {
        if constexpr (requires(Derived &derived, event::stream_started const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_data const &ev) override {
        if constexpr (requires(Derived &derived, event::stream_data const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_data_acked const &ev) override {
        if constexpr (requires(Derived &derived, event::stream_data_acked const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_closed const &ev) override {
        if constexpr (requires(Derived &derived, event::stream_closed const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::datagram const &ev) override {
        if constexpr (requires(Derived &derived, event::datagram const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_limit_raised const &ev) override {
        constexpr bool heard = requires(Derived &derived, event::stream_limit_raised const &event) {
            derived.on(event);
            derived.on({event});
        };
        constexpr bool of_any_type =
            requires(Derived &derived, detail::no_event<void> const &nothing, detail::no_event<event::stream_limit_raised> const &any) {
                derived.on({nothing});
                derived.on(any);
            };
        if constexpr (heard && !of_any_type) // it has a handler for it (detail::no_event)
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::peer_stop_sending const &ev) override {
        constexpr bool heard = requires(Derived &derived, event::peer_stop_sending const &event) {
            derived.on(event);
            derived.on({event});
        };
        constexpr bool of_any_type =
            requires(Derived &derived, detail::no_event<void> const &nothing, detail::no_event<event::peer_stop_sending> const &any) {
                derived.on({nothing});
                derived.on(any);
            };
        if constexpr (heard && !of_any_type) // it has a handler for it (detail::no_event)
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::drained const &ev) override {
        constexpr bool heard = requires(Derived &derived, event::drained const &event) {
            derived.on(event);
            derived.on({event});
        };
        constexpr bool of_any_type =
            requires(Derived &derived, detail::no_event<void> const &nothing, detail::no_event<event::drained> const &any) {
                derived.on({nothing});
                derived.on(any);
            };
        if constexpr (heard && !of_any_type) // it has a handler for it (detail::no_event)
            static_cast<Derived &>(*this).on(ev);
    }
};

template <typename Derived, typename StreamSession>
class connector : public endpoint_with_sessions<endpoint, Derived, StreamSession> {
    // Its endpoint and its registry through one base, whose destructor ends the registry: what a session's destructor
    // brings there reaches no handler of this class, and so nothing of the program's class (io_handler.h, Huly QB-1284).
    using handler_type = io_handler<Derived, StreamSession>;

protected:
    template <typename, typename>
    friend class io_handler;

public:
    using stream_session_type = StreamSession;
    using endpoint_with_sessions<endpoint, Derived, StreamSession>::endpoint_with_sessions;

    bool
    connect(qb::io::uri const &remote_uri, std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        return endpoint::connect(remote_uri, alpn_protocols);
    }

    /// Braced-ALPN overload — see `endpoint::connect(uri, std::initializer_list<std::string>)`.
    /// Required HERE too: these declarations HIDE the base's overload set, so without it
    /// `connect(uri, {"h3"})` on a connector is again ambiguous against the `tls_config` overload.
    bool
    connect(qb::io::uri const &remote_uri, std::initializer_list<std::string> alpn_protocols) {
        return endpoint::connect(remote_uri, std::vector<std::string>(alpn_protocols));
    }

    bool
    connect(qb::io::uri const &remote_uri, qb::io::quic::tls_config tls,
            std::vector<std::string> const &alpn_protocols = {std::string(qb::io::quic::alpn::h3)}) {
        return endpoint::connect(remote_uri, std::move(tls), alpn_protocols);
    }
    // The session members -- `stream_session()`, `open_bidirectional_stream_session()`,
    // `open_unidirectional_stream_session()`, `flush_stream_session()`, `finish_stream_session()` -- are those of the
    // base (`endpoint_with_sessions`, io_handler.h): what a session may call on its server lives where the registry ends.

protected:
    void
    dispatch(event::connected const &ev) override {
        if constexpr (requires(Derived &derived, event::connected const &event) { derived.on(event); }) {
            handler_type::__tells__();
            static_cast<Derived &>(*this).on(ev);
        }
    }

    void
    dispatch(event::connection_closed const &ev) override {
        handler_type::__tells__();
        // The close of connection 0 -- a server's listener, a client's one connection -- ends every connection of the
        // endpoint: the native backend's close() reports the listener's before each connection's, and a backend that
        // reports none of theirs leaves none behind (Huly QB-1283).
        if (ev.connection_id == 0)
            handler_type::clearSessions();
        else
            handler_type::clearSessions(ev.connection_id);
        if constexpr (requires(Derived &derived, event::connection_closed const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_started const &ev) override {
        handler_type::__tells__();
        const auto epoch = this->transport_epoch();
        if (ev.origin == qb::io::quic::stream_origin::remote)
            (void) handler_type::ensure_stream_session(ev.connection_id, ev.id);
        if (this->transport_epoch() != epoch) [[unlikely]]
            return; // its creation hook ended the transport: the event is the old connection's (Huly QB-1283)
        if constexpr (requires(Derived &derived, event::stream_started const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_data const &ev) override {
        handler_type::__tells__();
        // Fed to its session, the session's output handed over; refused, or for a stream whose session ended, the
        // endpoint is not told (io_handler::__admit_stream_data__, Huly QB-1283).
        if (!handler_type::__admit_stream_data__(static_cast<endpoint &>(*this), ev, this->server_role()))
            return;
        if constexpr (requires(Derived &derived, event::stream_data const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::stream_data_acked const &ev) override {
        if constexpr (requires(Derived &derived, event::stream_data_acked const &event) { derived.on(event); }) {
            handler_type::__tells__();
            static_cast<Derived &>(*this).on(ev);
        }
    }

    void
    dispatch(event::stream_closed const &ev) override {
        handler_type::__tells__();
        const auto epoch = this->transport_epoch();
        handler_type::__forget_stream__(static_cast<endpoint &>(*this), ev, this->server_role()); // its session, and its end (Huly QB-1283)
        if (this->transport_epoch() != epoch) [[unlikely]]
            return; // a stop or a reset under it ended the transport: the event is the old connection's
        if constexpr (requires(Derived &derived, event::stream_closed const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::datagram const &ev) override {
        if constexpr (requires(Derived &derived, event::datagram const &event) { derived.on(event); }) {
            handler_type::__tells__();
            static_cast<Derived &>(*this).on(ev);
        }
    }

    void
    dispatch(event::stream_limit_raised const &ev) override {
        constexpr bool heard = requires(Derived &derived, event::stream_limit_raised const &event) {
            derived.on(event);
            derived.on({event});
        };
        constexpr bool of_any_type =
            requires(Derived &derived, detail::no_event<void> const &nothing, detail::no_event<event::stream_limit_raised> const &any) {
                derived.on({nothing});
                derived.on(any);
            };
        if constexpr (heard && !of_any_type) { // it has a handler for it (detail::no_event)
            handler_type::__tells__();
            static_cast<Derived &>(*this).on(ev);
        }
    }

    void
    dispatch(event::peer_stop_sending const &ev) override {
        constexpr bool heard = requires(Derived &derived, event::peer_stop_sending const &event) {
            derived.on(event);
            derived.on({event});
        };
        constexpr bool of_any_type =
            requires(Derived &derived, detail::no_event<void> const &nothing, detail::no_event<event::peer_stop_sending> const &any) {
                derived.on({nothing});
                derived.on(any);
            };
        if constexpr (heard && !of_any_type) { // it has a handler for it (detail::no_event)
            handler_type::__tells__();
            static_cast<Derived &>(*this).on(ev);
        }
    }

    /// The streams that sessions taken out of the registry left unended are settled here, not only at another stream's
    /// event, then the class is told: its work after a drain, sends included (Huly QB-1283). `final`: a class that
    /// replaced it would leave them unended.
    void
    dispatch(event::drained const &ev) final {
        handler_type::__settle_taken_out_streams__(static_cast<endpoint &>(*this), this->server_role());
        constexpr bool heard = requires(Derived &derived, event::drained const &event) {
            derived.on(event);
            derived.on({event});
        };
        constexpr bool of_any_type =
            requires(Derived &derived, detail::no_event<void> const &nothing, detail::no_event<event::drained> const &any) {
                derived.on({nothing});
                derived.on(any);
            };
        if constexpr (heard && !of_any_type) { // it has a handler for it (detail::no_event)
            handler_type::__tells__();
            static_cast<Derived &>(*this).on(ev);
        }
    }

    /// Every stream session, and every stream remembered as ended, named the old backend's connections: cleared (Huly
    /// QB-1283). `final`, as the one before.
    void
    dispatch(event::backend_replaced const &) noexcept final {
        handler_type::clearSessions();
    }
};

} // namespace qb::io::async::quic

#endif // QB_IO_ASYNC_QUIC_CLIENT_H_
