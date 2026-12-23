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
        if constexpr (requires(Derived &derived, event::stream_limit_raised const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::peer_stop_sending const &ev) override {
        if constexpr (requires(Derived &derived, event::peer_stop_sending const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }
};

template <typename Derived, typename StreamSession>
class connector : public endpoint_with_sessions<endpoint, Derived, StreamSession> {
    // Its endpoint and its registry through one base, whose destructor ends the registry: what a session's destructor
    // brings there reaches no handler of this class, and so nothing of the program's class (io_handler.h, Huly QB-1284).
    using handler_type = io_handler<Derived, StreamSession>;

    /// The endpoint the shared handling calls (`io_handler`), with its role -- `endpoint::server_role()`, the
    /// endpoint's own: which half of a stream is ours depends on who listens, and a connector may
    /// listen.
    [[nodiscard]] endpoint &
    as_endpoint() noexcept {
        return *this;
    }

protected:
    /// After each drain of the endpoint's events -- a read, the timer, a call that sends, credits, resets or stops --:
    /// the streams sessions taken out of the registry left unended are settled, not only at another stream's event
    /// (Huly QB-1283). `final`: a derived class cannot replace the settlement by declaring a drained() of
    /// its own; its own work after a drain, sends included, goes in `settled()`.
    void
    drained() final {
        handler_type::settle_taken_out_streams(as_endpoint(), this->server_role());
        settled();
    }

    /// After each drain of the endpoint's events, once the facade settled what sessions taken out of its registry left
    /// unended: a derived class's work after a drain goes here, sends included -- `after_dispatch_events()` may not
    /// send, and runs before the settlement (Huly QB-1283). What it throws is held as the reap's.
    virtual void
    settled() {}

    /// The backend was replaced, or is started again after its close: every stream session, and every stream remembered
    /// as ended, named its connections -- cleared (Huly QB-1283). `final`, as drained().
    void
    backend_replaced() noexcept final {
        handler_type::clearSessions();
    }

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
    /// By stream id alone: every session of the registry read when no connection 0 holds it -- on a server, name the connection.
    [[nodiscard]] StreamSession *
    stream_session(std::uint64_t stream_id) noexcept {
        return handler_type::session(stream_id);
    }

    [[nodiscard]] StreamSession *
    stream_session(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        return handler_type::session(connection_id, stream_id);
    }

    /// Opens a stream and registers its session. @return nullptr when the session is refused -- the cap, its creation
    /// hook removed it or threw --: the stream it opened is reset (code 1), never left open (`io_handler`).
    [[nodiscard]] StreamSession *
    open_bidirectional_stream_session(std::uint64_t connection_id = 0) {
        const auto stream = this->open_bidirectional_stream(connection_id);
        return handler_type::open_stream_session(as_endpoint(), stream.connection_id(), stream.id());
    }

    /// As `open_bidirectional_stream_session()`, for a unidirectional stream.
    [[nodiscard]] StreamSession *
    open_unidirectional_stream_session(std::uint64_t connection_id = 0) {
        const auto stream = this->open_unidirectional_stream(connection_id);
        return handler_type::open_stream_session(as_endpoint(), stream.connection_id(), stream.id());
    }
    /// By stream id alone: every session of the registry read when no connection 0 holds it -- on a server, name the connection.
    bool
    flush_stream_session(std::uint64_t stream_id) {
        auto session = handler_type::session_handle(stream_id);
        return session && flush_stream_session(*session);
    }

    bool
    flush_stream_session(std::uint64_t connection_id, std::uint64_t stream_id) {
        auto session = handler_type::session_handle(connection_id, stream_id);
        return session && flush_stream_session(*session);
    }

    /// Hands the session's output over. @return Whether the session goes on: false when it had ended -- its stream
    /// reset --, its protocol ended it -- its output delivered, its stream finished --, it had been disposed of
    /// already, or its stream is gone -- closed whole, a close its own send delivered included, or its connection's
    /// sessions cleared: nothing is reset or finished on it then; a close of one half leaves our sending half to it. A
    /// session taken out of the registry goes on while its stream does (Huly QB-1283).
    bool
    flush_stream_session(StreamSession &session) {
        return handler_type::flush_session(as_endpoint(), session, this->server_role());
    }
    /// By stream id alone: every session of the registry read when no connection 0 holds it -- on a server, name the connection.
    bool
    finish_stream_session(std::uint64_t stream_id) {
        auto session = handler_type::session_handle(stream_id);
        return session && finish_stream_session(*session);
    }

    bool
    finish_stream_session(std::uint64_t connection_id, std::uint64_t stream_id) {
        auto session = handler_type::session_handle(connection_id, stream_id);
        return session && finish_stream_session(*session);
    }

    /// Hands the session's output over, then finishes its stream (FIN). @return Whether a FIN was sent for it in this
    /// call: false when the session had ended -- its stream reset -- or been disposed of already, when its stream is
    /// gone, when it was finished already, and for a stream with no half of ours. One FIN, whoever sends it -- one the
    /// backend refuses ends the session, its stream reset --, and nothing written after it leaves (Huly
    /// QB-1283).
    bool
    finish_stream_session(StreamSession &session) {
        return handler_type::finish_session(as_endpoint(), session, this->server_role());
    }

protected:
    void
    dispatch(event::connected const &ev) override {
        if constexpr (requires(Derived &derived, event::connected const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::connection_closed const &ev) override {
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
        // Fed to its session, the session's output handed over; refused, or for a stream whose session ended, the
        // endpoint is not told (io_handler::admit_stream_data, Huly QB-1283).
        if (!handler_type::admit_stream_data(as_endpoint(), ev, this->server_role()))
            return;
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
        const auto epoch = this->transport_epoch();
        handler_type::forget_stream(as_endpoint(), ev, this->server_role()); // its session, and its end (Huly QB-1283)
        if (this->transport_epoch() != epoch) [[unlikely]]
            return; // a stop or a reset under it ended the transport: the event is the old connection's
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
        if constexpr (requires(Derived &derived, event::stream_limit_raised const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }

    void
    dispatch(event::peer_stop_sending const &ev) override {
        if constexpr (requires(Derived &derived, event::peer_stop_sending const &event) { derived.on(event); })
            static_cast<Derived &>(*this).on(ev);
    }
};

} // namespace qb::io::async::quic

#endif // QB_IO_ASYNC_QUIC_CLIENT_H_
