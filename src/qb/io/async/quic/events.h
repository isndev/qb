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

/// A connection's handshake completed; `connection_id` names it in every call that takes an id. A server's peer is one
/// of its peers from its `connected` to its `connection_closed`, and connection 0 -- what the calls without an id pass
/// -- names a server's sole peer. In one drain qb's native backend tells a server's events in this order: connection
/// 0's close first when the server's `close()` closed it, then every other event, each connection's in its own order,
/// then the peers' closes, last and in the order of their ids (Huly QB-1284; 3.3.0 told them in its hash table's
/// order). A peer whose handshake completes in the drain where another peer closes is therefore told `connected` while
/// that other peer is still listed: there connection 0 names no sole peer -- the opens without an id throw, a send, a
/// datagram and `close_connection(0)` reach no connection. Name the peer by the id its `connected` carries. A failed
/// transport's closes are the endpoint's own, in the order `connection_closed` says: the peers', then connection 0's.
/// A client is told `connected` once its side of the handshake is complete -- before its server's: the datagram that
/// carries its Finished is written when the library gives it, by the read that completed the handshake, before
/// `connected` is told, or by a later pass of the endpoint -- its timer --, when the library's pacer holds it (seen on
/// paths of several milliseconds). A client that stops its loop at `connected` may then leave its server's handshake to
/// that server's handshake timeout, and one that closes there leaves that server its close alone; so did 3.3.0.
struct connected {
    std::uint64_t connection_id = 0; ///< A server refused the memory to list this peer tells it, and all behind it, at a later drain.
    std::string   negotiated_alpn;
};

/// A connection's end; connection 0 is the endpoint's own. A server's generation of connections ends in one of these:
/// - its transport fails -- the loop's kill or a class's own `fail_transport()`; a read or a write that failed fails a
///   client's transport only --: each peer it told `connected` and has not told closed, its close, in the order of
///   their ids, then connection 0's -- or connection 0's ALONE where an allocation failed while they were made; not
///   connection 0's when the backend had reported its listener's close (the peers' it never reported, still told);
/// - `close()` on a backend a start returned on: connection 0's FIRST, then each peer's in the same batch, in the
///   order of their ids (qb's native backend; the endpoint keeps a backend's order) -- a facade takes a peer's close
///   after 0's;
/// - a restart (`listen()` / `connect()` after a close), or a `set_backend()` after a close: each peer still listed is
///   told its close, in the order of their ids -- in no order where that `set_backend()` was refused the memory to keep
///   them --, before the next generation's first `connected`;
/// - two the endpoint does NOT tell: a backend replaced on a live endpoint (`set_backend()`), and `close()` on a
///   backend handed over STARTED, the caller's to close: `backend_replaced` at the next start is their end, where a
///   facade clears what it keeps per connection id -- the next generation's ids start again at 1.
/// In the first three, whatever a facade keeps per connection ends at connection 0's close at the latest -- but for a
/// start made from the handler of one of a failed transport's peer closes: connection 0's close is then superseded by
/// that start, never told, `backend_replaced` is the generation's end, and the peers' closes not yet told are told
/// after it, before the next generation's first `connected`. Every close is told under a drain, its hooks after it, and
/// nothing of a connection is told after its close (Huly QB-1284). A transport fails once: `fail_transport()` called
/// again before a start returns tells nothing, on a client as on a server -- connection 0's close is told once.
///
/// `error_code` is read with `code_space` (Huly QB-1284): `peer_transport`, the peer's transport CONNECTION_CLOSE -- a QUIC
/// transport error code (`reason` `transport_error`, or `handshake_failed` for CRYPTO_ERROR + an alert); `peer_application`,
/// the peer's application close (`application_close`); `local_transport`, this side's transport CONNECTION_CLOSE -- the code
/// it wrote (`transport_error`, `handshake_failed` for its alert, `buffer_overflow` / `protocol_error` for a local limit);
/// `local_application`, this side's `close_connection()` / `close()` (`application_close`, the code it gave, told when
/// its CONNECTION_CLOSE was written -- its peer reads that number once the handshake is confirmed, and before that the
/// transport's APPLICATION_ERROR, 0x0c, in its transport space (RFC 9000 section 10.2.3); on a
/// server's connection 0 -- its listener, which writes no frame of its own -- the code `close()` gave, whether or not a
/// peer was there to be sent it, each peer's close telling what its own frame carried); `system`, this
/// side's socket failed -- errno, Winsock's on Windows (`transport_error`: a failed read or write, the loop's kill); `none`,
/// no space told -- `error_code` 0, no code exchanged (an idle timeout, a close no frame carried), or a number only its
/// teller can read (a backend that tells no space, a class's own `fail_transport()`).
struct connection_closed {
    std::uint64_t                   connection_id = 0;
    qb::io::quic::disconnect_reason reason        = qb::io::quic::disconnect_reason::none;
    std::uint64_t                   error_code    = 0;
    /// Why, in words: a received close's, the reason its peer sent when that is text; this side's, the reason the
    /// application gave to `close_connection()` / `close()`, or -- a close this side composes itself -- a fixed phrase
    /// and, where ngtcp2 reported an error, that error's name (`ngtcp2_strerror()`): nothing else of this host. Where
    /// this side writes a CONNECTION_CLOSE, these are the words it carries (Huly QB-1284).
    std::string                    reason_phrase;
    qb::io::quic::close_code_space code_space = qb::io::quic::close_code_space::none; ///< what `error_code` is a code of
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
    /// on. False for a close of the whole stream, whatever its reason (Huly QB-1283).
    bool one_half = false;
};

