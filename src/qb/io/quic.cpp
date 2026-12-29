/**
 * @file qb/io/quic.cpp
 * @brief Native QUIC backend runtime hooks.
 */

#include <qb/io/quic/backend.h>

#include <qb/io.h>        /* QB_LOG_WARN */
#include <qb/io/crypto.h> // detail::openssl_error_scope

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <qb/system/container/unordered_map.h>
#include <qb/system/container/unordered_set.h>
#include <qb/utility/branch_hints.h>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>

#ifdef QB_HAS_QUIC
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/err.h> // the role's calls answer by the queue alone
#include <openssl/rand.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h> // X509_CHECK_FLAG_* for client hostname verification
#include <qb/io/system/path_octets.h>
#include <qb/io/tcp/ssl/windows_trust.h>
#endif

namespace qb::io::quic {

#ifdef QB_HAS_QUIC
namespace {

#if defined(NGTCP2_CALLBACKS_V3) && NGTCP2_CALLBACKS_VERSION >= NGTCP2_CALLBACKS_V3
#define QB_IO_NGTCP2_HAS_CALLBACKS_V3 1
#else
#define QB_IO_NGTCP2_HAS_CALLBACKS_V3 0
#endif

std::vector<unsigned char>
make_wire_alpn(std::vector<std::string> const &protocols) {
    std::vector<unsigned char> out;
    for (auto const &protocol : protocols) {
        if (protocol.empty() || protocol.size() > 255)
            throw std::invalid_argument("QUIC ALPN entries must be 1..255 bytes long");
        out.push_back(static_cast<unsigned char>(protocol.size()));
        out.insert(out.end(), protocol.begin(), protocol.end());
    }
    if (out.empty())
        throw std::invalid_argument("QUIC requires at least one ALPN protocol");
    return out;
}

#ifdef QB_IO_QUIC_TEST_HOOKS
// Test hooks: the next `failing_random_fills` fills fail as a failing RAND_bytes does; the ALPN NOACK, Huly QB-1275.
std::size_t       failing_random_fills      = 0;
std::size_t       failing_connection_writes = 0; ///< the next writes of a connection fail as ngtcp2's NGTCP2_ERR_NOMEM
bool              answer_alpn_with_noack    = false;
std::uint64_t     connection_ids_taken = 0; ///< the ids a connection made from now on lets its peer give it at once; 0: the library's default
thread_local bool oracle_attempting    = false; ///< the server's oracle is making its own write attempt: no failure is taken

bool
injected_random_failure() noexcept {
    return failing_random_fills > 0 && (--failing_random_fills, true);
}

bool
injected_write_failure() noexcept {
    return !oracle_attempting && failing_connection_writes > 0 && (--failing_connection_writes, true);
}
#else
constexpr bool answer_alpn_with_noack = false;
constexpr bool
injected_random_failure() noexcept {
    return false;
}
constexpr bool
injected_write_failure() noexcept {
    return false;
}
#endif

#ifdef QB_IO_QUIC_TEST_HOOKS
std::optional<std::chrono::steady_clock::time_point> drain_time_given; ///< the time a server's drain reads, when a case gives one

std::chrono::steady_clock::time_point
drain_time() noexcept {
    return drain_time_given ? *drain_time_given : std::chrono::steady_clock::now();
}
#else
inline std::chrono::steady_clock::time_point
drain_time() noexcept {
    return std::chrono::steady_clock::now();
}
#endif

// True when `dest` was filled with CSPRNG bytes; on RAND_bytes failure it is zeroed and false returned (callers fail closed).
bool
fill_random(uint8_t *dest, size_t len) {
    if (len == 0)
        return true;
    if (injected_random_failure() || RAND_bytes(dest, static_cast<int>(len)) != 1) {
        std::memset(dest, 0, len);
        return false;
    }
    return true;
}

void
rand_cb(uint8_t *dest, size_t destlen, const ngtcp2_rand_ctx *) {
    // ngtcp2's rand callback is void-returning (best-effort, non-security-critical
    // randomness such as padding); zeroing on RNG failure is the only option here.
    (void) fill_random(dest, destlen);
}

std::string
cid_key(const uint8_t *data, size_t size) {
    return {reinterpret_cast<const char *>(data), size};
}

std::string
cid_key(ngtcp2_cid const &cid) {
    return cid_key(cid.data, cid.datalen);
}

// What the transport's drain threw once a send had queued its data (Huly QB-1283; a DATAGRAM's too):
// logged, never the send's refusal -- the data is taken, the attempt stays due, and a failure that persists comes back
// from the next drain.
QB_NOINLINE QB_COLD void
log_send_drain_failure([[maybe_unused]] char const *what) noexcept {
    QB_LOG_WARN("[qb-io] a QUIC " << what << " send's drain failed once its data was taken: the send stands"
                                  << " -- the next drain goes on with it, and a failure that persists comes back from there");
}

// Wrap an ngtcp2 C callback so a C++ exception can never unwind through ngtcp2's C frames (UB /
// std::terminate). Our callbacks allocate (`_events.push_back`, `payload.assign`, map inserts) on
// peer-sized data, so bad_alloc under memory pressure is reachable. `guarded<Cb>::call` has the
// SAME signature as Cb (R + A... deduced from the function-pointer non-type parameter), so it drops
// straight into the ngtcp2 callback field; on any throw it returns NGTCP2_ERR_CALLBACK_FAILURE,
// which ngtcp2 turns into a clean connection failure. Mirrors the HTTP/3 guard_callback.
template <auto Cb>
struct guarded;
template <typename R, typename... A, R (*Fn)(A...)>
struct guarded<Fn> {
    static R
    call(A... args) noexcept {
        try {
            return Fn(args...);
        } catch (...) {
            return static_cast<R>(NGTCP2_ERR_CALLBACK_FAILURE);
        }
    }
};

int
fill_new_connection_id(ngtcp2_cid *cid, uint8_t *token, size_t tokenlen, size_t cidlen) {
    uint8_t cidbuf[NGTCP2_MAX_CIDLEN];
    // Fail closed on CSPRNG failure: a predictable connection ID is a
    // linkability problem, and — critically — a predictable stateless reset
    // token lets an off-path attacker forge stateless resets and tear down the
    // connection. Returning NGTCP2_ERR_CALLBACK_FAILURE makes ngtcp2 abort
    // rather than install zeroed security material.
    if (!fill_random(cidbuf, cidlen))
        return NGTCP2_ERR_CALLBACK_FAILURE;
    ngtcp2_cid_init(cid, cidbuf, cidlen);
    if (!fill_random(token, tokenlen))
        return NGTCP2_ERR_CALLBACK_FAILURE;
    return 0;
}

#if QB_IO_NGTCP2_HAS_CALLBACKS_V3
int
new_connection_id_cb(ngtcp2_conn *, ngtcp2_cid *cid, ngtcp2_stateless_reset_token *token, size_t cidlen, void *) {
    return fill_new_connection_id(cid, token->data, sizeof(token->data), cidlen);
}
#else
int
new_connection_id_cb(ngtcp2_conn *, ngtcp2_cid *cid, uint8_t *token, size_t cidlen, void *) {
    return fill_new_connection_id(cid, token, NGTCP2_STATELESS_RESET_TOKENLEN, cidlen);
}
#endif

int
alpn_select_cb(SSL *, const unsigned char **out, unsigned char *outlen, const unsigned char *in, unsigned int inlen, void *arg) {
    auto const          &wire_alpn    = *static_cast<std::vector<unsigned char> const *>(arg);
    const unsigned char *selected     = nullptr;
    unsigned char        selected_len = 0;
    if (SSL_select_next_proto(const_cast<unsigned char **>(&selected), &selected_len, wire_alpn.data(),
                              static_cast<unsigned int>(wire_alpn.size()), in, inlen)
        != OPENSSL_NPN_NEGOTIATED) {
        return answer_alpn_with_noack ? SSL_TLSEXT_ERR_NOACK : SSL_TLSEXT_ERR_ALERT_FATAL; // RFC 9001 §8.1 (Huly QB-1275)
    }
    *out    = selected;
    *outlen = selected_len;
    return SSL_TLSEXT_ERR_OK;
}

ngtcp2_conn *
get_conn_cb(ngtcp2_crypto_conn_ref *ref) {
    return *static_cast<ngtcp2_conn **>(ref->user_data);
}

// ngtcp2 1.23 deprecated `ngtcp2_conn_get_scid`, `_get_expiry`, `_get_max_data_left`, `_get_tls_alert` and `_get_ccerr`
// for the const `*2` spellings; FindNgtcp2 pins no minimum, so select at COMPILE TIME. NGTCP2_VERSION_NUM is 0xMMmmpp; 1.23.0 == 0x011700.
#if defined(NGTCP2_VERSION_NUM) && NGTCP2_VERSION_NUM >= 0x011700
inline std::size_t
conn_get_scid(const ngtcp2_conn *conn, ngtcp2_cid *dest) noexcept {
    return ngtcp2_conn_get_scid2(conn, dest);
}
inline ngtcp2_tstamp
conn_get_expiry(const ngtcp2_conn *conn) noexcept {
    return ngtcp2_conn_get_expiry2(conn);
}
inline std::uint64_t
conn_get_max_data_left(const ngtcp2_conn *conn) noexcept {
    return ngtcp2_conn_get_max_data_left2(conn);
}
const auto conn_get_tls_alert = &ngtcp2_conn_get_tls_alert2; // not constexpr: a DLL import has no constant address
const auto conn_get_ccerr     = &ngtcp2_conn_get_ccerr2;
#else
inline std::size_t
conn_get_scid(ngtcp2_conn *conn, ngtcp2_cid *dest) noexcept {
    return ngtcp2_conn_get_scid(conn, dest);
}
inline ngtcp2_tstamp
conn_get_expiry(ngtcp2_conn *conn) noexcept {
    return ngtcp2_conn_get_expiry(conn);
}
inline std::uint64_t
conn_get_max_data_left(ngtcp2_conn *conn) noexcept {
    return ngtcp2_conn_get_max_data_left(conn);
}
const auto conn_get_tls_alert = &ngtcp2_conn_get_tls_alert; // not constexpr: a DLL import has no constant address
const auto conn_get_ccerr     = &ngtcp2_conn_get_ccerr;
#endif
using enum disconnect_reason;                                        // the close paths below name the reasons unqualified
disconnect_reason received_close_reason(ngtcp2_conn *conn) noexcept; // the end of the file (Huly QB-1275, QB-1284)
close_code_space  received_close_space(ngtcp2_conn *conn) noexcept;  // the end of the file (Huly QB-1284)
std::string_view  received_close_phrase(ngtcp2_conn *conn) noexcept; // the peer's reason when it is text: the end of the file
std::chrono::steady_clock::time_point
to_time_point(ngtcp2_tstamp ts, std::chrono::steady_clock::time_point base) {
    if (ts == UINT64_MAX)
        return std::chrono::steady_clock::time_point::max();
    return base + std::chrono::nanoseconds(ts);
}

/// Room for `more` elements past the end of `items`, grown as a push grows it (twice the capacity at least): pushes
/// into it then allocate nothing -- what comes in moves in whole or not at all (Huly QB-1283).
template <typename T>
void
make_room(std::vector<T> &items, std::size_t more) {
    if (items.capacity() - items.size() < more)
        items.reserve(std::max(items.size() + more, 2 * items.capacity()));
}

// What the native backend moves between its lists -- a server's packets and events, a close's event -- moves without
// throwing: a vector's insert then fails at its allocation only, before anything moved. A packet's copy of its two
// endpoints let MSVC's insert move the new packets in first and then fail copying the old ones -- a connection got its
// packets back hollow -- and made every growth of a packet list copy each payload (Huly QB-1283).
static_assert(std::is_nothrow_move_constructible_v<packet> && std::is_nothrow_move_assignable_v<packet>);
static_assert(std::is_nothrow_move_constructible_v<backend_event>);

// The oracle of a server's turn (Huly QB-1284), compiled only where its builder asked for it by name: qb-io's hooks
// variant, which qb's QUIC suites link, and qb-io itself under QB_TESTS_QUIC_SERVER_ORACLE (cmake/qbFunctions.cmake).
// No build type compiles it. See checked_native_backend, below the class.
#if defined(QB_IO_QUIC_TEST_HOOKS) && !defined(QB_IO_QUIC_SERVER_ORACLE)
#define QB_IO_QUIC_SERVER_ORACLE 1
#endif
#ifdef QB_IO_QUIC_SERVER_ORACLE
#define QB_IO_QUIC_VISITED() ++_children_visited // the listener's own count (the cost cases)
#else
#define QB_IO_QUIC_VISITED() static_cast<void>(0)
#endif

class native_backend final : public backend {
    struct queued_stream {
        std::uint64_t          stream_id = 0;
        std::vector<std::byte> data;
        std::uint64_t          offset      = 0;
        std::size_t            sent_offset = 0;
        bool                   fin         = false;
    };

    struct queued_datagram {
        std::uint64_t          id = 0;
        std::vector<std::byte> data;
    };

    settings                                        _config;
    stats                                           _stats;
    std::vector<std::string>                        _alpn;
    std::vector<unsigned char>                      _wire_alpn;
    std::deque<queued_stream>                       _pending_streams;
    std::deque<queued_stream>                       _inflight_streams;
    std::deque<queued_datagram>                     _pending_datagrams;
    qb::unordered_map<std::uint64_t, std::uint64_t> _inflight_datagrams;
    qb::unordered_map<std::uint64_t, std::uint64_t> _next_stream_offsets;
    qb::unordered_map<std::uint64_t, bool>          _stream_fin_seen;
    std::vector<std::uint64_t>       _reset_here;  ///< the streams a call of ours reset, by id, until ngtcp2 closes them (QB-1284)
    qb::unordered_set<std::uint64_t> _peer_opened; ///< the peer's streams ngtcp2 called stream_open for, until it closes them
    qb::unordered_map<std::uint64_t, std::unique_ptr<native_backend>> _server_connections;
    qb::unordered_map<std::string, std::uint64_t>                     _server_cid_index;
    std::vector<ngtcp2_cid>                                           _scid_scratch;    // reused by reconcile_server_cids (no per-packet alloc)
    std::vector<std::string>                                          _cid_key_scratch; // reused by reconcile_server_cids (no per-packet alloc)
    std::vector<std::uint64_t>                                        _server_closed_connections;
    std::uint64_t                                                     _queued_stream_bytes    = 0;
    std::uint64_t                                                     _queued_stream_frames   = 0;
    std::uint64_t                                                     _queued_datagram_bytes  = 0;
    std::uint64_t                                                     _queued_datagram_frames = 0;
    std::uint64_t                                                     _held_datagram_frames   = 0;
    std::uint64_t                                                     _held_datagram_bytes    = 0;
    std::uint64_t                                                     _held_datagrams_since   = 0;
    std::uint64_t                                                     _next_datagram_id       = 1;
    std::uint64_t                                                     _connection_id          = 0;
    std::uint64_t                                                     _next_connection_id     = 1;
    std::vector<packet>                                               _packets;
    std::vector<backend_event>                                        _events;
    qb::io::endpoint                                                  _local{"0.0.0.0", 0};
    qb::io::endpoint                                                  _remote;
    tls_config                                                        _server_tls;
    std::string                                                       _local_cid_key;
    std::string                                                       _original_dcid_key;
    /// CID keys this child currently owns in the PARENT's `_server_cid_index`, as installed by `reconcile_server_cids` from
    /// ngtcp2's ACTIVE (non-retired) SCID set. Kept so reconcile can remove the ones ngtcp2 has since retired — see the note
    /// there. Excludes `_local_cid_key` / `_original_dcid_key`, which the accept path owns and which must outlive CID rotation.
    std::vector<std::string> _indexed_scid_keys;
    // Address-validation Retry (RFC 9000 §8.1). PARENT: a stable secret keys the retry tokens it generates and later verifies.
    // CHILD: when the connection was accepted only after a validated Retry token, carry the recovered original DCID (from the
    // token) + the retry SCID we issued, so accept_server_connection sets original_dcid/retry_scid in the transport params.
    std::array<std::uint8_t, 32>          _retry_secret{};
    bool                                  _retry_secret_ready = false;
    bool                                  _has_retry_context  = false;
    ngtcp2_cid                            _retry_odcid{};
    ngtcp2_cid                            _retry_scid{};
    std::chrono::steady_clock::time_point _base       = std::chrono::steady_clock::now();
    ngtcp2_conn                          *_conn       = nullptr;
    ngtcp2_crypto_ossl_ctx               *_crypto_ctx = nullptr;
    SSL_CTX                              *_ssl_ctx    = nullptr;
    SSL                                  *_ssl        = nullptr;
    ngtcp2_crypto_conn_ref                _conn_ref{};
    bool                                  _server                = false;
    bool                                  _server_parent         = false;
    bool                                  _accepting_connections = true;
    bool                                  _started               = false;
    bool                                  _ever_started          = false; ///< a start got past its validation
    bool                                  _closing               = false;
    bool                                  _close_event_queued    = false;
    /// The position in `_events` of a close queued ahead of its frame (the ALPN check's), until its frame leaves, the
    /// events are drained or the backend starts again: the event unwritten() zeroes if no frame leaves (Huly QB-1284).
    std::optional<std::size_t> _close_queued_ahead;
    struct lost_close {
        disconnect_reason    why     = disconnect_reason::none;
        std::uint64_t        code    = 0;
        close_code_space     space   = close_code_space::none; ///< what `code` is a code of (Huly QB-1284)
        std::array<char, 96> text    = {};
        std::size_t          length  = 0;
        bool                 pending = false;

        [[nodiscard]] std::string_view
        view() const noexcept {
            return {text.data(), length};
        }
    } _lost_close;                   ///< a close whose event could not be made (`keep_lost_close()`)
    bool _transport_pending = false; // a read- or credit-triggered writer attempt is due; this does not promise positive output
    // Chunks of the streams ngtcp2 refused for lack of their own flow-control credit, in stream order,
    // out of the writer's way until extend_max_stream_data_cb reports the peer raised that credit.
    qb::unordered_map<std::uint64_t, std::deque<queued_stream>> _credit_blocked_streams;

    [[nodiscard]] std::string
    negotiated_alpn() const {
        if (!_ssl)
            return {};
        const unsigned char *data = nullptr;
        unsigned int         len  = 0;
        SSL_get0_alpn_selected(_ssl, &data, &len);
        if (!data || len == 0)
            return {};
        return {reinterpret_cast<const char *>(data), len};
    }

public:
    native_backend() {
        if (ngtcp2_crypto_ossl_init() != 0)
            throw std::runtime_error("ngtcp2 OpenSSL crypto initialization failed");
    }

    ~native_backend() override {
        free_native();
    }

    /// The TLS session and the ngtcp2 connection, whole or as far as a refused start made them; none is left.
    void
    free_native() noexcept {
        if (auto *const ssl = std::exchange(_ssl, nullptr)) {
            SSL_set_app_data(ssl, nullptr);
            SSL_free(ssl);
        }
        if (auto *const ctx = std::exchange(_ssl_ctx, nullptr))
            SSL_CTX_free(ctx);
        if (auto *const conn = std::exchange(_conn, nullptr))
            ngtcp2_conn_del(conn);
        if (auto *const crypto = std::exchange(_crypto_ctx, nullptr))
            ngtcp2_crypto_ossl_ctx_del(crypto);
    }

    void
    configure(settings const &config) override {
        _config = config;
    }

    void
    start_server(qb::io::endpoint const &local, std::vector<std::string> const &alpn_protocols, tls_config const &tls) override {
        refuse_a_second_start();
        // Validated, and every copy made, before any member changes: a start its validation -- or an allocation --
        // refused leaves the backend as it was -- a server's state left behind routed a later client start's reads to
        // the accept path (Huly QB-1283) --, and nothing throws past its flag.
        auto wire_alpn = make_wire_alpn(alpn_protocols);
        validate_server_tls_config(tls);
        auto alpn              = alpn_protocols;
        auto server_tls        = tls;
        _ever_started          = true; // valid: from here the backend serves this start
        _server                = true;
        _server_parent         = true;
        _accepting_connections = true;
        _local                 = local;
        _alpn                  = std::move(alpn);
        _wire_alpn             = std::move(wire_alpn);
        _server_tls            = std::move(server_tls);
        _closing               = false;
        _close_event_queued    = false;
        _close_queued_ahead.reset();
        _reset_here.clear();
        _peer_opened.clear();
        _lost_close.pending = false;
        _transport_pending  = false;
        _started            = true;
    }

    void
    start_client(qb::io::endpoint const &local, qb::io::endpoint const &remote, std::vector<std::string> const &alpn_protocols,
                 tls_config const &tls) override {
        refuse_a_second_start();
        auto wire_alpn = make_wire_alpn(alpn_protocols); // validated before any member changes
        _server        = false;
        _local         = local;
        _remote        = remote;
        _moves.reset();
        _alpn      = alpn_protocols;
        _wire_alpn = std::move(wire_alpn);
        try {
            make_ssl_context(tls, false);
            make_client_connection();
        } catch (...) {
            free_native(); // nothing half-built is kept, and the start does not count (Huly QB-1284)
            throw;
        }
        _ever_started = true;
        ngtcp2_conn_set_tls_native_handle(_conn, _crypto_ctx);
        _closing            = false;
        _close_event_queued = false;
        _lost_close.pending = false;
        _reset_here.clear();
        _peer_opened.clear();
        _transport_pending        = false;
        _started                  = true;
        _stats.active_connections = 1;
        // The start counts from here, a second one refused: what its first write throws -- an allocation -- is no refusal of
        // the start. The write stays due, and the first drain of packets makes it, or throws in its turn (Huly QB-1284: thrown
        // from here, the program was told of no start and could make no other on this backend).
        try {
            drain_transport();
        } catch (...) {
            // due: `wants_write()` says so
        }
    }

    void
    on_udp_datagram(packet_view datagram) override {
        if (_server_parent) {
            if (auto *connection = find_or_accept_server_connection(datagram)) {
                access(*connection)->on_udp_datagram(datagram);
                // Reading the packet may have made ngtcp2 issue fresh Source Connection IDs (via
                // new_connection_id_cb) that the peer can migrate to. Index the child's CURRENT SCID
                // set so a later packet carrying a rotated DCID still routes to this connection
                // instead of missing the index and being mis-accepted as a brand-new connection.
                reconcile_server_cids(connection);
            }
            return;
        }
        if (_conn)
            take_what_the_read_told(read(datagram), datagram.payload.size());
    }

    /// `datagram`, given to the library: its answer. By reference: inlined or not, a view passed by value copies two endpoints a packet.
    QB_GNU_ALWAYS_INLINE int
    read(packet_view const &datagram) {
        ngtcp2_path_storage ps;
        ngtcp2_path_storage_init(&ps, reinterpret_cast<const ngtcp2_sockaddr *>(&datagram.local.sa_), datagram.local.len(),
                                 reinterpret_cast<const ngtcp2_sockaddr *>(&datagram.remote.sa_), datagram.remote.len(), nullptr);
        ngtcp2_pkt_info pi{};
        const auto      now = timestamp(std::chrono::steady_clock::now());
        return ngtcp2_conn_read_pkt(connection_for_update(), &ps.path, &pi, reinterpret_cast<const uint8_t *>(datagram.payload.data()),
                                    datagram.payload.size(), now);
    }

