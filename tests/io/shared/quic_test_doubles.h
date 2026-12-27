/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file shared/quic_test_doubles.h
 * @brief In-memory QUIC backend mock + endpoint/session harnesses for the qb-io QUIC suite.
 *
 * The qb async QUIC stack is layered: `qb::io::async::quic::endpoint` (and the `connector` /
 * `server` facades built on it) own the I/O lifecycle and event dispatch, while a swappable
 * `qb::io::quic::backend` (production: libngtcp2) does the wire work. Every behaviour of the
 * facade layer — settings plumbing, stream/datagram delegation, event fan-out, session
 * registration/teardown — can therefore be exercised *without a real QUIC stack* by injecting a
 * mock backend. `FakeQuicBackend` is that mock: it implements the full `backend` vtable, records
 * the arguments of each call, counts invocations per method, and lets a test hand-feed
 * `backend_event`s / `packet`s back up into the facade via `queued_events` / `queued_packets`.
 * Because it is a pure double (no native types), it compiles and runs whether or not
 * `QB_HAS_QUIC` is defined — this is what makes the `unit/quic` tier hermetic.
 *
 * The harness classes are the minimal `Derived` types the CRTP facades expect:
 *   - `CallbackQuicClient`  — a `connector<…, void>` that tallies every event callback and
 *                             records the last close/stream metadata (used as the universal
 *                             event-dispatch probe).
 *   - `CallbackQuicServer`  — a `server<…, DummyQuicStreamSession>` counterpart that additionally
 *                             counts spawned stream sessions and accumulates acked bytes.
 *   - `SessionQuicClient`   — a `connector<…, DummyQuicStreamSession>` that inherits the facade
 *                             verbatim, used to exercise the local-stream-session helpers.
 *   - `DummyQuicStreamSession` — a do-nothing `use<>::quic::session` (a StreamSession placeholder).
 *   - `EchoQuicStreamSession` / `EchoQuicProtocol` / `EchoQuicServer` — a 4-byte framed echo:
 *     the protocol slices fixed 4-byte messages off the inbound pipe, records them, and publishes
 *     "ack!" back, so a test can prove the full remote-stream-data → session → response → flush
 *     round-trip through the facade.
 *
 * One field per quantity (carried here as the single source of truth): the original `CallbackQuicClient`
 * multiplexed two unrelated quantities through one `last_error_code` member — the acked byte
 * count from `stream_data_acked` *and* the close error code from `connection_closed`. That made
 * an ack silently clobber a previously-recorded close code (and vice-versa), so an assertion on
 * one was only valid until the other event arrived. They are split into two dedicated fields:
 * `last_acked_bytes` (written only by `stream_data_acked`) and `last_close_error_code` (written
 * only by `connection_closed`). Consumers must assert against the field that matches the event
 * they are probing.
 *
 * The native-only helpers (`quic_payload`, `deliver_quic_packets`) drive two real backends
 * against each other for the `system/quic/quic-handshake` live tests and are compiled only under
 * `QB_HAS_QUIC`; the mock doubles above never touch them.
 *
 * Hoisted verbatim (modulo that split) from the former `test-quic.cpp` anonymous namespace so
 * the `unit/quic` and `system/quic` split targets share a single source of truth.
 */

#ifndef QB_IO_TESTS_SHARED_QUIC_TEST_DOUBLES_H
#define QB_IO_TESTS_SHARED_QUIC_TEST_DOUBLES_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>

