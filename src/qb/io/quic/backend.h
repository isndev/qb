/**
 * @file qb/io/quic/backend.h
 * @brief Backend contract for QB-native QUIC engines.
 */

#ifndef QB_IO_QUIC_BACKEND_H_
#define QB_IO_QUIC_BACKEND_H_

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "../system/sys__socket.h"
#include "types.h"

namespace qb::io::quic {

struct packet_view {
    qb::io::endpoint           remote;
    qb::io::endpoint           local;
    std::span<const std::byte> payload;
};

struct packet {
    qb::io::endpoint       remote;
    qb::io::endpoint       local;
    std::vector<std::byte> payload;
};

struct stream_data {
    std::uint64_t              stream_id = 0;
    std::span<const std::byte> payload;
    bool                       fin = false;
};

struct backend_event {
    enum class kind {
        connected,
        connection_closed,
        stream_started,
        stream_data,
        stream_data_acked,
        stream_closed,
        datagram,
        stream_limit_raised,
        peer_stop_sending ///< the peer's STOP_SENDING for `stream_id`, its code in `error_code` (Huly QB-1284)
    };

    kind                   type          = kind::connected;
    std::uint64_t          connection_id = 0;
    std::uint64_t          stream_id     = 0;
    std::uint64_t          error_code    = 0;
    std::string            text;
    std::vector<std::byte> payload;
    disconnect_reason      connection_reason = disconnect_reason::none;
    stream_close_reason    stream_reason     = stream_close_reason::none;
    /// A `stream_closed` of one half only -- the peer's reset of its sending half, a stop of our reading -- that leaves
    /// our sending half open; false for a close of the whole stream. Its reason alone cannot tell: a whole close after
    /// any reset or stop reports `reset` too (Huly QB-1283).
    bool one_half = false;
    /// A `stream_limit_raised`'s direction: the streams the peer lets this side open more of. Its new cumulative limit
    /// is in `error_code`, as a `stream_data_acked`'s bytes are (Huly QB-1284).
    stream_direction direction = stream_direction::bidirectional;
    /// A `connection_closed`'s: what `error_code` is a code of (`close_code_space`, Huly QB-1284); `none` when it tells none.
    close_code_space code_space = close_code_space::none;
};

/// The last parameter of a hook `backend` gained after 3.3: a type no program written against 3.3 names, so that no
/// function such a program has can be taken for the hook (3.4).
struct backend_hook {
    explicit backend_hook() = default;
};

class backend {
public:
    virtual ~backend() = default;

    virtual void configure(settings const &config)                                                                                  = 0;
    virtual void start_server(qb::io::endpoint const &local, std::vector<std::string> const &alpn_protocols, tls_config const &tls) = 0;
    virtual void start_client(qb::io::endpoint const &local, qb::io::endpoint const &remote, std::vector<std::string> const &alpn_protocols,
                              tls_config const &tls)                                                                                = 0;

    virtual void on_udp_datagram(packet_view datagram)                 = 0;
    virtual void on_timeout(std::chrono::steady_clock::time_point now) = 0;

    [[nodiscard]] virtual std::chrono::steady_clock::time_point next_timeout() const         = 0;
    [[nodiscard]] virtual bool                                  wants_write() const noexcept = 0;

    virtual std::vector<packet>        drain_packets() = 0;
    virtual std::vector<backend_event> drain_events()  = 0;