    QB_GNU_ALWAYS_INLINE void
    take_what_the_read_told(int rv, std::size_t size) {
        if (rv == 0) {
            ++_stats.packets_received;
            _stats.bytes_received += size;
        } else if (rv == NGTCP2_ERR_CLOSING || rv == NGTCP2_ERR_DRAINING) {
            queue_close_event(received_close_reason(_conn), conn_get_ccerr(_conn)->error_code, received_close_phrase(_conn), // as sent
                              received_close_space(_conn));
        } else {
            write_connection_close(rv, "QUIC packet read failed"); // a literal: a text built first could fail before the close
        }
        update_stats();
        _transport_pending = _conn && _started && !_closing;
    }

    void
    on_timeout(std::chrono::steady_clock::time_point now) override {
        if (_server_parent) {
            // Read any pending expiry before choosing the connections due at now. A direct backend user
            // can run a timer between a read and a drain. ngtcp2 wants the expiry handled when due (ngtcp2.h of 1.26.0,
            // ngtcp2_conn_get_expiry2() and ngtcp2_conn_handle_expiry(), 4765-4794), and a connection changes under
            // its own calls only (Huly QB-1284). Taken out of the heap first, so a connection still due after its
            // service -- a kept close -- is served once a pass; each served, the first failure going on after the
            // last: stopped at it, the connections after it waited for the next pass (Huly QB-1283).
            refresh_expiries();
            native_backend *due = nullptr, *last = nullptr;
            while (!_deadline_heap.empty() && _deadline_heap.front()->_deadline <= now) {
                native_backend &child = *_deadline_heap.front();
                deadline_heap_remove(child);
                (last ? last->_due_next : due) = &child;
                last                           = &child;
            }
            std::exception_ptr failed;
            for (native_backend *child = due; child;) {
                native_backend *const next = std::exchange(child->_due_next, nullptr);
                QB_IO_QUIC_VISITED();
                try {
                    access(*child)->on_timeout(now); // settled after: back in the heap at its new deadline
                } catch (...) {
                    if (!failed)
                        failed = std::current_exception();
                }
                child = next;
            }
            if (failed)
                std::rethrow_exception(failed);
            return;
        }
        if (!_conn)
            return;
        // Not marked here. A timeout or a failure queues or keeps a close, whose deadline is qb's own. Else the writer below
        // marks first. It returns before its mark only once the connection has stopped, and one that has stopped has a close queued or
        // kept (check_server_invariants() holds it): settle() refreshes that one all the same.
        // `now` is the caller's, the one time not read here: sampled before the start, it is held at the last time the library was given. The
        // library asserts that its time does not go back, and one before `_base` would be read as a huge one.
        auto rv = ngtcp2_conn_handle_expiry(_conn, std::max(timestamp(std::max(now, _base)), ngtcp2_conn_get_timestamp(_conn)));
        if (rv == NGTCP2_ERR_IDLE_CLOSE) {
            queue_close_event(disconnect_reason::idle_timeout, 0, "QUIC idle timeout");
        } else if (rv < 0) {
            write_connection_close(rv, "QUIC timeout handling failed");
        }
        update_stats();
        drain_transport();
    }

    std::chrono::steady_clock::time_point
    next_timeout() const override {
        // A close kept without its event -- a connection's, a listener's own --: due at once, told by the next drain
        // (Huly QB-1283: a listener's was never due, the connections' deadlines answering for it).
        if (_lost_close.pending) [[unlikely]]
            return _base;
        if (_server_parent) {
            refresh_expiries(); // const, and it moves the heap: what is kept is brought up to date, nothing a caller can tell
            return _deadline_heap.empty() ? std::chrono::steady_clock::time_point::max() : _deadline_heap.front()->_deadline;
        }
        if (!_conn)
            return std::chrono::steady_clock::time_point::max();
        // Once its close is queued: due at once while that close waits to be drained -- a close a start's own first
        // flush queued is followed by no drain of its events, and nothing else would tell it (Huly QB-1283) --,
        // then none: on_timeout() has nothing left to do -- ngtcp2's expiry stays in the past after an idle
        // close, and an endpoint re-arming at it spun its loop until the program closed or connected again.
        if (_close_event_queued)
            return _events.empty() ? std::chrono::steady_clock::time_point::max() : _base;
        return to_time_point(conn_get_expiry(_conn), _base);
    }

    bool
    wants_write() const noexcept override {
        if (_server_parent) // its own packets, or a connection's: counted as they settle (Huly QB-1284)
            return !_packets.empty() || _children_wanting > 0;
        // Queued data is not a reason to write: every queue was offered to ngtcp2 when it was filled,
        // and what is left waits for credit, the congestion window or pacing -- a read, a credit grant
        // or the timer makes the next attempt due.
        return _transport_pending || !_packets.empty();
    }

    std::vector<packet>
    drain_packets() override {
        if (_server_parent) {
            // The connections due at this drain's time (one clock read) get the write attempt every connection got
            // when a drain walked them all -- what ngtcp2 sends once a time has passed goes out at the first drain
            // after it, timer pass or not --, never ngtcp2_conn_handle_expiry(): the timer pass keeps that. Taken out
            // of the heap first, then each settled back with a write attempt owed: one attempt a drain, a connection
            // still due after it attempted again at the next drain (Huly QB-1284).
            // A connection with a deferred deadline is already on the ready list, with an unconditional
            // write attempt pending. Its old key cannot cancel that attempt or add a second one. The writer
            // settles the new key, so do not sample it just before running the writer.
            const auto      now = drain_time();
            native_backend *due = nullptr, *last = nullptr;
            while (!_deadline_heap.empty() && _deadline_heap.front()->_deadline <= now) {
                native_backend &child = *_deadline_heap.front();
                deadline_heap_remove(child);
                (last ? last->_due_next : due) = &child;
                last                           = &child;
            }
            for (native_backend *child = due; child;) {
                native_backend *const next = std::exchange(child->_due_next, nullptr);
                child->_attempt_owed       = true;
                settle(*child); // back in the heap, and in the list of the connections that have work
                child = next;
            }
#ifdef QB_IO_QUIC_SERVER_ORACLE
            _oracle_drain_time = now;
            ++_oracle_drains;
            _oracle_drain_check    = true;
            _oracle_unlisted_check = true;
#endif
            // The connections that have work, in the order they got it (Huly QB-1284).
            for (native_backend *child = _ready_head; child;) {
                native_backend *const next = child->_ready_next; // its settle() may unlink it, never another one
                QB_IO_QUIC_VISITED();
                std::vector<packet> packets;
                if (!child->_packets.empty() && !child->_transport_pending && !child->_attempt_owed) {
                    // A send, a timer pass or a close may already have produced packets. They can move on their own
                    // only if no read or credit requested another write and no reset, stop or deadline owes one.
                    packets.swap(child->_packets);
                    settle_work(*child);
                } else {
#ifdef QB_IO_QUIC_SERVER_ORACLE
                    child->_oracle_attempted_in = _oracle_drains;
#endif
                    packets = access(*child)->drain_packets();
                }
                try {
                    // Index the child's CURRENT SCID set NOW -- the child's drain_transport() above is
                    // the very call inside which ngtcp2 mints fresh Source Connection IDs and writes the
                    // NEW_CONNECTION_ID frames announcing them. Reconciliation used to run only after an
                    // INBOUND datagram routed to the child, so a client that adopted a freshly announced
                    // CID without first sending one more packet on the old one missed _server_cid_index,
                    // fell through to the accept path (where ngtcp2_accept rejects anything that is not
                    // an Initial), and had every subsequent packet silently dropped -- a handshake the
                    // client had completed and the server no longer recognised. OpenSSL's QUIC client
                    // (Debian curl) switches exactly that eagerly and is entitled to: RFC 9000 5.1.1
                    // lets a peer use any active CID the moment it learns it; ngtcp2-based clients keep
                    // ACKing on the old CID first, which is why macOS never reproduced the ~3% loss.
                    // Reconciling here, before the datagrams carrying the announcement are taken from the
                    // child, closes the window structurally: the CID is routable before the peer can have
                    // learnt it, and an allocation refused in it leaves them to the child, which the next
                    // drain serves again -- taken first, they left with ids that nothing routed until the
                    // child had work once more (Huly QB-1284). Cost is nil on the common path -- reconcile
                    // exits after one vector comparison when nothing rotated.
                    reconcile_server_cids(child);
                    if (_packets.empty())
                        _packets.swap(packets);
                    else
                        _packets.insert(_packets.end(), std::make_move_iterator(packets.begin()), std::make_move_iterator(packets.end()));
                } catch (...) {
                    // Not taken -- the ids' or the insert's allocation, before any packet moved: a packet's move cannot throw
                    // (asserted above) --: given back whole for the next drain, never lost -- a
                    // connection's CONNECTION_CLOSE among them --; the child's list was just moved out, and the move
                    // back allocates nothing (Huly QB-1283). Settled: it has work again.
                    child->_packets = std::move(packets);
                    settle(*child);
                    throw;
                }
                child = next;
            }
        }
        _attempt_owed = false; // a connection's: this is the write attempt owed it
        drain_transport();
        auto out = std::move(_packets);
        _packets.clear();
        return out;
    }

    std::vector<backend_event>
    drain_events() override {
        if (_lost_close.pending) [[unlikely]] // queued before the events go: its failure goes on, the endpoint backs off
            queue_close_event(_lost_close.why, _lost_close.code, _lost_close.view(), _lost_close.space);
        if (_server_parent) {
            // Retire each closed connection's CID entries through the keys the child already
            // records, not by sweeping the whole index looking for its id. The index holds every
            // live connection's CIDs, so a scan-by-value costs O(active connections) per close —
            // a permanent tax on a server with connection churn, and a multi-second event-loop
            // stall when many connections close at once (graceful shutdown, or a partition
            // expiring every idle timer in the same turn).
            //
            // The child's key set is exactly complete: `_server_cid_index` is written in only
            // two places — `reconcile_server_cids` (which keeps `_indexed_scid_keys` mirroring
            // precisely what it emplaced) and the accept path: `_local_cid_key`, `_original_dcid_key` and
            // the first key a child may keep. The `it->second == id` guard is kept so a CID that happens to
            // collide with another connection's entry is left alone, exactly as before.
            // Only those a drain told: one refused memory as it gathered kept what it had -- the closes it listed among it, all of
            // them, so the last one answers for the list --, and this one tells them, their connections still there for a handler.
            if (!_server_closed_connections.empty() && !keeps_the_close_of(_server_closed_connections.back())) {
                for (auto id : _server_closed_connections) {
                    auto conn_it = _server_connections.find(id);
                    if (conn_it == _server_connections.end()) [[unlikely]]
                        continue; // never: the list names a held, marked child once (its gather; the oracle holds it) -- skipped all the same
                    erase_listed(conn_it);
                }
                _server_closed_connections.clear();
            }

            // After what the list holds -- connection 0's close, a refused gather's events --, the whole ordered below.
            // The connections that have work only, in the order they got it (Huly QB-1284).
            for (native_backend *child = _ready_head; child;) {
                native_backend *const next = child->_ready_next; // its settle() may unlink it, never another one
                QB_IO_QUIC_VISITED();
                std::vector<backend_event> events;
                if (!child->close_told_last()) [[likely]] {
                    // No close to tell: its events are all that leaves it. Its statistics and its deadline read none of them.
                    events.swap(child->_events);
                    settle_work(*child);
                } else
                    events = access(*child)->drain_events();
                if (events.empty()) {
                    child = next;
                    continue;
                }
                const auto closes = static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [](backend_event const &event) {
                    return event.type == backend_event::kind::connection_closed;
                }));
                // Room for all of them first, then the moves, which cannot fail: an allocation that fails gives the
                // child its events back whole, for the next drain. Pushed one by one, a push that failed lost the rest
                // of the child's events -- received bytes, its close --, and a close that failed to be recorded left
                // the child among the connections, never erased (Huly QB-1283).
                const bool whole = _events.empty(); // the first list goes as it is: no copy of it, no room to make
                try {
                    if (!whole)
                        make_room(_events, events.size());
                    make_room(_server_closed_connections, closes);
                } catch (...) {
                    child->_events = std::move(events);
                    settle(*child); // its events back: its deadline with them (a close queued: due at once), and its work
                    throw;
                }
                child->_held_datagram_frames = 0; // they leave it
                for (auto &event : events) {
                    event.connection_id = child->_connection_id;
                    if (event.type == backend_event::kind::connection_closed && !child->_close_listed) {
                        _server_closed_connections.push_back(child->_connection_id);
                        child->_close_listed = true; // marked where it is listed: no reader scans the list
                        settle(*child);              // its statistics leave the listener's
                    }
                    if (!whole)
                        _events.push_back(std::move(event));
                }
                if (whole)
                    _events.swap(events);
                child = next;
            }
            told_in_the_order_of_their_ids(_events);
        }
        auto out = std::move(_events);
        _events.clear();
        _held_datagram_frames = 0;
        _close_queued_ahead.reset(); // told: its event is the endpoint's now
        return out;
    }

    std::uint64_t
    open_stream(stream_direction direction) override {
        return open_stream(0, direction);
    }

    std::uint64_t
    open_stream(std::uint64_t connection_id, stream_direction direction) override {
        if (_server_parent) { // a child it holds -- live, closing, draining, its close listed or told -- takes it, inert if not up
            const bool sole = connection_id == 0 && _server_connections.size() == 1;                        // id 0 alone names the sole child
            const auto it   = sole ? _server_connections.begin() : _server_connections.find(connection_id); // never another one
            if (it != _server_connections.end()) // held until the drain after its close erases it, its ngtcp2 connection too
                return access(*it->second)->open_stream(0, direction);
            throw std::runtime_error("Cannot open a QUIC stream on an unknown connection"); // no child held (Huly QB-1284)
        }
        if (names_another_connection(connection_id)) // a client's, or a child's: one connection, 0 or its own id names it
            throw std::runtime_error("Cannot open a QUIC stream on an unknown connection");
        if (!_conn)
            throw std::runtime_error("Cannot open a QUIC stream before a connection exists");
        int64_t    stream_id = -1;
        const auto rv        = direction == stream_direction::bidirectional
                                   ? ngtcp2_conn_open_bidi_stream(connection_for_update(), &stream_id, nullptr)
                                   : ngtcp2_conn_open_uni_stream(connection_for_update(), &stream_id, nullptr);
        if (rv != 0)
            throw std::runtime_error("ngtcp2 stream open failed with " + std::to_string(rv));
        return static_cast<std::uint64_t>(stream_id);
    }

    void
    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) override {
        if (_server_parent) {
            if (auto *connection = server_connection(connection_id))
                access(*connection)->send_stream_data(0, stream_id, data, fin);
            return;
        }
        if (names_another_connection(connection_id))
            return; // an id naming no connection of this one acts on nothing (Huly QB-1284)
        if (_closing)
            return;
        if (_config.max_pending_stream_frames > 0 && _queued_stream_frames >= _config.max_pending_stream_frames) {
            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC stream TX frame queue limit exceeded");
            return;
        }
        if (_config.max_pending_stream_bytes > 0
            && data.size() > _config.max_pending_stream_bytes - std::min(_queued_stream_bytes, _config.max_pending_stream_bytes)) {
            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC stream TX byte queue limit exceeded");
            return;
        }
        auto         &next_offset = _next_stream_offsets[stream_id];
        queued_stream item;
        item.stream_id = stream_id;
        item.data.assign(data.begin(), data.end());
        item.offset     = next_offset;
        item.fin        = fin;
        const auto size = item.data.size();
        // Counted once queued: a queue that cannot take the chunk (an allocation) throws with nothing taken -- the
        // send's refusal -- and counted before, its bytes and its offset were never given back (Huly
        // QB-1283).
        if (!_credit_blocked_streams.empty()) [[unlikely]] {
            if (auto parked = _credit_blocked_streams.find(stream_id); parked != _credit_blocked_streams.end()) {
                parked->second.push_back(std::move(item)); // behind its stream's refused chunks
                taken_stream_chunk(next_offset, size);
                return;
            }
        }
        _pending_streams.push_back(std::move(item));
        taken_stream_chunk(next_offset, size);
        try {
            drain_transport();
        } catch (...) {
            // The data is taken: what its drain throws is not the send's refusal. The attempt stays due -- the next
            // drain_packets() writes it, and a failure that persists comes back from that drain (Huly QB-1283: held for
            // the next drain_packets(), it cost that drain every packet and event, and a server's loop over its
            // connections).
            _transport_pending = _started && !_closing;
            log_send_drain_failure("stream");
        }
    }

    void
    taken_stream_chunk(std::uint64_t &next_offset, std::size_t size) noexcept {
        next_offset += size;
        _queued_stream_bytes += size;
        ++_queued_stream_frames;
    }

    void
    extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) override {
        if (_server_parent) {
            if (auto *child = server_connection(connection_id)) {
                if (const auto rv = child->grant_credit(stream_id, bytes); rv != 0) [[unlikely]] {
                    access(*child)->write_connection_close(rv, "QUIC stream flow-control credit update failed");
                } else if (!child->_expiry_link || !child->_counted_wants) {
                    // A credit changes neither statistics nor RTT. When a read already left this connection
                    // counted as ready to write, its deadline deferred, the listener has no work. A reset or a
                    // stop defers the deadline too, and is not counted: the credit is (Huly QB-1284).
                    settle(*child);
                }
            }
            return;
        }
        if (!names_another_connection(connection_id)) {
            if (const auto rv = grant_credit(stream_id, bytes); rv != 0)
                write_connection_close(rv, "QUIC stream flow-control credit update failed");
        }
    }

    int
    grant_credit(std::uint64_t stream_id, std::uint64_t bytes) noexcept {
        if (!_conn || bytes == 0)
            return 0;
        const auto id = static_cast<int64_t>(stream_id);
        const auto rv = ngtcp2_conn_extend_max_stream_offset(connection_for_update(), id, bytes);
        // A stream this side opened one-way receives nothing. The library returns zero for a stream
        // already gone, which still earns the connection its credit (QB-1283).
        if (rv != 0)
            return rv == NGTCP2_ERR_INVALID_ARGUMENT ? 0 : rv;
        ngtcp2_conn_extend_max_offset(_conn, bytes);
        _transport_pending = _started && !_closing;
        return 0;
    }

    void
    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) override {
        if (_server_parent) {
            if (auto *connection = server_connection(connection_id))
                access_to_end_a_stream(*connection)->reset_stream(0, stream_id, application_error_code);
            return;
        }
        if (names_another_connection(connection_id) || close_told_last())
            return; // an id naming no connection of this one acts on nothing; nothing is told after its close (Huly QB-1284)
        // One stream, one whole close. A stream that closed had it -- told, or waiting among the events: a session can end
        // on the last data of a stream closed in the same read --, one a call of ours reset had it at that call, and an id
        // never opened has none to tell: nothing left to end, what was sent there since is dropped (Huly QB-1284).
        // The mark's place is looked for once: it says whether a call of ours reset the stream, and where its mark goes
        // (Huly QB-1310).
        std::vector<std::uint64_t>::iterator mark;
        if (_conn && (!holds_stream(stream_id) || is_mark_of(mark = reset_mark(stream_id), stream_id))) {
            erase_queued_stream_data(stream_id);
            return;
        }
        // Every allocation first -- the close's event, the mark --, then the act, which has none: a reset that throws did
        // nothing and can be made again. Made last, the event that failed was told by nobody: the stream was reset, and
        // marked as told (Huly QB-1284).
        queue_stream_close_event(stream_id, stream_close_reason::reset, application_error_code, "stream reset");
        if (_conn) {
            try {
                // Its whole close is told: nothing more of it until ngtcp2 closes it, which erases the mark.
                if (mark == _reset_here.end()) [[likely]]
                    _reset_here.push_back(stream_id); // streams reset in the order they were opened: no search, no call
                else
                    _reset_here.insert(mark, stream_id);
            } catch (...) {
                _events.pop_back();
                throw;
            }
            (void) ngtcp2_conn_shutdown_stream(connection_for_update(), 0, static_cast<int64_t>(stream_id), application_error_code);
        }
        _attempt_owed = true; // its RESET_STREAM and STOP_SENDING wait in the library for a write (Huly QB-1284)
        erase_queued_stream_data(stream_id);
    }

    void
    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) override {
        if (_server_parent) {
            if (auto *connection = server_connection(connection_id))
                access_to_end_a_stream(*connection)->stop_stream(0, stream_id, application_error_code);
            return;
        }
        if (names_another_connection(connection_id) || close_told_last())
            return; // an id naming no connection of this one acts on nothing; nothing is told after its close (Huly QB-1284)
        // Nor after the stream's whole close, where nothing is left to stop: it closed, a call of ours reset it, or it was
        // never opened -- as a reset (Huly QB-1284).
        if (_conn && (!holds_stream(stream_id) || reset_here(stream_id)))
            return;
        // The event first, as a reset's: a stop that throws stopped nothing.
        queue_stream_close_event(stream_id, stream_close_reason::stop_sending, application_error_code, "stream stopped",
                                 true); // our read stopped: our sending half goes on
        if (_conn)
            (void) ngtcp2_conn_shutdown_stream_read(connection_for_update(), 0, static_cast<int64_t>(stream_id), application_error_code);
        _attempt_owed = true; // its STOP_SENDING waits in the library for a write (Huly QB-1284)
    }

    void
    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) override {
        if (_server_parent) {
            if (auto *connection = server_connection(connection_id))
                access(*connection)->send_datagram(0, data);
            return;
        }
        if (names_another_connection(connection_id))
            return; // an id naming no connection of this one acts on nothing (Huly QB-1284)
        if (_closing || data.empty())
            return;
        // A DATAGRAM the configuration refuses closes the connection as a stream's queue limit does: on the wire
        // (Huly QB-1283: only an event was queued, and the peer learnt of the end by its idle timeout).
        if (!_config.enable_datagrams) {
            close_on_local_failure(disconnect_reason::protocol_error, "QUIC DATAGRAM is not enabled");
            return;
        }
        if (_config.max_datagram_frame_size > 0 && data.size() > _config.max_datagram_frame_size) {
            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC DATAGRAM payload exceeds configured maximum");
            return;
        }
        if (_config.max_pending_datagram_frames > 0 && _queued_datagram_frames >= _config.max_pending_datagram_frames) {
            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC DATAGRAM frame queue limit exceeded");
            return;
        }
        if (_config.max_pending_datagram_bytes > 0
            && data.size() > _config.max_pending_datagram_bytes - std::min(_queued_datagram_bytes, _config.max_pending_datagram_bytes)) {
            close_on_local_failure(disconnect_reason::buffer_overflow, "QUIC DATAGRAM byte queue limit exceeded");
            return;
        }

        queued_datagram item;
        item.id = _next_datagram_id;
        item.data.assign(data.begin(), data.end());
        const auto size = item.data.size();
        // Counted once queued, as a stream's chunk: a queue that cannot take it (an allocation) throws with nothing
        // taken -- the send's refusal --, and counted before, its bytes and its frame were never given back (Huly
        // QB-1283: found by the DATAGRAM half of the allocation sweep).
        _pending_datagrams.push_back(std::move(item));
        ++_next_datagram_id;
        _queued_datagram_bytes += size;
        ++_queued_datagram_frames;
        try {
            drain_transport();
        } catch (...) {
            // The DATAGRAM is taken: what its drain throws is not the send's refusal -- thrown on, the program read a
            // DATAGRAM that went out as refused. The attempt stays due, as a stream send's.
            _transport_pending = _started && !_closing;
            log_send_drain_failure("DATAGRAM");
        }
    }

    void
    close(std::uint64_t application_error_code, std::string_view reason) override {
        // Before any start -- `_server` is a connection that a listener accepted --, no connection to close, nor a close to
        // tell. Asked here: a backend around this one may not tell the endpoint whether it is started (Huly QB-1389).
        if (_ever_started || _server)
            close_all(application_error_code, reason);
    }

    void
    close_all(std::uint64_t application_error_code, std::string_view reason) {
        // What fails on the way -- an allocation building a CONNECTION_CLOSE --: every connection is closed all the
        // same, and the close queued, then the first failure goes on. Unwound from there, a server left its connections
        // after it open and its listener's close unqueued -- the facades never cleared their registry --, and a
        // client's close was never told (Huly QB-1283). Its own event is made first, before anything
        // closes: queued after, it cannot fail; one that cannot be made stops nothing -- every
        // connection closed, its event made again once closed (made first and thrown, it left every
        // connection open).
        std::exception_ptr failed;
        const bool         own  = !_lost_close.pending; // the event prepared is this close's, not a kept one's
        auto               told = try_prepare_close_event(application_close, application_code_given(application_error_code), reason,
                                                          application_space_given(), failed);
        if (_server_parent) {
            for (auto &entry : _server_connections) {
                try {
                    access(*entry.second)->close(application_error_code, reason);
                } catch (...) {
                    if (!failed)
                        failed = std::current_exception();
                }
            }
        }
        auto [code, space] = std::pair{application_code_given(application_error_code), application_space_given()};
        if (!_server_parent && _conn) {
            const auto sent = _stats.packets_sent;
            try {
                write_application_close(application_error_code, reason);
            } catch (...) {
                if (!failed)
                    failed = std::current_exception();
            }
            if (_stats.packets_sent == sent) // its packet not kept -- not written, or its push threw --: no code left
                std::tie(code, space) = unwritten(told, own);
        }
        queue_close_after(std::move(told), application_close, code, reason, space, failed);
        _stats.active_connections = 0;
        _stats.active_streams     = 0;
        _started                  = false;
        if (failed)
            std::rethrow_exception(failed);
    }

    void
    close_connection(std::uint64_t connection_id, std::uint64_t application_error_code, std::string_view reason) override {
        if (_server_parent) {
            if (auto *connection = server_connection(connection_id))
                access(*connection)->close(application_error_code, reason);
            return;
        }
        if (names_another_connection(connection_id))
            return;                                // an id naming no connection of this one closes nothing (Huly QB-1284)
        close_all(application_error_code, reason); // before a start too: told, as 3.3.0 tells it
    }

    stats
    current_stats() const noexcept override {
        if (_server_parent) {
            // The children's part is kept as they move (settle()): the sums over those whose close is not listed, the
            // largest RTT at the heap's top -- what a walk over every child summed here, read in O(1) (Huly QB-1284).
            auto aggregate               = _stats;
            aggregate.active_connections = _server_connections.size() - _server_closed_connections.size();
            aggregate.active_streams     = 0;
            add_counted(aggregate, _children_counted);
            if (!_rtt_heap.empty())
                aggregate.smoothed_rtt_us = std::max(aggregate.smoothed_rtt_us, _rtt_heap.front()->_counted.smoothed_rtt_us);
            return aggregate;
        }
        return _stats;
    }

    std::optional<qb::duration>
    smoothed_rtt(std::uint64_t connection_id) const noexcept override {
        if (_server_parent) { // id 0 names the sole child it holds, as for an open (Huly QB-1284)
            const auto  named = named_connection(connection_id);
            const auto *child = server_connection(named);
            return child ? child->smoothed_rtt(named) : std::nullopt;
        }
        if (!_conn || _closing || connection_id != _connection_id)
            return std::nullopt;
        ngtcp2_conn_info info{};
        ngtcp2_conn_get_conn_info(_conn, &info);
        if (info.smoothed_rtt > static_cast<ngtcp2_duration>(qb::duration::max().count()))
            return std::nullopt;
        return qb::duration{static_cast<qb::duration::rep>(info.smoothed_rtt)};
    }

    bool
    set_accepting_connections(bool accepting) noexcept override {
        if (!_server_parent || !_started || _closing)
            return false;
        _accepting_connections = accepting;
        return true;
    }