#ifdef QB_HAS_QUIC
// The native backend's test hooks: defined in qb-io's hooks variant (qb-io-quic-test-hooks), which the two suites that
// call them link instead of qb-io; qb-io holds none -- a suite that calls one and links qb-io does not link (Huly QB-1284).
namespace qb::io::quic::test {
void reset_stream_write(backend &peer, std::uint64_t stream_id, std::uint64_t application_error_code);
// The next `count` CSPRNG fills of the native backend fail as a failing RAND_bytes does.
void fail_next_random_fills(std::size_t count);
// A native server listener's Retry secret: generated and usable / every byte zero.
bool retry_secret_ready(backend &server);
bool retry_secret_zeroed(backend &server);
// The CONNECTION_CLOSE `peer` received -- a server listener: its first connection's -- as {ngtcp2_ccerr_type, error
// code}: type 0 is a transport close, 1 an application one; {-1, 0} when it has no connection (Huly QB-1275).
std::pair<int, std::uint64_t> received_close(backend &peer);
// A native server answers an ALPN offer it shares nothing with by NOACK, letting the handshake complete without one.
void answer_alpn_with_noack_for_server(bool on);
// The connection ids a native connection made from now on lets its peer give it at once (its active_connection_id_limit, RFC 9000
// section 18.2); 0: the library's own, 2 (Huly QB-1284).
void take_connection_ids(std::uint64_t count);
// The next `count` writes of a native connection fail as ngtcp2's NGTCP2_ERR_NOMEM (Huly QB-1283).
void fail_next_connection_writes(std::size_t count);
// The stream chunks `peer` holds queued as {frames, bytes} -- a listener: its child `connection_id`, whatever its state;
// no value when it holds no such child (Huly QB-1284).
std::optional<std::pair<std::uint64_t, std::uint64_t>> queued_stream(backend &peer, std::uint64_t connection_id);
// The step a native server's drain puts its list in order with, run on `events` (Huly QB-1284).
void order_drain_list(std::vector<backend_event> &events);
// The same step run on a copy of `events` that counts what it does: {element moves, comparisons of a connection id}.
std::pair<std::uint64_t, std::uint64_t> order_drain_list_cost(std::vector<backend_event> const &events);
// The children the native listener `server` visited in its walks, every walk, since it started: its own count.
std::uint64_t server_children_visited(backend &server);
// The write attempts a native connection was given since it started -- a server's connection named by its id, a client's
// own; no value when the server holds no such connection.
std::optional<std::uint64_t> write_attempts(backend &peer, std::uint64_t connection_id);

/// Deadline samples taken for the listener, excluding the independent checks of its heaps.
std::optional<std::uint64_t> expiry_reads(backend &server, std::uint64_t connection_id);
// The connection ids a peer may send to the native server's connection `connection_id` with: those its library takes, each
// announced to the peer or about to be, routed by the listener or not; none when it holds no such connection (Huly QB-1284).
std::vector<std::string> connection_ids(backend &server, std::uint64_t connection_id);
// The time a native server's drain reads instead of the clock's -- no value: the clock again. It is compared with the
// connections' kept deadlines only, never given to ngtcp2.
void give_drain_time(std::optional<std::chrono::steady_clock::time_point> at);
// The deadline a native server keeps for its connection `connection_id` (the library's reading after the connection's
// last call); no value when it holds no such connection or keeps it in no heap (its close listed).
std::optional<std::chrono::steady_clock::time_point> kept_deadline(backend &server, std::uint64_t connection_id);
// One wrong kept datum, planted in a native server's connection for its oracle to find at the listener's next call (a
// drain for the last family): its part of the statistics, its kept deadline, its readiness, or a reset of `stream_id`
// the library holds for it with nothing owing its write attempt. False when the server holds no such connection.
enum class kept_state_family { statistic, deadline, readiness, unowed_write };
bool plant_kept_state_error(backend &server, std::uint64_t connection_id, kept_state_family family, std::uint64_t stream_id = 0);
} // namespace qb::io::quic::test
#endif