struct datagram {
    std::uint64_t    connection_id = 0;
    std::string_view payload;
};

/// The peer asked this side to stop sending on stream `id`: its STOP_SENDING, with the code the frame carried (RFC 9000
/// section 19.5; Huly QB-1284). Told when it is received, once per stream, never after the connection's close was told,
/// by a backend that hears it (`backend::tells_received_stop_sending()`: the native one when qb was compiled against
/// the headers of ngtcp2 1.24.0 or later -- fixed at qb's build, the libngtcp2 loaded of that release or later --;
/// otherwise the stop is known only at the stream's close). Nothing of the stream ends here: it stays open, its session
/// registered, the peer's data still delivered on a bidirectional stream. ngtcp2 answers with RESET_STREAM unless
/// every byte this side sent on the stream and its FIN were acknowledged already, and what this side sends on the
/// stream from here is dropped for that stream alone, the connection untouched -- a facade can stop the work that
/// feeds it. The stream's whole close is told as ever, by `stream_closed`: `reset` on this side once both halves ended,
/// with the stop's code unless a reset or a stop of the stream set one before (ngtcp2 keeps the first).
struct peer_stop_sending {
    std::uint64_t connection_id = 0;
    std::uint64_t id            = 0;
    std::uint64_t error_code    = 0;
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

/// The endpoint's events are drained -- after a read, the timer, a call that sends, credits, resets or stops --, its reap
/// done and outside its guard: work that follows a drain goes in its handler, sends included, which
/// `after_dispatch_events()` may not make (Huly QB-1283). A send there drains again, and that drain tells it too. qb's
/// facades settle the streams that sessions taken out of their registry left unended first, then tell their class. What
/// the handler throws is held as the reap's.
struct drained {};

} // namespace qb::io::async::quic::event

namespace qb::io::async::quic {

/// The backend was replaced, or is started again after its close (`set_backend()`, a `connect()` or `listen()` on a closed
/// endpoint): what named its connections is over (Huly QB-1283). No event of `event`: no `on()` is told it, its connections'
/// closes are what a program hears. It is for `endpoint::dispatch(backend_replaced const &) noexcept` alone, which a class
/// derived from `endpoint` itself overrides to clear what it keeps per connection id; qb's facades clear their stream
/// sessions there, `final`. Under a start, a `listen()` or `connect()` made there answers `false`: call it later.
struct backend_replaced {};

} // namespace qb::io::async::quic

#endif // QB_IO_ASYNC_QUIC_EVENTS_H_