private:
    // A child whose close a drain listed is marked there (`_close_listed`) until the drain after erases it: the readers
    // below -- a per-connection call -- read the mark, and the statistics the list's size, never its ids (Huly QB-1284).
    // The list holds a child once: a backend queues one close in its life (queue_prepared_close(), one start), the
    // gather that moves it marks the child, and the next drain erases every listed child before it gathers again.
    native_backend *
    server_connection(std::uint64_t connection_id) noexcept {
        auto it = _server_connections.find(connection_id);
        return it == _server_connections.end() || it->second->_close_listed ? nullptr : it->second.get();
    }

    native_backend const *
    server_connection(std::uint64_t connection_id) const noexcept {
        auto it = _server_connections.find(connection_id);
        return it == _server_connections.end() || it->second->_close_listed ? nullptr : it->second.get();
    }

    /// Whether `connection_id` names another connection than this one -- a client's, or a server's child: 0 and its own id
    /// name it, any other id nothing; an id of the server generation a connector held before it connected names nothing
    /// here (Huly QB-1284).
    [[nodiscard]] bool
    names_another_connection(std::uint64_t connection_id) const noexcept {
        return connection_id != 0 && connection_id != _connection_id;
    }

    /// Mark before entering ngtcp2. A read, a timer, a stream operation or a write can move the expiry
    /// even if the call unwinds. When a write attempt is already pending, the first reader of the deadline
    /// or the write itself will refresh it. The batch includes the final transmit time (QB-1284).
    [[nodiscard]] ngtcp2_conn *
    connection_for_update() noexcept {
        _expiry_dirty = true;
        return _conn;
    }

    /// Whether ngtcp2 holds stream `id`: opened, not closed yet. qb-io gives no stream user data (its own set `_peer_opened`
    /// marks the streams ngtcp2 opened for the peer), so writing null again changes nothing and answers NOT_FOUND for any
    /// other id -- in every ngtcp2 version (Huly QB-1284).
    [[nodiscard]] bool
    holds_stream(std::uint64_t id) noexcept {
        return ngtcp2_conn_set_stream_user_data(_conn, static_cast<int64_t>(id), nullptr) == 0;
    }

    /// Whether a call of ours reset stream `id` -- its whole close told at the call: nothing more is told of it (Huly QB-1284).
    [[nodiscard]] bool
    reset_here(std::uint64_t id) const noexcept {
        return !_reset_here.empty() && id <= _reset_here.back() && std::binary_search(_reset_here.begin(), _reset_here.end(), id);
    }

    /// Where the mark of stream `id` is, or goes: at the end when a program resets its streams in the order it opened them.
    [[nodiscard]] std::vector<std::uint64_t>::iterator
    reset_mark(std::uint64_t id) noexcept {
        return _reset_here.empty() || _reset_here.back() < id ? _reset_here.end()
                                                              : std::lower_bound(_reset_here.begin(), _reset_here.end(), id);
    }

    /// Whether `mark`, the place `reset_mark(id)` gave, holds the mark of stream `id`: what `reset_here(id)` answers,
    /// without a second search (Huly QB-1310).
    [[nodiscard]] bool
    is_mark_of(std::vector<std::uint64_t>::const_iterator mark, std::uint64_t id) const noexcept {
        return mark != _reset_here.end() && *mark == id;
    }

    /// Whether this connection's close is queued (or kept, to be queued): a reset or a stop made after it -- from that
    /// close's handler, before the listener's drain lists it -- queues nothing behind it; the connection's close releases
    /// what waits on its streams (Huly QB-1284; 3.3.0 told their `stream_closed` after the connection's close).
    [[nodiscard]] bool
    close_told_last() const noexcept {
        return _close_event_queued || _lost_close.pending;
    }

    /// The connection a server's id names: 0 alone names the sole child it holds -- as `open_stream()` reads it, so an
    /// open and a reader name the same connection (Huly QB-1284) --, never another one.
    [[nodiscard]] std::uint64_t
    named_connection(std::uint64_t connection_id) const noexcept {
        return connection_id == 0 && _server_connections.size() == 1 ? _server_connections.begin()->first : connection_id;
    }

    // The secret keys every Retry token this listener mints and verifies. Only a successful CSPRNG
    // fill makes it ready: a failure (fill_random zeroes the buffer) is retried on the next Initial,
    // never cached as a predictable key for the life of the listener.
    [[nodiscard]] bool
    ensure_retry_secret() {
        if (!_retry_secret_ready)
            _retry_secret_ready = fill_random(_retry_secret.data(), _retry_secret.size());
        return _retry_secret_ready;
    }

    // Send a Retry (address-validation challenge) for an untokened Initial: mint a fresh SCID, bind a
    // token to (client address, that SCID, the client's original DCID), and queue the Retry on the
    // listener's own packet vector. NO connection state is created — the client must re-send its
    // Initial carrying the token, proving it can receive at its claimed address, before we spend a
    // full handshake (ngtcp2_conn + SSL) on it. This is the anti-spoofed-Initial-flood defense.
    // Without the secret no token can be minted or verified: the Initial is dropped (fail closed) rather
    // than admitted unvalidated; the client's retransmission retries.
    void
    send_retry(packet_view datagram, ngtcp2_pkt_hd const &hd) {
        if (!ensure_retry_secret())
            return;
        std::uint8_t scidbuf[NGTCP2_MIN_INITIAL_DCIDLEN];
        if (!fill_random(scidbuf, sizeof(scidbuf)))
            return;
        ngtcp2_cid retry_scid;
        ngtcp2_cid_init(&retry_scid, scidbuf, sizeof(scidbuf));
        const auto   now = timestamp(std::chrono::steady_clock::now());
        std::uint8_t token[NGTCP2_CRYPTO_MAX_RETRY_TOKENLEN];
        const auto   tokenlen = ngtcp2_crypto_generate_retry_token(token, _retry_secret.data(), _retry_secret.size(), hd.version,
                                                                   reinterpret_cast<const ngtcp2_sockaddr *>(&datagram.remote.sa_),
                                                                   datagram.remote.len(), &retry_scid, &hd.dcid, now);
        if (tokenlen < 0)
            return;
        std::uint8_t buf[NGTCP2_MAX_UDP_PAYLOAD_SIZE];
        const auto   n =
            ngtcp2_crypto_write_retry(buf, sizeof(buf), hd.version, &hd.scid, &retry_scid, &hd.dcid, token, static_cast<std::size_t>(tokenlen));
        if (n < 0)
            return;
        packet pkt;
        pkt.remote = datagram.remote;
        pkt.local  = datagram.local;
        pkt.payload.assign(reinterpret_cast<std::byte *>(buf), reinterpret_cast<std::byte *>(buf + n));
        _packets.push_back(std::move(pkt));
    }

    // A stateless refusal spends no connection/TLS session state. One response no larger than the
    // input datagram is below the unvalidated-address amplification bound, even on repeated input.
    void
    refuse_initial(packet_view datagram) {
        const auto   *bytes = reinterpret_cast<const std::uint8_t *>(datagram.payload.data());
        ngtcp2_pkt_hd hd{};
        if (ngtcp2_accept(&hd, bytes, datagram.payload.size()) != 0)
            return;
        // accept() parses the header but does not check the declared Length against the input.
        const auto header_size = ngtcp2_pkt_decode_hd_long(&hd, bytes, datagram.payload.size());
        if (header_size < 0 || static_cast<std::size_t>(header_size) > datagram.payload.size()
            || hd.len > datagram.payload.size() - static_cast<std::size_t>(header_size) || hd.len < 4 + NGTCP2_HP_SAMPLELEN)
            return;
        std::array<std::uint8_t, NGTCP2_MAX_UDP_PAYLOAD_SIZE> buf{};
        const auto                                            n =
            ngtcp2_crypto_write_connection_close(buf.data(), buf.size(), hd.version, &hd.scid, &hd.dcid, NGTCP2_CONNECTION_REFUSED, nullptr, 0);
        if (n <= 0 || static_cast<std::size_t>(n) > datagram.payload.size())
            return;
        packet pkt;
        pkt.remote = datagram.remote;
        pkt.local  = datagram.local;
        pkt.payload.assign(reinterpret_cast<const std::byte *>(buf.data()), reinterpret_cast<const std::byte *>(buf.data() + n));
        _packets.push_back(std::move(pkt));
    }

    // Index every Source Connection ID the child currently advertises under its connection id, so
    // packets arriving on a rotated / migrated DCID route to it. ngtcp2 caps the active CID set
    // (active_connection_id_limit), so this is a handful of entries. Add-only: a retired CID left in
    // the index still routes to the owning child (which drops it), and drain_events() erases all of a
    // connection's CID entries when it closes — so no stale mapping outlives the connection.
    void
    reconcile_server_cids(native_backend *child) {
        if (!child || !child->_conn)
            return;
        // `conn_get_scid` (ngtcp2's get_scid2) returns only the SCIDs that are NOT RETIRED.
        // This used to emplace that active set and never remove anything, so every CID the peer
        // caused to be rotated out stayed in `_server_cid_index` for the whole life of the
        // connection — and a peer can drive rotation at will with RETIRE_CONNECTION_ID. The index
        // grew without bound on a long-lived connection (only `drain_events()` swept it, at
        // close), and stale entries kept routing retired-DCID packets into ngtcp2 just to be
        // rejected. It also made the function's name a lie: it added, it did not reconcile.
        //
        // Now it reconciles against the keys this child owns. `n` is bounded by the peer's
        // active_connection_id_limit (a handful), so the set difference below is trivially small —
        // and the common per-datagram case, where nothing rotated, exits after one comparison and
        // performs NO hash lookups at all, which is strictly cheaper than the previous
        // unconditional re-emplace of every active CID on every datagram.
        const std::size_t n = conn_get_scid(child->_conn, nullptr);
        if (n == 0)
            return;
        _scid_scratch.resize(n);
        conn_get_scid(child->_conn, _scid_scratch.data());

        // The common case is a stable set in the same order. Compare ngtcp2's connection ids byte for
        // byte, any embedded zero included. Materialize keys only for an actual index update.
        if (std::equal(_scid_scratch.begin(), _scid_scratch.end(), child->_indexed_scid_keys.begin(), child->_indexed_scid_keys.end(),
                       [](ngtcp2_cid const &cid, std::string const &key) {
                           return std::string_view(reinterpret_cast<char const *>(cid.data), cid.datalen) == key;
                       }))
            return;

        _cid_key_scratch.clear();
        _cid_key_scratch.reserve(n);
        for (auto const &cid : _scid_scratch)
            _cid_key_scratch.push_back(cid_key(cid));

        const auto owns = [&](std::string const &key) {
            return key == child->_local_cid_key || key == child->_original_dcid_key
                   || std::find(child->_indexed_scid_keys.begin(), child->_indexed_scid_keys.end(), key) != child->_indexed_scid_keys.end();
        };
        // The new keys first, all of them or none: one refused memory left the keys before it in the index, unknown to the child, which
        // gives its own back when it closes (Huly QB-1284). Nothing after them allocates, and the child's record names them once they are in.
        try {
            for (auto const &key : _cid_key_scratch)
                _server_cid_index.emplace(key, child->_connection_id);
        } catch (...) {
            for (auto const &key : _cid_key_scratch)
                if (auto it = _server_cid_index.find(key); it != _server_cid_index.end() && it->second == child->_connection_id && !owns(key))
                    _server_cid_index.erase(it);
            throw;
        }

        // Retire the keys this child no longer advertises. `_local_cid_key` and
        // `_original_dcid_key` are installed by the accept path and must survive rotation, so they
        // are never removed here even if ngtcp2 has retired them as SCIDs.
        for (auto const &old_key : child->_indexed_scid_keys) {
            if (std::find(_cid_key_scratch.begin(), _cid_key_scratch.end(), old_key) != _cid_key_scratch.end())
                continue;
            if (old_key == child->_local_cid_key || old_key == child->_original_dcid_key)
                continue;
            if (auto it = _server_cid_index.find(old_key); it != _server_cid_index.end() && it->second == child->_connection_id)
                _server_cid_index.erase(it);
        }
        child->_indexed_scid_keys.swap(_cid_key_scratch); // in the library's order, as the comparison above reads them
    }

    native_backend *
    find_or_accept_server_connection(packet_view datagram) {
        if (!_server_parent || datagram.payload.empty())
            return nullptr;

        ngtcp2_version_cid decoded{};
        const auto         decode_rv = ngtcp2_pkt_decode_version_cid(&decoded, reinterpret_cast<const uint8_t *>(datagram.payload.data()),
                                                                     datagram.payload.size(), NGTCP2_MIN_INITIAL_DCIDLEN);
        // Malformed packet: drop it. The previous `== 0 || dcidlen > 0` guard
        // let undecodable datagrams fall through to a full connection-accept
        // attempt — per-packet allocation cost an off-path attacker controls.
        if (decode_rv != 0 && decode_rv != NGTCP2_ERR_VERSION_NEGOTIATION)
            return nullptr;
        if (decoded.dcidlen > 0) {
            auto it = _server_cid_index.find(cid_key(decoded.dcid, decoded.dcidlen));
            if (it != _server_cid_index.end())
                return server_connection(it->second);
        }
        // An unsupported version can still identify an existing connection.
        // With no match, drop the packet without sending a Version Negotiation packet.
        if (decode_rv != 0)
            return nullptr;

        accept_new_server_connection(datagram);
        return nullptr; // its accept read the datagram
    }

    /// Whether the close of the connection `id` is among the events a refused drain kept, still to be told (Huly QB-1284).
    bool
    keeps_the_close_of(std::uint64_t id) const noexcept {
        return std::any_of(_events.begin(), _events.end(), [id](backend_event const &event) {
            return event.type == backend_event::kind::connection_closed && event.connection_id == id;
        });
    }

    /// A connection whose close is listed, its statistics and its deadline let go as it settled, erased with the keys that route to it.
    void
    erase_listed(decltype(_server_connections)::iterator at) {
        const auto id    = at->first;
        auto      &child = *at->second;
        const auto drop  = [&](std::string const &key) {
            if (key.empty())
                return;
            if (auto it = _server_cid_index.find(key); it != _server_cid_index.end() && it->second == id)
                _server_cid_index.erase(it);
        };
        for (auto const &key : child._indexed_scid_keys)
            drop(key);
        drop(child._local_cid_key);
        drop(child._original_dcid_key);
        if (child.keeps_its_first_key())
            drop(cid_key(child._retry_odcid));
        _children_wanting -= child._counted_wants ? 1 : 0;
        ready_unlink(child); // a close's last packet drained or not, it goes with the connection, as before
        _server_connections.erase(at);
    }

    /// A child's: its client came back from the Retry that a listener without Retry answered its first flight with. The first flight's
    /// connection id routes to it too, as long as it lives: a datagram of that flight, later still, would be one more connection's. Not
    /// where a connection of another address, alive, had that id first.
    bool
    keeps_its_first_key() const noexcept {
        return _has_retry_context && !_config.enable_stateless_retry;
    }

    /// The client of a Retry's token, checked, comes from `from` and began at `original`. The connection its first datagram, late, made there
    /// goes, untold: nobody was told of it, its client is gone, and its handshake's timeout would tell its close. One whose close was told
    /// goes at the next drain and reads nothing until then, whatever its address: its key is given up here, for the connection made next.
    void
    let_the_first_attempt_go(ngtcp2_cid const &original, qb::io::endpoint const &from) {
        const auto key = _server_cid_index.find(cid_key(original));
        const auto at  = key == _server_cid_index.end() ? _server_connections.end() : _server_connections.find(key->second);
        if (at == _server_connections.end())
            return;
        if (at->second->_close_listed) {
            _server_cid_index.erase(key);
            return;
        }
        if (!std::operator==(at->second->_remote, from) || ngtcp2_conn_get_handshake_completed(at->second->_conn))
            return;
        forget_expiry(*at->second);
        at->second->_close_listed = true;
        settle(*at->second);
        erase_listed(at);
    }

    // Keep admission, Retry and TLS setup off the established-connection lookup path.
    QB_NOINLINE QB_COLD void
    accept_new_server_connection(packet_view datagram) {
        if (!_accepting_connections) {
            refuse_initial(datagram);
            return;
        }

        const auto full = [this] {
            return _config.max_connections > 0 && _server_connections.size() >= _config.max_connections;
        };
        if (full() && (_config.enable_stateless_retry || !_retry_secret_ready)) {
            // At the connection cap: silently drop this new-connection datagram.
            // Do NOT queue_close_event() on the parent listener here — it pushes
            // a connection_closed event carrying the parent's sentinel
            // connection_id 0, which the endpoint interprets as "the listener
            // itself closed" (endpoint.h sets _open=false), and it is sticky
            // (_close_event_queued), so a single over-limit datagram would
            // permanently shut the whole server down — turning a per-client
            // connection-limit rejection into a full-server DoS. Dropping the
            // datagram rejects just this one new connection, keeps the server
            // up, and is repeatable; existing connections (matched by DCID
            // above) are unaffected and the client may retry after a timeout.
            return;
        }

        // Address validation via Retry (RFC 9000 §8.1): before spending a full handshake (ngtcp2_conn
        // + SSL) on a new Initial, make the client prove it can receive at its claimed source address.
        // An off-path attacker spoofing source addresses can never complete this round-trip, so it
        // cannot make us allocate connection state. Gated on the (previously inert) enable_stateless_retry. With it off,
        // a token is still checked once this listener has a secret: a first datagram the library could not start from was
        // answered with a Retry (below), whose client comes back with it.
        bool       retry_validated      = false;
        ngtcp2_cid validated_odcid      = {};
        ngtcp2_cid validated_retry_scid = {};
        if (_config.enable_stateless_retry || _retry_secret_ready) {
            ngtcp2_pkt_hd hd = {};
            if (ngtcp2_accept(&hd, reinterpret_cast<const uint8_t *>(datagram.payload.data()), datagram.payload.size()) == 0) {
                if (hd.tokenlen != 0 && _retry_secret_ready) {
                    // The re-sent Initial carries a token: verify it proves this exact (client address,
                    // retry SCID) pair received our Retry.
                    const ngtcp2_duration token_ttl = 10 * NGTCP2_SECONDS;
                    const auto            now       = timestamp(std::chrono::steady_clock::now());
                    retry_validated =
                        ngtcp2_crypto_verify_retry_token(&validated_odcid, hd.token, hd.tokenlen, _retry_secret.data(), _retry_secret.size(),
                                                         hd.version, reinterpret_cast<const ngtcp2_sockaddr *>(&datagram.remote.sa_),
                                                         datagram.remote.len(), &hd.dcid, token_ttl, now)
                        == 0;
                    validated_retry_scid = hd.dcid; // the SCID we issued in the Retry, now the client's DCID
                    if (retry_validated && !_config.enable_stateless_retry)
                        let_the_first_attempt_go(validated_odcid, datagram.remote);
                }
                if (_config.enable_stateless_retry && !retry_validated) {
                    // First contact: answer with a Retry challenge and create no state. An invalid, expired or replayed
                    // token: drop -- with Retry off, it proves nothing and the client is any other.
                    if (hd.tokenlen == 0)
                        send_retry(datagram, hd);
                    return;
                }
            }
        }

        if (full()) // asked again where a token may have given a place back
            return;

        auto child = std::make_unique<native_backend>();
        child->configure(_config);
        child->start_server_child(_next_connection_id, _local, _alpn, _wire_alpn, _server_tls);
        if (retry_validated) {
            child->_has_retry_context = true;
            child->_retry_odcid       = validated_odcid;
            child->_retry_scid        = validated_retry_scid;
        }
        if (!child->accept_server_connection(datagram))
            return;
        const auto told = child->read(datagram);
        if (told == NGTCP2_ERR_RETRY || told == NGTCP2_ERR_DROP_CONN) [[unlikely]] {
            // The library's answers to a first datagram it cannot start from, and to no other: the connection made for it goes
            // here with all it holds, nothing told, no CONNECTION_CLOSE sent (ngtcp2.h, ngtcp2_conn_read_pkt()). RETRY: a later
            // part of a ClientHello came first, from an address no token proves; the Retry has the client send it whole again, at
            // once. Closed as any other failure is, it told the program the close of a connection never told, and its client
            // waited a second, its probe (Huly QB-1284).
            ngtcp2_pkt_hd hd = {};
            if (told == NGTCP2_ERR_RETRY
                && ngtcp2_accept(&hd, reinterpret_cast<const uint8_t *>(datagram.payload.data()), datagram.payload.size()) == 0)
                send_retry(datagram, hd);
            return;
        }
        child->take_what_the_read_told(told, datagram.payload.size());

        // Its slots' room first -- settle() allocates nothing --, then its keys and the table: a key or the table that
        // cannot take it (an allocation) takes back the keys entered, so its next Initial is accepted as a first one, never
        // routed to an id the table does not hold (Huly QB-1284).
        make_room(_rtt_heap, 1);
        make_room(_deadline_heap, 1);
        const auto first_key = child->keeps_its_first_key() ? cid_key(child->_retry_odcid) : std::string{};
        const auto id        = _next_connection_id++;
        struct keys_taken_back {
            native_backend       &listener;
            native_backend const &child;
            std::string const    &first_key;
            std::uint64_t         id;
            bool                  kept = false;
            ~keys_taken_back() {
                if (kept)
                    return;
                for (auto const *key : {&child._local_cid_key, &child._original_dcid_key, &first_key})
                    if (auto at = listener._server_cid_index.find(*key);
                        !key->empty() && at != listener._server_cid_index.end() && at->second == id)
                        listener._server_cid_index.erase(at);
            }
        } keys{*this, *child, first_key, id};
        if (!child->_local_cid_key.empty())
            _server_cid_index.emplace(child->_local_cid_key, id);
        if (!child->_original_dcid_key.empty())
            _server_cid_index.emplace(child->_original_dcid_key, id);
        if (!first_key.empty())
            _server_cid_index.emplace(first_key, id);
        auto [it, inserted] = _server_connections.emplace(id, std::move(child));
        (void) inserted;
        keys.kept = true;
        settle(*it->second); // its first datagram's read made a write attempt due (`_transport_pending`)
        reconcile_server_cids(it->second.get());
    }

    void
    start_server_child(std::uint64_t connection_id, qb::io::endpoint const &local, std::vector<std::string> const &alpn_protocols,
                       std::vector<unsigned char> const &wire_alpn, tls_config const &tls) {
        _connection_id = connection_id;
        _server        = true;
        _server_parent = false;
        _local         = local;
        _alpn          = alpn_protocols;
        _wire_alpn     = wire_alpn;
        make_ssl_context(tls, true);
        _closing            = false;
        _close_event_queued = false;
        _lost_close.pending = false;
        _transport_pending  = false;
        _started            = true;
    }

    /// One start per native backend (Huly QB-1283): a second one built a new ngtcp2 connection over the
    /// first, which leaked, and kept its queues, its offsets and its events -- the old connection's data went out, and
    /// its events were told, on the new one. The endpoint refreshes a backend it made itself; one the caller attached
    /// is the caller's to replace. A start that was refused -- by its own validation (an ALPN list, the server's TLS files),
    /// or by OpenSSL or ngtcp2 as it made the client's session and connection -- keeps nothing, and does not count.
    void
    refuse_a_second_start() const {
        if (_ever_started)
            throw std::logic_error("a native QUIC backend starts once: give the endpoint a fresh one (set_backend()) for its next "
                                   "listen() or connect(), or let it make its own");
    }

    static void
    validate_server_tls_config(tls_config const &tls) {
        if (tls.certificate_file.empty() || tls.private_key_file.empty())
            throw std::invalid_argument("QUIC server requires certificate and private key files");
        const qb::detail::openssl_error_scope errors; // a refused file's entries go with the refusal
        // Owned: a path made into a string allocates, and may be refused.
        const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> ctx{SSL_CTX_new(TLS_method()), &SSL_CTX_free};
        if (!ctx)
            throw std::runtime_error("SSL_CTX_new failed for QUIC server validation");
        SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION);
        SSL_CTX_set_max_proto_version(ctx.get(), TLS1_3_VERSION);
        const auto cert_ok = SSL_CTX_use_certificate_chain_file(ctx.get(), qb::detail::utf8_name(tls.certificate_file).c_str()) == 1;
        const auto key_ok  = SSL_CTX_use_PrivateKey_file(ctx.get(), qb::detail::utf8_name(tls.private_key_file).c_str(), SSL_FILETYPE_PEM) == 1;
        if (!cert_ok)
            throw std::runtime_error("Failed to load QUIC server certificate");
        if (!key_ok)
            throw std::runtime_error("Failed to load QUIC server private key");
    }

    /// The start refused as a refused SSL_new() refuses it, with OpenSSL's reason.
    [[noreturn]] static void
    refuse_the_session(char const *call, qb::detail::openssl_error_scope const &errors) {
        throw std::runtime_error(std::string{call} + " failed for QUIC: " + errors.reason());
    }

    /// Each call OpenSSL can refuse is read, the trust store's alone excepted: a session set up in part went on (Huly
    /// QB-1284) -- a client connected without its server name, and a server held a connection its callbacks could not find
    /// until its handshake timed out. What a refused call queues goes with the refusal, and the entries the thread's queue
    /// held stay -- but OpenSSL empties the queue itself as it loads a server's certificate chain, or the trust store of a
    /// client that verifies its peer.
    void
    make_ssl_context(tls_config const &tls, bool server) {
        const qb::detail::openssl_error_scope errors;
        _ssl_ctx = SSL_CTX_new(TLS_method());
        if (!_ssl_ctx)
            throw std::runtime_error("SSL_CTX_new failed for QUIC");
        SSL_CTX_set_min_proto_version(_ssl_ctx, TLS1_3_VERSION);
        SSL_CTX_set_max_proto_version(_ssl_ctx, TLS1_3_VERSION);
        if (server) {
            if (tls.certificate_file.empty() || tls.private_key_file.empty())
                throw std::invalid_argument("QUIC server requires certificate and private key files");
            if (SSL_CTX_use_certificate_chain_file(_ssl_ctx, qb::detail::utf8_name(tls.certificate_file).c_str()) != 1)
                throw std::runtime_error("Failed to load QUIC server certificate");
            if (SSL_CTX_use_PrivateKey_file(_ssl_ctx, qb::detail::utf8_name(tls.private_key_file).c_str(), SSL_FILETYPE_PEM) != 1)
                throw std::runtime_error("Failed to load QUIC server private key");
            SSL_CTX_set_alpn_select_cb(_ssl_ctx, alpn_select_cb, &_wire_alpn);
        } else if (tls.verify_peer) {
            SSL_CTX_set_verify(_ssl_ctx, SSL_VERIFY_PEER, nullptr);
            // A store that does not load refuses no start: the handshake refuses each peer it cannot verify.
            static_cast<void>(qb::io::ssl::detail::load_default_trust(_ssl_ctx));
        } else {
            SSL_CTX_set_verify(_ssl_ctx, SSL_VERIFY_NONE, nullptr);
        }

        _ssl = SSL_new(_ssl_ctx);
        if (!_ssl)
            throw std::runtime_error("SSL_new failed for QUIC");

        if (ngtcp2_crypto_ossl_ctx_new(&_crypto_ctx, nullptr) != 0)
            throw std::runtime_error("ngtcp2 crypto context allocation failed");
        ngtcp2_crypto_ossl_ctx_set_ssl(_crypto_ctx, _ssl);

        if (server) {
            if (ngtcp2_crypto_ossl_configure_server_session(_ssl) != 0)
                throw std::runtime_error("ngtcp2 server TLS session configuration failed");
        } else {
            if (ngtcp2_crypto_ossl_configure_client_session(_ssl) != 0)
                throw std::runtime_error("ngtcp2 client TLS session configuration failed");
            if (const char *host = tls.server_name.c_str(); !tls.server_name.empty()) {
                if (SSL_set_tlsext_host_name(_ssl, host) != 1) [[unlikely]]
                    refuse_the_session("SSL_set_tlsext_host_name", errors);
                // Bind hostname verification (the chain alone accepts any CA-trusted certificate for any host): an IP
                // literal as an IP, else a DNS name. A target OpenSSL refuses (4.0 validates names) fails closed: it queues
                // nothing for one, an allocation refused does.
                if (X509_VERIFY_PARAM *param = SSL_get0_param(_ssl); tls.verify_peer) {
                    const qb::detail::openssl_error_scope checks; // these calls' entries alone
                    SSL_set_hostflags(_ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
                    if (X509_VERIFY_PARAM_set1_ip_asc(param, host) != 1 && X509_VERIFY_PARAM_set1_host(param, host, 0) != 1)
                        SSL_set_verify(_ssl, SSL_VERIFY_PEER, [](int, X509_STORE_CTX *) -> int { return 0; });
                    if (checks.code() != 0) [[unlikely]]
                        refuse_the_session("X509_VERIFY_PARAM set-up", checks);
                }
            }
            if (SSL_set_alpn_protos(_ssl, _wire_alpn.data(), static_cast<unsigned int>(_wire_alpn.size())) != 0) [[unlikely]]
                refuse_the_session("SSL_set_alpn_protos", errors); // 0 is its success
        }
        {
            // The role. Both calls return nothing: a refused allocation is told by the queue alone, and leaves the session
            // without its record layer. The queue is empty, ordinarily -- ERR_set_mark() answers 0 there and sets nothing --:
            // what it holds after the call is the call's. Else -- the program's entries, or one a call above queued and did
            // without -- the call has a scope of its own.
            const auto set_role = [&] {
                server ? SSL_set_accept_state(_ssl) : SSL_set_connect_state(_ssl);
            };
            char const *const call = server ? "SSL_set_accept_state" : "SSL_set_connect_state";
            if (ERR_set_mark() == 0) {
                set_role();
                if (ERR_peek_last_error() != 0) [[unlikely]]
                    refuse_the_session(call, errors);
            } else {
                ERR_clear_last_mark(); // the question set one: the scope sets its own
                const qb::detail::openssl_error_scope role;
                set_role();
                if (role.code() != 0) [[unlikely]]
                    refuse_the_session(call, role);
            }
        }
        _conn_ref.get_conn  = get_conn_cb;
        _conn_ref.user_data = &_conn;
        if (SSL_set_app_data(_ssl, &_conn_ref) != 1) [[unlikely]]
            refuse_the_session("SSL_set_app_data", errors);
    }

    ngtcp2_settings
    make_native_settings() const {
        ngtcp2_settings native_settings;
        ngtcp2_settings_default(&native_settings);
        native_settings.initial_ts = timestamp(std::chrono::steady_clock::now()); // the start: `_base` is the making, which can be long before
        native_settings.max_tx_udp_payload_size = NGTCP2_MAX_UDP_PAYLOAD_SIZE;
        native_settings.handshake_timeout =
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(_config.handshake_timeout).count())
            * NGTCP2_MILLISECONDS;
        return native_settings;
    }

    ngtcp2_transport_params
    make_transport_params() const {
        ngtcp2_transport_params params;
        ngtcp2_transport_params_default(&params);
#ifdef QB_IO_QUIC_TEST_HOOKS
        if (connection_ids_taken != 0)
            params.active_connection_id_limit = connection_ids_taken;
#endif
        params.initial_max_stream_data_bidi_local  = _config.max_stream_data_bidi_local;
        params.initial_max_stream_data_bidi_remote = _config.max_stream_data_bidi_remote;
        params.initial_max_stream_data_uni         = _config.max_stream_data_uni;
        params.initial_max_data                    = _config.connection_recv_window;
        params.initial_max_streams_bidi            = _config.max_streams_bidi;
        params.initial_max_streams_uni             = _config.max_streams_uni;
        params.max_idle_timeout =
            static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(_config.idle_timeout).count())
            * NGTCP2_MILLISECONDS;
        params.max_udp_payload_size     = NGTCP2_MAX_UDP_PAYLOAD_SIZE;
        params.max_datagram_frame_size  = _config.enable_datagrams ? _config.max_datagram_frame_size : 0;
        params.disable_active_migration = 0;
        return params;
    }

    ngtcp2_callbacks
    make_callbacks(bool server) const {
        ngtcp2_callbacks callbacks{};
        if (server)
            callbacks.recv_client_initial = ngtcp2_crypto_recv_client_initial_cb;
        else {
            callbacks.client_initial      = ngtcp2_crypto_client_initial_cb;
            callbacks.recv_retry          = ngtcp2_crypto_recv_retry_cb;
            callbacks.version_negotiation = ngtcp2_crypto_version_negotiation_cb;
        }
        callbacks.recv_crypto_data = ngtcp2_crypto_recv_crypto_data_cb;
        callbacks.encrypt          = ngtcp2_crypto_encrypt_cb;
        callbacks.decrypt          = ngtcp2_crypto_decrypt_cb;
        callbacks.hp_mask          = ngtcp2_crypto_hp_mask_cb;
        callbacks.rand             = rand_cb;
#if QB_IO_NGTCP2_HAS_CALLBACKS_V3
        callbacks.get_new_connection_id2 = new_connection_id_cb;
#else
        callbacks.get_new_connection_id = new_connection_id_cb;
#endif
        callbacks.update_key               = ngtcp2_crypto_update_key_cb;
        callbacks.delete_crypto_aead_ctx   = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
        callbacks.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
#if QB_IO_NGTCP2_HAS_CALLBACKS_V3
        callbacks.get_path_challenge_data2 = ngtcp2_crypto_get_path_challenge_data2_cb;
#else
        callbacks.get_path_challenge_data = ngtcp2_crypto_get_path_challenge_data_cb;
#endif
        // Every own callback below touches heap state (event queue / maps) and so can throw; route
        // each through guarded<>::call so a bad_alloc becomes NGTCP2_ERR_CALLBACK_FAILURE instead of
        // unwinding through ngtcp2's C frames. (The crypto_* callbacks above are ngtcp2's own C code
        // and never throw; rand/new_connection_id fill fixed buffers and already fail closed.)
        callbacks.recv_stream_data         = &guarded<recv_stream_data_cb>::call;
        callbacks.acked_stream_data_offset = &guarded<acked_stream_data_offset_cb>::call;
        callbacks.extend_max_stream_data   = &guarded<extend_max_stream_data_cb>::call;
        callbacks.stream_open              = &guarded<stream_open_cb>::call;
        callbacks.stream_close             = &guarded<stream_close_cb>::call;
        callbacks.stream_reset             = &guarded<stream_reset_cb>::call;
        // No `stream_stop_sending`: ngtcp2 calls it for the code a call of ours passed (shutdown_stream_read() or
        // shutdown_stream()), whose call told the stop -- or the whole close -- already (Huly QB-1284: it told it twice).
#if defined(NGTCP2_VERSION_NUM) && NGTCP2_VERSION_NUM >= 0x011800 // 1.24.0: the peer's STOP_SENDING, at its receipt
        callbacks.recv_stop_sending = &guarded<recv_stop_sending_cb>::call;
#endif
        callbacks.recv_datagram       = &guarded<recv_datagram_cb>::call;
        callbacks.ack_datagram        = &guarded<ack_datagram_cb>::call;
        callbacks.lost_datagram       = &guarded<lost_datagram_cb>::call;
        callbacks.handshake_completed = &guarded<handshake_completed_cb>::call;
        return with_stream_limit_callbacks(callbacks); // the stream limit's two, at the end of the class (Huly QB-1284)
    }

    void
    make_client_connection() {
        auto native_settings = make_native_settings();
        auto params          = make_transport_params();
        auto callbacks       = make_callbacks(false);

        uint8_t dcidbuf[NGTCP2_MIN_INITIAL_DCIDLEN];
        uint8_t scidbuf[NGTCP2_MIN_INITIAL_DCIDLEN];
        // Fail closed on CSPRNG failure: fill_random zeroes the buffer and returns false, and an
        // all-zero initial connection ID is predictable/linkable. Mirrors fill_new_connection_id.
        if (!fill_random(dcidbuf, sizeof(dcidbuf)) || !fill_random(scidbuf, sizeof(scidbuf)))
            throw std::runtime_error("QUIC client: CSPRNG failed to generate initial connection IDs");
        ngtcp2_cid dcid;
        ngtcp2_cid scid;
        ngtcp2_cid_init(&dcid, dcidbuf, sizeof(dcidbuf));
        ngtcp2_cid_init(&scid, scidbuf, sizeof(scidbuf));

        ngtcp2_path_storage ps;
        ngtcp2_path_storage_init(&ps, reinterpret_cast<const ngtcp2_sockaddr *>(&_local.sa_), _local.len(),
                                 reinterpret_cast<const ngtcp2_sockaddr *>(&_remote.sa_), _remote.len(), nullptr);

        const auto rv =
            ngtcp2_conn_client_new(&_conn, &dcid, &scid, &ps.path, NGTCP2_PROTO_VER_V1, &callbacks, &native_settings, &params, nullptr, this);
        if (rv != 0)
            throw std::runtime_error("ngtcp2_conn_client_new failed with " + std::to_string(rv));
    }

    bool
    accept_server_connection(packet_view datagram) {
        if (!_server || !_started)
            return false;

        ngtcp2_pkt_hd hd{};
        const auto    accept_rv = ngtcp2_accept(&hd, reinterpret_cast<const uint8_t *>(datagram.payload.data()), datagram.payload.size());
        if (accept_rv != 0) {
            const phrase_buffer said{"QUIC server rejected initial packet", ngtcp2_strerror(accept_rv)};
            queue_close_event(disconnect_reason::handshake_failed, 0, said.view()); // no connection: nothing written
            return false;
        }
        _original_dcid_key = cid_key(hd.dcid);

        _remote = datagram.remote;
        _local  = datagram.local;

        auto native_settings = make_native_settings();
        auto params          = make_transport_params();
        if (_has_retry_context) {
            // Accepted after a validated Retry: the client's ORIGINAL DCID is the one recovered from
            // the token (hd.dcid is now the retry SCID we issued), and we must echo the retry SCID so
            // the client can confirm the Retry it received was genuinely ours (RFC 9000 §7.3).
            params.original_dcid         = _retry_odcid;
            params.original_dcid_present = 1;
            params.retry_scid            = _retry_scid;
            params.retry_scid_present    = 1;
            // The client echoed our token from its address: validated (RFC 9000 §8.1.2). ngtcp2 copies the token.
            native_settings.token      = hd.token;
            native_settings.tokenlen   = hd.tokenlen;
            native_settings.token_type = NGTCP2_TOKEN_TYPE_RETRY;
        } else {
            params.original_dcid         = hd.dcid;
            params.original_dcid_present = 1;
        }

        uint8_t scidbuf[NGTCP2_MIN_INITIAL_DCIDLEN];
        // Fail closed on CSPRNG failure (see make_client_connection): a zeroed server SCID is
        // predictable/linkable. Returning false discards the half-built child (its _conn stays null).
        if (!fill_random(scidbuf, sizeof(scidbuf)))
            return false;
        ngtcp2_cid scid;
        ngtcp2_cid_init(&scid, scidbuf, sizeof(scidbuf));
        _local_cid_key = cid_key(scid);

        ngtcp2_path_storage ps;
        ngtcp2_path_storage_init(&ps, reinterpret_cast<const ngtcp2_sockaddr *>(&_local.sa_), _local.len(),
                                 reinterpret_cast<const ngtcp2_sockaddr *>(&_remote.sa_), _remote.len(), nullptr);

        auto       callbacks = make_callbacks(true);
        const auto rv =
            ngtcp2_conn_server_new(&_conn, &hd.scid, &scid, &ps.path, hd.version, &callbacks, &native_settings, &params, nullptr, this);
        if (rv != 0) {
            const phrase_buffer said{"ngtcp2 server connection allocation failed", ngtcp2_strerror(rv)};
            queue_close_event(disconnect_reason::handshake_failed, 0, said.view()); // no connection: nothing written
            return false;
        }

        ngtcp2_conn_set_tls_native_handle(_conn, _crypto_ctx);
        _stats.active_connections = 1;
        return true;
    }

    // Fill an outgoing packet's addresses from the network path ngtcp2 wrote back into `ps` after a
    // writev — i.e. the peer's CURRENT, path-validated address — rather than the address cached at
    // accept time (`_remote`). This is what lets a peer that migrates or is NAT-rebound keep
    // receiving: ngtcp2 has already validated the new path; sending to the stale `_remote` would
    // black-hole every packet and idle-time-out the connection. Falls back to the cached endpoint
    // only if ngtcp2 left the path empty (should not happen once a packet was produced).
    void
    fill_packet_path(packet &pkt, ngtcp2_path_storage const &ps) const {
        if (ps.path.remote.addrlen > 0)
            pkt.remote.as_is_raw(ps.path.remote.addr, ps.path.remote.addrlen);
        else
            pkt.remote = _remote;
        if (ps.path.local.addrlen > 0)
            pkt.local.as_is_raw(ps.path.local.addr, ps.path.local.addrlen);
        else
            pkt.local = _local;
    }

    void
    drain_transport() try {
        // Consume the due attempt even when the connection has stopped or the
        // SDK emits zero. Keeping it until positive output would spin EV_WRITE.
        _transport_pending = false;
        if (!_conn || !_started)
            return;
        // One mark covers the entire batch, whether the first write is a DATAGRAM or a stream,
        // and a timer serviced just before it. It must precede even a failure preparing the write.
        auto *const updating = connection_for_update();
#ifdef QB_IO_QUIC_TEST_HOOKS
        ++_write_attempts; // the cases count the attempts a connection is given (Huly QB-1284)
#endif
        // Set once the connection's own credit is spent: stream data waits for MAX_DATA, which only a
        // read can bring, while DATAGRAMs (never flow controlled) and control frames still go out.
        bool connection_credit_spent = false;
        for (;;) {
            std::array<uint8_t, NGTCP2_MAX_UDP_PAYLOAD_SIZE> buf; // not zeroed: ngtcp2 writes every byte it reports written
            ngtcp2_path_storage                              ps;
            ngtcp2_path_storage_zero(&ps);
            ngtcp2_pkt_info  pi{};
            ngtcp2_ssize     datalen   = -1;
            uint32_t         flags     = 0;
            int64_t          stream_id = -1;
            ngtcp2_vec       vec{};
            queued_datagram *datagram = nullptr;

            if (!_pending_streams.empty() && !connection_credit_spent) {
                auto &item = _pending_streams.front();
                stream_id  = static_cast<int64_t>(item.stream_id);
                vec.len    = item.data.size() - item.sent_offset;
                vec.base   = vec.len == 0 ? nullptr : reinterpret_cast<uint8_t *>(item.data.data() + item.sent_offset);
                if (item.fin)
                    flags |= NGTCP2_WRITE_STREAM_FLAG_FIN;
            } else if (!_pending_datagrams.empty()) {
                datagram = &_pending_datagrams.front();
                vec.base = reinterpret_cast<uint8_t *>(datagram->data.data());
                vec.len  = datagram->data.size();
            }

            // What ngtcp2 takes in the write is its own from then on -- it keeps no copy of stream data: our chunk must
            // live until acked, kept among those in flight -- so what records it is made before the write and the
            // packet built after: built first, an allocation that failed there left the bytes ngtcp2 had taken still
            // queued, and the next drain wrote them again -- the stream's data twice (Huly QB-1283). A
            // chunk this write may end gets its place in flight now (one larger than a packet cannot end here), a
            // DATAGRAM its ledger entry; each released when the write does not take it.
            struct in_flight_place {
                std::deque<queued_stream> *streams = nullptr;
                ~in_flight_place() noexcept {
                    if (streams)
                        streams->pop_back();
                }
            } place;
            struct ledger_entry {
                qb::unordered_map<std::uint64_t, std::uint64_t> *ledger = nullptr;
                std::uint64_t                                    id     = 0;
                ~ledger_entry() noexcept {
                    if (ledger)
                        ledger->erase(id);
                }
            } entry;
            if (stream_id >= 0 && vec.len <= buf.size()) {
                // No stream's id (QUIC's are below 2^62): nothing that matches chunks in flight by
                // stream finds it.
                _inflight_streams.emplace_back().stream_id = std::numeric_limits<std::uint64_t>::max();
                place.streams                              = &_inflight_streams;
            } else if (datagram) {
                _inflight_datagrams.emplace(datagram->id, datagram->data.size());
                entry.ledger = &_inflight_datagrams; // set in place: a temporary assigned from would erase it at once
                entry.id     = datagram->id;
            }

            int datagram_accepted = 0;
#ifdef QB_IO_QUIC_SERVER_ORACLE
            const auto now = timestamp(_oracle_write_time.value_or(std::chrono::steady_clock::now())); // the oracle's: a time it gives
#else
            const auto now = timestamp(std::chrono::steady_clock::now());
#endif
            const auto written = injected_write_failure() ? static_cast<ngtcp2_ssize>(NGTCP2_ERR_NOMEM)
                                 : datagram ? ngtcp2_conn_writev_datagram(updating, &ps.path, &pi, buf.data(), buf.size(), &datagram_accepted,
                                                                          NGTCP2_WRITE_DATAGRAM_FLAG_NONE, datagram->id, &vec, 1, now)
                                            : ngtcp2_conn_writev_stream(updating, &ps.path, &pi, buf.data(), buf.size(), &datalen, flags,
                                                                        stream_id, vec.len > 0 ? &vec : nullptr, vec.len > 0 ? 1 : 0, now);

            if (written == 0) {
                // Congestion, pacing or nothing left: nothing else fits either. A stream refused by the
                // connection's spent credit is the one case that leaves other work to try.
                if (stream_id >= 0 && conn_get_max_data_left(_conn) == 0) {
                    connection_credit_spent = true;
                    continue;
                }
                break;
            }
            if (written < 0) {
                if (datagram) {
                    if (written == NGTCP2_ERR_INVALID_STATE || written == NGTCP2_ERR_INVALID_ARGUMENT) {
                        drop_front_datagram(false);
                        continue;
                    }
                    write_connection_close(static_cast<int>(written), "QUIC DATAGRAM packet write failed"); // fatal
                    break;
                }
                if (written == NGTCP2_ERR_STREAM_DATA_BLOCKED) {
                    // The stream's own credit is spent (ngtcp2 reports it only while the connection
                    // still has some): park its chunks so the next stream, the DATAGRAMs and the control
                    // frames are not held behind it. The peer's MAX_STREAM_DATA brings them back.
                    park_credit_blocked_stream(static_cast<std::uint64_t>(stream_id));
                    continue;
                }
                if (written == NGTCP2_ERR_CLOSING || written == NGTCP2_ERR_DRAINING)
                    break;
                if (written == NGTCP2_ERR_STREAM_NOT_FOUND || written == NGTCP2_ERR_STREAM_SHUT_WR) {
                    if (!_pending_streams.empty()) {
                        _queued_stream_bytes -= std::min<std::uint64_t>(_queued_stream_bytes, _pending_streams.front().data.size());
                        if (_queued_stream_frames > 0)
                            --_queued_stream_frames;
                        _pending_streams.pop_front();
                    }
                    continue;
                }
                // Fatal: ngtcp2 asks for a CONNECTION_CLOSE, as for a read's (Huly QB-1283: only an event was queued
                // -- nothing on the wire, and nothing kept when that event could not be made).
                write_connection_close(static_cast<int>(written), "QUIC packet write failed");
                break;
            }

            // What the write took, recorded first -- nothing here allocates --, then the packet: an allocation that
            // fails building it loses the packet, whose frames ngtcp2's loss recovery sends again.
            if (datagram && datagram_accepted) {
                entry.ledger = nullptr; // in flight: its entry stays
                ++_stats.datagrams_sent;
                _pending_datagrams.pop_front();
            } else if (datalen >= 0 && !_pending_streams.empty()) {
                auto      &item      = _pending_streams.front();
                const auto remaining = item.data.size() - item.sent_offset;
                const auto consumed  = std::min<std::size_t>(remaining, static_cast<std::size_t>(datalen));
                item.sent_offset += consumed;
                if (item.sent_offset == item.data.size()) { // only a chunk that fits a packet ends: its place was made
                    _inflight_streams.back() = std::move(item);
                    place.streams            = nullptr;
                    _pending_streams.pop_front();
                }
            }
            ngtcp2_conn_update_pkt_tx_time(_conn, now);

            packet pkt;
            fill_packet_path(pkt, ps);
            pkt.payload.assign(reinterpret_cast<std::byte *>(buf.data()), reinterpret_cast<std::byte *>(buf.data() + written));
            _packets.push_back(std::move(pkt));
            ++_stats.packets_sent;
            _stats.bytes_sent += static_cast<std::uint64_t>(written);
        }
        update_stats();
    } catch (...) {
        // What throws above -- an allocation, before or between the packets -- leaves the attempt due again, as the
        // sends' catch does: consumed, a failure before the first packet left wants_write() false, and nothing but a
        // datagram or ngtcp2's expiry -- the idle one on an idle connection -- tried again (Huly QB-1283). Nothing
        // throws before the mark, so the whole body is under this handler, and a drain that ends well reads no count
        // of the exceptions in flight (Huly QB-1322).
        _transport_pending = _started && !_closing;
        throw;
    }

    void
    write_application_close(std::uint64_t code, std::string_view reason) {
        // A QUIC error code is a varint below 2^62 (RFC 9000 §16) and ngtcp2 aborts encoding more: such a code goes as 0.
        write_close(&ngtcp2_ccerr_set_application_error, application_code_given(code), reason);
    }

    /// A CONNECTION_CLOSE that `set` fills: an application code, or -- qb's own failures -- a transport one or a TLS alert.
    template <typename Code>
    void
    write_close(void (*set)(ngtcp2_ccerr *, Code, const uint8_t *, size_t), std::type_identity_t<Code> code, std::string_view reason) {
        if (!_conn || _closing)
            return;
        ngtcp2_ccerr ccerr;
        ngtcp2_ccerr_default(&ccerr);
        set(&ccerr, code, reinterpret_cast<const uint8_t *>(reason.data()), reason.size());
        write_connection_close_packet(ccerr);
    }

    void
    write_connection_close(int liberr, std::string_view reason) {
        if (!_conn || _closing)
            return; // closing already: a close whose event could not be made is kept, and told by the next drain
        const std::uint8_t alert = conn_get_tls_alert(_conn);
        // The close it writes (local_failure_error(), at the end of the class: the TLS stack's or qb's own failure closes
        // with CRYPTO_ERROR + its alert or INTERNAL_ERROR, RFC 9001 §4.8; a violation of the peer, an idle close: ngtcp2
        // infers it) tells its code; ngtcp2's own error is said in the phrase, never in the code (Huly QB-1284), composed
        // without allocating -- a text built on the heap could fail before the close.
        const phrase_buffer said{reason, ngtcp2_strerror(liberr), alert ? SSL_alert_desc_string_long(alert) : nullptr};
        close_writing(alert ? handshake_failed : transport_error, local_failure_error(liberr, alert, said.view()), said.view());
    }

    void
    write_connection_close_packet(ngtcp2_ccerr const &ccerr) {
        std::array<uint8_t, NGTCP2_MAX_UDP_PAYLOAD_SIZE> buf{};
        ngtcp2_path_storage                              ps;
        ngtcp2_path_storage_zero(&ps);
        ngtcp2_pkt_info pi{};
        // Both callers queue or retain the close even when writing or storing its packet throws.
        // A close has qb's own deadline, independent of ngtcp2's expiry.
        const auto written = ngtcp2_conn_write_connection_close(_conn, &ps.path, &pi, buf.data(), buf.size(), &ccerr,
                                                                timestamp(std::chrono::steady_clock::now()));
        _closing           = true; // ngtcp2 is closing from here, whether its packet is kept or not (Huly QB-1283)
        if (written > 0) {
            packet pkt;
            fill_packet_path(pkt, ps);
            pkt.payload.assign(reinterpret_cast<std::byte *>(buf.data()), reinterpret_cast<std::byte *>(buf.data() + written));
            _packets.push_back(std::move(pkt));
            ++_stats.packets_sent;
            _stats.bytes_sent += static_cast<std::uint64_t>(written);
        }
    }

    ngtcp2_tstamp
    timestamp(std::chrono::steady_clock::time_point now) const {
        return static_cast<ngtcp2_tstamp>(std::chrono::duration_cast<std::chrono::nanoseconds>(now - _base).count());
    }

    void
    update_stats() noexcept {
        if (!_conn)
            return;
        ngtcp2_conn_info info{};
        ngtcp2_conn_get_conn_info(_conn, &info);
        _stats.smoothed_rtt_us   = info.smoothed_rtt / NGTCP2_MICROSECONDS;
        _stats.congestion_window = info.cwnd;
        _stats.bytes_in_flight   = info.bytes_in_flight;
        _stats.packets_lost      = info.pkt_lost;
    }

    /// A connection's close, queued now -- a close kept without its event first (`prepare_close_event()`). Its own
    /// failure keeps the close (`keep_lost_close()`) and goes on: thrown with nothing kept, the peer's close a read
    /// could not tell was told by the idle expiry ~30 s later, its reason lost (Huly QB-1283).
    void
    queue_close_event(disconnect_reason why, std::uint64_t code, std::string_view reason, close_code_space space = close_code_space::none) {
        _transport_pending = false;
        try {
            queue_prepared_close(prepare_close_event(why, code, reason, space));
        } catch (...) {
            keep_lost_close(why, code, reason, space);
            throw;
        }
    }

    /// A close whose event could not be made, not even again once closed: kept without allocating -- its text cut to 96
    /// bytes, at a UTF-8 sequence's start -- made first by the next close's event, whoever closes
    /// (`prepare_close_event()`), and due at once meanwhile (`next_timeout()`): told with its own reason, at the next
    /// pass, never as the peer's close a later read in CLOSING made of it, nor as a close the program made after it,
    /// nor by the idle expiry (Huly QB-1283).
    void
    keep_lost_close(disconnect_reason why, std::uint64_t code, std::string_view reason, close_code_space space) noexcept {
        if (_close_event_queued || _lost_close.pending)
            return;
        auto length = std::min(reason.size(), _lost_close.text.size());
        if (length < reason.size()) // cut: at a UTF-8 sequence's first byte, never inside it
            while (length > 0 && (static_cast<unsigned char>(reason[length]) & 0xC0u) == 0x80u)
                --length;
        _lost_close.why    = why;
        _lost_close.code   = code;
        _lost_close.space  = space;
        _lost_close.length = length;
        std::copy_n(reason.data(), length, _lost_close.text.data());
        _lost_close.pending = true;
    }

    /// A close's event, made before what it closes is written -- its text, and room for it among the events --: queued
    /// after the write by `queue_prepared_close()`, which then cannot fail. None when a close is queued already.
    [[nodiscard]] std::optional<backend_event>
    prepare_close_event(disconnect_reason why, std::uint64_t code, std::string_view reason, close_code_space space) {
        if (_close_event_queued)
            return std::nullopt;
        if (_lost_close.pending) [[unlikely]] { // the close that closed the connection first: its own event, whoever closes now
            why    = _lost_close.why;
            code   = _lost_close.code;
            space  = _lost_close.space;
            reason = _lost_close.view();
        }
        std::optional<backend_event> event{std::in_place};
        event->type              = backend_event::kind::connection_closed;
        event->connection_id     = _connection_id;
        event->error_code        = code;
        event->text              = std::string(reason);
        event->connection_reason = why;
        event->code_space        = space;
        make_room(_events, 1);
        return event;
    }

    /// Queues the close `prepare_close_event()` made, unless one is queued already. Marked once queued: marked first, a
    /// push that failed left the close marked and never queued -- told by no later close (Huly QB-1283).
    void
    queue_prepared_close(std::optional<backend_event> &&event) {
        _transport_pending = false;
        if (!event || _close_event_queued)
            return;
        _events.push_back(std::move(*event)); // its room made: nothing allocates here
        _close_event_queued       = true;
        _lost_close.pending       = false; // told by this one, if it was kept
        _stats.active_connections = 0;
        _stats.active_streams     = 0;
        _started                  = false;
    }

    /// A close of the connection on our side -- the CONNECTION_CLOSE `write` makes --, told whatever the write meets:
    /// its event made first, queued after the write, also when the write threw past ngtcp2's close. Queued after a
    /// write that threw at its packet, it was never queued -- `_closing` set, every later close returned there -- and
    /// the close was told only by the peer's next datagram, as a close it received, or by the idle timeout (Huly
    /// QB-1283). An event that cannot be made stops nothing: the close is written all the same and its
    /// event made again after it (made first and thrown, nothing was written, the connection left open).
    /// The first failure goes on.
    template <typename Write>
    void
    close_with(disconnect_reason why, std::uint64_t code, std::string_view reason, close_code_space space, Write &&write) {
        std::exception_ptr failed;
        const bool         own  = !_lost_close.pending; // the event prepared is this close's, not a kept one's
        auto               told = try_prepare_close_event(why, code, reason, space, failed);
        try { // `write` answers whether its packet was kept; one that throws kept none
            if (write())
                _close_queued_ahead.reset(); // its frame left with it
            else
                std::tie(code, space) = unwritten(told, own);
        } catch (...) {
            if (!failed)
                failed = std::current_exception();
            std::tie(code, space) = unwritten(told, own); // a close nothing carried exchanged no code (Huly QB-1284)
        }
        queue_close_after(std::move(told), why, code, reason, space, failed);
        if (failed)
            std::rethrow_exception(failed);
    }

    /// A local failure -- a queue limit, a DATAGRAM the configuration refuses --: the connection closed with a
    /// transport INTERNAL_ERROR on the wire, never a disconnect_reason cast, and told as `why` with `reason` (Huly
    /// QB-1275).
    void
    close_on_local_failure(disconnect_reason why, std::string_view reason) {
        close_writing(why, closing_error(&ngtcp2_ccerr_set_transport_error, NGTCP2_INTERNAL_ERROR, reason), reason);
    }

    /// `prepare_close_event()`, its failure kept as the first in `failed` rather than thrown: a close goes on without
    /// it.
    [[nodiscard]] std::optional<backend_event>
    try_prepare_close_event(disconnect_reason why, std::uint64_t code, std::string_view reason, close_code_space space,
                            std::exception_ptr &failed) noexcept {
        try {
            return prepare_close_event(why, code, reason, space);
        } catch (...) {
            if (!failed)
                failed = std::current_exception();
            return std::nullopt;
        }
    }

    /// A close's event queued once its CONNECTION_CLOSE is written: the one made before it -- its room made, it cannot
    /// fail --, else made now (none could be made before; none is made when one is queued already); a failure kept as
    /// the first in `failed`.
    void
    queue_close_after(std::optional<backend_event> &&told, disconnect_reason why, std::uint64_t code, std::string_view reason,
                      close_code_space space, std::exception_ptr &failed) noexcept {
        try {
            if (told)
                queue_prepared_close(std::move(told));
            else
                queue_close_event(why, code, reason, space);
        } catch (...) {
            if (!failed)
                failed = std::current_exception();
            keep_lost_close(why, code, reason, space);
        }
    }

    void
    queue_stream_close_event(std::uint64_t stream_id, stream_close_reason why, std::uint64_t code, std::string_view reason,
                             bool one_half = false) {
        // Built where it stays: made aside and moved in, it cost a reset or a stop a second text and a move of the
        // whole event (Huly QB-1310). Its text is the one allocation after its room: one that fails takes the event
        // back, and the call that throws queued nothing, as before. Appended to the empty text, which is one copy:
        // `assign()` goes through the library's general replace with clang.
        auto &event         = _events.emplace_back();
        event.type          = backend_event::kind::stream_closed;
        event.connection_id = _connection_id;
        event.stream_id     = stream_id;
        event.error_code    = code;
        event.stream_reason = why;
        event.one_half      = one_half;
        try {
            event.text.append(reason);
        } catch (...) {
            _events.pop_back();
            throw;
        }
    }

    // Move every pending chunk of `id`, in order, out of the writer's queue; the other streams keep
    // theirs. Runs once per refusal, never per writer pass: out of the writer's line. Every allocation first -- the
    // stream's parked list, and room in it --, then the moves, which allocate nothing: pushed one by one, a push that
    // failed left moved-from chunks in the writer's queue -- written empty, or with a length below zero --, and the
    // first push failing left an empty parked list that later sends joined, ahead of the stream's chunks still queued
    // (Huly QB-1283).
    QB_NOINLINE QB_COLD void
    park_credit_blocked_stream(std::uint64_t id) {
        const auto chunks = static_cast<std::size_t>(std::count_if(_pending_streams.begin(), _pending_streams.end(),
                                                                   [id](queued_stream const &chunk) { return chunk.stream_id == id; }));
        auto [at, made]   = _credit_blocked_streams.try_emplace(id);
        auto      &parked = at->second;
        const auto before = parked.size();
        try {
            parked.resize(before + chunks);
        } catch (...) {
            parked.resize(before);
            if (made)
                _credit_blocked_streams.erase(id);
            throw;
        }
        auto slot = parked.begin() + static_cast<std::ptrdiff_t>(before);
        auto kept = _pending_streams.begin();
        for (auto it = _pending_streams.begin(); it != _pending_streams.end(); ++it) {
            if (it->stream_id == id) {
                *slot++ = std::move(*it);
                continue;
            }
            if (kept != it)
                *kept = std::move(*it);
            ++kept;
        }
        _pending_streams.erase(kept, _pending_streams.end());
    }

    // The peer raised the stream's credit: its chunks rejoin the writer's queue, behind the others -- room for them
    // made first, then the moves, which allocate nothing: moved one by one, a push that failed left moved-from chunks
    // in the parked list (Huly QB-1283; a failure here fails ngtcp2's callback, which closes the
    // connection).
    void
    unpark_credit_blocked_stream(std::uint64_t id) {
        auto parked = _credit_blocked_streams.find(id);
        if (parked == _credit_blocked_streams.end())
            return;
        const auto before = _pending_streams.size();
        try {
            _pending_streams.resize(before + parked->second.size());
        } catch (...) {
            _pending_streams.resize(before);
            throw;
        }
        std::move(parked->second.begin(), parked->second.end(), _pending_streams.begin() + static_cast<std::ptrdiff_t>(before));
        _credit_blocked_streams.erase(parked);
    }

    void
    erase_queued_stream_data(std::uint64_t id) {
        if (auto parked = _credit_blocked_streams.find(id); parked != _credit_blocked_streams.end()) {
            for (auto const &chunk : parked->second) {
                _queued_stream_bytes -= std::min<std::uint64_t>(_queued_stream_bytes, chunk.data.size());
                if (_queued_stream_frames > 0)
                    --_queued_stream_frames;
            }
            _credit_blocked_streams.erase(parked);
        }
        for (auto it = _pending_streams.begin(); it != _pending_streams.end();) {
            if (it->stream_id == id) {
                _queued_stream_bytes -= std::min<std::uint64_t>(_queued_stream_bytes, it->data.size());
                if (_queued_stream_frames > 0)
                    --_queued_stream_frames;
                it = _pending_streams.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = _inflight_streams.begin(); it != _inflight_streams.end();) {
            if (it->stream_id == id) {
                _queued_stream_bytes -= std::min<std::uint64_t>(_queued_stream_bytes, it->data.size());
                if (_queued_stream_frames > 0)
                    --_queued_stream_frames;
                it = _inflight_streams.erase(it);
            } else {
                ++it;
            }
        }
    }

    void
    drop_front_datagram(bool count_lost) {
        if (_pending_datagrams.empty())
            return;
        auto const &item = _pending_datagrams.front();
        _queued_datagram_bytes -= std::min<std::uint64_t>(_queued_datagram_bytes, item.data.size());
        if (_queued_datagram_frames > 0)
            --_queued_datagram_frames;
        if (count_lost)
            ++_stats.datagrams_lost;
        _pending_datagrams.pop_front();
    }

    void
    release_inflight_datagram(std::uint64_t id, bool acked) {
        auto it = _inflight_datagrams.find(id);
        if (it == _inflight_datagrams.end())
            return;
        _queued_datagram_bytes -= std::min<std::uint64_t>(_queued_datagram_bytes, it->second);
        if (_queued_datagram_frames > 0)
            --_queued_datagram_frames;
        if (acked)
            ++_stats.datagrams_acked;
        else
            ++_stats.datagrams_lost;
        _inflight_datagrams.erase(it);
    }

    static int
    recv_stream_data_cb(ngtcp2_conn *, uint32_t flags, int64_t stream_id, uint64_t, const uint8_t *data, size_t datalen, void *user_data,
                        void *) {
        auto         *self = static_cast<native_backend *>(user_data);
        backend_event event;
        event.type          = backend_event::kind::stream_data;
        event.connection_id = self->_connection_id;
        event.stream_id     = static_cast<std::uint64_t>(stream_id);
        event.payload.assign(reinterpret_cast<const std::byte *>(data), reinterpret_cast<const std::byte *>(data + datalen));
        event.error_code = (flags & NGTCP2_STREAM_DATA_FLAG_FIN) != 0 ? 1 : 0;
        if (event.error_code != 0)
            self->_stream_fin_seen[static_cast<std::uint64_t>(stream_id)] = true;
        self->_events.push_back(std::move(event));
        return 0;
    }

    static int
    acked_stream_data_offset_cb(ngtcp2_conn *, int64_t stream_id, uint64_t offset, uint64_t datalen, void *user_data, void *) {
        auto      *self    = static_cast<native_backend *>(user_data);
        const auto id      = static_cast<std::uint64_t>(stream_id);
        const auto ack_end = offset + datalen;
        if (datalen > 0) {
            backend_event event;
            event.type          = backend_event::kind::stream_data_acked;
            event.connection_id = self->_connection_id;
            event.stream_id     = id;
            event.error_code    = datalen;
            self->_events.push_back(std::move(event));
        }
        for (auto it = self->_inflight_streams.begin(); it != self->_inflight_streams.end();) {
            const auto item_end     = it->offset + it->data.size();
            const bool zero_len_fin = it->data.empty() && it->fin && offset == it->offset;
            if (it->stream_id == id && (ack_end >= item_end || zero_len_fin)) {
                self->_queued_stream_bytes -= std::min<std::uint64_t>(self->_queued_stream_bytes, it->data.size());
                if (self->_queued_stream_frames > 0)
                    --self->_queued_stream_frames;
                it = self->_inflight_streams.erase(it);
            } else {
                ++it;
            }
        }
        return 0;
    }

    static int
    extend_max_stream_data_cb(ngtcp2_conn *, int64_t stream_id, uint64_t, void *user_data, void *) {
        // Called while a packet is read; the endpoint's drain after the read sends what this releases.
        static_cast<native_backend *>(user_data)->unpark_credit_blocked_stream(static_cast<std::uint64_t>(stream_id));
        return 0;
    }

    static int
    stream_open_cb(ngtcp2_conn *, int64_t stream_id, void *user_data) {
        auto *self = static_cast<native_backend *>(user_data);
        // Mark only streams for which ngtcp2 called stream_open. It replenishes
        // implicitly opened streams itself when they close, so extending those
        // again would grant the peer two slots for one closure. The mark is
        // qb-io's own: no stream carries user data (reset_stream() reads that).
        self->_peer_opened.insert(static_cast<std::uint64_t>(stream_id));
        ++self->_stats.active_streams;
        self->_events.push_back({backend_event::kind::stream_started, self->_connection_id, static_cast<std::uint64_t>(stream_id), 0, {}, {}});
        return 0;
    }

    static int
    stream_close_cb(ngtcp2_conn *conn, uint32_t flags, int64_t stream_id, uint64_t app_error_code, void *user_data, void *) {
        auto *self = static_cast<native_backend *>(user_data);
        if (self->_stats.active_streams > 0)
            --self->_stats.active_streams;
        const auto id = static_cast<std::uint64_t>(stream_id);
        // ngtcp2 does not replenish a peer's quota after stream_open. The mark
        // excludes implicitly opened streams, whose quota ngtcp2 renews itself,
        // and locally initiated streams, which consume the opposite quota.
        if (self->_peer_opened.erase(id) != 0 && (((id & 0x1u) != 0) != self->_server)) {
            if ((id & 0x2u) == 0)
                ngtcp2_conn_extend_max_streams_bidi(conn, 1);
            else
                ngtcp2_conn_extend_max_streams_uni(conn, 1);
        }
        // A reset or a stop sets the application error code, 0 included; only an unflagged close is a
        // clean finish, and only a clean finish may synthesise the FIN below.
        const bool reset = (flags & NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET) != 0;
        // Non-inserting lookup: operator[] would default-insert a `false` entry
        // for `id` only to erase it again on the line below. find() avoids the
        // transient insert while preserving the "absent == not-yet-seen-FIN"
        // semantics that drives the synthetic FIN event.
        const auto fin_it           = self->_stream_fin_seen.find(id);
        const bool fin_already_seen = fin_it != self->_stream_fin_seen.end() && fin_it->second;
        if (!reset && !fin_already_seen) {
            backend_event fin_event;
            fin_event.type          = backend_event::kind::stream_data;
            fin_event.connection_id = self->_connection_id;
            fin_event.stream_id     = id;
            fin_event.error_code    = 1;
            self->_events.push_back(std::move(fin_event));
        }
        self->_stream_fin_seen.erase(id);
        self->erase_queued_stream_data(id);
        self->_next_stream_offsets.erase(id);
        if (self->reset_here(id)) {
            self->_reset_here.erase(self->reset_mark(id));
            return 0; // a stream a call of ours reset: its whole close was told at the call (Huly QB-1284)
        }
        self->queue_stream_close_event(static_cast<std::uint64_t>(stream_id),
                                       reset ? stream_close_reason::reset : stream_close_reason::finished, app_error_code, {});
        return 0;
    }

    static int
    stream_reset_cb(ngtcp2_conn *, int64_t stream_id, uint64_t, uint64_t app_error_code, void *user_data, void *) {
        auto      *self = static_cast<native_backend *>(user_data);
        const auto id   = static_cast<std::uint64_t>(stream_id);
        if (self->reset_here(id))
            return 0; // a stream a call of ours reset: its whole close was told (Huly QB-1284)
        // A peer reset ends our read half only. ngtcp2 can still borrow TX data
        // from the other half for retransmission until ACK or stream_close.
        self->queue_stream_close_event(id, stream_close_reason::reset, app_error_code, "stream reset by peer", true);
        return 0;
    }

    // The peer's STOP_SENDING, at its receipt (qb built against ngtcp2 1.24.0+ headers; once a stream at most), a fact
    // of its own -- nothing of the stream ends here; ngtcp2 answers with RESET_STREAM unless what we sent and our FIN
    // were acked, and the writer drops what is sent there, for that stream alone. Not after the close, nor if we reset.
    static int
    recv_stop_sending_cb(ngtcp2_conn *, int64_t stream_id, uint64_t app_error_code, void *user_data, void *) {
        auto      *self = static_cast<native_backend *>(user_data);
        const auto id   = static_cast<std::uint64_t>(stream_id);
        if (self->close_told_last() || self->reset_here(id))
            return 0;
        self->_events.push_back({backend_event::kind::peer_stop_sending, self->_connection_id, id, app_error_code, {}, {}});
        return 0;
    }

    /// Whether a DATAGRAM just received, of `size` octets, waits in `_events` for the next drain of the events. All that one
    /// read of the endpoint brings does: the endpoint reads `udp_rx_batch_size` packets, then drains. Once more came since
    /// the first that waits, nothing drains -- the endpoint has a peer it cannot list for want of memory, say --, and the
    /// bounds of the DATAGRAMs to send hold for those too: past them it is dropped, as RFC 9221 lets a receiver do
    /// (section 5.3; Huly QB-1400). A bound of 0 is none, and so is a read of no size. `_events` holds `_held_datagram_frames`
    /// of them, `_held_datagram_bytes` octets; `_held_datagrams_since` is how many packets had come before the first.
    [[nodiscard]] bool
    takes_datagram(std::size_t size) noexcept {
        if (_held_datagram_frames == 0) {
            _held_datagram_bytes  = 0;
            _held_datagrams_since = _stats.packets_received;
            return true;
        }
        if (_stats.packets_received - _held_datagrams_since <= _config.udp_rx_batch_size - 1) [[likely]] // 0 - 1: always
            return true;
        const auto frames = _config.max_pending_datagram_frames, bytes = _config.max_pending_datagram_bytes;
        return (frames == 0 || _held_datagram_frames < frames) && (bytes == 0 || size <= bytes - std::min(_held_datagram_bytes, bytes));
    }

    static int
    recv_datagram_cb(ngtcp2_conn *, uint32_t, const uint8_t *data, size_t datalen, void *user_data) {
        auto *self = static_cast<native_backend *>(user_data);
        if (!self->takes_datagram(datalen)) [[unlikely]]
            return 0;
        backend_event event;
        event.type          = backend_event::kind::datagram;
        event.connection_id = self->_connection_id;
        event.payload.assign(reinterpret_cast<const std::byte *>(data), reinterpret_cast<const std::byte *>(data + datalen));
        self->_events.push_back(std::move(event));
        ++self->_held_datagram_frames;
        self->_held_datagram_bytes += datalen;
        ++self->_stats.datagrams_received;
        return 0;
    }

    static int
    ack_datagram_cb(ngtcp2_conn *, uint64_t datagram_id, void *user_data) {
        auto *self = static_cast<native_backend *>(user_data);
        self->release_inflight_datagram(datagram_id, true);
        return 0;
    }

    static int
    lost_datagram_cb(ngtcp2_conn *, uint64_t datagram_id, void *user_data) {
        auto *self = static_cast<native_backend *>(user_data);
        self->release_inflight_datagram(datagram_id, false);
        return 0;
    }

    static int
    handshake_completed_cb(ngtcp2_conn *conn, void *user_data) {
        auto *self = static_cast<native_backend *>(user_data);
        if (!self->_alpn.empty() && self->negotiated_alpn().empty()) {
            ngtcp2_conn_set_tls_alert(conn, SSL_AD_NO_APPLICATION_PROTOCOL); // RFC 9001 §8.1: the read that failed writes the close
            self->queue_close_event(handshake_failed,                        // the code the read that fails writes, by the same function
                                    local_failure_error(NGTCP2_ERR_CALLBACK_FAILURE, SSL_AD_NO_APPLICATION_PROTOCOL, {}).error_code,
                                    "QUIC ALPN negotiation failed", close_code_space::local_transport);
            if (!self->_events.empty() && self->_events.back().type == backend_event::kind::connection_closed)
                self->_close_queued_ahead = self->_events.size() - 1; // its frame not written yet: unwritten() tells 0 if none leaves
            return NGTCP2_ERR_CALLBACK_FAILURE; // never a CONNECTION_CLOSE from inside a callback (ngtcp2_conn_write_connection_close)
        }
        self->_events.push_back({backend_event::kind::connected, self->_connection_id, 0, 0, self->negotiated_alpn(), {}});
        return 0;
    }

    // The code a close of this side tells, taken from the CONNECTION_CLOSE it writes (Huly QB-1284). At the end of the
    // class: the lines other repositories cite above it do not move.

    /// The order a server's drain tells its list in (Huly QB-1284): connection 0's close -- the server's own -- first,
    /// every other event in its order, then the connections' closes, last and in the order of their ids. Peers that one
    /// act ends -- close(), a restart, a failed transport -- are told in that order whatever the table's (a hash table:
    /// `3 1 2` under libstdc++, another order under MSVC's hash), and a connection's close stays the last event told of
    /// it (a close swapped into another's place went before its own connection's data, told after it). The whole list,
    /// not only what one gather added: a gather an allocation refused leaves in it what it moved, which the next drain
    /// tells ahead of its own gather, and a close() made in between queues connection 0's close after them. A list has
    /// one close of a connection at most -- a backend queues one in its life (queue_prepared_close(), one start), and
    /// the drain after a gather erases each connection whose close it moved --: the ids sort the closes whole. One pass
    /// keeps every other event in its order, the closes behind; connection 0's is rotated to the front, the peers'
    /// sorted: O(n + c log c) for n events and c closes, O(n) when no close moves; in place, nothing allocated. `Event`
    /// is `backend_event`: the test hooks count this step's moves and comparisons on an element of their own.
    template <typename Event>
    static void
    told_in_the_order_of_their_ids(std::vector<Event> &events) noexcept {
        std::size_t kept = 0; // [0, kept): every event that is no peer's close, in its order; [kept, read): closes
        for (std::size_t read = 0; read < events.size(); ++read) {
            if (events[read].type == backend_event::kind::connection_closed && events[read].connection_id != 0)
                continue;
            if (kept != read) // the close at `kept` goes where this event was: the closes are sorted below
                std::swap(events[kept], events[read]);
            ++kept;
        }
        const auto closes = events.begin() + static_cast<std::ptrdiff_t>(kept);
        const auto own    = std::find_if(events.begin(), closes, [](Event const &event) { // connection 0's: one at most
            return event.type == backend_event::kind::connection_closed;
        });
        if (own != closes)
            std::rotate(events.begin(), own, std::next(own));
        const auto by_id = [](Event const &a, Event const &b) {
            return a.connection_id < b.connection_id;
        };
        if (!std::is_sorted(closes, events.end(), by_id))
            std::sort(closes, events.end(), by_id);
    }

    /// A close whose CONNECTION_CLOSE left nothing -- ngtcp2 wrote no frame (a close type that writes none, a state that
    /// allows none), or its packet was not kept (its push threw) -- exchanged no code: its event tells 0, in no space
    /// (Huly QB-1284: a close tells the code a frame carried, 0 when none left this side). Its event, by identity --
    /// never by an equal code: the one prepared before the write when it is this close's own (`own`: no close was kept
    /// before it), or the one queued ahead of its frame (the ALPN check's, by its position). A prepared event that is
    /// another close's -- a kept one, told first, whose frame left or which was the peer's -- keeps its own.
    std::pair<std::uint64_t, close_code_space>
    unwritten(std::optional<backend_event> &told, bool own) noexcept {
        backend_event *event = told && own ? &*told : nullptr;
        if (!told && _close_queued_ahead && *_close_queued_ahead < _events.size())
            event = &_events[*_close_queued_ahead];
        _close_queued_ahead.reset();
        if (event) {
            event->error_code = 0;
            event->code_space = close_code_space::none;
        }
        return {0, close_code_space::none};
    }

    /// The code an application close of this side tells: the code given, as a QUIC varint can carry it (below 2^62, RFC
    /// 9000 §16; ngtcp2 aborts encoding more: such a code goes as 0), 0 when no connection writes a CONNECTION_CLOSE.
    /// The peer reads that number once the handshake is confirmed; before that ngtcp2 writes the transport's
    /// APPLICATION_ERROR (RFC 9000 §10.2.3), and the application's code survives on this side alone.
    [[nodiscard]] std::uint64_t
    application_code_given(std::uint64_t code) const noexcept {
        return (_server_parent || _conn) && code < (std::uint64_t{1} << 62) ? code : 0;
    }

    /// The space of the code `application_code_given()` tells: this side's application close where a connection writes
    /// it, none -- no code exchanged -- where none does (Huly QB-1284).
    [[nodiscard]] close_code_space
    application_space_given() const noexcept {
        return _server_parent || _conn ? close_code_space::local_application : close_code_space::none;
    }

    /// The space of the code a CONNECTION_CLOSE of this side carries: its frame's (RFC 9000 19.19); a close type that
    /// writes no frame -- an idle close, a version negotiation -- none (Huly QB-1284).
    [[nodiscard]] static close_code_space
    written_close_space(ngtcp2_ccerr const &ccerr) noexcept {
        switch (ccerr.type) {
            case NGTCP2_CCERR_TYPE_TRANSPORT:
                return close_code_space::local_transport;
            case NGTCP2_CCERR_TYPE_APPLICATION:
                return close_code_space::local_application;
            default:
                return close_code_space::none;
        }
    }

    /// A CONNECTION_CLOSE that `set` fills, `reason` its phrase.
    template <typename Code>
    [[nodiscard]] static ngtcp2_ccerr
    closing_error(void (*set)(ngtcp2_ccerr *, Code, const uint8_t *, size_t), std::type_identity_t<Code> code,
                  std::string_view reason) noexcept {
        ngtcp2_ccerr ccerr;
        ngtcp2_ccerr_default(&ccerr);
        set(&ccerr, code, reinterpret_cast<const uint8_t *>(reason.data()), reason.size());
        return ccerr;
    }

    /// The CONNECTION_CLOSE of a local failure ngtcp2 reported (`liberr`): a TLS alert the stack raised, CRYPTO_ERROR +
    /// the alert; the TLS stack's or qb's own failure without one, INTERNAL_ERROR (RFC 9001 §4.8); else -- a violation of
    /// the peer -- what ngtcp2 infers from its error.
    [[nodiscard]] static ngtcp2_ccerr
    local_failure_error(int liberr, std::uint8_t alert, std::string_view reason) noexcept {
        if (liberr == NGTCP2_ERR_CRYPTO || liberr == NGTCP2_ERR_CALLBACK_FAILURE)
            return closing_error(&ngtcp2_ccerr_set_transport_error, alert ? NGTCP2_CRYPTO_ERROR | alert : NGTCP2_INTERNAL_ERROR, reason);
        return closing_error(&ngtcp2_ccerr_set_liberr, liberr, reason);
    }

    /// A close of this side: the CONNECTION_CLOSE `ccerr` describes, written, and its event told with the code it carries.
    void
    close_writing(disconnect_reason why, ngtcp2_ccerr const &ccerr, std::string_view reason) {
        close_with(why, ccerr.error_code, reason, written_close_space(ccerr), [&] {
            const auto sent = _stats.packets_sent;
            if (_conn && !_closing)
                write_connection_close_packet(ccerr);
            return _stats.packets_sent != sent; // its packet kept: the close carried that code
        });
    }

    /// `reason`, ": ", then a library's words and, after ", TLS alert: ", the alert's own (Huly QB-1427), in place: no
    /// allocation (a close goes on whatever memory it finds).
    class phrase_buffer {
        std::array<char, 192> _text{};
        std::size_t           _size = 0;

        void
        put(std::string_view part) noexcept {
            const std::size_t taken = std::min(part.size(), _text.size() - _size);
            std::memcpy(_text.data() + _size, part.data(), taken);
            _size += taken;
        }

    public:
        phrase_buffer(std::string_view reason, char const *words, char const *alert = nullptr) noexcept {
            put(reason);
            if (words != nullptr) {
                put(": ");
                put(words);
            }
            if (alert != nullptr) {
                put(", TLS alert: ");
                put(alert);
            }
        }
        [[nodiscard]] std::string_view
        view() const noexcept {
            return {_text.data(), _size};
        }
    };

    // The stream limit this side opens to (Huly QB-1284). At the end of the class: the lines other repositories cite
    // above it do not move.

public:
    [[nodiscard]] bool
    do_tells_received_stop_sending(backend_hook) const noexcept override {
#if defined(NGTCP2_VERSION_NUM) && NGTCP2_VERSION_NUM >= 0x011800
        return true;
#else
        return false; // ngtcp2 before 1.24.0 has no callback for a received STOP_SENDING
#endif
    }

    std::optional<std::uint64_t>
    do_local_streams_left(std::uint64_t connection_id, stream_direction direction, backend_hook) const noexcept override {
        if (_server_parent) { // ngtcp2's credit, told always: a value, 0 when there is no such connection; 0 names the sole one
            const auto  named = named_connection(connection_id);
            const auto *child = server_connection(named);
            return child ? child->do_local_streams_left(named, direction, backend_hook{}) : std::optional<std::uint64_t>{0};
        }
        // Not up: none, closing -- this side wrote its close --, or its close queued (or kept, to be queued): draining
        // -- the one read that meets the peer's close queues it, and ngtcp2 still answers the credit it had --, or ended
        // with no CONNECTION_CLOSE -- the idle timeout, or a close whose frame could not be written: ngtcp2 neither
        // closing nor draining. 1 and more come from a live connection alone.
        if (!_conn || _closing || _close_event_queued || _lost_close.pending || connection_id != _connection_id)
            return 0;
#if NGTCP2_VERSION_NUM >= 0x011700 // 1.23.0 adds the readers of a const connection and deprecates the others
        return direction == stream_direction::bidirectional ? ngtcp2_conn_get_streams_bidi_left2(_conn)
                                                            : ngtcp2_conn_get_streams_uni_left2(_conn);
#else
        return direction == stream_direction::bidirectional ? ngtcp2_conn_get_streams_bidi_left(_conn)
                                                            : ngtcp2_conn_get_streams_uni_left(_conn);
#endif
    }

    std::optional<qb::io::endpoint>
    do_peer_endpoint(std::uint64_t connection_id, backend_hook) const noexcept override {
        if (_server_parent) { // id 0 names the sole child it holds, as for an open
            const auto  named = named_connection(connection_id);
            const auto *child = server_connection(named);
            return child ? child->do_peer_endpoint(named, backend_hook{}) : std::nullopt;
        }
        if (!_conn || connection_id != _connection_id || !ngtcp2_conn_get_handshake_completed(_conn) || close_was_told())
            return std::nullopt;
        if (!_moves) // the handshake's address, which it proved; a server's for a client
            return _remote;
#if NGTCP2_VERSION_NUM >= 0x011700 // 1.23.0 adds the reader of a const connection and deprecates the other
        const auto *path = ngtcp2_conn_get_path2(_conn);
#else
        const auto *path = ngtcp2_conn_get_path(_conn);
#endif
        // ngtcp2 sends to a peer's new address while it still validates it, and goes back to an address already validated
        // without a word: the one in use is told when it is a proven one, the last proven otherwise.
        qb::io::endpoint in_use;
        in_use.as_is_raw(path->remote.addr, path->remote.addrlen);
        return std::operator==(in_use, _remote) || _moves->holds(in_use) ? in_use : _moves->last();
    }

    std::optional<bool>
    do_started(backend_hook) const noexcept override {
        return _ever_started; // by a start that returned: one refused does not count (`refuse_a_second_start()`)
    }

private:
    /// Whether a drain handed over the close of this connection. A client's is told by its own drain; a server's by its
    /// listener's, which marks it there (`_close_listed`): asked before, each still knows its peer (Huly QB-1379).
    [[nodiscard]] bool
    close_was_told() const noexcept {
        return _close_event_queued && std::none_of(_events.begin(), _events.end(), [](backend_event const &event) {
                   return event.type == backend_event::kind::connection_closed;
               });
    }

    /// The addresses a peer has proven to receive at after the handshake's (`_remote`), the last ones: made by its first move,
    /// for `do_peer_endpoint()` (Huly QB-1379).
    struct proven_addresses {
        std::array<qb::io::endpoint, 4> addresses;
        std::size_t                     count = 0; ///< proven ever: the last one's place is that of `count - 1`

        void
        add(qb::io::endpoint const &address) noexcept {
            addresses[count++ % addresses.size()] = address;
        }
        [[nodiscard]] qb::io::endpoint const &
        last() const noexcept {
            return addresses[(count - 1) % addresses.size()];
        }
        [[nodiscard]] bool
        holds(qb::io::endpoint const &address) const noexcept {
            for (std::size_t i = 0; i < std::min(count, addresses.size()); ++i)
                if (std::operator==(addresses[i], address))
                    return true;
            return false;
        }
    };
    std::unique_ptr<proven_addresses> _moves;

    /// The peer answered the challenge sent on `path`: its address there is proven (RFC 9000 section 8.2).
    static int
    path_validation_cb(ngtcp2_conn *, uint32_t, const ngtcp2_path *path, const ngtcp2_path *, ngtcp2_path_validation_result result,
                       void *user_data) {
        if (result == NGTCP2_PATH_VALIDATION_RESULT_SUCCESS) {
            auto &self = *static_cast<native_backend *>(user_data);
            if (!self._moves)
                self._moves.reset(new (std::nothrow) proven_addresses{}); // no memory: the last address told stays
            qb::io::endpoint address;
            address.as_is_raw(path->remote.addr, path->remote.addrlen);
            if (self._moves && !self._moves->holds(address))
                self._moves->add(address);
        }
        return 0;
    }

    /// `callbacks` with the two that tell a raise of the stream limit this side opens to, and the one of a proven path.
    static ngtcp2_callbacks
    with_stream_limit_callbacks(ngtcp2_callbacks callbacks) noexcept {
        callbacks.extend_max_local_streams_bidi = &guarded<extend_max_local_streams_bidi_cb>::call;
        callbacks.extend_max_local_streams_uni  = &guarded<extend_max_local_streams_uni_cb>::call;
        callbacks.path_validation               = &guarded<path_validation_cb>::call;
        return callbacks;
    }

    static int
    extend_max_local_streams_bidi_cb(ngtcp2_conn *, uint64_t max_streams, void *user_data) {
        static_cast<native_backend *>(user_data)->queue_stream_limit_raised(stream_direction::bidirectional, max_streams);
        return 0;
    }

    static int
    extend_max_local_streams_uni_cb(ngtcp2_conn *, uint64_t max_streams, void *user_data) {
        static_cast<native_backend *>(user_data)->queue_stream_limit_raised(stream_direction::unidirectional, max_streams);
        return 0;
    }

    /// A raise of the limit queued, told with the other events (`drain_events()`): never from inside ngtcp2's call.
    void
    queue_stream_limit_raised(stream_direction direction, std::uint64_t limit) {
        backend_event event{backend_event::kind::stream_limit_raised, _connection_id, 0, limit, {}, {}};
        event.direction = direction;
        _events.push_back(std::move(event));
    }

    /// A child's: a drain listed its close (`_server_closed_connections`), told; the drain after erases it (Huly QB-1284).
    bool _close_listed = false;
    /// A child's: the statistics it contributes to its listener's, as last settled -- none once its close is listed.
    stats _counted{};
    /// A child's: its slot in the listener's `_rtt_heap`, `no_slot` when it holds none.
    std::size_t _rtt_slot = static_cast<std::size_t>(-1);
    /// A listener's: the sums of its children's `_counted`, and a max-heap of those not listed by their smoothed RTT.
    stats                         _children_counted{};
    std::vector<native_backend *> _rtt_heap;
    /// A child's last sampled deadline, heap slot and link in the timer's list of due connections.
    /// A read, a credit, a reset or a stop can leave the sample old until the write it made due, or until refresh_expiries(), which
    /// next_timeout() and a timer pass call first. One decision is taken on an old one: a packet drain's, which gives that connection its one
    /// attempt whatever the sample says. The heap is in the order of the samples kept, old ones among them.
    std::chrono::steady_clock::time_point _deadline      = std::chrono::steady_clock::time_point::max();
    std::size_t                           _deadline_slot = static_cast<std::size_t>(-1);
    native_backend                       *_due_next      = nullptr;
    /// A listener keeps its heap and a list of the connections whose next write will refresh their deadline.
    /// The link back to the slot that points at this child makes removal constant-time even on a close.
    mutable std::vector<native_backend *> _deadline_heap;
    mutable native_backend               *_expiry_head = nullptr;
    native_backend                       *_expiry_next = nullptr;
    native_backend                      **_expiry_link = nullptr;
    /// A child's: a write attempt is owed it -- by a call that left something for the library to write and nothing that
    /// says so (a reset, a stop), or by a drain that found it due --; its drain_packets() pays it.
    bool _attempt_owed = false;
    bool _expiry_dirty = false; ///< ngtcp2 can have changed its expiry since the last sample.
    /// A child's: whether it is in its listener's list of the connections that have work, and its links there.
    bool            _ready      = false;
    native_backend *_ready_prev = nullptr;
    native_backend *_ready_next = nullptr;
    /// A child's: whether it counts among its listener's `_children_wanting`, as last settled.
    bool _counted_wants = false;
    /// A listener's: the list of its children that have work (`has_work()`), first in first out, and the number of
    /// its children whose wants_write() is true.
    native_backend *_ready_head       = nullptr;
    native_backend *_ready_tail       = nullptr;
    std::size_t     _children_wanting = 0;

    // The listener's sums count each child until its close is listed. An access guard settles the
    // child on return or on an exception. Accept and close listing settle it directly. A successful
    // credit return on an already pending write changes neither the statistics nor the ready list.
    // The RTT heap and sums therefore also serve a caller between a read and a drain (QB-1284).
    // A reset or a stop moves no statistic: `Statistics` is false for it, and the sums are left as they are.
    template <bool Statistics>
    class child_access {
    public:
        child_access(native_backend &listener, native_backend &child) noexcept
            : _listener(listener)
            , _child(child) {}
        child_access(child_access const &)            = delete;
        child_access &operator=(child_access const &) = delete;
        ~child_access() {
            if constexpr (Statistics)
                _listener.settle(_child);
            else
                _listener.settle_work_and_deadline(_child);
        }
        native_backend *
        operator->() const noexcept {
            return &_child;
        }

    private:
        native_backend &_listener;
        native_backend &_child;
    };

    [[nodiscard]] child_access<true>
    access(native_backend &child) noexcept {
        return {*this, child};
    }

    /// `access()` for a reset or a stop.
    [[nodiscard]] child_access<false>
    access_to_end_a_stream(native_backend &child) noexcept {
        return {*this, child};
    }

    static constexpr std::size_t no_slot = static_cast<std::size_t>(-1);

    /// The fields a listener sums over its children, `part` added to `into` (modulo 2^64, as the sums were).
    static void
    add_counted(stats &into, stats const &part) noexcept {
        into.bytes_sent += part.bytes_sent;
        into.bytes_received += part.bytes_received;
        into.packets_sent += part.packets_sent;
        into.packets_received += part.packets_received;
        into.packets_lost += part.packets_lost;
        into.retransmits += part.retransmits;
        into.datagrams_sent += part.datagrams_sent;
        into.datagrams_received += part.datagrams_received;
        into.datagrams_lost += part.datagrams_lost;
        into.datagrams_acked += part.datagrams_acked;
        into.active_streams += part.active_streams;
        into.bytes_in_flight += part.bytes_in_flight;
        into.congestion_window += part.congestion_window;
    }

    /// The same fields of `part` taken out of `from`.
    static void
    remove_counted(stats &from, stats const &part) noexcept {
        from.bytes_sent -= part.bytes_sent;
        from.bytes_received -= part.bytes_received;
        from.packets_sent -= part.packets_sent;
        from.packets_received -= part.packets_received;
        from.packets_lost -= part.packets_lost;
        from.retransmits -= part.retransmits;
        from.datagrams_sent -= part.datagrams_sent;
        from.datagrams_received -= part.datagrams_received;
        from.datagrams_lost -= part.datagrams_lost;
        from.datagrams_acked -= part.datagrams_acked;
        from.active_streams -= part.active_streams;
        from.bytes_in_flight -= part.bytes_in_flight;
        from.congestion_window -= part.congestion_window;
    }

    void
    settle_work(native_backend &child) noexcept {
        // Its work and its write test, whether listed or not: a listed connection's last packets -- its close -- still go.
        if (const bool wants = child.wants_write(); wants != child._counted_wants) {
            child._counted_wants = wants;
            wants ? ++_children_wanting : --_children_wanting;
        }
        if (const bool work = child.has_work(); work != child._ready)
            work ? ready_link(child) : ready_unlink(child);
    }

    void
    settle(native_backend &child) noexcept {
        const auto previous_rtt = rtt_of(&child);
        remove_counted(_children_counted, child._counted);
        child._counted = child._close_listed ? stats{} : child._stats;
        add_counted(_children_counted, child._counted);
        settle_work(child);
        if (child._close_listed) {
            rtt_heap_remove(child);
            // The next drain of events erases it: a link left in the deferred list would be read after that. The call that told
            // the close read the deadline as it settled, so none is left today; one left all the same is let go here, where no
            // assertion is compiled.
            assert(!child._expiry_link && "a connection is listed closed with its deadline still deferred");
            forget_expiry(child);
            deadline_heap_remove(child); // a listed close has no deadline
            return;
        }
        if (child._rtt_slot == no_slot)
            rtt_heap_push(child); // at accept, its room made there
        else if (previous_rtt != rtt_of(&child))
            rtt_heap_sift(child._rtt_slot);
        settle_deadline(child);
    }

    /// A child not listed, after a call that moved none of its statistics.
    void
    settle_work_and_deadline(native_backend &child) noexcept {
        assert(!child._close_listed && "a listed close has no stream left to end");
        settle_work(child);
        settle_deadline(child);
    }

    void
    settle_deadline(native_backend &child) noexcept {
        // A read or a credit leaves an unconditional write pending, a reset or a stop an attempt owed. Defer the library call, including
        // through a drain of events, but keep the heap slot. A close uses qb's own deadline immediately.
        if (child._expiry_dirty && (child._transport_pending || child._attempt_owed) && !child.close_told_last()) {
            if (!child._expiry_link) {
                child._expiry_next = _expiry_head;
                if (_expiry_head)
                    _expiry_head->_expiry_link = &child._expiry_next;
                child._expiry_link = &_expiry_head;
                _expiry_head       = &child;
            }
        } else if (child._expiry_dirty || child.close_told_last()) {
            refresh_expiry(child);
        }
        // A timer or a due drain took the slot out before making the call.
        if (child._deadline_slot == no_slot)
            deadline_heap_push(child);
    }

    static void
    forget_expiry(native_backend &child) noexcept {
        if (!child._expiry_link)
            return;
        *child._expiry_link = child._expiry_next;
        if (child._expiry_next)
            child._expiry_next->_expiry_link = child._expiry_link;
        child._expiry_link = nullptr;
        child._expiry_next = nullptr;
    }

    void
    refresh_expiry(native_backend &child) const noexcept {
        forget_expiry(child);
        child._expiry_dirty = false;
#ifdef QB_IO_QUIC_TEST_HOOKS
        if (!oracle_attempting && child._conn && !child.close_told_last())
            ++child._expiry_reads;
#endif
        const auto previous = child._deadline;
        child._deadline     = child.next_timeout();
        if (child._deadline_slot != no_slot && previous != child._deadline)
            deadline_heap_sift(child._deadline_slot);
    }

    void
    refresh_expiries() const noexcept {
        while (_expiry_head)
            refresh_expiry(*_expiry_head);
    }

    /// Whether a write attempt made now can give a connection's drains something -- a datagram or an event: an attempt
    /// owed by a call that left something to write, one a read or a credit made due, packets or events it holds, a close
    /// kept without its event (Huly QB-1284). Stream data and DATAGRAMs left queued are not: every queue was offered to
    /// the library when it was filled, and what is left waits for what a read brings -- credit, an acknowledgement that
    /// opens the window -- or for the library's expiry -- its pacing instant, a loss timer --: the read makes the attempt
    /// due, the expiry makes the connection due at its deadline (a drain then gives it a write attempt, drain_packets(),
    /// the timer pass its expiry).
    [[nodiscard]] bool
    has_work() const noexcept {
        return _attempt_owed || _transport_pending || !_packets.empty() || !_events.empty() || _lost_close.pending;
    }

    void
    ready_link(native_backend &child) noexcept {
        child._ready                                           = true;
        child._ready_prev                                      = _ready_tail;
        child._ready_next                                      = nullptr;
        (_ready_tail ? _ready_tail->_ready_next : _ready_head) = &child;
        _ready_tail                                            = &child;
    }

    void
    ready_unlink(native_backend &child) noexcept {
        if (!child._ready)
            return;
        (child._ready_prev ? child._ready_prev->_ready_next : _ready_head) = child._ready_next;
        (child._ready_next ? child._ready_next->_ready_prev : _ready_tail) = child._ready_prev;
        child._ready                                                       = false;
        child._ready_prev                                                  = nullptr;
        child._ready_next                                                  = nullptr;
    }

    void
    deadline_heap_place(std::size_t slot, native_backend *child) const noexcept {
        _deadline_heap[slot]  = child;
        child->_deadline_slot = slot;
    }

    /// The child at `slot` moved up or down to where its deadline belongs.
    void
    deadline_heap_sift(std::size_t slot) const noexcept {
        native_backend *const child = _deadline_heap[slot];
        while (slot > 0 && child->_deadline < _deadline_heap[(slot - 1) / 2]->_deadline) {
            deadline_heap_place(slot, _deadline_heap[(slot - 1) / 2]);
            slot = (slot - 1) / 2;
        }
        for (std::size_t earlier = 2 * slot + 1; earlier < _deadline_heap.size(); earlier = 2 * slot + 1) {
            if (earlier + 1 < _deadline_heap.size() && _deadline_heap[earlier + 1]->_deadline < _deadline_heap[earlier]->_deadline)
                ++earlier;
            if (!(_deadline_heap[earlier]->_deadline < child->_deadline))
                break;
            deadline_heap_place(slot, _deadline_heap[earlier]);
            slot = earlier;
        }
        deadline_heap_place(slot, child);
    }

    void
    deadline_heap_push(native_backend &child) noexcept {
        _deadline_heap.push_back(&child); // within the capacity accept reserved: no allocation
        deadline_heap_sift(_deadline_heap.size() - 1);
    }

    void
    deadline_heap_remove(native_backend &child) noexcept {
        if (child._deadline_slot == no_slot)
            return;
        const auto slot = std::exchange(child._deadline_slot, no_slot);
        auto      *last = _deadline_heap.back();
        _deadline_heap.pop_back();
        if (last != &child) {
            deadline_heap_place(slot, last);
            deadline_heap_sift(slot);
        }
    }

    [[nodiscard]] static std::uint64_t
    rtt_of(native_backend const *child) noexcept {
        return child->_counted.smoothed_rtt_us;
    }

    void
    rtt_heap_place(std::size_t slot, native_backend *child) noexcept {
        _rtt_heap[slot]  = child;
        child->_rtt_slot = slot;
    }

    /// The child at `slot` moved up or down to where its RTT belongs.
    void
    rtt_heap_sift(std::size_t slot) noexcept {
        native_backend *const child = _rtt_heap[slot];
        while (slot > 0 && rtt_of(_rtt_heap[(slot - 1) / 2]) < rtt_of(child)) {
            rtt_heap_place(slot, _rtt_heap[(slot - 1) / 2]);
            slot = (slot - 1) / 2;
        }
        for (std::size_t larger = 2 * slot + 1; larger < _rtt_heap.size(); larger = 2 * slot + 1) {
            if (larger + 1 < _rtt_heap.size() && rtt_of(_rtt_heap[larger + 1]) > rtt_of(_rtt_heap[larger]))
                ++larger;
            if (rtt_of(_rtt_heap[larger]) <= rtt_of(child))
                break;
            rtt_heap_place(slot, _rtt_heap[larger]);
            slot = larger;
        }
        rtt_heap_place(slot, child);
    }

    void
    rtt_heap_push(native_backend &child) noexcept {
        _rtt_heap.push_back(&child); // within the capacity accept reserved: no allocation
        rtt_heap_sift(_rtt_heap.size() - 1);
    }

    void
    rtt_heap_remove(native_backend &child) noexcept {
        if (child._rtt_slot == no_slot)
            return;
        const auto slot = std::exchange(child._rtt_slot, no_slot);
        auto      *last = _rtt_heap.back();
        _rtt_heap.pop_back();
        if (last != &child) {
            rtt_heap_place(slot, last);
            rtt_heap_sift(slot);
        }
    }

#ifdef QB_IO_QUIC_SERVER_ORACLE

public:
    /// A violation of the oracle: one line that names the invariant and the connection, and the end of the process.
    [[noreturn]] static void
    oracle_broken(char const *what, std::uint64_t id) noexcept {
        std::fprintf(stderr, "qb: a QUIC server's kept state is wrong: %s (connection %llu)\n", what, static_cast<unsigned long long>(id));
        std::fflush(stderr);
        std::abort();
    }

    /// A listener's kept state held against the walks it replaced, after each of its public calls (checked_native_backend):
    /// every connection id that routes names a held connection;
    /// the list of the closes listed names held and marked connections, each once, and every marked connection; the
    /// list of the connections that have work is linked both ways, from its head to its tail, and holds exactly those
    /// whose has_work() is true; after a drain, every connection due at its time got its write attempt; each
    /// connection's write test is counted as it is; each connection's part of the statistics is its statistics -- none
    /// once its close is listed -- and the sums and largest RTT equal a walk's; every connection not listed holds its
    /// slot in both heaps. A deferred key belongs to a connection already owed a write. The
    /// remaining keys must match the library. One walk each of the close, work and deferred lists
    /// and of the connections themselves. check_unlisted_have_nothing() follows a drain's.
    void
    check_server_invariants() const noexcept {
        if (!_server_parent)
            return;
        const auto broken = [](char const *what, std::uint64_t id) noexcept {
            oracle_broken(what, id);
        };
        // The list of the closes: each id names a marked child, once -- the child's `_oracle_seen` says the list named it.
        for (auto const id : _server_closed_connections) {
            const auto it = _server_connections.find(id);
            if (it == _server_connections.end())
                broken("a listed close names no connection the listener holds", id);
            if (!it->second->_close_listed)
                broken("a listed close's connection is not marked", id);
            if (std::exchange(it->second->_oracle_seen, true))
                broken("the list of the closes holds an id twice", id);
        }
        for (auto const &[key, id] : _server_cid_index)
            if (_server_connections.find(id) == _server_connections.end())
                broken("a connection id routes to no connection the listener holds", id);
        // The ready list: linked both ways, each node a connection the listener holds, marked as linked.
        if (!_ready_head && _ready_tail)
            broken("the list of the connections that have work is empty and has a tail", _ready_tail->_connection_id);
        std::size_t linked = 0;
        for (native_backend const *child = _ready_head, *prev = nullptr; child; prev = child, child = child->_ready_next, ++linked) {
            if (child->_ready_prev != prev || !child->_ready)
                broken("the list of the connections that have work is broken", child->_connection_id);
            const auto it = _server_connections.find(child->_connection_id);
            if (it == _server_connections.end() || it->second.get() != child)
                broken("the list of the connections that have work holds one the listener does not", child->_connection_id);
            if (!child->_ready_next && child != _ready_tail)
                broken("the list of the connections that have work ends before its tail", child->_connection_id);
        }
        std::size_t deferred = 0, pending = 0;
        for (auto **link = &_expiry_head; *link; link = &(*link)->_expiry_next) {
            const auto &child = **link;
            if (++deferred > _server_connections.size() || child._expiry_link != link || !child._expiry_dirty
                || (!child._transport_pending && !child._attempt_owed) || !child._ready || child._close_listed || child.close_told_last())
                broken("a deferred deadline has no pending writer or its list is broken", child._connection_id);
        }
        stats       walked{};
        std::size_t marked = 0, in_heap = 0, ready = 0, wanting = 0;
        for (auto const &entry : _server_connections) {
            auto const &child = *entry.second;
            if (child._conn && !child._started && !child.close_told_last())
                broken("a connection has stopped with no close queued or kept, and its next write would leave its deadline unmarked",
                       entry.first);
            if (child.has_work() != child._ready)
                broken(child._ready ? "a connection with no work is in the list of the connections that have work"
                                    : "a connection with work -- a write owed or due, packets, events, a kept close -- is not in the list "
                                      "of the connections that have work",
                       entry.first);
            ready += child._ready ? 1 : 0;
            if (_oracle_drain_check && !child._ready && !child._close_listed && child._deadline <= _oracle_drain_time
                && child._oracle_attempted_in != _oracle_drains)
                broken("a connection due at the drain's time was given no write attempt", entry.first);
            if (child.wants_write() != child._counted_wants)
                broken("a connection's write test is not counted as it is (a change not settled)", entry.first);
            wanting += child._counted_wants ? 1 : 0;
            if (child._close_listed && !child._oracle_seen)
                broken("a marked connection's close is not listed", entry.first);
            child._oracle_seen = false;
            marked += child._close_listed ? 1 : 0;
            stats const part = child._close_listed ? stats{} : child._stats;
            // Compared as bytes: every field a std::uint64_t, no padding -- equal bytes, equal values.
            static_assert(std::has_unique_object_representations_v<stats>);
            if (std::memcmp(&part, &child._counted, sizeof(stats)) != 0)
                broken("a connection's part of the statistics is not its statistics (a change not settled)", entry.first);
            add_counted(walked, part);
            if (child._close_listed) {
                if (child._rtt_slot != no_slot)
                    broken("a listed connection holds a slot in the RTT heap", entry.first);
                if (child._deadline_slot != no_slot)
                    broken("a listed connection holds a slot in the deadline heap", entry.first);
                if (child.next_timeout() != std::chrono::steady_clock::time_point::max())
                    broken("a listed connection has a deadline, which the deadline heap does not hold", entry.first);
                continue;
            }
            if (child._rtt_slot >= _rtt_heap.size() || _rtt_heap[child._rtt_slot] != &child)
                broken("a connection's slot in the RTT heap is wrong", entry.first);
            if (child._expiry_dirty) {
                ++pending;
                if (!child._expiry_link)
                    broken("a pending deadline is missing from the list", entry.first);
            } else if (child._expiry_link || child._deadline != child.next_timeout()) {
                broken("a connection's kept deadline is not the library's reading (a change not settled)", entry.first);
            }
            if (child._deadline_slot >= _deadline_heap.size() || _deadline_heap[child._deadline_slot] != &child)
                broken("a connection's slot in the deadline heap is wrong", entry.first);
            if (child._due_next)
                broken("a connection is left in a timer pass's list of the due", entry.first);
            if (!std::is_sorted(child._reset_here.begin(), child._reset_here.end()))
                broken("the notes of the streams a connection reset are out of order", entry.first);
            if (child._conn
                && !std::all_of(child._reset_here.begin(), child._reset_here.end(), [&](auto id) { return entry.second->holds_stream(id); }))
                broken("the note of a stream reset outlived the stream", entry.first);
            ++in_heap;
        }
        if (marked != _server_closed_connections.size())
            broken("the closes listed are not as many as the marked connections", 0);
        _oracle_drain_check = false; // the clause holds right after a drain
        if (ready != linked)
            broken("the list of the connections that have work does not hold every connection marked as in it", 0);
        if (wanting != _children_wanting)
            broken("the count of the connections that want to write is not the number counted", 0);
        if (deferred != pending)
            broken("the list of pending deadlines holds another set than the connections", 0);
        if (in_heap != _rtt_heap.size())
            broken("the RTT heap holds another set than the connections not listed", 0);
        if (in_heap != _deadline_heap.size())
            broken("the deadline heap holds another set than the connections not listed", 0);
        for (std::size_t slot = 1; slot < _deadline_heap.size(); ++slot)
            if (_deadline_heap[slot]->_deadline < _deadline_heap[(slot - 1) / 2]->_deadline)
                broken("the deadline heap is out of order", _deadline_heap[slot]->_connection_id);
        for (std::size_t slot = 1; slot < _rtt_heap.size(); ++slot)
            if (rtt_of(_rtt_heap[(slot - 1) / 2]) < rtt_of(_rtt_heap[slot]))
                broken("the RTT heap is out of order", _rtt_heap[slot]->_connection_id);
        static_assert(std::has_unique_object_representations_v<stats>); // as above
        if (std::memcmp(&walked, &_children_counted, sizeof(stats)) != 0)
            broken("the statistics' sums are not a walk's over the connections", 0);
    }

    /// After a drain, the reason for work the list itself may not know: each connection neither listed, nor marked, nor
    /// due at the time read first gets the write attempt a walk gave every connection, the library given that time --
    /// before the connection's expiry, so nothing its expiry asks for is written --, and one that gives a datagram or an
    /// event had work its list does not hold. The attempt is the oracle's: not counted among the connection's own, taking
    /// no injected failure; the connection is settled after it. O(N) attempts after each drain, in the oracle's build only.
    /// Its limits. Its attempt is the product's own writer (drain_transport()): a hold that writer makes in front of the
    /// library -- what it offers first -- is invisible to it. An allocation that fails in its attempt is swallowed, and the
    /// writer then owes the connection an attempt (its `_transport_pending`): a hooks build gives that connection one
    /// attempt the product build does not.
    void
    check_unlisted_have_nothing() noexcept {
        if (!_server_parent || !std::exchange(_oracle_unlisted_check, false))
            return;
        const auto before = std::chrono::steady_clock::now();
        for (auto &entry : _server_connections) {
            native_backend &child = *entry.second;
            if (child._ready || child._close_listed || child._deadline <= before)
                continue;
#ifdef QB_IO_QUIC_TEST_HOOKS
            const auto counted = child._write_attempts;
            oracle_attempting  = true;
#endif
            child._oracle_write_time = before; // the library given the time read first: its expiry not reached at it
            try {
                child.drain_transport();
            } catch (...) {
                // an allocation: its attempt is owed again (drain_transport()), and the next drain makes it
            }
            child._oracle_write_time.reset();
#ifdef QB_IO_QUIC_TEST_HOOKS
            child._write_attempts = counted;
#endif
            if (!child._packets.empty() || !child._events.empty() || child._lost_close.pending)
                oracle_broken("a connection not in the list of the connections that have work had something to write", entry.first);
            settle(child);
#ifdef QB_IO_QUIC_TEST_HOOKS
            oracle_attempting = false;
#endif
        }
    }

private:
    /// A child's, during one check: the list named it (check_server_invariants() sets it and clears it in the same call).
    mutable bool _oracle_seen = false;
    /// A listener's: its last drain's time and number, and whether the check after it is still owed; a child's: the
    /// number of the drain that last gave it a write attempt.
    std::chrono::steady_clock::time_point _oracle_drain_time{};
    std::uint64_t                         _oracle_drains       = 0;
    mutable bool                          _oracle_drain_check  = false;
    std::uint64_t                         _oracle_attempted_in = 0;
    /// A listener's: whether check_unlisted_have_nothing() is owed (set by a drain, cleared by the check).
    bool _oracle_unlisted_check = false;
    /// A child's, during the oracle's own write attempt: the time its writer gives the library instead of the clock's.
    std::optional<std::chrono::steady_clock::time_point> _oracle_write_time;
    /// A listener's: the children its walks visited, each walk -- written by its own calls only, so two listeners on two
    /// threads share nothing (`QB_IO_QUIC_VISITED()`; read by the hooks).
    mutable std::uint64_t _children_visited = 0;
#endif

#ifdef QB_IO_QUIC_TEST_HOOKS

public:
    void
    reset_stream_write_for_test(std::uint64_t stream_id, std::uint64_t application_error_code) {
        if (!_conn || ngtcp2_conn_shutdown_stream_write(_conn, 0, static_cast<int64_t>(stream_id), application_error_code) != 0)
            throw std::runtime_error("test peer write-half reset failed");
    }

    [[nodiscard]] bool
    retry_secret_ready_for_test() const noexcept {
        return _retry_secret_ready;
    }
    friend std::pair<int, std::uint64_t> received_close_of(native_backend &peer); // QB-1275's witnesses, at the end
    [[nodiscard]] bool
    retry_secret_zeroed_for_test() const noexcept {
        return std::all_of(_retry_secret.begin(), _retry_secret.end(), [](std::uint8_t byte) { return byte == 0; });
    }
    // The stream chunks a connection holds queued, {frames, bytes} -- a listener's child named by its id, whatever its
    // state; no value when the listener holds no such child (Huly QB-1284).
    [[nodiscard]] std::optional<std::pair<std::uint64_t, std::uint64_t>>
    queued_stream_for_test(std::uint64_t connection_id) const noexcept {
        if (!_server_parent)
            return std::pair{_queued_stream_frames, _queued_stream_bytes};
        const auto it = _server_connections.find(connection_id);
        return it == _server_connections.end() ? std::nullopt : it->second->queued_stream_for_test(0);
    }
    [[nodiscard]] std::uint64_t
    children_visited_for_test() const noexcept {
        return _children_visited;
    }
    // The write attempts a connection was given (drain_transport() past its start) -- a listener's child named by its
    // id; no value when the listener holds no such child (Huly QB-1284).
    [[nodiscard]] std::optional<std::uint64_t>
    write_attempts_for_test(std::uint64_t connection_id) const noexcept {
        if (!_server_parent)
            return _write_attempts;
        const auto it = _server_connections.find(connection_id);
        return it == _server_connections.end() ? std::nullopt : std::optional<std::uint64_t>{it->second->_write_attempts};
    }
    std::uint64_t _write_attempts = 0;

    std::optional<std::uint64_t>
    expiry_reads_for_test(std::uint64_t connection_id) const noexcept {
        const auto it = _server_connections.find(connection_id);
        return it == _server_connections.end() ? std::nullopt : std::optional<std::uint64_t>{it->second->_expiry_reads};
    }
    std::uint64_t _expiry_reads = 0;
    // The connection ids the library takes for the child `connection_id`, those it announced to its peer among them, whatever
    // the listener's index holds; none when it holds no such child (Huly QB-1284).
    [[nodiscard]] std::vector<std::string>
    connection_ids_for_test(std::uint64_t connection_id) const {
        std::vector<std::string> ids;
        const auto               it = _server_connections.find(connection_id);
        if (!_server_parent || it == _server_connections.end() || !it->second->_conn)
            return ids;
        std::vector<ngtcp2_cid> cids(conn_get_scid(it->second->_conn, nullptr));
        conn_get_scid(it->second->_conn, cids.data());
        for (auto const &cid : cids)
            ids.push_back(cid_key(cid));
        return ids;
    }
    // The deadline a listener keeps for its child `connection_id` (the library's reading after the child's last call); no
    // value when it holds no such child, or keeps it in no heap -- its close listed (Huly QB-1284).
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
    kept_deadline_for_test(std::uint64_t connection_id) const noexcept {
        const auto it = _server_connections.find(connection_id);
        if (!_server_parent || it == _server_connections.end() || it->second->_deadline_slot == no_slot)
            return std::nullopt;
        return it->second->_deadline;
    }
    // The deadline the library gives for the child `connection_id` at this instant, whatever the listener keeps for it: a
    // read alone, neither the kept deadline nor its count of samples moves. No value when it holds no such child.
    [[nodiscard]] std::optional<std::chrono::steady_clock::time_point>
    library_deadline_for_test(std::uint64_t connection_id) const noexcept {
        const auto it = _server_connections.find(connection_id);
        if (!_server_parent || it == _server_connections.end())
            return std::nullopt;
        return it->second->next_timeout();
    }
    // The child `connection_id` told closed and listed as drain_events() lists it, but without the settling between the two
    // that reads its deadline: the only way a listed connection still has a deferred one. A failed allocation cannot leave
    // it, settle() makes none. False, and nothing done, when the listener holds no such child or its deadline is not deferred.
    bool
    list_close_with_deferred_deadline_for_test(std::uint64_t connection_id) {
        const auto it = _server_connections.find(connection_id);
        if (!_server_parent || it == _server_connections.end() || !it->second->_expiry_link)
            return false;
        native_backend &child = *it->second;
        child.queue_close_event(disconnect_reason::application_close, 0, "listed");
        child._events.clear(); // told
        _server_closed_connections.push_back(connection_id);
        child._close_listed = true;
        settle(child);
        return true;
    }
    // One wrong kept datum planted in the child `connection_id`, for the oracle to find (Huly QB-1284): its part of the
    // statistics, its kept deadline, its readiness, or a frame the library holds for it (a reset of `stream_id`) with
    // nothing owing its attempt. False when the listener holds no such child.
    bool
    plant_kept_state_error_for_test(std::uint64_t connection_id, int family, std::uint64_t stream_id) noexcept {
        const auto it = _server_connections.find(connection_id);
        if (!_server_parent || it == _server_connections.end() || !it->second->_conn)
            return false;
        native_backend &child = *it->second;
        switch (family) {
            case 0:
                ++child._counted.bytes_sent;
                return true;
            case 1:
                child._deadline -= std::chrono::seconds(1);
                return true;
            case 2:
                child._transport_pending = true;
                return true;
            default:
                return ngtcp2_conn_shutdown_stream(child._conn, 0, static_cast<int64_t>(stream_id), 0) == 0;
        }
    }
    // The step a server's drain orders its list with, on `events` (Huly QB-1284): the drain's own for `backend_event`,
    // the same step on the counting element of `test::order_drain_list_cost()`.
    template <typename Event>
    static void
    order_for_test(std::vector<Event> &events) noexcept {
        told_in_the_order_of_their_ids(events);
    }
#endif
};