namespace qb::io::test {

// ---------------------------------------------------------------------------
// Mock `qb::io::quic::backend`: full vtable, per-method call counters + last-arg
// capture, plus `queued_events` / `queued_packets` so a test can feed the facade.
// Pure double — no native QUIC types, compiles with or without QB_HAS_QUIC.
// ---------------------------------------------------------------------------
class FakeQuicBackend final : public qb::io::quic::backend {
public:
    qb::io::quic::settings   last_settings{};
    qb::io::quic::stats      stats{};
    std::vector<std::string> last_alpn;
    qb::io::endpoint         last_local;
    qb::io::endpoint         last_remote;
    qb::io::quic::tls_config last_tls;
    int                      configure_calls             = 0;
    int                      start_server_calls          = 0;
    int                      start_client_calls          = 0;
    int                      open_bidi_calls             = 0;
    int                      open_uni_calls              = 0;
    int                      close_calls                 = 0;
    int                      close_connection_calls      = 0;
    std::uint64_t            closed_connection_id        = 0;
    std::uint64_t            last_open_connection_id     = 0;
    int                      send_stream_data_calls      = 0;
    std::uint64_t            sent_connection_id          = 0;
    std::uint64_t            sent_stream_id              = 0;
    std::size_t              sent_stream_bytes           = 0;
    bool                     sent_stream_fin             = false;
    int                      fin_calls                   = 0; ///< sends that finished a stream
    int                      extend_stream_credit_calls  = 0;
    std::uint64_t            extended_connection_id      = 0;
    std::uint64_t            extended_stream_id          = 0;
    std::uint64_t            extended_bytes              = 0;
    int                      send_datagram_calls         = 0;
    std::uint64_t            sent_datagram_connection_id = 0;
    std::size_t              sent_datagram_bytes         = 0;
    int                      reset_stream_calls          = 0;
    int                      stop_stream_calls           = 0;
    std::uint64_t            reset_connection_id         = 0;
    std::uint64_t            stop_connection_id          = 0;
    std::uint64_t            reset_stream_id             = 0;
    std::uint64_t            reset_stream_code           = 0;
    std::uint64_t            stop_stream_id              = 0;
    std::uint64_t            stop_stream_code            = 0;
    std::uint64_t            close_code                  = 0;
    std::string              close_reason;
    bool                     close_on_send_stream_data    = false;
    bool                     close_on_next_packet_drain   = false;
    bool                     throw_on_next_packet_drain   = false;
    int                      packet_drain_throws          = 0;     ///< the next N packet drains throw
    bool                     throw_on_next_event_drain    = false; ///< drain_events() throws, once
    int                      event_drain_throws           = 0;     ///< the next N drain_events() throw
    bool                     throw_on_close               = false; ///< close() throws, once
    bool                     throw_after_close            = false; ///< close() queues what it queues, then throws, once
    bool                     throw_after_close_connection = false; ///< close_connection() queues what it queues, then throws, once
    bool                     ack_on_send_stream_data      = false; ///< a send queues its stream's ack
    bool                     close_stream_on_send         = false; ///< a send queues its stream's close
    bool                     throw_on_fin_send            = false; ///< the next send that finishes a stream throws
    bool                     reset_reports_close          = true;  ///< false: a reset reports no close (a backend's choice)
    bool                     close_like_native            = false; ///< close() queues a CONNECTION_CLOSE and its close event
    bool                     throw_on_data_send           = false; ///< the next send that carries bytes throws
    bool                     throw_on_next_reset          = false; ///< the next reset throws, once counted
    bool                     throw_on_next_credit         = false; ///< the next credit throws, once counted
    std::function<void()>    stop_step;                            ///< run once inside the next stop
    std::function<void()>    credit_step;                          ///< run once inside the next credit, once counted
    std::string              call_log;                             ///< 'r' a reset, 's' a stop, 'c' a credit, in the order made
    int                      drain_packets_calls               = 0;
    int                      packet_drains_at_close            = -1;    ///< drain_packets_calls when close() was last called
    int                      packet_drains_at_close_connection = -1;    ///< the same of close_connection()
    bool                     server_role                       = false; ///< start_server() was called last
    int                      timeout_calls                     = 0;
    std::vector<std::chrono::steady_clock::time_point> timeout_call_times; ///< the instant of each on_timeout() call
    std::chrono::steady_clock::time_point              next_timeout_at = std::chrono::steady_clock::time_point::max(); ///< next_timeout()
    bool                                     next_timeout_throws       = false; ///< next_timeout() throws while set: its deadline unreadable
    bool                                     probe_on_timeout          = false; ///< each on_timeout() queues a packet, as a PTO does
    bool                                     throw_on_timeout          = false; ///< the next on_timeout() throws, once counted
    int                                      timeout_throws            = 0;     ///< the next N on_timeout() throw, each counted
    bool                                     close_then_throw_on_call  = false; ///< the next connection call queues its close, then throws
    std::function<void()>                    datagram_step;                     ///< run once inside the next on_udp_datagram() (may throw)
    int                                      udp_datagrams           = 0;       ///< datagrams the endpoint read and handed over
    std::size_t                              last_udp_datagram_bytes = 0;       ///< the size of the last one
    bool                                     throw_on_start          = false;   ///< the next start_client()/start_server() throws, once
    bool                                     fail_next_start_flush   = false; ///< the next start_client() queues a datagram the system refuses
    bool                                     throw_on_configure      = false; ///< the next configure() throws, once
    std::vector<qb::io::quic::backend_event> queued_events;
    std::vector<qb::io::quic::packet>        queued_packets;
    std::vector<std::uint64_t>               peers = with_room(); ///< the connections it holds: told `connected`, or put here by a case
    std::vector<std::uint64_t> peers_end           = with_room(); ///< those whose close was handed over: held until the next drain of events

    void
    configure(qb::io::quic::settings const &config) override {
        ++configure_calls;
        if (std::exchange(throw_on_configure, false))
            throw std::runtime_error("configure boom");
        last_settings = config;
    }

    void
    start_server(qb::io::endpoint const &local, std::vector<std::string> const &alpn_protocols, qb::io::quic::tls_config const &tls) override {
        ++start_server_calls;
        if (std::exchange(throw_on_start, false))
            throw std::runtime_error("start boom");
        start_returned = true;
        server_role    = true;
        peers.clear();
        peers_end.clear();
        last_local               = local;
        last_alpn                = alpn_protocols;
        last_tls                 = tls;
        stats.active_connections = 0;
    }

    void
    start_client(qb::io::endpoint const &local, qb::io::endpoint const &remote, std::vector<std::string> const &alpn_protocols,
                 qb::io::quic::tls_config const &tls) override {
        ++start_client_calls;
        if (std::exchange(throw_on_start, false))
            throw std::runtime_error("start boom");
        start_returned = true;
        server_role    = false;
        peers.clear();
        peers_end.clear();
        last_local               = local;
        last_alpn                = alpn_protocols;
        last_tls                 = tls;
        last_remote              = remote;
        stats.active_connections = 1;
        if (std::exchange(fail_next_start_flush, false)) {
            qb::io::quic::packet oversized; // what the start's own flush writes: a datagram the system refuses
            oversized.remote = remote;
            oversized.local  = local;
            oversized.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
            queued_packets.push_back(std::move(oversized));
        }
    }

    void
    on_udp_datagram(qb::io::quic::packet_view datagram) override {
        ++udp_datagrams;
        last_udp_datagram_bytes = datagram.payload.size();
        if (datagram_step)
            std::exchange(datagram_step, nullptr)(); // a test's own step: what the backend did with it, or how it failed
    }
    void
    on_timeout(std::chrono::steady_clock::time_point) override {
        ++timeout_calls;
        timeout_call_times.push_back(std::chrono::steady_clock::now());
        if (std::exchange(throw_on_timeout, false))
            throw std::runtime_error("timeout boom"); // the backend's own failure: an allocation building its probe
        if (timeout_throws > 0) {
            --timeout_throws;
            throw std::runtime_error("timeout boom"); // one that lasts: an allocation building a close's event
        }
        if (probe_on_timeout) {
            qb::io::quic::packet probe;
            probe.remote = last_remote;
            probe.local  = last_local;
            probe.payload.assign(32, std::byte{'p'});
            queued_packets.push_back(std::move(probe));
        }
    }