    [[nodiscard]] virtual std::uint64_t open_stream(stream_direction direction)                                                    = 0;
    [[nodiscard]] virtual std::uint64_t open_stream(std::uint64_t connection_id, stream_direction direction)                       = 0;
    virtual void send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) = 0;
    virtual void extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes)                   = 0;
    virtual void reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code)          = 0;
    virtual void stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code)           = 0;
    virtual void send_datagram(std::uint64_t connection_id, std::span<const std::byte> data)                                       = 0;
    virtual void close_connection(std::uint64_t connection_id, std::uint64_t application_error_code, std::string_view reason)      = 0;
    virtual void close(std::uint64_t application_error_code, std::string_view reason)                                              = 0;

    [[nodiscard]] virtual stats current_stats() const noexcept = 0;

    /// The named connection's smoothed RTT estimate, or no value when unavailable. Default: unsupported.
    [[nodiscard]] virtual std::optional<qb::duration> smoothed_rtt(std::uint64_t connection_id) const noexcept;

    /// Change a live listener's admission policy without closing existing peers. False means unsupported or not a listener.
    [[nodiscard]] virtual bool set_accepting_connections(bool accepting) noexcept;

    /// How many streams of `direction` this side may still open on the named connection -- the limit its peer set, which
    /// is cumulative and raised by MAX_STREAMS as streams end (RFC 9000 section 4.6), less the streams of that direction
    /// this side opened. 0 when that is spent AND for a connection not up (none, closing, draining): the value cannot tell
    /// the two apart; 1 and more come from a live one. No value: this backend tells no credit, nor its raise (Huly QB-1284).
    /// Not virtual: a backend answers through `do_local_streams_left()`.
    [[nodiscard]] std::optional<std::uint64_t>
    local_streams_left(std::uint64_t connection_id, stream_direction direction) const noexcept {
        return do_local_streams_left(connection_id, direction, backend_hook{});
    }

    /// Whether this backend tells a STOP_SENDING its peer sent when it is received (`kind::peer_stop_sending`, Huly
    /// QB-1284): the native one does when qb was compiled against the headers of ngtcp2 1.24.0 or later, which give it
    /// `recv_stop_sending`. The headers decide, at qb's build: a newer libngtcp2 loaded changes nothing, and one that
    /// predates the struct versions those headers pass (1.23 and older, for 1.24 headers) stops the process at its
    /// first connection. Built against older headers, the peer's stop is known only when the stream closes.
    /// Default: no.
    /// Not virtual: a backend answers through `do_tells_received_stop_sending()`.
    [[nodiscard]] bool
    tells_received_stop_sending() const noexcept {
        return do_tells_received_stop_sending(backend_hook{});
    }

    /// The named connection's peer: the address it has proven it receives at, by the handshake, then on the path in use once
    /// that is validated (RFC 9000 section 9) -- never one a packet claims alone. No value: no such connection, one whose close
    /// a drain handed over, or this backend does not tell it (Huly QB-1379).
    /// Not virtual: a backend answers through `do_peer_endpoint()`.
    [[nodiscard]] std::optional<qb::io::endpoint>
    peer_endpoint(std::uint64_t connection_id) const noexcept {
        return do_peer_endpoint(connection_id, backend_hook{});
    }

    /// Whether a start returned on this backend, whoever made it, closed since or not. The endpoint asks a backend the program
    /// gave it (the constructor, `set_backend()`) as long as no start of its own returned on it: its sends, credits, resets,
    /// stops, DATAGRAMs, opens and closes reach one that answers yes, and none of them one that answers no. No value: this
    /// backend does not tell, and they reach it, started or not, until it refuses a start of the endpoint's. What it tells of
    /// a close before any start is told to the program; qb's native one tells nothing of its `close()` there (Huly QB-1389).
    /// Not virtual: a backend answers through `do_started()`.
    [[nodiscard]] std::optional<bool>
    started() const noexcept {
        return do_started(backend_hook{});
    }

protected:
    /// What `local_streams_left()` answers. Default: no value.
    [[nodiscard]] virtual std::optional<std::uint64_t> do_local_streams_left(std::uint64_t connection_id, stream_direction direction,
                                                                             backend_hook) const noexcept;
    /// What `tells_received_stop_sending()` answers. Default: no.
    [[nodiscard]] virtual bool do_tells_received_stop_sending(backend_hook) const noexcept;
    /// What `peer_endpoint()` answers. Default: no value.
    [[nodiscard]] virtual std::optional<qb::io::endpoint> do_peer_endpoint(std::uint64_t connection_id, backend_hook) const noexcept;
    /// What `started()` answers. Default: no value.
    [[nodiscard]] virtual std::optional<bool> do_started(backend_hook) const noexcept;
};

[[nodiscard]] std::unique_ptr<backend> make_native_backend();

} // namespace qb::io::quic

#endif // QB_IO_QUIC_BACKEND_H_