#ifdef QB_IO_QUIC_SERVER_ORACLE
/// The native backend as make_native_backend() returns it where the oracle is compiled: each public call forwarded, and
/// after each one that can change a listener -- the statistics read included -- its kept state checked against the walks
/// it replaced (`check_server_invariants()`). Same allocation as the backend alone: it holds the backend, not a pointer.
class checked_native_backend final : public backend {
    struct checked_after {
        native_backend const &backend;
        ~checked_after() {
            backend.check_server_invariants();
        }
    };

public:
    native_backend inner;

    void
    configure(settings const &config) override {
        inner.configure(config);
    }
    void
    start_server(qb::io::endpoint const &local, std::vector<std::string> const &alpn_protocols, tls_config const &tls) override {
        checked_after after{inner};
        inner.start_server(local, alpn_protocols, tls);
    }
    void
    start_client(qb::io::endpoint const &local, qb::io::endpoint const &remote, std::vector<std::string> const &alpn_protocols,
                 tls_config const &tls) override {
        inner.start_client(local, remote, alpn_protocols, tls);
    }
    void
    on_udp_datagram(packet_view datagram) override {
        checked_after after{inner};
        inner.on_udp_datagram(datagram);
    }
    void
    on_timeout(std::chrono::steady_clock::time_point now) override {
        checked_after after{inner};
        inner.on_timeout(now);
    }
    [[nodiscard]] std::chrono::steady_clock::time_point
    next_timeout() const override {
        checked_after after{inner};
        return inner.next_timeout();
    }
    [[nodiscard]] bool
    wants_write() const noexcept override {
        return inner.wants_write();
    }
    std::vector<packet>
    drain_packets() override {
        struct unlisted_after {
            native_backend &backend;
            ~unlisted_after() {
                backend.check_unlisted_have_nothing();
            }
        } unlisted{inner}; // after the invariants' check below
        checked_after after{inner};
        return inner.drain_packets();
    }
    std::vector<backend_event>
    drain_events() override {
        checked_after after{inner};
        return inner.drain_events();
    }
    [[nodiscard]] std::uint64_t
    open_stream(stream_direction direction) override {
        checked_after after{inner};
        return inner.open_stream(direction);
    }
    [[nodiscard]] std::uint64_t
    open_stream(std::uint64_t connection_id, stream_direction direction) override {
        checked_after after{inner};
        return inner.open_stream(connection_id, direction);
    }
    void
    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) override {
        checked_after after{inner};
        inner.send_stream_data(connection_id, stream_id, data, fin);
    }
    void
    extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) override {
        checked_after after{inner};
        inner.extend_stream_credit(connection_id, stream_id, bytes);
    }
    void
    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) override {
        checked_after after{inner};
        inner.reset_stream(connection_id, stream_id, application_error_code);
    }
    void
    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) override {
        checked_after after{inner};
        inner.stop_stream(connection_id, stream_id, application_error_code);
    }
    void
    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) override {
        checked_after after{inner};
        inner.send_datagram(connection_id, data);
    }
    void
    close_connection(std::uint64_t connection_id, std::uint64_t application_error_code, std::string_view reason) override {
        checked_after after{inner};
        inner.close_connection(connection_id, application_error_code, reason);
    }
    void
    close(std::uint64_t application_error_code, std::string_view reason) override {
        checked_after after{inner};
        inner.close(application_error_code, reason);
    }
    [[nodiscard]] stats
    current_stats() const noexcept override {
        checked_after after{inner};
        return inner.current_stats();
    }
    [[nodiscard]] std::optional<qb::duration>
    smoothed_rtt(std::uint64_t connection_id) const noexcept override {
        return inner.smoothed_rtt(connection_id);
    }
    [[nodiscard]] bool
    set_accepting_connections(bool accepting) noexcept override {
        return inner.set_accepting_connections(accepting);
    }
    [[nodiscard]] std::optional<std::uint64_t>
    do_local_streams_left(std::uint64_t connection_id, stream_direction direction, backend_hook) const noexcept override {
        return inner.local_streams_left(connection_id, direction);
    }
    [[nodiscard]] bool
    do_tells_received_stop_sending(backend_hook) const noexcept override {
        return inner.tells_received_stop_sending();
    }
    [[nodiscard]] std::optional<qb::io::endpoint>
    do_peer_endpoint(std::uint64_t connection_id, backend_hook) const noexcept override {
        return inner.peer_endpoint(connection_id);
    }
    [[nodiscard]] std::optional<bool>
    do_started(backend_hook) const noexcept override {
        return inner.started();
    }
};
#endif

} // namespace
#undef QB_IO_NGTCP2_HAS_CALLBACKS_V3
#endif