    std::chrono::steady_clock::time_point
    next_timeout() const override {
        if (next_timeout_throws)
            throw std::runtime_error("next_timeout boom"); // an allocation the backend's deadline needs, say
        return next_timeout_at;
    }

    bool
    wants_write() const noexcept override {
        return !queued_packets.empty();
    }

    std::vector<qb::io::quic::packet>
    drain_packets() override {
        ++drain_packets_calls;
        if (throw_on_next_packet_drain || packet_drain_throws > 0) {
            if (packet_drain_throws > 0)
                --packet_drain_throws;
            else
                throw_on_next_packet_drain = false;
            throw std::runtime_error("packet drain boom");
        }
        if (close_on_next_packet_drain) {
            close_on_next_packet_drain = false;
            queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 78, "closed while draining packets", {}});
        }
        auto out = std::move(queued_packets);
        queued_packets.clear();
        return out;
    }

    std::vector<qb::io::quic::backend_event>
    drain_events() override {
        if (throw_on_next_event_drain || event_drain_throws > 0) {
            if (event_drain_throws > 0)
                --event_drain_throws;
            else
                throw_on_next_event_drain = false;
            throw std::runtime_error("event drain boom");
        }
        auto out = std::move(queued_events);
        queued_events.clear();
        for (const auto ended : peers_end) // as the native listener: gone at the drain after its close's
            peers.erase(std::remove(peers.begin(), peers.end(), ended), peers.end());
        peers_end.clear();
        for (auto const &event : out) {
            if (event.type == qb::io::quic::backend_event::kind::connected)
                peers.push_back(event.connection_id);
            else if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                peers_end.push_back(event.connection_id);
        }
        return out;
    }

    /// Room for the peers of a case, taken as the backend is made: a drain under an allocation sweep asks for no memory of its own.
    [[nodiscard]] static std::vector<std::uint64_t>
    with_room() {
        std::vector<std::uint64_t> room;
        room.reserve(256);
        return room;
    }

    /// Whether it holds the connection an open names, by the native backend's rule: a client's own, which 0 names too, or a peer
    /// of a server, whose sole one 0 names.
    [[nodiscard]] bool
    holds(std::uint64_t connection_id) const noexcept {
        if (connection_id == 0)
            return !server_role || peers.size() == 1;
        return std::find(peers.begin(), peers.end(), connection_id) != peers.end();
    }

    std::uint64_t
    open_stream(qb::io::quic::stream_direction direction) override {
        return open_stream(0, direction);
    }

    std::uint64_t
    open_stream(std::uint64_t connection_id, qb::io::quic::stream_direction direction) override {
        if (!holds(connection_id))
            throw std::runtime_error("the fake backend holds no such connection");
        last_open_connection_id = connection_id;
        if (direction == qb::io::quic::stream_direction::bidirectional)
            ++open_bidi_calls;
        else
            ++open_uni_calls;
        ++stats.active_streams;
        // A unidirectional stream's id says which side opened it (RFC 9000 2.1: 2 a client's, 3 a server's): the
        // facades read it to know which half is theirs. A bidirectional one has both halves on either side: always 0
        // here.
        if (direction == qb::io::quic::stream_direction::bidirectional)
            return 0;
        return server_role ? 3 : 2;
    }

    /// The native queue limit's close whose packet could not be built -- the connection closed, its close queued, then
    /// the failure goes on --, at the next call that addresses a connection (`close_then_throw_on_call`), once.
    void
    close_then_throw_if_asked() {
        if (std::exchange(close_then_throw_on_call, false)) {
            queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "queue limit", {}});
            throw std::runtime_error("close boom");
        }
    }

    void
    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) override {
        if (fin && std::exchange(throw_on_fin_send, false))
            throw std::runtime_error("the transport refused the FIN");
        if (!data.empty() && std::exchange(throw_on_data_send, false))
            throw std::runtime_error("the transport refused the bytes");
        close_then_throw_if_asked();
        ++send_stream_data_calls;
        sent_connection_id = connection_id;
        sent_stream_id     = stream_id;
        sent_stream_bytes += data.size();
        sent_stream_fin = fin;
        fin_calls += fin ? 1 : 0;
        if (close_on_send_stream_data) {
            queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 77, "closed while sending stream data", {}});
        }
        if (ack_on_send_stream_data)
            queued_events.push_back({qb::io::quic::backend_event::kind::stream_data_acked, connection_id, stream_id, data.size(), {}, {}});
        if (close_stream_on_send)
            queued_events.push_back(
                {qb::io::quic::backend_event::kind::stream_closed,
                 connection_id,
                 stream_id,
                 0,
                 {},
                 {},
                 qb::io::quic::disconnect_reason::none,
                 qb::io::quic::stream_close_reason::finished});
    }

    void
    extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) override {
        close_then_throw_if_asked();
        ++extend_stream_credit_calls;
        call_log += 'c';
        if (std::exchange(throw_on_next_credit, false))
            throw std::runtime_error("the fake backend refused the credit");
        extended_connection_id = connection_id;
        extended_stream_id     = stream_id;
        extended_bytes += bytes;
        if (credit_step)
            std::exchange(credit_step, nullptr)(); // a test's own step, inside the credit: what the backend queued under it
    }

    void
    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) override {
        close_then_throw_if_asked();
        ++send_datagram_calls;
        sent_datagram_connection_id = connection_id;
        sent_datagram_bytes += data.size();
    }

    // A reset and a stop report their stream closed on the connection they name, as the native backend does
    // (quic.cpp, queue_stream_close_event: the connection's own id).
    void
    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) override {
        close_then_throw_if_asked();
        ++reset_stream_calls;
        call_log += 'r';
        reset_connection_id = connection_id;
        reset_stream_id     = stream_id;
        reset_stream_code   = application_error_code;
        if (std::exchange(throw_on_next_reset, false))
            throw std::runtime_error("the fake backend refused the reset");
        if (!reset_reports_close) // a backend that reports no close for a reset (qb's native one reports one for each)
            return;
        queued_events.push_back(
            {qb::io::quic::backend_event::kind::stream_closed,
             connection_id,
             stream_id,
             application_error_code,
             "stream reset",
             {},
             qb::io::quic::disconnect_reason::none,
             qb::io::quic::stream_close_reason::reset});
    }

    void
    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t application_error_code) override {
        close_then_throw_if_asked();
        ++stop_stream_calls;
        call_log += 's';
        if (stop_step)
            std::exchange(stop_step, nullptr)(); // a test's own step, inside the stop -- before the packet drain after it
        stop_connection_id = connection_id;
        stop_stream_id     = stream_id;
        stop_stream_code   = application_error_code;
        queued_events.push_back(
            {qb::io::quic::backend_event::kind::stream_closed,
             connection_id,
             stream_id,
             application_error_code,
             "stream stopped",
             {},
             qb::io::quic::disconnect_reason::none,
             qb::io::quic::stream_close_reason::stop_sending,
             true}); // our read stopped: our sending half goes on (one half)
    }

    void
    close(std::uint64_t application_error_code, std::string_view reason) override {
        ++close_calls;
        packet_drains_at_close = drain_packets_calls;
        if (throw_on_close) {
            throw_on_close = false;
            throw std::runtime_error("backend close boom");
        }
        close_code = application_error_code;
        close_reason.assign(reason);
        stats.active_connections = 0;
        stats.active_streams     = 0;
        if (close_like_native) {
            // What the native backend's close() does: a CONNECTION_CLOSE for the peer, then the connection's close
            // event.
            qb::io::quic::packet close_packet;
            close_packet.remote = last_remote;
            close_packet.local  = last_local;
            close_packet.payload.assign(32, std::byte{'c'});
            queued_packets.push_back(std::move(close_packet));
            queued_events.push_back(
                {qb::io::quic::backend_event::kind::connection_closed,
                 0,
                 0,
                 application_error_code,
                 std::string(reason),
                 {},
                 qb::io::quic::disconnect_reason::application_close});
        }
        if (std::exchange(throw_after_close, false))
            throw std::runtime_error("backend close boom"); // a server's loop over its connections failing part-way
    }

    void
    close_connection(std::uint64_t connection_id, std::uint64_t application_error_code, std::string_view reason) override {
        ++close_connection_calls;
        packet_drains_at_close_connection = drain_packets_calls;
        closed_connection_id              = connection_id;
        close_code                        = application_error_code;
        close_reason.assign(reason);
        stats.active_connections = 0;
        stats.active_streams     = 0;
        if (close_like_native) // the native backend's close_connection(): the connection's close event
            queued_events.push_back(
                {qb::io::quic::backend_event::kind::connection_closed,
                 connection_id,
                 0,
                 application_error_code,
                 std::string(reason),
                 {},
                 qb::io::quic::disconnect_reason::application_close});
        if (std::exchange(throw_after_close_connection, false))
            throw std::runtime_error("backend close_connection boom"); // the native one queues its close, then lets its failure go on
    }

    qb::io::quic::stats
    current_stats() const noexcept override {
        return stats;
    }

    std::optional<std::uint64_t>           streams_left_answer       = 0;     ///< what local_streams_left() answers
    bool                                   tells_stop_sending_answer = true;  ///< what tells_received_stop_sending() answers
    bool                                   keeps_default_credit      = false; ///< answers as a backend that keeps the base's
    mutable int                            streams_left_calls        = 0;
    mutable std::uint64_t                  streams_left_connection   = 0;
    mutable qb::io::quic::stream_direction streams_left_direction    = qb::io::quic::stream_direction::bidirectional;

    [[nodiscard]] bool
    do_tells_received_stop_sending(qb::io::quic::backend_hook) const noexcept override {
        return tells_stop_sending_answer;
    }

    std::optional<std::uint64_t>
    do_local_streams_left(std::uint64_t connection_id, qb::io::quic::stream_direction direction,
                          qb::io::quic::backend_hook hook) const noexcept override {
        ++streams_left_calls;
        streams_left_connection = connection_id;
        streams_left_direction  = direction;
        if (keeps_default_credit)
            return backend::do_local_streams_left(connection_id, direction, hook); // the base class's own answer
        return streams_left_answer;
    }

    std::optional<qb::io::endpoint> peer_answer; ///< what peer_endpoint() answers; none: the base class's own answer
    mutable int                     peer_calls      = 0;
    mutable std::uint64_t           peer_connection = 0;

    std::optional<qb::io::endpoint>
    do_peer_endpoint(std::uint64_t connection_id, qb::io::quic::backend_hook hook) const noexcept override {
        ++peer_calls;
        peer_connection = connection_id;
        return peer_answer ? peer_answer : backend::do_peer_endpoint(connection_id, hook);
    }

    bool        start_returned        = false; ///< a start returned, whoever made it: what started() answers
    bool        keeps_default_started = false; ///< answers as a backend that keeps the base's: it does not tell
    mutable int started_calls         = 0;

    std::optional<bool>
    do_started(qb::io::quic::backend_hook hook) const noexcept override {
        ++started_calls;
        return keeps_default_started ? backend::do_started(hook) : start_returned;
    }
};

