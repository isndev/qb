/**
 * @file qb/io/quic/types.h
 * @brief Public QUIC type definitions for qb-io.
 */

#ifndef QB_IO_QUIC_TYPES_H_
#define QB_IO_QUIC_TYPES_H_

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <qb/system/time.h>
#include <string>
#include <string_view>

namespace qb::io::quic {

enum class disconnect_reason : std::int32_t {
    none              = 0,
    application_close = 1,       ///< received: the peer's application close (0x1d), with the application's code
    transport_error   = -1,      ///< received: a transport close (0x1c), no alert; code 0, NO_ERROR: closed abruptly, no error (RFC 9000 20.1);
                                 ///< or this side's own transport close, or its socket failed (a system error): `close_code_space` says which
    handshake_failed       = -2, ///< received: a TLS alert, a transport close coded CRYPTO_ERROR + the alert (its low byte)
    idle_timeout           = -3,
    stateless_retry_failed = -4,
    path_validation_failed = -5,
    backend_unavailable    = -6,
    buffer_overflow        = -7,
    protocol_error         = -8
};

/// What a `connection_closed`'s `error_code` is a code of: read it before the number (Huly QB-1284). RFC 9000 takes the
/// two CONNECTION_CLOSE frames' codes from two spaces (19.19), each written by the peer or by this side; a failed socket
/// tells a number of one more. A `std::error_code` could not carry them: a QUIC code is 62 bits.
enum class close_code_space : std::uint8_t {
    none = 0,          ///< no space told: `error_code` is 0 -- no code exchanged --, or a number only its teller can read (a
                       ///< backend that tells no space; a class's own `fail_transport()`)
    peer_transport,    ///< the peer's transport CONNECTION_CLOSE (0x1c): a QUIC transport error code (RFC 9000 20.1), CRYPTO_ERROR +
                       ///< a TLS alert included
    peer_application,  ///< the peer's application CONNECTION_CLOSE (0x1d): the code of the peer's application
    local_transport,   ///< this side's transport CONNECTION_CLOSE: the QUIC transport error code it wrote -- CRYPTO_ERROR + its
                       ///< alert, INTERNAL_ERROR (a local failure, a handshake that timed out), the code ngtcp2 inferred for a
                       ///< violation of the peer; `reason_phrase` says why
    local_application, ///< this side's application CONNECTION_CLOSE -- `close_connection()` / `close()`: the code it gave;
                       ///< a server's connection 0, its listener: the code `close()` gave, with or without a peer
    system,            ///< a system error of this side's socket: errno (Winsock's on Windows) -- a failed read or write, the loop's kill
};

enum class stream_close_reason : std::int32_t {
    none                = 0,
    finished            = 1,
    reset               = -1,
    stop_sending        = -2,
    flow_control_error  = -3,
    connection_closed   = -4,
    backend_unavailable = -5
};

enum class stream_direction : std::uint8_t { bidirectional, unidirectional };

enum class stream_origin : std::uint8_t { local, remote };

struct settings {
    qb::duration  handshake_timeout           = std::chrono::seconds(10);
    qb::duration  idle_timeout                = std::chrono::seconds(30);
    std::uint64_t stream_recv_window          = 1024 * 1024; ///< The built-in backend ignores this setting.
    std::uint64_t connection_recv_window      = 16 * 1024 * 1024;
    std::uint64_t max_stream_data_bidi_local  = 1024 * 1024;
    std::uint64_t max_stream_data_bidi_remote = 1024 * 1024;
    std::uint64_t max_stream_data_uni         = 1024 * 1024;
    std::uint64_t max_streams_bidi            = 100;
    std::uint64_t max_streams_uni             = 100;
    std::uint64_t max_datagram_frame_size     = 0;
    std::uint64_t max_connections             = 4096;
    std::uint64_t max_pending_stream_bytes    = 16 * 1024 * 1024;
    std::uint64_t max_pending_stream_frames   = 4096;
    std::uint64_t max_pending_datagram_bytes  = 4 * 1024 * 1024;
    std::uint64_t max_pending_datagram_frames = 1024;
    std::uint64_t udp_rx_batch_size           = 256;
    std::uint64_t udp_tx_batch_size           = 256;
    bool          enable_stateless_retry      = true;
    bool          enable_datagrams            = false;
    bool          enable_keylog               = false; ///< The built-in backend ignores this setting.
};

struct tls_config {
    std::filesystem::path certificate_file;
    std::filesystem::path private_key_file;
    std::string           server_name;
    bool                  verify_peer = true;
};

struct stats {
    std::uint64_t bytes_sent         = 0;
    std::uint64_t bytes_received     = 0;
    std::uint64_t packets_sent       = 0;
    std::uint64_t packets_received   = 0;
    std::uint64_t packets_lost       = 0;
    std::uint64_t retransmits        = 0; ///< The built-in backend leaves this counter at zero.
    std::uint64_t datagrams_sent     = 0;
    std::uint64_t datagrams_received = 0;
    std::uint64_t datagrams_lost     = 0;
    std::uint64_t datagrams_acked    = 0;
    std::uint64_t active_connections = 0;
    std::uint64_t active_streams     = 0;
    std::uint64_t smoothed_rtt_us    = 0;
    std::uint64_t congestion_window  = 0;
    std::uint64_t bytes_in_flight    = 0;
};

struct alpn {
    static constexpr std::string_view h3 = "h3";
};

struct backend_info {
    std::string_view name;
    std::string_view version;
    bool             crypto_initialized = false;
};

[[nodiscard]] inline constexpr bool
available() noexcept {
#ifdef QB_HAS_QUIC
    return true;
#else
    return false;
#endif
}

[[nodiscard]] inline std::string
unavailable_reason() {
#ifdef QB_HAS_QUIC
    return {};
#else
    return "QUIC support is not enabled. Configure with QB_WITH_QUIC=ON and install libngtcp2.";
#endif
}

[[nodiscard]] backend_info native_backend_info() noexcept;
[[nodiscard]] bool         native_backend_ready() noexcept;

} // namespace qb::io::quic

#endif // QB_IO_QUIC_TYPES_H_