std::optional<qb::duration>
backend::smoothed_rtt(std::uint64_t) const noexcept {
    return std::nullopt;
}

bool
backend::set_accepting_connections(bool) noexcept {
    return false;
}

std::optional<std::uint64_t>
backend::do_local_streams_left(std::uint64_t, stream_direction, backend_hook) const noexcept {
    return std::nullopt; // this backend does not tell its credit (Huly QB-1284)
}

bool
backend::do_tells_received_stop_sending(backend_hook) const noexcept {
    return false; // this backend tells no received STOP_SENDING (Huly QB-1284)
}

std::optional<qb::io::endpoint>
backend::do_peer_endpoint(std::uint64_t, backend_hook) const noexcept {
    return std::nullopt; // this backend does not tell its peers' addresses (Huly QB-1379)
}

std::optional<bool>
backend::do_started(backend_hook) const noexcept {
    return std::nullopt; // this backend does not tell whether it is started (Huly QB-1389)
}

backend_info
native_backend_info() noexcept {
#ifdef QB_HAS_QUIC
    auto const *info = ngtcp2_version(NGTCP2_VERSION_AGE);
    return {"libngtcp2", info && info->version_str ? std::string_view{info->version_str} : std::string_view{}, ngtcp2_crypto_ossl_init() == 0};
#else
    return {"none", {}, false};
#endif
}