// ---------------------------------------------------------------------------
// `connector<…, void>` probe: tallies every event callback and records the last
// close / stream metadata. The universal event-dispatch double.
//
// Ack-byte count and close error code are SEPARATE members
// (`last_acked_bytes` vs `last_close_error_code`) — never one multiplexed field.
// ---------------------------------------------------------------------------
class CallbackQuicClient : public qb::io::async::quic::connector<CallbackQuicClient> {
public:
    int                               connected      = 0;
    int                               closed         = 0;
    int                               stream_started = 0;
    int                               stream_data    = 0;
    int                               stream_acked   = 0;
    int                               stream_closed  = 0;
    int                               datagrams      = 0;
    std::string                       received;
    std::string                       datagram_received;
    qb::io::quic::stream_close_reason last_stream_close_reason = qb::io::quic::stream_close_reason::none;
    qb::io::quic::disconnect_reason   last_close_reason        = qb::io::quic::disconnect_reason::none;
    std::uint64_t                     last_acked_bytes         = 0; // written only by stream_data_acked
    std::uint64_t                     last_close_error_code    = 0; // written only by connection_closed
    std::string                       last_reason_phrase;
    qb::io::quic::stream_direction    last_stream_direction = qb::io::quic::stream_direction::bidirectional;
    qb::io::quic::stream_origin       last_stream_origin    = qb::io::quic::stream_origin::local;

