/**
 * @file qb/io/async/quic/events.h
 * @brief Event payloads delivered by the qb QUIC async layer.
 */

#ifndef QB_IO_ASYNC_QUIC_EVENTS_H_
#define QB_IO_ASYNC_QUIC_EVENTS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include "../../quic/types.h"

namespace qb::io::async::quic::event {

struct connected {
    std::uint64_t connection_id = 0;
    std::string   negotiated_alpn;
};

/// A connection's end; connection 0 is the endpoint's own. A server's generation of connections ends in one of these:
/// - its transport fails -- the loop's kill, a failed read or write, a class's own `fail_transport()` --: each peer it
///   told `connected` and has not told closed, its close, in the order they connected, then connection 0's -- or
///   connection 0's ALONE where an allocation failed while they were made; connection 0's not again when the backend
///   had reported its listener's close before (its peers', which the backend never reported, still told);
/// - `close()` on a backend a start returned on: connection 0's FIRST, then each peer's in the same batch -- a facade
///   takes a peer's close after 0's;
/// - a restart (`listen()` / `connect()` after a close): each peer still listed is told its close before the next
///   generation's first `connected`;
/// - two the endpoint does NOT tell: a backend replaced on a live endpoint (`set_backend()`), and `close()` on a
///   backend handed over STARTED, the caller's to close: `backend_replaced()` at the next start is their end, where a
///   facade clears what it keeps per connection id -- the next generation's ids start again at 1.
/// In the first three, whatever a facade keeps per connection ends at connection 0's close at the latest. Every close is
/// told under a drain, its hooks after it, and nothing of a connection is told after its close (Huly QB-1284).
struct connection_closed {
    std::uint64_t                   connection_id = 0;
    qb::io::quic::disconnect_reason reason        = qb::io::quic::disconnect_reason::none;
    std::uint64_t                   error_code    = 0;
    std::string                     reason_phrase;
};

struct stream_started {
    std::uint64_t                  connection_id = 0;
    std::uint64_t                  id            = 0;
    qb::io::quic::stream_direction direction     = qb::io::quic::stream_direction::bidirectional;
    qb::io::quic::stream_origin    origin        = qb::io::quic::stream_origin::remote;
};

struct stream_data {
    std::uint64_t    connection_id = 0;
    std::uint64_t    id            = 0;
    std::string_view payload;
    bool             fin = false;
};

struct stream_data_acked {
    std::uint64_t connection_id = 0;
    std::uint64_t id            = 0;
    std::uint64_t bytes         = 0;
};

struct stream_closed {
    std::uint64_t                     connection_id = 0;
    std::uint64_t                     id            = 0;
    qb::io::quic::stream_close_reason reason        = qb::io::quic::stream_close_reason::none;
    std::uint64_t                     error_code    = 0;
    /// One half only closed -- the peer's reset of its sending half, a stop of our reading --: our sending half goes
    /// on. False for a close of the whole stream, whatever its reason (Huly QB-1283, review 8).
    bool one_half = false;
};

struct datagram {
    std::uint64_t    connection_id = 0;
    std::string_view payload;
};

/// The peer raised the limit of the streams of `direction` this side may open on the connection (RFC 9000 section 4.6).
/// `limit` is the new cumulative limit -- streams of that direction this side may have opened in all --; what is left is
/// `endpoint::bidirectional_streams_left()` / `unidirectional_streams_left()`. Told by a backend that tells its credit
/// (qb's native one): each time ngtcp2 extends the limit, the initial one after `connected`, then per raising MAX_STREAMS.
struct stream_limit_raised {
    std::uint64_t                  connection_id = 0;
    qb::io::quic::stream_direction direction     = qb::io::quic::stream_direction::bidirectional;
    std::uint64_t                  limit         = 0;
};

} // namespace qb::io::async::quic::event

#endif // QB_IO_ASYNC_QUIC_EVENTS_H_