bool
native_backend_ready() noexcept {
    return available() && native_backend_info().crypto_initialized;
}

std::unique_ptr<backend>
make_native_backend() {
#if defined(QB_HAS_QUIC) && defined(QB_IO_QUIC_SERVER_ORACLE)
    return std::make_unique<checked_native_backend>();
#elif defined(QB_HAS_QUIC)
    return std::make_unique<native_backend>();
#else
    throw std::runtime_error(unavailable_reason());
#endif
}

#ifdef QB_IO_QUIC_TEST_HOOKS
namespace {
// The CONNECTION_CLOSE `peer` received -- a server listener: its first connection's -- as {ngtcp2_ccerr_type, code};
// {-1, 0} when it has no connection (Huly QB-1275).
std::pair<int, std::uint64_t>
received_close_of(native_backend &peer) {
    native_backend *conn = &peer;
    if (peer._server_parent)
        conn = peer._server_connections.empty() ? nullptr : peer._server_connections.begin()->second.get();
    if (!conn || !conn->_conn)
        return {-1, 0};
#if defined(NGTCP2_VERSION_NUM) && NGTCP2_VERSION_NUM >= 0x011700
    ngtcp2_ccerr const *received = ngtcp2_conn_get_ccerr2(conn->_conn);
#else
    ngtcp2_ccerr const *received = ngtcp2_conn_get_ccerr(conn->_conn);
#endif
    return {static_cast<int>(received->type), received->error_code};
}
} // namespace