    CallbackQuicClient() = default;

    explicit CallbackQuicClient(std::unique_ptr<qb::io::quic::backend> backend)
        : connector(std::move(backend)) {}

    void
    on(qb::io::async::quic::event::connected const &) {
        ++connected;
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        ++closed;
        last_close_reason     = ev.reason;
        last_close_error_code = ev.error_code;
        last_reason_phrase    = ev.reason_phrase;
    }
    void
    on(qb::io::async::quic::event::stream_started const &ev) {
        ++stream_started;
        last_stream_direction = ev.direction;
        last_stream_origin    = ev.origin;
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        ++stream_data;
        received.append(ev.payload.data(), ev.payload.size());
    }
    void
    on(qb::io::async::quic::event::stream_data_acked const &ev) {
        ++stream_acked;
        last_acked_bytes = ev.bytes;
    }
    void
    on(qb::io::async::quic::event::stream_closed const &ev) {
        ++stream_closed;
        last_stream_close_reason = ev.reason;
    }
    void
    on(qb::io::async::quic::event::datagram const &ev) {
        ++datagrams;
        datagram_received.append(ev.payload.data(), ev.payload.size());
    }
};

// ---------------------------------------------------------------------------
// A do-nothing `use<>::quic::session` — the StreamSession placeholder for the
// connector/server harnesses that need a session type but no behaviour.
// ---------------------------------------------------------------------------
class DummyQuicStreamSession : public qb::io::use<DummyQuicStreamSession>::quic::session {
public:
    using Base = qb::io::use<DummyQuicStreamSession>::quic::session;
    using Base::Base;
};

// ---------------------------------------------------------------------------
// `server<…, DummyQuicStreamSession>` probe: like CallbackQuicClient but for the
// server role — also counts spawned stream sessions and accumulates acked bytes.
// ---------------------------------------------------------------------------
class CallbackQuicServer : public qb::io::async::quic::server<CallbackQuicServer, DummyQuicStreamSession> {
public:
    int                             connected       = 0;
    int                             closed          = 0;
    int                             stream_started  = 0;
    int                             stream_sessions = 0;
    std::uint64_t                   acked_bytes     = 0;
    std::string                     received;
    std::string                     datagram_received;
    qb::io::quic::disconnect_reason last_close_reason     = qb::io::quic::disconnect_reason::none;
    qb::io::quic::stream_direction  last_stream_direction = qb::io::quic::stream_direction::bidirectional;
    qb::io::quic::stream_origin     last_stream_origin    = qb::io::quic::stream_origin::local;

    CallbackQuicServer() = default;

    explicit CallbackQuicServer(std::unique_ptr<qb::io::quic::backend> backend)
        : server(std::move(backend)) {}

    void
    on(qb::io::async::quic::event::connected const &) {
        ++connected;
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        ++closed;
        last_close_reason = ev.reason;
    }
    void
    on(qb::io::async::quic::event::stream_started const &ev) {
        ++stream_started;
        last_stream_direction = ev.direction;
        last_stream_origin    = ev.origin;
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        received.append(ev.payload.data(), ev.payload.size());
    }
    void
    on(qb::io::async::quic::event::stream_data_acked const &ev) {
        acked_bytes += ev.bytes;
    }
    void
    on(qb::io::async::quic::event::datagram const &ev) {
        datagram_received.append(ev.payload.data(), ev.payload.size());
    }
    void
    on(DummyQuicStreamSession &) {
        ++stream_sessions;
    }
};

// ---------------------------------------------------------------------------
// `connector<…, DummyQuicStreamSession>` that inherits the facade verbatim —
// exercises the local-stream-session helpers (open/flush/finish) on the client.
// ---------------------------------------------------------------------------
class SessionQuicClient : public qb::io::async::quic::connector<SessionQuicClient, DummyQuicStreamSession> {
public:
    using connector::connector;
};

// ---------------------------------------------------------------------------
// 4-byte framed echo session + protocol + server. The protocol slices fixed
// 4-byte messages off the inbound pipe, records each, and publishes "ack!" back.
// Together they prove the remote-data → session → response → flush round-trip.
// ---------------------------------------------------------------------------
class EchoQuicStreamSession : public qb::io::use<EchoQuicStreamSession>::quic::session {
public:
    using Base = qb::io::use<EchoQuicStreamSession>::quic::session;
    using Base::Base;

    int         messages = 0;
    std::string received;
};

class EchoQuicProtocol : public qb::io::async::AProtocol<EchoQuicStreamSession> {
public:
    explicit EchoQuicProtocol(EchoQuicStreamSession &session) noexcept
        : AProtocol(session) {}

    std::size_t
    getMessageSize() noexcept final {
        return _io.pendingRead() >= 4 ? 4 : 0;
    }

    void
    onMessage(std::size_t size) noexcept final {
        _io.received.append(_io.in().begin(), size);
        ++_io.messages;
        _io.publish("ack!", std::size_t{4});
    }

    void
    reset() noexcept final {}
};

class EchoQuicServer : public qb::io::async::quic::server<EchoQuicServer, EchoQuicStreamSession> {
public:
    using server::server;

    int sessions           = 0;
    int stream_data_events = 0;

    void
    on(EchoQuicStreamSession &session) {
        ++sessions;
        session.switch_protocol<EchoQuicProtocol>(session);
    }
    void
    on(qb::io::async::quic::event::stream_data const &) {
        ++stream_data_events;
    }
};

#ifdef QB_HAS_QUIC
// ---------------------------------------------------------------------------
// Native-only helpers for the live `system/quic/quic-handshake` tests: a small
// fixed payload and a pump that delivers one backend's queued packets to another
// (used to drive two real libngtcp2 backends against each other in-process).
// ---------------------------------------------------------------------------
inline std::array<std::byte, 4>
quic_payload() {
    return {std::byte{'q'}, std::byte{'u'}, std::byte{'i'}, std::byte{'c'}};
}

/// How long the host held a thread off its processor, as that thread sees it: the time between two looks at the clock, where it is more
/// than `step`, the most a turn of its loop takes on an idle host. A round its idle timeout ended is played again only when the thread
/// was held for half that timeout or more: the round itself takes a few milliseconds of it, and one lost without a stop is the code's.
class stop_witness {
    std::chrono::steady_clock::time_point _last = std::chrono::steady_clock::now();
    std::chrono::steady_clock::duration   _held{};
    std::chrono::milliseconds             _step;

public:
    explicit stop_witness(std::chrono::milliseconds step = std::chrono::milliseconds(1))
        : _step(step) {}

    void
    look() noexcept {
        const auto now = std::chrono::steady_clock::now();
        if (now - _last > _step)
            _held += now - _last;
        _last = now;
    }

    /// After a sleep the loop asked for, which ended at `due` or later: what passed since `due` alone counts.
    void
    slept_until(std::chrono::steady_clock::time_point due) noexcept {
        _last = std::max(_last, due);
        look();
    }

    /// Read on the thread, where the round was lost: what passed since the last look counts too, a stop there being the round's last.
    [[nodiscard]] std::chrono::steady_clock::duration
    held() noexcept {
        look();
        return _held;
    }
};

inline void
deliver_quic_packets(qb::io::quic::backend &from, qb::io::quic::backend &to) {
    for (auto &packet : from.drain_packets()) { // the receiver's remote address is the sender's own
        qb::io::quic::packet_view view{packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}};
        to.on_udp_datagram(view);
    }
}