namespace test {
enum class kept_state_family { statistic, deadline, readiness, unowed_write }; // as tests/io/shared/quic_test_doubles.h

namespace {
native_backend &
native(backend &peer) {
    if (auto *checked = dynamic_cast<checked_native_backend *>(&peer))
        return checked->inner;
    auto *found = dynamic_cast<native_backend *>(&peer);
    if (!found)
        throw std::invalid_argument("test peer must use the native QUIC backend");
    return *found;
}
} // namespace

void
reset_stream_write(backend &peer, std::uint64_t stream_id, std::uint64_t application_error_code) {
    native(peer).reset_stream_write_for_test(stream_id, application_error_code);
}

void
fail_next_random_fills(std::size_t count) {
    failing_random_fills = count;
}

bool
retry_secret_ready(backend &server) {
    return native(server).retry_secret_ready_for_test();
}

bool
retry_secret_zeroed(backend &server) {
    return native(server).retry_secret_zeroed_for_test();
}

std::pair<int, std::uint64_t>
received_close(backend &peer) {
    return received_close_of(native(peer));
}

void
take_connection_ids(std::uint64_t count) {
    connection_ids_taken = count;
}

void
answer_alpn_with_noack_for_server(bool on) {
    answer_alpn_with_noack = on;
}

void
fail_next_connection_writes(std::size_t count) {
    failing_connection_writes = count;
}

std::optional<std::pair<std::uint64_t, std::uint64_t>>
queued_stream(backend &peer, std::uint64_t connection_id) {
    return native(peer).queued_stream_for_test(connection_id);
}

std::uint64_t
server_children_visited(backend &server) {
    return native(server).children_visited_for_test();
}

std::optional<std::uint64_t>
write_attempts(backend &peer, std::uint64_t connection_id) {
    return native(peer).write_attempts_for_test(connection_id);
}

std::optional<std::uint64_t>
expiry_reads(backend &server, std::uint64_t connection_id) {
    return native(server).expiry_reads_for_test(connection_id);
}

std::vector<std::string>
connection_ids(backend &server, std::uint64_t connection_id) {
    return native(server).connection_ids_for_test(connection_id);
}

void
give_drain_time(std::optional<std::chrono::steady_clock::time_point> at) {
    drain_time_given = at;
}

std::optional<std::chrono::steady_clock::time_point>
kept_deadline(backend &server, std::uint64_t connection_id) {
    return native(server).kept_deadline_for_test(connection_id);
}

std::optional<std::chrono::steady_clock::time_point>
library_deadline(backend &server, std::uint64_t connection_id) {
    return native(server).library_deadline_for_test(connection_id);
}

bool
list_close_with_deferred_deadline(backend &server, std::uint64_t connection_id) {
    return native(server).list_close_with_deferred_deadline_for_test(connection_id);
}

bool
plant_kept_state_error(backend &server, std::uint64_t connection_id, kept_state_family family, std::uint64_t stream_id) {
    return native(server).plant_kept_state_error_for_test(connection_id, static_cast<int>(family), stream_id);
}

namespace {
std::uint64_t counted_moves       = 0; ///< the element moves of the order step on `counted_event`s
std::uint64_t counted_comparisons = 0; ///< its comparisons of a connection id

// A connection id whose comparisons are counted: the order step compares one to 0 and two to each other.
struct counted_id {
    std::uint64_t value = 0;

    friend bool
    operator!=(counted_id const &id, std::uint64_t other) noexcept {
        ++counted_comparisons;
        return id.value != other;
    }
    friend bool
    operator<(counted_id const &a, counted_id const &b) noexcept {
        ++counted_comparisons;
        return a.value < b.value;
    }
};

// An event as the order step reads one -- its kind, its connection id --, whose moves are counted.
struct counted_event {
    backend_event::kind type = backend_event::kind::connected;
    counted_id          connection_id;

    counted_event(backend_event::kind kind, std::uint64_t id) noexcept
        : type(kind)
        , connection_id{id} {}
    counted_event(counted_event &&other) noexcept
        : type(other.type)
        , connection_id(other.connection_id) {
        ++counted_moves;
    }
    counted_event &
    operator=(counted_event &&other) noexcept {
        type          = other.type;
        connection_id = other.connection_id;
        ++counted_moves;
        return *this;
    }
    counted_event(counted_event const &)            = delete;
    counted_event &operator=(counted_event const &) = delete;
    ~counted_event()                                = default;
};
} // namespace

void
order_drain_list(std::vector<backend_event> &events) {
    native_backend::order_for_test(events);
}

std::pair<std::uint64_t, std::uint64_t>
order_drain_list_cost(std::vector<backend_event> const &events) {
    std::vector<counted_event> counted;
    counted.reserve(events.size());
    for (auto const &event : events)
        counted.emplace_back(event.type, event.connection_id);
    counted_moves       = 0;
    counted_comparisons = 0;
    native_backend::order_for_test(counted);
    return {counted_moves, counted_comparisons};
}
} // namespace test
#endif

#ifdef QB_HAS_QUIC
namespace {
// The reason this side reports for the close its peer sent, as the peer sent it -- told with the code it sent, which a
// read in DRAINING takes from the same record (Huly QB-1275, QB-1284):
// an application close, `application_close`; a TLS alert -- CRYPTO_ERROR, RFC 9001 §4.8; a server sharing no ALPN sends
// no_application_protocol --, `handshake_failed`; any other transport close, `transport_error`. ngtcp2 records a
// received CONNECTION_CLOSE as one of the first two types; its other types are special cases of a transport error.
disconnect_reason
received_close_reason(ngtcp2_conn *conn) noexcept {
    ngtcp2_ccerr const *received = conn_get_ccerr(conn);
    if (received->type == NGTCP2_CCERR_TYPE_APPLICATION)
        return application_close;
    return (received->error_code & ~std::uint64_t{0xff}) == NGTCP2_CRYPTO_ERROR ? handshake_failed : transport_error;
}

// The space of the code a received close carries: the frame it came in (RFC 9000 19.19; Huly QB-1284).
close_code_space
received_close_space(ngtcp2_conn *conn) noexcept {
    return conn_get_ccerr(conn)->type == NGTCP2_CCERR_TYPE_APPLICATION ? close_code_space::peer_application : close_code_space::peer_transport;
}

// How many leading bytes of `bytes` are text: whole UTF-8 characters (RFC 3629), none a control -- C0, DEL, C1 --, a
// character its end cuts left out; npos when they are not text -- a byte no character takes, an overlong form, a
// surrogate, a code point past U+10FFFF, a control.
std::size_t
text_length(std::string_view bytes) noexcept {
    constexpr char32_t least[] = {0, 0, 0x80, 0x800, 0x10000}; // the smallest code point of each length: below, overlong
    auto const *const  octets  = reinterpret_cast<unsigned char const *>(bytes.data());
    std::size_t        at      = 0;
    while (at < bytes.size()) {
        unsigned const    lead   = octets[at];
        std::size_t const length = lead < 0x80 ? 1 : lead < 0xc2 ? 0 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : lead < 0xf5 ? 4 : 0;
        if (length == 0)
            return std::string_view::npos;
        char32_t point = length == 1 ? lead : lead & (0x7fu >> length);
        for (std::size_t k = 1; k < length; ++k) {
            if (at + k == bytes.size())
                return at; // its last character cut
            unsigned const next = octets[at + k];
            if ((next & 0xc0u) != 0x80u)
                return std::string_view::npos;
            point = (point << 6) | (next & 0x3fu);
        }
        if (point < least[length] || (point >= 0xd800 && point <= 0xdfff) || point > 0x10ffff || point < 0x20
            || (point >= 0x7f && point < 0xa0))
            return std::string_view::npos;
        at += length;
    }
    return at;
}

// The reason phrase the peer sent when it is text (RFC 9000 §19.19: UTF-8) -- what a log line or a JSON encoder takes
// as it is --, else the constant: none sent, or bytes that are not text. Bounded by ngtcp2, which keeps 1024 bytes of a
// longer one (its 1.26.0 header): a character that bound cuts is left out. A view of the record: copied by the event.
std::string_view
received_close_phrase(ngtcp2_conn *conn) noexcept {
    ngtcp2_ccerr const    *received = conn_get_ccerr(conn);
    std::string_view const sent{reinterpret_cast<char const *>(received->reason), received->reason ? received->reasonlen : 0};
    std::size_t const      text = text_length(sent);
    return text == 0 || text == std::string_view::npos ? std::string_view{"QUIC connection close received"} : sent.substr(0, text);
}
} // namespace
#endif

} // namespace qb::io::quic