// The native backend behind counters: the endpoint's writer attempts (`drain_packets` calls), the packets they gave it,
// and its timer's calls (`on_timeout`, made by the endpoint's timer alone). Every virtual of the backend is forwarded: an
// endpoint over it runs as over the native backend.
class CountingNativeBackend final : public qb::io::quic::backend {
    std::unique_ptr<qb::io::quic::backend> _native = qb::io::quic::make_native_backend();

public:
    std::size_t   writer_attempts = 0;
    std::uint64_t packets_out     = 0;
    std::uint64_t timer_calls     = 0;
    bool          tells_started   = true; ///< false: answers as a backend that keeps the base's `do_started()`
    // Told after each drain: its packets, and whether it is the first drain after a timer call (the timer's own).
    std::function<void(std::vector<qb::io::quic::packet> const &, bool)> after_drain;

    qb::io::quic::backend &
    native() noexcept {
        return *_native;
    }

private:
    bool _timer_called = false;

public:
    void
    configure(qb::io::quic::settings const &config) override {
        _native->configure(config);
    }
    void
    start_server(qb::io::endpoint const &local, std::vector<std::string> const &alpn, qb::io::quic::tls_config const &tls) override {
        _native->start_server(local, alpn, tls);
    }
    void
    start_client(qb::io::endpoint const &local, qb::io::endpoint const &remote, std::vector<std::string> const &alpn,
                 qb::io::quic::tls_config const &tls) override {
        _native->start_client(local, remote, alpn, tls);
    }
    void
    on_udp_datagram(qb::io::quic::packet_view datagram) override {
        _native->on_udp_datagram(datagram);
    }
    void
    on_timeout(std::chrono::steady_clock::time_point now) override {
        ++timer_calls;
        _timer_called = true;
        _native->on_timeout(now);
    }
    [[nodiscard]] std::chrono::steady_clock::time_point
    next_timeout() const override {
        return _native->next_timeout();
    }
    [[nodiscard]] bool
    wants_write() const noexcept override {
        return _native->wants_write();
    }
    std::vector<qb::io::quic::packet>
    drain_packets() override {
        ++writer_attempts;
        auto packets = _native->drain_packets();
        packets_out += packets.size();
        const bool timers = std::exchange(_timer_called, false);
        if (after_drain)
            after_drain(packets, timers);
        return packets;
    }
    std::vector<qb::io::quic::backend_event>
    drain_events() override {
        return _native->drain_events();
    }
    [[nodiscard]] std::uint64_t
    open_stream(qb::io::quic::stream_direction direction) override {
        return _native->open_stream(direction);
    }
    [[nodiscard]] std::uint64_t
    open_stream(std::uint64_t connection_id, qb::io::quic::stream_direction direction) override {
        return _native->open_stream(connection_id, direction);
    }
    void
    send_stream_data(std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data, bool fin) override {
        _native->send_stream_data(connection_id, stream_id, data, fin);
    }
    void
    extend_stream_credit(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t bytes) override {
        _native->extend_stream_credit(connection_id, stream_id, bytes);
    }
    void
    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t code) override {
        _native->reset_stream(connection_id, stream_id, code);
    }
    void
    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t code) override {
        _native->stop_stream(connection_id, stream_id, code);
    }
    void
    send_datagram(std::uint64_t connection_id, std::span<const std::byte> data) override {
        _native->send_datagram(connection_id, data);
    }
    void
    close_connection(std::uint64_t connection_id, std::uint64_t code, std::string_view reason) override {
        _native->close_connection(connection_id, code, reason);
    }
    void
    close(std::uint64_t code, std::string_view reason) override {
        _native->close(code, reason);
    }
    [[nodiscard]] qb::io::quic::stats
    current_stats() const noexcept override {
        return _native->current_stats();
    }
    [[nodiscard]] std::optional<qb::duration>
    smoothed_rtt(std::uint64_t connection_id) const noexcept override {
        return _native->smoothed_rtt(connection_id);
    }
    [[nodiscard]] bool
    set_accepting_connections(bool accepting) noexcept override {
        return _native->set_accepting_connections(accepting);
    }
    [[nodiscard]] std::optional<std::uint64_t>
    do_local_streams_left(std::uint64_t connection_id, qb::io::quic::stream_direction direction,
                          qb::io::quic::backend_hook) const noexcept override {
        return _native->local_streams_left(connection_id, direction);
    }
    [[nodiscard]] bool
    do_tells_received_stop_sending(qb::io::quic::backend_hook) const noexcept override {
        return _native->tells_received_stop_sending();
    }
    [[nodiscard]] std::optional<qb::io::endpoint>
    do_peer_endpoint(std::uint64_t connection_id, qb::io::quic::backend_hook) const noexcept override {
        return _native->peer_endpoint(connection_id);
    }
    [[nodiscard]] std::optional<bool>
    do_started(qb::io::quic::backend_hook hook) const noexcept override {
        return tells_started ? _native->started() : backend::do_started(hook);
    }
};
#endif // QB_HAS_QUIC

} // namespace qb::io::test

#endif // QB_IO_TESTS_SHARED_QUIC_TEST_DOUBLES_H
