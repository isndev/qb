/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/quic/quic-adapter.cpp
 * @brief `qb::io::async::quic::endpoint` / `connector` / `server` adapter delegation + dispatch — pure unit, mock backend.
 *
 * The qb async QUIC stack is layered: the facade family (`endpoint`, `connector<Derived>`,
 * `server<Derived, Session>`) owns the lifecycle and the `backend_event` → `on(...)` fan-out, while a
 * swappable `qb::io::quic::backend` does the wire work. By injecting `qb::io::test::FakeQuicBackend`
 * (the shared in-memory mock in `shared/quic_test_doubles.h`) every facade behaviour can be exercised
 * with NO event loop, NO peer, NO TLS and NO `QB_HAS_QUIC` — these tests run deterministically and in
 * parallel. Note the one thing the mock does NOT displace: `endpoint::connect`/`listen` bind a real
 * `qb::io::udp::socket` themselves before delegating, so every bind site here must stay loopback +
 * ephemeral (`quic://127.0.0.1:0`) or the suite stops being parallel-safe.
 * They are the pure-unit half harvested out of the former `system/test-quic.cpp`
 * (the native libngtcp2 loopback half lives in `system/quic/quic-handshake.cpp`).
 *
 * What is proven here — the adapter's contract, asserted on state the *facade* produced, not on what the
 * test fed the mock:
 *   - lifecycle delegation: `connect`/`listen` call `configure` + `start_client`/`start_server` exactly
 *     once, forward the derived TLS server_name / ALPN / endpoints, and move `current_state()` to
 *     connecting/listening; `close` / `close_connection` route to the right backend method and leave the
 *     endpoint open xor closed as documented.
 *   - settings passthrough: the full 18-field `settings` struct round-trips through `configure` (the
 *     minimal `idle_timeout`-only check from the old `DelegatesClientLifecycleToBackend` is folded into
 *     the exhaustive case).
 *   - event dispatch: every `backend_event::kind` drives the matching `on(...)` callback AND the
 *     documented `current_state()` transition AND carries the captured `connection_id` / payload /
 *     typed reason — not just a bare "the callback fired once" counter.
 *   - stream-started direction/origin decode from stream-id parity for the client role.
 *   - the `last_acked_bytes` vs `last_close_error_code` split: an ack and a close never
 *     share a sink, so the two assertions can coexist in one event burst.
 *   - mutation overloads (send_stream_data / send_datagram / extend_stream_credit incl. the zero-credit
 *     no-op), local stream-session publish/flush/finish for both connector and server roles, and the
 *     missing-id probes (`flush`/`finish` of an unknown session return false without touching the
 *     backend) — `Flush`/`Finish` deduped into one parametrised-style block.
 *   - session-map keying: ambiguous stream-id lookup returns null until a connection is named,
 *     session-cap rejection, connection-close clears only the matching connection's sessions, the
 *     remote-data echo round-trip (data → credit-extend → flush response), FIN → unregister, and the
 *     remote-stream cap reset.
 *   - watcher teardown: a `listener::current.clear()` while a mock-backed endpoint is open drops every
 *     registered watcher with no dangling.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Tests
 */

#include <coroutine>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <ostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>
#include <qb/io/protocol/text.h>

#include "qb_test_private_member.h"
#include "../../shared/coroutine_test_support.h"
#include "../../shared/loop_kill.h"

#include "../../shared/own_log.h" // what a settlement says (Huly QB-1283)
#include "../../shared/quic_test_doubles.h"

using qb::io::test::CallbackQuicClient;
using qb::io::test::CallbackQuicServer;
using qb::io::test::EchoQuicServer;
using qb::io::test::FakeQuicBackend;
using qb::io::test::SessionQuicClient;

namespace quic_adapter_kept_close_test {
using endpoint      = qb::io::async::quic::endpoint;
using backend_event = qb::io::quic::backend_event;
struct kept_batch {
    using type = std::vector<backend_event> endpoint::*;
};
struct kept_from {
    using type = std::size_t endpoint::*;
};
struct event_drain_streak {
    using type = std::uint32_t endpoint::*;
};

struct Server : endpoint {
    using endpoint::endpoint;
    std::vector<std::uint64_t> connected;
    std::vector<std::uint64_t> closed;

    void
    dispatch(qb::io::async::quic::event::connected const &event) override {
        connected.push_back(event.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &event) override {
        closed.push_back(event.connection_id);
    }
};
} // namespace quic_adapter_kept_close_test
template struct qb::io::test::private_member_door<quic_adapter_kept_close_test::kept_batch, &qb::io::async::quic::endpoint::_batch>;
template struct qb::io::test::private_member_door<quic_adapter_kept_close_test::kept_from, &qb::io::async::quic::endpoint::_batch_at>;
template struct qb::io::test::private_member_door<quic_adapter_kept_close_test::event_drain_streak,
                                                  &qb::io::async::quic::endpoint::_event_drain_failures>;

namespace quic_adapter_kept_close_test {
/// What an earlier drain left when listing a peer failed, as the endpoint keeps it: the events left to tell, told from
/// the first, and the streak of failed event drains that drain began. The fake cannot fail the listing itself (the
/// endpoint's own allocation: quic-native-alloc-failure does).
inline void
keep(endpoint &ep, std::vector<backend_event> events) {
    ep.*qb::io::test::private_member<kept_batch>::pointer         = std::move(events);
    ep.*qb::io::test::private_member<kept_from>::pointer          = 0;
    ep.*qb::io::test::private_member<event_drain_streak>::pointer = 1;
}
} // namespace quic_adapter_kept_close_test

namespace {

// Convenience: hand a fresh FakeQuicBackend to a facade and keep the raw pointer
// for assertions. The facade takes ownership via the unique_ptr.
[[nodiscard]] std::unique_ptr<qb::io::quic::backend>
make_fake(FakeQuicBackend *&out) {
    out = new FakeQuicBackend;
    return std::unique_ptr<qb::io::quic::backend>(out);
}

using State = qb::io::async::quic::endpoint::state;

} // namespace

namespace quic_adapter_kill_test_forward {
/// A raw endpoint over the fake that writes the ids of the closes it is told, and fails its transport itself.
class FailingServer : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::vector<std::uint64_t> closes;
    void
    fail_now() {
        fail_transport(9, "failed by its class");
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        closes.push_back(ev.connection_id);
    }
};
} // namespace quic_adapter_kill_test_forward

namespace {

/// Tells a facade over the fake `connected` for each peer: a server opens a stream only on a peer it was told connected
/// and has not told closed (Huly QB-1284).
template <typename Facade>
void
tell_connected(Facade &facade, FakeQuicBackend &raw, std::initializer_list<std::uint64_t> peers) {
    for (const auto peer : peers)
        raw.queued_events.push_back({qb::io::quic::backend_event::kind::connected, peer, 0, 0, "h3", {}});
    raw.stats.active_connections = peers.size();
    facade.poll();
}

// An endpoint that re-enters the transport from inside a stream_data dispatch: while handling a
// read it sends on the stream. With the backend's close_on_send_stream_data set, that send queues
// a connection_closed — the exact reentrancy the drain guard defends. The reentrant close must be
// dispatched only AFTER the stream_data handler has fully unwound (never nested inside it), so a
// real handler cannot have the connection/session/buffer it is still using freed under its feet.
struct ReentrantSendEndpoint : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;

    std::vector<std::string> order;
    bool                     in_stream_data         = false;
    bool                     close_seen_reentrantly = false;

    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        order.push_back("stream_data:enter");
        in_stream_data            = true;
        const std::byte payload[] = {std::byte{'x'}};
        extend_stream_credit(ev.connection_id, ev.id, 1);
        send_stream_data(ev.connection_id, ev.id, std::span<const std::byte>(payload, 1), false);
        extend_stream_credit(ev.connection_id, ev.id, 3);
        in_stream_data = false;
        order.push_back("stream_data:exit");
    }

    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        order.push_back("connection_closed");
        if (in_stream_data)
            close_seen_reentrantly = true;
    }
};

// An endpoint whose first stream_data dispatch throws. Models any real handler that can throw —
// an HTTP/3 route handler, or a plain std::bad_alloc while building a response.
struct ThrowingDispatchEndpoint : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;

    int  data_dispatches  = 0;
    int  close_dispatches = 0;
    bool throw_next       = true;

    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        ++data_dispatches;
        if (throw_next) {
            throw_next = false;
            extend_stream_credit(ev.connection_id, ev.id, ev.payload.size());
            throw std::runtime_error("handler boom");
        }
    }

    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        ++close_dispatches;
    }
};

// Several DATA/framing credits in one receive batch must reach the backend immediately while
// sharing its final packet drain. A writer-generated error must still precede the final reap.
struct CreditingDispatchEndpoint : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;

    FakeQuicBackend         *probe                     = nullptr;
    bool                     throw_credit_packet_drain = false;
    std::vector<int>         packet_drains_in_handler;
    std::vector<std::string> order;

    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        order.push_back("data:enter");
        for (std::uint64_t bytes = 1; bytes <= 3; ++bytes) {
            extend_stream_credit(ev.connection_id, ev.id, bytes);
            EXPECT_EQ(probe->extended_connection_id, ev.connection_id);
            EXPECT_EQ(probe->extended_stream_id, ev.id);
            packet_drains_in_handler.push_back(probe->drain_packets_calls);
        }
        probe->close_on_next_packet_drain = true;
        probe->throw_on_next_packet_drain = throw_credit_packet_drain;
        order.push_back("data:exit");
    }

    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        order.push_back("connection_closed");
    }
};

} // namespace

// =============================================================================
// STREAM DESCRIPTOR (pure value object)
// =============================================================================

TEST(QuicAdapterStream, StreamDescriptorCarriesMetadataOnly) {
    qb::io::async::quic::stream stream{0, qb::io::quic::stream_direction::bidirectional, qb::io::quic::stream_origin::local};

    EXPECT_TRUE(stream.is_open());
    EXPECT_EQ(stream.connection_id(), 0u);
    EXPECT_EQ(stream.id(), 0u);
    EXPECT_EQ(stream.direction(), qb::io::quic::stream_direction::bidirectional);
    EXPECT_EQ(stream.origin(), qb::io::quic::stream_origin::local);

    stream.reset(42);
    EXPECT_FALSE(stream.is_open());

    qb::io::async::quic::stream remote_stream{9, 4, qb::io::quic::stream_direction::bidirectional, qb::io::quic::stream_origin::remote};
    EXPECT_EQ(remote_stream.connection_id(), 9u);
    EXPECT_EQ(remote_stream.id(), 4u);
    EXPECT_EQ(remote_stream.origin(), qb::io::quic::stream_origin::remote);
}

// =============================================================================
// CLIENT / SERVER LIFECYCLE DELEGATION
// =============================================================================

/**
 * @test connect() delegates the full client lifecycle to the backend
 * @brief One configure + one start_client, derived TLS server_name / ALPN / endpoints forwarded, state
 *        moves to connecting; opening streams delegates and counts; close() routes to backend::close.
 *        The minimal idle_timeout passthrough is asserted here; the exhaustive field matrix lives in
 *        PassesBackpressureAndLifecycleSettingsToBackend (this no longer re-checks every field).
 */
TEST(QuicAdapterEndpoint, DelegatesClientLifecycleToBackend) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    qb::io::quic::settings settings;
    settings.idle_timeout = std::chrono::milliseconds(1234);
    endpoint.set_settings(settings);

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_TRUE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::connecting);
    EXPECT_EQ(raw->configure_calls, 1);
    EXPECT_EQ(raw->start_client_calls, 1);
    ASSERT_EQ(raw->last_alpn.size(), 1u);
    EXPECT_EQ(raw->last_alpn.front(), "h3");
    EXPECT_EQ(raw->last_settings.idle_timeout, std::chrono::milliseconds(1234));
    EXPECT_EQ(raw->last_local.af(), AF_INET);
    EXPECT_EQ(raw->last_remote.port(), 4433);
    EXPECT_EQ(raw->last_tls.server_name, "127.0.0.1");
    EXPECT_EQ(endpoint.stats().active_connections, 1u);

    auto bidi = endpoint.open_bidirectional_stream();
    auto uni  = endpoint.open_unidirectional_stream();
    EXPECT_TRUE(bidi.is_open());
    EXPECT_TRUE(uni.is_open());
    EXPECT_EQ(bidi.id(), 0u);
    EXPECT_EQ(uni.id(), 2u);
    EXPECT_EQ(raw->open_bidi_calls, 1);
    EXPECT_EQ(raw->open_uni_calls, 1);
    EXPECT_EQ(endpoint.stats().active_streams, 2u);

    endpoint.close(42, "done");
    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::closed);
    EXPECT_EQ(raw->close_calls, 1);
    EXPECT_EQ(raw->close_code, 42u);
    EXPECT_EQ(raw->close_reason, "done");

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(endpoint.backend(), raw) << "a caller-injected backend must not be replaced on reconnect";
    EXPECT_EQ(raw->configure_calls, 2);
    EXPECT_EQ(raw->start_client_calls, 2);
    endpoint.close();
}

/**
 * @test Every settings field round-trips through configure()
 * @brief The exhaustive 18-field backpressure/lifecycle passthrough — the single source of truth for
 *        settings plumbing (subsumes the idle_timeout-only check above).
 */
TEST(QuicAdapterEndpoint, PassesBackpressureAndLifecycleSettingsToBackend) {
    FakeQuicBackend       *raw = nullptr;
    qb::io::quic::settings settings;
    settings.handshake_timeout           = std::chrono::milliseconds(111);
    settings.idle_timeout                = std::chrono::milliseconds(222);
    settings.stream_recv_window          = 333;
    settings.connection_recv_window      = 444;
    settings.max_stream_data_bidi_local  = 555;
    settings.max_stream_data_bidi_remote = 666;
    settings.max_stream_data_uni         = 777;
    settings.max_streams_bidi            = 8;
    settings.max_streams_uni             = 9;
    settings.max_datagram_frame_size     = 1200;
    settings.max_connections             = 10;
    settings.max_pending_stream_bytes    = 11;
    settings.max_pending_stream_frames   = 12;
    settings.max_pending_datagram_bytes  = 13;
    settings.max_pending_datagram_frames = 14;
    settings.udp_rx_batch_size           = 15;
    settings.udp_tx_batch_size           = 16;
    settings.enable_stateless_retry      = false;
    settings.enable_datagrams            = true;
    settings.enable_keylog               = true;

    qb::io::async::quic::endpoint endpoint{make_fake(raw), settings};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    EXPECT_EQ(raw->configure_calls, 1);
    EXPECT_EQ(raw->last_settings.handshake_timeout, std::chrono::milliseconds(111));
    EXPECT_EQ(raw->last_settings.idle_timeout, std::chrono::milliseconds(222));
    EXPECT_EQ(raw->last_settings.stream_recv_window, 333u);
    EXPECT_EQ(raw->last_settings.connection_recv_window, 444u);
    EXPECT_EQ(raw->last_settings.max_stream_data_bidi_local, 555u);
    EXPECT_EQ(raw->last_settings.max_stream_data_bidi_remote, 666u);
    EXPECT_EQ(raw->last_settings.max_stream_data_uni, 777u);
    EXPECT_EQ(raw->last_settings.max_streams_bidi, 8u);
    EXPECT_EQ(raw->last_settings.max_streams_uni, 9u);
    EXPECT_EQ(raw->last_settings.max_datagram_frame_size, 1200u);
    EXPECT_EQ(raw->last_settings.max_connections, 10u);
    EXPECT_EQ(raw->last_settings.max_pending_stream_bytes, 11u);
    EXPECT_EQ(raw->last_settings.max_pending_stream_frames, 12u);
    EXPECT_EQ(raw->last_settings.max_pending_datagram_bytes, 13u);
    EXPECT_EQ(raw->last_settings.max_pending_datagram_frames, 14u);
    EXPECT_EQ(raw->last_settings.udp_rx_batch_size, 15u);
    EXPECT_EQ(raw->last_settings.udp_tx_batch_size, 16u);
    EXPECT_FALSE(raw->last_settings.enable_stateless_retry);
    EXPECT_TRUE(raw->last_settings.enable_datagrams);
    EXPECT_TRUE(raw->last_settings.enable_keylog);
}

/**
 * @test listen() delegates the full server lifecycle to the backend
 * @brief One configure + one start_server, bind port / ALPN / TLS cert+key paths forwarded, state moves
 *        to listening.
 */
TEST(QuicAdapterEndpoint, DelegatesServerLifecycleToBackend) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    // Loopback + ephemeral, like every other listen() in this file. The backend is a mock, but
    // `endpoint::listen` binds a REAL udp::socket before delegating (endpoint.h `_socket.bind`), so a
    // fixed port here was a genuine cross-process collision — and `0.0.0.0` bound every interface,
    // which also trips the macOS incoming-connection firewall prompt.
    ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "cert.pem", "key.pem"));
    EXPECT_TRUE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::listening);
    EXPECT_EQ(raw->configure_calls, 1);
    EXPECT_EQ(raw->start_server_calls, 1);
    // Stronger than the old `== 4433`: the backend must receive the port the socket RESOLVED to,
    // which with `:0` is provably not the port that was requested.
    EXPECT_NE(raw->last_local.port(), 0);
    EXPECT_EQ(raw->last_local.port(), endpoint.local_endpoint().port());
    ASSERT_EQ(raw->last_alpn.size(), 1u);
    EXPECT_EQ(raw->last_alpn.front(), "h3");
    EXPECT_EQ(raw->last_tls.certificate_file, std::filesystem::path{"cert.pem"});
    EXPECT_EQ(raw->last_tls.private_key_file, std::filesystem::path{"key.pem"});
}

/**
 * @test Closing after a retained connected event also drains the closes queued by backend::close()
 * @brief Two announced peers and one retained connected event precede backend closes. The single
 *        close() must deliver every close, including the listener's, before returning.
 */
TEST(QuicAdapterEndpoint, CloseDrainsBackendClosesAfterAKeptConnectedBatch) {
    namespace t          = quic_adapter_kept_close_test;
    FakeQuicBackend *raw = nullptr;
    t::Server        server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {5, 6});
    ASSERT_EQ(server.connected, (std::vector<std::uint64_t>{5, 6}));

    // A previous drain kept 7 when listing it failed. The backend holds peer closes;
    // its close() adds the listener's. No callback has been told 7 yet.
    t::keep(server, {{t::backend_event::kind::connected, 7, 0, 0, "h3", {}}});
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 5, 0, 0, "closed", {}});
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 6, 0, 0, "closed", {}});
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 7, 0, 0, "closed", {}});
    raw->close_like_native = true; // adds the listener's close when close() reaches the backend

    server.close();
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{5, 6, 7}));
    EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{5, 6, 7, 0}));
}

/**
 * @test A close gives its backend's failed drain of events one retry, over a kept batch too
 * @brief close() stops the watchers: what its drains leave in the backend is told by nothing after it, unless the
 *        program polls a closed endpoint. So the backend's drain of events that fails under a close is made once more
 *        before the close ends. With a batch kept from an earlier drain, the close's first pass tells that batch and
 *        asks the backend nothing; the pass after it is the backend's first, and its failure had no retry: close()
 *        returned with every close untold. Without a kept batch, then with one: the backend's drain fails once under
 *        the close, and every close is told before close() returns -- its failure going on from the call, once.
 */
TEST(QuicAdapterEndpoint, ACloseRetriesItsBackendsFailedDrainOfEventsOverAKeptBatchToo) {
    namespace t = quic_adapter_kept_close_test;
    for (const bool kept : {false, true}) {
        SCOPED_TRACE(kept ? "a batch kept from an earlier drain" : "no batch kept");
        FakeQuicBackend *raw = nullptr;
        t::Server        server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        tell_connected(server, *raw, {5, 6});
        ASSERT_EQ(server.connected, (std::vector<std::uint64_t>{5, 6}));
        if (kept)
            t::keep(server, {{t::backend_event::kind::connected, 7, 0, 0, "h3", {}}});
        raw->queued_events.push_back({t::backend_event::kind::connection_closed, 5, 0, 0, "closed", {}});
        raw->queued_events.push_back({t::backend_event::kind::connection_closed, 6, 0, 0, "closed", {}});
        raw->close_like_native         = true; // adds the listener's close when close() reaches the backend
        raw->throw_on_next_event_drain = true; // the backend's first drain of events under the close fails, once

        EXPECT_THROW(server.close(), std::runtime_error) << "the backend's failure did not go on from the close";
        EXPECT_FALSE(raw->throw_on_next_event_drain) << "the close never asked the backend for its events";
        EXPECT_EQ(server.connected, kept ? (std::vector<std::uint64_t>{5, 6, 7}) : (std::vector<std::uint64_t>{5, 6}));
        EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{5, 6, 0})) << "closes waited for a call after close()";
        EXPECT_EQ(server.current_state(), State::closed);
        const auto told = server.closed.size();
        server.poll(); // a closed endpoint's poll: nothing was left for it
        EXPECT_EQ(server.closed.size(), told) << "a close was told by a call after close()";
    }
}

/**
 * @test A kept batch is told before the backend is asked for more, and once
 * @brief A drain that follows one whose listing failed tells the events it kept, in order, before any event the
 *        backend queued since; and what it told is kept no longer: a later drain that fails, and the one after it,
 *        tell none of them again.
 */
TEST(QuicAdapterEndpoint, ABatchKeptIsToldBeforeTheBackendIsAskedAgainAndOnce) {
    namespace t          = quic_adapter_kept_close_test;
    FakeQuicBackend *raw = nullptr;
    t::Server        server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {5, 6});

    t::keep(server, {{t::backend_event::kind::connected, 7, 0, 0, "h3", {}},
                     {t::backend_event::kind::connected, 8, 0, 0, "h3", {}},
                     {t::backend_event::kind::connected, 9, 0, 0, "h3", {}}});
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 7, 0, 0, "closed", {}}); // queued since
    server.poll();
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{5, 6, 7, 8, 9})) << "the kept events were not told, or not once";
    EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{7})) << "7's close was asked of the backend before the kept batch was told";

    // A batch of one event moves the endpoint's place in a batch; then a drain fails, and the next one retries: nothing
    // of the batch told above is left for it.
    raw->queued_events.push_back({t::backend_event::kind::connection_closed, 5, 0, 0, "closed", {}});
    server.poll();
    raw->throw_on_next_event_drain = true;
    EXPECT_THROW(server.poll(), std::runtime_error);
    server.poll();
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{5, 6, 7, 8, 9})) << "a batch told was told again after a later drain failed";
    EXPECT_EQ(server.closed, (std::vector<std::uint64_t>{7, 5}));
}

/**
 * @test A backend put in place ends a batch kept for the next drain, unannounced
 * @brief set_backend() on a live endpoint ends the old generation without a word: the events a failed listing kept
 *        are of that generation, and no drain of the new backend tells them -- not the one that follows a drain of its
 *        own that failed either.
 */
TEST(QuicAdapterEndpoint, ABackendPutInPlaceDropsABatchKeptForTheNextDrain) {
    namespace t          = quic_adapter_kept_close_test;
    FakeQuicBackend *raw = nullptr;
    t::Server        server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {5, 6});
    t::keep(server,
            {{t::backend_event::kind::connected, 7, 0, 0, "h3", {}}, {t::backend_event::kind::connection_closed, 5, 0, 0, "closed", {}}});

    FakeQuicBackend *next = nullptr;
    server.set_backend(make_fake(next));
    next->throw_on_next_event_drain = true; // the new backend's own failed drain: the drain after it retries
    EXPECT_THROW(server.poll(), std::runtime_error);
    next->queued_events.push_back({t::backend_event::kind::connected, 9, 0, 0, "h3", {}});
    server.poll();
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{5, 6, 9})) << "the old backend's kept events were told on the new one";
    EXPECT_TRUE(server.closed.empty()) << "a close the old backend's batch kept was told on the new one";
}

namespace quic_adapter_kept_restart_test {
/// A server that writes what it is told -- `+id` a connection, `-id` a close, `d` and its byte a stream's data --, fails
/// its transport itself, and runs a step of the case's own under each event.
struct Server : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    std::string                              log;
    std::function<void(std::string const &)> under;

    void
    fail_now() {
        fail_transport(9, "failed by its class");
    }

protected:
    void
    told(std::string what) {
        log += what + ' ';
        if (under)
            under(what);
    }
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told('+' + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told('-' + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        told(std::string("d") + std::string(ev.payload));
    }
};
} // namespace quic_adapter_kept_restart_test

/**
 * @test A start from a close's handler with a batch kept tells the new generation in the same call
 * @brief A batch is kept, the transport fails, and the handler of the close it is told listens again. The kept batch is
 *        of the generation that ended: told no more. What the new generation has for the endpoint is told by the pass
 *        that told the close, and what the write after that pass queues by the pass the call still owes -- in the call
 *        that failed the transport, as with no batch kept. Spent on the old batch, that one pass more left the write's
 *        event to the next call.
 */
TEST(QuicAdapterEndpoint, AStartFromAClosesHandlerWithABatchKeptTellsTheNewGenerationInTheSameCall) {
    namespace t          = quic_adapter_kept_restart_test;
    namespace k          = quic_adapter_kept_close_test;
    using kind           = qb::io::quic::backend_event::kind;
    FakeQuicBackend *raw = nullptr;
    t::Server        server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {5});
    ASSERT_EQ(server.log, "+5 ");
    // the old generation's: a peer whose listing failed, and data behind it
    k::keep(server, {{kind::connected, 7, 0, 0, "h3", {}}, {kind::stream_data, 5, 0, 0, {}, {std::byte{'o'}}}});

    server.under = [&](std::string const &what) {
        if (what == "-0" && raw->start_server_calls == 1) { // the failed transport's own close: start again
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            raw->queued_events.push_back({kind::stream_data, 0, 0, 0, {}, {std::byte{'n'}}}); // the new generation's
        }
        if (what == "dn")
            raw->close_on_next_packet_drain = true; // the write that follows this event queues another: a close
    };
    server.log.clear();
    server.fail_now();
    EXPECT_EQ(server.log, "-5 -0 dn -0 ") << "told by the call that failed the transport";
    server.poll();
    server.poll();
    EXPECT_EQ(server.log, "-5 -0 dn -0 ") << "an event of the new generation waited for a later call, or one of the old was told";
}

/**
 * @test connect() with explicit TLS fills server_name from the URI host when empty
 * @brief A user-supplied tls_config with no server_name is backfilled from the remote host; explicit
 *        ALPN is forwarded verbatim.
 */
TEST(QuicAdapterEndpoint, ExplicitTlsConnectFillsServerNameWhenMissing) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    qb::io::quic::tls_config tls;
    tls.verify_peer = false;

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}, tls, {"qb"}));
    EXPECT_EQ(raw->last_tls.server_name, "127.0.0.1");
    ASSERT_EQ(raw->last_alpn.size(), 1u);
    EXPECT_EQ(raw->last_alpn.front(), "qb");
}

/**
 * @test An invalid remote URI fails before the backend is started
 * @brief A host-less URI fails the connect() pre-flight; the backend never sees configure/start_client.
 */
TEST(QuicAdapterEndpoint, InvalidRemoteUriFailsBeforeStartingBackend) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    EXPECT_FALSE(endpoint.connect(qb::io::uri{"quic:///missing-host"}));
    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(raw->configure_calls, 0);
    EXPECT_EQ(raw->start_client_calls, 0);
}

/**
 * @test listen() returns false when the bind port is unavailable
 * @brief An already-bound UDP port forces the bind to fail; the backend is never configured/started.
 *        Uses a real udp::socket to occupy an ephemeral port (no fixed port).
 */
TEST(QuicAdapterEndpoint, ListenReturnsFalseWhenBindPortIsUnavailable) {
    qb::io::udp::socket occupied;
    ASSERT_EQ(occupied.bind_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = occupied.local_endpoint().port();
    ASSERT_NE(port, 0);

    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    EXPECT_FALSE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:" + std::to_string(port)}, "cert.pem", "key.pem"));
    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(raw->configure_calls, 0);
    EXPECT_EQ(raw->start_server_calls, 0);
}

/**
 * @test A backend-less endpoint is a stable no-op surface
 * @brief Every mutator on a default endpoint (no injected backend, not connected) is a safe no-op and
 *        leaves the endpoint closed.
 */
TEST(QuicAdapterEndpoint, EndpointNoBackendOperationsAreStableNoops) {
    qb::io::async::quic::endpoint endpoint;

    EXPECT_EQ(endpoint.backend(), nullptr);
    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::idle);

    endpoint.poll();
    endpoint.extend_stream_credit(1, 2, 3);
    endpoint.close_connection(1, 2, "ignored");
    endpoint.close(7, "closed");

    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

// =============================================================================
// EVENT → CALLBACK DISPATCH (state transition + captured payload, not bare counts)
// =============================================================================

/**
 * @test Backend events drive the derived callbacks AND the documented state transitions
 * @brief connected → state==connected + on(connected); then connection_closed → state==closed +
 *        on(connection_closed) carrying the captured connection_id, error_code and reason.
 *
 * Strengthened over the old smoke version: asserts the captured connection_id (not only the count) and
 * the per-event state transition.
 */
TEST(QuicAdapterEndpoint, DispatchesBackendEventsToDerivedCallbacks) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(client.current_state(), State::connecting);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 5, 0, 0, {}, {}});
    client.poll();

    EXPECT_EQ(client.current_state(), State::connected);
    EXPECT_EQ(client.connected, 1);
    EXPECT_EQ(client.stream_started, 1);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 5, 0, 42, "done", {}});
    client.poll();

    EXPECT_EQ(client.current_state(), State::closed);
    EXPECT_EQ(client.closed, 1);
    EXPECT_EQ(client.last_close_reason, qb::io::quic::disconnect_reason::transport_error);
    EXPECT_EQ(client.last_close_error_code, 42u);
}

/**
 * @test The base endpoint accepts every event kind as a no-op and walks idle→connected→closed
 * @brief Feeding every backend_event::kind to the no-callback base endpoint must not crash and must
 *        drive the documented state transitions (connecting on connect, connected on `connected`, closed
 *        on `connection_closed`) — strengthened from "asserts only the terminal state".
 */
TEST(QuicAdapterEndpoint, BaseEndpointAcceptsAllBackendEventsAndTracksState) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(endpoint.current_state(), State::connecting);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 3, 0, 0, "h3", {}});
    endpoint.poll();
    EXPECT_EQ(endpoint.current_state(), State::connected);
    EXPECT_TRUE(endpoint.is_open());

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 3, 0, 0, {}, {}});

    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = 3;
    data.stream_id     = 0;
    data.payload       = {std::byte{'o'}, std::byte{'k'}};
    raw->queued_events.push_back(std::move(data));

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data_acked, 3, 0, 2, {}, {}});
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::stream_closed,
         3,
         0,
         9,
         {},
         {},
         qb::io::quic::disconnect_reason::none,
         qb::io::quic::stream_close_reason::finished});

    qb::io::quic::backend_event datagram;
    datagram.type          = qb::io::quic::backend_event::kind::datagram;
    datagram.connection_id = 3;
    datagram.payload       = {std::byte{'d'}};
    raw->queued_events.push_back(std::move(datagram));
    endpoint.poll();
    EXPECT_EQ(endpoint.current_state(), State::connected) << "non-terminal events must not close the endpoint";

    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed, 3, 0, 0, "closed", {}, qb::io::quic::disconnect_reason::application_close});
    endpoint.poll();

    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

/**
 * @test A close queued by a send issued from inside a stream_data dispatch is NOT dispatched on the
 *       nested stack — it is deferred until the outer dispatch unwinds. Regression for the QUIC
 *       reentrant-drain UAF/underflow class: drain_backend_events() re-entered from send_stream_data
 *       used to dispatch the freshly-queued connection_closed immediately, freeing the connection /
 *       session / output buffer the outer handler was still operating on.
 */
TEST(QuicAdapterEndpoint, ReentrantSendCloseIsDeferredPastTheOuterDispatch) {
    FakeQuicBackend      *raw = nullptr;
    ReentrantSendEndpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 3, 0, 0, "h3", {}});
    endpoint.poll();
    ASSERT_EQ(endpoint.current_state(), State::connected);

    // From now on, any send_stream_data reentrantly queues a connection_closed.
    raw->close_on_send_stream_data = true;

    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = 3;
    data.stream_id     = 0;
    data.payload       = {std::byte{'r'}, std::byte{'q'}};
    raw->queued_events.push_back(std::move(data));
    const auto packet_drains = raw->drain_packets_calls;
    endpoint.poll();

    EXPECT_EQ(raw->extend_stream_credit_calls, 2);
    EXPECT_EQ(raw->extended_bytes, 4u);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 4)
        << "poll, the nested send, the one drain after the data's batch (its credits), the one after the close's batch";
    EXPECT_FALSE(endpoint.close_seen_reentrantly) << "connection_closed was dispatched on a nested stack inside the stream_data handler";
    ASSERT_EQ(endpoint.order.size(), 3u);
    EXPECT_EQ(endpoint.order[0], "stream_data:enter");
    EXPECT_EQ(endpoint.order[1], "stream_data:exit");
    EXPECT_EQ(endpoint.order[2], "connection_closed") << "the deferred close must run after the read fully unwinds";
}

TEST(QuicAdapterEndpoint, ReadCreditBatchDrainsOnceAndDispatchesWriterFailureAfterHandlers) {
    FakeQuicBackend          *raw = nullptr;
    CreditingDispatchEndpoint endpoint{make_fake(raw)};
    endpoint.probe = raw;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 7, 0, 0, {}, {std::byte{'a'}}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 9, 4, 0, {}, {std::byte{'b'}}});
    const auto packet_drains = raw->drain_packets_calls;
    endpoint.poll();

    EXPECT_EQ(raw->extend_stream_credit_calls, 6);
    EXPECT_EQ(raw->extended_bytes, 12u);
    EXPECT_EQ(endpoint.packet_drains_in_handler, std::vector<int>(6, packet_drains + 1))
        << "credit updates must not drain inside either handler";
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 3)
        << "poll's initial packet drain, one drain for all six credits, and the one after the batch that told the writer's close";
    EXPECT_EQ(endpoint.order, (std::vector<std::string>{"data:enter", "data:exit", "data:enter", "data:exit", "connection_closed"}));
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

TEST(QuicAdapterEndpoint, FailedCreditPacketDrainRetriesWithoutAnotherInboundPacket) {
    FakeQuicBackend          *raw = nullptr;
    CreditingDispatchEndpoint endpoint{make_fake(raw)};
    endpoint.probe                     = raw;
    endpoint.throw_credit_packet_drain = true;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 7, 0, 0, {}, {std::byte{'a'}}});

    const auto packet_drains = raw->drain_packets_calls;
    EXPECT_THROW(endpoint.poll(), std::runtime_error);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 2) << "poll plus the failed final credit drain";
    EXPECT_EQ(raw->extend_stream_credit_calls, 3);
    EXPECT_EQ(endpoint.order, (std::vector<std::string>{"data:enter", "data:exit"}));

    qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 4)
        << "the incomplete credit drain must be retried by EV_WRITE, and one drain follows the batch that told its close";
    EXPECT_EQ(raw->extend_stream_credit_calls, 3) << "retry packet generation without regranting credit";
    EXPECT_EQ(endpoint.order, (std::vector<std::string>{"data:enter", "data:exit", "connection_closed"}));
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

/**
 * @test stream_started decodes direction and origin from stream-id parity (client role)
 * @brief For a client endpoint, even ids are bidirectional, the low parity bit selects local vs remote
 *        origin: 0=bidi/local, 1=bidi/remote, 2=uni/local, 3=uni/remote.
 */
TEST(QuicAdapterEndpoint, StreamStartedEventsExposeDirectionAndOriginForClientRole) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 9, 0, 0, {}, {}});
    client.poll();
    EXPECT_EQ(client.last_stream_direction, qb::io::quic::stream_direction::bidirectional);
    EXPECT_EQ(client.last_stream_origin, qb::io::quic::stream_origin::local);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 9, 1, 0, {}, {}});
    client.poll();
    EXPECT_EQ(client.last_stream_direction, qb::io::quic::stream_direction::bidirectional);
    EXPECT_EQ(client.last_stream_origin, qb::io::quic::stream_origin::remote);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 9, 2, 0, {}, {}});
    client.poll();
    EXPECT_EQ(client.last_stream_direction, qb::io::quic::stream_direction::unidirectional);
    EXPECT_EQ(client.last_stream_origin, qb::io::quic::stream_origin::local);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 9, 3, 0, {}, {}});
    client.poll();
    EXPECT_EQ(client.last_stream_direction, qb::io::quic::stream_direction::unidirectional);
    EXPECT_EQ(client.last_stream_origin, qb::io::quic::stream_origin::remote);
}

/**
 * @test A connector with no stream session dispatches stream_data / ack / datagram with payloads
 * @brief stream_data appends the exact bytes, stream_data_acked records the acked byte count into the
 *        dedicated `last_acked_bytes` field, and datagram appends its payload — proving the sinks are split
 *        (an ack writes last_acked_bytes, NOT the close-error sink).
 */
TEST(QuicAdapterEndpoint, ConnectorWithoutStreamSessionDispatchesAllEventKinds) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = 9;
    data.stream_id     = 4;
    data.payload       = {std::byte{'p'}, std::byte{'i'}, std::byte{'n'}, std::byte{'g'}};
    raw->queued_events.push_back(std::move(data));

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data_acked, 9, 4, 123, {}, {}});

    qb::io::quic::backend_event datagram;
    datagram.type          = qb::io::quic::backend_event::kind::datagram;
    datagram.connection_id = 9;
    datagram.payload       = {std::byte{'d'}, std::byte{'g'}};
    raw->queued_events.push_back(std::move(datagram));

    client.poll();

    EXPECT_EQ(client.stream_data, 1);
    EXPECT_EQ(client.received, "ping");
    EXPECT_EQ(client.stream_acked, 1);
    EXPECT_EQ(client.last_acked_bytes, 123u);
    EXPECT_EQ(client.last_close_error_code, 0u) << "an ack must NOT write the close-error sink";
    EXPECT_EQ(client.datagrams, 1);
    EXPECT_EQ(client.datagram_received, "dg");
}

/**
 * @test An ack followed by a close keeps their two metadata sinks independent
 * @brief In one event burst: stream_data_acked(bytes=99) then connection_closed(error_code=7). With the
 *        sinks split, last_acked_bytes==99 AND last_close_error_code==7 both hold — the regression the
 *        old single `last_error_code` field could not express.
 */
TEST(QuicAdapterEndpoint, AckAndCloseDoNotClobberEachOthersSink) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data_acked, 9, 4, 99, {}, {}});

    qb::io::quic::backend_event closed;
    closed.type              = qb::io::quic::backend_event::kind::connection_closed;
    closed.connection_id     = 0;
    closed.error_code        = 7;
    closed.text              = "bye";
    closed.connection_reason = qb::io::quic::disconnect_reason::application_close;
    raw->queued_events.push_back(std::move(closed));

    client.poll();

    EXPECT_EQ(client.stream_acked, 1);
    EXPECT_EQ(client.last_acked_bytes, 99u);
    EXPECT_EQ(client.closed, 1);
    EXPECT_EQ(client.last_close_error_code, 7u);
    EXPECT_EQ(client.last_close_reason, qb::io::quic::disconnect_reason::application_close);
}

/**
 * @test A typed backend close reason is preserved through dispatch
 * @brief idle_timeout from the backend is forwarded verbatim (not coerced to transport_error), with the
 *        captured error_code and reason phrase.
 */
TEST(QuicAdapterEndpoint, PreservesTypedBackendCloseReason) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    qb::io::quic::backend_event closed;
    closed.type              = qb::io::quic::backend_event::kind::connection_closed;
    closed.error_code        = 7;
    closed.text              = "idle";
    closed.connection_reason = qb::io::quic::disconnect_reason::idle_timeout;
    raw->queued_events.push_back(std::move(closed));

    client.poll();

    EXPECT_EQ(client.closed, 1);
    EXPECT_EQ(client.last_close_reason, qb::io::quic::disconnect_reason::idle_timeout);
    EXPECT_EQ(client.last_close_error_code, 7u);
    EXPECT_EQ(client.last_reason_phrase, "idle");
}

/**
 * @test stream_data_acked dispatches to the server callback with the acked byte count
 * @brief The server role accumulates acked bytes; one ack of 42 yields acked_bytes==42.
 */
TEST(QuicAdapterServer, DispatchesStreamAckEvents) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data_acked, 7, 11, 42, {}, {}});
    server.poll();

    EXPECT_EQ(server.acked_bytes, 42u);
}

// =============================================================================
// MUTATION OVERLOADS
// =============================================================================

/**
 * @test The endpoint mutation overloads each delegate to the backend with captured args
 * @brief send_stream_data (default + explicit connection), send_datagram (default + explicit), and
 *        extend_stream_credit — including the documented zero-credit no-op (calls stay 0 until a
 *        non-zero credit is requested).
 */
TEST(QuicAdapterEndpoint, EndpointMutationOverloadsDelegateToBackend) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    endpoint.send_stream_data(5, "abc", true);
    endpoint.send_stream_data(7, 8, "de", false);

    std::array<std::byte, 3> datagram{std::byte{'x'}, std::byte{'y'}, std::byte{'z'}};
    endpoint.send_datagram(std::span<const std::byte>{datagram});
    endpoint.send_datagram(99, std::span<const std::byte>{datagram});

    const auto packet_drains = raw->drain_packets_calls;
    endpoint.extend_stream_credit(1, 2, 0);
    EXPECT_EQ(raw->extend_stream_credit_calls, 0) << "a zero-byte credit grant is a no-op";
    EXPECT_EQ(raw->drain_packets_calls, packet_drains);

    endpoint.extend_stream_credit(1, 2, 4);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 1) << "credit outside dispatch must still flush before returning";

    EXPECT_EQ(raw->send_stream_data_calls, 2);
    EXPECT_EQ(raw->sent_connection_id, 7u);
    EXPECT_EQ(raw->sent_stream_id, 8u);
    EXPECT_EQ(raw->sent_stream_bytes, 5u);
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_EQ(raw->send_datagram_calls, 2);
    EXPECT_EQ(raw->sent_datagram_connection_id, 99u);
    EXPECT_EQ(raw->sent_datagram_bytes, 6u);
    EXPECT_EQ(raw->extend_stream_credit_calls, 1);
    EXPECT_EQ(raw->extended_connection_id, 1u);
    EXPECT_EQ(raw->extended_stream_id, 2u);
    EXPECT_EQ(raw->extended_bytes, 4u);

    raw->packet_drain_throws = 2; // the call's packet drain, and the retry its event drain makes (Huly QB-1283)
    EXPECT_THROW(endpoint.extend_stream_credit(1, 2, 5), std::runtime_error);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 3) << "the call's event drain did not retry the credit its packet drain left";
    // The timer carries it, once: never a writable event -- a lasting failure spun there --, never the
    // next call alone -- none may come.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (raw->drain_packets_calls == packet_drains + 3 && std::chrono::steady_clock::now() < deadline)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 4) << "the timer did not carry the credit two failures in a row left";
    const auto quiet = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
    while (std::chrono::steady_clock::now() < quiet)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 4) << "a credit the timer carried was tried again";
    EXPECT_EQ(raw->extend_stream_credit_calls, 2);
    EXPECT_EQ(raw->extended_bytes, 9u) << "retry must not duplicate either grant";
}

/**
 * @test send_datagram with no explicit connection targets connection 0
 * @brief The connection-less overload routes to the backend with connection_id 0.
 */
TEST(QuicAdapterEndpoint, DelegatesDatagramSendToBackend) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.send_datagram("datagram");

    EXPECT_EQ(raw->send_datagram_calls, 1);
    EXPECT_EQ(raw->sent_datagram_connection_id, 0u);
}

/**
 * @test send_datagram can target an explicit connection id (server role)
 * @brief The connection-targeted overload forwards both the connection id and the byte count.
 */
TEST(QuicAdapterEndpoint, DatagramSendCanTargetExplicitConnection) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    endpoint.send_datagram(42, "datagram");

    EXPECT_EQ(raw->send_datagram_calls, 1);
    EXPECT_EQ(raw->sent_datagram_connection_id, 42u);
    EXPECT_EQ(raw->sent_datagram_bytes, 8u);
}

/**
 * @test reset_stream delegates and the synthesised stream_closed reason is `reset`
 * @brief The mock enqueues a stream_closed(reason=reset) on reset_stream; the client observes it.
 */
TEST(QuicAdapterEndpoint, ResetStreamDelegatesAndPreservesCloseReason) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.reset_stream(12, 99);

    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 12u);
    EXPECT_EQ(raw->reset_stream_code, 99u);
    EXPECT_EQ(client.stream_closed, 1);
    EXPECT_EQ(client.last_stream_close_reason, qb::io::quic::stream_close_reason::reset);
}

/**
 * @test stop_stream delegates and the synthesised stream_closed reason is `stop_sending`
 */
TEST(QuicAdapterEndpoint, StopStreamDelegatesAndPreservesCloseReason) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.stop_stream(12, 99);

    EXPECT_EQ(raw->stop_stream_calls, 1);
    EXPECT_EQ(raw->stop_stream_id, 12u);
    EXPECT_EQ(raw->stop_stream_code, 99u);
    EXPECT_EQ(client.stream_closed, 1);
    EXPECT_EQ(client.last_stream_close_reason, qb::io::quic::stream_close_reason::stop_sending);
}

/**
 * @test close_connection delegates without closing the whole endpoint
 * @brief close_connection routes to backend::close_connection (not ::close) and leaves the endpoint open.
 */
TEST(QuicAdapterEndpoint, CloseConnectionDelegatesWithoutClosingEndpoint) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.close_connection(42, 99, "only this connection");

    EXPECT_EQ(raw->close_connection_calls, 1);
    EXPECT_EQ(raw->close_calls, 0);
    EXPECT_EQ(raw->closed_connection_id, 42u);
    EXPECT_EQ(raw->close_code, 99u);
    EXPECT_EQ(raw->close_reason, "only this connection");
    EXPECT_TRUE(endpoint.is_open());
}

/**
 * @test The UDP TX budget keeps un-sent packets for the next poll
 * @brief With udp_tx_batch_size==1, two queued packets cannot both flush in one poll; the endpoint stays
 *        open across both polls without losing the second packet.
 */
TEST(QuicAdapterEndpoint, UdpTxBudgetKeepsPendingPacketsForNextPoll) {
    qb::io::udp::socket receiver;
    ASSERT_EQ(receiver.bind_v4(0, "127.0.0.1"), 0);
    const auto             remote = "quic://127.0.0.1:" + std::to_string(receiver.local_endpoint().port());
    qb::io::endpoint       peer;
    char                   packet[8]{};
    FakeQuicBackend       *raw = nullptr;
    qb::io::quic::settings settings;
    settings.udp_tx_batch_size = 1;
    qb::io::async::quic::endpoint endpoint{make_fake(raw), settings};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{remote}));
    ASSERT_TRUE(endpoint.is_open());

    qb::io::quic::packet first;
    first.remote = raw->last_remote;
    first.local  = raw->last_local;
    first.payload.assign(1, std::byte{'a'});
    qb::io::quic::packet second = first;
    second.payload.assign(1, std::byte{'b'});
    raw->queued_packets.push_back(std::move(first));
    raw->queued_packets.push_back(std::move(second));

    endpoint.poll();
    ASSERT_EQ(receiver.read_timeout(packet, sizeof(packet), peer, std::chrono::seconds(1)), 1);
    EXPECT_EQ(packet[0], 'a');
    EXPECT_LT(receiver.read_timeout(packet, sizeof(packet), peer, std::chrono::milliseconds(20)), 0)
        << "one poll must honor the one-packet budget";
    EXPECT_TRUE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::connecting);

    endpoint.poll();
    ASSERT_EQ(receiver.read_timeout(packet, sizeof(packet), peer, std::chrono::seconds(1)), 1);
    EXPECT_EQ(packet[0], 'b');
    EXPECT_TRUE(endpoint.is_open());
}

// =============================================================================
// LOCAL STREAM-SESSION PUBLISH / FLUSH / FINISH
// =============================================================================

/**
 * @test A server opens a stream only on a peer it was told connected and has not told closed
 * @brief Huly QB-1284: the backend holds a connection until the drain after its close, and cannot tell a close it listed
 *        from one the endpoint told; the endpoint can. An id never told connected, and one whose close was told -- from
 *        its own `connection_closed` too, where a facade's session opened then was cleared by nothing --, throw "unknown
 *        connection", the backend asked nothing.
 */
TEST(QuicAdapterServer, AStreamOpensOnlyOnAPeerToldConnectedAndNotToldClosed) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {7});
    EXPECT_EQ(server.open_bidirectional_stream(7).connection_id(), 7u) << "a peer told connected";
    const auto unknown = [&server](std::uint64_t id) -> std::string {
        try {
            static_cast<void>(server.open_bidirectional_stream(id));
        } catch (std::runtime_error const &e) {
            return e.what();
        }
        return "opened";
    };
    const int asked = raw->open_bidi_calls;
    EXPECT_EQ(unknown(8), "Cannot open a QUIC stream on an unknown connection") << "a peer never told connected";
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 7, 0, 0, "gone", {}});
    raw->stats.active_connections = 0;
    server.poll();
    EXPECT_EQ(unknown(7), "Cannot open a QUIC stream on an unknown connection") << "a peer whose close was told";
    EXPECT_EQ(raw->open_bidi_calls, asked) << "the backend was asked to open on a connection the endpoint does not know";
}

/**
 * @test A server's peers are listed by id, whatever order they connect in: each opens, each is forgotten alone at its
 *       close, and a failed transport tells their closes in the order of their ids
 * @brief Huly QB-1284: the endpoint keeps the peers it told connected sorted -- an open, a close and a `connected` each a
 *        search, so an open costs with 100 000 peers what it costs with one. Peers 7, 5 and 6 connect in that order;
 *        6's close is told; the others open, 6 does not, and the class's own failed transport tells 5's close, then 7's,
 *        then connection 0's.
 */
TEST(QuicAdapterServer, PeersConnectedInAnyOrderAreListedByIdAndEachForgottenAlone) {
    FakeQuicBackend                              *raw = nullptr;
    quic_adapter_kill_test_forward::FailingServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {7, 5, 6});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 6, 0, 0, "gone", {}});
    server.poll();
    const auto opens = [&server](std::uint64_t id) {
        try {
            static_cast<void>(server.open_bidirectional_stream(id));
            return true;
        } catch (std::runtime_error const &) {
            return false;
        }
    };
    EXPECT_TRUE(opens(5)) << "a peer listed out of its connected order is unknown";
    EXPECT_TRUE(opens(7)) << "the neighbour of a peer forgotten went with it";
    EXPECT_FALSE(opens(6)) << "a peer whose close was told still opens";
    server.closes.clear();
    server.fail_now();
    std::string ids;
    for (const auto id : server.closes)
        ids += (ids.empty() ? "" : " ") + std::to_string(id);
    std::cout << "[  PEERS   ] connected 7 5 6, 6 closed, then the transport failed: closes " << ids << '\n';
    EXPECT_EQ(ids, "5 7 0") << "the closes of a failed transport are not in the order of the peers' ids";
}

/**
 * @test A server local stream session can publish and flush to the backend
 * @brief open_bidirectional_stream_session registers a session keyed by connection 42; publish + flush
 *        drains the output to backend::send_stream_data and empties the pipe.
 */
TEST(QuicAdapterServer, LocalStreamSessionCanPublishAndFlush) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    tell_connected(server, *raw, {42});

    auto *session = server.open_bidirectional_stream_session(42);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->connection_id(), 42u);
    EXPECT_EQ(session->id(), 0u);

    session->publish(std::string_view{"hello", 5});
    EXPECT_TRUE(server.flush_stream_session(42, session->id()));

    EXPECT_EQ(raw->open_bidi_calls, 1);
    EXPECT_EQ(raw->send_stream_data_calls, 1);
    EXPECT_EQ(raw->sent_connection_id, 42u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_EQ(raw->sent_stream_bytes, 5u);
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_EQ(session->pendingWrite(), 0u);
}

/**
 * @test Connection id 0 on a server addresses the sole connected peer, by its real id
 * @brief The single-argument forms pass connection 0. On a server with exactly one connected peer, the
 *        stream handle and its session carry that peer's id (7), so the flush, a raw single-argument
 *        send and the backend open all address connection 7. With two peers 0 is ambiguous and opening
 *        throws while an explicit id still opens; after a close the survivor is the sole peer again; with
 *        none, opening throws (Huly QB-330: the handle kept the caller's 0, the session was keyed by it,
 *        and the native backend dropped every send to connection 0).
 */
TEST(QuicAdapterServer, DefaultConnectionAddressesTheSoleConnectedPeerByItsRealId) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    const auto connected = [&](std::uint64_t id) {
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, id, 0, 0, "h3", {}});
        server.poll();
    };
    const auto closed = [&](std::uint64_t id) {
        raw->stats.active_connections = 1;
        raw->queued_events.push_back(
            {qb::io::quic::backend_event::kind::connection_closed, id, 0, 0, "bye", {}, qb::io::quic::disconnect_reason::application_close});
        server.poll();
    };

    connected(7);
    auto *session = server.open_bidirectional_stream_session();
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(raw->last_open_connection_id, 7u) << "the backend must open on the real connection";
    EXPECT_EQ(session->connection_id(), 7u) << "the session must be keyed by the real connection id";
    EXPECT_EQ(server.stream_session(7, session->id()), session);
    session->publish(std::string_view{"hello", 5});
    server.flush_stream_session(*session);
    EXPECT_EQ(raw->sent_connection_id, 7u);
    EXPECT_EQ(raw->sent_stream_bytes, 5u);
    const auto handle = server.open_unidirectional_stream();
    EXPECT_EQ(handle.connection_id(), 7u);
    server.send_stream_data(handle.id(), std::string_view{"raw"});
    EXPECT_EQ(raw->sent_connection_id, 7u) << "a single-argument send addresses the sole peer";
    EXPECT_EQ(raw->sent_stream_bytes, 8u);

    connected(9);
    EXPECT_THROW((void) server.open_bidirectional_stream_session(), std::runtime_error) << "two peers: connection 0 is ambiguous";
    auto *explicit_session = server.open_bidirectional_stream_session(9);
    ASSERT_NE(explicit_session, nullptr);
    EXPECT_EQ(raw->last_open_connection_id, 9u);
    EXPECT_EQ(explicit_session->connection_id(), 9u);

    closed(7);
    EXPECT_EQ(server.open_unidirectional_stream().connection_id(), 9u) << "the survivor is the sole peer again";
    closed(9);
    EXPECT_THROW((void) server.open_unidirectional_stream(), std::runtime_error) << "no connected peer to open on";
    EXPECT_TRUE(server.is_open());
}

/**
 * @test A connector local stream session can publish and flush (unidirectional)
 * @brief Same publish/flush contract on the connector role with a unidirectional stream.
 */
TEST(QuicAdapterConnector, LocalStreamSessionCanPublishAndFlush) {
    FakeQuicBackend  *raw = nullptr;
    SessionQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    auto *session = client.open_unidirectional_stream_session();
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->connection_id(), 0u);
    EXPECT_EQ(session->id(), 2u);

    session->publish(std::string_view{"client-data", 11});
    EXPECT_TRUE(client.flush_stream_session(session->id()));

    EXPECT_EQ(raw->open_uni_calls, 1);
    EXPECT_EQ(raw->send_stream_data_calls, 1);
    EXPECT_EQ(raw->sent_connection_id, 0u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_EQ(raw->sent_stream_bytes, 11u);
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_EQ(session->pendingWrite(), 0u);
}

/**
 * @test Connector convenience overloads target an explicit connection and finish sends FIN
 * @brief Opening a session on connection 42 routes the open to the backend with that id, the session is
 *        reachable by both single- and two-arg lookups, flush sends the body, finish sends a FIN, and a
 *        flush/finish against a wrong connection returns false.
 */
TEST(QuicAdapterConnector, StreamSessionConvenienceOverloadsUseExplicitConnection) {
    FakeQuicBackend  *raw = nullptr;
    SessionQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    auto *session = client.open_bidirectional_stream_session(42);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(raw->last_open_connection_id, 42u);
    EXPECT_EQ(session->connection_id(), 42u);
    EXPECT_EQ(session->id(), 0u);
    EXPECT_EQ(client.stream_session(session->id()), session);
    EXPECT_EQ(client.stream_session(42, session->id()), session);

    session->publish(std::string_view{"client", 6});
    EXPECT_TRUE(client.flush_stream_session(42, session->id()));
    EXPECT_EQ(raw->send_stream_data_calls, 1);
    EXPECT_EQ(raw->sent_connection_id, 42u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_EQ(raw->sent_stream_bytes, 6u);
    EXPECT_FALSE(raw->sent_stream_fin);

    EXPECT_TRUE(client.finish_stream_session(session->id()));
    EXPECT_EQ(raw->send_stream_data_calls, 2);
    EXPECT_EQ(raw->sent_connection_id, 42u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_TRUE(raw->sent_stream_fin);

    EXPECT_FALSE(client.flush_stream_session(99, session->id()));
    EXPECT_FALSE(client.finish_stream_session(99, session->id()));
}

/**
 * @test Server convenience overloads target an explicit connection and finish sends FIN
 * @brief The server-role counterpart of the connector overload test (unidirectional, connection 77).
 */
TEST(QuicAdapterServer, StreamSessionConvenienceOverloadsUseExplicitConnection) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    tell_connected(server, *raw, {77});

    auto *session = server.open_unidirectional_stream_session(77);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(raw->last_open_connection_id, 77u);
    EXPECT_EQ(raw->open_uni_calls, 1);
    EXPECT_EQ(session->connection_id(), 77u);
    EXPECT_EQ(session->id(), 3u) << "a server's unidirectional stream is a server-initiated id";
    EXPECT_EQ(server.stream_session(session->id()), session);
    EXPECT_EQ(server.stream_session(77, session->id()), session);

    session->publish(std::string_view{"server", 6});
    server.flush_stream_session(*session);
    EXPECT_EQ(raw->send_stream_data_calls, 1);
    EXPECT_EQ(raw->sent_connection_id, 77u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_EQ(raw->sent_stream_bytes, 6u);
    EXPECT_FALSE(raw->sent_stream_fin);

    server.finish_stream_session(*session);
    EXPECT_EQ(raw->send_stream_data_calls, 2);
    EXPECT_EQ(raw->sent_connection_id, 77u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_TRUE(raw->sent_stream_fin);
}

/**
 * @test finish on a populated local stream session flushes the body THEN sends FIN
 * @brief A published-but-unflushed session, when finished, emits two send_stream_data calls: the buffered
 *        body, then the empty FIN frame.
 */
TEST(QuicAdapterServer, FinishLocalStreamSessionFlushesAndSendsFin) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    tell_connected(server, *raw, {42});

    auto *session = server.open_bidirectional_stream_session(42);
    ASSERT_NE(session, nullptr);
    session->publish(std::string_view{"done", 4});

    EXPECT_TRUE(server.finish_stream_session(42, session->id()));

    EXPECT_EQ(raw->send_stream_data_calls, 2);
    EXPECT_EQ(raw->sent_connection_id, 42u);
    EXPECT_EQ(raw->sent_stream_id, session->id());
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_TRUE(raw->sent_stream_fin);
    EXPECT_EQ(session->pendingWrite(), 0u);
}

/**
 * @test flush / finish of an unknown stream session return false without touching the backend
 * @brief The two missing-id probes (formerly `FlushMissingStreamSessionReturnsFalse` /
 *        `FinishMissingStreamSessionReturnsFalse`, structurally identical) folded into one body — both
 *        return false and emit zero send_stream_data calls.
 */
TEST(QuicAdapterServer, FlushAndFinishMissingStreamSessionReturnFalse) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    EXPECT_FALSE(server.flush_stream_session(777, 888));
    EXPECT_FALSE(server.finish_stream_session(777, 888));
    EXPECT_EQ(raw->send_stream_data_calls, 0);
}

// =============================================================================
// SESSION-MAP KEYING
// =============================================================================

/**
 * @test An ambiguous stream-id lookup returns null until the connection is named
 * @brief Two sessions on different connections share stream id 10; the single-arg lookup is ambiguous
 *        (null) while the two-arg lookups resolve, and the ambiguous flush is rejected.
 */
TEST(QuicAdapterServer, AmbiguousStreamIdLookupReturnsNullUntilConnectionIsSpecified) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *first  = server.register_stream_session(1, 10);
    auto *second = server.register_stream_session(2, 10);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    EXPECT_EQ(server.stream_session(10), nullptr) << "ambiguous stream-id must resolve to null";
    EXPECT_EQ(server.stream_session(1, 10), first);
    EXPECT_EQ(server.stream_session(2, 10), second);
    EXPECT_FALSE(server.flush_stream_session(10));
    EXPECT_TRUE(server.flush_stream_session(1, 10));

    const auto &const_server = server;
    EXPECT_EQ(const_server.sessions().size(), 2u);
    EXPECT_EQ(const_server.session_count(), 2u);
}

/**
 * @test Re-registering an existing session is idempotent, also at or above the session cap
 * @brief register_stream_session of an existing key returns the same pointer before AND after the cap
 *        is reached or lowered below the map size; only a NEW key is rejected (null), and a lookup never
 *        re-runs the creation hook. The cap admits streams; it never refuses one it already admitted
 *        (Huly QB-329: the size test used to run before the existing-key lookup).
 */
TEST(QuicAdapterServer, ExistingSessionLookupAndSessionCapRejection) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *first  = server.register_stream_session(3, 12);
    auto *second = server.register_stream_session(3, 16);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    EXPECT_EQ(server.register_stream_session(3, 12), first) << "re-registering an existing key is idempotent";
    server.set_max_sessions(2);
    EXPECT_EQ(server.register_stream_session(3, 12), first) << "a full session map still resolves an admitted key";
    EXPECT_EQ(server.register_stream_session(3, 13), nullptr) << "a full session map rejects new keys";
    server.set_max_sessions(1);
    EXPECT_EQ(server.register_stream_session(3, 16), second) << "a cap lowered below the map size keeps admitted keys";
    EXPECT_EQ(server.register_stream_session(3, 13), nullptr);
    EXPECT_EQ(server.session_count(), 2u);
    EXPECT_EQ(server.stream_sessions, 2) << "a lookup must not run the creation hook again";
    EXPECT_EQ(server.max_sessions(), 1u);
}

/**
 * @test A connection close clears only that connection's sessions and keeps the listener open
 * @brief Two sessions on connection 1 and 2 over stream 10; closing connection 1 (with another active
 *        connection still up) removes only session(1,10), keeps session(2,10), keeps the listener in the
 *        connected state, and fires on(connection_closed) with the typed reason.
 */
TEST(QuicAdapterServer, ConnectionCloseClearsOnlyMatchingServerSessions) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *first  = server.register_stream_session(1, 10);
    auto *second = server.register_stream_session(2, 10);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(server.stream_sessions, 2);

    raw->stats.active_connections = 1;
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         1,
         0,
         55,
         "first closed",
         {},
         qb::io::quic::disconnect_reason::application_close});

    server.poll();

    EXPECT_TRUE(server.is_open());
    EXPECT_EQ(server.current_state(), State::connected);
    EXPECT_EQ(server.closed, 1);
    EXPECT_EQ(server.last_close_reason, qb::io::quic::disconnect_reason::application_close);
    EXPECT_EQ(server.stream_session(1, 10), nullptr);
    EXPECT_EQ(server.stream_session(2, 10), second);
    EXPECT_EQ(server.session_count(), 1u);
}

/**
 * @test Closing the last connection leaves the listener open and reverted to listening
 * @brief With no remaining active connections, the close clears the last session and the endpoint falls
 *        back to the listening state (the UDP listener stays up).
 */
TEST(QuicAdapterServer, ConnectionCloseWithoutRemainingConnectionsKeepsListenerOpen) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(7, 11), nullptr);

    raw->stats.active_connections = 0;
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         7,
         0,
         0,
         "last client closed",
         {},
         qb::io::quic::disconnect_reason::idle_timeout});

    server.poll();

    EXPECT_TRUE(server.is_open());
    EXPECT_EQ(server.current_state(), State::listening);
    EXPECT_EQ(server.closed, 1);
    EXPECT_EQ(server.last_close_reason, qb::io::quic::disconnect_reason::idle_timeout);
    EXPECT_EQ(server.session_count(), 0u);
}

/**
 * @test Remote stream data feeds the session, extends credit, and flushes the response
 * @brief The full server round-trip: a remote 4-byte "ping" creates an EchoQuicStreamSession, the
 *        EchoQuicProtocol consumes it and publishes "ack!", the handler extends exactly 4 bytes of credit
 *        and flushes the 4-byte response — all asserted against the backend's captured args.
 */
TEST(QuicAdapterServer, RemoteStreamDataFeedsSessionExtendsCreditAndFlushesResponse) {
    FakeQuicBackend *raw = nullptr;
    EchoQuicServer   server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = 9;
    data.stream_id     = 1;
    data.payload       = {std::byte{'p'}, std::byte{'i'}, std::byte{'n'}, std::byte{'g'}};
    raw->queued_events.push_back(std::move(data));

    server.poll();

    auto *session = server.stream_session(9, 1);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(server.sessions, 1);
    EXPECT_EQ(server.stream_data_events, 1);
    EXPECT_EQ(session->messages, 1);
    EXPECT_EQ(session->received, "ping");
    EXPECT_EQ(session->pendingRead(), 0u);
    EXPECT_EQ(session->pendingWrite(), 0u);

    EXPECT_EQ(raw->extend_stream_credit_calls, 1);
    EXPECT_EQ(raw->extended_stream_id, 1u);
    EXPECT_EQ(raw->extended_bytes, 4u);
    EXPECT_EQ(raw->send_stream_data_calls, 1);
    EXPECT_EQ(raw->sent_connection_id, 9u);
    EXPECT_EQ(raw->sent_stream_id, 1u);
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
}

/**
 * @test A remote FIN is delivered then the session is unregistered
 * @brief After the data + stream_closed(finished) burst, the data was processed once and the session is
 *        gone from the map (session_count drops to 0).
 */
TEST(QuicAdapterServer, RemoteStreamFinIsDeliveredAndThenSessionIsUnregistered) {
    FakeQuicBackend *raw = nullptr;
    EchoQuicServer   server{make_fake(raw)};

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = 9;
    data.stream_id     = 1;
    data.payload       = {std::byte{'d'}, std::byte{'o'}, std::byte{'n'}, std::byte{'e'}};
    data.error_code    = 1;
    raw->queued_events.push_back(std::move(data));

    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::stream_closed,
         9,
         1,
         0,
         {},
         {},
         qb::io::quic::disconnect_reason::none,
         qb::io::quic::stream_close_reason::finished});

    server.poll();

    EXPECT_EQ(server.stream_data_events, 1);
    EXPECT_EQ(server.stream_session(9, 1), nullptr);
    EXPECT_EQ(server.session_count(), 0u);
    EXPECT_EQ(raw->extend_stream_credit_calls, 1);
    EXPECT_EQ(raw->send_stream_data_calls, 1);
}

/**
 * @test The session cap resets an extra remote stream, never a stream it already admitted
 * @brief With set_max_sessions(1), a client-initiated stream admitted by stream_started fills the single
 *        slot before its first byte; each of its later chunks still reaches the same session (no reset),
 *        while a second remote stream is rejected, reset with the rejection code 1 and kept out of the map
 *        (Huly QB-329: every chunk of an admitted stream used to be refused, then reset, once the map was
 *        full).
 */
TEST(QuicAdapterServer, StreamSessionCapRejectsExtraRemoteStreamsAndResetsStream) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};

    server.set_max_sessions(1);
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    // Stream 0 is client-initiated, so remote for the server: stream_started admits it.
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 7, 0, 0, {}, {}});
    const auto chunk = [&](std::uint64_t stream_id, char byte) {
        qb::io::quic::backend_event data;
        data.type          = qb::io::quic::backend_event::kind::stream_data;
        data.connection_id = 7;
        data.stream_id     = stream_id;
        data.payload.push_back(static_cast<std::byte>(byte));
        raw->queued_events.push_back(std::move(data));
    };
    chunk(0, 'a');
    chunk(0, 'b');
    chunk(4, 'x');
    chunk(0, 'c');

    server.poll();

    EXPECT_EQ(server.stream_started, 1);
    EXPECT_EQ(server.stream_sessions, 1);
    EXPECT_EQ(server.received, "abc") << "every chunk of the admitted stream must reach the server";
    EXPECT_EQ(server.session_count(), 1u);
    auto *admitted = server.stream_session(7, 0);
    ASSERT_NE(admitted, nullptr);
    EXPECT_EQ(admitted->pendingRead(), 3u);
    EXPECT_EQ(server.stream_session(7, 4), nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "only the stream the cap refused is reset";
    EXPECT_EQ(raw->reset_stream_id, 4u);
    EXPECT_EQ(raw->reset_stream_code, 1u);
}

namespace quic_adapter_test {

// A server whose stream-session creation hook is user code with the registry's whole owner-thread
// API: it can refuse the session it is handed (unregister it, or clear the registry) or remove an
// unrelated one (Huly QB-331).
class RemovingHookQuicServer : public qb::io::async::quic::server<RemovingHookQuicServer, qb::io::test::DummyQuicStreamSession> {
public:
    using server::server;

    enum class action { keep, unregister_self, clear_all, unregister_other, replace_self };

    action                                              on_create           = action::keep;
    std::uint64_t                                       other_connection_id = 0;
    std::uint64_t                                       other_stream_id     = 0;
    int                                                 created             = 0;
    std::vector<qb::io::test::DummyQuicStreamSession *> seen;
    std::string                                         received;

    void
    on(qb::io::test::DummyQuicStreamSession &session) {
        ++created;
        seen.push_back(&session);
        if (on_create == action::unregister_self)
            unregisterSession(session.connection_id(), session.id());
        else if (on_create == action::clear_all)
            clearSessions();
        else if (on_create == action::unregister_other)
            unregisterSession(other_connection_id, other_stream_id);
        else if (on_create == action::replace_self) {
            on_create = action::keep;
            unregisterSession(session.connection_id(), session.id());
            (void) register_stream_session(session.connection_id(), session.id());
        }
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        received.append(ev.payload.data(), ev.payload.size());
    }
};

} // namespace quic_adapter_test

/**
 * @test A creation hook that removes its new session makes registration report no session
 * @brief register_stream_session and open_*_stream_session return what the registry holds once the
 *        hook returns: nullptr when the hook unregistered the new session or cleared the registry
 *        (never a pointer to the local owner about to be destroyed), the live session when the hook
 *        kept it or removed an unrelated one, and the replacement when the hook installed another
 *        session under the same key (Huly QB-331).
 */
TEST(QuicAdapterServer, CreationHookRemovalMakesRegistrationReportNoSession) {
    using Server         = quic_adapter_test::RemovingHookQuicServer;
    FakeQuicBackend *raw = nullptr;
    Server           server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {42});

    server.on_create = Server::action::unregister_self;
    EXPECT_EQ(server.register_stream_session(5, 0), nullptr) << "a refused session must not be reported as registered";
    EXPECT_EQ(server.open_bidirectional_stream_session(42), nullptr);
    server.on_create = Server::action::clear_all;
    EXPECT_EQ(server.register_stream_session(5, 4), nullptr);
    EXPECT_EQ(server.session_count(), 0u);

    server.on_create = Server::action::keep;
    auto *kept       = server.register_stream_session(9, 4);
    ASSERT_NE(kept, nullptr);
    server.on_create           = Server::action::unregister_other;
    server.other_connection_id = 9;
    server.other_stream_id     = 4;
    auto *admitted             = server.register_stream_session(5, 8);
    ASSERT_NE(admitted, nullptr) << "removing an unrelated session leaves the new one admitted";
    EXPECT_EQ(server.stream_session(5, 8), admitted);
    EXPECT_EQ(admitted->connection_id(), 5u);
    EXPECT_EQ(server.stream_session(9, 4), nullptr);
    EXPECT_EQ(server.session_count(), 1u);

    server.on_create  = Server::action::replace_self;
    auto *replacement = server.register_stream_session(5, 12);
    ASSERT_EQ(server.seen.size(), 7u);
    EXPECT_EQ(replacement, server.seen.back()) << "the session installed by the hook is the stream's session";
    EXPECT_EQ(server.stream_session(5, 12), replacement);
    EXPECT_EQ(server.session_count(), 2u);
    EXPECT_EQ(server.created, 7);
}

/**
 * @test Stream data whose session the creation hook removed is refused, never fed to a missing session
 * @brief The remote data path admits a session, runs the hook, then feeds it. A hook that unregisters
 *        the new session or clears the registry refuses the stream: it is reset with the rejection
 *        code 1 and no data is delivered, exactly as for a capped stream. A hook that removes an
 *        unrelated session leaves the new one fed (Huly QB-331: the feed used to re-look the session up
 *        after the hook and dereference the empty result).
 */
TEST(QuicAdapterServer, CreationHookRemovalRefusesStreamDataInsteadOfFeedingAMissingSession) {
    using Server         = quic_adapter_test::RemovingHookQuicServer;
    FakeQuicBackend *raw = nullptr;
    Server           server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    const auto data = [&](std::uint64_t connection_id, std::uint64_t stream_id, char byte) {
        qb::io::quic::backend_event event;
        event.type          = qb::io::quic::backend_event::kind::stream_data;
        event.connection_id = connection_id;
        event.stream_id     = stream_id;
        event.payload.push_back(static_cast<std::byte>(byte));
        raw->queued_events.push_back(std::move(event));
        server.poll();
    };

    server.on_create = Server::action::unregister_self;
    data(5, 0, 'a');
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(raw->reset_stream_code, 1u);

    server.on_create = Server::action::clear_all;
    data(5, 4, 'b');
    EXPECT_EQ(raw->reset_stream_calls, 2);
    EXPECT_EQ(raw->reset_stream_id, 4u);
    EXPECT_EQ(server.received, "") << "a refused stream delivers nothing";
    EXPECT_EQ(server.session_count(), 0u);

    server.on_create = Server::action::keep;
    ASSERT_NE(server.register_stream_session(9, 4), nullptr);
    server.on_create           = Server::action::unregister_other;
    server.other_connection_id = 9;
    server.other_stream_id     = 4;
    data(5, 8, 'c');
    // The unrelated session dies unregistered -- nobody else held it --, its own stream left unended: reset after the
    // drain (Huly QB-1283). The new stream is not refused.
    EXPECT_EQ(raw->reset_stream_calls, 3) << "removing an unrelated session refused the new stream, or left its own unended";
    EXPECT_EQ(raw->reset_connection_id, 9u) << "removing an unrelated session must not refuse the new stream";
    EXPECT_EQ(raw->reset_stream_id, 4u) << "removing an unrelated session must not refuse the new stream";
    EXPECT_EQ(server.received, "c");
    auto *fed = server.stream_session(5, 8);
    ASSERT_NE(fed, nullptr);
    EXPECT_EQ(fed->pendingRead(), 1u);
    EXPECT_EQ(server.stream_session(9, 4), nullptr);
}

// =============================================================================
// A STREAM SESSION'S HANDLER THAT THROWS (Huly QB-1283)
// =============================================================================

namespace quic_adapter_test {

std::vector<int> quic_ended;                     ///< the reason each throwing-harness session ended with, in order
std::vector<int> quic_ended_serials;             ///< which session (its serial) was told, in order
std::vector<int> quic_destroyed_serials;         ///< the throwing-harness sessions destroyed, by serial
int              quic_eos                   = 0; ///< `on(event::eos)` told to the throwing-harness sessions
int              quic_eos_after_destruction = 0; ///< ... to one destroyed before (a use after free)
int              quic_serials               = 0; ///< the last serial handed out
int              quic_frames                = 0; ///< frames the throwing-harness sessions' handler was handed
class ThrowingQuicStreamSession;
/// Run from a throwing-harness session's on(event::eos), when set: a test's own step there.
std::function<void(ThrowingQuicStreamSession &)> quic_eos_hook;
/// Run from a throwing-harness session's on(event::disconnected), once its end is recorded, when set.
std::function<void(ThrowingQuicStreamSession &)> quic_disconnected_hook;
/// Run first from a throwing-harness session's frame handler, when set: true when it took the frame.
std::function<bool(ThrowingQuicStreamSession &, std::string const &)> quic_frame_hook;

void
reset_quic_witnesses() {
    quic_ended.clear();
    quic_ended_serials.clear();
    quic_destroyed_serials.clear();
    quic_eos                   = 0;
    quic_eos_after_destruction = 0;
    quic_frames                = 0;
    quic_eos_hook              = nullptr;
    quic_frame_hook            = nullptr;
    quic_disconnected_hook     = nullptr;
}

/// A stream session whose 4-byte frames go to its own handler: it answers "ack!", and a frame "boom" makes it throw
/// after answering. Its on(eos) throws when asked. It declares a `disconnect()` of its own, which hides the io's
/// `disconnect(int)`: what the registry ends it with must be the base's.
class ThrowingQuicStreamSession : public qb::io::use<ThrowingQuicStreamSession>::quic::session {
public:
    using Base = qb::io::use<ThrowingQuicStreamSession>::quic::session;

    explicit ThrowingQuicStreamSession(std::uint64_t stream_id)
        : Base(stream_id)
        , serial(++quic_serials) {}
    ~ThrowingQuicStreamSession() noexcept {
        quic_destroyed_serials.push_back(serial);
    }

    struct frame {
        std::string text;
    };

    int  serial;
    bool throw_in_eos = false;

    void
    disconnect() noexcept {
        Base::disconnect(static_cast<int>(qb::io::async::event::disconnect_reason::user_initiated));
    }

    void
    on(frame &&f) {
        ++quic_frames;
        if (quic_frame_hook && quic_frame_hook(*this, f.text))
            return;
        if (f.text == "end!") { // to end once nothing is left to deliver
            close_after_deliver();
            return;
        }
        publish("ack!", std::size_t{4});
        if (f.text == "bye!") // to end once its answer is delivered
            close_after_deliver();
        if (f.text == "boom")
            throw std::runtime_error("quic stream session: on(frame) threw");
    }
    void
    on(qb::io::async::event::eos &&) {
        ++quic_eos;
        if (std::find(quic_destroyed_serials.begin(), quic_destroyed_serials.end(), serial) != quic_destroyed_serials.end())
            ++quic_eos_after_destruction;
        if (quic_eos_hook)
            quic_eos_hook(*this);
        if (throw_in_eos)
            throw std::runtime_error("quic stream session: on(eos) threw");
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        quic_ended.push_back(event.reason);
        quic_ended_serials.push_back(serial);
        if (quic_disconnected_hook)
            quic_disconnected_hook(*this);
    }
};

class ThrowingQuicProtocol : public qb::io::async::AProtocol<ThrowingQuicStreamSession> {
public:
    explicit ThrowingQuicProtocol(ThrowingQuicStreamSession &session) noexcept
        : AProtocol(session) {}

    std::size_t
    getMessageSize() noexcept final {
        return _io.pendingRead() >= 4 ? 4 : 0;
    }
    void
    onMessage(std::size_t size) final {
        _io.on(ThrowingQuicStreamSession::frame{std::string(_io.in().begin(), size)});
    }
    void
    reset() noexcept final {}
};

/// The role-generic part of the two harnesses below: the creation hook installs the protocol, and throws for one
/// stream when asked (once when `throw_once`); the stream_data hook records what reached it and, asked, finishes the
/// stream it came on.
template <typename Endpoint>
struct ThrowingHooks {
    static constexpr std::uint64_t kNone = ~std::uint64_t{0};

    std::uint64_t hook_throws_for       = kNone;
    bool          throw_once            = false;
    std::uint64_t eos_throws_for        = kNone;
    bool          finish_on_data        = false;
    bool          throw_on_ack          = false; ///< the next stream_data_acked's handler throws
    bool          open_on_data          = false; ///< the stream_data hook opens a bidirectional session on connection 42, once
    bool          send_in_hook          = false; ///< the creation hook sends on its session's stream (the server's)
    bool          unregister_after_send = false; ///< having sent, the creation hook unregisters its session (the server's)
    bool          throw_after_send      = false; ///< having sent, the creation hook throws (the server's)
    bool          ended_after_open      = false; ///< whether that stream was remembered as ended right after its open
    std::size_t   read_cap              = 0;     ///< the sessions' read-buffer bound, when set
    int           hooks                 = 0;
    int           acks                  = 0;
    std::string   received;
    std::vector<std::shared_ptr<ThrowingQuicStreamSession>>                    kept;     ///< sessions the test holds past their registry
    std::function<void(qb::io::async::quic::event::stream_data_acked const &)> ack_step; ///< a test's own step, first in acked()

    void
    created(ThrowingQuicStreamSession &session) {
        ++hooks;
        if (read_cap)
            session.set_max_read_buffer_size(read_cap);
        session.switch_protocol<ThrowingQuicProtocol>(session);
        session.throw_in_eos = session.id() == eos_throws_for;
        if (session.id() == hook_throws_for) {
            if (throw_once)
                hook_throws_for = kNone;
            throw std::runtime_error("quic endpoint: on(StreamSession&) threw");
        }
    }
    void
    data(Endpoint &endpoint, qb::io::async::quic::event::stream_data const &ev) {
        received.append(ev.payload.data(), ev.payload.size());
        if (finish_on_data)
            static_cast<void>(endpoint.finish_stream_session(ev.connection_id, ev.id));
        if (std::exchange(open_on_data, false)) {
            static_cast<void>(endpoint.open_bidirectional_stream_session(42)); // the fake opens bidirectional stream 0
            ended_after_open = endpoint.__is_ended_stream__(42, 0);
        }
    }
    void
    acked(qb::io::async::quic::event::stream_data_acked const &ev) {
        ++acks;
        if (ack_step)
            ack_step(ev);
        if (std::exchange(throw_on_ack, false))
            throw std::runtime_error("quic endpoint: on(stream_data_acked) threw");
    }
};

class ThrowingQuicServer
    : public qb::io::async::quic::server<ThrowingQuicServer, ThrowingQuicStreamSession>
    , public ThrowingHooks<ThrowingQuicServer> {
public:
    using server::server;

    /// feed_stream_data() called directly, as a facade of one's own calls it: the facades drop an ended stream before.
    bool
    feed(qb::io::async::quic::event::stream_data const &ev) {
        return feed_stream_data(ev);
    }
    /// __admit_stream_data__() called directly, outside any dispatch, as a facade of one's own may call it.
    bool
    admit(qb::io::async::quic::event::stream_data const &ev) {
        return __admit_stream_data__(*this, ev, server_role());
    }
    /// The same, its credit counted.
    bool
    feed_crediting(qb::io::async::quic::event::stream_data const &ev, std::uint64_t &credited) {
        return feed_stream_data(ev, [&credited](std::uint64_t, std::uint64_t, std::uint64_t bytes) { credited += bytes; });
    }

    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
        if (!send_in_hook)
            return;
        send_stream_data(session.connection_id(), session.id(), std::string_view{"hi!!"});
        if (unregister_after_send)
            unregisterSession(session.connection_id(), session.id());
        if (throw_after_send)
            throw std::runtime_error("quic endpoint: on(StreamSession&) threw after its send");
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        data(*this, ev);
    }
    void
    on(qb::io::async::quic::event::stream_data_acked const &ev) {
        acked(ev);
    }
};

class ThrowingQuicConnector
    : public qb::io::async::quic::connector<ThrowingQuicConnector, ThrowingQuicStreamSession>
    , public ThrowingHooks<ThrowingQuicConnector> {
public:
    using connector::connector;

    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        data(*this, ev);
    }
    void
    on(qb::io::async::quic::event::stream_data_acked const &ev) {
        acked(ev);
    }
};

class ServedQuicServer;

/// A server-associated stream session (`quic::client<Derived, Server>`): its dispose() hands it back to its server,
/// which forgets it -- the last owner may be the registry.
class ServedQuicSession : public qb::io::use<ServedQuicSession>::quic::client<ServedQuicServer> {
public:
    using Base = qb::io::use<ServedQuicSession>::quic::client<ServedQuicServer>;

    ServedQuicSession(ServedQuicServer &server, std::uint64_t stream_id)
        : Base(server, stream_id)
        , serial(++quic_serials) {}

    int serial;

    void
    on(qb::io::async::event::disconnected &&event) {
        quic_ended.push_back(event.reason);
        quic_ended_serials.push_back(serial);
    }
};

class ServedQuicServer : public qb::io::async::quic::server<ServedQuicServer, ServedQuicSession> {
public:
    using server::server;

    bool        replace_then_throw = false;
    bool        remove_then_throw  = false;
    bool        end_then_throw     = false;
    std::size_t read_cap           = 0; ///< the sessions' read-buffer bound, when set
    int         hooks              = 0;

    void
    on(ServedQuicSession &session) {
        ++hooks;
        if (read_cap)
            session.set_max_read_buffer_size(read_cap);
        if (end_then_throw) {
            end_then_throw = false;
            static_cast<ServedQuicSession::base_io_t &>(session).disconnect(9); // ends it with a code of its own
            throw std::runtime_error("quic server: on(StreamSession&) threw after ending its session");
        }
        if (remove_then_throw) {
            remove_then_throw = false;
            unregisterSession(session.connection_id(), session.id()); // the hook removes it, then throws
            throw std::runtime_error("quic server: on(StreamSession&) threw after removing its session");
        }
        if (!replace_then_throw)
            return;
        replace_then_throw = false;
        unregisterSession(session.connection_id(), session.id());
        static_cast<void>(register_stream_session(session.connection_id(), session.id())); // its hook keeps it
        throw std::runtime_error("quic server: on(StreamSession&) threw after installing a replacement");
    }
};

class OwnReasonQuicServer;

/// A stream session that declares a `disconnection_reason()` of its own, which says something else than its io's: what
/// the registry reads and ends it by must be its io base's.
class OwnReasonQuicSession : public qb::io::use<OwnReasonQuicSession>::quic::session {
public:
    using Base = qb::io::use<OwnReasonQuicSession>::quic::session;
    using Base::Base;

    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return 42;
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        quic_ended.push_back(event.reason);
    }
};

/// Its creation hook throws.
class OwnReasonQuicServer : public qb::io::async::quic::server<OwnReasonQuicServer, OwnReasonQuicSession> {
public:
    using server::server;

    void
    on(OwnReasonQuicSession &) {
        throw std::runtime_error("quic server: on(StreamSession&) threw");
    }
};

void
queue_stream_data(FakeQuicBackend &backend, std::uint64_t connection_id, std::uint64_t stream_id, std::string_view bytes, bool fin = false) {
    qb::io::quic::backend_event event;
    event.type          = qb::io::quic::backend_event::kind::stream_data;
    event.connection_id = connection_id;
    event.stream_id     = stream_id;
    event.error_code    = fin ? 1 : 0; // the endpoint reads a non-zero code as the end of the peer's half
    for (const char c : bytes)
        event.payload.push_back(static_cast<std::byte>(c));
    backend.queued_events.push_back(std::move(event));
}

void
queue_stream_closed(FakeQuicBackend &backend, std::uint64_t connection_id, std::uint64_t stream_id, qb::io::quic::stream_close_reason why,
                    bool one_half = false) {
    backend.queued_events.push_back(
        {qb::io::quic::backend_event::kind::stream_closed,
         connection_id,
         stream_id,
         0,
         {},
         {},
         qb::io::quic::disconnect_reason::none,
         why,
         one_half});
}

} // namespace quic_adapter_test

/**
 * @test A stream session whose handler throws ends, disposed of, its stream reset (Huly QB-1283)
 * @brief The session's frame handler answers, then throws. It ran under buffered_io's noexcept process_input(), and
 *        the process terminated. Now the session ends with handler_error: it is disposed of (on(disconnected) reads -4)
 *        and its stream reset with code 1 -- what it had queued dropped, as an abort drops it, and no on(eos) told it;
 *        with the output queued it stayed registered, its stream open, never told it had ended. The next stream of the
 *        same batch is served. The endpoint's own on(stream_data) is not told the data the session ended on (it was
 *        when the session had published first, and not otherwise).
 */
TEST(QuicAdapterServer, AStreamSessionWhoseHandlerThrowsEndsAndItsStreamIsReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayboom");
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "ping");
    server.poll();

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4})) << "the session whose handler threw did not end with handler_error";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the ended session's stream was not reset";
    EXPECT_EQ(raw->reset_connection_id, 5u);
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(raw->reset_stream_code, 1u);
    // Disposed of; the backend reports its stream closed on its own connection, in the same poll: the registry forgets
    // the session there, and the stream's end with it.
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the ended session outlived its stream's close";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "the end of a stream that closed was kept";
    EXPECT_EQ(raw->send_stream_data_calls, 1) << "only the next stream's answer is handed over: the ended session's is dropped";
    EXPECT_EQ(quic_adapter_test::quic_eos, 1) << "on(eos) was told to the ended session";
    auto *next = server.stream_session(5, 4);
    ASSERT_NE(next, nullptr) << "the next stream of the batch was not served";
    EXPECT_EQ(next->pendingWrite(), 0u);
    EXPECT_EQ(server.received, "ping") << "the endpoint was told the data the session ended on";
}

/**
 * @test A session disposed of is never handed over again (Huly QB-1283)
 * @brief The ended session stays registered (`quic::session`, no server owns it) until the backend reports its stream
 *        closed. Finishing it, or more data for its stream -- an event the backend had queued before the reset --, must
 *        not tell it on(eos) after on(disconnected), nor reset its stream a second time, nor send a FIN, nor reach the
 *        endpoint's on(stream_data) (the data once reset the stream again).
 */
TEST(QuicAdapterServer, ADisposedStreamSessionIsNotHandedOverAgain) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.finish_on_data = true;
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto held = server.session_handle(5, 0); // the application holds it past its registry

    // "more": an event the backend had queued for the stream before its reset -- the same batch.
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "boom");
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4}));
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the disposed session's stream was reset again";
    EXPECT_EQ(raw->send_stream_data_calls, 0) << "a FIN or output went out for a disposed session";
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_EQ(quic_adapter_test::quic_eos, 0) << "on(eos) was told after on(disconnected)";
    EXPECT_EQ(server.received, "") << "more data for the ended stream reached the endpoint";
    EXPECT_EQ(server.hooks, 1) << "more data for the ended stream admitted a new session";
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the registry kept the session past its stream's close";

    EXPECT_FALSE(server.finish_stream_session(*held)) << "finishing a disposed session said it finished its stream";
    EXPECT_FALSE(server.flush_stream_session(*held)) << "flushing a disposed session said it goes on";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "a disposed session's stream was reset again";
    EXPECT_FALSE(raw->sent_stream_fin) << "a FIN went out for a disposed session";
    EXPECT_EQ(quic_adapter_test::quic_ended.size(), 1u) << "a disposed session was told again";

    // The stream closed: its key is forgotten, and a new stream of that number is served.
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    EXPECT_EQ(server.hooks, 2) << "a stream closed and opened again under its number was refused";
}

/**
 * @test close_after_deliver() on a QUIC stream session delivers its output, then finishes its stream (FIN)
 * @brief The hand-over never honoured close_after_deliver() -- the session stayed registered, its stream
 *        open -- and as a disconnect() aborts, no "deliver, then end" was left on a QUIC stream. A session
 *        its own protocol ends (protocol_error) is ended as io<>'s write pass ends a connection once its output is
 *        flushed: what it published is delivered, it is told on(eos), its stream finished -- never reset -- with or
 *        without output left to deliver.
 */
TEST(QuicAdapterServer, CloseAfterDeliverDeliversThenFinishesTheStream) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "bye!"); // answers, then asks to end
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a session that asked to end once delivered was reset";
    EXPECT_EQ(raw->send_stream_data_calls, 2) << "its answer, then the FIN";
    EXPECT_TRUE(raw->sent_stream_fin) << "the stream was not finished";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1}));
    EXPECT_EQ(quic_adapter_test::quic_eos, 1);

    quic_adapter_test::queue_stream_data(*raw, 5, 4, "end!"); // nothing left to deliver
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a session that asked to end with nothing to deliver was reset";
    EXPECT_EQ(raw->send_stream_data_calls, 3) << "the FIN alone";
    EXPECT_TRUE(raw->sent_stream_fin);
    EXPECT_EQ(raw->sent_stream_id, 4u);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1, -1}));
}

/**
 * @test A stream the application opens, whose session is refused, is reset -- not left open with its id lost
 * @brief open_*_stream_session() opened the backend stream, then registered its session; refused -- its
 *        creation hook threw, or the cap is reached --, it returned nullptr and left the stream open, its id known to
 *        nobody, one of the peer's stream credits held for good.
 */
TEST(QuicAdapterServer, AStreamTheApplicationOpensWhoseSessionIsRefusedIsReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {42, 43});

    server.hook_throws_for = 0; // the fake backend opens bidirectional stream 0
    EXPECT_EQ(server.open_bidirectional_stream_session(42), nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream its refused session was opened for was left open";
    EXPECT_EQ(raw->reset_stream_id, 0u);

    server.hook_throws_for = quic_adapter_test::ThrowingHooks<quic_adapter_test::ThrowingQuicServer>::kNone;
    ASSERT_NE(server.open_bidirectional_stream_session(43), nullptr); // one session held
    server.set_max_sessions(1);                                       // the cap reached: the next session is refused
    EXPECT_EQ(server.open_unidirectional_stream_session(43), nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 2) << "the stream the cap refused a session for was left open";
    EXPECT_EQ(raw->reset_stream_id, 3u);
}

/**
 * @test A stream session its read-buffer guard ends is disposed of, and its stream refused once (Huly QB-1283)
 * @brief append() past the session's read bound set buffer_overflow and the facade reset the stream --
 *        the session was never disposed of, never told on(disconnected), and more data reset the stream again. Now the
 *        guard ends it as every end does: told (-3), its stream reset once, and what follows for it dropped.
 */
TEST(QuicAdapterServer, AStreamSessionItsReadGuardEndsIsDisposedOfAndItsStreamRefusedOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.read_cap = 4;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "12345678"); // past the bound in one append
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");     // already queued when the stream is reset
    server.poll();

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-3})) << "the session its read guard ended was not told";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream was not reset once";
    EXPECT_EQ(raw->stop_stream_calls, 0) << "a stream its read bound ended was remembered as finished, not reset";
    EXPECT_EQ(server.hooks, 1) << "a new session was admitted for the ended stream";
    EXPECT_EQ(server.received, "") << "the endpoint was told data its session refused";
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the registry kept the session past its stream's close";

    // feed_stream_data() refuses an ended stream itself, for a facade of one's own that calls it directly: without that
    // check the registered, disposed session takes the bytes into its input (within its bound) and holds them until the
    // stream closes -- its process() refuses a disposed session, so no frame would show it. Fed directly, nothing
    // resets the stream: it stays ended, its session registered.
    EXPECT_FALSE(server.feed({5, 8, std::string_view{"12345678", 8}, false}));
    auto *ended = server.stream_session(5, 8);
    ASSERT_NE(ended, nullptr) << "a session ended outside the facade's dispatch is forgotten at its stream's close only";
    ASSERT_EQ(ended->pendingRead(), 0u);
    EXPECT_FALSE(server.feed({5, 8, std::string_view{"abcd", 4}, false})) << "an ended stream was fed";
    EXPECT_EQ(ended->pendingRead(), 0u) << "an ended session took the bytes of its stream into its input";
    EXPECT_EQ(quic_adapter_test::quic_frames, 0) << "an ended session's handler was handed a frame";
    EXPECT_EQ(server.hooks, 2);
}

/**
 * @test A server-associated session that ended is not replaced mid-stream by the next event of the batch
 * @brief A `quic::client<Derived, Server>` session is forgotten at its dispose(), and the endpoint reads
 *        several datagrams before it delivers: the next stream_data of the same batch admitted a NEW session --
 *        the creation hook run again, mid-stream bytes parsed as fresh frames. The ended stream stays refused.
 */
TEST(QuicAdapterServer, AServerAssociatedSessionThatEndedIsNotReplacedMidStream) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.read_cap = 4;

    // In one batch, before the close of its reset: the data its read bound refuses, more data, and a stream_started the
    // backend reports for it -- the one other way to admit a session.
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "12345678");
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "abcd");
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 5, 0, 0, {}, {}});
    server.poll();

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-3}));
    EXPECT_EQ(server.hooks, 1) << "an event of the batch admitted a new session mid-stream";
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "a session was registered for the ended stream";
    EXPECT_EQ(raw->reset_stream_calls, 1);
}

/**
 * @test A creation hook that ends its session with a code of its own, then throws, keeps that reason
 */
TEST(QuicAdapterServer, AHookThatEndsItsSessionThenThrowsKeepsItsReason) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.end_then_throw = true;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{9})) << "the end the hook made before it threw was overwritten";
    EXPECT_EQ(raw->reset_stream_calls, 1);
}

/**
 * @test A stream session that has ended publishes nothing more
 * @brief session_base::publish(char const*, size) checked only that the stream was open: a session that had ended still
 *        queued output, which its hand-over then dropped. It refuses, as buffered_io::publish() refuses an ended io.
 */
TEST(QuicAdapterServer, AnEndedStreamSessionPublishesNothingMore) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {42});
    auto *session = server.open_bidirectional_stream_session(42);
    ASSERT_NE(session, nullptr);
    session->disconnect();
    EXPECT_EQ(session->publish("x", std::size_t{1}), nullptr) << "an ended session published";
    EXPECT_EQ(session->pendingWrite(), 0u);
}

/**
 * @test A session that ends and finishes itself from its on(eos) has its stream reset once
 * @brief The hand-over's bottom check disposed of the session again and reported it ended, after the
 *        nested hand-over its finish_stream_session() ran had disposed of it and reset its stream: two resets.
 */
TEST(QuicAdapterServer, ASessionThatEndsAndFinishesItselfFromItsEosIsResetOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::quic_eos_hook = [&server](quic_adapter_test::ThrowingQuicStreamSession &session) {
        quic_adapter_test::quic_eos_hook = nullptr; // once
        session.disconnect();
        server.finish_stream_session(session);
    };

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();

    EXPECT_EQ(quic_adapter_test::quic_eos, 1);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{1}));
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream was reset twice";
    EXPECT_FALSE(raw->sent_stream_fin) << "a FIN went out for an ended session";
}

/**
 * @test Finishing a session that has ended resets its stream instead of sending a FIN (Huly QB-1283)
 * @brief An application that disconnect()s a session it holds, then finishes it: the session is disposed of, what it
 *        had queued dropped, its stream reset -- a FIN would tell the peer a truncated stream is whole.
 */
TEST(QuicAdapterServer, FinishingAnEndedStreamSessionResetsItsStream) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    session->disconnect();
    server.finish_stream_session(*session);

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{1}));
    EXPECT_EQ(raw->send_stream_data_calls, 0) << "the ended session's output, or a FIN, was sent";
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 0u);
}

/**
 * @test A server-associated session that has ended is released by its hand-over, and nothing reads it after
 *        (Huly QB-1283)
 * @brief `quic::client<Derived, Server>`: its dispose() hands it back to its server, which forgets it -- the registry
 *        may hold its last reference. The hand-over read the session's ids after the dispose (a use after free under
 *        AddressSanitizer); it reads them first now. The stream of the freed session is the one reset.
 */
TEST(QuicAdapterServer, AServedStreamSessionThatEndedIsReleasedByItsHandOver) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *session = server.register_stream_session(5, 8);
    ASSERT_NE(session, nullptr);
    session->publish("x", std::size_t{1});
    session->disconnect();
    server.finish_stream_session(*session); // the registry held the last reference: `session` dangles from here

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{1}));
    EXPECT_EQ(server.stream_session(5, 8), nullptr) << "the server kept the session it was handed back";
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 8u) << "another stream than the freed session's was reset";
    EXPECT_FALSE(raw->sent_stream_fin);
}

/**
 * @test A creation hook that throws refuses its stream, and the batch goes on (Huly QB-1283)
 * @brief The server's on(StreamSession&) unwound through the backend's event batch: the session it was handed stayed
 *        registered and half set up, and every event after it in the batch was lost. Now the new session ends
 *        (handler_error), the registry forgets it and its stream is refused -- reset with code 1, as one the hook
 *        removed itself -- and the next stream of the same batch is admitted and fed.
 */
TEST(QuicAdapterServer, ACreationHookThatThrowsRefusesItsStreamAndTheBatchGoesOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.hook_throws_for = 0;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "ping");
    server.poll();

    EXPECT_EQ(server.hooks, 2);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4})) << "the session the hook threw for did not end with handler_error";
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the session the hook threw for stayed registered";
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(raw->reset_stream_code, 1u);
    ASSERT_NE(server.stream_session(5, 4), nullptr) << "the event after the throw in the batch was lost";
    EXPECT_EQ(server.received, "ping") << "a refused stream delivers nothing; the next one is delivered";
}

/**
 * @test A creation hook that throws at stream_started refuses that admission as a hook that removes the session does
 *        (Huly QB-1283)
 * @brief The remote stream is admitted at its stream_started: the hook throws, the new session ends (handler_error)
 *        and the registry forgets it. Its first data admits it again and runs the hook again -- as after a hook that
 *        removed it -- here one that no longer throws: the stream is served.
 */
TEST(QuicAdapterServer, ACreationHookThatThrowsAtStreamStartedRefusesThatAdmission) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.hook_throws_for = 0;
    server.throw_once      = true;

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 5, 0, 0, {}, {}});
    server.poll();
    EXPECT_EQ(server.hooks, 1);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4}));
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the session the hook threw for stayed registered";

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    EXPECT_EQ(server.hooks, 2);
    ASSERT_NE(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(server.received, "okay");
    EXPECT_EQ(raw->reset_stream_calls, 0);
}

/**
 * @test A creation hook that installs a replacement and then throws refuses the stream: the replacement ends
 *        (Huly QB-1283)
 * @brief A server-associated session: the hook replaced the session it was handed, then threw. What the registry holds
 *        under the key -- the replacement -- is the one ended and forgotten; the session it replaced, which the hook
 *        removed itself, is not told. (Disposing of the replaced one handed the KEY back to the server, which erased
 *        the replacement unannounced.)
 */
TEST(QuicAdapterServer, ACreationHookThatReplacesThenThrowsEndsTheReplacement) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.replace_then_throw = true;

    const int before = quic_adapter_test::quic_serials;
    EXPECT_EQ(server.register_stream_session(5, 0), nullptr) << "a refused admission reported a session";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4}));
    EXPECT_EQ(quic_adapter_test::quic_ended_serials, (std::vector<int>{before + 2})) << "the replacement was not the one ended";
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the registry kept a session under the refused key";
}

/**
 * @test A stream session whose on(eos) throws ends, and the batch goes on (Huly QB-1283)
 * @brief The drain told the session on(eos) with no guard: the throw unwound through the backend's batch. Now the
 *        session ends (handler_error), is disposed of and its stream reset, and the next stream is served. The data it
 *        ended on is not handed to the endpoint's on(stream_data).
 */
TEST(QuicAdapterServer, AStreamSessionWhoseEosHandlerThrowsEndsAndTheBatchGoesOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.eos_throws_for = 0;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "ping");
    server.poll();

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4})) << "the session whose on(eos) threw did not end with handler_error";
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the ended session outlived its stream's close";
    ASSERT_NE(server.stream_session(5, 4), nullptr) << "the event after the throw in the batch was lost";
    EXPECT_EQ(server.received, "ping") << "the endpoint was told the data the session ended on";
}

/**
 * @test The connector's stream sessions are contained the same way (Huly QB-1283)
 * @brief A connector dispatches stream data through the same registry and its own hand-over: a session whose handler
 *        throws ends (handler_error), its stream reset with code 1, the next stream served.
 */
TEST(QuicAdapterConnector, AStreamSessionWhoseHandlerThrowsEndsAndItsStreamIsReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    quic_adapter_test::queue_stream_data(*raw, 0, 1, "boom");
    quic_adapter_test::queue_stream_data(*raw, 0, 5, "ping");
    client.poll();

    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4}));
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->reset_stream_id, 1u);
    EXPECT_EQ(raw->reset_stream_code, 1u);
    // The backend reports the reset stream closed on its connection: the ended session is forgotten there.
    EXPECT_EQ(client.stream_session(0, 1), nullptr) << "the ended session was not forgotten at its stream's close";
    EXPECT_EQ(raw->send_stream_data_calls, 1) << "only the next stream's answer is handed over";
    EXPECT_NE(client.stream_session(0, 5), nullptr);
    EXPECT_EQ(client.received, "ping") << "the endpoint was told the data the session ended on";
}

/**
 * @test The connector's hand-over resets an ended session's stream once, and never finishes it (Huly QB-1283)
 * @brief The connector keeps its own copy of hand_over(); an ended session finished from the
 *        application must be reset, not given a FIN, and finishing it again -- once its stream has closed -- does
 *        nothing.
 */
TEST(QuicAdapterConnector, FinishingAnEndedStreamSessionResetsItsStreamOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    auto *session = client.register_stream_session(0, 1);
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    session->disconnect();
    EXPECT_FALSE(client.finish_stream_session(*session)) << "finishing an ended session said it finished its stream";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{1}));
    EXPECT_EQ(raw->send_stream_data_calls, 0) << "the ended session's output, or a FIN, was sent";
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_FALSE(client.finish_stream_session(0, 1)) << "a session forgotten at its stream's close was finished";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "its stream was reset again";
}

/**
 * @test A creation hook that removes its session, then throws, leaves the stream refused (Huly QB-1283)
 * @brief The hook emptied the key before it threw. Nothing is told -- the hook took the session away
 *        itself --, the stream is reset once, and what follows for it is dropped: no new session.
 */
TEST(QuicAdapterServer, AHookThatRemovesItsSessionThenThrowsLeavesTheStreamRefused) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.remove_then_throw = true;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();

    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "a session was registered for the refused stream";
    EXPECT_EQ(server.hooks, 1) << "the next event of the batch admitted a new session";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the refused stream was not reset once";
    EXPECT_TRUE(quic_adapter_test::quic_ended.empty()) << "a session the hook removed itself was told it ended";
}

// =============================================================================
// HOW A STREAM WHOSE SESSION ENDED ENDS (Huly QB-1283)
// =============================================================================

/**
 * @test A stream its session's protocol finished is stopped at the peer's next data, and what it drops is given back
 * @brief close_after_deliver() finishes our half (FIN) and the stream is remembered as ended; the peer's
 *        half may still send. What it sent was dropped and never credited -- MAX_STREAM_DATA / MAX_DATA never moved --
 *        and nothing stopped it: the peer blocked on flow control, its FIN never came, the stream never closed, and a
 *        few such streams stalled the connection. Now its first dropped data stops the stream (STOP_SENDING, code 0),
 *        once, and every dropped byte is given back; the stop's own close forgets the stream.
 */
TEST(QuicAdapterServer, AFinishedStreamIsStoppedAtThePeersNextDataAndWhatItDropsIsGivenBack) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "bye!"); // answers, then asks to end: FIN
    server.poll();
    ASSERT_TRUE(raw->sent_stream_fin);
    ASSERT_TRUE(server.__is_ended_stream__(5, 0));
    ASSERT_EQ(raw->extended_bytes, 4u);

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more!"); // the peer still sends: one batch
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "again");
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the finished stream the peer still sends on was not stopped once";
    EXPECT_EQ(raw->stop_connection_id, 5u);
    EXPECT_EQ(raw->stop_stream_id, 0u);
    EXPECT_EQ(raw->stop_stream_code, 0u);
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a finished stream was reset";
    EXPECT_EQ(raw->extended_bytes, 14u) << "the bytes dropped for the finished stream were not given back";
    EXPECT_EQ(server.hooks, 1) << "a new session was admitted for the finished stream";
    EXPECT_EQ(server.received, "") << "the endpoint was told data for the finished stream";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "the stop's own close did not forget the stream";
}

/**
 * @test A finished stream whose peer finished its half too is not stopped
 * @brief The data that ends the peer's half (its FIN) brings nothing after it: it is given back, and no STOP_SENDING
 *        is sent for a stream about to close by itself.
 */
TEST(QuicAdapterServer, AFinishedStreamWhosePeerFinishesItsHalfIsNotStopped) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "bye!");
    server.poll();
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "tail", true);
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 0) << "a stream whose peer finished its half was stopped";
    EXPECT_EQ(raw->extended_bytes, 8u);
    EXPECT_TRUE(server.__is_ended_stream__(5, 0)) << "the finished stream was forgotten before it closed";
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::finished);
    server.poll();
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "the stream's full close did not forget it";
}

/**
 * @test What is dropped for a stream reset by its session's end is given back
 * @brief Data the backend had queued for a stream before its reset -- the same batch --
 *        was dropped and never credited at the connection level: each such stream shrank the connection's window.
 */
TEST(QuicAdapterServer, WhatIsDroppedForAResetStreamIsGivenBack) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "boom");
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "late!");
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->stop_stream_calls, 0) << "a reset stream was stopped";
    EXPECT_EQ(raw->extended_bytes, 9u) << "the bytes dropped for the reset stream were not given back";
}

/**
 * @test Data no session took is given back: an admission refused, the read bound
 * @brief The cap's refusal and a read bound that ends the session reset the stream and dropped what the
 *        data carried, never credited.
 */
TEST(QuicAdapterServer, DataNoSessionTookIsGivenBack) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    server.set_max_sessions(1);
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "refused"); // the cap: no session
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "again");   // before the close of its reset: dropped
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->stop_stream_calls, 0) << "a stream the cap refused was remembered as finished, not reset";
    EXPECT_EQ(raw->extended_bytes, 12u) << "the data the cap refused was not given back";

    server.set_max_sessions(0);
    server.read_cap = 4;
    quic_adapter_test::queue_stream_data(*raw, 5, 8, "12345678"); // the read bound ends the new session
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 2);
    EXPECT_EQ(raw->extended_bytes, 20u) << "the data the read bound refused was not given back";
}

/**
 * @test A session that ends gives back what its input still held
 * @brief Half a frame waits in a session's input; the application ends the session and flushes it. The
 *        received bytes no one will read are given back.
 */
TEST(QuicAdapterServer, ASessionThatEndsGivesBackWhatItsInputHeld) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayzz"); // one frame read, two bytes waiting
    server.poll();
    ASSERT_EQ(raw->extended_bytes, 4u);
    auto *session = server.stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(session->pendingRead(), 2u);
    session->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->extended_bytes, 6u) << "the input of the session that ended was not given back";
}

/**
 * @test A session its own handler ends and flushes in the middle of a read gives back every byte, its stream reset once
 * @brief The frames a read hands over are released one by one, each after its handler. A handler that ends
 *        its session and flushes it -- a hand-over from inside the read -- disposed of it there, giving back what its
 *        input held then; the read, finding it disposed of, gave back nothing more, and the frames read before that one
 *        were never given back: the connection's window shrank by them. The read then reset the stream that hand-over
 *        had reset already. Now the read gives back the whole of what it was handed and held, and resets nothing.
 */
TEST(QuicAdapterServer, ASessionItsHandlerEndsAndFlushesInTheMiddleOfAReadGivesBackEveryByteAndIsResetOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    bool flushed                       = true;
    quic_adapter_test::quic_frame_hook = [&server, &flushed](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &text) {
        if (text != "kill")
            return false;
        session.disconnect();
        flushed = server.flush_stream_session(session);
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "ok!!killzz"); // a frame, the frame that ends it, two bytes waiting
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_frames, 2);
    EXPECT_FALSE(flushed) << "the flush of a session that had ended said it goes on";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{static_cast<int>(qb::io::async::event::disconnect_reason::user_initiated)}));
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream its handler's flush had reset was reset again by the read";
    EXPECT_EQ(raw->extended_bytes, 10u) << "the frames the read released before the one that ended the session were never given back";
    EXPECT_EQ(server.received, "") << "the endpoint was told the data its session ended on";

    // The first frame ends it, nothing published before: the read, which ended with nothing to write, reset it again.
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "killzz");
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_frames, 3);
    EXPECT_EQ(raw->reset_stream_calls, 2) << "the stream its handler's flush had reset was reset again by the read";
    EXPECT_EQ(raw->reset_stream_id, 4u);
    EXPECT_EQ(raw->extended_bytes, 16u) << "what the read was handed was not given back once";
    EXPECT_EQ(server.received, "");
}

/**
 * @test A peer-initiated unidirectional stream has no half of ours: its session's end sends no FIN
 * @brief Stream 2 of a server is the client's unidirectional stream -- only the peer sends on it. A
 *        session its protocol ended was "delivered" with a FIN on a stream we cannot write; finishing one did the same.
 *        Neither sends one now, and finish_stream_session() says no FIN went out. The peer still sends: its next data
 *        stops the stream.
 */
TEST(QuicAdapterServer, APeerInitiatedUnidirectionalStreamGetsNoFin) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 2, "end!"); // its protocol ends it, nothing to deliver
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1}));
    EXPECT_EQ(raw->send_stream_data_calls, 0) << "a FIN went out on a stream with no half of ours";
    EXPECT_FALSE(raw->sent_stream_fin);
    EXPECT_TRUE(server.__is_ended_stream__(5, 2));
    quic_adapter_test::queue_stream_data(*raw, 5, 2, "more");
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the peer's half of a finished unidirectional stream was not stopped";
    EXPECT_EQ(raw->extended_bytes, 8u) << "what the peer's half brought was not given back: we read it";

    ASSERT_NE(server.register_stream_session(5, 6), nullptr); // another stream of the peer, open
    EXPECT_FALSE(server.finish_stream_session(5, 6)) << "finishing a stream with no half of ours said it sent a FIN";
    EXPECT_EQ(raw->send_stream_data_calls, 0);
}

/**
 * @test A STOP_SENDING close of a finished stream stops our read before the stream is forgotten
 * @brief __forget_stream__() ran on every stream_closed, half closes included: a stop_sending close of a
 *        stream our side had finished -- the peer's half may still send -- forgot it, and the peer's next data admitted
 *        a new session mid-stream. Our read is stopped first now, and the stream forgotten at that stop's own close.
 */
TEST(QuicAdapterServer, AStopSendingCloseOfAFinishedStreamStopsOurReadBeforeTheStreamIsForgotten) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "bye!");
    server.poll();
    ASSERT_TRUE(server.__is_ended_stream__(5, 0));

    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::stop_sending);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more"); // behind it: before our stop's own close
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 1) << "our read of the finished stream was not stopped";
    EXPECT_EQ(server.hooks, 1) << "the peer's data after the half close admitted a new session mid-stream";
    EXPECT_EQ(server.received, "");
    EXPECT_EQ(raw->extended_bytes, 8u);
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "the stop's own close did not forget the stream";

    // A reset close of a finished stream -- the peer's half ended -- forgets it at once.
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "bye!");
    server.poll();
    ASSERT_TRUE(server.__is_ended_stream__(5, 4));
    quic_adapter_test::queue_stream_closed(*raw, 5, 4, qb::io::quic::stream_close_reason::reset);
    server.poll();
    EXPECT_FALSE(server.__is_ended_stream__(5, 4));
    EXPECT_EQ(raw->stop_stream_calls, 1) << "a stream whose peer reset its half was stopped";
}

/**
 * @test finish_stream_session() says a FIN went out when the hand-over of a session its protocol ended sent it
 * @brief The hand-over delivered the session's output and finished its stream, and finish returned false
 *        -- "not finished" -- after a FIN had gone out; it sends no second one.
 */
TEST(QuicAdapterServer, FinishingASessionItsProtocolEndedSaysItsFinWentOut) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    session->close_after_deliver();
    EXPECT_TRUE(server.finish_stream_session(*session)) << "the FIN the hand-over sent was reported as not sent";
    EXPECT_EQ(raw->send_stream_data_calls, 2) << "its output and one FIN";
    EXPECT_TRUE(raw->sent_stream_fin);
    EXPECT_EQ(raw->reset_stream_calls, 0);
}

/**
 * @test A session its protocol ended whose on(eos) throws ends with handler_error, and its stream is reset
 * @brief The protocol_error qb-io set was read as "the handler's own reason": the throw kept -1 and the
 *        stream got a FIN -- a clean end -- while the same throw with output queued got handler_error and a reset. A
 *        throw in on(eos) aborts, as in io<>, whichever way its protocol ended.
 */
TEST(QuicAdapterServer, ASessionItsProtocolEndedWhoseEosThrowsEndsWithHandlerErrorAndIsReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.eos_throws_for = 0;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "end!"); // nothing left to deliver: qb-io sets protocol_error
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4})) << "the throw in on(eos) kept the reason qb-io had set";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream whose on(eos) threw was not reset";
    EXPECT_FALSE(raw->sent_stream_fin) << "a FIN went out for a session whose on(eos) threw";

    server.eos_throws_for = 4;
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "bye!"); // output to deliver: the same end
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4, -4}));
    EXPECT_EQ(raw->reset_stream_calls, 2);
    EXPECT_FALSE(raw->sent_stream_fin);
}

/**
 * @test A stream the application opens whose session is refused is remembered as ended
 * @brief open_*_stream_session() reset a stream whose session was refused, and -- unlike the data path's
 *        refusal -- did not remember it: what the batch still held for it admitted a new session mid-stream. Opened
 *        from a handler here, the refusal's reset closes the stream behind the rest of the batch.
 */
TEST(QuicAdapterServer, AStreamTheApplicationOpensWhoseSessionIsRefusedIsRememberedAsEnded) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {42});
    server.hook_throws_for = 0; // the fake opens bidirectional stream 0
    server.throw_once      = true;
    server.open_on_data    = true;

    quic_adapter_test::queue_stream_data(*raw, 5, 4, "open"); // its hook opens (42, 0), whose session the hook refuses
    quic_adapter_test::queue_stream_data(*raw, 42, 0, "late");
    server.poll();
    EXPECT_TRUE(server.ended_after_open) << "the refused stream was not remembered as ended";
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->stop_stream_calls, 0) << "the refused stream was remembered as finished, not reset";
    EXPECT_EQ(server.hooks, 2) << "the batch's data for the refused stream admitted a new session";
    EXPECT_EQ(server.received, "open") << "the endpoint was told data for the refused stream";
    EXPECT_EQ(raw->extended_bytes, 8u) << "the data dropped for the refused stream was not given back";
    EXPECT_FALSE(server.__is_ended_stream__(42, 0)) << "the reset's own close did not forget the refused stream";
}

/**
 * @test A session opened while a handler under its creation hook throws is registered, and the open hears the exception
 * @brief Huly QB-1283: the creation hook sends on the new stream, and the send's drain delivers an event
 *        whose handler throws. The send let it go on inside the hook, which the registry contains as the hook's own
 *        failure: the new session was refused, its stream reset, for what another handler threw.
 *        open_*_stream_session() is one call of the endpoint now: the registration completes, and the exception goes on
 *        from the open.
 */
TEST(QuicAdapterServer, ASessionOpenedWhileAHandlerUnderItsHookThrowsIsRegisteredAndTheOpenHearsIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {42});
    server.send_in_hook          = true;
    raw->ack_on_send_stream_data = true; // the hook's send delivers its ack...
    server.throw_on_ack          = true; // ...whose handler throws

    EXPECT_THROW(static_cast<void>(server.open_bidirectional_stream_session(42)), std::runtime_error) << "the open did not hear it";
    EXPECT_NE(server.stream_session(42, 0), nullptr) << "the session was refused for what another handler threw";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the stream of a session that was opened was reset";
    EXPECT_TRUE(quic_adapter_test::quic_ended.empty()) << "the session opened was ended";
    EXPECT_EQ(server.acks, 1);
}

/**
 * @test A stream whose session the hook refuses, after a handler under its send threw, is reset before the open hears
 *       it
 * @brief Huly QB-1283: since registerSession() is one call of the endpoint,
 *        nothing else saw open_*_stream_session()'s own scope. It is the outermost one, and that is what keeps a
 *        refused stream from being left open: the creation hook sends, a handler under that send
 *        throws, and the hook then refuses its session -- it unregisters it, or it throws. Without the open's scope the
 *        registration's would be the outermost, and the held exception would go on from it, before the reset.
 */
TEST(QuicAdapterServer, AStreamWhoseSessionTheHookRefusesAfterAHandlerUnderItsSendThrewIsResetBeforeTheOpenHearsIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {42, 43});
    server.send_in_hook          = true;
    raw->ack_on_send_stream_data = true; // the hook's send delivers its ack...
    const auto heard             = [&server](std::uint64_t connection_id) -> std::string {
        server.throw_on_ack = true; // ...whose handler throws
        try {
            static_cast<void>(server.open_bidirectional_stream_session(connection_id)); // the fake opens stream 0
        } catch (std::runtime_error const &e) {
            return e.what();
        }
        return "nothing";
    };

    server.unregister_after_send = true; // the hook removes its session
    EXPECT_EQ(heard(42), "quic endpoint: on(stream_data_acked) threw") << "the open did not hear the handler's throw";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream whose session the hook removed was left open";
    EXPECT_EQ(raw->reset_connection_id, 42u);
    EXPECT_EQ(raw->reset_stream_code, 1u);
    EXPECT_EQ(server.stream_session(42, 0), nullptr);
    EXPECT_TRUE(quic_adapter_test::quic_ended.empty()) << "a session the hook removed was told an end";

    server.unregister_after_send = false;
    server.throw_after_send      = true; // the hook throws: the registry refuses its session
    EXPECT_EQ(heard(43), "quic endpoint: on(stream_data_acked) threw") << "the open did not hear the handler's throw";
    EXPECT_EQ(raw->reset_stream_calls, 2) << "the stream whose hook threw was left open";
    EXPECT_EQ(raw->reset_connection_id, 43u);
    EXPECT_EQ(raw->reset_stream_code, 1u);
    EXPECT_EQ(server.stream_session(43, 0), nullptr);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{static_cast<int>(qb::io::async::event::disconnect_reason::handler_error)}))
        << "the session whose hook threw did not end with handler_error";
    EXPECT_EQ(server.acks, 2);
    EXPECT_EQ(server.hooks, 2);
}

/**
 * @test A flush whose send delivers the close of the session's own stream keeps the session alive through it
 * @brief Pre-existing: flush_stream_session(StreamSession &) held no owner, and a close its send
 *        delivered forgot the session -- the registry's reference its last: the hand-over went on in a freed session
 *        (on(eos) told to it, its output pipe freed). The flush holds it now.
 */
TEST(QuicAdapterServer, AFlushWhoseSendDeliversItsStreamsCloseKeepsTheSessionAlive) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *session = server.register_stream_session(5, 0); // the registry holds the one reference
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    raw->close_stream_on_send = true; // the send's drain delivers the stream's close: the registry forgets it
    EXPECT_FALSE(server.flush_stream_session(*session)) << "a session its own send saw forgotten was said to go on";
    EXPECT_EQ(quic_adapter_test::quic_eos_after_destruction, 0) << "the hand-over went on in a session its send freed";
    EXPECT_EQ(quic_adapter_test::quic_eos, 1);
    EXPECT_EQ(quic_adapter_test::quic_destroyed_serials.size(), 1u) << "the session forgotten at its stream's close lived on";
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
}

/**
 * @test A finish whose send delivers the close of the session's own stream sends no FIN and keeps the session alive
 * @brief The same in the finish's form: the hand-over's send delivered the stream's close and the registry forgot the
 *        session; the finish then sent a FIN on a stream that had closed, said it finished it, and its keep-alive was
 *        the session's last owner.
 */
TEST(QuicAdapterServer, AFinishWhoseSendDeliversItsStreamsCloseSendsNoFinAndKeepsTheSessionAlive) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *session = server.register_stream_session(5, 0); // the registry holds the one reference
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    raw->close_stream_on_send = true;
    EXPECT_FALSE(server.finish_stream_session(*session)) << "a finish said it sent a FIN on a stream that had closed";
    EXPECT_EQ(raw->fin_calls, 0) << "a FIN went out on a stream that had closed";
    EXPECT_EQ(quic_adapter_test::quic_eos_after_destruction, 0) << "the hand-over went on in a session its send freed";
    EXPECT_EQ(quic_adapter_test::quic_eos, 1);
    EXPECT_EQ(quic_adapter_test::quic_destroyed_serials.size(), 1u);
}

/**
 * @test A session the application took out of the registry is still flushed and finished as it asks
 * @brief The case before is a close the hand-over's own send delivered: the registry held the session before, and no
 *        longer does. A session the application took out of the registry itself, its stream still open, was never held:
 *        its flush goes on and its finish sends the FIN, as before.
 */
TEST(QuicAdapterServer, ASessionTheApplicationTookOutOfTheRegistryIsStillFlushedAndFinished) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto taken = server.session_handle(5, 0);
    server.unregisterSession(5, 0); // the application keeps it
    ASSERT_EQ(server.stream_session(5, 0), nullptr);

    taken->publish("tail", std::size_t{4});
    EXPECT_TRUE(server.flush_stream_session(*taken)) << "a session that goes on was said to have ended";
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_TRUE(server.finish_stream_session(*taken)) << "the finish said no FIN went out";
    EXPECT_EQ(raw->fin_calls, 1) << "no FIN went out";
}

/**
 * @test A stream that closes under a session still going on gives back what the session's input held
 * @brief __forget_stream__() erased a live session with no credit: what its input held -- half a frame -- was
 *        received, and no one would read it; ngtcp2 credits only what it never delivered. Its connection's window
 *        shrank by it.
 */
TEST(QuicAdapterServer, AStreamThatClosesUnderASessionStillGoingOnGivesBackWhatItsInputHeld) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayzz"); // one frame read, two bytes waiting
    server.poll();
    ASSERT_EQ(raw->extended_bytes, 4u);
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // the peer's reset
    server.poll();
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(raw->extended_bytes, 6u) << "what the forgotten session's input held was not given back";

    // One that ended gave back what its input held at its end: its stream's close gives back nothing more.
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "bye!zz"); // answered, then ended by its protocol: 2 bytes held
    server.poll();
    ASSERT_EQ(raw->extended_bytes, 12u); // 4 consumed, and the 2 its input held given back at its end
    quic_adapter_test::queue_stream_closed(*raw, 5, 4, qb::io::quic::stream_close_reason::reset);
    server.poll();
    EXPECT_EQ(raw->extended_bytes, 12u) << "the close gave back again what the ended session's input held";
}

/**
 * @test A stream that closes in the middle of its session's read is given back whole, once
 * @brief The same in the read's form: a facade of one's own feeds outside a drain, and a frame's handler sends -- the
 *        send delivers the stream's close, which forgets the session in the middle of its read. Given back at the
 *        close, its input would be counted twice (the frames the read goes on to consume are credited by the read);
 *        left to the read, which credited only what it consumed, the rest was lost. The read gives back the whole of
 *        what it was handed: "okay" and the "abc" no one will read.
 */
TEST(QuicAdapterServer, AStreamThatClosesInTheMiddleOfItsSessionsReadIsGivenBackWholeOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::quic_frame_hook = [&server, raw, armed = true](quic_adapter_test::ThrowingQuicStreamSession &session,
                                                                      std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        raw->close_stream_on_send = true; // the send's drain delivers the stream's close: forgotten mid-read
        server.send_stream_data(session.connection_id(), session.id(), std::string_view{"x"});
        raw->close_stream_on_send = false;
        return true;
    };

    std::uint64_t credited = 0;
    static_cast<void>(server.feed_crediting({5, 0, std::string_view{"okayabc", 7}, false}, credited));
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the close did not forget the session";
    EXPECT_EQ(raw->extended_bytes, 0u) << "the close gave back the input of a session being read: counted twice";
    EXPECT_EQ(credited, 7u) << "the read did not give back the whole of what it was handed";
}

/**
 * @test A session the application holds past its stream's close leaves no mark when it ends, and gives back nothing
 *       twice
 * @brief The session was forgotten at its stream's close; ended there after, it remembered its stream as
 *        ended, and no close would ever come to erase the mark -- the stream had closed. Ended here by its protocol
 *        (close_after_deliver(), then a flush): its end finishes the stream, and a FIN reports no close -- an end by
 *        disconnect() resets it, and the fake reports a reset's close whatever the stream's state, which would erase
 *        the mark and hide it. Its input was given back at the close, not again. The stream closes whole
 *        (`finished`): a close of one half leaves our sending half to the session.
 */
TEST(QuicAdapterServer, ASessionHeldPastItsStreamsCloseLeavesNoMarkWhenItEnds) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayzz");
    server.poll();
    const auto held = server.session_handle(5, 0); // the application holds it
    ASSERT_NE(held, nullptr);
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // whole, as ngtcp2 reports it
    server.poll();
    ASSERT_EQ(server.stream_session(5, 0), nullptr);

    held->close_after_deliver();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1}));
    EXPECT_EQ(raw->reset_stream_calls, 0);
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "a session past its stream's close left a mark no close will erase";
    EXPECT_EQ(raw->extended_bytes, 6u) << "its input was given back twice, or never";
}

/**
 * @test A session its protocol ended whose stream closes under its delivering send gets no FIN, and the finish says so
 * @brief Huly QB-1283: the close a session's own send delivers was handled for one going on only. A session its
 *        protocol ended delivers what it published, and the stream's close that send's drain delivered forgot it; the
 *        hand-over then sent a FIN on that closed stream, and the finish said it had sent one.
 */
TEST(QuicAdapterServer, AStreamThatClosesUnderTheDeliveryOfAnEndedSessionGetsNoFin) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    auto *session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    session->close_after_deliver();
    raw->close_stream_on_send = true; // the delivering send's drain delivers the stream's close: forgotten there
    EXPECT_FALSE(server.finish_stream_session(*session)) << "the finish said it sent a FIN on a stream that had closed";
    EXPECT_EQ(raw->fin_calls, 0) << "a FIN went out on a stream that had closed";
    EXPECT_EQ(raw->sent_stream_bytes, 4u) << "what the session published before its stream closed was not delivered";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "a stream that had closed was remembered as ended";
}

/**
 * @test A session the application took out of the registry and ended remembers its stream: the batch's data for it is
 *       dropped
 * @brief Huly QB-1283: a session was remembered as ended only when the registry held it -- the one an
 *        application holds past its stream's close leaves no mark no close would erase. A session the application took
 *        out of the registry while its stream goes on was then ended with no mark: its hand-over reset the stream, and
 *        the data the same batch still held for it admitted a new session mid-stream. A session
 *        knows now whether its stream is gone; this one's is not, and it is remembered.
 */
TEST(QuicAdapterServer, ASessionTheApplicationTookOutAndEndedRemembersItsStream) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto taken = server.session_handle(5, 0);
    server.unregisterSession(5, 0); // the application keeps it; its stream goes on
    quic_adapter_test::quic_frame_hook = [&server, &taken, armed = true](quic_adapter_test::ThrowingQuicStreamSession &,
                                                                         std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        taken->disconnect(); // a handler ends the session the application holds, and flushes it: its stream is reset
        EXPECT_FALSE(server.flush_stream_session(*taken));
        return true;
    };

    quic_adapter_test::queue_stream_data(*raw, 5, 4, "go!!");
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "late"); // the same batch, ahead of the reset's close
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(server.hooks, 2) << "the batch's data for the reset stream admitted a new session mid-stream";
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(server.received, "go!!") << "the endpoint was told data for the reset stream";
}

/**
 * @test A session forgotten at its stream's close is neither reset nor flushed into that stream when it ends or sends
 * @brief Huly QB-1283: a session the application held past its stream's close, ended later by
 *        disconnect() and flushed, reset the closed stream -- the native backend reports a close for every reset, and
 *        the endpoint's on(stream_closed) was told twice for one stream; flushed while it went on, its output was sent
 *        into the closed stream and the flush said it went on. The stream closes whole (`finished`): a close of one
 *        half leaves our sending half to the session (the case
 *        `ASessionHeldPastAPeersResetOfItsHalfStillAnswersAndFinishes`).
 */
TEST(QuicAdapterServer, ASessionForgottenAtItsStreamsCloseIsNeitherResetNorSentOnAfter) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0); // the application holds it
    ASSERT_NE(held, nullptr);
    const auto answered = raw->sent_stream_bytes;                                                 // its "ack!"
    ASSERT_NE(held->publish("tail", std::size_t{4}), nullptr);                                    // queued while its stream goes on
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // whole, as ngtcp2 reports it
    server.poll();
    ASSERT_EQ(server.stream_session(5, 0), nullptr);

    EXPECT_EQ(held->publish("more", std::size_t{4}), nullptr) << "a session whose stream is gone took output";
    const auto queued = held->pendingWrite();
    *held << "more";
    EXPECT_EQ(held->pendingWrite(), queued) << "operator<< took output for a stream that is gone";
    EXPECT_FALSE(server.flush_stream_session(*held)) << "a session whose stream is gone was said to go on";
    EXPECT_EQ(raw->sent_stream_bytes, answered) << "output was sent into a stream that had closed";
    held->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream that had closed was reset";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "a stream that had closed was remembered as ended";
}

/**
 * @test A session a handler under its own hand-over unregisters goes on, and its finish sends the FIN
 * @brief Huly QB-1283: a flush or a finish read "gone" from the registry: held before, not after. A
 *        handler under the hand-over's own send that took the session out of the registry -- its stream open -- made
 *        the flush say it had ended and the finish skip the FIN.
 */
TEST(QuicAdapterServer, ASessionAHandlerUnderItsHandOverUnregistersGoesOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    const auto keep              = server.session_handle(5, 0); // the application's own reference
    raw->ack_on_send_stream_data = true;                        // each send's drain delivers its ack...
    server.ack_step              = [&server](qb::io::async::quic::event::stream_data_acked const &ev) {
        server.unregisterSession(ev.connection_id, ev.id); // ...whose handler takes the session out of the registry
    };

    session->publish("tail", std::size_t{4});
    EXPECT_TRUE(server.flush_stream_session(*session)) << "a session whose stream goes on was said to have ended";
    EXPECT_TRUE(server.finish_stream_session(*session)) << "the finish of a session whose stream goes on sent no FIN";
    EXPECT_EQ(raw->fin_calls, 1);
}

/**
 * @test One FIN per stream: a finish under the finish's own FIN send, and a second finish, send none
 * @brief Huly QB-1283: one FIN per stream once held for a finish of itself from on(event::eos) only. The FIN was
 *        counted after its send: a handler under that send that finished the same session sent a second FIN; and two
 *        finishes in a row each sent one, each saying so. The FIN is counted before it is sent, on the session, and
 *        nothing it publishes after leaves.
 */
TEST(QuicAdapterServer, OneFinPerStreamWhoeverFinishesIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    bool inner_sent              = true;
    raw->ack_on_send_stream_data = true; // the FIN's send delivers its ack...
    server.ack_step              = [&server, &inner_sent, armed = true](qb::io::async::quic::event::stream_data_acked const &ev) mutable {
        if (std::exchange(armed, false))
            inner_sent = server.finish_stream_session(ev.connection_id, ev.id); // ...whose handler finishes the session
    };

    EXPECT_TRUE(server.finish_stream_session(*session));
    EXPECT_FALSE(inner_sent) << "the finish under the FIN's send said it sent one";
    EXPECT_EQ(raw->fin_calls, 1) << "a FIN went out twice";
    EXPECT_FALSE(server.finish_stream_session(*session)) << "a second finish said it sent a FIN";
    EXPECT_EQ(raw->fin_calls, 1) << "a second finish sent a second FIN";
    EXPECT_EQ(session->publish("more", std::size_t{4}), nullptr) << "a session took output after its stream's FIN";
}

/**
 * @test A handler that finishes its session and binds it again under the finish's hand-over gets no second FIN
 * @brief Huly QB-1283: a finish records the FIN that went for its stream twice -- on the session, and on
 *        its own frame. `assign_stream_id()` / `assign_quic_ids()`, public, reset the session's record: a handler under
 *        the finish's hand-over that finished the session, then bound it again to the same ids, left the frame the only
 *        record of that FIN, and without it the outer finish sent a second.
 */
TEST(QuicAdapterServer, AHandlerThatBindsItsSessionAgainUnderItsFinishGetsNoSecondFin) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    raw->ack_on_send_stream_data = true; // the hand-over's send delivers its ack...
    server.ack_step              = [&server, session, armed = true](qb::io::async::quic::event::stream_data_acked const &ev) mutable {
        if (!std::exchange(armed, false))
            return;
        static_cast<void>(server.finish_stream_session(ev.connection_id, ev.id)); // ...whose handler finishes the session
        session->assign_quic_ids(ev.connection_id, ev.id);                        // and binds it again to its ids
    };

    session->publish("tail", std::size_t{4}); // what the outer finish's hand-over sends
    static_cast<void>(server.finish_stream_session(*session));
    EXPECT_EQ(raw->fin_calls, 1) << "a FIN went out twice";
}

/**
 * @test What a session writes after its stream's FIN never leaves, whichever way it writes it
 * @brief Huly QB-1283: `publish(char const *, std::size_t)`
 *        refused after the FIN, but `operator<<` and the variadic `publish()` of the session's io base write into its
 *        output without that check, and the next hand-over sent those bytes after the FIN -- to a backend that may take
 *        them (the native one drops them: ngtcp2 answers STREAM_SHUT_WR). The hand-over sends nothing of a session
 *        whose FIN went out.
 */
TEST(QuicAdapterServer, WhatASessionWritesAfterItsFinNeverLeaves) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    ASSERT_TRUE(server.finish_stream_session(*session));
    ASSERT_EQ(raw->fin_calls, 1);
    const int sends = raw->send_stream_data_calls;

    EXPECT_EQ(session->publish("late", std::size_t{4}), nullptr) << "publish() took bytes after the FIN";
    *session << "later";
    EXPECT_EQ(session->pendingWrite(), 0u) << "operator<< took bytes after the FIN";
    session->out() << "direct"; // past every refusal: the hand-over's to drop
    EXPECT_TRUE(server.flush_stream_session(*session)) << "its stream goes on: the peer's half may still send";
    EXPECT_EQ(raw->send_stream_data_calls, sends) << "bytes written after the FIN were sent after it";
    EXPECT_FALSE(server.finish_stream_session(*session)) << "a second finish said a FIN went out";
    EXPECT_EQ(raw->fin_calls, 1);
}

/**
 * @test A session closed by the application takes nothing more, whichever way it writes
 * @brief Huly QB-1283: `publish(char const *, std::size_t)` refused a closed session (`close()`), the
 *        variadic `publish()` and `operator<<` took its bytes.
 */
TEST(QuicAdapterServer, ASessionClosedByTheApplicationTakesNothingMore) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->close();

    EXPECT_EQ(session->publish("late", std::size_t{4}), nullptr);
    *session << "later";
    EXPECT_EQ(session->pendingWrite(), 0u) << "operator<< took bytes for a closed session";
}

/**
 * @test A session its protocol ends after its stream's FIN went out is not finished again
 * @brief Huly QB-1283: one FIN per stream, also when the session's protocol ends it after a finish
 *        (close_after_deliver(), a framing error): its hand-over delivers, ends it -- its stream finished -- and sent a
 *        second FIN.
 */
TEST(QuicAdapterServer, ASessionItsProtocolEndsAfterItsFinIsNotFinishedAgain) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    ASSERT_TRUE(server.finish_stream_session(*session));
    ASSERT_EQ(raw->fin_calls, 1);

    session->close_after_deliver();
    EXPECT_FALSE(server.flush_stream_session(*session)) << "a session its protocol ended was said to go on";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1})) << "it did not end by its protocol";
    EXPECT_EQ(raw->fin_calls, 1) << "a stream whose FIN went out was finished again at its session's end";
}

/**
 * @test A flush or a finish of a session that a handler under that session's own send makes sends its output once
 * @brief Huly QB-1283 (pre-existing): the drain sent the output's chunk and freed it only once the send
 *        returned. A hand-over of the same session under that send -- from the ack or the close its drain delivers --
 *        drained the same chunk again, then freed and reset the output; the outer loop then freed the chunk past the
 *        output's end, and reorder() moved a negative length: twice on the wire, then a heap overflow. The chunk now
 *        leaves the output before its send.
 */
TEST(QuicAdapterServer, AHandOverOfASessionUnderItsOwnSendSendsItsOutputOnce) {
    for (const bool finish_inside : {false, true}) {
        SCOPED_TRACE(finish_inside ? "a finish of it under its send" : "a flush of it under its send");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                      *raw = nullptr;
        quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        auto *const session = server.register_stream_session(5, 0);
        ASSERT_NE(session, nullptr);
        raw->ack_on_send_stream_data = true; // the send's drain delivers its ack...
        server.ack_step              = [&server, finish_inside, armed = true](qb::io::async::quic::event::stream_data_acked const &ev) mutable {
            if (!std::exchange(armed, false))
                return;
            if (finish_inside) // ...whose handler hands the same session over again
                static_cast<void>(server.finish_stream_session(ev.connection_id, ev.id));
            else
                static_cast<void>(server.flush_stream_session(ev.connection_id, ev.id));
        };

        ASSERT_NE(session->publish("tail", std::size_t{4}), nullptr);
        EXPECT_TRUE(server.flush_stream_session(*session));
        EXPECT_EQ(raw->sent_stream_bytes, 4u) << "its output went out twice";
        EXPECT_EQ(session->pendingWrite(), 0u);
        EXPECT_EQ(raw->fin_calls, finish_inside ? 1 : 0);
        if (!finish_inside) {
            ASSERT_NE(session->publish("more", std::size_t{4}), nullptr);
            EXPECT_TRUE(server.flush_stream_session(*session)) << "the session's output was left broken";
            EXPECT_EQ(raw->sent_stream_bytes, 8u);
        }
    }
}

/**
 * @test A session that a hand-over under its own send ends is told on(eos) never after on(disconnected)
 * @brief Huly QB-1283 (pre-existing): the outer hand-over told the session on(eos) once its send returned
 *        -- after the hand-over its handler made under that send had ended and disposed of it: on(eos) after
 *        on(disconnected). The outer one reads it disposed of first.
 */
TEST(QuicAdapterServer, ASessionEndedUnderItsOwnSendIsNotToldEosAfterItsEnd) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    int after_end                    = 0;
    quic_adapter_test::quic_eos_hook = [&after_end](quic_adapter_test::ThrowingQuicStreamSession &) {
        if (!quic_adapter_test::quic_ended.empty())
            ++after_end;
    };
    raw->ack_on_send_stream_data = true; // the send's drain delivers its ack...
    server.ack_step              = [&server, armed = true](qb::io::async::quic::event::stream_data_acked const &ev) mutable {
        if (!std::exchange(armed, false))
            return;
        if (auto *const self = server.stream_session(ev.connection_id, ev.id)) { // ...whose handler ends the session
            self->disconnect();
            static_cast<void>(server.flush_stream_session(ev.connection_id, ev.id));
        }
    };

    ASSERT_NE(session->publish("tail", std::size_t{4}), nullptr);
    EXPECT_FALSE(server.flush_stream_session(*session));
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{1}));
    EXPECT_EQ(after_end, 0) << "on(eos) was told after on(disconnected)";
    quic_adapter_test::quic_eos_hook = nullptr;
}

/**
 * @test A FIN whose send throws ends the session, and its half is reset: never finished twice, never left open
 * @brief Huly QB-1283: whether the backend took a FIN whose send threw is not known. Counted back,
 *        a later finish sent a second FIN when it had; left counted alone, the session refused its
 *        output and its half was never closed. The FIN stays counted and the session ends (buffer_overflow), disposed
 *        of and its stream reset there: no later hand-over of it was scheduled.
 */
TEST(QuicAdapterServer, AFinWhoseSendThrowsEndsTheSessionAndItsHalfIsReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto session     = server.session_handle(5, 0); // held: the refusal disposes of it
    raw->throw_on_fin_send = true;                        // once

    EXPECT_THROW(static_cast<void>(server.finish_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "its half was left open until a hand-over nothing schedules";
    EXPECT_EQ(session->publish("more", std::size_t{4}), nullptr) << "the session went on, its stream's state unknown";
    EXPECT_FALSE(server.finish_stream_session(*session)) << "a second finish said a FIN went out";
    EXPECT_EQ(raw->fin_calls, 0);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "its half was reset twice";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow)}));
}

/**
 * @test A chunk whose send throws ends the session: its stream is reset, never continued with a hole
 * @brief Huly QB-1283: the chunk leaves the output before its send. A send that throws -- the
 *        backend's own failure; a handler's is held by the call around it -- released it, and the session went on:
 *        what it wrote next went out where the refused chunk should have been, a hole the peer read as the
 *        stream; kept in the output, it was handed over again. The session ends (buffer_overflow),
 *        disposed of and its stream reset there: no later hand-over of it was scheduled.
 */
TEST(QuicAdapterServer, AChunkWhoseSendThrowsEndsTheSession) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto session = server.session_handle(5, 0); // held: the refusal disposes of it
    ASSERT_NE(session->publish("tail", std::size_t{4}), nullptr);
    raw->throw_on_data_send = true; // once

    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "its stream was left open until a hand-over nothing schedules";
    EXPECT_EQ(session->publish("more", std::size_t{4}), nullptr) << "the session went on past a hole in its stream";
    EXPECT_FALSE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 0u) << "bytes went out after the refused chunk";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "its stream was reset twice";
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow)}));
}

/**
 * @test A session held past the peer's reset of its own half still answers and finishes our half
 * @brief Huly QB-1283: every stream close told the session its stream was gone -- also the peer's reset
 *        of its own half, which leaves our sending half open. A session held past it took no output, sent no FIN, and
 *        was not even reset: our half was never closed, and the stream never closed. It is gone once the stream closes
 *        whole: told so then, as a session taken out of the registry is.
 */
TEST(QuicAdapterServer, ASessionHeldPastAPeersResetOfItsHalfStillAnswersAndFinishes) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0); // the application holds it
    ASSERT_NE(held, nullptr);
    const auto answered = raw->sent_stream_bytes;                                                       // its "ack!"
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset, true); // the peer's half
    server.poll();
    ASSERT_EQ(server.stream_session(5, 0), nullptr);

    EXPECT_NE(held->publish("bye!", std::size_t{4}), nullptr) << "a session whose sending half is still ours took no output";
    EXPECT_TRUE(server.finish_stream_session(*held)) << "our sending half could not be finished: the stream would never close";
    EXPECT_EQ(raw->fin_calls, 1);
    EXPECT_EQ(raw->sent_stream_bytes, answered + 4);

    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // now whole: `reset` too
    server.poll();
    held->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a session whose stream closed whole was never told: it reset the closed stream";
}

/**
 * @test A session taken out of the registry is told when its stream closes whole
 * @brief Huly QB-1283: the registry told only the sessions it held. One the application took out of it
 *        (`unregisterSession()`) while its stream went on never learnt that the stream closed: it took output for the
 *        closed stream, a flush said it went on, and ended, it reset the closed stream -- its close told again -- and
 *        left a mark no close would erase.
 */
TEST(QuicAdapterServer, ASessionTakenOutOfTheRegistryIsToldWhenItsStreamClosesWhole) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.unregisterSession(5, 0);                                                               // taken out, its stream going on
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // whole, as ngtcp2 reports it
    server.poll();

    EXPECT_EQ(held->publish("more", std::size_t{4}), nullptr) << "a session taken out took output for a stream that had closed";
    EXPECT_FALSE(server.flush_stream_session(*held)) << "a session taken out whose stream had closed was said to go on";
    held->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream that had closed was reset";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "a stream that had closed was remembered as ended";
}

/**
 * @test Data for the stream of a session taken out of the registry admits no second session
 * @brief Huly QB-1283: the registry no longer held the key, so the next data admitted a new session in
 *        the middle of the stream -- two sessions on one stream, and the end of the first reset the second's. What
 *        comes is dropped and given back while the session taken out lives and its stream goes on; that session still
 *        answers.
 */
TEST(QuicAdapterServer, DataForTheStreamOfASessionTakenOutAdmitsNoSecondSession) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    ASSERT_EQ(server.hooks, 1);
    server.unregisterSession(5, 0);
    const auto credited = raw->extended_bytes;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(server.hooks, 1) << "a second session was admitted in the middle of the stream";
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(raw->extended_bytes, credited + 4) << "what came for it was not given back";
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the peer kept sending into a session nobody fed";
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the stream's read was stopped twice";
    EXPECT_NE(held->publish("tail", std::size_t{4}), nullptr);
    EXPECT_TRUE(server.finish_stream_session(*held)) << "the session taken out lost its stream";
}

/**
 * @test A session taken out of the registry whose stream the program registers again is told its stream is gone
 * @brief Huly QB-1283: `register_stream_session()` on the stream of a session taken out installs another
 *        session for it -- the program's own choice. The one taken out still took output for that stream, and its end
 *        reset the stream of the new one. It is told its stream is gone.
 */
TEST(QuicAdapterServer, ASessionTakenOutWhoseStreamIsRegisteredAgainIsToldItsStreamIsGone) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto held = server.session_handle(5, 0);
    server.unregisterSession(5, 0); // taken out, its stream going on
    auto *const second = server.register_stream_session(5, 0);
    ASSERT_NE(second, nullptr);
    ASSERT_NE(second, held.get());

    EXPECT_EQ(held->publish("tail", std::size_t{4}), nullptr) << "two sessions took output for one stream";
    held->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the end of the session taken out reset the stream of the new one";
    EXPECT_EQ(server.stream_session(5, 0), second);
    EXPECT_FALSE(server.__is_ended_stream__(5, 0));
}

/**
 * @test A session taken out of the registry that ends gives back what its input still held
 * @brief Huly QB-1283: a session taken out that ends is remembered as ended, but gave nothing
 *        of its input back -- received, never read, and lost to the connection's window.
 */
TEST(QuicAdapterServer, ASessionTakenOutThatEndsGivesBackWhatItsInputHeld) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // a frame read, two bytes waiting for the next
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    ASSERT_EQ(raw->extended_bytes, 4u); // the frame it read
    server.unregisterSession(5, 0);

    held->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(raw->reset_stream_calls, 1) << "its stream goes on: its end resets it, as a registered session's";
    EXPECT_EQ(raw->extended_bytes, 6u) << "what its input still held was never given back";
}

namespace quic_adapter_test {

/// A session of the server taken out of the registry, its input holding two bytes the next frame waits for: its frame
/// read ("okay", 4 bytes given back), "ab" left. Returned held by the test, which drops it to make it die unended.
std::shared_ptr<ThrowingQuicStreamSession>
take_out_with_two_unread(ThrowingQuicServer &server, FakeQuicBackend &raw) {
    queue_stream_data(raw, 5, 0, "okayab");
    server.poll();
    auto held = server.session_handle(5, 0);
    if (held && raw.extended_bytes == 4u)
        server.unregisterSession(5, 0);
    return held;
}

} // namespace quic_adapter_test

/**
 * @test Data for the stream of a taken-out session its holder dropped unended resets the stream, admitting no session
 * @brief Huly QB-1283: the holder of a session taken out of the registry dropped it without ending it.
 *        Its entry was erased at the next data for its stream, which then admitted a second session in the middle of
 *        the stream, and what the first one's input held was lost to the connection's window. The stream is abandoned:
 *        it is remembered as ended and reset, and what the session held, and what came, is given back.
 */
TEST(QuicAdapterServer, DataForTheStreamOfATakenOutSessionItsHolderDroppedResetsTheStream) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
    ASSERT_NE(held, nullptr);
    ASSERT_EQ(server.__taken_out_count__(), 1u);
    held.reset(); // dropped by its holder, unended

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(server.hooks, 1) << "a second session was admitted in the middle of the abandoned stream";
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the abandoned stream was not reset";
    EXPECT_EQ(raw->extended_bytes, 4u + 2u + 4u) << "what the session held, or what came, was not given back";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test The whole close of the stream of a taken-out session its holder dropped gives back what the session held
 * @brief Huly QB-1283: the close found the entry dead and dropped it, and what the session's input held
 *        when it was taken out was lost to the connection's window. Nothing is reset: the stream is closed.
 */
TEST(QuicAdapterServer, TheCloseOfTheStreamOfATakenOutSessionItsHolderDroppedGivesBackWhatItHeld) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
    ASSERT_NE(held, nullptr);
    held.reset();

    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset);
    server.poll();
    EXPECT_EQ(raw->extended_bytes, 6u) << "what the session held was lost to the connection's window";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a closed stream was reset";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test A close of one half of the stream of a taken-out session its holder dropped resets our half
 * @brief Huly QB-1283: a close of one half leaves our sending half to the session's holder --
 *        and this one dropped it unended: nothing would ever end that half, and the peer waited for it. The dead entry
 *        was dropped there, silently. The stream is reset, remembered as ended, and what the session held given back.
 */
TEST(QuicAdapterServer, AHalfCloseOfTheStreamOfATakenOutSessionItsHolderDroppedResetsIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
    ASSERT_NE(held, nullptr);
    held.reset();

    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset, true); // the peer's half
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1) << "our half of the abandoned stream was left open: the peer waits for it";
    EXPECT_EQ(raw->extended_bytes, 6u) << "what the session held was lost to the connection's window";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test A taken-out session whose stream the program registers again gives back what it held, once, there
 * @brief Huly QB-1283: the session taken out was told its stream is gone and its entry kept while it
 *        owed input; the new session taken out in turn overwrote that entry, and the first one's end gave nothing back.
 *        What it held is given back at the registration now -- also when its holder had dropped it --, and its end
 *        gives back nothing more.
 */
TEST(QuicAdapterServer, ATakenOutSessionWhoseStreamIsRegisteredAgainGivesBackWhatItHeldOnce) {
    for (const bool dropped : {false, true}) {
        SCOPED_TRACE(dropped ? "its holder dropped it unended" : "its holder keeps it");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                      *raw = nullptr;
        quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
        ASSERT_NE(held, nullptr);
        if (dropped)
            held.reset();

        ASSERT_NE(server.register_stream_session(5, 0), nullptr);
        EXPECT_EQ(raw->extended_bytes, 6u) << "what the first session held was not given back at the registration";
        const auto second = server.session_handle(5, 0);
        server.unregisterSession(5, 0); // the second taken out in turn: its entry where the first one's was
        EXPECT_EQ(server.__taken_out_count__(), 1u);
        if (!dropped) {
            held->disconnect();
            EXPECT_FALSE(server.flush_stream_session(*held));
        }
        EXPECT_EQ(raw->extended_bytes, 6u) << "what the first session held was given back twice";
        EXPECT_EQ(raw->reset_stream_calls, 0) << "the first session's end reset the second one's stream";
        EXPECT_EQ(server.__taken_out_count__(), 1u) << "the second session's entry was lost";
    }
}

/**
 * @test A session its own read took out, then dropped unended, gives back at its stream's close what its input held
 * @brief Huly QB-1283: a session taken out while its read is on the stack has its unread input known
 *        only when that read returns; recorded then, it is what is given back when the session dies unended. Recorded
 *        at the take-out, it was nothing.
 */
TEST(QuicAdapterServer, ASessionItsOwnReadTookOutThenDroppedGivesBackWhatItHeldAtItsStreamsClose) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    std::shared_ptr<quic_adapter_test::ThrowingQuicStreamSession> taken;
    quic_adapter_test::quic_frame_hook = [&server, &taken, armed = true](quic_adapter_test::ThrowingQuicStreamSession &,
                                                                         std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        taken = server.session_handle(5, 0); // its read's own handler takes it out, the application keeping it
        server.unregisterSession(5, 0);
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // the frame it is taken out under; two bytes left unread
    server.poll();
    quic_adapter_test::quic_frame_hook = nullptr;
    ASSERT_NE(taken, nullptr);
    ASSERT_EQ(server.__taken_out_count__(), 1u);
    ASSERT_EQ(raw->extended_bytes, 4u);
    taken.reset(); // dropped, unended

    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset);
    server.poll();
    EXPECT_EQ(raw->extended_bytes, 6u) << "what its input held when its read returned was lost to the connection's window";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test A facade's own feed of the stream of a taken-out session admits no second session
 * @brief Huly QB-1283, by `feed_stream_data()`, which a facade of one's own calls directly: the facades
 *        of qb drop such data before the feed, and a facade of one's own relies on the feed's own drop. What comes is
 *        dropped and given back.
 */
TEST(QuicAdapterServer, AFacadesOwnFeedOfTheStreamOfATakenOutSessionAdmitsNoSecondSession) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.unregisterSession(5, 0);

    std::uint64_t credited = 0;
    EXPECT_FALSE(server.feed_crediting({5, 0, std::string_view{"more", 4}, false}, credited))
        << "data for a taken-out session's stream was taken";
    EXPECT_EQ(server.hooks, 1) << "a facade's own feed admitted a second session in the middle of the stream";
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(credited, 4u) << "what came was not given back through the feed's credit";
}

/**
 * @test A session finished then dropped past a stop of its read is not reset behind its FIN
 * @brief Huly QB-1283: a stop of our read closes one half -- natively reported twice, by the stop and
 *        by ngtcp2 --; the program finishes the session it holds (its FIN leaves) and drops it. The next report found
 *        it dropped and "abandoned", and reset the stream: RESET_STREAM behind the FIN, the unacknowledged response
 *        lost. A stream whose FIN left is finished, never reset.
 */
TEST(QuicAdapterServer, ASessionFinishedThenDroppedPastAStopOfItsReadIsNotResetBehindItsFin) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.stop_stream(5, 0, 0); // our read stopped: one half closed, the registry lets the held session go
    server.poll();
    ASSERT_EQ(server.stream_session(5, 0), nullptr);

    ASSERT_NE(held->publish("bye!", std::size_t{4}), nullptr);
    EXPECT_TRUE(server.finish_stream_session(*held));
    held.reset(); // dropped, finished
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::stop_sending, true);
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream whose FIN left was reset behind it";
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the stream was stopped again at our own stop's report";
    EXPECT_EQ(raw->fin_calls, 1);
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test Data for the stream of a taken-out session finished then dropped stops the peer's half, never resets ours
 * @brief Huly QB-1283: the data found the session dropped and reset the stream behind its FIN. The
 *        stream is finished: what comes is dropped, given back, and the peer's half stopped, as a finished session's.
 */
TEST(QuicAdapterServer, DataForTheStreamOfATakenOutSessionFinishedThenDroppedStopsItAndResetsNothing) {
    for (const bool finished_first : {false, true}) {
        SCOPED_TRACE(finished_first ? "finished, then taken out" : "taken out, then finished");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                      *raw = nullptr;
        quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
        server.poll();
        auto held = server.session_handle(5, 0);
        ASSERT_NE(held, nullptr);
        if (!finished_first)
            server.unregisterSession(5, 0);
        ASSERT_NE(held->publish("bye!", std::size_t{4}), nullptr);
        EXPECT_TRUE(server.finish_stream_session(*held));
        if (finished_first)
            server.unregisterSession(5, 0); // its entry is made after its FIN left
        const auto credited = raw->extended_bytes;
        held.reset();

        quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
        server.poll();
        EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream whose FIN left was reset";
        EXPECT_EQ(raw->stop_stream_calls, 1) << "the peer's half of the finished stream was not stopped";
        EXPECT_EQ(server.hooks, 1) << "a second session was admitted in the middle of the stream";
        EXPECT_EQ(raw->extended_bytes, credited + 4) << "what came was not given back";
    }
}

/**
 * @test A session only the registry holds at a close of one half leaves our half reset there
 * @brief Huly QB-1283: past a close of one half our sending half is its session's -- kept only when
 *        someone else held it. Held by the registry alone, it died at the erase, and our half stayed open: nothing
 *        would answer, finish or reset it. Every such session is kept, and one that dies there is settled at once.
 */
TEST(QuicAdapterServer, ASessionOnlyTheRegistryHoldsAtACloseOfOneHalfLeavesOurHalfReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    ASSERT_NE(server.stream_session(5, 0), nullptr);
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset, true); // the peer's half
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1) << "our half of the stream was left open";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test Data admitted outside a dispatch for a taken-out stream whose close is queued stops it before anything else
 * @brief Huly QB-1283: the drop of such data gave its bytes back, then read and wrote the taken-out
 *        entry. Outside a dispatch -- a facade of one's own calling __admit_stream_data__() -- the credit drains the
 *        endpoint's events, whose whole close of the stream erased that entry: a use after free (AddressSanitizer reads
 *        it). The stop is decided and recorded before any call.
 */
TEST(QuicAdapterServer, DataAdmittedOutsideADispatchForATakenOutStreamWhoseCloseIsQueuedStopsItFirst) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.unregisterSession(5, 0);
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // queued, undispatched

    EXPECT_FALSE(server.admit({5, 0, std::string_view{"more", 4}, false}));
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the peer's half was not stopped";
    EXPECT_EQ(server.__taken_out_count__(), 0u) << "the whole close did not settle the taken-out session";
}

/**
 * @test A registration for a stream whose close is queued is forgotten at that close
 * @brief Huly QB-1283: the registration of a stream whose taken-out session owed input gave that input
 *        back before the new session existed; outside a dispatch the credit drained the endpoint's events, and the
 *        queued close of the stream forgot nothing -- the new session stayed registered for a closed stream. What is
 *        owed is given back once the new session is registered: the close forgets it.
 */
TEST(QuicAdapterServer, ARegistrationForAStreamWhoseCloseIsQueuedIsForgottenAtThatClose) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    const auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
    ASSERT_NE(held, nullptr);
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // queued, undispatched

    EXPECT_EQ(server.register_stream_session(5, 0), nullptr) << "a session was registered for the stream that closed";
    server.poll();
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "a session stayed registered for a closed stream";
    EXPECT_EQ(server.session_count(), 0u);
    EXPECT_EQ(raw->extended_bytes, 6u) << "what the taken-out session held was not given back";
}

/**
 * @test A taken-out session dropped while its stream sees no more event is settled at the endpoint's next event
 * @brief Huly QB-1283: a dropped session's entry was settled only at its own stream's next event, which
 *        may never come (the peer waiting for our half): our half stayed open, what it held was lost to the
 *        connection's window, and the entry stayed. Its destruction is counted, and the next event of any stream
 *        settles it.
 */
TEST(QuicAdapterServer, ATakenOutSessionDroppedWhoseStreamSeesNoMoreEventIsSettledAtTheNextEventOfAnother) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
    ASSERT_NE(held, nullptr);
    held.reset();
    ASSERT_EQ(server.__taken_out_count__(), 1u);

    quic_adapter_test::queue_stream_data(*raw, 5, 4, "okay"); // another stream's event
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream the dropped session left was never reset";
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(raw->extended_bytes, 4u + 2u + 4u) << "what the dropped session held was not given back";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test A session taken out that nobody else holds leaves its stream reset, never to a second session
 * @brief Huly QB-1283: a take-out was remembered only when the session had other owners -- and qb's own
 *        frames counted as owners: taken out by its own handler it was kept, taken out from elsewhere it died untold,
 *        and the next data admitted a second session in the middle of its stream. Every take-out is remembered: this
 *        one dies at once, and its stream is settled at the next call.
 */
TEST(QuicAdapterServer, ASessionTakenOutThatNobodyElseHoldsLeavesItsStreamResetNotToASecondSession) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    ASSERT_EQ(server.hooks, 1);
    server.unregisterSession(5, 0); // nobody else holds it: it dies here

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(server.hooks, 1) << "the next data admitted a second session in the middle of the stream";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream it left was never reset";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test A session disposed of directly leaves its stream reset and its input given back, never to a second session
 * @brief Huly QB-1283: a `dispose()` made outside the session's end -- which marks its stream first -- erased
 *        its entry (taken out) or forgot it (registered): what its input held was lost, its stream never reset, and the
 *        next data admitted a second session mid-stream. It is settled as a session that left its stream unended.
 */
TEST(QuicAdapterServer, ASessionDisposedOfDirectlyLeavesItsStreamResetNotToASecondSession) {
    for (const bool taken_out : {true, false}) {
        SCOPED_TRACE(taken_out ? "taken out of the registry" : "registered");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                      *raw = nullptr;
        quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab");
        server.poll();
        const auto held = server.session_handle(5, 0);
        ASSERT_NE(held, nullptr);
        ASSERT_EQ(raw->extended_bytes, 4u);
        if (taken_out)
            server.unregisterSession(5, 0);
        held->dispose();

        quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
        server.poll();
        EXPECT_EQ(server.hooks, 1) << "the next data admitted a second session in the middle of the stream";
        EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream it left was never reset";
        EXPECT_EQ(raw->extended_bytes, 4u + 2u + 4u) << "what it held, or what came, was not given back";
        EXPECT_EQ(server.__taken_out_count__(), 0u);
    }
}

/**
 * @test A failure after the backend took a chunk does not end its session
 * @brief Huly QB-1283: the send's own packet drain ran after the backend took the chunk; what it threw
 *        left the send, which the hand-over reads as the backend's refusal -- the session ended, its stream reset,
 *        though the bytes were sent. The endpoint holds it: it goes on from the outermost call, the session goes on.
 */
TEST(QuicAdapterServer, AFailureAfterTheBackendTookAChunkDoesNotEndItsSession) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto session = server.session_handle(5, 0);
    ASSERT_NE(session->publish("data", std::size_t{4}), nullptr);
    raw->throw_on_next_packet_drain = true; // the send's own drain, once the backend took the chunk

    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error) << "what failed was lost";
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a chunk the backend took was read as refused: its stream reset";
    ASSERT_NE(session->publish("more", std::size_t{4}), nullptr) << "the session was ended";
    EXPECT_TRUE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 8u);
}

/**
 * @test A session its protocol ended whose FIN the backend refuses leaves its stream reset
 * @brief Huly QB-1283: the hand-over of a session its protocol ended disposes of it and remembers its
 *        stream as finished, then sends the FIN. Refused, the FIN never left, nothing would end the stream, and its
 *        mark stopped the peer's half as a finished stream's. It is remembered as reset, and reset.
 */
TEST(QuicAdapterServer, ASessionItsProtocolEndedWhoseFinIsRefusedLeavesItsStreamReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->throw_on_fin_send   = true;                          // once
    raw->reset_reports_close = false;                         // the mark read below: a close of the stream would erase it
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "end!"); // its protocol ends it: delivered, then the FIN
    EXPECT_THROW(server.poll(), std::runtime_error);
    EXPECT_EQ(raw->fin_calls, 0);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream whose FIN did not leave was left open";
    EXPECT_TRUE(server.__is_ended_stream__(5, 0));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 0) << "the reset stream was read as finished";
}

/**
 * @test A session whose handler registers another session for its stream, then ends, does not reset that stream
 * @brief Huly QB-1283: the read of a session that ended reset its stream -- by then another session's, which
 *        the session's handler registered for it. A stream no longer the session's own is not reset.
 */
TEST(QuicAdapterServer, ASessionWhoseHandlerRegistersAnotherForItsStreamThenEndsDoesNotResetIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::ThrowingQuicStreamSession *second = nullptr;
    quic_adapter_test::quic_frame_hook                   = [&server, &second, armed = true](quic_adapter_test::ThrowingQuicStreamSession &self,
                                                                                            std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        server.unregisterSession(5, 0);
        second = server.register_stream_session(5, 0); // its stream is the new session's now
        self.disconnect();                             // and it ends
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    quic_adapter_test::quic_frame_hook = nullptr;
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the stream of the session registered for it was reset";
    EXPECT_EQ(server.stream_session(5, 0), second);
}

/**
 * @test A session its creation hook takes out of the registry leaves no session to tell
 * @brief Huly QB-1283: a creation hook that unregisters its own session refuses it -- its stream reset.
 *        The admission's own owner made it look held by someone, and it was kept to be told of its stream's close: one
 *        entry per refused stream, never dropped, each holding the dead session's memory.
 */
TEST(QuicAdapterServer, ASessionItsCreationHookTakesOutLeavesNoSessionToTell) {
    FakeQuicBackend                          *raw = nullptr;
    quic_adapter_test::RemovingHookQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.on_create = quic_adapter_test::RemovingHookQuicServer::action::unregister_self;
    for (std::uint64_t stream = 0; stream < 12; stream += 4)
        quic_adapter_test::queue_stream_data(*raw, 5, stream, "okay");
    server.poll();
    ASSERT_EQ(server.created, 3);
    EXPECT_EQ(raw->reset_stream_calls, 3);
    EXPECT_EQ(server.__taken_out_count__(), 0u) << "a refused session was kept as one taken out";
}

/**
 * @test A server-associated session that ends forgets itself, not the session the registry now holds under its ids
 * @brief Huly QB-1283 (pre-existing): its dispose() handed it back by its ids (`disconnected(connection,
 *        stream)`), which erased whatever the registry held under them -- on a reconnected connector, whose stream ids
 *        start again, the new connection's live session, freed and its pointer left dangling. It hands itself back.
 */
TEST(QuicAdapterServer, AServedSessionThatEndsForgetsItselfNotTheSessionNowUnderItsIds) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto first = server.session_handle(5, 0);            // the application holds it
    server.clearSessions(5);                                   // its connection's sessions cleared
    auto *const second = server.register_stream_session(5, 0); // the same ids, another session
    ASSERT_NE(second, nullptr);
    ASSERT_NE(second, first.get());

    first->disconnect(9);
    EXPECT_FALSE(server.flush_stream_session(*first));
    EXPECT_EQ(server.stream_session(5, 0), second) << "the hand-back of the session that ended erased the one now under its ids";
}

/**
 * @test A session ended under a read nested in its own read is given back once
 * @brief Huly QB-1283: a session's end gives its input back unless a read is feeding it -- that read gives
 *        back the whole of what it was handed. The read feeding it may be an outer one, under which a facade of one's
 *        own feeds another session whose handler ends the first: read as fed by the innermost read alone, its input was
 *        given back at its end and again by its read.
 */
TEST(QuicAdapterServer, ASessionEndedUnderANestedReadIsGivenBackOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    std::uint64_t outer = 0, inner = 0;
    quic_adapter_test::quic_frame_hook = [&server, &inner, outer_armed = true, inner_armed = true](
                                             quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) mutable {
        if (session.id() == 0 && std::exchange(outer_armed, false)) {
            static_cast<void>(server.feed_crediting({5, 4, std::string_view{"bbbb", 4}, false}, inner)); // a read in the read
            return true;
        }
        if (session.id() == 4 && std::exchange(inner_armed, false)) {
            auto *const first = server.stream_session(5, 0);
            first->disconnect();                                  // the session the outer read feeds ends...
            static_cast<void>(server.flush_stream_session(5, 0)); // ...under the inner read
            return true;
        }
        return false;
    };

    static_cast<void>(server.feed_crediting({5, 0, std::string_view{"okayabc", 7}, false}, outer));
    EXPECT_EQ(raw->extended_bytes, 0u) << "the end gave back the input of a session an outer read was feeding: counted twice";
    EXPECT_EQ(outer, 7u) << "the outer read did not give back the whole of what it was handed";
    EXPECT_EQ(inner, 4u);
}

/**
 * @test A stream that closes while a read of another session is nested in its own read is given back once
 * @brief Huly QB-1283: the session a read feeds was one pointer, the innermost. A facade of one's own
 *        feeds a session whose handler feeds another, whose handler sends on the first's stream -- the send delivers
 *        that stream's close: the outer session, not the innermost, was taken for one no read was feeding; its input
 *        was given back at the close, and again by its read. The reads are a stack now.
 */
TEST(QuicAdapterServer, AStreamThatClosesUnderANestedReadIsGivenBackOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    std::uint64_t outer = 0, inner = 0;
    quic_adapter_test::quic_frame_hook = [&server, raw, &inner, outer_armed = true, inner_armed = true](
                                             quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) mutable {
        if (session.id() == 0 && std::exchange(outer_armed, false)) {
            static_cast<void>(server.feed_crediting({5, 4, std::string_view{"bbbb", 4}, false}, inner)); // a read in the read
            return true;
        }
        if (session.id() == 4 && std::exchange(inner_armed, false)) {
            raw->close_stream_on_send = true; // the send's drain delivers the OUTER stream's close
            server.send_stream_data(5, 0, std::string_view{"x"});
            raw->close_stream_on_send = false;
            return true;
        }
        return false;
    };

    static_cast<void>(server.feed_crediting({5, 0, std::string_view{"okayabc", 7}, false}, outer));
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the close did not forget the outer session";
    EXPECT_EQ(raw->extended_bytes, 0u) << "the close gave back the input of a session an outer read was feeding: counted twice";
    EXPECT_EQ(outer, 7u) << "the outer read did not give back the whole of what it was handed";
    EXPECT_EQ(inner, 4u);
}

/**
 * @test A session the application holds past its connection's close is neither reset nor remembered when it ends
 * @brief Huly QB-1283: a connection's close clears its sessions (`clearSessions()`); one the application
 *        still holds learns that its stream is gone with it. Ended and flushed after, it resets no stream of a
 *        connection that is gone, and leaves no mark -- nothing would ever erase it (the
 *        cleared connection's form of a session held past its stream's close).
 */
TEST(QuicAdapterServer, ASessionHeldPastItsConnectionsCloseIsNeitherResetNorRemembered) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0); // the application holds it
    ASSERT_NE(held, nullptr);
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 5, 0, 0, "gone", {}});
    server.poll();
    ASSERT_EQ(server.stream_session(5, 0), nullptr) << "the connection's close did not clear its sessions";

    held->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*held));
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream of a connection that is gone was reset";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "a stream of a connection that is gone was remembered: nothing will erase it";

    // Every connection's sessions cleared at once (clearSessions()): the same.
    quic_adapter_test::queue_stream_data(*raw, 6, 0, "okay");
    server.poll();
    const auto other = server.session_handle(6, 0);
    ASSERT_NE(other, nullptr);
    server.clearSessions();
    other->disconnect();
    EXPECT_FALSE(server.flush_stream_session(*other));
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream of a cleared registry was reset";
    EXPECT_FALSE(server.__is_ended_stream__(6, 0)) << "a stream of a cleared registry was remembered";
}

/**
 * @test A facade of one's own that admits data outside a dispatch hears a handler's throw once the hand-over is done
 * @brief Huly QB-1283: __admit_stream_data__() opened no scope. Called outside a dispatch, each send of the
 *        hand-over was the endpoint's outermost call, and what a handler under it threw left between the send and the
 *        release of its bytes: the next hand-over sent them again. It is one call of the endpoint now.
 */
TEST(QuicAdapterServer, AFacadeOfOnesOwnAdmittingDataHearsAThrowOnceItsHandOverIsDone) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->ack_on_send_stream_data = true; // the answer's send delivers its ack...
    server.throw_on_ack          = true; // ...whose handler throws

    EXPECT_THROW(static_cast<void>(server.admit({5, 0, std::string_view{"ping", 4}, false})), std::runtime_error)
        << "the admission did not hear the handler's throw";
    EXPECT_EQ(raw->sent_stream_bytes, 4u) << "the answer did not go out";
    ASSERT_NE(server.stream_session(5, 0), nullptr);
    EXPECT_TRUE(server.flush_stream_session(5, 0));
    EXPECT_EQ(raw->sent_stream_bytes, 4u) << "the bytes sent under the throw were sent again";
}

/**
 * @test A finish whose FIN the transport refuses leaves no finish of its on the stack
 * @brief Huly QB-1283: the finishes on the stack are told when their session's FIN goes out. A finish whose
 *        send threw left its frame -- on its own stack, gone -- for the next finish to walk; the frame is popped on
 *        every way out now. Read under AddressSanitizer (detect_stack_use_after_return) for the walk itself.
 */
TEST(QuicAdapterServer, AFinishWhoseFinTheTransportRefusesLeavesNoFinishOnTheStack) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const first  = server.register_stream_session(5, 0);
    auto *const second = server.register_stream_session(5, 4);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);

    raw->throw_on_fin_send = true;
    EXPECT_THROW(static_cast<void>(server.finish_stream_session(*first)), std::runtime_error);
    EXPECT_TRUE(server.finish_stream_session(*second)) << "the next finish lost its FIN";
    EXPECT_EQ(raw->fin_calls, 1);
}

// =============================================================================
// A STREAM SESSION OF A TYPE OF ONE'S OWN (Huly QB-1283)
// =============================================================================

namespace quic_adapter_test {

class OwnQuicStreamSession;
/// Run from an own-type session's on(event::eos), when set.
std::function<void(OwnQuicStreamSession &)> own_eos_hook;

/// A stream session of a type of one's own: none of qb's stream-session base, so none of the stream state qb keeps
/// on a session -- that its stream is gone, that its FIN went out. The io handler goes by its registry for it, as
/// before (`tracks_stream()` is false), and one FIN per stream is the finishes on the stack's to keep. What the handler
/// asks of the type is what 3.3.0's asked: its ids, its input, its output, `dispose()` after a read that says it ends
/// with nothing left to write, and `on(event::eos)`. What it says of itself under the names of qb's io base is its own --
/// here a player's: away, out of the game --, and nobody's to ask: every session of the type checks that at its end.
class OwnQuicStreamSession {
public:
    explicit OwnQuicStreamSession(std::uint64_t stream_id) noexcept
        : _stream_id(stream_id) {}

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _stream_id;
    }
    [[nodiscard]] std::uint64_t
    connection_id() const noexcept {
        return _connection_id;
    }
    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        _connection_id = connection_id;
        _stream_id     = stream_id;
    }
    ~OwnQuicStreamSession() {
        EXPECT_EQ(asked, 0) << "the registry asked the program's own members, found by their names";
    }
    [[nodiscard]] bool
    is_connected() const noexcept {
        ++asked;
        return false;
    }
    [[nodiscard]] bool
    is_disposed() const noexcept {
        ++asked;
        return true;
    }
    void
    disconnect(int = 0) noexcept {
        ++asked;
    }
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        ++asked;
        return 3;
    }
    [[nodiscard]] OwnQuicStreamSession *
    protocol() noexcept {
        ++asked;
        return this;
    }
    [[nodiscard]] bool
    ok() const noexcept {
        ++asked;
        return false;
    }
    struct base_io_t {};
    void
    dispose() noexcept {
        ++disposed;
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }
    [[nodiscard]] qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    void
    publish(std::string_view data) {
        std::memcpy(_out.allocate_back(data.size()), data.data(), data.size());
    }
    void
    on(qb::io::async::event::eos &&) {
        ++quic_eos;
        if (own_eos_hook)
            own_eos_hook(*this);
    }
    /// Its input, which the io handler feeds: `process()` takes all of it, or none when the case says it keeps it, and
    /// answers what the case armed, or throws when asked -- a type of one's own owes no `noexcept` there.
    bool
    append(std::string_view data) {
        if (refuses && !keeps)
            return false;
        std::memcpy(_in.allocate_back(data.size()), data.data(), data.size());
        return !refuses;
    }
    bool
    process() {
        if (throw_in_process)
            throw std::runtime_error("an own-type session's process() threw");
        if (!keeps)
            _in.reset();
        return at_read ? at_read(*this) : true;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }

    bool                                        throw_in_process = false;
    bool                                        refuses          = false; ///< its append() says no
    bool                                        keeps            = false; ///< its input stays what it was given
    std::function<bool(OwnQuicStreamSession &)> at_read;                  ///< run by its read: whether the session goes on
    int                                         disposed = 0;
    mutable int                                 asked    = 0; ///< the program's own members, called

private:
    std::uint64_t             _connection_id = 0;
    std::uint64_t             _stream_id     = 0;
    qb::allocator::pipe<char> _in;
    qb::allocator::pipe<char> _out;
};

class OwnSessionQuicServer : public qb::io::async::quic::server<OwnSessionQuicServer, OwnQuicStreamSession> {
public:
    using server::server;

    std::function<void(qb::io::async::quic::event::stream_data_acked const &)> ack_step; ///< a test's own step at an ack
    int                                                                        told = 0; ///< the data it was told of

    void
    on(qb::io::async::quic::event::stream_data_acked const &ev) {
        if (ack_step)
            ack_step(ev);
    }
    void
    on(qb::io::async::quic::event::stream_data const &) {
        ++told;
    }
};

} // namespace quic_adapter_test

/**
 * @test A finish of a session of one's own type that finishes itself from its on(eos) sends one FIN
 * @brief Huly QB-1283: a session of qb's own base carries that its FIN went out; one of a type of one's own
 *        carries nothing, and one FIN per stream is the finishes on the stack's to keep -- the finish that sent it
 *        tells the one around it. Without, the outer finish sent a second FIN. Every other case here is
 *        of qb's own base: this one, and the two after it, are the registry's rule that such a type still goes by.
 */
TEST(QuicAdapterServer, AFinishOfAnOwnTypesSessionThatFinishesItselfFromItsEosSendsOneFin) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    bool inner                      = false;
    quic_adapter_test::own_eos_hook = [&server, &inner, armed = true](quic_adapter_test::OwnQuicStreamSession &self) mutable {
        if (std::exchange(armed, false)) // once
            inner = server.finish_stream_session(self);
    };

    EXPECT_TRUE(server.finish_stream_session(*session)) << "the finish said no FIN went out";
    EXPECT_TRUE(inner);
    EXPECT_EQ(raw->fin_calls, 1) << "the stream was finished twice";
    quic_adapter_test::own_eos_hook = nullptr;
}

/**
 * @test A flush of a session of one's own type that a handler under its send unregisters says it ended
 * @brief Huly QB-1283: a type of one's own goes by the registry: held before the hand-over and
 *        not after, it is read as gone -- the close a send delivers forgets it so. A session of qb's own base is read
 *        by its stream instead (`ASessionAHandlerUnderItsHandOverUnregistersGoesOn`).
 */
TEST(QuicAdapterServer, AFlushOfAnOwnTypesSessionAHandlerUnderItsSendUnregistersSaysItEnded) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    const auto keep              = server.session_handle(5, 0); // the application's own reference
    raw->ack_on_send_stream_data = true;                        // the send's drain delivers its ack...
    server.ack_step              = [&server](qb::io::async::quic::event::stream_data_acked const &ev) {
        server.unregisterSession(ev.connection_id, ev.id); // ...whose handler takes the session out of the registry
    };

    session->publish("tail");
    EXPECT_FALSE(server.flush_stream_session(*session)) << "a session of one's own type the registry let go of under its "
                                                           "send was said to go on";
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
}

/**
 * @test A session of one's own type whose read ends it after its stream's close leaves no mark
 * @brief Huly QB-1283: a type of one's own goes by the registry: a read that says it ends once the registry no
 *        longer holds it -- a handler of the read let it go, as its stream's close does --, its stream is not remembered
 *        as ended nor reset: no close would ever come to erase the mark. It is disposed of, once, as every read that
 *        ends with nothing left to write. A session of qb's own base is read by its stream
 *        (`ASessionHeldPastItsStreamsCloseLeavesNoMarkWhenItEnds`).
 */
TEST(QuicAdapterServer, AnOwnTypesSessionWhoseReadEndsItAfterTheRegistryLetItGoLeavesNoMark) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto held = server.session_handle(5, 0); // the application holds it
    ASSERT_NE(held, nullptr);
    held->at_read = [&server](auto &) {
        server.unregisterSession(5, 0);
        return false;
    };
    raw->reset_reports_close = false;
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "last");
    server.poll();
    ASSERT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(held->disposed, 1);
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream that was its own no more was reset";
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "a session past its stream's close left a mark no close will erase";
    EXPECT_EQ(raw->extended_bytes, 4u) << "what its read took was not given back";
}

/**
 * @test A session of one's own type is asked and told what 3.3.0's registry asked and told it, whatever its class says
 *       of itself under a name of qb's io base
 * @brief Huly QB-1284: the registry asked such a type `is_connected()`, `is_disposed()`, `disconnect(int)`,
 *        `disconnection_reason()` and `protocol()` by their names alone. They are the program's: a player that is away lost
 *        its answer, and its stream was reset. Four reads: one answered -- its answer sent, the server told --; one whose
 *        `append()` refuses the data -- its stream reset, its `dispose()` not called --; one that says it ends with
 *        an answer to write -- sent, the session goes on --; one that says it ends with nothing to write -- disposed of,
 *        once, its stream reset, the credit after it.
 */
TEST(QuicAdapterServer, ASessionOfOnesOwnTypeIsServedAsBeforeWhateverItSaysOfItself) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    const auto opens = [&server](std::uint64_t stream_id) {
        static_cast<void>(server.register_stream_session(5, stream_id));
        return server.session_handle(5, stream_id);
    };
    const auto reads = [&server, raw](std::uint64_t stream_id) {
        quic_adapter_test::queue_stream_data(*raw, 5, stream_id, "ping");
        server.poll();
    };
    raw->reset_reports_close = false;
    {
        const auto session = opens(0);
        ASSERT_NE(session, nullptr);
        session->at_read = [](auto &self) {
            self.publish("pong!");
            return true;
        };
        reads(0);
        EXPECT_EQ(raw->sent_stream_bytes, 5u) << "its answer was not handed over";
        EXPECT_EQ(server.told, 1) << "the server was not told the data";
        session->at_read = [](auto &self) { // an answer, and it says it ends
            self.publish("bye");
            return false;
        };
        reads(0);
        EXPECT_EQ(raw->sent_stream_bytes, 8u) << "the answer of a read that ends was not handed over";
        EXPECT_EQ(session->disposed, 0) << "a session with something to write was disposed of";
        EXPECT_EQ(raw->reset_stream_calls, 0);
        EXPECT_EQ(server.stream_session(5, 0), session.get());
        EXPECT_EQ(raw->extended_bytes, 8u);
    }
    {
        const auto session = opens(4);
        ASSERT_NE(session, nullptr);
        session->refuses = true;
        reads(4);
        EXPECT_EQ(raw->reset_stream_calls, 1);
        EXPECT_EQ(session->disposed, 0) << "3.3.0 disposes of no session for data its append() refuses";
        EXPECT_EQ(raw->extended_bytes, 12u) << "the data it refused was not given back";
        EXPECT_TRUE(server.__is_ended_stream__(5, 4));
    }
    {
        const auto session = opens(8);
        ASSERT_NE(session, nullptr);
        session->at_read = [](auto &) {
            return false;
        };
        const int told = server.told;
        reads(8);
        EXPECT_EQ(session->disposed, 1);
        EXPECT_EQ(raw->reset_stream_calls, 2);
        EXPECT_EQ(raw->reset_stream_id, 8u);
        EXPECT_EQ(raw->extended_bytes, 16u);
        EXPECT_EQ(server.told, told) << "the server was told the data of a stream it reset";
        reads(8); // what the backend still had of it
        EXPECT_EQ(session->disposed, 1) << "a stream remembered as ended was fed to its session";
        EXPECT_EQ(raw->reset_stream_calls, 2) << "it was reset again";
        EXPECT_EQ(raw->extended_bytes, 20u);
    }
}

/**
 * @test What a session of one's own type was given is given back once, whatever of it the session keeps
 * @brief A type of one's own may leave its input as it was when its read ends or its `append()` refuses the data: the
 *        registry gives the stream's bytes back then, after the reset, and holds the session until the stream closes,
 *        which gives nothing of them again. A refusal gives back what the input held before the data and the data, stored
 *        or not. What one that goes on holds is given back at its stream's close.
 */
TEST(QuicAdapterServer, WhatASessionOfOnesOwnTypeKeepsIsGivenBackOnce) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->reset_reports_close = false;
    const auto reads         = [&server, raw](std::uint64_t stream_id) {
        quic_adapter_test::queue_stream_data(*raw, 5, stream_id, "ping");
        server.poll();
    };
    const auto closes = [&server, raw](std::uint64_t stream_id) {
        quic_adapter_test::queue_stream_closed(*raw, 5, stream_id, qb::io::quic::stream_close_reason::reset);
        server.poll();
        EXPECT_EQ(server.stream_session(5, stream_id), nullptr);
    };
    std::uint64_t stream_id = 0;
    for (const bool refuses : {false, true}) {
        SCOPED_TRACE(refuses ? "its append() refuses the data" : "its read ends");
        const auto before = raw->extended_bytes;
        static_cast<void>(server.register_stream_session(5, stream_id));
        const auto session = server.session_handle(5, stream_id);
        ASSERT_NE(session, nullptr);
        session->keeps = true;
        reads(stream_id);
        EXPECT_EQ(raw->extended_bytes, before) << "given back while the session holds it and goes on";
        session->refuses = refuses;
        session->at_read = [](auto &) {
            return false;
        };
        reads(stream_id);
        EXPECT_EQ(session->pendingRead(), 8u) << "the case needs a session that keeps its input";
        EXPECT_EQ(raw->extended_bytes, before + 8) << "given back at its end";
        closes(stream_id);
        EXPECT_EQ(raw->extended_bytes, before + 8) << "given back again at its stream's close";
        stream_id += 4;
    }
    static_cast<void>(server.register_stream_session(5, stream_id));
    const auto going_on = server.session_handle(5, stream_id);
    ASSERT_NE(going_on, nullptr);
    going_on->keeps   = true;
    const auto before = raw->extended_bytes;
    reads(stream_id);
    EXPECT_EQ(raw->extended_bytes, before);
    closes(stream_id);
    EXPECT_EQ(raw->extended_bytes, before + 4) << "what a session that went on held is not given back at the close";
}

/**
 * @test What a session of one's own type holds is given back once when its stream closes one half at a time
 * @brief The close of one half lets the session go, and gives back what it holds unless its read ended: that was given
 *        back at the end. The close of the whole stream, after it, finds no session. One the program took out of the
 *        registry took its input with it: neither close gives any of it back.
 */
TEST(QuicAdapterServer, WhatASessionOfOnesOwnTypeHoldsIsGivenBackOnceAcrossTheClosesOfItsTwoHalves) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->reset_reports_close = false;
    enum class is : std::uint8_t { going_on, ended, taken_out };
    std::uint64_t stream_id = 0;
    for (const auto it : {is::going_on, is::ended, is::taken_out}) {
        SCOPED_TRACE(it == is::going_on ? "it goes on" : it == is::ended ? "its read ended" : "it was taken out");
        const auto before = raw->extended_bytes;
        static_cast<void>(server.register_stream_session(5, stream_id));
        const auto session = server.session_handle(5, stream_id); // held past both closes
        ASSERT_NE(session, nullptr);
        session->keeps   = true;
        session->at_read = [it](auto &) {
            return it != is::ended;
        };
        quic_adapter_test::queue_stream_data(*raw, 5, stream_id, "ping");
        server.poll();
        EXPECT_EQ(raw->extended_bytes, before + (it == is::ended ? 4 : 0));
        if (it == is::taken_out)
            server.unregisterSession(5, stream_id);
        for (const bool one_half : {true, false}) {
            SCOPED_TRACE(one_half ? "the peer's half closes" : "the stream closes whole");
            quic_adapter_test::queue_stream_closed(*raw, 5, stream_id, qb::io::quic::stream_close_reason::reset, one_half);
            server.poll();
            EXPECT_EQ(server.stream_session(5, stream_id), nullptr);
            EXPECT_EQ(raw->extended_bytes, before + (it == is::taken_out ? 0 : 4));
        }
        EXPECT_EQ(session->pendingRead(), 4u) << "the case needs a session that keeps its input";
        stream_id += 4;
    }
}

/**
 * @test The output of a session of one's own type that a send refused leaves is still its output
 * @brief Huly QB-1284: the hand-over takes each chunk out of the output before its send. A session of qb's own base ends
 *        when the backend refuses one; a type of one's own has no end the registry knows of, and its stream goes on: the
 *        chunk goes back, before what a handler under the send wrote, and the next hand-over sends the whole, as 3.3.0's
 *        did, whose send read the chunk in place. Lost, the peer read a stream with a hole in it.
 */
TEST(QuicAdapterServer, WhatARefusedSendLeavesOfAnOwnTypesOutputIsSentByTheNextHandOver) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("one, ");
    raw->throw_on_data_send = true;
    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error);
    raw->throw_on_data_send = false;
    ASSERT_EQ(raw->sent_stream_bytes, 0u) << "the send was not refused: the case proves nothing";
    EXPECT_EQ(session->pendingWrite(), 5u) << "the chunk a refused send left was lost";
    session->publish("two");
    EXPECT_TRUE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 8u);
    EXPECT_EQ(raw->reset_stream_calls, 0);
    raw->throw_on_fin_send = true; // nor does a refused FIN end it: `disconnect(int)` is the program's
    EXPECT_THROW(static_cast<void>(server.finish_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->fin_calls, 0);
    EXPECT_EQ(raw->reset_stream_calls, 0);
}

/**
 * @test A finish of a session of one's own type under its own FIN's send sends no second FIN
 * @brief Huly QB-1283: one FIN per stream for a type of one's own is the finishes on the stack's to keep. A
 *        finish under the FIN's send -- from the ack its drain delivers -- pushed a frame of its own, which the FIN
 *        counted before it never reached: it sent a second FIN. It reads the finishes of the session on the stack.
 */
TEST(QuicAdapterServer, AFinishOfAnOwnTypesSessionUnderItsOwnFinsSendSendsNoSecondFin) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    bool inner                   = true;
    raw->ack_on_send_stream_data = true; // the FIN's drain delivers its ack...
    server.ack_step              = [&server, &inner, armed = true](qb::io::async::quic::event::stream_data_acked const &ev) mutable {
        if (std::exchange(armed, false)) // ...whose handler finishes the same session
            inner = server.finish_stream_session(ev.connection_id, ev.id);
    };

    EXPECT_TRUE(server.finish_stream_session(*session));
    EXPECT_FALSE(inner) << "the finish under the FIN's send said a FIN went out";
    EXPECT_EQ(raw->fin_calls, 1) << "the stream was finished twice";
}

/**
 * @test A read of a session of one's own type whose process() throws leaves no read on the stack
 * @brief Huly QB-1283: `process()` is noexcept for qb's own base, not for a type of one's own. The read's
 *        frame was pushed and popped around it by hand: thrown through, the frame was left on the stack, dead, and the
 *        next close read it -- a use of a dead stack frame (ASan: stack-use-after-return), and the closed stream's
 *        input left to a read that was no more, never given back. The frame is popped on every way out of the read.
 */
TEST(QuicAdapterServer, AReadOfAnOwnTypesSessionThatThrowsLeavesNoReadOnTheStack) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_test::own_eos_hook             = nullptr;
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->throw_in_process = true;

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "boom");
    EXPECT_THROW(server.poll(), std::runtime_error) << "the read's exception did not go on";
    ASSERT_EQ(session->pendingRead(), 4u); // nothing of it was read
    const auto credited = raw->extended_bytes;
    quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::finished);
    server.poll();
    EXPECT_EQ(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(raw->extended_bytes, credited + 4) << "the closed stream's input was left to a read that was no more";
}

namespace quic_adapter_test {

/// A session with a stream id and no connection id: the io handler keys it under connection 0, as its id forms do.
class IdOnlyQuicSession {
public:
    explicit IdOnlyQuicSession(std::uint64_t stream_id) noexcept
        : _stream_id(stream_id) {}

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _stream_id;
    }

private:
    std::uint64_t _stream_id;
};

/// An io handler of one's own with no endpoint: what a session's `dispose()` tells by `disconnected(session)`.
class IdOnlyQuicHandler : public qb::io::async::quic::io_handler<IdOnlyQuicHandler, IdOnlyQuicSession> {};

/// An output of the program's own, with what 3.3.0 asked of one: read in place, freed from its front. It is neither
/// copied nor moved, and freed of no more than it holds.
class OwnQuicOutput {
public:
    OwnQuicOutput()                                 = default;
    OwnQuicOutput(OwnQuicOutput const &)            = delete;
    OwnQuicOutput &operator=(OwnQuicOutput const &) = delete;

    [[nodiscard]] char const *
    begin() const noexcept {
        return _bytes.data();
    }
    [[nodiscard]] std::size_t
    size() const noexcept {
        return _bytes.size();
    }
    [[nodiscard]] bool
    empty() const noexcept {
        return _bytes.empty();
    }
    void
    reset() noexcept {
        EXPECT_TRUE(_bytes.empty()) << "an output with something to send was emptied";
        _bytes.clear();
    }
    void
    free_front(std::size_t size) {
        ASSERT_LE(size, _bytes.size()) << "more was freed than the output holds";
        _bytes.erase(0, size);
    }
    void
    reorder() noexcept {}
    void
    append(std::string_view data) {
        _bytes.append(data);
    }

private:
    std::string _bytes;
};

/// A stream session of one's own type whose output is an `OwnQuicOutput`. What it has left to send is asked once per
/// pass of the drain; past 16 asks it says nothing is left, so that a drain that never empties the output ends, and the
/// bytes it sent say what it did.
class OwnOutputQuicSession {
public:
    explicit OwnOutputQuicSession(std::uint64_t stream_id) noexcept
        : _stream_id(stream_id) {}

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _stream_id;
    }
    [[nodiscard]] std::uint64_t
    connection_id() const noexcept {
        return _connection_id;
    }
    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        _connection_id = connection_id;
        _stream_id     = stream_id;
    }
    void
    dispose() noexcept {}
    /// Two of its own, the names of qb's io base: whether the registry reads them.
    mutable int state_asked = 0;
    [[nodiscard]] bool
    is_connected() const noexcept {
        ++state_asked;
        return false;
    }
    [[nodiscard]] bool
    is_disposed() const noexcept {
        ++state_asked;
        return true;
    }
    [[nodiscard]] std::size_t
    pendingWrite() noexcept {
        return ++_asked > 16 ? 0 : _out.size();
    }
    [[nodiscard]] OwnQuicOutput &
    out() noexcept {
        return _out;
    }
    bool
    append(std::string_view data) {
        _in.append(data);
        return true;
    }
    bool
    process() {
        _in.clear();
        return true;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }

private:
    std::uint64_t _connection_id = 0;
    std::uint64_t _stream_id     = 0;
    std::size_t   _asked         = 0;
    std::string   _in;
    OwnQuicOutput _out;
};

class OwnOutputQuicServer : public qb::io::async::quic::server<OwnOutputQuicServer, OwnOutputQuicSession> {
public:
    using server::server;

    std::function<void()> at_ack; ///< run once, by the ack of a send
    void
    on(qb::io::async::quic::event::stream_data_acked const &) {
        if (at_ack)
            std::exchange(at_ack, nullptr)();
    }
};

} // namespace quic_adapter_test

/**
 * @test A session with no connection id is forgotten by its own form of disconnected(), it alone
 * @brief Huly QB-1283: `disconnected(StreamSession &)` -- what a server-associated session's `dispose()`
 *        prefers -- read the session's connection id, and a type with a stream id alone no longer
 *        compiled. Such a type is the id forms' connection 0: its own form forgets it, and never another session under
 *        its id.
 */
TEST(QuicAdapterServer, ASessionWithNoConnectionIdIsForgottenByItsOwnFormOfDisconnected) {
    quic_adapter_test::IdOnlyQuicHandler handler;
    auto *const                          first = handler.registerSession(4);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(handler.registerSession(8), nullptr);
    ASSERT_EQ(handler.session_count(), 2u);

    quic_adapter_test::IdOnlyQuicSession stranger{8}; // the same id, another session: never the registry's to forget
    handler.disconnected(stranger);
    EXPECT_EQ(handler.session_count(), 2u) << "a session the registry does not hold erased the one under its id";
    handler.disconnected(*first);
    EXPECT_EQ(handler.session_count(), 1u);
    EXPECT_EQ(handler.session(0, 4), nullptr) << "the session was not forgotten";
    EXPECT_NE(handler.session(0, 8), nullptr);
}

/**
 * @test An output of a type of one's own is sent in place, once, and neither copied nor moved
 * @brief Huly QB-1284: the drain moved the output out of the session before its send: an output that cannot be moved did
 *        not compile, and one that can was made a second time. It is read where it is, as in 3.3.0.
 */
TEST(QuicAdapterServer, AnOutputOfOnesOwnIsSentWhereItIs) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                       *raw = nullptr;
    quic_adapter_test::OwnOutputQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);

    session->out().append("abc");
    EXPECT_TRUE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 3u);
    EXPECT_TRUE(session->out().empty());
    EXPECT_TRUE(server.flush_stream_session(*session));       // nothing left: its output alone says it
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "ping"); // nothing left after a read that writes nothing: the same
    server.poll();
    EXPECT_EQ(raw->sent_stream_bytes, 3u);
    EXPECT_EQ(raw->extended_bytes, 4u) << "the read was not made";

    session->out().append("defg"); // a send the backend refuses leaves it whole
    raw->throw_on_data_send = true;
    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error);
    raw->throw_on_data_send = false;
    EXPECT_EQ(raw->sent_stream_bytes, 3u);
    EXPECT_EQ(session->out().size(), 4u);
    EXPECT_TRUE(server.finish_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 7u);
    EXPECT_EQ(raw->fin_calls, 1);
    EXPECT_EQ(session->state_asked, 0) << "a member of the program's was read as qb's";
}

/**
 * @test A hand-over made under the send of an output read in place gives what follows it, and nothing twice
 * @brief Huly QB-1284: what that send was given is at the output's front until it returns. A hand-over a handler under it
 *        makes -- a flush, a finish, one under its own send again -- gives the rest; each byte leaves once, before the
 *        FIN, and the output is freed of what it held.
 */
TEST(QuicAdapterServer, AHandOverUnderTheSendOfAnOutputReadInPlaceGivesWhatFollowsIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                       *raw = nullptr;
    quic_adapter_test::OwnOutputQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    raw->ack_on_send_stream_data = true; // a send's drain delivers its ack, whose handler hands the session over again

    session->out().append("abc");
    server.at_ack = [&server, session] {
        EXPECT_EQ(session->out().size(), 3u);
        static_cast<void>(server.flush_stream_session(*session)); // nothing follows
        server.at_ack = [&server, session] {
            session->out().append("ij");
            static_cast<void>(server.finish_stream_session(*session));
        };
        session->out().append("defgh");
        static_cast<void>(server.flush_stream_session(*session)); // its ack writes two more, and finishes
    };
    EXPECT_TRUE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 10u) << "a byte was sent twice, or not at all";
    EXPECT_EQ(raw->fin_calls, 1);
    EXPECT_FALSE(server.at_ack) << "a hand-over was not made: the case proves nothing";
}

/**
 * @test Data fed to a stream remembered as ended is given back through the credit of feed_stream_data()
 * @brief A facade of one's own that calls feed_stream_data() directly had the payload of an ended stream
 *        dropped uncredited; __admit_stream_data__() gives it back.
 */
TEST(QuicAdapterServer, FeedingAStreamRememberedAsEndedGivesItsDataBack) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.read_cap = 4;

    EXPECT_FALSE(server.feed({5, 8, std::string_view{"12345678", 8}, false})); // the read bound ends it: remembered
    ASSERT_TRUE(server.__is_ended_stream__(5, 8));
    std::uint64_t credited = 0;
    EXPECT_FALSE(server.feed_crediting({5, 8, std::string_view{"abcd", 4}, false}, credited));
    EXPECT_EQ(credited, 4u) << "the data of a stream remembered as ended was dropped uncredited";
}

/**
 * @test A session registered while a handler under its creation hook throws is registered, and the registration hears
 *       it
 * @brief register_stream_session() called by the application outside any dispatch opened no call of the
 *        endpoint: the hook's send was the outermost call, let the other handler's exception go on inside the hook, and
 *        the registry refused the new session for it. It is one call now, as open_*_stream_session() is.
 */
TEST(QuicAdapterServer, ASessionRegisteredWhileAHandlerUnderItsHookThrowsIsRegisteredAndTheRegistrationHearsIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.send_in_hook          = true;
    raw->ack_on_send_stream_data = true; // the hook's send delivers its ack...
    server.throw_on_ack          = true; // ...whose handler throws

    EXPECT_THROW(static_cast<void>(server.register_stream_session(42, 0)), std::runtime_error) << "the registration did not hear it";
    EXPECT_NE(server.stream_session(42, 0), nullptr) << "the session was refused for what another handler threw";
    EXPECT_TRUE(quic_adapter_test::quic_ended.empty()) << "the session registered was ended";
    EXPECT_EQ(server.acks, 1);
}

/**
 * @test A finish whose session finishes itself from its on(eos) sends one FIN
 * @brief The finish told the session on(eos), its on(eos) finished it -- a FIN --, and the finish around
 *        it sent a second. One FIN now, and both say it went out.
 */
TEST(QuicAdapterServer, AFinishWhoseSessionFinishesItselfFromItsEosSendsOneFin) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    bool inner                       = false;
    quic_adapter_test::quic_eos_hook = [&server, &inner, armed = true](quic_adapter_test::ThrowingQuicStreamSession &self) mutable {
        if (std::exchange(armed, false)) // once
            inner = server.finish_stream_session(self);
    };

    EXPECT_TRUE(server.finish_stream_session(*session)) << "the finish said no FIN went out";
    EXPECT_TRUE(inner);
    EXPECT_EQ(raw->fin_calls, 1) << "the stream was finished twice";
}

/**
 * @test A session that finishes itself from its on(eos) is told on(eos) once
 * @brief Pre-existing: on(eos) was told at every hand-over, so a finish of itself from there ran a
 *        hand-over that told it on(eos) again -- recursion without end. The hook here stops at the third level; it is
 *        told once now, and its stream finished once.
 */
TEST(QuicAdapterServer, ASessionThatFinishesItselfFromItsEosIsToldEosOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    int depth                        = 0;
    quic_adapter_test::quic_eos_hook = [&server, &depth](quic_adapter_test::ThrowingQuicStreamSession &session) {
        if (++depth >= 3) // a bound for the recursion, so that a regression fails instead of overflowing the stack
            return;
        static_cast<void>(server.finish_stream_session(session));
    };

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    EXPECT_EQ(quic_adapter_test::quic_eos, 1) << "a session finishing itself from its on(eos) was told on(eos) again";
    EXPECT_EQ(raw->send_stream_data_calls, 2) << "its answer, then one FIN";
    EXPECT_TRUE(raw->sent_stream_fin);
    EXPECT_TRUE(quic_adapter_test::quic_ended.empty()) << "a session that only finished its stream was ended";
}

/**
 * @test A creation hook that throws ends a session that declares its own disconnection_reason() through its io base
 * @brief The registry read the reason on the session -- whose own `disconnection_reason()` said 42 --,
 *        took it for an end the hook had made, and disposed of the session without ending it: on(disconnected) read 0.
 */
TEST(QuicAdapterServer, AHookThatThrowsEndsASessionWithItsOwnReasonAccessorThroughItsIoBase) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                       *raw = nullptr;
    quic_adapter_test::OwnReasonQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    EXPECT_EQ(server.register_stream_session(5, 0), nullptr);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-4})) << "the reason was read on the session, not its io base";
}

/**
 * @test Both clearSessions() forget the ended streams they name, and so does a connection's close
 * @brief The erasures of the ended streams in clearSessions() and clearSessions(connection_id) had no
 *        witness.
 */
TEST(QuicAdapterServer, ClearingSessionsForgetsTheEndedStreams) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    const auto finish = [&](std::uint64_t connection_id, std::uint64_t stream_id) {
        quic_adapter_test::queue_stream_data(*raw, connection_id, stream_id, "bye!"); // finished: no close reported
        server.poll();
        ASSERT_TRUE(server.__is_ended_stream__(connection_id, stream_id));
    };

    finish(5, 0);
    finish(6, 0);
    server.clearSessions(5);
    EXPECT_FALSE(server.__is_ended_stream__(5, 0)) << "clearSessions(connection) kept the connection's ended stream";
    EXPECT_TRUE(server.__is_ended_stream__(6, 0)) << "clearSessions(connection) forgot another connection's ended stream";
    server.clearSessions();
    EXPECT_FALSE(server.__is_ended_stream__(6, 0)) << "clearSessions() kept an ended stream";

    finish(7, 0);
    raw->stats.active_connections = 1;
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 7, 0, 0, "bye", {}});
    server.poll();
    EXPECT_FALSE(server.__is_ended_stream__(7, 0)) << "a connection's close kept its ended stream";
}

/**
 * @test The connector's hand-over finishes the stream of a session its protocol ended, and drops then stops what
 *       follows
 * @brief The connector's copy of the hand-over and of the data dispatch had no witness of their own.
 *        They are the server's now (one copy in io_handler), and the connector is held to the same: FIN, never a
 *        reset; later data dropped, given back, and the stream stopped once.
 */
TEST(QuicAdapterConnector, CloseAfterDeliverFinishesTheStreamThenDropsAndStopsWhatFollows) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    quic_adapter_test::queue_stream_data(*raw, 0, 1, "bye!"); // the server's bidirectional stream 1
    client.poll();
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a session that asked to end once delivered was reset";
    EXPECT_EQ(raw->send_stream_data_calls, 2) << "its answer, then the FIN";
    EXPECT_TRUE(raw->sent_stream_fin);
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1}));

    quic_adapter_test::queue_stream_data(*raw, 0, 1, "more");
    client.poll();
    EXPECT_EQ(client.received, "") << "the endpoint was told data for the finished stream";
    EXPECT_EQ(client.hooks, 1) << "a new session was admitted for the finished stream";
    EXPECT_EQ(raw->stop_stream_calls, 1);
    EXPECT_EQ(raw->extended_bytes, 8u);
}

/**
 * @test The connector refuses -- resets and remembers -- a stream it opens whose session is refused, and its flush says
 *       whether a session goes on
 * @brief The connector's open refusal and flush's return each get a witness of their
 *        own.
 */
TEST(QuicAdapterConnector, ARefusedOpenIsResetAndAFlushSaysWhetherItsSessionGoesOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    client.hook_throws_for = 0;
    client.throw_once      = true;
    EXPECT_EQ(client.open_bidirectional_stream_session(), nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream its refused session was opened for was left open";
    EXPECT_EQ(raw->reset_stream_id, 0u);

    auto *session = client.open_bidirectional_stream_session();
    ASSERT_NE(session, nullptr);
    session->publish("ping", std::size_t{4});
    EXPECT_TRUE(client.flush_stream_session(*session)) << "a session that goes on was reported ended";
    session->disconnect();
    EXPECT_FALSE(client.flush_stream_session(0, 0)) << "an ended session was reported going on";
    EXPECT_EQ(raw->reset_stream_calls, 2);
}

/**
 * @test A connector that listens reads a peer's unidirectional stream as the server it is
 * @brief The facades took their role from a constant -- a connector was a client --, while a connector
 *        may listen(): stream 2, the CLIENT's unidirectional stream for an endpoint that listens, was read as one of
 *        its own -- a FIN sent on a stream it cannot write, its data never given back. The role is the endpoint's now.
 */
TEST(QuicAdapterConnector, AListeningConnectorReadsAPeersUnidirectionalStreamAsTheServerItIs) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));

    quic_adapter_test::queue_stream_data(*raw, 5, 2, "end!"); // its protocol ends it, nothing to deliver
    client.poll();
    EXPECT_EQ(quic_adapter_test::quic_ended, (std::vector<int>{-1}));
    EXPECT_EQ(raw->send_stream_data_calls, 0) << "a FIN went out on the peer's unidirectional stream";
    quic_adapter_test::queue_stream_data(*raw, 5, 2, "more");
    client.poll();
    EXPECT_EQ(raw->stop_stream_calls, 1);
    EXPECT_EQ(raw->extended_bytes, 8u) << "what the peer's stream brought was not given back";
}

/**
 * @test A connector that listens finishes the unidirectional stream it opened as the server it is
 * @brief Huly QB-1283: the role a connector finishes a session with is its endpoint's,
 *        read where it finishes. Read as a client's there alone -- a mutant changed every read of the role at
 *        once --, a listening connector took stream 3, its own unidirectional stream as a server, for its peer's: no
 *        half of its own, no FIN.
 */
TEST(QuicAdapterConnector, AListeningConnectorFinishesTheUnidirectionalStreamItOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(client, *raw, {5});

    auto *const session = client.open_unidirectional_stream_session(5);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(session->id(), 3u) << "the fake opens 3 for a server: a server's own unidirectional stream";
    session->publish("data", std::size_t{4});
    EXPECT_TRUE(client.finish_stream_session(*session)) << "the stream it opened was finished with no FIN";
    EXPECT_EQ(raw->fin_calls, 1);
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
}

/**
 * @test A held session of a stream with no read half of ours is told its stream is gone at its close, whatever it says
 * @brief Huly QB-1283: a close of one half leaves our sending half to the session's holder -- when the stream
 *        has both halves of ours. One of a unidirectional stream we opened has nothing of ours to read: whatever its
 *        close says, nothing of the stream is ours after it. Read as the peer's half, it was never told.
 */
TEST(QuicAdapterConnector, AHeldSessionOfAStreamWithNoReadHalfOfOursIsToldAtItsClose) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(client, *raw, {5});
    ASSERT_NE(client.open_unidirectional_stream_session(5), nullptr);
    const auto held = client.session_handle(5, 3); // the application holds it
    ASSERT_NE(held, nullptr);
    quic_adapter_test::queue_stream_closed(*raw, 5, 3, qb::io::quic::stream_close_reason::reset, true);
    client.poll();
    ASSERT_EQ(client.stream_session(5, 3), nullptr);

    EXPECT_EQ(held->publish("late", std::size_t{4}), nullptr) << "a session whose only half closed took output";
    EXPECT_FALSE(client.flush_stream_session(*held)) << "a session whose only half closed was said to go on";
    EXPECT_EQ(raw->sent_stream_bytes, 0u);
}

// =============================================================================
// WATCHER LIFETIME (the one case that touches the async listener)
// =============================================================================

/**
 * @test Clearing the listener drops a mock-backed endpoint's watchers with no dangling
 * @brief A mock-backed endpoint registers IO/timer watchers on connect; listener::current.clear() must
 *        drop them all (size back to 0) and the endpoint's destructor must not touch a freed watcher.
 *        This is the only adapter test that initialises the async listener.
 */
TEST(QuicAdapterEndpoint, ListenerClearDoesNotDangleEndpointWatchers) {
    qb::io::async::init();

    FakeQuicBackend *raw = nullptr;
    {
        qb::io::async::quic::endpoint endpoint{make_fake(raw)};

        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        ASSERT_TRUE(endpoint.is_open());
        ASSERT_GT(qb::io::async::listener::current.size(), 0u);

        qb::io::async::listener::current.clear();
        EXPECT_EQ(qb::io::async::listener::current.size(), 0u);
    }

    EXPECT_EQ(qb::io::async::listener::current.size(), 0u);
}

// =============================================================================
// SETTINGS-ONLY CONSTRUCTOR + ACCESSORS + set_backend
// =============================================================================

/**
 * @test The settings-only constructor seeds settings() without a backend, and set_backend
 *        attaches one afterwards
 * @brief The `endpoint(settings)` overload (no backend) leaves backend()==nullptr / state==idle but
 *        stores the settings; set_backend() then attaches the mock so a subsequent connect() configures
 *        it with those very settings. Covers the settings-only ctor, the const settings()/backend()
 *        accessors, and set_backend() — none of which the backend-injecting ctor path exercises.
 */
TEST(QuicAdapterEndpoint, SettingsOnlyConstructorThenSetBackendConfiguresWithStoredSettings) {
    qb::io::quic::settings settings;
    settings.idle_timeout    = std::chrono::milliseconds(4321);
    settings.max_streams_uni = 17;

    qb::io::async::quic::endpoint endpoint{settings};

    // settings-only ctor: backend absent, idle state, but the settings round-trip through settings().
    EXPECT_EQ(endpoint.backend(), nullptr);
    EXPECT_EQ(endpoint.current_state(), State::idle);
    EXPECT_EQ(endpoint.settings().idle_timeout, std::chrono::milliseconds(4321));
    EXPECT_EQ(endpoint.settings().max_streams_uni, 17u);

    // const-qualified backend() accessor on a still-backendless endpoint.
    const auto &const_endpoint = endpoint;
    EXPECT_EQ(const_endpoint.backend(), nullptr);
    EXPECT_EQ(const_endpoint.settings().idle_timeout, std::chrono::milliseconds(4321));

    // set_backend attaches the mock; the const accessor now sees it.
    FakeQuicBackend *raw = nullptr;
    endpoint.set_backend(make_fake(raw));
    EXPECT_EQ(const_endpoint.backend(), raw);

    // The settings stored by the settings-only ctor are forwarded to the late-attached backend.
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(raw->configure_calls, 1);
    EXPECT_EQ(raw->last_settings.idle_timeout, std::chrono::milliseconds(4321));
    EXPECT_EQ(raw->last_settings.max_streams_uni, 17u);
}

/**
 * @test send_stream_data(stream_id, span, fin) — the connection-less span overload — targets connection 0
 * @brief The three-argument byte-span overload (no explicit connection id) routes to the backend with
 *        connection_id 0, the given stream id, the exact byte count and the FIN flag. Distinct from the
 *        string_view overloads already covered: this is the raw `std::span<const std::byte>` entry point.
 */
TEST(QuicAdapterEndpoint, SendStreamDataSpanOverloadTargetsConnectionZero) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    std::array<std::byte, 3> body{std::byte{'r'}, std::byte{'a'}, std::byte{'w'}};
    endpoint.send_stream_data(6, std::span<const std::byte>{body}, true);

    EXPECT_EQ(raw->send_stream_data_calls, 1);
    EXPECT_EQ(raw->sent_connection_id, 0u) << "the connection-less span overload targets connection 0";
    EXPECT_EQ(raw->sent_stream_id, 6u);
    EXPECT_EQ(raw->sent_stream_bytes, 3u);
    EXPECT_TRUE(raw->sent_stream_fin);
}

// =============================================================================
// UDP FLUSH EDGE CASES — addressless packet skip + hard write failure
// =============================================================================

/**
 * @test flush_udp_packets silently drops a queued packet that has no remote address
 * @brief A backend can legitimately enqueue a packet whose `remote` endpoint is unset (default
 *        AF_UNSPEC) — there is nowhere to send it, so flush_udp_packets must pop and skip it without
 *        touching the socket, without erroring, and without closing the endpoint. A second, properly
 *        addressed packet that follows it is still flushed, proving the skip is a `continue`, not a
 *        `break`. Covers the `!pkt.remote` early-skip branch of flush_udp_packets that every other
 *        adapter test (which only ever queues addressed packets) leaves uncovered.
 */
TEST(QuicAdapterEndpoint, FlushUdpPacketsSkipsPacketWithoutRemoteAddress) {
    qb::io::udp::socket receiver;
    ASSERT_EQ(receiver.bind_v4(0, "127.0.0.1"), 0);
    const auto                    remote = "quic://127.0.0.1:" + std::to_string(receiver.local_endpoint().port());
    qb::io::endpoint              peer;
    char                          packet[8]{};
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{remote}));
    ASSERT_TRUE(endpoint.is_open());

    // First packet: no remote endpoint set -> must be skipped (popped, not sent).
    qb::io::quic::packet addressless;
    EXPECT_FALSE(static_cast<bool>(addressless.remote)) << "a default packet has an unset (AF_UNSPEC) remote";
    addressless.payload.assign(4, std::byte{'x'});

    // Second packet: properly addressed to the connect() remote -> must still be flushed after the skip.
    qb::io::quic::packet addressed;
    addressed.remote = raw->last_remote;
    addressed.local  = raw->last_local;
    addressed.payload.assign(3, std::byte{'y'});

    raw->queued_packets.push_back(std::move(addressless));
    raw->queued_packets.push_back(std::move(addressed));

    endpoint.poll();
    ASSERT_EQ(receiver.read_timeout(packet, sizeof(packet), peer, std::chrono::seconds(1)), 3);
    EXPECT_EQ(std::string(packet, 3), "yyy");
    EXPECT_LT(receiver.read_timeout(packet, sizeof(packet), peer, std::chrono::milliseconds(20)), 0);

    // The skip is a continue, not a break: both packets left the pending queue and the endpoint is
    // untouched (still open, still connecting — the addressless packet caused no failure path).
    EXPECT_TRUE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::connecting);
}

/**
 * @test A non-transient UDP write error trips fail_transport and closes the endpoint
 * @brief flush_udp_packets routes a *hard* (non-would-block) socket write error through
 *        fail_transport: a queued packet whose payload exceeds the maximum UDP datagram size makes the
 *        real bound socket's sendto fail with EMSGSIZE, which is NOT a would-block error
 *        (not_send_error == false). fail_transport must then clear the pending queue, close the socket,
 *        flip the endpoint to closed/!open, and dispatch a connection_closed carrying the transport_error
 *        reason and the "QUIC UDP write failed" phrase. This is the only deterministic driver for the
 *        fail_transport / hard-write-error branch (every other test queues sendable payloads).
 */
TEST(QuicAdapterEndpoint, OversizedUdpPacketTripsTransportFailureAndClosesEndpoint) {
    FakeQuicBackend   *raw = nullptr;
    CallbackQuicClient client{make_fake(raw)};

    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    ASSERT_TRUE(client.is_open());
    EXPECT_EQ(client.current_state(), State::connecting);

    // Payload larger than the UDP datagram ceiling -> sendto() fails with EMSGSIZE (a fatal, not a
    // would-block, error) on the real bound socket the facade opened during connect().
    qb::io::quic::packet oversized;
    oversized.remote = raw->last_remote;
    oversized.local  = raw->last_local;
    oversized.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
    raw->queued_packets.push_back(std::move(oversized));

    client.poll();

    // fail_transport ran: endpoint closed, queue cleared, and the close was reported with the
    // transport_error reason + the documented phrase (connection_id 0).
    EXPECT_FALSE(client.is_open());
    EXPECT_EQ(client.current_state(), State::closed);
    EXPECT_EQ(client.closed, 1);
    EXPECT_EQ(client.last_close_reason, qb::io::quic::disconnect_reason::transport_error);
    EXPECT_EQ(client.last_reason_phrase, "QUIC UDP write failed");
}

// =============================================================================
// BUILD-CONFIG AVAILABILITY PROBES (qb::io::quic::types.h)
// =============================================================================

/**
 * @test connect(uri, alpn) — the two-argument no-TLS overload — backfills server_name from the URI host
 * @brief The convenience `connect(remote_uri, alpn_protocols)` overload (endpoint.h:1595-1600) constructs a
 *        default tls_config, assigns server_name from the URI host, and forwards to the three-argument
 *        connect with the caller's ALPN. Every existing adapter test reaches connect() through either the
 *        single-arg `connect(uri)` default-argument form or the explicit `connect(uri, tls, alpn)` form;
 *        none calls the two-arg overload with an explicit ALPN vector, so the host->server_name backfill
 *        line stayed uncovered. Here the host is supplied with no TLS, and the backend must observe the
 *        host echoed into tls.server_name plus the verbatim ALPN.
 */
TEST(QuicAdapterEndpoint, ConnectWithAlpnOnlyOverloadBackfillsServerNameFromHost) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}, std::vector<std::string>{"hq-interop", "h3"}));
    EXPECT_EQ(endpoint.current_state(), State::connecting);
    EXPECT_EQ(raw->start_client_calls, 1);
    EXPECT_EQ(raw->last_tls.server_name, "127.0.0.1") << "the two-arg overload backfills server_name from the URI host";
    ASSERT_EQ(raw->last_alpn.size(), 2u);
    EXPECT_EQ(raw->last_alpn.front(), "hq-interop");
    EXPECT_EQ(raw->last_alpn.back(), "h3");
}

/**
 * @test The endpoint poll() drains backend timer state via on_timeout when wired to no callbacks
 * @brief A mock-backed endpoint that has connected drains queued events on poll(); feeding a
 *        connection_closed with the transport_error reason but a NON-zero connection_id (not the parent
 *        sentinel 0) still drives the base endpoint to closed and routes the typed reason verbatim. This
 *        exercises the base-endpoint connection_closed arm with a real connection id rather than the
 *        sentinel-0 forms the other dispatch tests use.
 */
TEST(QuicAdapterEndpoint, ConnectionClosedWithNonZeroIdDrivesBaseEndpointToClosed) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(endpoint.current_state(), State::connecting);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 88, 0, 0, "h3", {}});
    endpoint.poll();
    EXPECT_EQ(endpoint.current_state(), State::connected);

    qb::io::quic::backend_event closed;
    closed.type              = qb::io::quic::backend_event::kind::connection_closed;
    closed.connection_id     = 88;
    closed.error_code        = 0x55;
    closed.text              = "peer reset";
    closed.connection_reason = qb::io::quic::disconnect_reason::transport_error;
    raw->queued_events.push_back(std::move(closed));
    endpoint.poll();

    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

/**
 * @test available() and unavailable_reason() agree on the build's QUIC capability
 * @brief The two free probes in quic/types.h are each other's complement: when QUIC is compiled in
 *        (QB_HAS_QUIC), available() is true and unavailable_reason() is the empty string; otherwise
 *        available() is false and unavailable_reason() carries a non-empty diagnostic. This is the only
 *        case that calls unavailable_reason() directly — ensure_backend() only reaches it on the
 *        !available() path, which is dead on a QUIC-enabled build. The assertion is written against the
 *        invariant (complementary), so it holds under either configuration.
 */
TEST(QuicAdapterEndpoint, QuicAvailabilityProbesAreComplementary) {
    const bool        available = qb::io::quic::available();
    const std::string reason    = qb::io::quic::unavailable_reason();

    if (available) {
        EXPECT_TRUE(reason.empty()) << "an available QUIC build has no unavailability reason";
    } else {
        EXPECT_FALSE(reason.empty()) << "an unavailable QUIC build must explain why";
    }
}

/**
 * @test A throwing dispatch must not permanently wedge the endpoint's event delivery, nor lose its batch
 * @brief Regression: drain_backend_events() cleared its `_draining_events` re-entrancy flag with a
 *        bare assignment at the bottom of the function. Every `dispatch()` is a VIRTUAL call into
 *        user code and the events carry heap payloads, so an escaping exception (a user throw, or a
 *        plain std::bad_alloc) is reachable — and it unwound straight past that reset, stranding the
 *        flag at `true` FOREVER. From then on every drain returned at the guard: the endpoint kept
 *        reading the socket but silently delivered NO further event (no data, no stream close, no
 *        connection close) — a total, invisible wedge of the connection, or of every connection a
 *        server multiplexes. The flag is now owned by an RAII guard. And what a handler throws is held
 *        until the drain is whole since Huly QB-1283: unwound at once, it dropped every event after it
 *        in the batch and skipped the batch's credit flush; now the next event of the same batch is
 *        delivered and the credit leaves in the same poll, and THEN the exception reaches the caller of
 *        poll() -- a call of the program hears what a handler under it threw.
 */
TEST(QuicAdapterEndpoint, ThrowingDispatchDoesNotWedgeLaterEventDelivery) {
    FakeQuicBackend         *raw = nullptr;
    ThrowingDispatchEndpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 3, 0, 0, "h3", {}});
    endpoint.poll();
    ASSERT_EQ(endpoint.current_state(), State::connected);

    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = 3;
    data.stream_id     = 0;
    data.payload       = {std::byte{'x'}};
    raw->queued_events.push_back(data);
    data.payload = {std::byte{'w'}};
    raw->queued_events.push_back(std::move(data)); // the same batch, after the event whose handler throws

    // The throw is held (Huly QB-1283): the batch goes on, the credit the throwing handler granted leaves with the
    // batch's own drain, and then the exception reaches the caller of poll().
    const auto packet_drains = raw->drain_packets_calls;
    EXPECT_THROW(endpoint.poll(), std::runtime_error);
    EXPECT_EQ(endpoint.data_dispatches, 2) << "the event after the one whose handler threw was lost with the batch";
    EXPECT_EQ(raw->extend_stream_credit_calls, 1);
    EXPECT_EQ(raw->drain_packets_calls, packet_drains + 2) << "poll's drain, and the credit's in the same poll";

    // The endpoint must still be live: a subsequent event is delivered normally.
    qb::io::quic::backend_event more;
    more.type          = qb::io::quic::backend_event::kind::stream_data;
    more.connection_id = 3;
    more.stream_id     = 0;
    more.payload       = {std::byte{'y'}};
    raw->queued_events.push_back(std::move(more));
    EXPECT_NO_THROW(endpoint.poll());
    EXPECT_EQ(endpoint.data_dispatches, 3) << "event delivery was permanently wedged by the earlier throw";

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 3, 0, 9, "bye", {}});
    endpoint.poll();
    EXPECT_EQ(endpoint.close_dispatches, 1) << "connection_closed was never delivered after the throw";
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

namespace quic_adapter_held_test {

/// An endpoint whose reap -- after_dispatch_events(), the HTTP/3 connection reap of qbm-http -- throws once.
struct ThrowingReapEndpoint : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;

    int  data_dispatches     = 0;
    int  reaps               = 0;
    bool throw_next          = true;
    bool throw_in_first_data = false; ///< the first stream_data's handler throws too, before the reap does

    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        ++data_dispatches;
        if (throw_in_first_data) {
            throw_in_first_data = false;
            throw std::runtime_error("handler boom");
        }
    }

    void
    after_dispatch_events() override {
        ++reaps;
        if (throw_next) {
            throw_next = false;
            throw std::runtime_error("reap boom");
        }
    }
};

} // namespace quic_adapter_held_test

/**
 * @test A call of the program that runs the drain hears what a handler under it threw, once the drain is whole
 * @brief Huly QB-1283: the drain contained what a handler threw, per event, and the program's call never
 *        heard it -- qbm-http's HTTP/3 client reads such an exception, under a submission it makes, as that submission
 *        "cut short" (Huly QB-1246). A send the program makes delivers the batch it brings: the stream_data whose
 *        handler throws, then the close the send queued; then the exception reaches the send.
 */
TEST(QuicAdapterEndpoint, AProgramsCallHearsWhatAHandlerUnderItThrewOnceTheDrainIsWhole) {
    FakeQuicBackend         *raw = nullptr;
    ThrowingDispatchEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 0, 0, 0, "h3", {}});
    endpoint.poll();
    ASSERT_EQ(endpoint.current_state(), State::connected);

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 0, 0, 0, {}, {std::byte{'x'}}});
    raw->close_on_send_stream_data = true; // the send queues a close behind it: the same batch
    EXPECT_THROW(endpoint.send_stream_data(0, "ping"), std::runtime_error) << "the program's call never heard the handler's throw";
    EXPECT_EQ(endpoint.data_dispatches, 1);
    EXPECT_EQ(endpoint.close_dispatches, 1) << "the close behind the handler that threw was lost with the batch";
    EXPECT_EQ(endpoint.current_state(), State::closed);
}

/**
 * @test A reap that throws runs after the whole batch, and the drain goes on to work
 * @brief Huly QB-1283: after_dispatch_events() ran outside the drain's per-event containment. A handler
 *        throws, then the reap does: every event of the batch is delivered and the reap runs -- an exception unwinding
 *        at once lost the event behind the handler and skipped the reap --, and the FIRST exception, the handler's,
 *        reaches the caller of poll() (the reap's is logged); the next drain delivers and reaps as before.
 */
TEST(QuicAdapterEndpoint, AReapThatThrowsComesAfterTheWholeBatchAndTheNextDrainWorks) {
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_held_test::ThrowingReapEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.throw_in_first_data = true;
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 0, 0, 0, {}, {std::byte{'a'}}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 0, 4, 0, {}, {std::byte{'b'}}});
    std::string heard;
    try {
        endpoint.poll();
    } catch (std::runtime_error const &e) {
        heard = e.what();
    }
    EXPECT_EQ(heard, "handler boom") << "the exception that went on was not the first one of the drain";
    EXPECT_EQ(endpoint.data_dispatches, 2) << "the event behind the handler that threw was lost";
    EXPECT_EQ(endpoint.reaps, 1) << "the reap was skipped";
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_data, 0, 8, 0, {}, {std::byte{'c'}}});
    EXPECT_NO_THROW(endpoint.poll());
    EXPECT_EQ(endpoint.data_dispatches, 3) << "the drain stopped delivering after the reap threw";
    EXPECT_EQ(endpoint.reaps, 2);
}

namespace quic_adapter_held_test {

/// An endpoint whose handlers throw when asked: the stream_data handler throws `data_throws[n]` at its n-th call (when
/// not empty), the connection_closed handler once when `throw_on_close`; `on_data` is a test's own step in the data
/// handler. Counts what it is told, and its reaps.
struct HeldEndpoint : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;

    FakeQuicBackend                                                                     *probe = nullptr;
    std::vector<std::string>                                                             data_throws;
    std::function<void(HeldEndpoint &, qb::io::async::quic::event::stream_data const &)> on_data;
    std::function<void(HeldEndpoint &)>                                                  on_close; ///< first, in the close's handler
    bool                                                                                 throw_on_close  = false;
    bool                                                                                 send_threw      = false;
    std::size_t                                                                          data_dispatches = 0;
    int                                                                                  closes          = 0;
    int                                                                                  stream_closes   = 0;
    int                                                                                  reaps           = 0;

    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        const auto n = data_dispatches++;
        if (on_data)
            on_data(*this, ev);
        if (n < data_throws.size() && !data_throws[n].empty())
            throw std::runtime_error(data_throws[n]);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        ++closes;
        if (on_close)
            on_close(*this);
        if (std::exchange(throw_on_close, false))
            throw std::runtime_error("close boom");
    }
    void
    dispatch(qb::io::async::quic::event::stream_closed const &) override {
        ++stream_closes;
    }
    void
    after_dispatch_events() override {
        ++reaps;
    }

    /// A derived class's own drain and its own transport failure: calls of the endpoint too.
    void
    drain_events_now() {
        drain_backend_events();
    }
    void
    fail_transport_now() {
        fail_transport(9, "failed by the derived class");
    }
};

/// A packet the UDP socket refuses at once (EMSGSIZE): its flush fails the transport.
qb::io::quic::packet
oversized_packet(FakeQuicBackend const &backend) {
    qb::io::quic::packet packet;
    packet.remote = backend.last_remote;
    packet.local  = backend.last_local;
    packet.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
    return packet;
}

qb::io::quic::backend_event
data_event(std::uint64_t connection_id, std::uint64_t stream_id, char byte) {
    return {qb::io::quic::backend_event::kind::stream_data, connection_id, stream_id, 0, {}, {static_cast<std::byte>(byte)}};
}

std::string
what_poll_throws(qb::io::async::quic::endpoint &endpoint) {
    try {
        endpoint.poll();
    } catch (std::exception const &e) {
        return e.what();
    }
    return {};
}

template <typename Call>
std::string
what_throws(Call &&call) {
    try {
        std::forward<Call>(call)();
    } catch (std::exception const &e) {
        return e.what();
    }
    return {};
}

} // namespace quic_adapter_held_test

/**
 * @test A transport the leading packet drain fails is closed, and what that close's handler throws waits for the
 *       call's event drain and reap
 * @brief The close fail_transport() dispatches was held only at the credit drain. From the packet drain
 *        that leads every call -- here poll()'s --, the handler's exception unwound before the call's event drain and
 *        reap: the events queued meanwhile were never drained (the socket closed, the watchers stopped, nothing drained
 *        them later). Now the call drains them -- delivering none: the close was its connection's last word
 *        -- and reaps, then the exception goes on.
 */
TEST(QuicAdapterEndpoint, WhatAFailedTransportsCloseThrowsWaitsForTheEventsAndTheReap) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.throw_on_close = true;
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));

    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "close boom");
    EXPECT_EQ(endpoint.closes, 1);
    EXPECT_TRUE(raw->queued_events.empty()) << "the events queued with the failed transport were left undrained";
    EXPECT_EQ(endpoint.data_dispatches, 0u) << "an event of the dead connection was delivered after its close";
    EXPECT_EQ(endpoint.reaps, 1) << "the reap was skipped";
    EXPECT_FALSE(endpoint.is_open());
}

/**
 * @test A call a handler makes never hears what another handler under it threw: the program's outermost call does
 * @brief Huly QB-1283: a handler's send whose packet flush failed the transport heard what the close's
 *        handler threw -- an exception from a handler it knows nothing of, in the middle of its own work --, and the
 *        program's poll() did not. Held now: the send returns, and poll() hears it once its drains are done.
 */
TEST(QuicAdapterEndpoint, ACallUnderAHandlerNeverHearsWhatAnotherHandlerThrew) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    endpoint.probe = raw;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.throw_on_close = true;
    endpoint.on_data        = [](quic_adapter_held_test::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &ev) {
        ep.probe->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*ep.probe)); // the send's flush fails
        try {
            ep.send_stream_data(ev.connection_id, ev.id, std::string_view{"x"});
        } catch (...) {
            ep.send_threw = true;
        }
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));

    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "close boom") << "the program's call did not hear it";
    EXPECT_FALSE(endpoint.send_threw) << "a call under a handler heard what another handler threw";
    EXPECT_EQ(endpoint.closes, 1);
}

/**
 * @test close() always ends: its tail runs, then what a handler under its drain threw goes on
 * @brief The exception left close() from its drain, before its tail -- watchers stopped, socket closed,
 *        state closed --: a server endpoint stayed open, its socket bound, and could not listen again.
 */
TEST(QuicAdapterEndpoint, CloseAlwaysEndsThenWhatAHandlerThrewGoesOn) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    endpoint.throw_on_close       = true;
    raw->stats.active_connections = 1;
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 7, 0, 0, "bye", {}}); // what the close ends

    EXPECT_THROW(endpoint.close(), std::runtime_error);
    EXPECT_EQ(endpoint.closes, 1);
    EXPECT_FALSE(endpoint.is_open()) << "the close stopped where the handler threw: the endpoint stayed open";
    EXPECT_EQ(endpoint.current_state(), State::closed);
    EXPECT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "")) << "a half-closed endpoint could not listen again";
}

/**
 * @test The backend's own event drain that throws is held: the reap runs, and the first exception goes on
 * @brief drain_events() throwing on a later pass of the drain unwound at once: the handler's exception
 *        held before it was lost without a word, and the reap was skipped.
 */
TEST(QuicAdapterEndpoint, AnEventDrainThatThrowsIsHeldAndTheReapStillRuns) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    endpoint.probe = raw;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.data_throws = {"handler boom"};
    endpoint.on_data     = [armed = true](quic_adapter_held_test::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &ev) mutable {
        if (!std::exchange(armed, false))
            return;
        ep.extend_stream_credit(ev.connection_id, ev.id, 1); // another pass of the drain...
        ep.probe->throw_on_next_event_drain = true;          // ...whose drain_events() throws
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));

    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "handler boom") << "the first exception of the drain was lost";
    EXPECT_EQ(endpoint.reaps, 1) << "the reap was skipped";
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 4, 'b'));
    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "");
    EXPECT_EQ(endpoint.data_dispatches, 2u) << "the drain stopped delivering";
}

/**
 * @test What the batch's handlers queued is delivered in the drain whose credit drain failed
 * @brief A failed credit drain `break`-ed out of the drain, and what the handlers had queued -- here a
 *        stream's close, from a reset a handler made -- waited for a drain that may never come.
 */
TEST(QuicAdapterEndpoint, WhatTheHandlersQueuedIsDeliveredAfterAFailedCreditDrain) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    endpoint.probe = raw;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.on_data = [](quic_adapter_held_test::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &ev) {
        ep.reset_stream(ev.connection_id, 4, 9);             // queues stream 4's close
        ep.extend_stream_credit(ev.connection_id, ev.id, 1); // the batch's credit drain...
        ep.probe->throw_on_next_packet_drain = true;         // ...fails
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));

    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "packet drain boom");
    EXPECT_EQ(endpoint.stream_closes, 1) << "the close a handler queued was left behind the failed credit drain";
    EXPECT_EQ(endpoint.reaps, 1);
}

/**
 * @test Of two handlers that throw in one batch, the first's exception goes on
 * @brief "the first exception wins" had no witness -- a hold that keeps the last passed every case.
 */
TEST(QuicAdapterEndpoint, OfTwoHandlersThatThrowTheFirstsExceptionGoesOn) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.data_throws = {"first", "second"};
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 4, 'b'));

    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "first");
    EXPECT_EQ(endpoint.data_dispatches, 2u);
}

/**
 * @test A credit drain that throws after a handler threw lets the reap run, and the handler's exception goes on
 * @brief The credit drain's catch had no witness -- rethrown at once, it skipped the reap and replaced
 *        the handler's exception with its own.
 */
TEST(QuicAdapterEndpoint, ACreditDrainThatThrowsAfterAHandlerLetsTheReapRunAndTheHandlerWin) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    endpoint.probe = raw;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.data_throws = {"handler boom"};
    endpoint.on_data     = [](quic_adapter_held_test::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &ev) {
        ep.extend_stream_credit(ev.connection_id, ev.id, 1);
        ep.probe->throw_on_next_packet_drain = true;
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));

    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "handler boom");
    EXPECT_EQ(endpoint.reaps, 1) << "the reap was skipped";
}

/**
 * @test Every call of the endpoint lets go on what a failed transport's close threw once its events and reap are done
 * @brief The scope of each public call had no witness of its own -- the case of fail_transport()'s close drove poll()
 *        only. Each call here starts with a packet drain whose flush fails the transport, whose close's handler throws:
 *        the event queued behind it is drained -- not delivered: the close was its connection's last word
 *        --, the reap runs, then the exception leaves THAT call. listen() is not
 *        among them: a server's flush drops a datagram it cannot send and never fails its transport. connect() drains
 *        no event: its scope has a witness of its own
 *        (AConnectWhoseFirstFlushFailsLetsTheClosesExceptionGoOnOnceItsDrainIsDone).
 */
TEST(QuicAdapterEndpoint, EveryCallLetsGoOnWhatAFailedTransportsCloseThrewOnceItsEventsAndReapAreDone) {
    using quic_adapter_held_test::HeldEndpoint;
    struct a_call {
        char const                         *name;
        std::function<void(HeldEndpoint &)> run;
    };
    const std::vector<a_call> calls{
        {"poll", [](HeldEndpoint &ep) { ep.poll(); }},
        {"send_stream_data", [](HeldEndpoint &ep) { ep.send_stream_data(0, 0, std::string_view{"x"}); }},
        {"extend_stream_credit", [](HeldEndpoint &ep) { ep.extend_stream_credit(0, 0, 1); }},
        {"reset_stream", [](HeldEndpoint &ep) { ep.reset_stream(0, 4, 1); }},
        {"stop_stream", [](HeldEndpoint &ep) { ep.stop_stream(0, 4, 1); }},
        {"send_datagram", [](HeldEndpoint &ep) { ep.send_datagram(std::string_view{"d"}); }},
        {"close_connection", [](HeldEndpoint &ep) { ep.close_connection(0, 0, "bye"); }},
        {"close", [](HeldEndpoint &ep) { ep.close(); }},
        {"on(timer)",
         [](HeldEndpoint &ep) {
             qb::io::async::event::timer fired{qb::io::async::listener::current.loop()};
             ep.on(fired);
         }},
        {"on(io)", [](HeldEndpoint &ep) {
             qb::io::async::event::io ready{qb::io::async::listener::current.loop()};
             ep.on(ready);
         }},
    };
    for (auto const &call : calls) {
        SCOPED_TRACE(call.name);
        FakeQuicBackend *raw = nullptr;
        HeldEndpoint     endpoint{make_fake(raw)};
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        endpoint.throw_on_close = true;
        raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // the call's first drain fails it
        raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
        int closes_at_the_data = -1;
        endpoint.on_data       = [&closes_at_the_data](HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
            closes_at_the_data = ep.closes;
        };
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { call.run(endpoint); }), "close boom") << "the call did not hear it";
        EXPECT_EQ(endpoint.closes, 1);
        EXPECT_TRUE(raw->queued_events.empty()) << "the event queued behind the failed transport was left undrained";
        // A call writes first: its drain fails the transport before the event is told, and the event is dropped. A read
        // tells its events before it writes: the event, read while the transport lived, is told -- then the write fails.
        const bool a_read = std::string_view{call.name} == "on(io)";
        EXPECT_EQ(endpoint.data_dispatches, a_read ? 1u : 0u) << "an event of the dead connection was delivered after its close";
        EXPECT_EQ(closes_at_the_data, a_read ? 0 : -1) << "the read's event was told after the close its write earned";
        EXPECT_EQ(endpoint.reaps, 1) << "the reap was skipped";
    }
}

/**
 * @test connect() whose first flush fails its transport lets the close's exception go on once its drain is done
 * @brief Huly QB-1283: connect() opens a call_scope of its own around its first packet drain. The
 *        transport that drain's flush fails is closed inside connect(), and what the close's handler throws is held,
 *        then goes on from connect() once the drain has done its own work -- the statistics read after the failure.
 *        Without that scope fail_transport()'s own scope is the outermost: the exception left from inside the flush,
 *        and the drain's work after it was skipped.
 */
TEST(QuicAdapterEndpoint, AConnectWhoseFirstFlushFailsLetsTheClosesExceptionGoOnOnceItsDrainIsDone) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    endpoint.probe          = raw;
    endpoint.throw_on_close = true;
    endpoint.on_close       = [](quic_adapter_held_test::HeldEndpoint &ep) {
        ep.probe->stats.bytes_sent = 7;
    };
    // The client's first datagram, already queued, which the socket refuses at once (EMSGSIZE). Its peer is named here:
    // the backend knows none before start_client().
    auto first   = quic_adapter_held_test::oversized_packet(*raw);
    first.remote = qb::io::endpoint("127.0.0.1", 4433);
    raw->queued_packets.push_back(std::move(first));

    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<void>(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"})); }),
              "close boom")
        << "connect() did not hear what the close's handler threw";
    EXPECT_EQ(endpoint.closes, 1);
    EXPECT_EQ(endpoint.stats().bytes_sent, 7u) << "the drain's work after the failure was skipped: the exception left from inside it";
}

/**
 * @test A transport the flush failed arms no timer, and its close is told once
 * @brief Huly QB-1283 (pre-existing): fail_transport() stops both watchers and closes the socket, and the
 *        packet drain it came from went on: it re-armed the timer with the backend's next timeout -- a PTO --, whose
 *        probe the endpoint wrote on the closed socket: the transport failed again and on(connection_closed) was told
 *        again, at every PTO until the handshake's or the idle timeout. A close() made from the close's own handler
 *        (qbm-http's HTTP/3 client does) was re-armed the same way by the drain around it. Here the backend's next
 *        timeout is due at once, and each timeout writes a probe. The timer itself is looked at too: on(timer) returns
 *        at once on a closed socket since, and the backend's timeout alone could not tell a timer armed again (a
 *        mutant's loop held a started timer after the transport failed, until the backend's next deadline -- its idle
 *        timeout, ~30 s).
 */
TEST(QuicAdapterEndpoint, ATransportTheFlushFailedArmsNoTimerAndIsClosedOnce) {
    for (const bool close_in_its_handler : {false, true}) {
        SCOPED_TRACE(close_in_its_handler ? "close() from the close's handler" : "the close's handler does nothing");
        FakeQuicBackend                     *raw = nullptr;
        quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
        struct ev_loop *const                loop          = qb::io::async::listener::current.loop();
        const unsigned int                   started_first = ev_active_count(loop); // before the endpoint starts its own
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        if (close_in_its_handler)
            endpoint.on_close = [](quic_adapter_held_test::HeldEndpoint &ep) {
                ep.close();
            };
        raw->next_timeout_at  = std::chrono::steady_clock::now(); // a timer armed from now on is due at once
        raw->probe_on_timeout = true;
        raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
        endpoint.poll(); // its leading flush fails the transport
        const int told = endpoint.closes;
        ASSERT_GE(told, 1) << "the failed transport's close was not told";
        EXPECT_EQ(ev_active_count(loop), started_first) << "a watcher of the failed transport was started again: its timer";
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
        while (std::chrono::steady_clock::now() < until)
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        EXPECT_EQ(raw->timeout_calls, 0) << "the timer of a failed transport fired";
        EXPECT_EQ(endpoint.closes, told) << "the close of a failed transport was told again";
        EXPECT_FALSE(endpoint.is_open());
    }
}

/**
 * @test A failed transport's close is told once, whatever closes the endpoint or drains after it
 * @brief Huly QB-1283: the fix of the case before kept the timer of a failed transport unarmed, but every other packet
 *        drain still wrote on its closed socket. A close() after the failure -- the program's, or one from the close's
 *        own handler, as qbm-http's HTTP/3 client makes -- closed the backend, whose CONNECTION_CLOSE the flush wrote
 *        on the closed socket: the transport failed again and its close was told again, then the backend's own close
 *        event a third time; a later drain with a datagram pending did the same. The fake's close() does what the
 *        native backend's does (`close_like_native`).
 */
TEST(QuicAdapterEndpoint, AFailedTransportsCloseIsToldOnceWhateverClosesOrDrainsAfterIt) {
    for (const bool close_in_its_handler : {false, true}) {
        SCOPED_TRACE(close_in_its_handler ? "close() from the close's handler" : "close() by the program after it");
        FakeQuicBackend                     *raw = nullptr;
        quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        raw->close_like_native    = true;
        raw->stats.active_streams = 2; // what the backend still counts: its connection is gone all the same
        if (close_in_its_handler)
            endpoint.on_close = [armed = true](quic_adapter_held_test::HeldEndpoint &ep) mutable {
                if (std::exchange(armed, false)) // once: a close that failed the transport again recursed through here
                    ep.close();
            };
        raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
        endpoint.poll(); // its leading flush fails the transport
        ASSERT_GE(endpoint.closes, 1) << "the failed transport's close was not told";

        qb::io::quic::packet later; // a datagram a later drain finds pending
        later.remote = raw->last_remote;
        later.local  = raw->last_local;
        later.payload.assign(16, std::byte{'p'});
        raw->queued_packets.push_back(std::move(later));
        endpoint.poll();
        EXPECT_EQ(endpoint.stats().active_connections, 0u) << "the statistics of a failed transport still count it";
        EXPECT_EQ(endpoint.stats().active_streams, 0u) << "the statistics of a failed transport still count its streams";
        EXPECT_THROW(static_cast<void>(endpoint.open_bidirectional_stream()), std::runtime_error)
            << "a stream was opened on a failed transport";
        endpoint.close_connection(0, 0, "after the failure"); // the backend queues its connection's close
        endpoint.poll();
        endpoint.close();
        EXPECT_EQ(endpoint.closes, 1) << "the close of a failed transport was told again";
        EXPECT_EQ(raw->close_calls, 0) << "the backend of a failed transport was closed again";
        EXPECT_FALSE(endpoint.is_open());
    }
}

/**
 * @test What the backend reported before a transport failed admits no session after it, and no stream is opened on it
 * @brief Huly QB-1283: only a close was dropped after a failed transport. The rest of the batch was
 *        dispatched: data of another stream admitted a session on the dead connection, which nothing cleared again (its
 *        close dropped, connect() keeping the registry), and open_*_stream_session() opened one. Nothing the backend
 *        reports after the failure is dispatched, and no stream is opened.
 */
TEST(QuicAdapterConnector, WhatABatchHeldForAFailedTransportAdmitsNoSessionAndNoStreamOpensOnIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::quic_frame_hook = [raw, armed = true](quic_adapter_test::ThrowingQuicStreamSession &, std::string const &) mutable {
        if (std::exchange(armed, false)) // its answer's flush fails the transport
            raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
        return false;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    quic_adapter_test::queue_stream_data(*raw, 0, 5, "okay"); // the same batch: reported before the failure
    client.poll();
    quic_adapter_test::quic_frame_hook = nullptr;
    EXPECT_EQ(client.stream_session(0, 5), nullptr) << "a session was admitted on the dead connection";
    EXPECT_THROW(static_cast<void>(client.open_bidirectional_stream_session()), std::runtime_error)
        << "a stream was opened on the failed transport";
}

/**
 * @test A derived class's own drain, and its own transport failure, let go on what they held
 * @brief drain_backend_events() and fail_transport() are protected, and each opens a scope of its own --
 *        equivalent in-tree, where every caller opens one first. A derived class that calls them makes their scope the
 *        outermost: what a handler under them threw goes on from that call, never held for a later one.
 */
TEST(QuicAdapterEndpoint, ADerivedClassesOwnDrainAndTransportFailureLetGoOnWhatTheyHeld) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    endpoint.data_throws = {"handler boom"};
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { endpoint.drain_events_now(); }), "handler boom");
    EXPECT_EQ(endpoint.reaps, 1);

    endpoint.throw_on_close = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { endpoint.fail_transport_now(); }), "close boom");
    EXPECT_EQ(endpoint.closes, 1);
    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "") << "a later call heard what the derived call held";
}

/**
 * @test An endpoint's call_scope lets what it held go on from the outermost call only, and a scope left unfinished
 *       does not leave it for a later call
 * @brief Huly QB-1283: the public form of the rule -- a layer with work of its own after its calls of the
 *        endpoint opens a scope around them (qbm-http's HTTP/3 connection does).
 */
TEST(QuicAdapterEndpoint, ACallScopeLetsWhatItHeldGoOnFromTheOutermostCallOnly) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.data_throws = {"held", "dropped"};

    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    {
        qb::io::async::quic::endpoint::call_scope outer{endpoint};
        EXPECT_TRUE(outer.outermost());
        EXPECT_NO_THROW(endpoint.poll()) << "a call under another call let the exception go on";
        EXPECT_THROW(outer.finish(), std::runtime_error) << "the outermost call did not let it go on";
        EXPECT_NO_THROW(outer.finish()) << "a finished scope let it go on again";
    }

    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'b'));
    try {
        qb::io::async::quic::endpoint::call_scope outer{endpoint};
        endpoint.poll();
        throw std::logic_error("the call's own work"); // its scope never finished: what it held is logged
    } catch (std::logic_error const &) {
    }
    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(endpoint), "") << "a later call heard what an earlier call held";
}

namespace quic_adapter_held_test {
/// The endpoint's count of the calls open on it, read through qb_test_private_member.h's door, opened below.
struct calls_open {
    using type = std::uint32_t qb::io::async::quic::endpoint::*;
};
} // namespace quic_adapter_held_test
template struct qb::io::test::private_member_door<quic_adapter_held_test::calls_open, &qb::io::async::quic::endpoint::_call_depth>;

/**
 * @test A handler under a public call of the endpoint sees one call open, and so does one under a class's own drain
 * @brief Huly QB-1283: one call, one scope. The event drain a public call ends with opened a scope of its own under
 *        the call's -- a count taken and given back, a test at each end, for nothing: under an open call a scope lets
 *        nothing go on. The drain opens one only where no call hands it its frame: a class's own drain, a start's, a
 *        failed transport's.
 */
TEST(QuicAdapterEndpoint, AHandlerUnderAPublicCallSeesOneCallOpen) {
    namespace h          = quic_adapter_held_test;
    FakeQuicBackend *raw = nullptr;
    h::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    std::uint32_t open = 0;
    endpoint.on_data   = [&open](h::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
        open = static_cast<qb::io::async::quic::endpoint &>(ep).*qb::io::test::private_member<h::calls_open>::pointer;
    };
    const auto told_under = [&](auto &&call) {
        open = 0;
        raw->queued_events.push_back(h::data_event(0, 0, 'a'));
        call();
        return open;
    };
    EXPECT_EQ(told_under([&] { endpoint.poll(); }), 1u) << "poll()";
    EXPECT_EQ(told_under([&] { endpoint.send_stream_data(0, 0, std::string_view{"x"}); }), 1u) << "a send";
    EXPECT_EQ(told_under([&] { endpoint.extend_stream_credit(0, 0, 1); }), 1u) << "a credit";
    EXPECT_EQ(told_under([&] { endpoint.send_datagram(0, std::string_view{"x"}); }), 1u) << "a datagram";
    EXPECT_EQ(told_under([&] { endpoint.drain_events_now(); }), 1u) << "a class's own drain";
}

namespace quic_adapter_drain_guard_test {
/// The type the tests' door into the endpoint's drain guards is defined for.
struct door_key {};
} // namespace quic_adapter_drain_guard_test

namespace qb::io::async::quic {
/// The door these cases end each drain's guard through, in a state no call of the endpoint leaves it in since every
/// dispatch is held (the product declares the door and never defines it).
template <>
struct endpoint_test_peer<quic_adapter_drain_guard_test::door_key> {
    /// The event drain's guard ended with a credit still owed -- what an exception that bypassed the drain's last flush
    /// leaves: whether the writable event is asked for after it.
    static bool
    a_credit_owed_at_the_event_drains_end_asks_for_a_writable_event(endpoint &ep) {
        {
            endpoint::own_frame               frame{ep};
            const endpoint::event_drain_guard guard{ep, frame.frame};
            ep._credit_packets_pending = true;
        }
        return ep._io_event != nullptr && (ep._io_event->events & EV_WRITE) != 0;
    }
    /// The packet drain's guard ended on a backend that is not the one its drain began on, the endpoint's streak of
    /// failed drains at `streak` before it: the streak and the owed credit it leaves.
    static std::pair<std::uint32_t, bool>
    what_a_drain_on_a_replaced_backend_leaves(endpoint &ep, std::uint32_t streak, bool completed) {
        ep._packet_drain_failures  = streak;
        ep._credit_packets_pending = false;
        {
            endpoint::own_frame          frame{ep};
            endpoint::packet_drain_guard guard{ep, frame.frame, nullptr, true}; // began on no backend of the endpoint's
            guard.completed = completed;
        }
        return {ep._packet_drain_failures, ep._credit_packets_pending};
    }
    /// The packet drain a class of one's own calls outside every call of the endpoint, on a backend the endpoint holds
    /// as the one it made itself -- as it holds its native one, which a start after a close replaces and a start that
    /// throws lets go (`ensure_backend()`, `restart_after_close()`, `start_connecting()`). The tests' double stands in
    /// for the first of them: it can queue a datagram the system refuses.
    static void
    a_classes_own_packet_drain_on_a_backend_the_endpoint_made(endpoint &ep) {
        ep._native_backend_owned = true;
        ep.drain_backend_packets();
    }
    /// Whether the endpoint holds a backend.
    [[nodiscard]] static bool
    holds_a_backend(endpoint const &ep) noexcept {
        return ep._backend != nullptr;
    }
};
} // namespace qb::io::async::quic

/**
 * @test The event drain's guard asks for a writable event when a credit is still owed at its end, and the packet
 *       drain's guard settles nothing on a backend its drain did not begin on
 * @brief Huly QB-1283: two ends of the drains' guards no call reaches since every dispatch is held -- a credit an
 *        exception left unflushed past the event drain is retried at the next writable event; a packet drain under
 *        which the backend was replaced ends without touching the new backend's streak of failures or its credit.
 */
TEST(QuicAdapterEndpoint, TheDrainsGuardsSettleACreditLeftOwedAndNothingOfAReplacedBackend) {
    using door                        = qb::io::async::quic::endpoint_test_peer<quic_adapter_drain_guard_test::door_key>;
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    using left = std::pair<std::uint32_t, bool>;
    EXPECT_EQ(door::what_a_drain_on_a_replaced_backend_leaves(endpoint, 3, true), (left{3, false}))
        << "a drain that completed on another backend ended this backend's streak";
    EXPECT_EQ(door::what_a_drain_on_a_replaced_backend_leaves(endpoint, 3, false), (left{3, false}))
        << "a drain that failed on another backend was counted, or its credit kept, on this one";
    static_cast<void>(door::what_a_drain_on_a_replaced_backend_leaves(endpoint, 0, true));
    EXPECT_TRUE(door::a_credit_owed_at_the_event_drains_end_asks_for_a_writable_event(endpoint))
        << "a credit left owed past the event drain waits for the next datagram";
}

/**
 * @test An endpoint closed while an exception unwinds logs what a handler under the close threw
 * @brief Huly QB-1283: a destructor that closes its endpoint during an unwinding -- an object on the
 *        stack of a function that threw -- heard what a handler under the close threw, and a second exception leaving
 *        a destructor ended the process. It is logged there; the unwinding exception goes on.
 */
TEST(QuicAdapterEndpoint, AnEndpointClosedDuringAnUnwindingLogsWhatAHandlerThrew) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    endpoint.throw_on_close       = true;
    raw->stats.active_connections = 1;
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 7, 0, 0, "bye", {}});
    struct closes_at_its_end {
        quic_adapter_held_test::HeldEndpoint &ep;
        ~closes_at_its_end() {
            ep.close();
        }
    };
    const auto unwind = [&endpoint] {
        const closes_at_its_end closer{endpoint};
        throw std::logic_error("unwinding");
    };

    EXPECT_THROW(unwind(), std::logic_error);
    EXPECT_EQ(endpoint.closes, 1);
    EXPECT_FALSE(endpoint.is_open());
}

/**
 * @test An endpoint whose backend's close throws still ends, and at its destruction the throw is logged
 * @brief close() ends on every way out -- the backend's own failure included: its watchers stopped, its
 *        socket closed, the endpoint closed --, and nothing leaves a destructor: `~endpoint()` closes, and a backend
 *        that throws there ended the process.
 */
TEST(QuicAdapterEndpoint, AnEndpointWhoseBackendCloseThrowsStillEndsAndItsDestructionLogsIt) {
    {
        FakeQuicBackend              *raw = nullptr;
        qb::io::async::quic::endpoint endpoint{make_fake(raw)};
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        raw->throw_on_close = true;
        EXPECT_THROW(endpoint.close(), std::runtime_error);
        EXPECT_FALSE(endpoint.is_open()) << "the close stopped where its backend threw";
        EXPECT_EQ(endpoint.current_state(), State::closed);
        EXPECT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"})) << "a half-closed endpoint could not connect again";
        raw->throw_on_close = true;
    }
    SUCCEED();
}

/**
 * @test A flush whose send delivers an event whose handler throws releases the bytes the backend took first
 * @brief The exception left the send -- under the hand-over, after the backend had taken the bytes and
 *        before the session released them --: the next hand-over sent the same chunk again, and the flush skipped the
 *        session's on(eos). The flush is one call now: its sends hold, the bytes are released, and the exception goes
 *        on from the flush.
 */
TEST(QuicAdapterServer, AFlushWhoseSendDeliversAThrowingHandlerReleasesItsBytesFirst) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    raw->ack_on_send_stream_data = true; // the send's drain delivers its ack...
    server.throw_on_ack          = true; // ...whose handler throws

    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_EQ(session->pendingWrite(), 0u) << "the bytes the backend took were kept for another send";
    EXPECT_EQ(quic_adapter_test::quic_eos, 1) << "the flush skipped the session's on(eos)";
    raw->ack_on_send_stream_data = false;
    EXPECT_TRUE(server.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 4u) << "the same bytes were sent twice";
}

/**
 * @test A finish whose send delivers an event whose handler throws releases the bytes the backend took first
 * @brief The finish's own scope had no witness (the case before drove the flush). Without it the send is the
 *        endpoint's outermost call and lets the handler's exception go on between the send and the release of its
 *        bytes.
 */
TEST(QuicAdapterServer, AFinishWhoseSendDeliversAThrowingHandlerReleasesItsBytesFirst) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("tail", std::size_t{4});
    raw->ack_on_send_stream_data = true; // the send's drain delivers its ack...
    server.throw_on_ack          = true; // ...whose handler throws

    EXPECT_THROW(static_cast<void>(server.finish_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_EQ(session->pendingWrite(), 0u) << "the bytes the backend took were kept for another send";
    EXPECT_EQ(quic_adapter_test::quic_eos, 1) << "the finish skipped the session's on(eos)";
    EXPECT_EQ(raw->fin_calls, 1) << "the finish stopped before its FIN";
}

/**
 * @test The documented braced-ALPN spelling `connect(uri, {"h3", ...})` compiles and is honoured
 * @brief Regression (hard COMPILE error, ambiguous overload): `qb::io::quic::tls_config` is an
 *        AGGREGATE whose first member is a `std::filesystem::path`, so a braced list of string
 *        literals initialises it exactly as well as it initialises `std::vector<std::string>` —
 *        making `connect(remote_uri, {"h3"})` ambiguous against the `tls_config` overload. That is
 *        the spelling the parameter's own default argument and qb/readme/3_qb_io/quic_transport.md
 *        both advertise, and it is how a caller selects a non-default ALPN set; no test or example
 *        ever used it, so nothing caught it. A `std::initializer_list<std::string>` overload now
 *        disambiguates it (a braced-init-list prefers `initializer_list` over any other
 *        list-initialisation, [over.ics.rank]/3.1) on `endpoint` AND on both `connector`
 *        specialisations, whose own declarations hide the base overload set.
 */
TEST(QuicAdapterEndpoint, BracedAlpnListSelectsTheVectorOverload) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};

    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}, {"h3", "hq-interop"}));
    EXPECT_EQ(endpoint.current_state(), State::connecting);
    ASSERT_EQ(raw->start_client_calls, 1);
    EXPECT_EQ(raw->last_alpn, (std::vector<std::string>{"h3", "hq-interop"})) << "the braced list must reach the backend verbatim";

    // The connector specialisations hide the base overload set — cover them too.
    FakeQuicBackend   *raw2 = nullptr;
    CallbackQuicClient client{make_fake(raw2)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}, {"h3"}));
    EXPECT_EQ(raw2->last_alpn, (std::vector<std::string>{"h3"}));
}

TEST(QuicAdapterEndpoint, ColdCapabilitiesRemainUnavailableForLegacyBackends) {
    qb::io::async::quic::endpoint empty;
    EXPECT_FALSE(empty.smoothed_rtt(7).has_value());
    EXPECT_FALSE(empty.set_accepting_connections(false));
    EXPECT_EQ(empty.backend(), nullptr) << "a query must not create a native backend";

    FakeQuicBackend              *raw = nullptr; // unchanged old backend: neither new virtual is implemented
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};
    raw->stats.smoothed_rtt_us = 123;
    EXPECT_FALSE(endpoint.smoothed_rtt().has_value());
    EXPECT_FALSE(endpoint.smoothed_rtt(7).has_value()) << "an aggregate is not a per-connection estimate";
    EXPECT_FALSE(endpoint.set_accepting_connections(false));
    EXPECT_FALSE(endpoint.set_accepting_connections(true));
}

// =============================================================================
// QB-1283: ONE SETTLEMENT POINT, AFTER EACH DRAIN
// =============================================================================

namespace quic_adapter_test {

/// A connector whose connection_closed handler connects again, once -- close()'s doc allows it, and qbm-http's HTTP/3
/// client does it.
class ReconnectingQuicConnector
    : public qb::io::async::quic::connector<ReconnectingQuicConnector, ThrowingQuicStreamSession>
    , public ThrowingHooks<ReconnectingQuicConnector> {
public:
    using connector::connector;

    bool                  reconnect     = true;
    bool                  reconnected   = false;
    int                   started       = 0; ///< stream starts told
    int                   stream_closes = 0; ///< stream closes told
    std::function<void()> before_hook;       ///< run once, before the creation hook (which may throw)

    void
    on(qb::io::async::quic::event::stream_closed const &) {
        ++stream_closes;
    }

    void
    on(qb::io::async::quic::event::stream_started const &) {
        ++started;
    }

    void
    on(ThrowingQuicStreamSession &session) {
        if (before_hook)
            std::exchange(before_hook, nullptr)();
        created(session);
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        data(*this, ev);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &) {
        if (std::exchange(reconnect, false)) // as the book shows it: no close() first
            reconnected = connect(qb::io::uri{"quic://127.0.0.1:4433"});
    }
};

} // namespace quic_adapter_test

/**
 * @test A flush or a finish of a session only the registry holds keeps it alive before anything can free it
 * @brief Huly QB-1283: what taken-out sessions left was once settled at the start of a flush and a
 *        finish, before the session was kept alive: the settlement's reset drained the endpoint's events, whose close
 *        of this session's stream erased its only owner, and the hand-over ran on freed memory (on(eos) told to a
 *        destroyed session). Nothing settles inside them any more: the settlement runs after each drain, and a drain a
 *        hand-over's send makes runs with the session kept.
 */
TEST(QuicAdapterServer, AFlushOrAFinishOfASessionOnlyTheRegistryHoldsKeepsItAliveWhateverASettlementFrees) {
    for (const bool finish : {false, true}) {
        for (const bool output : {false, true}) {
            SCOPED_TRACE(std::string(finish ? "finish" : "flush") + (output ? ", with output" : ", no output"));
            quic_adapter_test::reset_quic_witnesses();
            FakeQuicBackend                      *raw = nullptr;
            quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
            quic_adapter_test::queue_stream_data(*raw, 5, 4, "okay");
            server.poll();
            server.unregisterSession(5, 4); // nobody else holds it: it dies, its stream left unended (counted)
            quic_adapter_test::queue_stream_closed(*raw, 5, 0, qb::io::quic::stream_close_reason::reset); // not dispatched yet
            auto *const session = server.stream_session(5, 0);                                            // the registry is its only owner
            ASSERT_NE(session, nullptr);
            if (output) {
                ASSERT_NE(session->publish("more", std::size_t{4}), nullptr); // its send drains: the close, then the settlement
            }
            const bool said = finish ? server.finish_stream_session(*session) : server.flush_stream_session(*session);
            server.poll();
            EXPECT_EQ(quic_adapter_test::quic_eos_after_destruction, 0) << "the hand-over ran on a session freed under it";
            EXPECT_EQ(said, !output) << "what the call said of a stream that closed under its send";
            EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream the dead session left was not settled once";
            EXPECT_EQ(raw->reset_stream_id, 4u);
            EXPECT_EQ(server.stream_session(5, 0), nullptr);
            EXPECT_EQ(server.__taken_out_count__(), 0u);
        }
    }
}

/**
 * @test A taken-out session dropped is settled after the endpoint's next drain, whatever event it brings
 * @brief Huly QB-1283: a settlement was once made only at another stream's event or hand-over: on a connection
 *        whose other streams were quiet -- a read of ACKs or PINGs, the timer -- the stream stayed open and what the
 *        session held stayed lost to the connection's window until the connection closed. Every drain settles.
 */
TEST(QuicAdapterServer, ATakenOutSessionDroppedIsSettledAfterTheNextDrainWithoutAnyEvent) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto held = quic_adapter_test::take_out_with_two_unread(server, *raw);
    ASSERT_NE(held, nullptr);
    held.reset();
    ASSERT_EQ(server.__taken_out_count__(), 1u);

    server.poll(); // a drain that brings no event
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream the dropped session left waited for another stream's event";
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(raw->extended_bytes, 4u + 2u) << "what the dropped session held was not given back";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test A connector's taken-out session dropped is settled after its next drain too
 * @brief Huly QB-1283: the connector settles in its own `drained()`, as the server does.
 */
TEST(QuicAdapterConnector, ATakenOutSessionDroppedIsSettledAfterTheNextDrainWithoutAnyEvent) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                         *raw = nullptr;
    quic_adapter_test::ThrowingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okayab"); // the peer's stream: its frame read, two bytes left
    client.poll();
    auto held = client.session_handle(0, 1);
    ASSERT_NE(held, nullptr);
    ASSERT_EQ(raw->extended_bytes, 4u);
    client.unregisterSession(0, 1);
    held.reset();
    ASSERT_EQ(client.__taken_out_count__(), 1u);

    client.poll(); // a drain that brings no event
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream the dropped session left waited for another stream's event";
    EXPECT_EQ(raw->reset_stream_id, 1u);
    EXPECT_EQ(raw->extended_bytes, 4u + 2u) << "what the dropped session held was not given back";
    EXPECT_EQ(client.__taken_out_count__(), 0u);
}

/**
 * @test A server-associated session disposed of directly is settled after the drain: its stream reset once
 * @brief Huly QB-1283: its dispose() hands it back to its server, which reads a disposal outside its
 *        end and keeps it to be settled -- left unended: its stream remembered as ended and reset, what its input held
 *        given back, and the stream's later data dropped, never admitting a second session.
 */
TEST(QuicAdapterServer, AServedSessionDisposedOfDirectlyIsSettledAfterTheDrainAndItsStreamResetOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->reset_reports_close = false;                           // the reset's close would forget the mark; natively nothing arrives after it
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // a raw session: its input keeps all six bytes
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    ASSERT_EQ(raw->extended_bytes, 0u);
    held->dispose(); // outside its end: handed back to its server

    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream the disposed session left was never reset";
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(raw->extended_bytes, 6u) << "what its input held was not given back";
    EXPECT_EQ(server.__taken_out_count__(), 0u);

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(server.hooks, 1) << "the next data admitted a second session in the middle of the stream";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream was reset twice";
    EXPECT_EQ(raw->extended_bytes, 6u + 4u) << "what came was not given back";
}

/**
 * @test A server-associated session whose creation hook throws is refused once and leaves nothing to settle
 * @brief Huly QB-1283: the refusal disposed of the session, which handed itself back to its server as
 *        a session disposed of outside its end, its stream neither gone nor marked: it was kept to be settled, and the
 *        settlement reset the refused stream a second time. A refused session is told its stream is not its own first.
 */
TEST(QuicAdapterServer, AServedSessionWhoseCreationHookThrowsIsRefusedOnceAndLeavesNothingToSettle) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->reset_reports_close = false; // the refusal's close would forget the entry: what remains is read below
    server.end_then_throw    = true;  // once
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "ping");
    server.poll();
    EXPECT_EQ(server.hooks, 2);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the refused stream was reset again, as one its session left unended";
    EXPECT_EQ(raw->reset_stream_id, 0u);
    EXPECT_EQ(server.__taken_out_count__(), 0u) << "the refused session was kept to be settled";
    EXPECT_NE(server.stream_session(5, 4), nullptr) << "the event after the throw in the batch was lost";
}

/**
 * @test A server-associated session whose creation hook throws at stream_started is admitted again at its first data
 * @brief Huly QB-1283: nothing resets a stream refused at its stream_started, and its first data
 *        admits it again (the contract). The refused session handed back to its server was kept to be settled: its
 *        stream reset after the drain, and its first data dropped.
 */
TEST(QuicAdapterServer, AServedSessionWhoseCreationHookThrowsAtStreamStartedIsAdmittedAgainAtItsFirstData) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                    *raw = nullptr;
    quic_adapter_test::ServedQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.end_then_throw = true; // once

    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 5, 0, 0, {}, {}});
    server.poll();
    EXPECT_EQ(server.hooks, 1);
    EXPECT_EQ(server.stream_session(5, 0), nullptr) << "the session the hook threw for stayed registered";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream refused at its stream_started was reset";

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    EXPECT_EQ(server.hooks, 2) << "its first data did not admit it again";
    EXPECT_NE(server.stream_session(5, 0), nullptr);
    EXPECT_EQ(raw->reset_stream_calls, 0);
}

/**
 * @test A session with no server disposed of after its FIN left is stopped at the peer's next data, then given back
 * @brief Huly QB-1283: the read found the disposal, remembered the stream as finished and dropped
 *        what came -- without the stop a finished stream gets at its data (drop_ended_stream_data()): the peer's half
 *        was stopped at its second data only. Stopped at the first, before what it carried is given back.
 */
TEST(QuicAdapterServer, ASessionDisposedOfAfterItsFinIsStoppedAtThePeersNextData) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    ASSERT_TRUE(server.finish_stream_session(5, 0)); // its FIN left
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    held->dispose(); // no server: the registry is not told

    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(raw->stop_stream_calls, 1) << "the finished stream was not stopped at the peer's data";
    EXPECT_EQ(raw->stop_stream_id, 0u);
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream whose FIN left was reset";
    EXPECT_EQ(raw->extended_bytes, 4u + 4u) << "what came was not given back";
    EXPECT_EQ(server.hooks, 1);
}

/**
 * @test A session whose handler registers another for its stream, then ends with output queued, is disposed of
 * @brief Huly QB-1283 (pre-existing): only one that ended with nothing to write was disposed of; with output
 *        queued, the read handed over the session the registry now held -- the new one -- and the one that ended was
 *        never disposed of nor told its end. Its stream is the new session's: nothing of the old one leaves, and
 *        nothing is reset.
 */
TEST(QuicAdapterServer, ASessionWhoseHandlerRegistersAnotherForItsStreamThenEndsWithOutputQueuedIsDisposedOf) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::ThrowingQuicStreamSession *second       = nullptr;
    int                                           first_serial = 0;
    quic_adapter_test::quic_frame_hook = [&server, &second, &first_serial, armed = true](quic_adapter_test::ThrowingQuicStreamSession &self,
                                                                                         std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        first_serial = self.serial;
        static_cast<void>(self.publish("left", std::size_t{4})); // queued while its stream is its own
        server.unregisterSession(5, 0);
        second = server.register_stream_session(5, 0); // its stream is the new session's now
        self.disconnect();                             // and it ends
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    quic_adapter_test::quic_frame_hook = nullptr;
    ASSERT_NE(second, nullptr);
    EXPECT_EQ(server.stream_session(5, 0), second);
    EXPECT_EQ(quic_adapter_test::quic_ended_serials, (std::vector<int>{first_serial})) << "the session that ended was never told";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the stream of the session registered for it was reset";
    EXPECT_EQ(raw->sent_stream_bytes, 0u) << "the output of a session whose stream is another's left";
}

/**
 * @test What a batch holds for a transport that failed is not dispatched into the connection its close handler opened
 * @brief Huly QB-1283: a connect() from the failed transport's close handler -- which close() allows
 *        -- cleared the failure while the drain still held the rest of the old batch: its data was dispatched into the
 *        new connection's registry (connection 0 again, stream ids starting again). A failure moves the transport's
 *        epoch, and the drain stops dispatching the batch it holds.
 */
TEST(QuicAdapterConnector, WhatABatchHeldForAFailedTransportIsNotDispatchedIntoTheConnectionItsCloseOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::quic_frame_hook = [raw, armed = true](quic_adapter_test::ThrowingQuicStreamSession &, std::string const &) mutable {
        if (std::exchange(armed, false)) // its answer's flush fails the transport
            raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
        return false;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    quic_adapter_test::queue_stream_data(*raw, 0, 5, "okay"); // the same batch: reported before the failure
    client.poll();
    quic_adapter_test::quic_frame_hook = nullptr;
    ASSERT_TRUE(client.reconnected) << "the close handler did not connect again: the case proves nothing";
    EXPECT_EQ(client.stream_session(0, 5), nullptr) << "the failed transport's batch was dispatched into the new connection";
}

// =============================================================================
// QB-1283: A SESSION ENDED UNDER ITS OWN WORK, WHAT IT GIVES BACK AND TO WHICH CONNECTION, A SETTLEMENT THAT FAILS
// =============================================================================

namespace quic_adapter_test {

/// A server that settles what sessions taken out of its registry left unended when the test says so, outside any call
/// -- as a facade of one's own does after its own drains --, and whose on(stream_closed) throws once when armed.
class SettlingQuicServer
    : public qb::io::async::quic::server<SettlingQuicServer, ThrowingQuicStreamSession>
    , public ThrowingHooks<SettlingQuicServer> {
public:
    using server::server;

    bool throw_on_close = false;

    void
    settle() {
        __settle_taken_out_streams__(*this, server_role());
    }
    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
    }
    void
    on(qb::io::async::quic::event::stream_closed const &) {
        if (std::exchange(throw_on_close, false))
            throw std::runtime_error("quic server: on(stream_closed) threw under a settlement's reset");
    }
};

} // namespace quic_adapter_test

/**
 * @test A session whose handler clears its connection's sessions, then ends, does not have its stream reset
 * @brief Huly QB-1283: only a session whose stream another one took was
 *        spared the reset; one whose stream is gone otherwise -- its connection's sessions cleared under its read --
 *        was reset again, its close told twice. Nothing of a stream that is no longer the session's own is reset.
 */
TEST(QuicAdapterServer, ASessionWhoseHandlerClearsTheSessionsThenEndsDoesNotResetItsStream) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::quic_frame_hook = [&server, armed = true](quic_adapter_test::ThrowingQuicStreamSession &self,
                                                                 std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        server.clearSessions(); // nothing of its stream is its own any more
        self.disconnect();      // and it ends
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    quic_adapter_test::quic_frame_hook = nullptr;
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the stream of a session whose connection's sessions were cleared was reset";
    EXPECT_EQ(quic_adapter_test::quic_ended.size(), 1u) << "the session that ended was not told";
}

/**
 * @test A session whose stream closes whole under its read, then ends, does not have its stream reset
 * @brief Huly QB-1283: a facade of one's own feeds outside a dispatch; the session's handler flushes
 *        it, and that send delivers its stream's whole close, then ends it. Its end once reset the closed stream -- its
 *        close told twice (a second synthetic close).
 */
TEST(QuicAdapterServer, ASessionWhoseStreamClosesWholeUnderItsReadThenEndsIsNotReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::quic_frame_hook = [&server, raw, armed = true](quic_adapter_test::ThrowingQuicStreamSession &self,
                                                                      std::string const &) mutable {
        if (!std::exchange(armed, false))
            return false;
        static_cast<void>(self.publish("ack!", std::size_t{4}));
        raw->close_stream_on_send = true; // the send delivers the stream's whole close
        static_cast<void>(server.flush_stream_session(self));
        raw->close_stream_on_send = false;
        self.disconnect();
        return true;
    };
    const qb::io::async::quic::event::stream_data ev{5, 0, "okay", false};
    static_cast<void>(server.admit(ev)); // as a facade of one's own: outside any dispatch
    quic_adapter_test::quic_frame_hook = nullptr;
    EXPECT_EQ(raw->sent_stream_bytes, 4u) << "the case proves nothing: the flush did not send";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream that closed whole under its session's read was reset";
}

/**
 * @test What a handler throws under a settlement made outside any call goes on from it
 * @brief Huly QB-1283: the settlement opened no call of the endpoint: its reset was the outermost call,
 *        which let the close's handler's exception go on into the settlement, whose catch took it for the reset's own
 *        failure -- logged as an allocation that failed, the exception lost. The settlement is one call: it goes on.
 */
TEST(QuicAdapterServer, WhatAHandlerThrowsUnderASettlementMadeOutsideAnyCallGoesOnFromIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::SettlingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    server.unregisterSession(5, 0); // nobody else holds it: it dies, its stream left unended
    server.throw_on_close = true;   // the reset's close: its handler throws
    EXPECT_THROW(server.settle(), std::runtime_error) << "what the close's handler threw under the settlement was swallowed";
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(server.__taken_out_count__(), 0u);
}

/**
 * @test What a batch holds after a client's close is not dispatched into the connection its close handler opened
 * @brief Huly QB-1283: only a failure of the transport stopped the batch; a close the backend reported
 *        -- an idle timeout, the peer's CONNECTION_CLOSE -- whose handler connected again let the rest of the old batch
 *        into the new connection's registry (connection 0 again, stream ids starting again).
 */
TEST(QuicAdapterConnector, WhatABatchHoldsAfterItsCloseIsNotDispatchedIntoTheConnectionItsCloseOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "bye", {}});
    quic_adapter_test::queue_stream_data(*raw, 0, 5, "okay"); // the same batch: reported before the close was told
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the close handler did not connect again: the case proves nothing";
    EXPECT_EQ(client.stream_session(0, 5), nullptr) << "the closed connection's batch was dispatched into the new one";
}

/**
 * @test What a refused stream carried is not given back to the connection a reconnect opened under its reset
 * @brief Huly QB-1283: the refusal's reset failed the transport -- its own packet drain -- and the
 *        close's handler connected again; the credit that follows the reset then went to connection 0, the new one: its
 *        window grew by the old stream's bytes. A credit is taken against the transport the operation began on.
 */
TEST(QuicAdapterConnector, WhatARefusedStreamCarriedIsNotGivenBackToTheConnectionAReconnectOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.hook_throws_for = 1; // the stream is refused: reset, then what it carried given back
    client.throw_once      = true;
    client.before_hook     = [raw] {
        raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the reset's drain did not fail the transport: the case proves nothing";
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->extended_bytes, 0u) << "the old stream's bytes were given back to the new connection";
}

/**
 * @test What a session the read ends still held is given back after the stream's reset or stop, never before
 * @brief Huly QB-1283: a taken-out session dropped unended, and a session with no server disposed of
 *        after its FIN, are found at their stream's next data: what their input held was given back before the facade
 *        reset or stopped the stream, a credit for a stream about to end. It is given back after, with what the data
 *        carried.
 */
TEST(QuicAdapterServer, WhatASessionTheReadEndsHeldIsGivenBackAfterItsStreamsResetOrStop) {
    for (const bool finished : {false, true}) {
        SCOPED_TRACE(finished ? "disposed of after its FIN: stopped" : "taken out and dropped: reset");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                      *raw = nullptr;
        quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        raw->reset_reports_close = false;                           // the order read below: nothing after it
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // its frame read, two bytes left in its input
        server.poll();
        auto held = server.session_handle(5, 0);
        ASSERT_NE(held, nullptr);
        if (finished) {
            ASSERT_TRUE(server.finish_stream_session(5, 0)); // its FIN left
            held->dispose();                                 // no server: the registry is not told
        } else {
            server.unregisterSession(5, 0);
        }
        held.reset();
        const auto before = raw->call_log.size();
        const auto given  = raw->extended_bytes;
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
        server.poll();
        EXPECT_EQ(raw->call_log.substr(before), finished ? "sc" : "rc") << "what the session held was given back before its stream ended";
        EXPECT_EQ(raw->extended_bytes - given, 2u + 4u) << "what it held, and what came, was not given back once";
    }
}

/**
 * @test A settlement whose reset fails settles the others, and the call around it goes on
 * @brief Huly QB-1283: the settlement was once made at the start of the next stream event, and a reset that
 *        threw there went on from the middle of that event's own work -- the event lost, the other streams left
 *        unsettled. Each stream's settlement is contained (logged), the others settled, the event served.
 */
TEST(QuicAdapterServer, ASettlementWhoseResetFailsSettlesTheOthersAndTheEventIsServed) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "okay");
    server.poll();
    server.unregisterSession(5, 0); // nobody else holds them: both die, two streams left unended
    server.unregisterSession(5, 4);
    raw->throw_on_next_reset = true;
    quic_adapter_test::queue_stream_data(*raw, 5, 8, "next"); // an event of another stream
    EXPECT_NO_THROW(server.poll()) << "a reset that failed in the settlement went on from it";
    EXPECT_EQ(raw->reset_stream_calls, 2) << "the settlement stopped at the reset that failed";
    EXPECT_EQ(server.__taken_out_count__(), 0u);
    EXPECT_NE(server.stream_session(5, 8), nullptr) << "the event the settlement ran beside was lost";
}

/**
 * @test A refused send whose stream's credit then fails still has its stream reset
 * @brief Huly QB-1283: a refused send's settlement gave back what the session held before it
 *        reset the stream; a credit that threw there left the stream remembered as reset and never reset. The reset
 *        comes first.
 */
TEST(QuicAdapterServer, ARefusedSendWhoseCreditFailsStillHasItsStreamReset) {
    quic_adapter_test::reset_quic_witnesses();
#ifdef QB_WITH_LOGGING
    qb::io::test::own_log log; // the credit's failure is said, as the settlement's
#endif
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // two bytes left in its input: owed at its end
    server.poll();
    auto *const session = server.stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    ASSERT_NE(session->publish("more", std::size_t{4}), nullptr);
    raw->throw_on_data_send   = true; // the backend refuses the chunk
    raw->throw_on_next_credit = true; // and the credit after it
    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the refused send's stream was left open behind a credit that failed";
#ifdef QB_WITH_LOGGING
    auto const text = log.drained();
    EXPECT_NE(text.find("[qb-io] a QUIC stream's settlement after its refused send threw: the fake backend refused the credit -- "
                        "contained, the first failure goes on"),
              std::string::npos)
        << text;
#endif
}

/**
 * @test A refused send whose stream's reset and credit both fail says both
 * @brief Huly QB-1283: the credit given back after an end that threw was dropped without a word -- one
 *        frame below the settlement that says a later failure. The credit's is logged where it is dropped,
 *        the reset's by the settlement; the refused send's failure goes on.
 */
TEST(QuicAdapterServer, ARefusedSendWhoseResetAndCreditBothFailSaysBoth) {
    quic_adapter_test::reset_quic_witnesses();
#ifdef QB_WITH_LOGGING
    qb::io::test::own_log log;
#endif
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // two bytes left in its input: owed at its end
    server.poll();
    auto *const session = server.stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    ASSERT_NE(session->publish("more", std::size_t{4}), nullptr);
    auto const credits        = raw->extend_stream_credit_calls;
    raw->throw_on_data_send   = true; // the backend refuses the chunk
    raw->throw_on_next_reset  = true; // then the reset
    raw->throw_on_next_credit = true; // and the credit given back after it
    EXPECT_THROW(static_cast<void>(server.flush_stream_session(*session)), std::runtime_error);
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->extend_stream_credit_calls, credits + 1) << "the credit was not given back after the reset that failed";
#ifdef QB_WITH_LOGGING
    auto const text = log.drained();
    EXPECT_NE(text.find("[qb-io] a QUIC stream's credit after its end failed threw: the fake backend refused the credit -- "
                        "contained, the end's failure goes on"),
              std::string::npos)
        << text;
    EXPECT_NE(text.find("[qb-io] a QUIC stream's settlement after its refused send threw: the fake backend refused the reset -- "
                        "contained, the first failure goes on"),
              std::string::npos)
        << text;
#endif
}

// =============================================================================
// QB-1283: A CONNECTION A HANDLER OPENS OR ENDS UNDER A DISPATCH, A LISTENER'S CLOSE, WHAT A READ CONSUMED, SETTLED()
// =============================================================================

namespace quic_adapter_test {

/// A server that records each connection close it is told.
class ClosingQuicServer
    : public qb::io::async::quic::server<ClosingQuicServer, ThrowingQuicStreamSession>
    , public ThrowingHooks<ClosingQuicServer> {
public:
    using server::server;

    std::vector<std::uint64_t> closes;
    int                        started = 0; ///< stream starts told
    std::function<void()>      hook_step;   ///< run once from the creation hook, after created()

    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
        if (hook_step)
            std::exchange(hook_step, nullptr)();
    }
    void
    on(qb::io::async::quic::event::stream_started const &) {
        ++started;
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        data(*this, ev);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        closes.push_back(ev.connection_id);
    }
};

/// A server whose work after each drain -- `settled()`, declared without `override`: a build without the hook compiles
/// it and never calls it -- records what the settlement left, and sends.
class SettledQuicServer
    : public qb::io::async::quic::server<SettledQuicServer, ThrowingQuicStreamSession>
    , public ThrowingHooks<SettledQuicServer> {
public:
    using server::server;

    int         settled_calls        = 0;
    std::size_t taken_out_at_settled = ~std::size_t{0};
    bool        send_once            = true;

    void
    settled() {
        ++settled_calls;
        taken_out_at_settled = __taken_out_count__();
        if (std::exchange(send_once, false)) // a send drains again, and settled() follows that drain too: once
            send_datagram(std::string_view{"late"});
    }
    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
    }
};

/// The creation hook's step that ends the transport: its datagram's packet drain writes an oversized packet, the UDP
/// write fails (fail_transport()), and the reconnecting connector's close handler connects again.
inline std::function<void()>
end_the_transport_from(ReconnectingQuicConnector &client, FakeQuicBackend &raw) {
    return [&client, &raw] {
        raw.queued_packets.push_back(quic_adapter_held_test::oversized_packet(raw));
        client.send_datagram(std::string_view{"x"});
    };
}

} // namespace quic_adapter_test

/**
 * @test A listener's close tells the close of every connection its batch carries, and its registry is cleared
 * @brief Huly QB-1283: the epoch was once moved at a server's own close (`{0}`), and the drain stopped
 *        there -- the native close() reports the listener's close first, then each connection's: none was told, and the
 *        sessions of every connection stayed registered (their ids, which a re-listen's backend uses again). What
 *        follows the listener's close in its batch is dropped, and a connection's close does not reopen the endpoint.
 */
TEST(QuicAdapterServer, AListenersCloseTellsTheCloseOfEveryConnectionItsBatchCarriesAndClearsTheRegistry) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::ClosingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "", {}}); // told connected
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    ASSERT_NE(server.stream_session(5, 0), nullptr);
    // As the native close() reports it: the listener's close first, then each connection's -- data in between.
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "listener closed", {}});
    quic_adapter_test::queue_stream_data(*raw, 5, 4, "late");
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 5, 0, 0, "connection closed", {}});
    const auto sends_before = raw->send_stream_data_calls;
    server.poll();
    EXPECT_EQ(server.closes, (std::vector<std::uint64_t>{0, 5})) << "the close of a connection the listener's close ended was dropped";
    EXPECT_EQ(server.hooks, 1) << "the data after the listener's close admitted a session";
    EXPECT_EQ(server.received.find("late"), std::string::npos) << "the data after the listener's close was told";
    EXPECT_EQ(raw->send_stream_data_calls, sends_before) << "a session answered the data after the listener's close";
    EXPECT_EQ(server.session_count(), 0u) << "the closed listener's connections kept their sessions";
    EXPECT_EQ(server.stream_session(5, 4), nullptr) << "data that followed the listener's close was dispatched";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed) << "a connection's close reopened the listener";
}

/**
 * @test A creation hook that ends the transport marks and resets nothing on the connection its close opened
 * @brief Huly QB-1283: the hook's send failed the UDP write; the close's handler connected again;
 *        the admission, no longer finding its session ("the hook removed it"), remembered the stream as ended and the
 *        facade reset it -- both on connection 0, the new connection: its stream of that id was reset, and dropped.
 */
TEST(QuicAdapterConnector, ACreationHookThatEndsTheTransportMarksAndResetsNothingOnTheConnectionItsCloseOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->reset_reports_close = false; // a mark then outlives the reset, as with a backend that reports no close for it
    client.before_hook       = quic_adapter_test::end_the_transport_from(client, *raw);
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the hook's send did not end the transport: the case proves nothing";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the old connection's stream was reset on the new one";
    EXPECT_FALSE(client.__is_ended_stream__(0, 1)) << "the new connection's stream was remembered as ended";
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "more"); // the new connection's stream of the same id
    client.poll();
    EXPECT_NE(client.stream_session(0, 1), nullptr) << "the new connection's stream was dropped";
}

/**
 * @test A stream session opened whose creation hook ends the transport is not refused on the connection its close
 *       opened
 * @brief Huly QB-1283: __open_stream_session__() refused it -- marked and reset -- on connection 0, the new
 *        connection, whose first stream of that id the application opens next.
 */
TEST(QuicAdapterConnector, AStreamSessionOpenedWhoseHookEndsTheTransportIsNotRefusedOnTheConnectionItsCloseOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->reset_reports_close = false;
    client.before_hook       = quic_adapter_test::end_the_transport_from(client, *raw);
    EXPECT_EQ(client.open_bidirectional_stream_session(), nullptr); // the fake opens bidirectional stream 0
    ASSERT_TRUE(client.reconnected) << "the hook's send did not end the transport: the case proves nothing";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the old connection's stream was reset on the new one";
    EXPECT_FALSE(client.__is_ended_stream__(0, 0)) << "the new connection's stream 0 was remembered as ended";
}

/**
 * @test What a taken-out session owed is not given back to the connection a registration's hook opened
 * @brief Huly QB-1283: registerSession() gave back what the session taken out of the stream owed once
 *        the new one was registered -- after its creation hook, which ended the transport and connected again.
 */
TEST(QuicAdapterConnector, WhatATakenOutSessionOwedIsNotGivenBackToTheConnectionARegistrationsHookOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okayab"); // two bytes left in its input: owed
    client.poll();
    const auto held = client.session_handle(0, 1);
    ASSERT_NE(held, nullptr);
    client.unregisterSession(0, 1); // taken out, its input owed
    const auto before  = raw->extended_bytes;
    client.before_hook = quic_adapter_test::end_the_transport_from(client, *raw);
    static_cast<void>(client.register_stream_session(0, 1));
    ASSERT_TRUE(client.reconnected) << "the hook's send did not end the transport: the case proves nothing";
    EXPECT_EQ(raw->extended_bytes, before) << "what the old connection's session owed was given back to the new one";
}

/**
 * @test What a session's end gives back is not given to the connection its on(disconnected) opened
 * @brief Huly QB-1283: the hand-over of a session that ended with output queued disposed of it -- told
 *        on(disconnected), whose step ended the transport and connected again -- and then gave back its input, with
 *        what the read consumed, to connection 0: the new connection.
 */
TEST(QuicAdapterConnector, WhatASessionsEndGivesBackIsNotGivenToTheConnectionItsDisconnectedHandlerOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    auto ending                        = quic_adapter_test::end_the_transport_from(client, *raw);
    quic_adapter_test::quic_frame_hook = [](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) {
        session.publish("xxxx", std::size_t{4}); // output queued
        session.disconnect();                    // then it ends
        return true;
    };
    quic_adapter_test::quic_disconnected_hook = [&ending](quic_adapter_test::ThrowingQuicStreamSession &) {
        if (ending)
            std::exchange(ending, nullptr)();
    };
    const auto before = raw->extended_bytes;
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okayab"); // "okay" read, two bytes left in its input
    client.poll();
    ASSERT_TRUE(client.reconnected) << "its on(disconnected) did not end the transport: the case proves nothing";
    EXPECT_EQ(quic_adapter_test::quic_ended.size(), 1u);
    EXPECT_EQ(raw->extended_bytes, before) << "the old connection's bytes were given back to the new one";
}

/**
 * @test A refused send's settlement resets nothing on the connection its session's on(disconnected) opened
 * @brief Huly QB-1283: refused_send_ends() read the epoch after its end_session(), whose dispose told
 *        on(disconnected): a reconnect there, and the reset and the credit went to the new connection.
 */
TEST(QuicAdapterConnector, ARefusedSendsSettlementResetsNothingOnTheConnectionItsSessionsDisconnectedHandlerOpened) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    auto ending                        = quic_adapter_test::end_the_transport_from(client, *raw);
    quic_adapter_test::quic_frame_hook = [](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) {
        session.publish("xxxx", std::size_t{4}); // it goes on: its hand-over sends -- an ended session's output is dropped
        return true;
    };
    quic_adapter_test::quic_disconnected_hook = [&ending](quic_adapter_test::ThrowingQuicStreamSession &) {
        if (ending)
            std::exchange(ending, nullptr)();
    };
    raw->throw_on_data_send = true; // the hand-over's send is refused: it ends the session, its settlement disposes of it
    const auto before       = raw->extended_bytes;
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okayab"); // "okay" read on the old connection, "ab" held
    EXPECT_THROW(client.poll(), std::runtime_error);
    ASSERT_TRUE(client.reconnected) << "its on(disconnected) did not end the transport: the case proves nothing";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "the old connection's stream was reset on the new one";
    EXPECT_EQ(raw->extended_bytes - before, 4u) << "what the old connection's session held was given back to the new one";
}

/**
 * @test A session that ends under its read with output queued, its connection's sessions cleared, is told its end
 * @brief Huly QB-1283: the branch for a session whose stream is no longer its own required no output
 *        queued; one with output fell to the hand-over, which the registry no longer offered: never disposed of, never
 *        told its end -- and the endpoint was told the data its session ended on.
 */
TEST(QuicAdapterConnector, ASessionThatEndsUnderItsReadWithOutputQueuedItsSessionsClearedIsToldItsEnd) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::quic_frame_hook = [&client](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) {
        session.publish("x", std::size_t{1});
        client.clearSessions();
        session.disconnect();
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.poll();
    EXPECT_EQ(quic_adapter_test::quic_ended.size(), 1u) << "the session was never told its end";
    EXPECT_TRUE(client.received.empty()) << "the endpoint was told the data its session ended on";
    EXPECT_EQ(raw->reset_stream_calls, 0) << "a stream no longer its own was reset";
}

/**
 * @test A facade's work after a drain runs after its settlement, and may send
 * @brief Huly QB-1283: drained() is the facades' own (`final`), and after_dispatch_events() may not
 *        send and runs before the settlement: a derived class had no hook after it. `settled()`.
 */
TEST(QuicAdapterServer, AFacadesWorkAfterADrainRunsAfterItsSettlementAndMaySend) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::SettledQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    server.unregisterSession(5, 0); // nobody holds it: it dies unended, settled after the next drain
    server.settled_calls = 0;
    server.poll();
    EXPECT_GE(server.settled_calls, 1) << "settled() was not called after the drain";
    EXPECT_EQ(server.taken_out_at_settled, 0u) << "settled() ran before the settlement";
    EXPECT_GE(raw->send_datagram_calls, 1);
}

/**
 * @test What a read consumed of a session that ends there is given back after its stream's reset, never before
 * @brief Huly QB-1283: what the session held was once given back after the reset, but what the read
 *        consumed went before it -- and a reset that threw then lost what the session held.
 */
TEST(QuicAdapterServer, WhatAReadConsumedOfASessionThatEndsThereIsGivenBackAfterItsStreamsReset) {
    for (const bool reset_throws : {false, true}) {
        SCOPED_TRACE(reset_throws ? "the reset throws" : "the reset goes through");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                      *raw = nullptr;
        quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        quic_adapter_test::quic_frame_hook = [](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) {
            session.disconnect(); // it ends, nothing queued: the facade resets its stream
            return true;
        };
        raw->throw_on_next_reset = reset_throws;
        const auto before        = raw->call_log.size();
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "okayab"); // "okay" consumed, "ab" held
        if (reset_throws)
            EXPECT_THROW(server.poll(), std::runtime_error);
        else
            server.poll();
        EXPECT_EQ(raw->call_log.substr(before), "rc") << "something was given back before the stream's reset";
        EXPECT_EQ(raw->extended_bytes, 6u) << "what the read consumed and what the session held was not given back once";
    }
}

/**
 * @test What a read consumed of a session whose hand-over resets its stream is given back after that reset
 * @brief Huly QB-1283: a session that ended with output queued has its stream reset by its hand-over;
 *        what the read consumed was given back before.
 */
TEST(QuicAdapterServer, WhatAReadConsumedOfASessionWhoseHandOverResetsItsStreamIsGivenBackAfterThatReset) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::quic_frame_hook = [](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) {
        session.publish("xxxx", std::size_t{4});
        session.disconnect();
        return true;
    };
    const auto before = raw->call_log.size();
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    EXPECT_EQ(raw->reset_stream_calls, 1);
    EXPECT_EQ(raw->call_log.substr(before), "rc") << "what the read consumed was given back before the hand-over's reset";
}

/**
 * @test A backend replaced under a dispatch ends the batch it held, and the registry is cleared
 * @brief Huly QB-1283: a close() then connect() on a fresh backend from a handler
 *        under a dispatch -- the old backend destroyed with its queued close, never told -- left the epoch where it
 *        was: the rest of the old batch went into the registry, and the old connection's sessions named the new one.
 */
TEST(QuicAdapterConnector, ABackendReplacedUnderADispatchEndsTheBatchItHeldAndTheRegistryIsCleared) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    client.reconnect = false;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    FakeQuicBackend *fresh             = nullptr;
    auto             next              = make_fake(fresh);
    bool             once              = true;
    quic_adapter_test::quic_frame_hook = [&](quic_adapter_test::ThrowingQuicStreamSession &, std::string const &) {
        if (std::exchange(once, false)) {
            client.close();
            client.set_backend(std::move(next));
            EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        }
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    quic_adapter_test::queue_stream_data(*raw, 0, 5, "okay"); // the old connection's, after the replacement
    client.poll();
    ASSERT_EQ(fresh->start_client_calls, 1) << "the fresh backend was not started: the case proves nothing";
    EXPECT_EQ(client.stream_session(0, 5), nullptr) << "the old backend's batch was dispatched into the new connection's registry";
    EXPECT_EQ(client.stream_session(0, 1), nullptr) << "the old connection's session names the new connection";
}

/**
 * @test A client connects again from the close handler of a connection its backend closed, without closing first
 * @brief Huly QB-1283: a close the backend reported left the socket bound; the reconnect the book shows
 *        -- connect() from the close's handler -- failed at the bind, after the fresh backend was in.
 */
TEST(QuicAdapterConnector, AClientConnectsAgainFromTheCloseHandlerOfAConnectionItsBackendClosed) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "peer closed", {}});
    client.poll();
    EXPECT_TRUE(client.reconnected) << "the reconnect from the close's handler failed at its bind";
    EXPECT_EQ(raw->start_client_calls, 2);
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connecting);
}

/**
 * @test Data for a session taken out of the registry stops the peer's half before it is given back
 * @brief Huly QB-1283: the stop, then the credit -- held in this order by the
 *        fake's call log (no other case saw a mutant that swapped them).
 */
TEST(QuicAdapterServer, DataForASessionTakenOutStopsThePeersHalfBeforeItIsGivenBack) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_test::ThrowingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.unregisterSession(5, 0); // taken out: its holder keeps it
    const auto before = raw->call_log.size();
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "more");
    server.poll();
    EXPECT_EQ(raw->call_log.substr(before), "sc") << "what came was given back before the peer's half was stopped";
}

/**
 * @test A stream start whose creation hook ends the transport is not told to the endpoint
 * @brief Huly QB-1283: the facade told `on(event::stream_started)` of the old connection's stream once
 *        the hook had ended the transport and the close's handler had connected again -- connection 0 the new one.
 */
TEST(QuicAdapterConnector, AStreamStartWhoseCreationHookEndsTheTransportIsNotToldToTheEndpoint) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.before_hook = quic_adapter_test::end_the_transport_from(client, *raw);
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 0, 1, 0, "", {}}); // the server's stream
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the hook's send did not end the transport: the case proves nothing";
    EXPECT_EQ(client.started, 0) << "the old connection's stream start was told on the new one";
}

/**
 * @test Data whose session's handler ended the transport is not told to the endpoint
 * @brief Huly QB-1283: the handler's send failed the UDP write and the close's handler connected again;
 *        the session went on, its stream cleared with its connection, and the endpoint was told the old connection's
 *        data on the new one.
 */
TEST(QuicAdapterConnector, DataWhoseSessionsHandlerEndedTheTransportIsNotToldToTheEndpoint) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    auto ending                        = quic_adapter_test::end_the_transport_from(client, *raw);
    quic_adapter_test::quic_frame_hook = [&ending](quic_adapter_test::ThrowingQuicStreamSession &, std::string const &) {
        if (ending)
            std::exchange(ending, nullptr)(); // the handler's send ends the transport; the session goes on
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the handler's send did not end the transport: the case proves nothing";
    EXPECT_TRUE(client.received.empty()) << "the old connection's data was told on the new one";
    EXPECT_EQ(raw->reset_stream_calls, 0);
}

// =============================================================================
// QB-1283: WHAT AN ENDED TRANSPORT OR A REPLACED BACKEND LEAVES TOLD, CLEARED OR SENT, A START AFTER A CLOSE
// =============================================================================

namespace quic_adapter_test {

/// A connector whose work after each drain -- `settled()`, declared without `override` -- is counted.
class SettledQuicConnector
    : public qb::io::async::quic::connector<SettledQuicConnector, ThrowingQuicStreamSession>
    , public ThrowingHooks<SettledQuicConnector> {
public:
    using connector::connector;

    int settled_calls = 0;

    void
    settled() {
        ++settled_calls;
    }
    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
    }
};

} // namespace quic_adapter_test

/**
 * @test Data whose hand-over ended the transport is not told to the endpoint
 * @brief Huly QB-1283: the hand-over's send drained a packet the system refused, the transport failed
 *        and the close's handler connected again; the hand-over said the session goes on, and the facade told the
 *        endpoint the old connection's data on the new one.
 */
TEST(QuicAdapterConnector, DataWhoseHandOverEndedTheTransportIsNotToldToTheEndpoint) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::quic_frame_hook = [raw](quic_adapter_test::ThrowingQuicStreamSession &session, std::string const &) {
        raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // the hand-over's send drains it
        session.publish("xxxx", std::size_t{4});
        return true;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the hand-over's send did not end the transport: the case proves nothing";
    EXPECT_TRUE(client.received.empty()) << "the old connection's data was told after its hand-over ended the transport";
}

/**
 * @test A stream close whose handling ended the transport is not told to the endpoint
 * @brief Huly QB-1283: the close of one half stopped a stream remembered as finished; the stop drained
 *        a packet the system refused, the transport failed and the close's handler connected again -- and the facade
 *        told the endpoint the old connection's stream close on the new one.
 */
TEST(QuicAdapterConnector, AStreamCloseWhoseHandlingEndedTheTransportIsNotToldToTheEndpoint) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "end!"); // its protocol ends it: its stream finished, remembered so
    client.poll();
    ASSERT_TRUE(client.__is_ended_stream__(0, 1)) << "the stream was not remembered as finished: the case proves nothing";
    raw->stop_step = [raw] {
        raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // the stop's drain fails the transport
    };
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::stream_closed,
         0,
         1,
         0,
         "the peer stopped our half",
         {},
         qb::io::quic::disconnect_reason::none,
         qb::io::quic::stream_close_reason::stop_sending,
         true});
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the stop did not end the transport: the case proves nothing";
    EXPECT_EQ(client.stream_closes, 0) << "the old connection's stream close was told after its handling ended the transport";
}

/**
 * @test A listener's close alone clears the sessions of every connection
 * @brief Huly QB-1283: a backend that reports the listener's close and none of its connections' (a
 *        failed transport) left their sessions registered unless the facade clears the whole registry at it.
 */
TEST(QuicAdapterServer, AListenersCloseAloneClearsTheSessionsOfEveryConnection) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::ClosingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    ASSERT_EQ(server.session_count(), 1u);
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "listener closed", {}});
    server.poll();
    EXPECT_EQ(server.closes, (std::vector<std::uint64_t>{0}));
    EXPECT_EQ(server.session_count(), 0u) << "the closed listener's connection kept its session";
}

/**
 * @test A server's backend replaced clears the server's sessions
 * @brief Huly QB-1283: the server facade's backend_replaced() had no witness.
 */
TEST(QuicAdapterServer, AServersBackendReplacedClearsItsSessions) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::ClosingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.poll();
    ASSERT_EQ(server.session_count(), 1u);
    FakeQuicBackend *fresh = nullptr;
    server.set_backend(make_fake(fresh));
    EXPECT_EQ(server.session_count(), 0u) << "the old backend's connection kept its session";
}

namespace quic_adapter_handover_test {

/// An endpoint that keeps the connections it is told.
class Recording : public qb::io::async::quic::endpoint {
public:
    using qb::io::async::quic::endpoint::endpoint;
    std::vector<std::uint64_t> connected;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        connected.push_back(ev.connection_id);
    }
};

} // namespace quic_adapter_handover_test

/**
 * @test A backend handed over STARTED to a live server is served by the endpoint as it stands (Huly QB-1284)
 * @brief `set_backend()`'s two shapes on a live endpoint: one handed over started -- its caller started it -- is served
 *        as the endpoint stands, its state and socket kept: what it reports is told. (One handed over not started serves
 *        nobody: QuicEndpointGeneration.ABackendReplacedOnALiveServerTellsNoCloseItsHookIsTheirEnd.)
 */
TEST(QuicAdapterServer, ABackendHandedOverStartedToALiveServerIsServedAsTheEndpointStands) {
    FakeQuicBackend                      *raw = nullptr;
    quic_adapter_handover_test::Recording server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 3, 0, 0, "", {}});
    server.poll();
    ASSERT_EQ(server.connected, (std::vector<std::uint64_t>{3}));
    const auto       state   = server.current_state();
    const auto       port    = server.local_endpoint().port();
    FakeQuicBackend *started = nullptr;
    auto             next    = make_fake(started);
    next->start_server(qb::io::endpoint{"127.0.0.1", 0}, {"h3"}, {}); // started by the caller who hands it over
    started->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 7, 0, 0, "", {}});
    server.set_backend(std::move(next));
    EXPECT_EQ(server.current_state(), state) << "the endpoint no longer stands as it did";
    EXPECT_EQ(server.local_endpoint().port(), port) << "its socket was let go";
    server.poll();
    EXPECT_EQ(server.connected, (std::vector<std::uint64_t>{3, 7})) << "the backend handed over started was not served";
}

/**
 * @test A server whose backend reported its listener's close listens again
 * @brief Huly QB-1283: listen()'s release of what the close left -- its socket still bound -- had no
 *        witness; connect()'s has (AClientConnectsAgainFromTheCloseHandlerOfAConnectionItsBackendClosed).
 */
TEST(QuicAdapterServer, AServerWhoseBackendReportedItsListenersCloseListensAgain) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::ClosingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "listener closed", {}});
    server.poll();
    ASSERT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
    EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "")) << "the socket the close left bound refused the bind";
    EXPECT_EQ(raw->start_server_calls, 2);
}

/**
 * @test A connector's work after a drain runs
 * @brief Huly QB-1283: the connector's settled() call had no witness.
 */
TEST(QuicAdapterConnector, AConnectorsWorkAfterADrainRuns) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::SettledQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.settled_calls = 0;
    client.poll();
    EXPECT_GE(client.settled_calls, 1) << "settled() was not called after the drain";
}

/**
 * @test A server's stream start whose creation hook replaced the backend is not told to the endpoint
 * @brief Huly QB-1283: a server's epoch moves when its backend is replaced -- the server facade's
 *        stream_started guard has a witness.
 */
TEST(QuicAdapterServer, AStreamStartWhoseCreationHookReplacedTheBackendIsNotToldToTheEndpoint) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::ClosingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    FakeQuicBackend *fresh = nullptr;
    auto             next  = make_fake(fresh);
    server.hook_step       = [&server, &next] {
        server.set_backend(std::move(next));
    };
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::stream_started, 5, 0, 0, "", {}}); // the client's stream
    server.poll();
    ASSERT_NE(fresh, nullptr);
    ASSERT_EQ(server.hooks, 1) << "the creation hook did not run: the case proves nothing";
    EXPECT_EQ(server.started, 0) << "the old backend's stream start was told after the hook replaced the backend";
}

/**
 * @test A finish of a session of one's own taken out sends no FIN on a backend its on(eos) put in place
 * @brief Huly QB-1283: a type of one's own carries no "stream gone", and one taken out of the registry
 *        reads as going on: the finish's epoch is all that keeps its FIN from the new backend.
 */
TEST(QuicAdapterServer, AFinishOfAnOwnTypesSessionTakenOutSendsNoFinOnABackendItsEosPutInPlace) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.unregisterSession(5, 0); // taken out: the application holds it
    held->publish("data");
    FakeQuicBackend *fresh          = nullptr;
    auto             next           = make_fake(fresh);
    quic_adapter_test::own_eos_hook = [&server, &next](quic_adapter_test::OwnQuicStreamSession &) {
        if (next)
            server.set_backend(std::move(next));
    };
    static_cast<void>(server.finish_stream_session(*held));
    quic_adapter_test::own_eos_hook = nullptr;
    ASSERT_NE(fresh, nullptr);
    ASSERT_FALSE(next) << "its on(eos) did not replace the backend: the case proves nothing";
    EXPECT_EQ(fresh->fin_calls, 0) << "the old stream's FIN went to the new backend";
    EXPECT_EQ(fresh->send_stream_data_calls, 0);
}

/**
 * @test A hand-over of a session of one's own sends nothing on a backend a handler under its send put in place
 * @brief Huly QB-1283: a chunk the session writes under its first send's ack is handed over after it; a
 *        type of one's own carries no "stream gone": the hand-over's epoch is all that keeps it from the new
 *        backend.
 */
TEST(QuicAdapterServer, AHandOverOfAnOwnTypesSessionSendsNothingOnABackendAHandlerUnderItsSendPutInPlace) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                        *raw = nullptr;
    quic_adapter_test::OwnSessionQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    const auto held = server.session_handle(5, 0);
    ASSERT_NE(held, nullptr);
    server.unregisterSession(5, 0);
    held->publish("one!");
    raw->ack_on_send_stream_data = true; // the send queues its ack: the flush's drain delivers it, under the send
    FakeQuicBackend *fresh       = nullptr;
    auto             next        = make_fake(fresh);
    server.ack_step              = [&](qb::io::async::quic::event::stream_data_acked const &) {
        if (!next)
            return;
        held->publish("two!"); // a second chunk, handed over after this one
        server.set_backend(std::move(next));
    };
    static_cast<void>(server.flush_stream_session(*held));
    ASSERT_NE(fresh, nullptr);
    ASSERT_FALSE(next) << "the ack's handler did not run: the case proves nothing";
    EXPECT_EQ(fresh->send_stream_data_calls, 0) << "the old stream's second chunk went to the new backend";
}

/**
 * @test A connection's close after its listener's is told only for a connection told connected
 * @brief Huly QB-1283: the listener's close dropped a connected that followed it in its batch, and the
 *        close after it was told -- the close of a connection the application never heard of.
 */
TEST(QuicAdapterServer, AConnectionsCloseAfterItsListenersIsToldOnlyForAConnectionToldConnected) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_test::ClosingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "", {}});
    server.poll();
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "listener closed", {}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 7, 0, 0, "", {}}); // dropped after the close
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 7, 0, 0, "never told connected", {}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 5, 0, 0, "connection closed", {}});
    server.poll();
    EXPECT_EQ(server.closes, (std::vector<std::uint64_t>{0, 5})) << "a close was told for a connection never told connected";
}

/**
 * @test A connect() from a close handler while the endpoint's own close() runs is refused
 * @brief Huly QB-1283: the close ended what it started -- end_close() closed the socket the
 *        connect() had bound, no close ever told for it. It returns false; the program connects once close() returned.
 */
TEST(QuicAdapterConnector, AConnectFromACloseHandlerWhileTheEndpointsCloseRunsIsRefused) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->close_like_native = true; // close() queues the connection's close: its drain tells it, and the handler connects
    client.close();
    ASSERT_FALSE(client.reconnect) << "the close's handler was not told: the case proves nothing";
    EXPECT_FALSE(client.reconnected) << "a connect() under the endpoint's own close() was taken";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::closed);
    EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"})) << "the endpoint refused a connect() once close() returned";
}

// =============================================================================
// QB-1283: A START AFTER A CLOSE BEGINS ANOTHER GENERATION
// =============================================================================

namespace quic_adapter_generation_test {

using quic_adapter_test::ThrowingQuicStreamSession;

/// A server that logs every connection event it is told, in order, and runs a test's step once from its data handler
/// and once from the first close's handler armed.
class RestartingQuicServer
    : public qb::io::async::quic::server<RestartingQuicServer, ThrowingQuicStreamSession>
    , public quic_adapter_test::ThrowingHooks<RestartingQuicServer> {
public:
    using server::server;

    std::vector<std::string>                     log;               ///< "connected 5", "closed 5 <its text>", "started again"
    std::vector<qb::io::quic::disconnect_reason> reasons;           ///< each close's reason, in order
    std::vector<std::uint64_t>                   codes;             ///< each close's error code, in order
    std::function<void(RestartingQuicServer &)>  data_step;         ///< run once from the data handler
    std::function<void(RestartingQuicServer &)>  close_step;        ///< run once from the next close's handler
    std::function<void(RestartingQuicServer &)>  settled_step;      ///< run once from the work after a drain (settled())
    int                                          settled_depth = 0; ///< settled() calls on the stack (a drain inside one calls it again)

    /// What a handler rotating its certificate does: listen again. The log says whether it did.
    bool
    listen_again() {
        const bool started = listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "");
        log.push_back(started ? "started again" : "start refused");
        return started;
    }

    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
    }
    void
    on(qb::io::async::quic::event::connected const &ev) {
        log.push_back("connected " + std::to_string(ev.connection_id));
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        data(*this, ev);
        if (data_step)
            std::exchange(data_step, nullptr)(*this);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        log.push_back("closed " + std::to_string(ev.connection_id) + " " + ev.reason_phrase + (settled_depth > 0 ? " (under settled)" : ""));
        reasons.push_back(ev.reason);
        codes.push_back(ev.error_code);
        if (close_step)
            std::exchange(close_step, nullptr)(*this);
    }
    /// The server facade's work after each drain (`settled()`, declared without `override`, as SettledQuicServer's).
    void
    settled() {
        ++settled_depth;
        if (settled_step)
            std::exchange(settled_step, nullptr)(*this);
        --settled_depth;
    }
};

/// A connector that logs what it is told, in order, and runs a test's step once from its data handler.
class RestartingQuicConnector
    : public qb::io::async::quic::connector<RestartingQuicConnector, ThrowingQuicStreamSession>
    , public quic_adapter_test::ThrowingHooks<RestartingQuicConnector> {
public:
    using connector::connector;

    std::vector<std::string>                       log;
    std::function<void(RestartingQuicConnector &)> data_step;  ///< run once from the data handler
    std::function<void(RestartingQuicConnector &)> close_step; ///< run once from the next close's handler

    void
    on(ThrowingQuicStreamSession &session) {
        created(session);
    }
    void
    on(qb::io::async::quic::event::connected const &ev) {
        log.push_back("connected " + std::to_string(ev.connection_id));
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        data(*this, ev);
        log.push_back("data " + std::to_string(ev.id));
        if (data_step)
            std::exchange(data_step, nullptr)(*this);
    }
    void
    on(qb::io::async::quic::event::stream_closed const &ev) {
        log.push_back("stream closed " + std::to_string(ev.id));
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        log.push_back("closed " + std::to_string(ev.connection_id) + " " + ev.reason_phrase);
        if (close_step)
            std::exchange(close_step, nullptr)(*this);
    }
};

inline void
queue_close(FakeQuicBackend &backend, std::uint64_t connection_id, char const *text) {
    backend.queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, connection_id, 0, 0, text, {}});
}

inline void
queue_connected(FakeQuicBackend &backend, std::uint64_t connection_id) {
    backend.queued_events.push_back({qb::io::quic::backend_event::kind::connected, connection_id, 0, 0, "h3", {}});
}

} // namespace quic_adapter_generation_test

/**
 * @test A server that listens again from a handler is told the close of each of its connections after that handler
 * @brief Huly QB-1283: a close() under a dispatch leaves its closes to the dispatch's drain, and a
 *        listen() from the same handler came before them. A backend replaced took them with it (no close told, and what
 *        was built on those connections stayed); one started again told them after the listen(), as the new listener's
 *        -- its own close among them, which closed it, and the next connection dropped. Told inside the listen()
 *        instead (as a first fix did), they ran under the dispatch of one of those connections -- the drain's rule
 *        broken. Each connection told connected is told closed after the handler, with the text its backend gave,
 *        before anything of the new generation; the listener's own close is superseded by the start, and a connection
 *        never told connected has none told.
 */
TEST(QuicAdapterServer, AServerThatListensAgainFromAHandlerIsToldTheCloseOfEachConnectionAfterIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_generation_test::queue_connected(*raw, 6);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.data_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close(); // under the dispatch: its closes wait for the drain -- queued below as the native close() reports them
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        quic_adapter_generation_test::queue_close(*raw, 7, "never told connected");
        quic_adapter_generation_test::queue_close(*raw, 6, "six ended");
        static_cast<void>(s.listen_again());
        quic_adapter_generation_test::queue_connected(*raw, 5); // the new generation's first connection takes an old id
    };
    server.poll();
    EXPECT_EQ(
        server.log,
        (std::vector<std::string>{"connected 5", "connected 6", "started again", "closed 5 five ended", "closed 6 six ended", "connected 5"}));
    EXPECT_EQ(server.session_count(), 0u) << "the old connection's session went into the new generation's registry";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::connected) << "an old close closed the new listener";
}

/**
 * @test A listen() from a close handler while the endpoint's own close() runs is refused
 * @brief Huly QB-1283: connect()'s half of the refusal had its witnesses, listen()'s
 *        none. A server whose handler, told its listener closed under its own close(), listens again -- a certificate
 *        rotation written in the close's handler -- is refused, nothing bound; it listens once close() returned.
 */
TEST(QuicAdapterServer, AListenFromACloseHandlerWhileTheEndpointsCloseRunsIsRefused) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->close_like_native = true; // close() queues the listener's close: its drain tells it, and the handler listens
    server.close_step      = [](quic_adapter_generation_test::RestartingQuicServer &s) {
        static_cast<void>(s.listen_again());
    };
    const auto epoch = server.transport_epoch();
    server.close();
    ASSERT_FALSE(server.close_step) << "the close's handler was not told: the case proves nothing";
    ASSERT_FALSE(server.log.empty());
    EXPECT_EQ(server.log.back(), "start refused") << "a listen() under the endpoint's own close() was taken";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
    // Refused before it touches anything: no generation begun, no backend started again.
    EXPECT_EQ(server.transport_epoch(), epoch) << "the refused listen() began another generation under the close";
    EXPECT_EQ(raw->start_server_calls, 1) << "the refused listen() started the backend";
    EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "")) << "the endpoint refused a listen() once close() returned";
}

/**
 * @test A server that listens again from its listener's close is told the close of each connection that close ended
 * @brief Huly QB-1283: the listen() from the handler of the listener's close began another generation
 *        under the batch that carried each connection's close after the listener's, and the drain stopped there -- the
 *        native backend's, replaced, dropped them. The start takes them from the rest of the batch: told after it, with
 *        their own text.
 */
TEST(QuicAdapterServer, AServerThatListensAgainFromItsListenersCloseIsToldTheCloseOfEachConnection) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_generation_test::queue_connected(*raw, 6);
    server.poll();
    quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
    quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
    quic_adapter_generation_test::queue_close(*raw, 6, "six ended");
    server.close_step = [](quic_adapter_generation_test::RestartingQuicServer &s) {
        static_cast<void>(s.listen_again());
    };
    server.poll();
    EXPECT_EQ(server.log,
              (std::vector<std::string>{
                  "connected 5", "connected 6", "closed 0 listener closed", "started again", "closed 5 five ended", "closed 6 six ended"
              }));
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::listening);
}

/**
 * @test A server whose backend reported no close of a connection is told one when it listens again
 * @brief Huly QB-1283: every connection told connected is told closed. A backend whose listener's close
 *        came without its connections' left them untold, and the next generation gave their ids again. The start makes
 *        one -- the listener's close's reason and code, no text -- and, no drain on the stack, tells it
 *        once it started: a start from its handler says false -- the endpoint listens.
 */
TEST(QuicAdapterServer, AServerWhoseBackendReportedNoCloseOfAConnectionIsToldOneWhenItListensAgain) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    server.poll();
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         0,
         0,
         7,
         "listener closed",
         {},
         qb::io::quic::disconnect_reason::application_close});
    server.poll();
    ASSERT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
    server.close_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.log.push_back("backend starts " + std::to_string(raw->start_server_calls));
        static_cast<void>(s.listen_again());
    };
    EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    EXPECT_EQ(server.log,
              (std::vector<std::string>{"connected 5", "closed 0 listener closed", "closed 5 ", "backend starts 2", "start refused"}));
    ASSERT_EQ(server.reasons.size(), 2u);
    EXPECT_EQ(server.reasons[1], qb::io::quic::disconnect_reason::application_close) << "the made close's reason is not the listener's";
    EXPECT_EQ(server.codes[1], 7u) << "the made close's code is not the listener's";
    EXPECT_EQ(raw->start_server_calls, 2);
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::listening);
}

/**
 * @test A client that connects again from a handler after its own close is told nothing of the connection it closed
 * @brief Huly QB-1283: its close() under a dispatch left the connection's close to the drain, and the
 *        connect() from the same handler came before it. A backend started again told it after the connect(), as the
 *        new connection's -- which closed it -- and the new connection's events were dropped; told inside the connect()
 *        (as a first fix did), qbm-http's HTTP/3 client read its own connection's close as its redial's failure.
 *        The start supersedes the endpoint's own close, drops what else was held of the old connection, and clears the
 *        sessions it left.
 */
TEST(QuicAdapterConnector, AClientThatConnectsAgainAfterItsOwnCloseIsToldNothingOfTheConnectionItClosed) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.data_step = [raw](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.close(); // under the dispatch: its close waits for the drain -- queued below as the native close() reports it
        quic_adapter_generation_test::queue_close(*raw, 0, "own close");
        raw->queued_events.push_back(
            {qb::io::quic::backend_event::kind::stream_closed,
             0,
             1,
             0,
             "its stream",
             {},
             qb::io::quic::disconnect_reason::none,
             qb::io::quic::stream_close_reason::reset});
        c.log.push_back(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}) ? "connected again" : "connect refused");
        quic_adapter_generation_test::queue_connected(*raw, 0);
    };
    client.poll();
    EXPECT_EQ(client.log, (std::vector<std::string>{"data 1", "connected again", "connected 0"}));
    EXPECT_EQ(client.session_count(), 0u) << "the closed connection's session went into the new connection's registry";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connected);
}

/**
 * @test A client's close from a handler ends what its batch still carries
 * @brief Huly QB-1283: a server's own close ended its batch, a client's did not -- the
 *        rest of the batch, the closed connection's data, was told after close() returned, and admitted a session into
 *        the registry of an endpoint that had closed.
 */
TEST(QuicAdapterConnector, AClientsCloseFromAHandlerEndsWhatItsBatchStillCarries) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->close_like_native = true; // close() queues the connection's close: the drain tells it
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "aaaa");
    quic_adapter_test::queue_stream_data(*raw, 0, 5, "bbbb");
    client.data_step = [](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.close();
    };
    client.poll();
    EXPECT_EQ(client.log, (std::vector<std::string>{"data 1", "closed 0 "}));
    EXPECT_EQ(client.hooks, 1) << "the data after the endpoint's own close admitted a session";
    EXPECT_EQ(client.received, "aaaa");
    EXPECT_EQ(client.session_count(), 0u);
}

/**
 * @test A failure after the backend took a DATAGRAM is not the send's refusal
 * @brief Huly QB-1283: the send's own packet drain ran after the backend took the DATAGRAM; what it
 *        threw left the send, which a layer reads as the backend's refusal -- a DATAGRAM that left read as refused.
 *        Held, as a stream chunk's: it goes on from the layer's own scope.
 */
TEST(QuicAdapterEndpoint, AFailureAfterTheBackendTookADatagramIsNotTheSendsRefusal) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->throw_on_next_packet_drain = true; // the send's own drain, once the backend took the DATAGRAM
    {
        qb::io::async::quic::endpoint::call_scope layer{endpoint}; // a layer with work of its own after the send
        EXPECT_NO_THROW(endpoint.send_datagram(std::string_view{"taken"})) << "a DATAGRAM the backend took read as refused";
        EXPECT_THROW(layer.finish(), std::runtime_error) << "what failed after the backend took it was lost";
    }
    EXPECT_EQ(raw->send_datagram_calls, 1);
}

/**
 * @test A backend's own timeout failure leaves the drains after it to run
 * @brief Huly QB-1283: what the backend's on_timeout() threw -- an allocation building its probe --
 *        left on(timer) at once: what the backend held was not drained, and the timer was not armed again -- nothing
 *        was written until a datagram came. Held: the drains run, then it goes on from the call.
 */
TEST(QuicAdapterEndpoint, ABackendsTimeoutFailureLeavesTheDrainsAfterItToRun) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->throw_on_timeout = true;
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    qb::io::async::event::timer fired{qb::io::async::listener::current.loop()};
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { endpoint.on(fired); }), "timeout boom") << "the call did not hear it";
    EXPECT_EQ(raw->timeout_calls, 1);
    EXPECT_EQ(endpoint.data_dispatches, 1u) << "what the backend held was not drained after its timeout's failure";
}

/**
 * @test A backend's own datagram failure leaves the drains after the read to run
 * @brief Huly QB-1283: what the backend's on_udp_datagram() threw -- an allocation building the packet
 *        it answers with -- left on(io) at once: what the backend held was not drained, the timer not armed again.
 *        Held: the read stops there, the drains run, then it goes on from the call.
 */
TEST(QuicAdapterEndpoint, ABackendsDatagramFailureLeavesTheDrainsAfterTheReadToRun) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init(AF_INET));
    qb::io::endpoint to;
    to.as_in("127.0.0.1", endpoint.local_endpoint().port());
    const char datagram[] = "a datagram";
    ASSERT_GT(peer.write(datagram, sizeof datagram, to), 0);
    raw->datagram_step = [raw] { // what the backend held when its own answer failed: queued, then the failure
        raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
        throw std::runtime_error("datagram boom");
    };
    qb::io::async::event::io ready{qb::io::async::listener::current.loop()};
    ready._revents = EV_READ;
    std::string thrown; // read until the datagram is there: a read before it finds nothing and drains nothing
    const auto  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (raw->udp_datagrams == 0 && std::chrono::steady_clock::now() < deadline) {
        thrown = quic_adapter_held_test::what_throws([&] { endpoint.on(ready); });
        if (raw->udp_datagrams == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(raw->udp_datagrams, 1) << "the endpoint read no datagram: the case proves nothing";
    EXPECT_EQ(thrown, "datagram boom") << "the call did not hear it";
    EXPECT_EQ(endpoint.data_dispatches, 1u) << "what the backend held was not drained after its datagram's failure";
}

/**
 * @test A drain whose backend a handler took away still reaps
 * @brief Huly QB-1283: the reap ran only while a backend was there -- a handler that took it away under
 *        the drain (`set_backend(nullptr)`; a start that threw drops an endpoint's own) left what the batch closed
 *        unreaped: qbm-http's HTTP/3 server reaps its connections there.
 */
TEST(QuicAdapterEndpoint, ADrainWhoseBackendAHandlerTookAwayStillReaps) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_held_test::HeldEndpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    endpoint.on_data = [](quic_adapter_held_test::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
        ep.set_backend(nullptr); // the fake goes with it
    };
    const auto reaps = endpoint.reaps;
    endpoint.poll();
    EXPECT_EQ(endpoint.data_dispatches, 1u);
    EXPECT_EQ(endpoint.reaps, reaps + 1) << "the drain whose backend a handler took away reaped nothing";
}

// =============================================================================
// QB-1283: THE START'S OUTCOME, THE REPLACEMENT AFTER A CLOSE, THE DRAIN'S HOOKS
// =============================================================================

/**
 * @test A start whose told close's handler throws starts, and the exception goes on after it
 * @brief Huly QB-1283: listen() opened no scope before its restart, so the scope of the top-level tell
 *        was the outermost one and its finish() threw in the middle of the start -- the socket not bound, the backend
 *        not started, the endpoint left closed (under a dispatch the same exception was held and the start went on).
 *        The start's own scope comes first: it starts, then the exception goes on.
 */
TEST(QuicAdapterServer, AStartWhoseToldClosesHandlerThrowsStartsAndTheExceptionGoesOnAfterIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    server.poll();
    quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
    server.poll();
    ASSERT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
    server.close_step = [](quic_adapter_generation_test::RestartingQuicServer &) {
        throw std::runtime_error("close handler boom");
    };
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<void>(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "")); }),
              "close handler boom")
        << "what the handler threw was lost";
    EXPECT_EQ(raw->start_server_calls, 2) << "the start was cut short by what a handler it told threw";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::listening);
    EXPECT_EQ(server.log.back(), "closed 5 ");
}

/**
 * @test A client whose start after its own close does not start is told its own close
 * @brief Huly QB-1283: a start supersedes the endpoint's own close -- told after it, it would read as
 *        the start's own failure. One that returned false or threw started nothing: the close was dropped all the same,
 *        and the application never heard its connection's end. It is told, after the start, by the drain under it.
 */
TEST(QuicAdapterConnector, AClientWhoseStartAfterItsOwnCloseDoesNotStartIsToldItsOwnClose) {
    for (const bool throws : {false, true}) {
        SCOPED_TRACE(throws ? "the backend's start throws" : "the address resolves to nothing: connect() says false");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
        client.data_step = [raw, throws](quic_adapter_generation_test::RestartingQuicConnector &c) {
            c.close(); // under the dispatch: its close waits for the drain -- queued below as the native close() reports it
            quic_adapter_generation_test::queue_close(*raw, 0, "own close");
            raw->throw_on_start = throws;
            try {
                c.log.push_back(c.connect(qb::io::uri{throws ? "quic://127.0.0.1:4433" : "quic://:4433"}) ? "connected again"
                                                                                                          : "connect said false");
            } catch (std::runtime_error const &) {
                c.log.push_back("connect threw");
            }
        };
        client.poll();
        EXPECT_EQ(client.log, (std::vector<std::string>{"data 1", throws ? "connect threw" : "connect said false", "closed 0 own close"}));
        EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::closed);
    }
}

/**
 * @test A server whose start after its close throws is told its listener's close
 * @brief Huly QB-1283: the server's side of the same -- its listener's close, superseded by a start
 *        that threw, was never told: the application heard nothing of its server going down.
 */
TEST(QuicAdapterServer, AServerWhoseStartAfterItsCloseThrowsIsToldItsListenersClose) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.data_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        raw->throw_on_start = true;
        try {
            static_cast<void>(s.listen_again());
        } catch (std::runtime_error const &) {
            s.log.push_back("listen threw");
        }
    };
    server.poll();
    EXPECT_EQ(server.log, (std::vector<std::string>{"connected 5", "listen threw", "closed 0 listener closed", "closed 5 five ended"}));
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
}

/**
 * @test A server that replaces its backend after its close is told the close of each connection
 * @brief Huly QB-1283: the documented remedy -- close() the endpoint, then set_backend() -- did not
 *        hold under a dispatch: close() left its closes in the backend, and set_backend() from the same handler
 *        destroyed them; qbm-http's HTTP/3 server kept the old connections under ids the next backend gives again. A
 *        replacement after a close takes them out as a start does: each connection's close is told, the listener's own
 *        goes with it.
 */
TEST(QuicAdapterServer, AServerThatReplacesItsBackendAfterItsCloseIsToldTheCloseOfEachConnection) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_generation_test::queue_connected(*raw, 6);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    FakeQuicBackend *next = nullptr;
    server.data_step      = [raw, &next](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        quic_adapter_generation_test::queue_close(*raw, 6, "six ended");
        s.set_backend(make_fake(next)); // the old backend, and what it held, goes
        static_cast<void>(s.listen_again());
    };
    server.poll();
    ASSERT_NE(next, nullptr);
    EXPECT_EQ(server.log,
              (std::vector<std::string>{"connected 5", "connected 6", "started again", "closed 5 five ended", "closed 6 six ended"}));
    EXPECT_EQ(next->start_server_calls, 1);
    EXPECT_EQ(server.session_count(), 0u);
}

/**
 * @test A server that listens again from its work after a drain is told the closes after that work
 * @brief Huly QB-1283: "the top level" was read as "no batch being told" -- false during the drain's
 *        reap and its work after it (settled()): a start from there told the closes it kept inline, under the handler
 *        that started again, and ran the reap and settled() again inside it. The drain passes again after that work.
 */
TEST(QuicAdapterServer, AServerThatListensAgainFromItsWorkAfterADrainIsToldTheClosesAfterThatWork) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_generation_test::queue_connected(*raw, 6);
    server.poll();
    server.settled_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        quic_adapter_generation_test::queue_close(*raw, 6, "six ended");
        static_cast<void>(s.listen_again());
    };
    server.poll();
    EXPECT_EQ(server.log,
              (std::vector<std::string>{"connected 5", "connected 6", "started again", "closed 5 five ended", "closed 6 six ended"}))
        << "a close was told under the work after the drain that started again";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::listening);
}

/**
 * @test A close the backend reported twice is told once, and the closes a start takes out are told as they came
 * @brief Huly QB-1283: the take-out's two rules had no witness -- a connection's close found both in
 *        the rest of the drain's batch and in what the backend still holds is told once (the first; the take-out
 *        reserves one slot per connection), and the batch's rest, older, is told before what the backend still holds.
 */
TEST(QuicAdapterServer, ACloseTakenOutTwiceIsToldOnceAndTheClosesTakenOutAreToldAsTheyCame) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_generation_test::queue_connected(*raw, 6);
    server.poll();
    quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
    quic_adapter_generation_test::queue_close(*raw, 6, "six from the batch");
    server.close_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        quic_adapter_generation_test::queue_close(*raw, 5, "five held"); // what the backend still holds: after the batch's rest
        quic_adapter_generation_test::queue_close(*raw, 6, "six held");  // reported a second time
        static_cast<void>(s.listen_again());
    };
    server.poll();
    EXPECT_EQ(server.log,
              (std::vector<std::string>{
                  "connected 5", "connected 6", "closed 0 listener closed", "started again", "closed 6 six from the batch", "closed 5 five held"
              }));
}

/**
 * @test A close sends the CONNECTION_CLOSE it left behind the write budget
 * @brief Huly QB-1283: close() wrote what its first write could take and
 *        closed the socket with the rest -- its CONNECTION_CLOSE behind the budget (or an EAGAIN) dropped: the peer
 *        learnt of the end only by its idle timeout, and a server's close, which writes one to every connection,
 *        dropped all that its first write did not take. The end of the close writes it once more.
 */
TEST(QuicAdapterConnector, ACloseSendsTheConnectionCloseItLeftBehindTheWriteBudget) {
    quic_adapter_test::reset_quic_witnesses();
    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init(AF_INET));
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.set_nonblocking(true), 0);
    const auto                                            uri = "quic://127.0.0.1:" + std::to_string(peer.local_endpoint().port());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                  settings = client.settings();
    settings.udp_tx_batch_size                                     = 1; // one datagram a write: the close's waits behind the first
    client.set_settings(settings);
    ASSERT_TRUE(client.connect(qb::io::uri{uri}));
    qb::io::quic::packet first;
    first.remote = raw->last_remote;
    first.local  = raw->last_local;
    first.payload.assign(16, std::byte{'d'});
    raw->queued_packets.push_back(std::move(first));
    raw->close_like_native = true; // close() queues its CONNECTION_CLOSE ('c') after it
    client.close();
    std::vector<char> received;
    const auto        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (received.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        std::array<char, 64> buffer{};
        qb::io::endpoint     from;
        if (peer.read(buffer.data(), buffer.size(), from) > 0)
            received.push_back(buffer[0]);
        else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(received, (std::vector<char>{'d', 'c'})) << "the CONNECTION_CLOSE the close left unsent was dropped";
}

/**
 * @test A reconnect from the handler of a close the backend reported sends what that close left unsent
 * @brief Huly QB-1283: a close the backend reported leaves its socket to the next start, with what the
 *        write budget held back -- the start's release cleared it unsent. It writes it once more first.
 */
TEST(QuicAdapterConnector, AReconnectFromAReportedClosesHandlerSendsWhatThatCloseLeftUnsent) {
    quic_adapter_test::reset_quic_witnesses();
    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init(AF_INET));
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.set_nonblocking(true), 0);
    FakeQuicBackend                             *raw = nullptr;
    quic_adapter_test::ReconnectingQuicConnector client{make_fake(raw)}; // its close's handler connects again
    auto                                         settings = client.settings();
    settings.udp_tx_batch_size                            = 1;
    client.set_settings(settings);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(peer.local_endpoint().port())}));
    const auto closing_port = client.local_endpoint().port(); // the socket the close leaves bound
    for (const char byte : {'d', 'c'}) {                      // a packet, then the CONNECTION_CLOSE the budget holds back
        qb::io::quic::packet packet;
        packet.remote = raw->last_remote;
        packet.local  = raw->last_local;
        packet.payload.assign(16, static_cast<std::byte>(byte));
        raw->queued_packets.push_back(std::move(packet));
    }
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         0,
         0,
         0,
         "closed by the peer",
         {},
         qb::io::quic::disconnect_reason::application_close});
    client.poll();
    ASSERT_TRUE(client.reconnected) << "the close's handler did not connect again: the case proves nothing";
    std::vector<char>          received;
    std::vector<std::uint16_t> from_ports;
    const auto                 deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (received.size() < 2 && std::chrono::steady_clock::now() < deadline) {
        std::array<char, 64> buffer{};
        qb::io::endpoint     from;
        if (peer.read(buffer.data(), buffer.size(), from) > 0) {
            received.push_back(buffer[0]);
            from_ports.push_back(from.port());
        } else
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // From the close's own socket, before the release closes it: kept queued, the next connection's first flush sent it
    // from its own socket -- the peer's connection never heard of that address (Huly QB-1283).
    EXPECT_EQ(from_ports, (std::vector<std::uint16_t>{closing_port, closing_port}))
        << "what the close left unsent went out from the next connection's socket";
    EXPECT_EQ(received, (std::vector<char>{'d', 'c'})) << "what the reported close left unsent was cleared by the reconnect";
}

/**
 * @test A connector that listened, then connects, is told the old connections' closes before its new connection's
 *       failure
 * @brief Huly QB-1283: fail_transport() told its close at once, and the closes the start kept of the
 *        generation before waited for the drain: the new connection's close came first.
 */
TEST(QuicAdapterConnector, AConnectorThatListenedIsToldTheOldClosesBeforeItsNewConnectionsFailure) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    client.data_step = [raw](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.close();
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        raw->fail_next_start_flush = true; // the connect's first flush: a datagram the system refuses
        static_cast<void>(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        c.log.push_back("connect returned");
    };
    client.poll();
    ASSERT_EQ(client.log.size(), 5u);
    EXPECT_EQ(client.log[2], "connect returned") << "a close was told under the handler that connected";
    EXPECT_EQ(client.log[3], "closed 5 five ended") << "the new connection's close was told before the old ones";
    EXPECT_EQ(client.log[4].rfind("closed 0 ", 0), 0u) << client.log[4];
}

// =============================================================================
// QB-1283: A START THAT STARTS AFTER ONE THAT DID NOT, A FAILED TRANSPORT BEHIND KEPT CLOSES, THE CATCH
// PATH, THE FINAL WRITE, A DRAIN UNDER A DRAIN'S HOOK
// =============================================================================

/**
 * @test A client whose failed start is followed by one that starts is told nothing of its old connection
 * @brief Huly QB-1283: a start that did not start queued the endpoint's own close to tell, and a start
 *        that then started from the same handler -- a fallback address -- left it queued: the old connection's close
 *        was told on the new one, which the facade then cleared. A backend start that returns supersedes it.
 */
TEST(QuicAdapterConnector, AClientWhoseFailedStartIsFollowedByOneThatStartsIsToldNothingOfItsOldConnection) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.data_step = [raw](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "own close");
        c.log.push_back(c.connect(qb::io::uri{"quic://:4433"}) ? "primary connected" : "primary said false");
        c.log.push_back(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}) ? "fallback connected" : "fallback said false");
    };
    client.poll();
    EXPECT_EQ(client.log, (std::vector<std::string>{"data 1", "primary said false", "fallback connected"}))
        << "the old connection's close was told on the connection the fallback started";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connecting);
}

/**
 * @test A server whose failed start is followed by one that starts is told its connections' closes, not its listener's
 * @brief Huly QB-1283: the server's side -- `if (!listen(a)) listen(b)`: the listener's close of the old
 *        generation, queued by the first, was told after the second had started.
 */
TEST(QuicAdapterServer, AServerWhoseFailedStartIsFollowedByOneThatStartsIsToldItsConnectionsClosesOnly) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.data_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        raw->throw_on_start = true;
        try {
            static_cast<void>(s.listen_again());
        } catch (std::runtime_error const &) {
            s.log.push_back("listen threw");
        }
        static_cast<void>(s.listen_again());
    };
    server.poll();
    EXPECT_EQ(server.log, (std::vector<std::string>{"connected 5", "listen threw", "started again", "closed 5 five ended"}));
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::listening);
}

/**
 * @test A start from the handler of a kept close is not told the close of the attempt before it
 * @brief Huly QB-1283: a connector that listened, then connected, and whose first flush failed: the kept
 *        closes were told inside fail_transport(), nested, then the attempt's own close -- after a start a kept close's
 *        handler had made, on the connection that start opened. The failure's close now follows the kept ones, as the
 *        endpoint's own: the start from their handler supersedes it.
 */
TEST(QuicAdapterConnector, AStartFromAKeptClosesHandlerIsNotToldTheCloseOfTheAttemptBeforeIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    client.data_step = [raw](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.close();
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        raw->fail_next_start_flush = true; // the connect's first flush: a datagram the system refuses
        static_cast<void>(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    };
    client.close_step = [](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.log.push_back(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}) ? "connected again" : "connect said false");
    };
    client.poll();
    EXPECT_EQ(client.log, (std::vector<std::string>{"connected 5", "data 0", "closed 5 five ended", "connected again"}))
        << "the failed attempt's close was told after the start that followed it";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connecting);
}

/**
 * @test A start that fails from the handler of a close told after other events of its batch is told that close once
 * @brief Huly QB-1283: a start after a close takes from the REST of the batch its drain is telling the closes it keeps
 *        -- the events after the one whose handler started again (`_batch_at`). Read from the batch's first event, the
 *        close being told was taken again as the endpoint's own, and a start that did not start told it a second time.
 *        A client's batch: a stream's data, then its connection's close, whose handler connects to no host.
 */
TEST(QuicAdapterConnector, AStartThatFailsUnderACloseToldAfterOtherEventsOfItsBatchIsToldThatCloseOnce) {
    namespace h          = quic_adapter_held_test;
    FakeQuicBackend *raw = nullptr;
    h::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    bool started      = true;
    endpoint.on_close = [&started](h::HeldEndpoint &ep) {
        if (ep.closes == 1)
            started = ep.connect(qb::io::uri{"quic:///missing-host"});
    };
    raw->queued_events.push_back(h::data_event(0, 0, 'a'));
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         0,
         0,
         0,
         "the peer closed",
         {},
         qb::io::quic::disconnect_reason::application_close});
    endpoint.poll();
    EXPECT_EQ(endpoint.data_dispatches, 1u);
    EXPECT_FALSE(started) << "the connect to no host started: the case proves nothing";
    EXPECT_EQ(endpoint.closes, 1) << "the close under which the start failed was told again";
    endpoint.poll();
    EXPECT_EQ(endpoint.closes, 1) << "a later drain told it again";
}

/**
 * @test A start whose backend throws, and a told close's handler too, lets the start's own exception go on
 * @brief Huly QB-1283: without the start's own scope first, the scope of the tell after a start that
 *        threw was the outermost one; inside the catch handler `std::uncaught_exceptions()` is 0, and its finish()
 *        threw the handler's exception in place of the start's -- one exception goes on: the call's own.
 */
TEST(QuicAdapterServer, AStartWhoseBackendThrowsAndAToldClosesHandlerTooLetsTheStartsOwnExceptionGoOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    server.poll();
    quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
    server.poll();
    ASSERT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
    server.close_step = [](quic_adapter_generation_test::RestartingQuicServer &) {
        throw std::runtime_error("close handler boom");
    };
    raw->throw_on_start = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<void>(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "")); }),
              "start boom")
        << "a handler's exception went on in place of the start's";
    EXPECT_EQ(server.log.back(), "closed 5 ") << "the made close was not told";
}

/**
 * @test A connect whose backend throws, and a told close's handler too, lets the connect's own exception go on
 * @brief Huly QB-1283: the same of connect() -- a connector that listened, then connects.
 */
TEST(QuicAdapterConnector, AConnectWhoseBackendThrowsAndAToldClosesHandlerTooLetsTheConnectsOwnExceptionGoOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    client.poll();
    quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
    client.poll();
    ASSERT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::closed);
    client.close_step = [](quic_adapter_generation_test::RestartingQuicConnector &) {
        throw std::runtime_error("close handler boom");
    };
    raw->throw_on_start = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<void>(client.connect(qb::io::uri{"quic://127.0.0.1:4433"})); }),
              "start boom")
        << "a handler's exception went on in place of the connect's";
}

/**
 * @test A server's close writes the CONNECTION_CLOSE of every peer past one that refused its own
 * @brief Huly QB-1283: the close's last write stopped at the first error of any kind -- one peer's
 *        refusal (EHOSTUNREACH, a firewall's EPERM, EMSGSIZE) dropped the CONNECTION_CLOSE of every peer after it,
 *        where the server's own flush drops that one datagram and goes on.
 */
TEST(QuicAdapterServer, AServersCloseWritesTheConnectionCloseOfEveryPeerPastOneThatRefusedItsOwn) {
    quic_adapter_test::reset_quic_witnesses();
    std::array<qb::io::udp::socket, 2> peers;
    for (auto &peer : peers) {
        ASSERT_TRUE(peer.init(AF_INET));
        ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.set_nonblocking(true), 0);
    }
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    auto                                               settings = server.settings();
    settings.udp_tx_batch_size                                  = 1; // the close's own flush writes one: the rest is the last write's
    server.set_settings(settings);
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    const auto to = [](qb::io::udp::socket const &peer) {
        qb::io::endpoint at;
        at.as_in("127.0.0.1", peer.local_endpoint().port());
        return at;
    };
    const auto packet = [&](qb::io::udp::socket const &peer, std::size_t size, char byte) {
        qb::io::quic::packet pkt;
        pkt.remote = to(peer);
        pkt.payload.assign(size, static_cast<std::byte>(byte));
        return pkt;
    };
    raw->queued_packets.push_back(packet(peers[0], 16, 'a'));
    raw->queued_packets.push_back(packet(peers[0], qb::io::udp::socket::MaxDatagramSize + 8192, 'z')); // refused
    raw->queued_packets.push_back(packet(peers[1], 16, 'b'));
    server.close();
    std::array<int, 2> received{};
    const auto         deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while ((received[0] == 0 || received[1] == 0) && std::chrono::steady_clock::now() < deadline) {
        bool any = false;
        for (std::size_t i = 0; i < peers.size(); ++i) {
            std::array<char, 64> buffer{};
            qb::io::endpoint     from;
            if (peers[i].read(buffer.data(), buffer.size(), from) > 0) {
                ++received[i];
                any = true;
            }
        }
        if (!any)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(received[0], 1);
    EXPECT_EQ(received[1], 1) << "the second peer's datagram was dropped behind the first peer's refused one";
}

/**
 * @test A drain from a drain's work after it does not tell the kept closes under that work
 * @brief Huly QB-1283: the drain's re-entry guard read only "a batch is being told": a call that
 *        drains, made from the reap or settled() after a start there, ran a whole drain inside it, and told the kept
 *        closes under the hook. While closes wait, such a drain is the outer drain's, which passes again after its
 *        hooks.
 */
TEST(QuicAdapterServer, ADrainFromADrainsWorkAfterItDoesNotTellTheKeptClosesUnderThatWork) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    server.poll();
    server.settled_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        static_cast<void>(s.listen_again());
        s.poll(); // a call that drains, from the work after a drain
    };
    server.poll();
    EXPECT_EQ(server.log, (std::vector<std::string>{"connected 5", "started again", "closed 5 five ended"}))
        << "a close was told under the work after the drain";
}

// =============================================================================
// QB-1283: A DATAGRAM PAST IPV4'S LARGEST, THE ORDER ACROSS GENERATIONS, A DRAIN BEGUN UNDER A DRAIN'S HOOK,
// A RECONNECT FROM A TOLD FAILURE, A PACKET DRAIN THAT THROWS, A CLOSE AFTER A START THAT DID NOT START, A FAILED READ
// =============================================================================

namespace quic_adapter_read_test {

/// Whether this host carries IPv6 on its loopback.
inline bool
ipv6_loopback() {
    qb::io::udp::socket probe;
    return probe.init(AF_INET6) && probe.bind(qb::io::uri{"udp://[::1]:0"}) == 0;
}

/// The endpoint as the loop sees it: its readable event, for a facade whose own `on()` overloads hide the endpoint's.
inline void
readable(qb::io::async::quic::endpoint &endpoint) {
    qb::io::async::event::io ready{qb::io::async::listener::current.loop()};
    ready._revents = EV_READ;
    endpoint.on(ready);
}

#ifndef _WIN32
/// The descriptor of the UDP socket bound to `port` -- the endpoint's own, which a test reaches no other way.
inline int
descriptor_bound_to(std::uint16_t port) {
    for (int fd = 3; fd < 4096; ++fd) {
        int       type = 0;
        socklen_t size = sizeof type;
        if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) != 0 || type != SOCK_DGRAM)
            continue;
        sockaddr_storage local{};
        socklen_t        length = sizeof local;
        if (::getsockname(fd, reinterpret_cast<sockaddr *>(&local), &length) != 0)
            continue;
        const auto bound = local.ss_family == AF_INET    ? ntohs(reinterpret_cast<sockaddr_in const &>(local).sin_port)
                           : local.ss_family == AF_INET6 ? ntohs(reinterpret_cast<sockaddr_in6 const &>(local).sin6_port)
                                                         : 0;
        if (bound == port)
            return fd;
    }
    return -1;
}

/// Its reads made to fail: /dev/null in the socket's place -- recvfrom() then answers ENOTSOCK, a hard error.
inline bool
fail_reads_of(int fd) {
    const int null = ::open("/dev/null", O_RDONLY);
    if (null < 0)
        return false;
    const bool replaced = ::dup2(null, fd) == fd;
    ::close(null);
    return replaced;
}
#endif

} // namespace quic_adapter_read_test

/**
 * @test A datagram larger than IPv4 carries reaches the backend whole
 * @brief Huly QB-1283: the endpoint read into IPv4's largest UDP payload, 65507 bytes. An IPv6 datagram
 *        carries up to 65527 -- a QUIC packet that large is legal --: Linux and macOS truncated it, and Windows refused
 *        it (WSAEMSGSIZE), on which a client failed its transport -- anyone could end its connection with one datagram.
 *        The read takes the largest UDP payload.
 */
TEST(QuicAdapterConnector, ADatagramLargerThanIPv4CarriesReachesTheBackendWhole) {
    if (!quic_adapter_read_test::ipv6_loopback())
        GTEST_SKIP() << "IPv6 loopback (::1) is not available on this host";
    quic_adapter_test::reset_quic_witnesses();
    const std::vector<char> large(65520, 'q');
    qb::io::udp::socket     peer;
    ASSERT_TRUE(peer.init(AF_INET6));
    ASSERT_EQ(peer.set_buffer_size(std::size_t{1} << 17), 0); // macOS sends nothing past its send buffer (9216 bytes by default)
    { // The host first: a plain socket of default buffers, as the endpoint's, gets the datagram whole --
      // else this host cannot carry it and the case proves nothing here; past this, the endpoint must read it.
        qb::io::udp::socket probe;
        ASSERT_TRUE(probe.init(AF_INET6));
        ASSERT_EQ(probe.bind(qb::io::uri{"udp://[::1]:0"}), 0);
        ASSERT_EQ(probe.set_nonblocking(true), 0);
        qb::io::endpoint at;
        at.as_in("::1", probe.local_endpoint().port());
        if (peer.write(large.data(), large.size(), at) != static_cast<int>(large.size()))
            GTEST_SKIP() << "this host sends no 65520-byte UDP datagram over its IPv6 loopback (error " << qb::io::socket::get_last_errno()
                         << ")";
        std::vector<char> got(65536);
        qb::io::endpoint  from;
        int               read     = -1;
        const auto        deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while ((read = probe.read(got.data(), got.size(), from)) <= 0 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (read != static_cast<int>(large.size()))
            GTEST_SKIP() << "this host delivers no 65520-byte UDP datagram whole to a socket of default buffers (read " << read << ")";
    }
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://[::1]:4433"}));
    qb::io::endpoint to;
    to.as_in("::1", client.local_endpoint().port());
    ASSERT_EQ(peer.write(large.data(), large.size(), to), static_cast<int>(large.size()));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (raw->udp_datagrams == 0 && client.log.empty() && std::chrono::steady_clock::now() < deadline) {
        quic_adapter_read_test::readable(client);
        if (raw->udp_datagrams == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(client.log, std::vector<std::string>{}) << "the client failed its transport on one datagram";
    ASSERT_EQ(raw->udp_datagrams, 1) << "the endpoint read no datagram, which a plain socket of this host got whole";
    EXPECT_EQ(raw->last_udp_datagram_bytes, large.size()) << "the datagram was truncated";
    EXPECT_TRUE(client.is_open());
}

/**
 * @test The endpoint's own close a start keeps is told after the closes an older generation left untold
 * @brief Huly QB-1283: a server's start from a handler kept the closes of its old connections, and the
 *        handler of the first one closed the endpoint again and listened, a start that threw: its take-out put the
 *        listener's close of the generation between them before the old connections' -- at the place the telling had
 *        reached, not after what waited. Each take-out's closes follow what an older one left untold.
 */
TEST(QuicAdapterServer, TheEndpointsOwnCloseAStartKeepsIsToldAfterTheClosesAnOlderGenerationLeftUntold) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    quic_adapter_generation_test::queue_connected(*raw, 6);
    quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
    server.data_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
        quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
        quic_adapter_generation_test::queue_close(*raw, 6, "six ended");
        static_cast<void>(s.listen_again());
    };
    server.close_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) { // the first old close's handler
        s.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "B");
        raw->throw_on_start = true;
        try {
            static_cast<void>(s.listen_again());
        } catch (std::runtime_error const &) {
            s.log.push_back("listen threw");
        }
    };
    server.poll();
    EXPECT_EQ(server.log,
              (std::vector<std::string>{
                  "connected 5", "connected 6", "started again", "closed 5 five ended", "listen threw", "closed 6 six ended", "closed 0 B"
              }))
        << "a younger generation's close was told before an older one's";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::closed);
}

/**
 * @test A drain begun under a drain's work after it does not tell the kept closes under that work
 * @brief Huly QB-1283: a drain was once checked at its beginning only. A drain run from settled()
 *        with nothing waiting, whose handler then closed and listened again, told the closes that start kept in its
 *        own next pass -- under the work after the outer drain. It stops where closes wait and leaves them to that
 *        drain.
 */
TEST(QuicAdapterServer, ADrainBegunUnderADrainsWorkAfterItDoesNotTellTheKeptClosesUnderThatWork) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    server.poll();
    server.settled_step = [raw](quic_adapter_generation_test::RestartingQuicServer &s) {
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "okay");
        s.data_step = [raw](quic_adapter_generation_test::RestartingQuicServer &d) {
            d.close();
            quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
            quic_adapter_generation_test::queue_close(*raw, 5, "five ended");
            static_cast<void>(d.listen_again());
        };
        s.poll(); // a call that drains, from the work after a drain, nothing waiting when it begins
    };
    server.poll();
    EXPECT_EQ(server.log, (std::vector<std::string>{"connected 5", "started again", "closed 5 five ended"}))
        << "a close was told under the work after the drain";
    EXPECT_EQ(server.current_state(), qb::io::async::quic::endpoint::state::listening);
}

/**
 * @test A reconnect from the close of a start's failed transport is taken while closes of the generation before wait
 * @brief Huly QB-1283: a connector that listened, then connected at the top level, whose first flush
 *        failed: its failure's close, queued behind the kept closes, was told by the start with starts refused -- the
 *        book's reconnect from that close's handler said false, where the same failure with nothing waiting reconnects.
 *        A start's own telling refuses nothing: only the endpoint's own close() does.
 */
TEST(QuicAdapterConnector, AReconnectFromTheCloseOfAStartsFailedTransportIsTakenWhileClosesWait) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_generation_test::queue_connected(*raw, 5);
    client.poll();
    quic_adapter_generation_test::queue_close(*raw, 0, "listener closed");
    client.poll();
    ASSERT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::closed);
    client.close_step = [](quic_adapter_generation_test::RestartingQuicConnector &c) { // the kept close's: the next is the failure's
        c.close_step = [](quic_adapter_generation_test::RestartingQuicConnector &f) {
            f.log.push_back(f.connect(qb::io::uri{"quic://127.0.0.1:4433"}) ? "connected again" : "connect said false");
        };
    };
    raw->fail_next_start_flush = true; // the connect's first flush: a datagram the system refuses
    EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(
        client.log,
        (std::vector<std::string>{"connected 5", "closed 0 listener closed", "closed 5 ", "closed 0 QUIC UDP write failed", "connected again"}))
        << "the reconnect from the failure's close was refused";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connecting);
}

/**
 * @test A packet drain that throws arms the timer all the same
 * @brief Huly QB-1283: what a packet drain throws -- an allocation building a packet -- left it before
 *        it armed the timer. A start whose first flush threw had started -- connecting, its socket bound -- and never
 *        sent its Initial: no handshake timeout came, and a connect() again said false; a connection whose timeout's
 *        flush threw waited for a datagram -- no idle timeout. Its guard arms the timer on every way out.
 */
TEST(QuicAdapterConnector, APacketDrainThatThrowsArmsTheTimerAllTheSame) {
    for (const bool at_the_start : {true, false}) {
        SCOPED_TRACE(at_the_start ? "the start's first flush throws" : "a timeout's flush throws");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        if (at_the_start) {
            raw->next_timeout_at            = std::chrono::steady_clock::now(); // a timer armed from now on is due at once
            raw->throw_on_next_packet_drain = true;
            EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<void>(client.connect(qb::io::uri{"quic://127.0.0.1:4433"})); }),
                      "packet drain boom");
            EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connecting) << "the start had started";
        } else {
            ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            raw->next_timeout_at = std::chrono::steady_clock::now();
            client.poll();                          // its drain arms the timer: due at once
            raw->throw_on_next_packet_drain = true; // the flush of the timeout that comes
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
        while (std::chrono::steady_clock::now() < until)
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        EXPECT_GE(raw->timeout_calls, at_the_start ? 1 : 2) << "no timer was armed after the packet drain threw";
    }
}

/**
 * @test A start whose first flush throws is told nothing of the connection before it
 * @brief Huly QB-1283: the endpoint's own close of the connection before, kept by a
 *        start from a handler, was told when the start threw after its backend had started -- on an endpoint
 *        connecting. The backend's start returning supersedes it, whatever comes after.
 */
TEST(QuicAdapterConnector, AStartWhoseFirstFlushThrowsIsToldNothingOfTheConnectionBeforeIt) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    client.data_step = [raw](quic_adapter_generation_test::RestartingQuicConnector &c) {
        c.close();
        quic_adapter_generation_test::queue_close(*raw, 0, "own close");
        raw->throw_on_next_packet_drain = true; // the connect's first flush
        try {
            static_cast<void>(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            c.log.push_back("connect returned");
        } catch (std::runtime_error const &) {
            c.log.push_back("connect threw");
        }
    };
    client.poll();
    EXPECT_EQ(client.log, (std::vector<std::string>{"data 1", "connect threw"}))
        << "the connection before's close was told on the connection the start had started";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::connecting);
}

/**
 * @test A close after a start that did not start reports no close of a connection that never was
 * @brief Huly QB-1283: close() closed the backend whatever it was -- after a start that did not start, a
 *        fresh native backend, which queues its close event for a connection it never had: the program heard its
 *        connection end twice. close() closes only a backend a start returned on.
 */
TEST(QuicAdapterConnector, ACloseAfterAStartThatDidNotStartReportsNoCloseOfAConnectionThatNeverWas) {
    for (const bool under_a_dispatch : {false, true}) {
        SCOPED_TRACE(under_a_dispatch ? "close(); connect() from a handler" : "close(); connect() at the top level");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        raw->close_like_native = true; // its close() queues a CONNECTION_CLOSE and its close event, every time
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        const auto close_then_start = [](quic_adapter_generation_test::RestartingQuicConnector &c) {
            c.close(0, "first");
            c.log.push_back(c.connect(qb::io::uri{"quic://:4433"}) ? "connected" : "said false"); // the address resolves to nothing
        };
        if (under_a_dispatch) {
            quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
            client.data_step = close_then_start;
            client.poll();
        } else {
            close_then_start(client);
        }
        client.close(0, "later"); // the program's own, later
        EXPECT_EQ(std::count(client.log.begin(), client.log.end(), std::string{"closed 0 first"}), 1);
        EXPECT_EQ(std::count(client.log.begin(), client.log.end(), std::string{"closed 0 later"}), 0)
            << "a close of a backend no start returned on was told";
        EXPECT_EQ(raw->close_calls, 1) << "a backend no start returned on was closed";
    }
}

#ifndef _WIN32
/**
 * @test A client's failed read fails its transport once what came before it is told, also when its packet drain throws
 * @brief Huly QB-1283: a client's hard read error failed its transport at once -- the
 *        events the backend held of what was read before it were dropped behind the close; deferred past the drains,
 *        it was lost when the packet drain threw: the transport never failed. The packet drain's failure is
 *        held, and the read error fails the transport after the event drain. Its socket descriptor is made to fail its
 *        read (ENOTSOCK).
 */
TEST(QuicAdapterConnector, AClientsFailedReadFailsItsTransportOnceWhatCameBeforeItIsToldAlsoWhenItsPacketDrainThrows) {
    for (const bool drain_throws : {false, true}) {
        SCOPED_TRACE(drain_throws ? "its packet drain throws" : "its drains run");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        const int fd = quic_adapter_read_test::descriptor_bound_to(client.local_endpoint().port());
        ASSERT_GE(fd, 0) << "the endpoint's socket was not found";
        quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay"); // what the backend holds of a read before the failed one
        raw->throw_on_next_packet_drain = drain_throws;
        ASSERT_TRUE(quic_adapter_read_test::fail_reads_of(fd));
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { quic_adapter_read_test::readable(client); }),
                  drain_throws ? "packet drain boom" : "");
        EXPECT_EQ(client.log, (std::vector<std::string>{"data 1", "closed 0 QUIC UDP read failed"}));
        EXPECT_FALSE(client.is_open());
    }
}
#endif

// =============================================================================
// QB-1283: A CALL WHOSE PACKET DRAIN THROWS, A CONNECTION CLOSED ON A BACKEND NO START RETURNED ON
// =============================================================================

/**
 * @test A call whose packet drain throws still tells the events it produced
 * @brief Huly QB-1283: a call that ends with the two drains unwound from the packet drain past the event
 *        drain. A close() -- whose watchers stop after it -- left its closes in the backend for good: the next start
 *        superseded the client's own, the destructor told the rest inside its own end; a timeout's drain left what the
 *        backend held for a later call. The packet drain's failure is held: the events are told, then it goes on.
 */
TEST(QuicAdapterConnector, ACallWhosePacketDrainThrowsStillTellsTheEventsItProduced) {
    for (const bool closing : {true, false}) {
        SCOPED_TRACE(closing ? "close()" : "on(timer)");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        raw->close_like_native = true; // its close() queues a CONNECTION_CLOSE and its close event
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        raw->throw_on_next_packet_drain = true;
        std::string thrown;
        if (closing) {
            thrown = quic_adapter_held_test::what_throws([&] { client.close(0, "bye"); });
        } else {
            quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
            qb::io::async::event::timer fired{qb::io::async::listener::current.loop()};
            thrown = quic_adapter_held_test::what_throws([&] { static_cast<qb::io::async::quic::endpoint &>(client).on(fired); });
        }
        EXPECT_EQ(thrown, "packet drain boom") << "the packet drain's failure did not go on";
        EXPECT_EQ(client.log, (std::vector<std::string>{closing ? "closed 0 bye" : "data 1"})) << "what the call produced was not told";
    }
}

/**
 * @test A connection closed on a backend no start returned on closes nothing
 * @brief Huly QB-1283: close() closed the backend only once a start returned on it, but
 *        close_connection() asked any backend -- the native one maps a client's to its close(), which reported the
 *        close of a connection that never was: on an endpoint never started, or after a start that did not start.
 */
TEST(QuicAdapterConnector, AConnectionClosedOnABackendNoStartReturnedOnClosesNothing) {
    for (const bool after_a_start_that_did_not_start : {false, true}) {
        SCOPED_TRACE(after_a_start_that_did_not_start ? "after a start that did not start" : "never started");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        if (after_a_start_that_did_not_start) {
            ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            client.close();
            ASSERT_FALSE(client.connect(qb::io::uri{"quic://:4433"})); // the address resolves to nothing
        }
        client.close_connection(0, 7, "x");
        EXPECT_EQ(raw->close_connection_calls, 0) << "a backend no start returned on was asked to close a connection";
        EXPECT_EQ(client.log, std::vector<std::string>{});
    }
}

// =============================================================================
// QB-1283: WHAT A CLOSE LEFT IN THE BACKEND, WHAT THE BACKEND STILL WANTS TO WRITE, AN OPERATION BEFORE ANY
// START =============================================================================

/**
 * @test A close writes what a failed packet drain or a throwing backend close left in the backend
 * @brief Huly QB-1283: a close() whose packet drain threw told its closes but left the backend's
 *        CONNECTION_CLOSE inside it -- the socket closed under it, the peer learnt of the end at its idle timeout; a
 *        backend close() that threw part-way -- a server's loop over its connections -- unwound past the drains of what
 *        it had queued. Its failure is held, and a failed packet drain is drained once more before the socket closes.
 */
TEST(QuicAdapterConnector, ACloseWritesWhatAFailedPacketDrainOrAThrowingBackendCloseLeftInTheBackend) {
    for (const bool backend_close_throws : {false, true}) {
        SCOPED_TRACE(backend_close_throws ? "the backend's close() throws once it queued its close" : "the close's packet drain throws");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        raw->close_like_native = true; // its close() queues a CONNECTION_CLOSE and its close event
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        if (backend_close_throws)
            raw->throw_after_close = true;
        else
            raw->throw_on_next_packet_drain = true;
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { client.close(0, "bye"); }),
                  backend_close_throws ? "backend close boom" : "packet drain boom");
        EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 bye"})) << "the close it queued was not told";
        EXPECT_TRUE(raw->queued_packets.empty()) << "its CONNECTION_CLOSE stayed in the backend";
        EXPECT_FALSE(client.is_open());
    }
}

/**
 * @test What the backend still wants to write after a failed drain leaves at the next writable event, once a streak
 * @brief Huly QB-1283: the guard asked for a writable event for the endpoint's own queue only -- what
 *        the backend still held, the likelier place of a failure in the native drain, waited for a read or its timer (a
 *        first flight waited a PTO). Asking at every failure would spin under one that lasts: the first failure of a
 *        streak asks, a failure that follows it takes the writable event back and leaves the retry to the timer -- at
 *        the streak's backoff: a few retries in the window, never one at every writable event.
 */
TEST(QuicAdapterConnector, WhatTheBackendStillWantsToWriteAfterAFailedDrainLeavesAtTheNextWritableEventOnceAStreak) {
    for (const bool lasting : {false, true}) {
        SCOPED_TRACE(lasting ? "the failure lasts" : "the failure passes");
        quic_adapter_test::reset_quic_witnesses();
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
        ASSERT_EQ(peer.set_nonblocking(true), 0);
        qb::io::endpoint to;
        to.as_in("127.0.0.1", peer.local_endpoint().port());
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        for (const char c : {'a', 'b'}) {
            qb::io::quic::packet pkt;
            pkt.remote = to;
            pkt.payload.assign(16, static_cast<std::byte>(c));
            raw->queued_packets.push_back(std::move(pkt)); // the backend wants to write (wants_write())
        }
        raw->packet_drain_throws = lasting ? 1000 : 1;
        const int before         = raw->drain_packets_calls;
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<qb::io::async::quic::endpoint &>(client).poll(); }),
                  "packet drain boom");
        int        received = 0;
        const auto until    = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        while (std::chrono::steady_clock::now() < until) {
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT); // no call of the endpoint: its loop alone
            std::array<char, 64> buffer{};
            qb::io::endpoint     from;
            while (peer.read(buffer.data(), buffer.size(), from) > 0)
                ++received;
        }
        if (lasting) {
            EXPECT_EQ(received, 0);
            // the call's drain, the writable event's, then the timer's at 1, 2, 4, 8, 16 ms...: a spin is thousands
            EXPECT_LE(raw->drain_packets_calls - before, 10) << "a failure that lasts was retried at every writable event";
        } else {
            EXPECT_EQ(received, 2) << "what the backend wanted to write waited for a later call";
        }
    }
}

/**
 * @test An operation on an endpoint no start returned on acts on nothing
 * @brief Huly QB-1283: a send, a DATAGRAM, a credit, a reset, a stop or a connection's close before any
 *        start -- or after a start that did not start -- reached a backend that had no connection: the native one,
 *        made for it unconfigured, refused every DATAGRAM as the connection's close, queued a stream's close for a
 *        reset or a stop, and a client's connection close told the close of a connection that never was. Each acts on
 *        nothing, as on an endpoint with no backend; opening a stream there throws.
 */
TEST(QuicAdapterConnector, AnOperationOnAnEndpointNoStartReturnedOnActsOnNothing) {
    for (const bool after_a_start_that_did_not_start : {false, true}) {
        SCOPED_TRACE(after_a_start_that_did_not_start ? "after a start that did not start" : "never started");
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        raw->close_like_native = true; // a client's connection close queues that connection's close, as natively
        if (after_a_start_that_did_not_start) {
            ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            client.close();
            ASSERT_FALSE(client.connect(qb::io::uri{"quic://:4433"})); // the address resolves to nothing
            client.log.clear();
        }
        auto      &ep    = static_cast<qb::io::async::quic::endpoint &>(client);
        const auto state = ep.current_state();
        const auto calls = std::array<int, 6>{raw->send_stream_data_calls, raw->send_datagram_calls, raw->extend_stream_credit_calls,
                                              raw->reset_stream_calls,     raw->stop_stream_calls,   raw->close_connection_calls};
        ep.send_stream_data(0, 4, std::string_view{"data"}, false);
        ep.send_datagram(std::string_view{"datagram"});
        ep.extend_stream_credit(0, 4, 64);
        ep.reset_stream(0, 4, 1);
        ep.stop_stream(0, 4, 1);
        ep.close_connection(0, 7, "x");
        EXPECT_THROW(static_cast<void>(ep.open_bidirectional_stream()), std::runtime_error);
        EXPECT_EQ((std::array<int, 6>{
                      raw->send_stream_data_calls, raw->send_datagram_calls, raw->extend_stream_credit_calls, raw->reset_stream_calls,
                      raw->stop_stream_calls, raw->close_connection_calls
                  }),
                  calls)
            << "a backend no start returned on was asked to act on a connection";
        EXPECT_EQ(raw->open_bidi_calls, 0);
        EXPECT_EQ(client.log, std::vector<std::string>{}) << "a close of a connection that never was was told";
        EXPECT_EQ(ep.current_state(), state);
    }
}

// =============================================================================
// QB-1283: A CLOSE TOLD ONCE THROUGH ITS RETRY, A FAILURE STREAK -- ITS END, A NEW GENERATION, A CREDIT
// =============================================================================

/**
 * @test A close whose packet drain failed tells its close once, whatever its retry meets
 * @brief Huly QB-1283: close()'s retry of a failed packet drain flushed what the backend still held --
 *        after the event drain had told the close --, and a write the system refused failed the transport: the client's
 *        close was told a second time. The retry takes the packets unflushed; the close's last write drops what the
 *        socket refuses.
 */
TEST(QuicAdapterConnector, ACloseWhosePacketDrainFailedTellsItsCloseOnceWhateverItsRetryMeets) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    raw->close_like_native = true; // its close() queues a CONNECTION_CLOSE and its close event
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // a datagram the system refuses
    raw->throw_on_next_packet_drain = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { client.close(0, "bye"); }), "packet drain boom");
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 bye"})) << "the close was told again";
    EXPECT_TRUE(raw->queued_packets.empty()) << "what the backend still held was left in it";
    EXPECT_FALSE(client.is_open());
}

namespace quic_adapter_streak_test {

/// A peer socket that counts the datagrams it gets, and the packets a fake backend holds for it.
struct Peer {
    qb::io::udp::socket socket;
    qb::io::endpoint    at;

    bool
    open() {
        if (!socket.init(AF_INET) || socket.bind_v4(0, "127.0.0.1") != 0 || socket.set_nonblocking(true) != 0)
            return false;
        at.as_in("127.0.0.1", socket.local_endpoint().port());
        return true;
    }
    /// The address a connector reaches this peer at: what its fake backend's packets are written to.
    [[nodiscard]] qb::io::uri
    uri() const {
        return qb::io::uri{"quic://127.0.0.1:" + std::to_string(at.port())};
    }
    void
    queue(FakeQuicBackend &backend, int count) const {
        for (int i = 0; i < count; ++i) {
            qb::io::quic::packet pkt;
            pkt.remote = at;
            pkt.payload.assign(16, static_cast<std::byte>('a' + i));
            backend.queued_packets.push_back(std::move(pkt));
        }
    }
    /// What arrives while the loop alone runs, for `window`.
    int
    received_under_the_loop(std::chrono::milliseconds window) {
        int        received = 0;
        const auto until    = std::chrono::steady_clock::now() + window;
        while (std::chrono::steady_clock::now() < until) {
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
            std::array<char, 64> buffer{};
            qb::io::endpoint     from;
            while (socket.read(buffer.data(), buffer.size(), from) > 0)
                ++received;
        }
        return received;
    }
};

} // namespace quic_adapter_streak_test

/**
 * @test A failure after a recovered one is a first again
 * @brief Huly QB-1283: a drain that completes ends the failure streak -- nothing witnessed it: a second
 *        failure, after the first recovered at the writable event, read as one that follows a failure and left what the
 *        backend wanted to write to the timer.
 */
TEST(QuicAdapterConnector, AFailureAfterARecoveredOneIsAFirstAgain) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_streak_test::Peer peer;
    ASSERT_TRUE(peer.open());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    for (const int round : {1, 2}) {
        SCOPED_TRACE(round == 1 ? "the first failure" : "a failure after the first recovered");
        peer.queue(*raw, 2);
        raw->throw_on_next_packet_drain = true;
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
        EXPECT_EQ(peer.received_under_the_loop(std::chrono::milliseconds(50)), 2) << "it waited for a later call";
    }
}

/**
 * @test A new generation's first failure is a first
 * @brief Huly QB-1283: a close whose drain failed left the failure streak on, and the next start's first
 *        flush that failed read as a failure following a failure: what the backend wanted to write -- its Initial --
 *        was left to the timer. A replaced backend or a new generation ends the streak.
 */
TEST(QuicAdapterConnector, ANewGenerationsFirstFailureIsAFirst) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_streak_test::Peer peer;
    ASSERT_TRUE(peer.open());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    // A long streak first: carried over, the new generation's first failure would wait its backoff -- a second -- for
    // its timer (a streak of two left it 2 ms behind, inside the window, and a carried-over streak went unseen).
    auto &ep                 = static_cast<qb::io::async::quic::endpoint &>(client);
    raw->packet_drain_throws = 12 + 3; // twelve calls, then the close's drain, its retry, the next start's first flush
    for (int call = 0; call < 12; ++call)
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { client.close(); }), "packet drain boom");
    peer.queue(*raw, 2);
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { static_cast<void>(client.connect(qb::io::uri{"quic://127.0.0.1:4433"})); }),
              "packet drain boom");
    EXPECT_EQ(peer.received_under_the_loop(std::chrono::milliseconds(50)), 2) << "the new generation's first failure read as a repeat";
}

/**
 * @test A credit under a lasting failure is retried by the timer, never at every writable event
 * @brief Huly QB-1283: a credit the packet drain owed re-armed the writable event at every failure -- a
 *        failure that lasts spun the loop, two exceptions and two log lines a pass. The credit follows the streak: the
 *        first failure asks for the writable event, a failure that follows it takes it back.
 */
TEST(QuicAdapterConnector, ACreditUnderALastingFailureIsRetriedByTheTimerNeverAtEveryWritableEvent) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->packet_drain_throws = 1000;
    const int before         = raw->drain_packets_calls;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.extend_stream_credit(0, 4, 64); }), "packet drain boom");
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (std::chrono::steady_clock::now() < until)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    // The call's two drains, then the timer's -- two a firing, at 1, 4, 16, 64 ms...: a spin is thousands.
    const int under_the_failure = raw->drain_packets_calls - before;
    EXPECT_LE(under_the_failure, 16) << "a lasting failure was retried at every writable event";
    EXPECT_GE(under_the_failure, 4) << "the timer never tried a lasting failure again: the backend has no deadline";
    raw->packet_drain_throws = 0; // the failure passes
    const int  failing       = raw->drain_packets_calls;
    const auto carried       = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (raw->drain_packets_calls == failing && std::chrono::steady_clock::now() < carried)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    EXPECT_EQ(raw->drain_packets_calls, failing + 1) << "once the failure passed, nothing carried the credit";
    const auto quiet = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
    while (std::chrono::steady_clock::now() < quiet)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    EXPECT_EQ(raw->drain_packets_calls, failing + 1) << "the credit was carried, and tried again";
}

namespace quic_adapter_drain_streak_test {

// The packet drains that failed since one last completed, and the credit a drain owes, read from the test's side:
// private members of the endpoint (`_packet_drain_failures`, `_credit_packets_pending`), reached through
// qb_test_private_member.h's doors. No shipped file names this.
struct drain_failures_member {
    using type = std::uint32_t qb::io::async::quic::endpoint::*;
};
struct credit_owed_member {
    using type = bool qb::io::async::quic::endpoint::*;
};

} // namespace quic_adapter_drain_streak_test

template struct qb::io::test::private_member_door<quic_adapter_drain_streak_test::drain_failures_member,
                                                  &qb::io::async::quic::endpoint::_packet_drain_failures>;
template struct qb::io::test::private_member_door<quic_adapter_drain_streak_test::credit_owed_member,
                                                  &qb::io::async::quic::endpoint::_credit_packets_pending>;

namespace quic_adapter_drain_streak_test {

/// The packet drains that failed since one last completed: the streak a failed drain's retry reads.
[[nodiscard]] std::uint32_t
drain_failures(qb::io::async::quic::endpoint &ep) {
    return ep.*qb::io::test::private_member<drain_failures_member>::pointer;
}

/// Whether a credit waits for a packet drain to carry it.
[[nodiscard]] bool
credit_owed(qb::io::async::quic::endpoint &ep) {
    return ep.*qb::io::test::private_member<credit_owed_member>::pointer;
}

} // namespace quic_adapter_drain_streak_test

/**
 * @test A packet drain that fails is counted, and a drain that reaches one of its ends ends the count
 * @brief Huly QB-1284: the packet drain tells a drain an exception left from one that completed by a mark each of its
 *        returns sets. The drains that failed since one last completed are what its retry reads -- the first failure
 *        of a streak asks for the writable event, one that follows it leaves the retry to the timer, at a backoff the
 *        count lengthens --: read after each call, a failure counts on, and a drain that ends -- its timer armed, or
 *        on the socket its own flush closed -- ends the count. A drain that failed owing no credit owes none after it.
 */
TEST(QuicAdapterConnector, APacketDrainThatFailsIsCountedAndADrainThatReachesAnEndEndsTheCount) {
    namespace s = quic_adapter_drain_streak_test;
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    ASSERT_EQ(s::drain_failures(ep), 0u) << "the start's drain completed, and was counted as a failure";
    raw->packet_drain_throws = 2;
    for (const std::uint32_t failures : {1u, 2u}) {
        ASSERT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
        ASSERT_EQ(s::drain_failures(ep), failures) << "a drain that failed was not counted";
        EXPECT_FALSE(s::credit_owed(ep)) << "a drain that failed owing no credit left one owed";
    }
    ep.poll(); // its drain ends with its timer armed
    ASSERT_EQ(s::drain_failures(ep), 0u) << "a drain that completed left the count on";
    raw->throw_on_next_packet_drain = true;
    ASSERT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
    ASSERT_EQ(s::drain_failures(ep), 1u) << "a failure after a drain that completed was not a first";
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // its flush fails the transport
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "");
    EXPECT_FALSE(client.is_open()) << "the flush did not fail the transport";
    EXPECT_EQ(s::drain_failures(ep), 0u) << "a drain that ended on the socket its flush closed left the count on";
}

/**
 * @test A packet drain whose flush failed the transport ends there when a handler under the flush left the endpoint
 *       no backend
 * @brief Huly QB-1283: a client's flush that fails its transport outside every call tells that close under the flush.
 *        A handler of it that connects again, the start throwing, leaves an endpoint that makes its own backend with
 *        none: the drain that flushed reads no backend after its flush -- no statistics, no deadline. The start that
 *        throws is the native backend's, refusing an empty list of protocols.
 */
TEST(QuicAdapterConnector, APacketDrainWhoseFlushFailedEndsWhereAHandlerUnderItLeftTheEndpointNoBackend) {
    using door = qb::io::async::quic::endpoint_test_peer<quic_adapter_drain_guard_test::door_key>;
    if (!qb::io::quic::available())
        GTEST_SKIP() << "an endpoint makes no backend of its own in a build without the native one";
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // its flush fails the transport
    std::string start_threw;
    client.close_step = [&start_threw](quic_adapter_generation_test::RestartingQuicConnector &c) {
        start_threw = quic_adapter_held_test::what_throws(
            [&c] { static_cast<void>(c.connect(qb::io::uri{"quic://127.0.0.1:4433"}, std::vector<std::string>{})); });
    };
    door::a_classes_own_packet_drain_on_a_backend_the_endpoint_made(client); // the double is replaced under it
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 QUIC UDP write failed"})) << "the close was not told under the flush";
    EXPECT_EQ(start_threw, "QUIC requires at least one ALPN protocol") << "the handler's connect did not throw from its start";
    EXPECT_FALSE(door::holds_a_backend(client)) << "the start that threw left the backend the endpoint made";
    EXPECT_FALSE(client.is_open());
}

/**
 * @test A packet drain made while another exception unwinds completes
 * @brief Huly QB-1284: a drain fails when an exception leaves it, never because one is in flight around it. A send made
 *        by a destructor during an unwinding drains the backend: that drain completes. Read as failed, it counted a
 *        failure that never happened, and the next one was read as a failure that follows another: no writable event
 *        asked for it, its retry left to the timer.
 */
TEST(QuicAdapterConnector, APacketDrainMadeWhileAnotherExceptionUnwindsCompletes) {
    namespace s = quic_adapter_drain_streak_test;
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    ASSERT_EQ(s::drain_failures(ep), 0u) << "the start's drain completed, and was counted as a failure";
    struct sends_at_its_end {
        qb::io::async::quic::endpoint &owner;
        ~sends_at_its_end() {
            // Under the unwinding below: an exception is in flight, and none leaves the send's drain.
            owner.send_stream_data(0, 4, std::string_view{"last"});
        }
    };
    const int sends = raw->send_stream_data_calls;
    EXPECT_THROW(([&] {
                     sends_at_its_end const sender{ep};
                     throw std::runtime_error("unwinding");
                 }()),
                 std::runtime_error);
    EXPECT_EQ(raw->send_stream_data_calls, sends + 1) << "the send never reached the backend";
    EXPECT_EQ(s::drain_failures(ep), 0u) << "a drain made while another exception unwound was counted as a failure";
    raw->throw_on_next_packet_drain = true;
    ASSERT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
    EXPECT_EQ(s::drain_failures(ep), 1u) << "the next failure was read as one that follows another";
}

// =============================================================================
// Huly QB-1283: a told client's leftovers, a lasting failure's retry, the close's backend, a connection's
// close that threw, a closed client's timer
// =============================================================================

namespace quic_adapter_leftovers_test {

/// Runs the loop alone for `window`.
inline void
run_for(std::chrono::milliseconds window) {
    const auto until = std::chrono::steady_clock::now() + window;
    while (std::chrono::steady_clock::now() < until)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
}

/// A packet for the backend's peer, of `bytes`.
inline qb::io::quic::packet
packet_of(FakeQuicBackend const &backend, std::size_t bytes) {
    qb::io::quic::packet pkt;
    pkt.remote = backend.last_remote;
    pkt.local  = backend.last_local;
    pkt.payload.assign(bytes, std::byte{'k'});
    return pkt;
}

} // namespace quic_adapter_leftovers_test

/**
 * @test A client's close told under close() is not told again by the credit drain that follows it
 * @brief Huly QB-1283: a first fix closed close()'s retry only. Under close(), the event drain told the
 *        backend's close, then its credit drain flushed what the backend held: a datagram the system refused failed the
 *        transport -- a second close. A told client's refusal is dropped as the close's last write drops it: a datagram
 *        refused for its size alone, and its CONNECTION_CLOSE still leaves.
 */
TEST(QuicAdapterConnector, ACloseToldUnderCloseIsNotToldAgainByTheCreditDrainThatFollowsIt) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_streak_test::Peer peer;
    ASSERT_TRUE(peer.open());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(peer.uri()));
    raw->close_like_native   = true; // its close() queues a CONNECTION_CLOSE and its close event
    raw->packet_drain_throws = 2;    // a credit left owed: the call's drain and its event drain's retry
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.extend_stream_credit(0, 4, 64); }), "packet drain boom");
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw)); // a datagram the system refuses
    raw->packet_drain_throws = 1;                                                  // the close's own drain
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { client.close(0, "bye"); }), "packet drain boom");
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 bye"})) << "the close was told again";
    EXPECT_EQ(peer.received_under_the_loop(std::chrono::milliseconds(20)), 1) << "its CONNECTION_CLOSE did not leave";
}

/**
 * @test A close the backend reported is told once, whatever its leftovers meet later
 * @brief Huly QB-1283: after a client's close the backend reported, the writable event the failure guard
 *        asked for flushed what the backend still held: a datagram the system refused failed the transport and told the
 *        close a second time (the same, pre-existing, with what an EAGAIN or the write budget left).
 */
TEST(QuicAdapterConnector, ACloseTheBackendReportedIsToldOnceWhateverItsLeftoversMeetLater) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_streak_test::Peer peer;
    ASSERT_TRUE(peer.open());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(peer.uri()));
    quic_adapter_generation_test::queue_close(*raw, 0, "gone");
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
    raw->queued_packets.push_back(quic_adapter_leftovers_test::packet_of(*raw, 32));
    raw->throw_on_next_packet_drain = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"}));
    EXPECT_EQ(peer.received_under_the_loop(std::chrono::milliseconds(50)), 1) << "what the refused datagram left was not written";
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"})) << "a refused leftover told the close again";
}

/**
 * @test A failure that lasts is tried again by the timer, whatever the backend's deadline
 * @brief Huly QB-1283: after a second failure in a row the retry waited for the backend's expiry --
 *        natively the idle one when nothing is in flight, which closed the connection with its data unsent; an injected
 *        backend with no deadline was never tried again. The timer tries again no later than the streak's backoff.
 */
TEST(QuicAdapterConnector, AFailureThatLastsIsTriedAgainByTheTimerWhateverTheBackendsDeadline) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_streak_test::Peer peer;
    ASSERT_TRUE(peer.open());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    peer.queue(*raw, 2);
    raw->packet_drain_throws = 2; // the call's drain, then its writable event's
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "packet drain boom");
    EXPECT_EQ(peer.received_under_the_loop(std::chrono::milliseconds(200)), 2) << "nothing tried the drain again";
}

/**
 * @test The last write of a close drops a datagram refused for its size alone
 * @brief Huly QB-1283: a client's last write stopped at the first datagram the system refused and
 *        dropped the rest -- its one peer refused it --, also for a datagram refused for its own size, which says
 *        nothing of the peer: the CONNECTION_CLOSE behind it never left.
 */
TEST(QuicAdapterConnector, TheLastWriteOfACloseDropsADatagramRefusedForItsSizeAlone) {
    quic_adapter_test::reset_quic_witnesses();
    quic_adapter_streak_test::Peer peer;
    ASSERT_TRUE(peer.open());
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    raw->close_like_native = true;
    ASSERT_TRUE(client.connect(peer.uri()));
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
    raw->throw_on_next_packet_drain = true; // the close's drain fails: its retry takes the packets, its last write writes them
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { client.close(0, "bye"); }), "packet drain boom");
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 bye"}));
    EXPECT_EQ(peer.received_under_the_loop(std::chrono::milliseconds(20)), 1) << "the CONNECTION_CLOSE behind it never left";
}

/**
 * @test A close's retry drains only the backend it closed
 * @brief Huly QB-1283: close()'s retry of a failed packet drain took the packets of whatever backend was
 *        in place -- one its close's handler put there (set_backend()), never started --, and wrote them on the socket
 *        the close was closing.
 */
TEST(QuicAdapterConnector, ACloseRetriesOnlyTheBackendItClosed) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    raw->close_like_native = true;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    FakeQuicBackend *replacement = nullptr;
    auto             next        = make_fake(replacement);
    replacement->queued_packets.push_back(quic_adapter_leftovers_test::packet_of(*replacement, 32));
    client.close_step = [&](quic_adapter_generation_test::RestartingQuicConnector &self) {
        self.set_backend(std::move(next));
    };
    raw->throw_on_next_packet_drain = true; // gone with its backend once the handler replaced it
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { client.close(0, "bye"); }), "packet drain boom");
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 bye"}));
    EXPECT_EQ(replacement->drain_packets_calls, 0) << "the close's retry drained the backend its handler put in place";
    EXPECT_EQ(replacement->queued_packets.size(), 1u);
}

/**
 * @test A connection's close whose backend threw is told before the call goes on with it
 * @brief Huly QB-1283: close_connection() let the backend's failure skip its drains -- the native one
 *        queues the close past an allocation that failed, then lets it go on --: the close waited for the next drain.
 */
TEST(QuicAdapterConnector, AConnectionsCloseWhoseBackendThrewIsToldBeforeTheCallGoesOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    raw->close_like_native = true;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->throw_after_close_connection = true;
    std::vector<std::string> told_when_it_threw;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] {
                  try {
                      client.close_connection(0, 7, "done");
                  } catch (...) {
                      told_when_it_threw = client.log;
                      throw;
                  }
              }),
              "backend close_connection boom");
    EXPECT_EQ(told_when_it_threw, (std::vector<std::string>{"closed 0 done"})) << "the close it queued waited for the next drain";
}

/**
 * @test A client whose close was told serves no deadline of its backend
 * @brief Huly QB-1283 (pre-existing): ngtcp2's expiry stays in the past after an idle close, and the
 *        endpoint re-armed its timer at it after every drain: a client whose connection the backend closed spun its
 *        loop until the program closed or connected again. The told client's timer serves no deadline of its backend.
 */
TEST(QuicAdapterConnector, AClientWhoseCloseWasToldServesNoDeadlineOfItsBackend) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1); // past, for good
    quic_adapter_generation_test::queue_close(*raw, 0, "idle");
    ep.poll();
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 idle"}));
    const int before = raw->timeout_calls;
    quic_adapter_leftovers_test::run_for(std::chrono::milliseconds(50));
    EXPECT_LE(raw->timeout_calls - before, 1) << "the timer of a client whose close was told spun at its backend's past deadline";
}

// =============================================================================
// Huly QB-1283: a told client's failed read, a timer pass that fails, a backend put in place after a told
// close =============================================================================

#ifndef _WIN32
/**
 * @test A told client's failed read tells its close no more
 * @brief Huly QB-1283: a client whose close was told failed its transport on a read error -- and told
 *        its close a second time. Its transport is released, and nothing is told again.
 */
TEST(QuicAdapterConnector, AToldClientsFailedReadTellsItsCloseNoMore) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_generation_test::queue_close(*raw, 0, "gone");
    ep.poll();
    ASSERT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"}));
    const int fd = quic_adapter_read_test::descriptor_bound_to(client.local_endpoint().port());
    ASSERT_GE(fd, 0) << "the endpoint's socket was not found";
    ASSERT_TRUE(quic_adapter_read_test::fail_reads_of(fd));
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { quic_adapter_read_test::readable(client); }), "");
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"})) << "a told client's failed read told its close again";
}
#endif

namespace quic_adapter_timer_test {

// The endpoint's failing-timer streak and its timer, read from the test's side: the streak's count (`_timer_failures`),
// the instant its backoff set (`_timer_retry_at`) and the timer's watcher (`_timer_event`) are private members, reached
// through qb_test_private_member.h's doors. No shipped file names this.
using qb::io::test::private_member;
struct timer_failures {
    using type = std::uint32_t qb::io::async::quic::endpoint::*;
};
struct timer_retry_at {
    using type = std::chrono::steady_clock::time_point qb::io::async::quic::endpoint::*;
};
struct timer_event {
    using type = qb::io::async::event::timer *qb::io::async::quic::endpoint::*;
};
} // namespace quic_adapter_timer_test

template struct qb::io::test::private_member_door<quic_adapter_timer_test::timer_failures, &qb::io::async::quic::endpoint::_timer_failures>;
template struct qb::io::test::private_member_door<quic_adapter_timer_test::timer_retry_at, &qb::io::async::quic::endpoint::_timer_retry_at>;
template struct qb::io::test::private_member_door<quic_adapter_timer_test::timer_event, &qb::io::async::quic::endpoint::_timer_event>;

namespace quic_adapter_timer_test {

[[nodiscard]] std::uint32_t
failures(qb::io::async::quic::endpoint &ep) {
    return ep.*private_member<timer_failures>::pointer;
}
[[nodiscard]] std::chrono::steady_clock::time_point
retry_at(qb::io::async::quic::endpoint &ep) {
    return ep.*private_member<timer_retry_at>::pointer;
}

/// The clock before and after the loop turn in which the backend's next timer pass ran -- the instant the endpoint read
/// lies between them --, or nothing when no pass came in `guard` (a hang, never a verdict on timing).
struct turn {
    std::chrono::steady_clock::time_point before, after;
};
[[nodiscard]] std::optional<turn>
until_a_pass(FakeQuicBackend const &raw, std::chrono::seconds guard = std::chrono::seconds(5)) {
    const int  calls = raw.timeout_calls;
    const auto until = std::chrono::steady_clock::now() + guard;
    while (std::chrono::steady_clock::now() < until) {
        const auto before = std::chrono::steady_clock::now();
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        const auto after = std::chrono::steady_clock::now();
        if (raw.timeout_calls != calls)
            return turn{before, after};
    }
    return std::nullopt;
}

/// That the pass of `at` armed its retry `wait` after the instant it read: within [before + wait, after + wait].
::testing::AssertionResult
armed_after(qb::io::async::quic::endpoint &ep, turn const &at, std::chrono::milliseconds wait) {
    const auto armed = retry_at(ep);
    if (armed >= at.before + wait && armed <= at.after + wait)
        return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure() << "the retry was armed " << std::chrono::duration<double, std::milli>(armed - at.after).count()
                                         << " to " << std::chrono::duration<double, std::milli>(armed - at.before).count()
                                         << " ms after the pass, not " << wait.count() << " ms";
}

/// The delay the endpoint's timer was last started with -- its remaining time, read before the loop runs again: libev
/// counts it from the loop's time, which only a loop run moves --; nothing when the timer is stopped.
[[nodiscard]] std::optional<std::chrono::steady_clock::duration>
armed_delay(qb::io::async::quic::endpoint &ep) {
    auto *const timer = ep.*private_member<timer_event>::pointer;
    if (!timer || !timer->is_active())
        return std::nullopt;
    return std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(timer->remaining()));
}

/// That the timer, started between `before` and `after`, was armed at `instant` -- at once where that instant had
/// passed when it was started. The delay is read, not a window of wall time: load can lengthen a turn, it cannot change
/// what was armed.
::testing::AssertionResult
armed_at(qb::io::async::quic::endpoint &ep, std::chrono::steady_clock::time_point before, std::chrono::steady_clock::time_point after,
         std::chrono::steady_clock::time_point instant) {
    const auto delay = armed_delay(ep);
    if (!delay)
        return ::testing::AssertionFailure() << "the timer is stopped";
    constexpr auto rounding = std::chrono::microseconds(2); // the delay goes to libev as a double
    if (*delay <= rounding ? instant <= after + rounding : instant >= before + *delay - rounding && instant <= after + *delay + rounding)
        return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure() << "the timer was armed " << std::chrono::duration<double, std::milli>(*delay).count()
                                         << " ms ahead, the instant was " << std::chrono::duration<double, std::milli>(instant - after).count()
                                         << " to " << std::chrono::duration<double, std::milli>(instant - before).count() << " ms ahead";
}

/// Loop turns until the endpoint's failing-timer streak counts `n` passes, each awaited as until_a_pass() does: a
/// streak's length, not the passes a window of wall time held.
[[nodiscard]] bool
a_streak_of(qb::io::async::quic::endpoint &ep, FakeQuicBackend const &raw, std::uint32_t n) {
    while (failures(ep) < n)
        if (!until_a_pass(raw))
            return false;
    return true;
}

} // namespace quic_adapter_timer_test

namespace quic_adapter_deadline_test {
using clock = std::chrono::steady_clock;

/// An endpoint over the fake whose handler of a stream's data runs a step of the case's own.
struct Endpoint : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    std::function<void()> under_data;

protected:
    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        if (under_data)
            under_data();
    }
};

/// One drain of the endpoint, and the clock before and after it.
struct drained {
    clock::time_point before, after;
};
inline drained
poll(qb::io::async::quic::endpoint &ep) {
    drained at;
    at.before = clock::now();
    ep.poll();
    at.after = clock::now();
    return at;
}
} // namespace quic_adapter_deadline_test

/**
 * @test A deadline that does not move stays armed where it is, and is served again once its timer fired
 * @brief Each drain ends by arming the timer at the backend's deadline. Drains that find the deadline where it was leave
 *        the timer set for that same instant, whether they arm it again or not: read from the timer, after a loop turn
 *        gave the loop its time. Once the timer fired, the deadline still where it was -- due -- is armed again at once
 *        and its pass comes again: a drain that kept "armed at that deadline" past the timer's own firing would leave a
 *        due deadline unserved for good.
 */
TEST(QuicAdapterConnector, ADeadlineThatDoesNotMoveStaysArmedAndIsServedAgainOnceItsTimerFired) {
    namespace t = quic_adapter_timer_test;
    namespace d = quic_adapter_deadline_test;
    using clock = d::clock;
    using namespace std::chrono_literals;
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint ep{make_fake(raw)};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    const auto turned = clock::now();
    qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT); // the loop's time, from which its timers count
    const auto deadline  = clock::now() + 60ms;
    raw->next_timeout_at = deadline;
    const auto first     = d::poll(ep);
    ASSERT_TRUE(t::armed_at(ep, first.before, first.after, deadline));
    const auto stale = first.after - turned; // how old the loop's time could be when the timer was first started

    for (int again = 0; again < 3; ++again) {
        std::this_thread::sleep_for(2ms);
        static_cast<void>(d::poll(ep));
        const auto before = clock::now();
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT); // the loop's time moves: the timer's remaining time is read from it
        const auto after = clock::now();
        const auto left  = t::armed_delay(ep);
        ASSERT_TRUE(left.has_value()) << "a drain that found the deadline where it was left the timer stopped";
        // armed for `deadline`: now + what is left, give or take the loop turn and the first start's stale loop time
        EXPECT_LE(before + *left, deadline + 2us) << "drain " << again << ": the timer is set later than the deadline";
        EXPECT_GE(after + *left + stale + 2ms, deadline) << "drain " << again << ": the timer is set earlier than the deadline";
        EXPECT_EQ(raw->timeout_calls, 0) << "the timer's pass came before its deadline";
    }

    const auto pass = t::until_a_pass(*raw);
    ASSERT_TRUE(pass.has_value()) << "the timer's pass never came";
    EXPECT_GE(pass->after + stale + 2ms, deadline) << "the timer's pass came before its deadline";
    // the deadline is where it was, due now: armed again at once, and served again
    const auto due = t::armed_delay(ep);
    ASSERT_TRUE(due.has_value()) << "a due deadline was left unarmed after its timer fired";
    EXPECT_LE(*due, clock::duration{2us});
    EXPECT_TRUE(t::until_a_pass(*raw).has_value()) << "a due deadline was served once and never again";
}

/**
 * @test A deadline that moves is armed where it moved to
 * @brief Later, earlier, gone, back: after each drain the timer is set for the deadline the backend has then, and
 *        stopped while it has none.
 */
TEST(QuicAdapterConnector, ADeadlineThatMovesIsArmedWhereItMovedTo) {
    namespace t = quic_adapter_timer_test;
    namespace d = quic_adapter_deadline_test;
    using clock = d::clock;
    using namespace std::chrono_literals;
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint ep{make_fake(raw)};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);

    const auto base = clock::now();
    for (const std::chrono::microseconds ahead : {500000us, 2000000us, 100000us, 100001us, 700000us}) {
        raw->next_timeout_at = base + ahead;
        const auto at        = d::poll(ep);
        EXPECT_TRUE(t::armed_at(ep, at.before, at.after, base + ahead)) << "a deadline moved to " << ahead.count() << " us ahead";
    }
    raw->next_timeout_at = clock::time_point::max();
    static_cast<void>(d::poll(ep));
    EXPECT_FALSE(t::armed_delay(ep).has_value()) << "the timer stays armed for a deadline the backend no longer has";
    raw->next_timeout_at = base + 700ms; // the one it had before it had none
    const auto back      = d::poll(ep);
    EXPECT_TRUE(t::armed_at(ep, back.before, back.after, base + 700ms)) << "a deadline that came back was not armed";
    EXPECT_EQ(raw->timeout_calls, 0);
}

/**
 * @test A deadline a handler brings closer is armed before the call returns
 * @brief The first drain of a call finds the deadline where the timer was armed; a handler of what the call then tells
 *        makes the backend's deadline earlier -- by a send of its own, or by what it has the backend do --; the drain
 *        that follows the handler arms the timer at the earlier deadline: a call that armed once, at its first drain,
 *        left a loss timer to fire late.
 */
TEST(QuicAdapterConnector, ADeadlineAHandlerBringsCloserIsArmedBeforeTheCallReturns) {
    namespace t = quic_adapter_timer_test;
    namespace d = quic_adapter_deadline_test;
    using clock = d::clock;
    using namespace std::chrono_literals;
    for (const bool sends : {false, true}) {
        SCOPED_TRACE(sends ? "the handler sends" : "the handler sends nothing");
        FakeQuicBackend *raw = nullptr;
        d::Endpoint      ep{make_fake(raw)};
        ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        const auto later     = clock::now() + 5s; // not `far`, not `near`: the Windows headers define both as macros
        raw->next_timeout_at = later;
        const auto first     = d::poll(ep);
        ASSERT_TRUE(t::armed_at(ep, first.before, first.after, later));

        clock::time_point sooner;
        ep.under_data = [&] {
            sooner               = clock::now() + 40ms;
            raw->next_timeout_at = sooner; // what a send does to a transport's deadline: a loss timer
            if (sends)
                ep.send_stream_data(0, std::string_view{"x"});
        };
        raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
        const auto at = d::poll(ep);
        EXPECT_TRUE(t::armed_at(ep, at.before, at.after, sooner)) << "the timer is still set for the deadline the call began with";
    }
}

/**
 * @test Once a streak of failed event drains ended, a drain arms the backend's deadline again
 * @brief A failed event drain arms the timer no later than its backoff, sooner than the backend's deadline. The call
 *        that ends the streak drains its packets before its events, so it may still arm by the streak's rule; the drain
 *        after it sets the timer for the backend's deadline -- the one it was armed for before the failure --, not the
 *        backoff a streak that is over left.
 */
TEST(QuicAdapterConnector, OnceAStreakOfFailedEventDrainsEndedADrainArmsTheBackendsDeadlineAgain) {
    namespace t = quic_adapter_timer_test;
    namespace d = quic_adapter_deadline_test;
    using clock = d::clock;
    using namespace std::chrono_literals;
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint ep{make_fake(raw)};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    const auto deadline  = clock::now() + 3s;
    raw->next_timeout_at = deadline;
    const auto first     = d::poll(ep);
    ASSERT_TRUE(t::armed_at(ep, first.before, first.after, deadline));

    raw->throw_on_next_event_drain = true;
    EXPECT_THROW(ep.poll(), std::runtime_error);
    const auto capped = t::armed_delay(ep);
    ASSERT_TRUE(capped.has_value());
    EXPECT_LE(*capped, clock::duration{1ms}) << "the events a failed drain gave back wait past its backoff";

    static_cast<void>(d::poll(ep)); // the streak ends in this call's event drain, after its packet drain armed
    const auto at = d::poll(ep);
    EXPECT_TRUE(t::armed_at(ep, at.before, at.after, deadline)) << "the timer was left at the backoff of a streak that is over";
    EXPECT_EQ(raw->timeout_calls, 0);
}

/**
 * @test A drain that finds no deadline cancels a timer pass that waits to run
 * @brief A drain whose backend has no deadline stops the endpoint's timer. A timer that fired is no longer started: its
 *        pass waits in the loop until the callbacks of that turn run, and a drain made before it -- another watcher's
 *        callback of the same turn -- cancels it, as a stop always did. The stop is made only for a timer that is started
 *        or whose pass waits; made only for a started one, the pass that waited ran after the backend had said it has
 *        no deadline. The waiting pass is made as the loop makes it (fed), on a timer that is not started.
 */
TEST(QuicAdapterConnector, ADrainThatFindsNoDeadlineCancelsATimerPassThatWaits) {
    namespace t                       = quic_adapter_timer_test;
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint ep{make_fake(raw)};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    auto *const timer = ep.*t::private_member<t::timer_event>::pointer;
    ASSERT_NE(timer, nullptr);
    ASSERT_FALSE(timer->is_active()) << "the backend has no deadline: the timer is not started";
    timer->feed_event(EV_TIMER); // its pass waits, as when it fired earlier in the loop's turn
    ASSERT_TRUE(timer->is_pending());

    ep.poll(); // a drain before that pass runs: the backend has no deadline
    EXPECT_FALSE(timer->is_pending()) << "the pass that waited was left to run";
    qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    EXPECT_EQ(raw->timeout_calls, 0) << "a timer pass ran after a drain that found no deadline";
}

/**
 * @test A timer pass that fails is tried again no sooner than a backoff
 * @brief Huly QB-1283: a timer pass whose failure lasts -- an allocation building a close's event -- left the backend's
 *        deadline in the past, and the timer was re-armed at it: a loop pass, a held exception and a log line each. A
 *        pass that failed is tried again no sooner than a backoff (1 ms, doubled), and one that passes ends it. Read
 *        from what the endpoint ARMED, not from how many passes a window of wall time held: after each failing pass,
 *        the streak's count and its retry instant -- the backoff after the instant the pass read, which lies between the
 *        clock before and after the loop turn that ran it --, and each next pass at or after that instant; a pass that
 *        passes leaves the streak at 0 and no pass after it; a failure after it is a first again (1 ms). Load can
 *        lengthen a turn; it cannot change what was armed.
 */
TEST(QuicAdapterConnector, ATimerPassThatFailsIsTriedAgainNoSoonerThanABackoff) {
    namespace t = quic_adapter_timer_test;
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->timeout_throws  = 1000;
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1); // due, and left due by every failure
    ep.poll();                                                                         // arms the timer at that deadline
    std::chrono::steady_clock::time_point armed{};
    for (std::uint32_t k = 1; k <= 6; ++k) {
        SCOPED_TRACE("failing pass " + std::to_string(k));
        const auto at = t::until_a_pass(*raw);
        ASSERT_TRUE(at.has_value()) << "a timer pass that failed was not tried again";
        if (k > 1) {
            EXPECT_GE(raw->timeout_call_times.back(), armed) << "a timer pass that failed was tried again sooner than its backoff";
        }
        EXPECT_EQ(t::failures(ep), k) << "the streak did not count the pass";
        EXPECT_TRUE(t::armed_after(ep, *at, std::chrono::milliseconds(1 << (k - 1))));
        armed = t::retry_at(ep);
    }
    raw->timeout_throws  = 0; // the failure passes
    raw->next_timeout_at = std::chrono::steady_clock::time_point::max();
    ASSERT_TRUE(t::until_a_pass(*raw).has_value()) << "once the failure passed, no pass came";
    EXPECT_EQ(t::failures(ep), 0u) << "a pass that passed left the streak on";
    const int passed = raw->timeout_calls;
    quic_adapter_leftovers_test::run_for(std::chrono::milliseconds(50)); // a window that load can only shorten in passes
    EXPECT_EQ(raw->timeout_calls, passed) << "a pass that passed was tried again";
    // A failure after a pass that passed is a first again: its retry 1 ms after it -- the streak gone on, at 64 ms.
    raw->timeout_throws  = 1000;
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();
    const auto again = t::until_a_pass(*raw);
    ASSERT_TRUE(again.has_value()) << "the new failure's pass never came";
    EXPECT_EQ(t::failures(ep), 1u) << "a failure after a pass that passed continued the streak";
    EXPECT_TRUE(t::armed_after(ep, *again, std::chrono::milliseconds(1))) << "a failure after a pass that passed waited the streak's backoff";
}

/**
 * @test A failing timer pass whose deadline cannot be read is tried again all the same
 * @brief Huly QB-1283: a timer pass that failed, its backend's deadline unreadable -- an allocation it
 *        needs, say --, armed nothing: arm_timer() threw, and only a drain tried the pass again. The timer is started
 *        at the streak's backoff all the same. Read from what the endpoint armed
 *        (Huly QB-1284): after each failing pass, the streak's count, its instant -- the backoff after the pass --, the
 *        timer started with that backoff, and the next pass at or after that instant; no read comes between them.
 */
TEST(QuicAdapterConnector, AFailingTimerPassWhoseDeadlineCannotBeReadIsTriedAgain) {
    namespace t = quic_adapter_timer_test;
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->timeout_throws  = 100000;
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();                       // arms the timer at that deadline
    raw->next_timeout_throws = true; // from here no deadline can be read: every arm throws
    std::chrono::steady_clock::time_point armed{};
    for (std::uint32_t k = 1; k <= 5; ++k) {
        SCOPED_TRACE("failing pass " + std::to_string(k));
        const auto at = t::until_a_pass(*raw);
        ASSERT_TRUE(at.has_value()) << "a failing pass whose deadline could not be read was not tried again";
        if (k > 1) {
            EXPECT_GE(raw->timeout_call_times.back(), armed) << "a failing pass whose deadline could not be read was tried again at once";
        }
        EXPECT_EQ(t::failures(ep), k) << "the streak did not count the pass";
        const auto wait = std::chrono::milliseconds(1 << (k - 1));
        EXPECT_TRUE(t::armed_after(ep, *at, wait));
        const auto delay = t::armed_delay(ep);
        ASSERT_TRUE(delay.has_value()) << "the pass whose deadline could not be read armed nothing";
        const double delay_ms = std::chrono::duration<double, std::milli>(*delay).count();
        EXPECT_NEAR(delay_ms, static_cast<double>(wait.count()), 0.01) << "the timer was not started at the streak's backoff";
        armed = t::retry_at(ep);
    }
    raw->next_timeout_throws = false;
    raw->timeout_throws      = 0;
}

namespace quic_adapter_test {
/// How many times `line` occurs in `text`.
inline std::size_t
occurrences(std::string const &text, std::string const &line) {
    std::size_t n = 0;
    for (auto at = text.find(line); at != std::string::npos; at = text.find(line, at + line.size()))
        ++n;
    return n;
}
} // namespace quic_adapter_test

/**
 * @test A drain that cannot read the backend's deadline arms the timer to read it again, and says so
 * @brief Huly QB-1283: the packet drain's credit guard and a failed event drain each re-arm the timer,
 *        and met next_timeout() throwing there, they contained it without a word and left the timer where it was --
 *        here an hour away: the deadline the backend has again went unserved, as an idle connection's PTO and idle
 *        timeout waited for traffic. Each arms the timer to try again (at once: no pass failed before), and says so;
 *        the timer's pass serves the deadline. The packet drain's own arm reads the deadline first: its failure goes on
 *        from the call. First the credit guard alone, then with an event drain that fails: one line each. The delay
 *        the timer was armed with is read (Huly QB-1284), then its pass awaited.
 */
TEST(QuicAdapterConnector, ADrainThatCannotReadTheDeadlineArmsTheTimerToReadItAgain) {
    quic_adapter_test::reset_quic_witnesses();
#ifdef QB_WITH_LOGGING
    qb::io::test::own_log log;
    std::string const     unread =
        "[qb-io] a QUIC backend's next_timeout() threw: next_timeout boom -- contained, its timer armed to read it again";
#endif
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    for (bool const event_drain_fails : {false, true}) {
        SCOPED_TRACE(event_drain_fails ? "the credit guard and a failed event drain" : "the credit guard");
        raw->next_timeout_at = std::chrono::steady_clock::now() + std::chrono::hours(1);
        ep.poll(); // the timer, an hour away
        raw->throw_on_next_event_drain = event_drain_fails;
        raw->next_timeout_throws       = true;
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "next_timeout boom");
        raw->next_timeout_throws = false;
        raw->next_timeout_at     = std::chrono::steady_clock::now(); // due: the deadline the backend has again
        // Armed at once -- no pass failed before --, read from the timer, not from a window of wall time; then its pass.
        const auto delay = quic_adapter_timer_test::armed_delay(ep);
        ASSERT_TRUE(delay.has_value()) << "the timer was stopped";
        EXPECT_EQ(delay->count(), 0) << "the timer stayed where it was: the deadline read again was not served";
        EXPECT_TRUE(quic_adapter_timer_test::until_a_pass(*raw).has_value()) << "the deadline read again was not served";
#ifdef QB_WITH_LOGGING
        auto const text = log.drained();
        EXPECT_EQ(quic_adapter_test::occurrences(text, unread), event_drain_fails ? 3u : 1u) << text;
#endif
    }
}

/**
 * @test A drain that cannot read the deadline leaves a failing streak's instant where it is
 * @brief Huly QB-1283: a re-arm after an unreadable deadline once armed the timer a backoff from
 *        now, and every read's drain did so again -- under traffic more frequent than that backoff, the streak's pass
 *        never ran: no PTO, no idle timeout. It is armed by arm_timer()'s rules, as for a deadline due now: at the
 *        instant the failing streak set, which only the streak moves. A streak of failing passes
 *        (on_timeout() throws) is built first, its backoff past the reads' 20 ms; then, the deadline unreadable, a
 *        drain every 20 ms for 2.5 s: the pass still runs -- and no more than the streak's instants allow (a
 *        rearm at once, floor ignored, ran a failing pass at every read). Read from what was armed
 *        (Huly QB-1284): the streak built to eight passes, each awaited; after each read, the streak's instant unmoved
 *        and the timer armed at it; the streak's next pass at or after it.
 */
TEST(QuicAdapterConnector, ADrainThatCannotReadTheDeadlineLeavesAFailingStreaksInstant) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    namespace t          = quic_adapter_timer_test;
    raw->timeout_throws  = 100000; // every pass fails
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();                                                         // arms the timer at that deadline: the streak begins
    ASSERT_TRUE(t::a_streak_of(ep, *raw, 8)) << "no streak was built"; // 1, 2, 4 ... 128 ms: its instant past the reads' 20 ms
    const auto instant       = t::retry_at(ep);
    raw->next_timeout_throws = true; // from here no deadline can be read
    const int  before        = raw->timeout_calls;
    const auto guard         = std::chrono::steady_clock::now() + std::chrono::seconds(5); // against a hang, never a verdict on timing
    while (raw->timeout_calls == before && std::chrono::steady_clock::now() < guard) {
        const auto read_from = std::chrono::steady_clock::now();
        static_cast<void>(quic_adapter_held_test::what_throws([&] { ep.poll(); })); // a read's drain
        const auto read_to = std::chrono::steady_clock::now();
        EXPECT_EQ(t::retry_at(ep), instant) << "a read moved the failing streak's instant";
        EXPECT_TRUE(t::armed_at(ep, read_from, read_to, instant)) << "a read armed the timer away from the streak's instant";
        quic_adapter_leftovers_test::run_for(std::chrono::milliseconds(20)); // the reads' pace: load spaces them, no verdict
    }
    raw->next_timeout_throws = false;
    raw->timeout_throws      = 0;
    ASSERT_NE(raw->timeout_calls, before) << "reads pushed the failing streak's pass back for good";
    EXPECT_GE(raw->timeout_call_times[static_cast<std::size_t>(before)], instant) << "reads brought the failing streak's pass forward";
}

/**
 * @test A client whose close was told serves the deadlines of a backend put in place since
 * @brief Huly QB-1283: the told client's rule -- no deadline of its backend served -- keyed on the
 *        endpoint's state: after set_backend() on a told client, the replacement's deadlines went unserved, though
 *        timeouts serve whatever backend is in place. It keys on the backend whose close was told.
 */
TEST(QuicAdapterConnector, AClientWhoseCloseWasToldServesTheDeadlinesOfABackendPutInPlaceSince) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_generation_test::queue_close(*raw, 0, "gone");
    ep.poll();
    ASSERT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"}));
    FakeQuicBackend *replacement = nullptr;
    client.set_backend(make_fake(replacement));
    replacement->next_timeout_at = std::chrono::steady_clock::now() + std::chrono::milliseconds(5);
    ep.poll(); // its drains arm the timer at the replacement's deadline
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (replacement->timeout_calls == 0 && std::chrono::steady_clock::now() < deadline)
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    EXPECT_GE(replacement->timeout_calls, 1) << "the deadline of a backend put in place after a told close was not served";
}

// =============================================================================
// Huly QB-1283: the socket a told close left, a call whose backend threw, events given back, a failing timer
// pass under reads, a new backend's failing pass
// =============================================================================

/**
 * @test The socket a told close left stays protected after set_backend()
 * @brief Huly QB-1283: one flag served the timer and the socket alike; set_backend() on a told client
 *        cleared it, and the flush of what the close had left -- a refused datagram -- failed the transport and told
 *        the close a second time. The socket's own rule lasts until that socket closes.
 */
TEST(QuicAdapterConnector, TheSocketAToldCloseLeftStaysProtectedAfterSetBackend) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep       = static_cast<qb::io::async::quic::endpoint &>(client);
    auto                                                  settings = ep.settings();
    settings.udp_tx_batch_size                                     = 1; // the refused datagram stays behind the budget
    ep.set_settings(settings);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_packets.push_back(quic_adapter_leftovers_test::packet_of(*raw, 16));
    raw->queued_packets.push_back(quic_adapter_held_test::oversized_packet(*raw));
    quic_adapter_generation_test::queue_close(*raw, 0, "gone");
    ep.poll();
    ASSERT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"}));
    FakeQuicBackend *replacement = nullptr;
    client.set_backend(make_fake(replacement)); // a fresh backend, its connect deferred
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "");
    quic_adapter_leftovers_test::run_for(std::chrono::milliseconds(20));
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"})) << "the socket the told close left told it again";
}

#ifndef _WIN32
/**
 * @test After set_backend() on a told client the socket serves the new backend: its failed read is told
 * @brief Huly QB-1283: set_backend() on a told client cleared the one told flag, and the flush of what
 *        the close had left told that close a second time -- what the close left is written once at set_backend() now,
 *        a refusal dropped (TheSocketAToldCloseLeftStaysProtectedAfterSetBackend). The socket's told
 *        rules kept past set_backend() silenced the new backend -- a failed read released the socket without a word,
 *        and the new backend's own close was dropped after it. The socket is the new backend's transport: its failure
 *        is told, once. Told whether or not a start reached that backend: the socket is the
 *        endpoint's own transport, its failure connection 0's; the endpoint cannot tell a backend the caller started
 *        from one no start reached -- reads, timeouts and drains serve whatever backend is in place --, and
 *        close_connection()'s rule -- only a backend its own start returned on -- is about closing a backend, never
 *        about telling its transport's end.
 */
TEST(QuicAdapterConnector, AfterSetBackendOnAToldClientTheSocketsFailedReadIsTold) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_generation_test::queue_close(*raw, 0, "gone");
    ep.poll();
    ASSERT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"}));
    FakeQuicBackend *replacement = nullptr;
    client.set_backend(make_fake(replacement));
    const int fd = quic_adapter_read_test::descriptor_bound_to(client.local_endpoint().port());
    ASSERT_GE(fd, 0) << "the endpoint's socket was not found";
    ASSERT_TRUE(quic_adapter_read_test::fail_reads_of(fd));
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { quic_adapter_read_test::readable(client); }), "");
    ASSERT_EQ(client.log.size(), 2u) << "the new backend's failed read was released without a word";
    EXPECT_EQ(client.log.back().rfind("closed 0 ", 0), 0u) << client.log.back();
}

/**
 * @test A client reconnected after a told close tells its new socket's failed read
 * @brief Huly QB-1283: the told socket's rules end when that socket closes -- the clear in
 *        release_closed_transport() had no witness: without it a reconnected client's failed read was released
 *        silently, its transport gone and nothing told.
 */
TEST(QuicAdapterConnector, AClientReconnectedAfterAToldCloseTellsItsNewSocketsFailedRead) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_generation_test::queue_close(*raw, 0, "gone");
    ep.poll();
    ASSERT_EQ(client.log, (std::vector<std::string>{"closed 0 gone"}));
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"})) << "the reconnect did not bind";
    const int fd = quic_adapter_read_test::descriptor_bound_to(client.local_endpoint().port());
    ASSERT_GE(fd, 0) << "the endpoint's socket was not found";
    ASSERT_TRUE(quic_adapter_read_test::fail_reads_of(fd));
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { quic_adapter_read_test::readable(client); }), "");
    ASSERT_EQ(client.log.size(), 2u) << "a reconnected client's failed read was released silently";
    EXPECT_EQ(client.log.back().rfind("closed 0 ", 0), 0u) << client.log.back();
}
#endif

/**
 * @test A call whose backend failed after queueing a close tells that close before the failure goes on
 * @brief Huly QB-1283: a send at a queue limit whose close threw past its queueing -- the native one
 *        now closes all the same, then lets the failure go on -- skipped the call's drains: the close waited for the
 *        next datagram, call or the idle expiry. What the backend queued is drained, and the refusal goes on.
 */
TEST(QuicAdapterConnector, ACallWhoseBackendFailedAfterQueueingACloseTellsItBeforeTheFailureGoesOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->close_then_throw_on_call = true;
    std::vector<std::string> told_when_it_threw;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] {
                  try {
                      ep.send_stream_data(0, 4, std::string_view{"x"}, false);
                  } catch (...) {
                      told_when_it_threw = client.log;
                      throw;
                  }
              }),
              "close boom");
    EXPECT_EQ(told_when_it_threw, (std::vector<std::string>{"closed 0 queue limit"})) << "the close it queued waited";
}

/**
 * @test Events a failed drain gave back are drained again no later than a backoff
 * @brief Huly QB-1283: a drain of the backend's events that failed -- a server's events given back --
 *        scheduled nothing: they waited for the connection's own deadline, the idle one. The timer drains them again:
 *        armed no later than a backoff -- the delay read (Huly QB-1284) --, stopped once they are drained.
 */
TEST(QuicAdapterConnector, EventsAFailedDrainGaveBackAreDrainedAgainNoLaterThanABackoff) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "okay");
    raw->throw_on_next_event_drain = true; // no deadline of its own: next_timeout_at stays max
    EXPECT_NE(quic_adapter_held_test::what_throws([&] { ep.poll(); }), "");
    // Armed no later than the first failure's backoff, 1 ms -- read from the timer --; its pass drains them.
    const auto delay = quic_adapter_timer_test::armed_delay(ep);
    ASSERT_TRUE(delay.has_value()) << "the events a failed drain gave back waited for good: no timer";
    EXPECT_LE(*delay, std::chrono::milliseconds(1)) << "the events a failed drain gave back waited past a backoff";
    ASSERT_TRUE(quic_adapter_timer_test::until_a_pass(*raw).has_value()) << "the retry's pass never came";
    EXPECT_EQ(client.log, (std::vector<std::string>{"data 1"})) << "the events a failed drain gave back were not drained again";
    EXPECT_FALSE(quic_adapter_timer_test::armed_delay(ep).has_value()) << "a drain that completed left the retry's timer firing";
}

/**
 * @test A timer pass that fails is not tried again at every read
 * @brief Huly QB-1283: the backoff once held for timer passes only -- a read's drain re-armed the
 *        timer at the deadline the failure left in the past: under traffic, one failing pass, one held exception and
 *        one log line per read event. The streak's floor holds whoever arms the timer.
 */
TEST(QuicAdapterConnector, ATimerPassThatFailsIsNotTriedAgainAtEveryRead) {
    quic_adapter_test::reset_quic_witnesses();
    qb::io::udp::socket sender;
    ASSERT_TRUE(sender.init(AF_INET));
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    qb::io::endpoint to;
    to.as_in("127.0.0.1", client.local_endpoint().port());
    raw->timeout_throws  = 100000;
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();
    const int  before = raw->timeout_calls;
    const char byte   = 'r';
    const auto until  = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (std::chrono::steady_clock::now() < until) { // a read event at every loop pass
        static_cast<void>(sender.write(&byte, 1, to));
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    }
    EXPECT_GE(raw->udp_datagrams, 20) << "the reads did not come: the case proves nothing";
    EXPECT_LE(raw->timeout_calls - before, 12) << "a failing timer pass was tried again at every read";
}

/**
 * @test A failing timer pass is tried again at its backoff, however dense the reads
 * @brief Huly QB-1283: the floor was once `now + backoff`, recomputed at every arm -- and every
 *        read's drain arms: under reads denser than the backoff the pass was put off at each one and never ran again
 *        (ngtcp2's expiry, its idle close and its retransmissions with it). The instant is fixed by the pass that
 *        failed.
 */
TEST(QuicAdapterConnector, AFailingTimerPassIsTriedAgainAtItsBackoffHoweverDenseTheReads) {
    quic_adapter_test::reset_quic_witnesses();
    qb::io::udp::socket sender;
    ASSERT_TRUE(sender.init(AF_INET));
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    qb::io::endpoint to;
    to.as_in("127.0.0.1", client.local_endpoint().port());
    raw->timeout_throws  = 100000;
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();
    const int  before = raw->timeout_calls;
    const char byte   = 'r';
    const auto until  = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
    while (std::chrono::steady_clock::now() < until) { // a read event at every loop pass: far denser than any backoff
        static_cast<void>(sender.write(&byte, 1, to));
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
    }
    EXPECT_GE(raw->udp_datagrams, 20) << "the reads did not come: the case proves nothing";
    // The first pass at once, then 1, 3, 7, 15, 31, 63 and 127 ms: eight in 150 ms; five leave room for a slow host.
    EXPECT_GE(raw->timeout_calls - before, 5) << "the reads put the failing pass off: it was not tried again";
}

/**
 * @test A new backend's failing timer pass is a first
 * @brief Huly QB-1283: `replaced_backend()` ends the failing passes' streak -- nothing witnessed it: a
 *        new backend's first failing pass would wait the old streak's backoff. Read from the streak (Huly QB-1284): seven
 *        passes awaited, the backend replaced, its first failing pass counted 1 and retried 1 ms after.
 */
TEST(QuicAdapterConnector, ANewBackendsFailingTimerPassIsAFirst) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    namespace t          = quic_adapter_timer_test;
    raw->timeout_throws  = 100000;
    raw->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();
    ASSERT_TRUE(t::a_streak_of(ep, *raw, 7)) << "no streak was built"; // its backoff 64 ms
    FakeQuicBackend *replacement = nullptr;
    client.set_backend(make_fake(replacement));
    EXPECT_EQ(t::failures(ep), 0u) << "the new backend took the old streak on";
    replacement->timeout_throws  = 100000;
    replacement->next_timeout_at = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    ep.poll();
    const auto at = t::until_a_pass(*replacement);
    ASSERT_TRUE(at.has_value()) << "the new backend's failing pass never came";
    EXPECT_EQ(t::failures(ep), 1u) << "the new backend's first failing pass continued the old streak";
    EXPECT_TRUE(t::armed_after(ep, *at, std::chrono::milliseconds(1)))
        << "the new backend's first failing pass waited the old streak's backoff";
    replacement->timeout_throws = 0;
}

// =============================================================================
// THE STREAM LIMIT THIS SIDE OPENS TO (Huly QB-1284)
// =============================================================================

namespace quic_adapter_limit_test {

using qb::io::async::quic::event::stream_limit_raised;

/// Each facade, its `on(stream_limit_raised)` kept -- declared in the facade's own class: a handler a base of it
/// declared would meet the facade's own `on()` overloads and be found by neither (an ambiguous name).
struct LimitConnector : qb::io::async::quic::connector<LimitConnector> {
    using connector::connector;
    std::vector<stream_limit_raised> raised;
    void
    on(stream_limit_raised const &ev) {
        raised.push_back(ev);
    }
};
struct LimitSessionConnector : qb::io::async::quic::connector<LimitSessionConnector, qb::io::test::DummyQuicStreamSession> {
    using connector::connector;
    std::vector<stream_limit_raised> raised;
    void
    on(stream_limit_raised const &ev) {
        raised.push_back(ev);
    }
};
struct LimitServer : qb::io::async::quic::server<LimitServer, qb::io::test::DummyQuicStreamSession> {
    using server::server;
    std::vector<stream_limit_raised> raised;
    void
    on(stream_limit_raised const &ev) {
        raised.push_back(ev);
    }
};

/// The base endpoint, its raise kept; its transport failed on demand.
struct LimitEndpoint : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    std::vector<stream_limit_raised> raised;
    void
    fail_transport_now() {
        fail_transport(9, "failed by the test");
    }

protected:
    void
    dispatch(stream_limit_raised const &ev) override {
        raised.push_back(ev);
    }
};

qb::io::quic::backend_event
raise_of(std::uint64_t connection_id, qb::io::quic::stream_direction direction, std::uint64_t limit) {
    qb::io::quic::backend_event event{qb::io::quic::backend_event::kind::stream_limit_raised, connection_id, 0, limit, {}, {}};
    event.direction = direction;
    return event;
}

template <typename Facade>
void
expect_told_through(char const *facade) {
    FakeQuicBackend *raw = nullptr;
    Facade           endpoint{make_fake(raw)};
    if constexpr (requires { endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}); }) {
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"})) << facade;
    }
    raw->queued_events.push_back(raise_of(7, qb::io::quic::stream_direction::bidirectional, 3));
    raw->queued_events.push_back(raise_of(7, qb::io::quic::stream_direction::unidirectional, 5));
    endpoint.poll();
    ASSERT_EQ(endpoint.raised.size(), 2u) << facade << ": a raise not told";
    EXPECT_EQ(endpoint.raised[0].connection_id, 7u) << facade;
    EXPECT_EQ(endpoint.raised[0].direction, qb::io::quic::stream_direction::bidirectional) << facade;
    EXPECT_EQ(endpoint.raised[0].limit, 3u) << facade;
    EXPECT_EQ(endpoint.raised[1].direction, qb::io::quic::stream_direction::unidirectional) << facade;
    EXPECT_EQ(endpoint.raised[1].limit, 5u) << facade;
}

} // namespace quic_adapter_limit_test

/**
 * @test A backend's `stream_limit_raised` is told with its connection, its direction and its limit through the base
 *       endpoint and every facade -- the connector with and without stream sessions, the server.
 */
TEST(QuicAdapterEndpoint, AStreamLimitRaiseIsToldThroughTheEndpointAndEveryFacade) {
    namespace t = quic_adapter_limit_test;
    t::expect_told_through<t::LimitEndpoint>("the base endpoint");
    t::expect_told_through<t::LimitConnector>("the connector");
    t::expect_told_through<t::LimitSessionConnector>("the connector with stream sessions");
    t::expect_told_through<t::LimitServer>("the server");
}

/**
 * @test The credit is the backend's answer for the connection the id names, in the direction asked; 0 before a start
 *       returned and once the transport failed, the backend not asked.
 */
TEST(QuicAdapterEndpoint, TheStreamCreditIsTheBackendsOnlyWhileTheTransportIsUp) {
    namespace t          = quic_adapter_limit_test;
    FakeQuicBackend *raw = nullptr;
    t::LimitEndpoint endpoint{make_fake(raw)};
    raw->streams_left_answer = 5;
    EXPECT_EQ(endpoint.bidirectional_streams_left(), 0u) << "a credit before a start returned";
    EXPECT_EQ(raw->streams_left_calls, 0);
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_EQ(endpoint.bidirectional_streams_left(9), 5u);
    EXPECT_EQ(raw->streams_left_connection, 9u);
    EXPECT_EQ(raw->streams_left_direction, qb::io::quic::stream_direction::bidirectional);
    EXPECT_EQ(endpoint.unidirectional_streams_left(), 5u);
    EXPECT_EQ(raw->streams_left_connection, 0u);
    EXPECT_EQ(raw->streams_left_direction, qb::io::quic::stream_direction::unidirectional);
    const int asked = raw->streams_left_calls;
    endpoint.fail_transport_now();
    EXPECT_EQ(endpoint.bidirectional_streams_left(), 0u) << "a credit once the transport failed";
    EXPECT_EQ(raw->streams_left_calls, asked) << "the backend asked once the transport failed";

    FakeQuicBackend *server_raw = nullptr;
    t::LimitServer   server{make_fake(server_raw)};
    server_raw->streams_left_answer = 4;
    EXPECT_EQ(server.bidirectional_streams_left(), 0u) << "a server's credit before its listen";
}

/**
 * @test A credit whose backend failed after queueing a close lets the backend's refusal go on, at the top level
 * @brief Huly QB-1283: extend_stream_credit() ran its backend before opening its call's scope -- at the
 *        top level the drain of act_on_backend()'s catch opened the outermost one, and its end let what the close's
 *        handler threw go on from inside the catch: the caller got the handler's exception, the backend's refusal was
 *        lost. The refusal goes on; the handler's exception is logged.
 */
TEST(QuicAdapterConnector, ACreditWhoseBackendFailedAfterQueueingACloseLetsTheRefusalGoOn) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->close_then_throw_on_call = true;
    client.close_step             = [](quic_adapter_generation_test::RestartingQuicConnector &) {
        throw std::runtime_error("handler boom");
    };
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.extend_stream_credit(0, 4, 1); }), "close boom")
        << "the close's handler's exception went on in place of the backend's refusal";
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 queue limit"}));
}

/**
 * @test Every call that addresses a connection tells the close its failed backend queued before the failure goes on
 * @brief Huly QB-1283: act_on_backend() was witnessed through a send only -- the credit, the DATAGRAM,
 *        the reset and the stop could each skip their drains unseen, and the close waited for the next datagram, call
 *        or the idle expiry.
 */
TEST(QuicAdapterConnector, EveryCallThatAddressesAConnectionTellsTheCloseItsFailedBackendQueued) {
    struct call {
        char const                                          *name;
        std::function<void(qb::io::async::quic::endpoint &)> run;
    };
    std::vector<call> const calls{
        {"send", [](qb::io::async::quic::endpoint &ep) { ep.send_stream_data(0, 4, std::string_view{"x"}, false); }},
        {"credit", [](qb::io::async::quic::endpoint &ep) { ep.extend_stream_credit(0, 4, 1); }},
        {"DATAGRAM", [](qb::io::async::quic::endpoint &ep) { ep.send_datagram(0, std::string_view{"d"}); }},
        {"reset", [](qb::io::async::quic::endpoint &ep) { ep.reset_stream(0, 4, 0); }},
        {"stop", [](qb::io::async::quic::endpoint &ep) { ep.stop_stream(0, 4, 0); }},
    };
    for (auto const &c : calls) {
        SCOPED_TRACE(c.name);
        quic_adapter_test::reset_quic_witnesses();
        FakeQuicBackend                                      *raw = nullptr;
        quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
        auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        raw->close_then_throw_on_call = true;
        std::vector<std::string> told_when_it_threw;
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] {
                      try {
                          c.run(ep);
                      } catch (...) {
                          told_when_it_threw = client.log;
                          throw;
                      }
                  }),
                  "close boom");
        EXPECT_EQ(told_when_it_threw, (std::vector<std::string>{"closed 0 queue limit"})) << "the close it queued waited";
    }
}

/**
 * @test A close whose event drain failed once tells its close before it returns
 * @brief Huly QB-1283: close() sets the timer aside, so its event drain that failed -- one allocation
 *        in a server's drain_events() -- was tried again by nothing before the end: every close the backend held waited
 *        for the program's next close(), poll() or start. Drained once more, the close is told; the failure still goes
 *        on.
 */
TEST(QuicAdapterConnector, ACloseWhoseEventDrainFailedOnceTellsItsCloseBeforeItReturns) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                      *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicConnector client{make_fake(raw)};
    auto                                                 &ep = static_cast<qb::io::async::quic::endpoint &>(client);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->close_like_native         = true;
    raw->throw_on_next_event_drain = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { ep.close(0, "bye"); }), "event drain boom") << "the drain's failure went nowhere";
    EXPECT_EQ(client.log, (std::vector<std::string>{"closed 0 bye"})) << "a close whose event drain failed once was not told";
}

// =============================================================================
// HULY QB-1284: AN ENDPOINT DESTROYED FROM INSIDE ONE OF ITS OWN FRAMES IS REFUSED WHEN CONTROL RETURNS TO THE FRAME
// =============================================================================

namespace quic_adapter_lifetime_test {

using qb::io::async::quic::event::connection_closed;

/// A step a test arms, run once where its handler or hook is reached.
using step = std::function<void()>;

inline void
run_once(step &armed) {
    if (armed)
        std::exchange(armed, nullptr)();
}

/// What a death statement needs before its destruction: said on stderr, and the child ends with 3 -- never the refusal.
inline void
require(bool held, char const *what) {
    if (held)
        return;
    std::fprintf(stderr, "PRECONDITION NOT HELD: %s\n", what);
    std::fflush(stderr);
    std::_Exit(3);
}

/// The one line the refusal writes, the part a death test matches.
constexpr char const *refused = "a QUIC endpoint was destroyed from inside one of its own handlers or calls";

/// The child's stderr holds the refusal's line and no sanitizer report: the frame the endpoint was destroyed under stopped
/// the process when control returned to it, before it read anything freed -- under ASan a use-after-free is reported, and
/// stops the child, first.
class refused_before_any_report : public ::testing::MatcherInterface<const std::string &> {
public:
    bool
    MatchAndExplain(const std::string &err, ::testing::MatchResultListener *) const override {
        return err.find(refused) != std::string::npos && err.find("Sanitizer") == std::string::npos
               && err.find("runtime error:") == std::string::npos;
    }
    void
    DescribeTo(std::ostream *os) const override {
        *os << "holds \"" << refused << "\" and no sanitizer report";
    }
};

inline ::testing::Matcher<const std::string &>
refused_cleanly() {
    return ::testing::MakeMatcher(new refused_before_any_report);
}

class DoomedServer;

/// A server-associated stream session whose destructor, on(eos) and on(disconnected) run steps a test arms.
class DoomedSession : public qb::io::use<DoomedSession>::quic::client<DoomedServer> {
public:
    using Base = qb::io::use<DoomedSession>::quic::client<DoomedServer>;

    DoomedSession(DoomedServer &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
    ~DoomedSession() {
        run_once(at_destruction());
    }

    step at_eos;
    step at_disconnected;

    /// Run from the next session's destructor.
    static step &
    at_destruction() {
        static step armed;
        return armed;
    }

    void
    on(qb::io::async::event::eos &&) {
        run_once(at_eos);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        run_once(at_disconnected);
    }
};

/// A server the test owns alone, by a unique_ptr: destroyed by a step, its storage is freed at that moment.
class DoomedServer : public qb::io::async::quic::server<DoomedServer, DoomedSession> {
public:
    using server::server;

    step                       at_close;   ///< from the next on(connection_closed)
    step                       at_session; ///< from the next creation hook
    step                       at_settled; ///< from the next settled(), the facade's work after a drain
    std::vector<std::uint64_t> closes;     ///< the ids told closed, in order

    void
    on(connection_closed const &ev) {
        closes.push_back(ev.connection_id);
        run_once(at_close);
    }
    void
    on(DoomedSession &) {
        run_once(at_session);
    }
    void
    settled() {
        run_once(at_settled);
    }

    /// The registry's two protected helpers, called from the class's own code outside any dispatch -- as a facade of
    /// one's own calls them: a session's output handed over, a stream's data fed.
    auto
    hand_over_from_its_own_code(DoomedSession &session) {
        return drain_stream_output(session, [this](std::uint64_t connection_id, std::uint64_t stream_id, std::span<const std::byte> data,
                                                   bool fin) { send_stream_data(connection_id, stream_id, data, fin); });
    }
    bool
    feed_from_its_own_code(qb::io::async::quic::event::stream_data const &ev) {
        return feed_stream_data(ev);
    }
};

/// A client the test owns alone; its class drains its events and fails its transport itself, outside any call of it.
class DoomedClient : public qb::io::async::quic::connector<DoomedClient> {
public:
    using connector::connector;

    step  at_close;
    int   closes    = 0;
    bool *destroyed = nullptr; ///< set by its destructor

    ~DoomedClient() {
        if (destroyed)
            *destroyed = true;
    }

    void
    on(connection_closed const &) {
        ++closes;
        run_once(at_close);
    }
    void
    drain_now() {
        drain_backend_events();
    }
    void
    fail_now() {
        fail_transport(9, "failed by its class");
    }
};

/// An endpoint of one's own whose hook told when its backend is replaced runs a step.
struct DoomedEndpoint : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    step at_replaced;

protected:
    void
    backend_replaced() noexcept override {
        run_once(at_replaced);
    }
};

/// An endpoint whose handler of one event kind runs a step -- each kind the endpoint dispatches, one at a time (Huly
/// QB-1284): every dispatch site of the endpoint frames its handler, whatever its kind.
struct DoomedByOneKind : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    qb::io::quic::backend_event::kind kind = qb::io::quic::backend_event::kind::connected;
    step                              at_handler;

protected:
    void
    told(qb::io::quic::backend_event::kind const told_kind) {
        if (told_kind == kind)
            run_once(at_handler);
    }
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        told(qb::io::quic::backend_event::kind::connected);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        told(qb::io::quic::backend_event::kind::connection_closed);
    }
    void
    dispatch(qb::io::async::quic::event::stream_started const &) override {
        told(qb::io::quic::backend_event::kind::stream_started);
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        told(qb::io::quic::backend_event::kind::stream_data);
    }
    void
    dispatch(qb::io::async::quic::event::stream_data_acked const &) override {
        told(qb::io::quic::backend_event::kind::stream_data_acked);
    }
    void
    dispatch(qb::io::async::quic::event::stream_closed const &) override {
        told(qb::io::quic::backend_event::kind::stream_closed);
    }
    void
    dispatch(qb::io::async::quic::event::datagram const &) override {
        told(qb::io::quic::backend_event::kind::datagram);
    }
    void
    dispatch(qb::io::async::quic::event::stream_limit_raised const &) override {
        told(qb::io::quic::backend_event::kind::stream_limit_raised);
    }
    void
    dispatch(qb::io::async::quic::event::peer_stop_sending const &) override {
        told(qb::io::quic::backend_event::kind::peer_stop_sending);
    }
};

/// A case's name for the kind it dispatches.
inline std::string
kind_name(::testing::TestParamInfo<qb::io::quic::backend_event::kind> const &info) {
    static constexpr char const *names[] = {"Connected",       "ConnectionClosed", "StreamStarted", "StreamData",
                                            "StreamDataAcked", "StreamClosed",     "Datagram",      "StreamLimitRaised"};
    return names[static_cast<int>(info.param)];
}

/// One backend event of `kind`, on connection 0, stream 4 where it names one.
inline qb::io::quic::backend_event
an_event_of(qb::io::quic::backend_event::kind const kind) {
    qb::io::quic::backend_event event;
    event.type          = kind;
    event.connection_id = 0;
    event.stream_id     = 4;
    event.text          = "h3";
    event.payload       = {std::byte{'x'}};
    return event;
}

/// A class derived from the endpoint that runs the program's code, then reads its own state -- the rule it lives by: a
/// `handler_frame` around that call (Huly QB-1284).
struct RunsTheProgramUnderAFrame : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    step program;
    int  depth = 0;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        ++depth;
        {
            const handler_frame frame{*this};
            run_once(program);
        }
        --depth; // its own state, read after the program's code
    }
};

inline qb::io::quic::backend_event
closed(std::uint64_t id) {
    return {qb::io::quic::backend_event::kind::connection_closed, id, 0, 0, "the peer closed", {},
            qb::io::quic::disconnect_reason::application_close};
}

inline qb::io::quic::backend_event
connected(std::uint64_t id) {
    return {qb::io::quic::backend_event::kind::connected, id, 0, 0, "h3", {}};
}

/// The loop until `done`, 2 s at most.
template <typename Done>
bool
the_loop_until(Done done) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!done() && std::chrono::steady_clock::now() < deadline)
        qb::io::async::run(EVRUN_NOWAIT);
    return done();
}

/// One datagram to the endpoint's port, then the loop until `done`: the peer's packet, read as the loop reads it.
template <typename Done>
bool
a_datagram_then_the_loop(std::uint16_t port, Done done) {
    qb::io::udp::socket peer;
    if (!peer.init(AF_INET))
        return false;
    qb::io::endpoint to;
    to.as_in("127.0.0.1", port);
    const char byte = 'x';
    return peer.write(&byte, 1, to) == 1 && the_loop_until(done);
}

/// A client connected over the fake backend, owned by `owner`.
inline FakeQuicBackend *
a_client(std::unique_ptr<DoomedClient> &owner) {
    FakeQuicBackend *raw = nullptr;
    owner                = std::make_unique<DoomedClient>(make_fake(raw));
    require(owner->connect(qb::io::uri{"quic://127.0.0.1:4433"}), "the client connects");
    return raw;
}

/// A server listening over the fake backend, peer 5 told connected, owned by `owner`.
inline FakeQuicBackend *
a_server(std::unique_ptr<DoomedServer> &owner) {
    FakeQuicBackend *raw = nullptr;
    owner                = std::make_unique<DoomedServer>(make_fake(raw));
    require(owner->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""), "the server listens");
    raw->queued_events.push_back(connected(5));
    raw->stats.active_connections = 1;
    owner->poll();
    return raw;
}

} // namespace quic_adapter_lifetime_test

/**
 * @test A client destroyed from the close its peer's packet brought, read by the loop, is refused
 * @brief Huly QB-1284: the drain's batch loop -- the frame every backend event's handler runs under (a close, a
 *        stream's data or close, a datagram, the handshake's end, a raised credit) -- read the destroyed endpoint at its
 *        next step: a heap-use-after-free under ASan (endpoint.h, the batch loop), a SIGSEGV in Release. The handler's frame
 *        stops the process with its line as the handler returns, before the loop reads the endpoint again.
 */
TEST(QuicAdapterLifetimeDeathTest, AClientDestroyedFromThePeersCloseTheLoopReadIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedClient> client;
                     auto *const                      raw = t::a_client(client);
                     raw->datagram_step                   = [raw] {
                         raw->queued_events.push_back(t::closed(0));
                     };
                     client->at_close = [&client] {
                         client.reset();
                     };
                     t::require(t::a_datagram_then_the_loop(client->local_endpoint().port(), [&] { return client == nullptr; }),
                                "the close is told");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test A server destroyed from its last peer's close, its packet read by the loop, is refused
 * @brief Huly QB-1284: the same frame on a server's last connection.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedFromItsLastPeersCloseTheLoopReadIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     auto *const                      raw = t::a_server(server);
                     raw->datagram_step                   = [raw] {
                         raw->stats.active_connections = 0;
                         raw->queued_events.push_back(t::closed(5));
                     };
                     server->at_close = [&server] {
                         server.reset();
                     };
                     t::require(t::a_datagram_then_the_loop(server->local_endpoint().port(), [&] { return server == nullptr; }),
                                "the close is told");
                 }()),
                 t::refused_cleanly());
}

#ifndef _WIN32
/**
 * @test A client destroyed from the close of its failed read is refused
 * @brief Huly QB-1284: a failed transport's tell (`fail_transport()`: a hard read error, a failed write, the loop's kill)
 *        went on into its scope's end: a heap-use-after-free under ASan; in Release the read case passed by luck. Its
 *        socket's reads fail (/dev/null in its place: ENOTSOCK).
 */
TEST(QuicAdapterLifetimeDeathTest, AClientDestroyedFromTheCloseOfItsFailedReadIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedClient> client;
                     t::a_client(client);
                     const int fd = quic_adapter_read_test::descriptor_bound_to(client->local_endpoint().port());
                     t::require(fd >= 0 && quic_adapter_read_test::fail_reads_of(fd), "its reads made to fail");
                     client->at_close = [&client] {
                         client.reset();
                     };
                     quic_adapter_read_test::readable(*client);
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}
#endif

/**
 * @test A client destroyed from the close of a transport its class failed, and from a close its class drained, is refused
 * @brief Huly QB-1284: a derived class fails its transport, or drains its events, outside any call of the endpoint: the
 *        tell's own scope, and the drain's, are the only frames there.
 */
TEST(QuicAdapterLifetimeDeathTest, AClientDestroyedUnderAFailureOrADrainItsClassMadeIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedClient> client;
                     t::a_client(client);
                     client->at_close = [&client] {
                         client.reset();
                     };
                     client->fail_now();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedClient> client;
                     auto *const                      raw = t::a_client(client);
                     raw->queued_events.push_back(t::closed(0));
                     client->at_close = [&client] {
                         client.reset();
                     };
                     client->drain_now();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test A server destroyed from a connection's close its start kept and told is refused
 * @brief Huly QB-1284: the closes a start after a close kept (`tell_pending_closes_under()`), told by the drain after the
 *        handler that listened again.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedFromACloseItsStartKeptIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     auto *const                      raw = t::a_server(server);
                     raw->queued_events.push_back(t::closed(0));
                     raw->queued_events.push_back(t::closed(5));
                     server->at_close = [&server] { // the listener's close: listen again, then the kept close of 5
                         t::require(server->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""), "the server listens again");
                         server->at_close = [&server] {
                             t::require(server->closes == std::vector<std::uint64_t>{0, 5}, "the kept close of 5 is told");
                             server.reset();
                         };
                     };
                     server->poll();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test A server destroyed from the work after a drain is refused
 * @brief Huly QB-1284: the drain's hooks (`after_dispatch_events()`, `drained()`, the facade's `settled()`) run inside it.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedFromItsWorkAfterADrainIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     t::a_server(server);
                     server->at_settled = [&server] {
                         server.reset();
                     };
                     server->poll();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test An endpoint destroyed from the hook told when its backend is replaced is refused
 * @brief Huly QB-1284: `set_backend()` ran `backend_replaced()` -- the program's own, or a facade's that lets its sessions
 *        go -- under no frame of the endpoint: it now runs under one (`endpoint::handler_frame`).
 */
TEST(QuicAdapterLifetimeDeathTest, AnEndpointDestroyedFromTheHookOfItsBackendsReplacementIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     FakeQuicBackend *raw  = nullptr;
                     auto             ep   = std::make_unique<t::DoomedEndpoint>(make_fake(raw));
                     FakeQuicBackend *next = nullptr;
                     ep->at_replaced       = [&ep] {
                         ep.reset();
                     };
                     ep->set_backend(make_fake(next));
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test An endpoint destroyed from its handler of each event kind it dispatches is refused
 * @brief Huly QB-1284: every dispatch the endpoint makes goes through one door (`endpoint::tell()`), which runs the
 *        handler under the frame of the function that tells the event and reads the frame's mark as the handler
 *        returns; a handler bound bare, with no frame, let the batch loop read the freed endpoint, a use-after-free ASan
 *        reports before the refusal's line. One case per kind -- the eight a backend reports.
 */
class QuicAdapterLifetimeByKindDeathTest : public ::testing::TestWithParam<qb::io::quic::backend_event::kind> {
protected:
    void
    SetUp() override {
        GTEST_FLAG_SET(death_test_style, "threadsafe");
    }
};

TEST_P(QuicAdapterLifetimeByKindDeathTest, AnEndpointDestroyedFromItsHandlerOfThisKindIsRefused) {
    namespace t     = quic_adapter_lifetime_test;
    const auto kind = GetParam();
    EXPECT_DEATH(([kind] {
                     FakeQuicBackend *raw = nullptr;
                     auto             ep  = std::make_unique<t::DoomedByOneKind>(make_fake(raw));
                     t::require(ep->connect(qb::io::uri{"quic://127.0.0.1:4433"}), "the endpoint connects");
                     ep->kind       = kind;
                     ep->at_handler = [&ep] {
                         ep.reset();
                     };
                     raw->queued_events.push_back(t::an_event_of(kind));
                     ep->poll();
                     t::require(false, "the handler of this kind was not told, or the destruction did not stop the process");
                 }()),
                 t::refused_cleanly());
}

INSTANTIATE_TEST_SUITE_P(EveryKind, QuicAdapterLifetimeByKindDeathTest,
                         ::testing::Values(qb::io::quic::backend_event::kind::connected, qb::io::quic::backend_event::kind::connection_closed,
                                           qb::io::quic::backend_event::kind::stream_started, qb::io::quic::backend_event::kind::stream_data,
                                           qb::io::quic::backend_event::kind::stream_data_acked,
                                           qb::io::quic::backend_event::kind::stream_closed, qb::io::quic::backend_event::kind::datagram,
                                           qb::io::quic::backend_event::kind::stream_limit_raised),
                         quic_adapter_lifetime_test::kind_name);

/**
 * @test An endpoint destroyed from a batch's handler that then throws is refused before what was thrown is held
 * @brief Huly QB-1284: the batch's loop catches what a handler throws and holds it in the endpoint. The events it tells
 *        last are told bare -- the frame's mark is read before the next event, not after each --, so its catch reads the
 *        mark first: a handler that destroyed the endpoint and then threw is refused there. Without that read the catch
 *        held the exception in freed memory, a use-after-free a sanitizer reports before the refusal's line. Two events
 *        in the batch: the second is not told.
 */
TEST(QuicAdapterLifetimeDeathTest, AnEndpointDestroyedFromABatchsHandlerThatThenThrowsIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     FakeQuicBackend *raw = nullptr;
                     auto             ep  = std::make_unique<t::DoomedByOneKind>(make_fake(raw));
                     t::require(ep->connect(qb::io::uri{"quic://127.0.0.1:4433"}), "the endpoint connects");
                     ep->kind       = qb::io::quic::backend_event::kind::stream_data;
                     ep->at_handler = [&ep] {
                         ep.reset();
                         throw std::runtime_error("thrown after the destruction");
                     };
                     raw->queued_events.push_back(t::an_event_of(qb::io::quic::backend_event::kind::stream_data));
                     raw->queued_events.push_back(t::an_event_of(qb::io::quic::backend_event::kind::stream_data));
                     ep->poll();
                     t::require(false, "the handler was not told, or the destruction did not stop the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test A class derived from the endpoint that takes a frame around the program's code is refused before it reads itself
 * @brief Huly QB-1284: qb's frames end where the program's code returns; a derived class that runs the program's code and
 *        then reads its own state takes `handler_frame` around that call -- the destruction from that code is refused as
 *        the frame ends, before the class reads its freed state.
 */
TEST(QuicAdapterLifetimeDeathTest, ADerivedClassThatTakesAFrameAroundTheProgramsCodeIsRefusedBeforeItReadsItself) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     FakeQuicBackend *raw = nullptr;
                     auto             ep  = std::make_unique<t::RunsTheProgramUnderAFrame>(make_fake(raw));
                     t::require(ep->connect(qb::io::uri{"quic://127.0.0.1:4433"}), "the endpoint connects");
                     ep->program = [&ep] {
                         ep.reset();
                     };
                     raw->queued_events.push_back(t::connected(0));
                     ep->poll();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test A server destroyed by a session its registry lets go, at each place the registry lets one go, is refused
 * @brief Huly QB-1284: the registry's `clearSessions()`, `clearSessions(id)` and `unregisterSession()` -- the program's
 *        calls of the facade -- drop the last owner of a session, whose destructor is the program's code: each session
 *        is taken out of the registry first, then released under a frame of its own, which ends with the destructor.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedByASessionItsRegistryLetsGoIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t   = quic_adapter_lifetime_test;
    const auto at = [](int site) {
        std::unique_ptr<t::DoomedServer> server;
        t::a_server(server);
        t::require(server->register_stream_session(5, 0) != nullptr, "a session is registered");
        t::DoomedSession::at_destruction() = [&server] {
            server.reset();
        };
        if (site == 0)
            server->clearSessions();
        else if (site == 1)
            server->clearSessions(5);
        else
            server->unregisterSession(5, 0);
        t::require(false, "the destruction stopped the process");
    };
    EXPECT_DEATH(at(0), t::refused_cleanly()) << "clearSessions()";
    EXPECT_DEATH(at(1), t::refused_cleanly()) << "clearSessions(connection_id)";
    EXPECT_DEATH(at(2), t::refused_cleanly()) << "unregisterSession(connection_id, stream_id)";
}

/**
 * @test A server destroyed from the on(disconnected) of a session the program disposed of is refused
 * @brief Huly QB-1284: a direct `dispose()` -- the program's call of the session -- tells its `on(event::disconnected)`,
 *        then its server: each under a frame of the server's endpoint that ends with it.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedFromTheDisconnectOfASessionDisposedOfDirectlyIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     t::a_server(server);
                     auto *const session = server->register_stream_session(5, 0);
                     t::require(session != nullptr, "a session is registered");
                     session->at_disconnected = [&server] {
                         server.reset();
                     };
                     session->dispose();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly());
}

/**
 * @test A server destroyed from a session's creation hook, from its on(eos) under a flush, and under a finish, is refused
 * @brief Huly QB-1284: the facade's calls that run a session's code -- a registration's hook, a hand-over's `on(eos)` --
 *        each under a frame of the endpoint that ends as that code returns.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedFromASessionsCodeItsFacadeRunsIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     t::a_server(server);
                     server->at_session = [&server] {
                         server.reset();
                     };
                     static_cast<void>(server->register_stream_session(5, 0));
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly())
        << "the creation hook";
    const auto eos = [](bool finish) {
        std::unique_ptr<t::DoomedServer> server;
        t::a_server(server);
        auto *const session = server->register_stream_session(5, 0);
        t::require(session != nullptr, "a session is registered");
        session->publish("x", std::size_t{1});
        session->at_eos = [&server] {
            server.reset();
        };
        if (finish)
            static_cast<void>(server->finish_stream_session(*session));
        else
            static_cast<void>(server->flush_stream_session(*session));
        t::require(false, "the destruction stopped the process");
    };
    EXPECT_DEATH(eos(false), t::refused_cleanly()) << "on(eos) under a flush";
    EXPECT_DEATH(eos(true), t::refused_cleanly()) << "on(eos) under a finish";
}

/**
 * @test A server destroyed from a session's code that one of the registry's helpers runs, called from the server's own
 *       code outside any dispatch, is refused
 * @brief Huly QB-1284: `drain_stream_output()` and `feed_stream_data()` are protected, for a facade of one's own: each
 *        runs a session's code -- the hand-over's `on(eos)`, the feed's creation hook -- under a frame of the endpoint,
 *        as every path of the shipped facades does. Called from the class's own code, outside any dispatch: the
 *        endpoint destroyed there is refused when control returns to the frame (the hand-over read the freed session
 *        before: a heap-use-after-free in tell_eos, under ASan).
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedUnderAHelperItsOwnCodeCallsIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     t::a_server(server);
                     auto *const session = server->register_stream_session(5, 0);
                     t::require(session != nullptr, "a session is registered");
                     session->publish("x", std::size_t{1});
                     session->at_eos = [&server] {
                         server.reset();
                     };
                     static_cast<void>(server->hand_over_from_its_own_code(*session));
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly())
        << "drain_stream_output(): the hand-over's on(eos)";
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedServer> server;
                     t::a_server(server);
                     server->at_session = [&server] {
                         server.reset();
                     };
                     qb::io::async::quic::event::stream_data data;
                     data.connection_id = 5;
                     data.id            = 0;
                     data.payload       = "x";
                     static_cast<void>(server->feed_from_its_own_code(data));
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly())
        << "feed_stream_data(): the admission's creation hook";
}

/**
 * @test A client destroyed from the close its own close() told, and from a close its timer brought, is refused
 * @brief Huly QB-1284: `close()`'s own tell, and the timer's pass (`on(event::timer&)`).
 */
TEST(QuicAdapterLifetimeDeathTest, AClientDestroyedFromTheCloseOfItsOwnCloseOrOfItsTimerIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_lifetime_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedClient> client;
                     auto *const                      raw = t::a_client(client);
                     raw->close_like_native               = true;
                     client->at_close                     = [&client] {
                         client.reset();
                     };
                     client->close();
                     t::require(false, "the destruction stopped the process");
                 }()),
                 t::refused_cleanly())
        << "close()";
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::DoomedClient> client;
                     auto *const                      raw = t::a_client(client);
                     raw->next_timeout_at                 = std::chrono::steady_clock::now();
                     client->poll(); // the timer armed at the backend's deadline, past already
                     raw->queued_events.push_back(t::closed(0));
                     client->at_close = [&client] {
                         client.reset();
                     };
                     t::require(t::the_loop_until([&] { return client == nullptr; }), "the timer's close is told");
                 }()),
                 t::refused_cleanly())
        << "on(timer)";
}

/**
 * @test The idioms the header gives destroy the endpoint after its frames, with no report
 * @brief Huly QB-1284: the handler hands the endpoint to `qb::io::async::defer()` -- destroyed at the end of the loop's
 *        turn --, or the program holds it by a shared_ptr that one holder keeps across the dispatch while the handler
 *        drops its own. Each endpoint is destroyed once, after the handler returned, and the process goes on.
 */
TEST(QuicAdapterLifetime, TheHeadersIdiomsDestroyTheEndpointAfterItsFrames) {
    namespace t = quic_adapter_lifetime_test;
    { // qb::io::async::defer()
        std::unique_ptr<t::DoomedClient> client;
        auto *const                      raw       = t::a_client(client);
        const auto                       port      = client->local_endpoint().port();
        bool                             destroyed = false, handed = false;
        client->destroyed  = &destroyed;
        raw->datagram_step = [raw] {
            raw->queued_events.push_back(t::closed(0));
        };
        client->at_close = [&client, &handed] {
            qb::io::async::defer([doomed = std::shared_ptr<t::DoomedClient>(std::move(client))] {});
            handed = true;
        };
        ASSERT_TRUE(t::a_datagram_then_the_loop(port, [&] { return destroyed; })) << "the endpoint handed to defer() lived on";
        EXPECT_TRUE(handed);
        EXPECT_EQ(client, nullptr);
    }
    { // a shared_ptr kept across the dispatch while the handler drops its own
        FakeQuicBackend                 *raw = nullptr;
        std::shared_ptr<t::DoomedClient> own(new t::DoomedClient(make_fake(raw))); // its own block: freed at its last release
        ASSERT_TRUE(own->connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        const auto port      = own->local_endpoint().port();
        bool       destroyed = false;
        own->destroyed       = &destroyed;
        raw->datagram_step   = [raw] {
            raw->queued_events.push_back(t::closed(0));
        };
        own->at_close = [&own] {
            own.reset();
        };
        {
            const auto keep = own; // the holder across the dispatch
            ASSERT_TRUE(t::a_datagram_then_the_loop(port, [&] { return own == nullptr; })) << "the close was not told";
            EXPECT_FALSE(destroyed) << "destroyed while a holder kept it";
        }
        EXPECT_TRUE(destroyed) << "not destroyed by its last holder";
    }
}

// =============================================================================
// HULY QB-1284: THE EVENT LOOP'S KILL OF THE ENDPOINT'S WATCHER FAILS ITS TRANSPORT
// =============================================================================

namespace quic_adapter_kill_test {
/// The tests' door to an endpoint's watcher, while one is registered: its private member read through
/// qb_test_private_member.h's door, opened below; nothing in a shipped header names it (Huly QB-1284).
struct endpoint_io_event {
    using type = qb::io::async::event::io *qb::io::async::quic::endpoint::*;
};
struct door {
    static qb::io::async::event::io *
    watcher(qb::io::async::quic::endpoint &ep) noexcept {
        return ep.*qb::io::test::private_member<endpoint_io_event>::pointer;
    }
};
} // namespace quic_adapter_kill_test
template struct qb::io::test::private_member_door<quic_adapter_kill_test::endpoint_io_event, &qb::io::async::quic::endpoint::_io_event>;

namespace quic_adapter_kill_test {

using qb::io::async::quic::event::connection_closed;
using qb::io::test::DummyQuicStreamSession;

/// The words a kill's close carries.
constexpr std::string_view refused_by_its_loop = "the QUIC endpoint's UDP socket was refused by its event loop";

/// One close as its handler saw it: what it was told, and the registry at that moment.
struct told {
    std::uint64_t                   id;
    qb::io::quic::disconnect_reason reason;
    std::uint64_t                   code;
    std::string                     phrase;
    std::size_t                     sessions; ///< the facade's registry when the close was told
};

/// A server whose closes are written down with the registry each found; a step may run from a close.
class KilledServer : public qb::io::async::quic::server<KilledServer, DummyQuicStreamSession> {
public:
    using server::server;
    std::vector<told>                                     closes;
    std::vector<std::uint64_t>                            connected;
    std::function<void(KilledServer &, std::uint64_t id)> at_close; ///< run from every close, with its id

    void
    on(qb::io::async::quic::event::connected const &ev) {
        connected.push_back(ev.connection_id);
    }
    void
    on(connection_closed const &ev) {
        closes.push_back({ev.connection_id, ev.reason, ev.error_code, ev.reason_phrase, session_count()});
        if (at_close)
            at_close(*this, ev.connection_id);
    }
    /// The class's own call: its transport failed, as a facade of one's own fails it.
    void
    fail_now() {
        fail_transport(9, "failed by its class");
    }
};

/// An endpoint that writes down its closes and the hooks a drain runs after them, in order.
class HookedEndpoint : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::vector<std::string> told;

protected:
    void
    dispatch(connection_closed const &ev) override {
        told.push_back("-" + std::to_string(ev.connection_id));
    }
    void
    after_dispatch_events() override {
        told.push_back("[reap]");
    }
    void
    drained() override {
        told.push_back("[drained]");
    }
};

std::string
spelled(std::vector<std::string> const &told) {
    std::string out;
    for (auto const &one : told)
        out += (out.empty() ? "" : " ") + one;
    return out.empty() ? "nothing" : out;
}

/// A client whose closes are written down with the registry each found.
class KilledClient : public qb::io::async::quic::connector<KilledClient, DummyQuicStreamSession> {
public:
    using connector::connector;
    std::vector<told> closes;

    void
    on(connection_closed const &ev) {
        closes.push_back({ev.connection_id, ev.reason, ev.error_code, ev.reason_phrase, session_count()});
    }
};

/// The loop's kill, planted on the endpoint's own watcher as `fd_kill()` makes it: stopped, then the three bits.
template <typename E>
bool
plant_the_kill(E &ep) {
    auto *const watcher = door::watcher(ep);
    if (!watcher)
        return false;
    qb::io::test::plant_the_loops_kill(*watcher);
    return true;
}

/// Loop turns enough for a fed event, and for anything a missed kill would let come after it.
inline void
turns(int n = 20) {
    for (int i = 0; i < n; ++i)
        qb::io::async::run(EVRUN_NOWAIT);
}

/// The error a kill of a socket still valid is told: what asking it answers (ENOMEM; WSAENOBUFS on Windows).
inline std::uint64_t
kill_of_a_valid_socket() {
#ifdef _WIN32
    return WSAENOBUFS;
#else
    return ENOMEM;
#endif
}

/// The close a kill tells for `id`, the registry left as `sessions`.
inline told
killed(std::uint64_t id, std::size_t sessions) {
    return {id, qb::io::quic::disconnect_reason::transport_error, kill_of_a_valid_socket(), std::string(refused_by_its_loop), sessions};
}

inline bool
operator==(told const &a, told const &b) {
    return a.id == b.id && a.reason == b.reason && a.code == b.code && a.phrase == b.phrase && a.sessions == b.sessions;
}

inline std::ostream &
operator<<(std::ostream &os, told const &t) {
    return os << "{" << t.id << ", reason " << static_cast<int>(t.reason) << ", code " << t.code << ", \"" << t.phrase << "\", sessions "
              << t.sessions << "}";
}

/// A UDP peer that counts what reaches it.
struct counting_peer {
    qb::io::udp::socket socket;
    bool                bound = socket.init(AF_INET) && socket.bind(qb::io::uri{"udp://127.0.0.1:0"}) == 0 && socket.set_nonblocking(true) == 0;
    int                 received = 0;

    int
    count() {
        char             buffer[2048];
        qb::io::endpoint from;
        while (socket.read(buffer, sizeof buffer, from) > 0)
            ++received;
        return received;
    }
    /// Waits for `n` datagrams, reading this socket alone -- never running the loop, whose writable event would write
    /// the endpoint's queued ones --, 2 s at most.
    bool
    reached(int n) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (count() < n && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return count() >= n;
    }
    /// What has come after a quiet wait of 50 ms, reading this socket alone: a loopback datagram written is not always
    /// readable at once (macOS), so "nothing more was written" is read once a written one would have arrived (Huly QB-1284).
    int
    after_a_quiet_wait() {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
        while (std::chrono::steady_clock::now() < until) {
            static_cast<void>(count());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return count();
    }
    qb::io::endpoint
    at() const {
        qb::io::endpoint where;
        where.as_in("127.0.0.1", socket.local_endpoint().port());
        return where;
    }
};

/// A datagram from `peer` to `port`.
inline bool
a_datagram(qb::io::udp::socket &peer, std::uint16_t port) {
    qb::io::endpoint to;
    to.as_in("127.0.0.1", port);
    const char byte = 'x';
    return peer.write(&byte, 1, to) == 1;
}

/// A server over the fake backend, listening, peers 5 and 6 told connected, a session registered on each.
inline FakeQuicBackend *
a_server_with_two_peers(KilledServer *&made, std::unique_ptr<KilledServer> &owner) {
    FakeQuicBackend *raw = nullptr;
    owner                = std::make_unique<KilledServer>(make_fake(raw));
    made                 = owner.get();
    if (!owner->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""))
        return nullptr;
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 6, 0, 0, "h3", {}});
    raw->stats.active_connections = 2;
    owner->poll();
    if (!owner->register_stream_session(5, 0) || !owner->register_stream_session(6, 0))
        return nullptr;
    return raw;
}

} // namespace quic_adapter_kill_test

/**
 * @test The socket is asked for writable only while something waits to be written
 * @brief A drain ends by saying what it wants of the socket: readable, and writable too while datagrams wait or the
 *        backend wants to write. Asked for with nothing to write, the writable event fires at once and the loop turns
 *        for nothing; not asked for while datagrams wait, they wait for the next read. Read from the watcher after each
 *        drain: nothing to write; two datagrams under a budget of one -- the second waits --; the second written;
 *        nothing again.
 */
TEST(QuicAdapterEndpoint, TheSocketIsAskedForWritableOnlyWhileSomethingWaitsToBeWritten) {
    qb::io::udp::socket receiver;
    ASSERT_EQ(receiver.bind_v4(0, "127.0.0.1"), 0);
    FakeQuicBackend       *raw = nullptr;
    qb::io::quic::settings settings;
    settings.udp_tx_batch_size = 1;
    qb::io::async::quic::endpoint ep{make_fake(raw), settings};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(receiver.local_endpoint().port())}));
    const auto asked = [&ep] {
        auto *const watcher = quic_adapter_kill_test::door::watcher(ep);
        return watcher ? watcher->events & (EV_READ | EV_WRITE) : 0;
    };

    ep.poll();
    EXPECT_EQ(asked(), EV_READ) << "nothing waits to be written";

    qb::io::quic::packet first;
    first.remote = raw->last_remote;
    first.local  = raw->last_local;
    first.payload.assign(1, std::byte{'a'});
    qb::io::quic::packet second = first;
    raw->queued_packets.push_back(std::move(first));
    raw->queued_packets.push_back(std::move(second));
    ep.poll(); // the budget writes one: the other waits
    EXPECT_EQ(asked(), EV_READ | EV_WRITE) << "a datagram waits and the writable event is not asked for";
    ep.poll(); // the second is written: nothing waits
    EXPECT_EQ(asked(), EV_READ) << "the writable event is still asked for once everything was written";
    ep.poll();
    EXPECT_EQ(asked(), EV_READ) << "nothing waits to be written";
}

/**
 * @test A client whose watcher the loop killed fails its transport once, its sessions cleared before it is told
 * @brief Huly QB-1284: the loop's kill -- the watcher stopped, then EV_ERROR, EV_READ and EV_WRITE -- was read as
 *        readiness: nothing to read, and the watcher never started again: the endpoint heard nothing more, nobody told.
 *        Its transport fails now: one close, `transport_error`, the error asking its socket answers, the words saying who
 *        refused it; the session it held cleared before it is told (as any connection's end); nothing more after -- a
 *        datagram to its old port, more loop turns, a poll --; its watchers still registered until it is destroyed.
 */
TEST(QuicAdapterKill, AClientWhoseWatcherTheLoopKilledFailsItsTransportOnceItsSessionsClearedFirst) {
    namespace t                = quic_adapter_kill_test;
    const std::size_t at_start = qb::io::async::listener::current.size();
    FakeQuicBackend  *raw      = nullptr;
    {
        t::KilledClient client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        ASSERT_NE(client.register_stream_session(0), nullptr);
        const auto held  = client.session_handle(0);
        const auto epoch = client.transport_epoch();
        const auto port  = client.local_endpoint().port();
        const auto with  = qb::io::async::listener::current.size();
        ASSERT_TRUE(t::plant_the_kill(client));
        t::turns();
        EXPECT_EQ(client.closes, std::vector<t::told>{t::killed(0, 0)});
        EXPECT_FALSE(client.is_open());
        EXPECT_EQ(client.current_state(), State::closed);
        EXPECT_NE(client.transport_epoch(), epoch);
        EXPECT_FALSE(client.flush_stream_session(*held)) << "the session its connection's end cleared went on";
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        static_cast<void>(t::a_datagram(peer, port));
        const int read = raw->udp_datagrams;
        t::turns();
        client.poll();
        EXPECT_EQ(client.closes.size(), 1u) << "told twice";
        EXPECT_EQ(raw->udp_datagrams, read) << "read after its transport failed";
        EXPECT_EQ(qb::io::async::listener::current.size(), with) << "a registration taken or added by the kill";
    }
    EXPECT_EQ(qb::io::async::listener::current.size(), at_start) << "the endpoint's registrations outlived it";
}

/**
 * @test A client killed with datagrams queued to write drops them: nothing is written after its transport failed
 */
TEST(QuicAdapterKill, AClientKilledWithDatagramsQueuedToWriteDropsThem) {
    namespace t          = quic_adapter_kill_test;
    FakeQuicBackend *raw = nullptr;
    t::counting_peer peer;
    ASSERT_TRUE(peer.bound);
    qb::io::quic::settings settings;
    settings.udp_tx_batch_size = 1; // one datagram a pass: the rest waits for the next writable event
    t::KilledClient client{make_fake(raw), settings};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(peer.socket.local_endpoint().port())}));
    for (int i = 0; i < 3; ++i) {
        qb::io::quic::packet packet;
        packet.remote = peer.at();
        packet.payload.assign(8, std::byte{'p'});
        raw->queued_packets.push_back(std::move(packet));
    }
    client.poll();
    ASSERT_TRUE(peer.reached(1)) << "the first datagram was not written";
    ASSERT_EQ(peer.count(), 1) << "the batch size let more through: nothing is left queued";
    ASSERT_TRUE(t::plant_the_kill(client));
    t::turns();
    EXPECT_EQ(client.closes, std::vector<t::told>{t::killed(0, 0)});
    t::turns();
    EXPECT_EQ(peer.after_a_quiet_wait(), 1) << "a queued datagram was written after the kill";
}

/**
 * @test A server whose watcher the loop killed tells each connected peer's close, in order, then its own, each once
 * @brief Huly QB-1284: each peer's close is told -- its sessions cleared before it, as any connection's end -- then the
 *        endpoint's own (connection 0), which finds no session left; nothing more after.
 */
TEST(QuicAdapterKill, AServerWhoseWatcherTheLoopKilledTellsEachPeersCloseThenItsOwnEachOnce) {
    namespace t                = quic_adapter_kill_test;
    const std::size_t at_start = qb::io::async::listener::current.size();
    {
        std::unique_ptr<t::KilledServer> owner;
        t::KilledServer                 *server = nullptr;
        auto *const                      raw    = t::a_server_with_two_peers(server, owner);
        ASSERT_NE(raw, nullptr);
        const auto held5 = server->session_handle(5, 0), held6 = server->session_handle(6, 0);
        bool       five_gone_at_its_close = false, six_held_at_fives = false;
        server->at_close = [&](t::KilledServer &s, std::uint64_t id) {
            if (id == 5) {
                five_gone_at_its_close = s.stream_session(5, 0) == nullptr;
                six_held_at_fives      = s.stream_session(6, 0) != nullptr;
            }
        };
        const auto with = qb::io::async::listener::current.size();
        ASSERT_TRUE(t::plant_the_kill(*server));
        t::turns();
        EXPECT_EQ(server->closes, (std::vector<t::told>{t::killed(5, 1), t::killed(6, 0), t::killed(0, 0)}));
        EXPECT_TRUE(five_gone_at_its_close);
        EXPECT_TRUE(six_held_at_fives) << "a peer's close cleared another peer's sessions";
        EXPECT_FALSE(server->flush_stream_session(*held5));
        EXPECT_FALSE(server->flush_stream_session(*held6));
        EXPECT_FALSE(server->is_open());
        t::turns();
        server->poll();
        EXPECT_EQ(server->closes.size(), 3u) << "a close told twice";
        EXPECT_EQ(qb::io::async::listener::current.size(), with);
    }
    EXPECT_EQ(qb::io::async::listener::current.size(), at_start);
}

/**
 * @test A server whose backend reported its listener's close, then killed, is told connection 0's close once
 * @brief Huly QB-1284: the guard "its close was told: nothing told again" was a client's alone; a server whose backend
 *        reported its listener's close -- a custom backend, or `backend()->close()` -- keeps its socket and watcher,
 *        and its peer whose own close the backend never reported stays listed. Killed, it was told connection 0's close
 *        a second time. Now its peer's close is told, and connection 0's is not told again.
 */
TEST(QuicAdapterKill, AServerWhoseBackendReportedItsListenersCloseThenKilledIsToldConnectionZerosCloseOnce) {
    namespace t = quic_adapter_kill_test;
    std::unique_ptr<t::KilledServer> owner;
    t::KilledServer                 *server = nullptr;
    auto *const                      raw    = t::a_server_with_two_peers(server, owner);
    ASSERT_NE(raw, nullptr);
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "listener closed", {}});
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 6, 0, 0, "peer closed", {}});
    server->poll(); // the backend reports its listener's close and peer 6's; peer 5's own close never comes
    ASSERT_EQ(server->closes.size(), 2u);
    ASSERT_TRUE(t::plant_the_kill(*server)) << "the watcher a close the backend reported leaves";
    t::turns();
    std::string ids;
    for (auto const &one : server->closes)
        ids += (ids.empty() ? "" : " ") + std::to_string(one.id);
    std::cout << "[  KILL    ] a server whose backend reported its listener's close, then killed: closes " << ids << '\n';
    EXPECT_EQ(ids, "0 6 5") << "connection 0's close told twice, or peer 5's never";
    EXPECT_EQ(server->closes.back(), t::killed(5, 0));
}

/**
 * @test A server's class that fails its transport itself tells each peer's close, then its own, before its next generation
 * @brief Huly QB-1284: a class's own `fail_transport()` on a server told connection 0's close alone -- its peers never
 *        told, then ids from 1 again at its next listen. Every failed transport of a server tells each connected peer's
 *        close first, in the order of their ids, then connection 0's, whoever fails it.
 */
TEST(QuicAdapterKill, AServersOwnFailedTransportTellsEachPeersCloseThenItsOwnBeforeItsNextGeneration) {
    namespace t = quic_adapter_kill_test;
    std::unique_ptr<t::KilledServer> owner;
    t::KilledServer                 *server = nullptr;
    auto *const                      raw    = t::a_server_with_two_peers(server, owner);
    ASSERT_NE(raw, nullptr);
    server->fail_now();
    std::string ids;
    for (auto const &one : server->closes)
        ids += (ids.empty() ? "" : " ") + std::to_string(one.id) + "(" + std::to_string(one.code) + ")";
    std::cout << "[  OWN     ] a server's own failed transport: closes " << ids << '\n';
    EXPECT_EQ(ids, "5(9) 6(9) 0(9)") << "a peer's close was not told before connection 0's, or not at all";
    EXPECT_EQ(server->closes.front().sessions, 1u) << "peer 5's close found its sessions cleared already";
    EXPECT_EQ(server->closes.back().sessions, 0u);
}

/**
 * @test A client killed, and a server with no peer killed, are told their close under a drain: its hooks after it
 * @brief Huly QB-1284: the kill's close of a client, and of a server with no connected peer, was told outside any drain:
 *        no `after_dispatch_events()`, no `drained()`. Every failed transport's close is told under a drain, as every
 *        other event, its hooks once after it.
 */
TEST(QuicAdapterKill, AClientOrAServerWithNoPeerKilledIsToldItsCloseUnderADrain) {
    namespace t = quic_adapter_kill_test;
    for (const bool server : {false, true}) {
        SCOPED_TRACE(server ? "a server with no peer" : "a client");
        FakeQuicBackend  *raw = nullptr;
        t::HookedEndpoint endpoint{make_fake(raw)};
        if (server)
            ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        else
            ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        endpoint.told.clear();
        ASSERT_TRUE(t::plant_the_kill(endpoint));
        t::turns();
        std::cout << "[  KILL    ] " << (server ? "a server with no peer" : "a client") << " killed: " << t::spelled(endpoint.told) << '\n';
        EXPECT_EQ(t::spelled(endpoint.told), "-0 [reap] [drained]") << "the close was not told under a drain";
    }
}

namespace quic_adapter_kill_test {

/// An endpoint that writes each close as "id:reason:code:space".
class SpaceEndpoint : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::vector<std::string> closes;
    void
    fail_now() {
        fail_transport(9, "failed by its class");
    }

protected:
    void
    dispatch(connection_closed const &ev) override {
        closes.push_back(std::to_string(ev.connection_id) + ":" + std::to_string(static_cast<int>(ev.reason)) + ":"
                         + std::to_string(ev.error_code) + ":" + std::to_string(static_cast<int>(ev.code_space)));
    }
};

} // namespace quic_adapter_kill_test

/**
 * @test The kill's ENOMEM and a peer's transport code of the same number are told apart by the space of their code
 * @brief Huly QB-1284: `transport_error` carries a peer's transport code, a system error and the backend's own; a peer's
 *        APPLICATION_ERROR (12, as the native backend reports a close sent inside the handshake) and the loop's kill of a
 *        valid socket (ENOMEM, 12; WSAENOBUFS on Windows, the same number given the peer here) were told the same
 *        `{transport_error, 12}`. `code_space` tells them apart: `peer_transport`, `system`.
 */
TEST(QuicAdapterCodeSpace, AKillsErrorAndAPeersTransportCodeOfTheSameNumberAreToldApart) {
    namespace t             = quic_adapter_kill_test;
    using space             = qb::io::quic::close_code_space;
    const auto       number = t::kill_of_a_valid_socket();
    FakeQuicBackend *raw    = nullptr;
    t::SpaceEndpoint server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    qb::io::quic::backend_event peers{qb::io::quic::backend_event::kind::connection_closed, 5, 0, number, "QUIC connection close received", {}};
    peers.connection_reason = qb::io::quic::disconnect_reason::transport_error;
    peers.code_space        = space::peer_transport;
    raw->queued_events.push_back(peers);
    raw->stats.active_connections = 1;
    server.poll();
    ASSERT_TRUE(t::plant_the_kill(server));
    t::turns();
    std::string spelled;
    for (auto const &one : server.closes)
        spelled += (spelled.empty() ? "" : " ") + one;
    std::cout << "[  SPACE   ] a peer's transport close and the kill, as id:reason:code:space: " << spelled << '\n';
    ASSERT_EQ(server.closes.size(), 2u);
    const auto peer_says = server.closes[0].substr(server.closes[0].find(':')), kill_says = server.closes[1].substr(server.closes[1].find(':'));
    EXPECT_EQ(peer_says.substr(0, peer_says.rfind(':')), kill_says.substr(0, kill_says.rfind(':')))
        << "the collision's precondition: one reason, one code";
    EXPECT_NE(peer_says, kill_says) << "the two closes are told alike: nothing says which space the code is in";
    EXPECT_EQ(server.closes[0].substr(server.closes[0].rfind(':') + 1), std::to_string(static_cast<int>(space::peer_transport)));
    EXPECT_EQ(server.closes[1].substr(server.closes[1].rfind(':') + 1), std::to_string(static_cast<int>(space::system)));
}

/**
 * @test Every close the endpoint makes or carries tells the space of its code: the kill's and a failed read's `system`,
 *       a class's own failed transport `none`, a backend event's own space copied (`none` when it tells none), the closes a
 *       restart makes for its peers the listener close's
 * @brief Huly QB-1284: over the fake backend -- the endpoint's own sites; the native backend's are held over a native pair
 *        (quic-handshake).
 */
TEST(QuicAdapterCodeSpace, EveryCloseOfTheEndpointTellsTheSpaceOfItsCode) {
    namespace t     = quic_adapter_kill_test;
    using space     = qb::io::quic::close_code_space;
    const auto last = [](t::SpaceEndpoint const &ep) {
        return ep.closes.empty() ? std::string("none told") : ep.closes.back();
    };
    const auto of = [](std::string const &told) {
        return told.substr(told.rfind(':') + 1);
    };
    const auto is = [](space value) {
        return std::to_string(static_cast<int>(value));
    };
    {
        SCOPED_TRACE("a client killed, and a server's peers and its own at the kill");
        FakeQuicBackend *raw = nullptr;
        t::SpaceEndpoint client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        ASSERT_TRUE(t::plant_the_kill(client));
        t::turns();
        EXPECT_EQ(of(last(client)), is(space::system)) << last(client);
        FakeQuicBackend *sraw = nullptr;
        t::SpaceEndpoint server{make_fake(sraw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        sraw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        sraw->stats.active_connections = 1;
        server.poll();
        ASSERT_TRUE(t::plant_the_kill(server));
        t::turns();
        ASSERT_EQ(server.closes.size(), 2u);
        EXPECT_EQ(of(server.closes[0]), is(space::system)) << "the peer's close of a failed transport: the failure's space";
        EXPECT_EQ(of(server.closes[1]), is(space::system));
    }
    {
        SCOPED_TRACE("a class's own failed transport: a number of its own, no space");
        FakeQuicBackend *raw = nullptr;
        t::SpaceEndpoint client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        client.fail_now();
        EXPECT_EQ(last(client), "0:-1:9:" + is(space::none));
    }
    {
        SCOPED_TRACE("a backend event: its space copied, none when it tells none");
        FakeQuicBackend *raw = nullptr;
        t::SpaceEndpoint client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 77, "a custom backend's number", {}});
        client.poll();
        EXPECT_EQ(of(last(client)), is(space::none)) << "a backend that tells no space";
        FakeQuicBackend            *raw2 = nullptr;
        t::SpaceEndpoint            other{make_fake(raw2)};
        qb::io::quic::backend_event told{qb::io::quic::backend_event::kind::connection_closed, 0, 0, 42, "bye", {}};
        told.connection_reason = qb::io::quic::disconnect_reason::application_close;
        told.code_space        = space::peer_application;
        ASSERT_TRUE(other.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        raw2->queued_events.push_back(told);
        other.poll();
        EXPECT_EQ(last(other), "0:1:42:" + is(space::peer_application));
    }
    {
        SCOPED_TRACE("a restart's closes for the peers: the listener close's code and space");
        FakeQuicBackend *raw = nullptr;
        t::SpaceEndpoint server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        qb::io::quic::backend_event listener{qb::io::quic::backend_event::kind::connection_closed, 0, 0, 7, "the listener closed", {}};
        listener.connection_reason = qb::io::quic::disconnect_reason::application_close;
        listener.code_space        = space::local_application;
        raw->queued_events.push_back(listener);
        raw->stats.active_connections = 1;
        server.poll(); // the listener's close told; peer 5's never reported
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        server.poll();
        std::string spelled;
        for (auto const &one : server.closes)
            spelled += (spelled.empty() ? "" : " ") + one;
        std::cout << "[  SPACE   ] a restart after a listener's close: " << spelled << '\n';
        ASSERT_GE(server.closes.size(), 2u) << spelled;
        EXPECT_EQ(server.closes[1], "5:1:7:" + is(space::local_application)) << "the close a restart made for peer 5";
    }
}

/**
 * @test A server with no connected peer, or with datagrams queued to its peers, is told its own close once
 */
TEST(QuicAdapterKill, AServerKilledWithNoPeerOrWithDatagramsQueuedIsToldItsOwnCloseOnce) {
    namespace t = quic_adapter_kill_test;
    {
        FakeQuicBackend *raw = nullptr;
        t::KilledServer  server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        ASSERT_TRUE(t::plant_the_kill(server));
        t::turns();
        EXPECT_EQ(server.closes, std::vector<t::told>{t::killed(0, 0)});
    }
    {
        t::counting_peer peer;
        ASSERT_TRUE(peer.bound);
        qb::io::quic::settings settings;
        settings.udp_tx_batch_size = 1;
        FakeQuicBackend *raw       = nullptr;
        t::KilledServer  server{make_fake(raw), settings};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        for (int i = 0; i < 3; ++i) {
            qb::io::quic::packet packet;
            packet.remote = peer.at();
            packet.payload.assign(8, std::byte{'s'});
            raw->queued_packets.push_back(std::move(packet));
        }
        server.poll(); // two flushes of one datagram each: its own packet drain, and the one after its batch (`connected`)
        ASSERT_TRUE(peer.reached(2));
        ASSERT_EQ(peer.count(), 2);
        ASSERT_TRUE(t::plant_the_kill(server));
        t::turns();
        EXPECT_EQ(server.closes, (std::vector<t::told>{t::killed(5, 0), t::killed(0, 0)}));
        t::turns();
        EXPECT_EQ(peer.after_a_quiet_wait(), 2) << "a queued datagram was written after the kill";
    }
}

/**
 * @test A handler that closes the server from the first peer's close is served the rest; one that listens again hears
 *       the remaining peers' closes, not the listener's, and the new listener serves
 * @brief Huly QB-1284: the closes are a snapshot of the peers connected when the kill came, told in place. close() under
 *        them changes nothing of what is told. A start that returns supersedes the endpoint's own untold close, as any
 *        start after a close does: told after it, it would read as the new listener's failure.
 */
TEST(QuicAdapterKill, AHandlerThatClosesOrListensAgainFromAPeersCloseIsServed) {
    namespace t = quic_adapter_kill_test;
    {
        std::unique_ptr<t::KilledServer> owner;
        t::KilledServer                 *server = nullptr;
        ASSERT_NE(t::a_server_with_two_peers(server, owner), nullptr);
        server->at_close = [](t::KilledServer &s, std::uint64_t id) {
            if (id == 5)
                s.close();
        };
        ASSERT_TRUE(t::plant_the_kill(*server));
        t::turns();
        EXPECT_EQ(server->closes, (std::vector<t::told>{t::killed(5, 1), t::killed(6, 0), t::killed(0, 0)}));
        EXPECT_FALSE(server->is_open());
    }
    {
        std::unique_ptr<t::KilledServer> owner;
        t::KilledServer                 *server = nullptr;
        auto *const                      raw    = t::a_server_with_two_peers(server, owner);
        ASSERT_NE(raw, nullptr);
        bool started_again = false;
        server->at_close   = [&started_again](t::KilledServer &s, std::uint64_t id) {
            if (id == 5)
                started_again = s.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "");
        };
        ASSERT_TRUE(t::plant_the_kill(*server));
        t::turns();
        EXPECT_TRUE(started_again);
        EXPECT_EQ(server->closes, (std::vector<t::told>{t::killed(5, 1), t::killed(6, 0)})) << "the superseded listener's close told";
        EXPECT_EQ(server->current_state(), State::listening);
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 7, 0, 0, "h3", {}});
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        const int read = raw->udp_datagrams;
        ASSERT_TRUE(t::a_datagram(peer, server->local_endpoint().port()));
        ASSERT_TRUE(qb::io::test::pump_until([&] { return raw->udp_datagrams > read; })) << "the new listener reads nothing";
        EXPECT_EQ(server->connected, (std::vector<std::uint64_t>{5, 6, 7})) << "the connection after the restart was not accepted";
        EXPECT_EQ(server->closes.size(), 2u);
    }
}

/**
 * @test A handler that destroys the server from the first peer's close is refused
 * @brief Huly QB-1284: the kill's closes are told under the endpoint's frames, as every close.
 */
TEST(QuicAdapterKillDeathTest, AHandlerThatDestroysTheServerFromTheFirstPeersCloseIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_kill_test;
    EXPECT_DEATH(([] {
                     std::unique_ptr<t::KilledServer> owner;
                     t::KilledServer                 *server = nullptr;
                     quic_adapter_lifetime_test::require(t::a_server_with_two_peers(server, owner) != nullptr, "two peers connected");
                     server->at_close = [&owner](t::KilledServer &, std::uint64_t) {
                         owner.reset();
                     };
                     quic_adapter_lifetime_test::require(t::plant_the_kill(*server), "the kill planted");
                     t::turns();
                     quic_adapter_lifetime_test::require(false, "the destruction stopped the process");
                 }()),
                 quic_adapter_lifetime_test::refused_cleanly());
}

/**
 * @test A client killed connects again: its next transport is read and told
 * @brief Huly QB-1284: the kill leaves the endpoint closed, its watcher stopped; a `connect()` binds a new socket and
 *        starts the watcher on it, as after any close.
 */
TEST(QuicAdapterKill, AClientKilledConnectsAgainAndItsNextTransportIsRead) {
    namespace t          = quic_adapter_kill_test;
    FakeQuicBackend *raw = nullptr;
    t::KilledClient  client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    ASSERT_TRUE(t::plant_the_kill(client));
    t::turns();
    ASSERT_EQ(client.closes.size(), 1u);
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_TRUE(client.is_open());
    raw->datagram_step = [raw] {
        raw->queued_events.push_back(
            {qb::io::quic::backend_event::kind::connection_closed,
             0,
             0,
             0,
             "the peer closed",
             {},
             qb::io::quic::disconnect_reason::application_close});
    };
    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init(AF_INET));
    ASSERT_TRUE(t::a_datagram(peer, client.local_endpoint().port()));
    ASSERT_TRUE(qb::io::test::pump_until([&] { return client.closes.size() == 2; })) << "the next transport was not read";
    EXPECT_EQ(client.closes[1].reason, qb::io::quic::disconnect_reason::application_close);
}

/**
 * @test EV_UNDEF and an ordinary readiness are no kill: the endpoint goes on reading
 * @brief Huly QB-1284: the kill is three bits on a stopped watcher; EV_UNDEF -- every bit, a disconnect() feeds it to an
 *        io object -- and EV_READ | EV_WRITE are readiness: nothing told, the watcher still serves the next datagram.
 */
TEST(QuicAdapterKill, EvUndefAndAnOrdinaryReadinessAreNoKill) {
    namespace t = quic_adapter_kill_test;
    for (const int fed : {static_cast<int>(EV_UNDEF), EV_READ | EV_WRITE}) {
        SCOPED_TRACE(fed == EV_UNDEF ? "EV_UNDEF" : "EV_READ | EV_WRITE");
        FakeQuicBackend *raw = nullptr;
        t::KilledClient  client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        auto *const watcher = t::door::watcher(client);
        ASSERT_NE(watcher, nullptr);
        watcher->feed_event(fed);
        t::turns();
        EXPECT_TRUE(client.closes.empty());
        EXPECT_TRUE(client.is_open());
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init(AF_INET));
        const int read = raw->udp_datagrams;
        ASSERT_TRUE(t::a_datagram(peer, client.local_endpoint().port()));
        EXPECT_TRUE(qb::io::test::pump_until([&] { return raw->udp_datagrams > read; })) << "the watcher stopped serving";
    }
}

/**
 * @test A backend that keeps the base's default tells no credit: the endpoint answers no value, not 0
 * @brief Huly QB-1284: 0 was one answer for two facts -- "none left" and "this backend does not tell" --, and a caller
 *        that waits for a raise at 0 (qbm-http's HTTP/3 client stops its pass there) waited for ever over a backend that
 *        keeps the default. No value now says the second; a backend that answers 0 is told 0; a connection that is not up
 *        reads 0 -- nothing can be opened there --, whatever the backend tells.
 */
TEST(QuicAdapterEndpoint, ABackendThatKeepsTheDefaultTellsNoCreditNotZero) {
    namespace t = quic_adapter_limit_test;
    {
        FakeQuicBackend *raw = nullptr;
        t::LimitEndpoint endpoint{make_fake(raw)};
        raw->keeps_default_credit = true;
        EXPECT_EQ(endpoint.bidirectional_streams_left(), std::optional<std::uint64_t>{0}) << "before a start";
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        EXPECT_FALSE(endpoint.bidirectional_streams_left().has_value()) << "a backend that keeps the default read as telling";
        EXPECT_FALSE(endpoint.unidirectional_streams_left().has_value());
        EXPECT_FALSE(endpoint.bidirectional_streams_left(7).has_value());
        endpoint.fail_transport_now();
        EXPECT_EQ(endpoint.bidirectional_streams_left(), std::optional<std::uint64_t>{0}) << "once its transport failed";
    }
    {
        FakeQuicBackend *raw = nullptr;
        t::LimitServer   server{make_fake(raw)};
        raw->keeps_default_credit = true;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        EXPECT_FALSE(server.bidirectional_streams_left(5).has_value()) << "a server's backend that keeps the default";
    }
    {
        FakeQuicBackend *raw = nullptr;
        t::LimitEndpoint endpoint{make_fake(raw)};
        raw->streams_left_answer = 0;
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        EXPECT_EQ(endpoint.bidirectional_streams_left(), std::optional<std::uint64_t>{0}) << "a backend that tells none left";
    }
}

namespace quic_adapter_stop_test {

using qb::io::test::EchoQuicProtocol;
using qb::io::test::EchoQuicStreamSession;

/// A server whose sessions echo, keeping what each peer's STOP_SENDING told it.
class StopHearingServer : public qb::io::async::quic::server<StopHearingServer, EchoQuicStreamSession> {
public:
    using server::server;
    std::vector<std::string> stops;

    void
    on(EchoQuicStreamSession &session) {
        session.switch_protocol<EchoQuicProtocol>(session);
    }
    void
    on(qb::io::async::quic::event::peer_stop_sending const &ev) {
        stops.push_back(std::to_string(ev.connection_id) + ":" + std::to_string(ev.id) + ":" + std::to_string(ev.error_code));
    }
};

/// A client that keeps what each peer's STOP_SENDING told it.
class StopHearingClient : public qb::io::async::quic::connector<StopHearingClient> {
public:
    using connector::connector;
    std::vector<std::string> stops;

    void
    on(qb::io::async::quic::event::peer_stop_sending const &ev) {
        stops.push_back(std::to_string(ev.connection_id) + ":" + std::to_string(ev.id) + ":" + std::to_string(ev.error_code));
    }
};

// The facades forward the peer's stop to an on() the program declares, and to nothing else: a program without one is a
// valid facade user (it compiles, and is told nothing), one with it is called (the case below) -- Huly QB-1284.
template <typename Program>
constexpr bool hears_a_peers_stop = requires(Program &program, qb::io::async::quic::event::peer_stop_sending const &ev) { program.on(ev); };
static_assert(!hears_a_peers_stop<qb::io::test::CallbackQuicServer>, "a facade user that declares no on(peer_stop_sending)");
static_assert(hears_a_peers_stop<StopHearingServer>, "a facade user that declares one");

qb::io::quic::backend_event
data_on(std::uint64_t connection, std::uint64_t stream, std::string const &text) {
    qb::io::quic::backend_event data;
    data.type          = qb::io::quic::backend_event::kind::stream_data;
    data.connection_id = connection;
    data.stream_id     = stream;
    for (const char c : text)
        data.payload.push_back(static_cast<std::byte>(c));
    return data;
}

} // namespace quic_adapter_stop_test

/**
 * @test A peer's STOP_SENDING reaches the program's on(), with its code; the stream's session stays registered and its
 *       peer's later data reaches the same session
 * @brief Huly QB-1284: the peer's stop is a fact of its own (`event::peer_stop_sending`): no `stream_closed`, nothing of
 *        the registry moves. A server facade over the fake: a peer's bidirectional stream 0 on connection 9 brings "ping"
 *        to its session; the peer's stop (0x77) is told to the program; the session is the same one, and "pong" reaches
 *        it. A client facade is told it too.
 */
TEST(QuicAdapterServer, APeersStopSendingReachesTheProgramAndTheStreamsSessionGoesOnReading) {
    namespace t              = quic_adapter_stop_test;
    FakeQuicBackend     *raw = nullptr;
    t::StopHearingServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    tell_connected(server, *raw, {9});
    raw->queued_events.push_back(t::data_on(9, 0, "ping"));
    server.poll();
    auto *const session = server.stream_session(9, 0);
    ASSERT_NE(session, nullptr) << "the peer's stream made no session";
    ASSERT_EQ(session->received, "ping");
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::peer_stop_sending, 9, 0, 0x77, {}, {}});
    server.poll();
    EXPECT_EQ(server.stops, std::vector<std::string>{"9:0:119"}) << "the program was not told the peer's stop with its code";
    EXPECT_EQ(server.stream_session(9, 0), session) << "the peer's stop let the stream's session go";
    raw->queued_events.push_back(t::data_on(9, 0, "pong"));
    server.poll();
    EXPECT_EQ(server.stream_session(9, 0), session);
    EXPECT_EQ(session->received, "pingpong") << "the peer's later data did not reach the same session";

    FakeQuicBackend     *craw = nullptr;
    t::StopHearingClient client{make_fake(craw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    craw->queued_events.push_back({qb::io::quic::backend_event::kind::peer_stop_sending, 0, 4, 0x78, {}, {}});
    client.poll();
    EXPECT_EQ(client.stops, std::vector<std::string>{"0:4:120"}) << "the client facade did not tell its program";
}

namespace quic_adapter_listener_told_test {

/// A server whose handler of peer 7's `connected` closes the endpoint, then fails its transport itself -- the class's own
/// error path -- before the drain tells that close; or makes the same two calls at the top level.
class CloseThenFail : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::string told;
    bool        from_a_handler = false;

    void
    close_then_fail() {
        close(3, "bye");
        told += " [close() returned]";
        fail_transport(9, "failed by its class");
        told += " [fail_transport() returned]";
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told += " +" + std::to_string(ev.connection_id);
        if (from_a_handler && ev.connection_id == 7)
            close_then_fail();
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += " -" + std::to_string(ev.connection_id);
    }
};

} // namespace quic_adapter_listener_told_test

/**
 * @test Connection 0's close is told once when close() and the class's own failed transport follow each other in a
 *       handler
 * @brief Huly QB-1284: fail_transport() took connection 0's close for told by the state -- `_server_role && _state ==
 *        closed` --, which close() under a dispatch sets before its close is told (the dispatch's drain tells it after
 *        the handler): the transport failed, the drain dropped the backend's close of connection 0, and connection 0's
 *        close was told 0 times. "Told" is now a fact recorded when the close is dispatched. A server with peers 5 and
 *        6; the handler of 7's `connected` calls close() then fail_transport(); and the same two calls at the top level.
 */
TEST(QuicAdapterServer, ListenersCloseIsToldOnceWhenCloseThenAFailedTransportFollowInAHandler) {
    namespace t = quic_adapter_listener_told_test;
    for (const bool from_a_handler : {true, false}) {
        SCOPED_TRACE(from_a_handler ? "from 7's handler" : "at the top level");
        FakeQuicBackend *raw = nullptr;
        t::CloseThenFail server{make_fake(raw)};
        raw->close_like_native = true; // close() queues connection_closed{0}, as the native listener does
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 6, 0, 0, "h3", {}});
        raw->stats.active_connections = 2;
        server.poll();
        if (from_a_handler) {
            server.from_a_handler = true;
            raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 7, 0, 0, "h3", {}});
            server.poll();
        } else
            server.close_then_fail();
        for (int i = 0; i < 3; ++i)
            server.poll();
        std::cout << "[  TOLD    ]" << server.told << '\n';
        std::size_t zeros = 0;
        for (std::size_t at = 0; (at = server.told.find(" -0", at)) != std::string::npos; at += 3)
            ++zeros;
        EXPECT_EQ(zeros, 1u) << "connection 0's close was not told once:" << server.told;
    }
}

namespace quic_adapter_order_test {

enum class act { close, fail, restart };

/// A server whose peers' closes are written down; the act ends them all.
class Ender : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::string told;
    act         how     = act::close;
    bool        armed   = false;
    bool        resumed = false;

    void
    end_them() {
        if (how == act::fail) {
            fail_transport(9, "failed by its class");
        } else {
            close(3, "bye");
            if (how == act::restart)
                resumed = listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "");
        }
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told += " +" + std::to_string(ev.connection_id);
        if (armed && ev.connection_id == 6) {
            armed = false;
            end_them();
        }
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        if (ev.connection_id != 0)
            told += " -" + std::to_string(ev.connection_id);
    }
};

} // namespace quic_adapter_order_test

/**
 * @test The peers the endpoint itself tells ended -- its class's failed transport, a restart -- are told in the order
 *       of their ids, whatever order they connected in
 * @brief Huly QB-1284: three peers told connected 7, 5, 6 over the fake; the handler of 6's `connected` ends them by
 *        each act: their closes are told 5, 6, 7. A close()'s peers are told by its backend, in the backend's order,
 *        which the endpoint keeps: the native backend's -- its table's, a hash table -- is held by quic-handshake's
 *        ThePeersAServersCloseEndsAreToldInTheOrderOfTheirIds.
 */
TEST(QuicAdapterServer, ThePeersOneActEndsAreToldInTheOrderOfTheirIds) {
    namespace t = quic_adapter_order_test;
    for (const auto how : {t::act::fail, t::act::restart}) {
        SCOPED_TRACE(how == t::act::fail ? "a failed transport" : "a restart");
        FakeQuicBackend *raw = nullptr;
        t::Ender         server{make_fake(raw)};
        raw->close_like_native = true;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        server.how   = how;
        server.armed = true;
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 7, 0, 0, "h3", {}});
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 6, 0, 0, "h3", {}});
        raw->stats.active_connections = 3;
        for (int i = 0; i < 4; ++i)
            server.poll();
        std::cout << "[  ORDER   ]" << server.told << '\n';
        EXPECT_NE(server.told.find(" -5 -6 -7"), std::string::npos) << "the peers' closes were not told 5, 6, 7:" << server.told;
    }
}

namespace quic_adapter_frame_suspension_test {

/// A coroutine that starts at once and stays suspended at its end: the test destroys it.
struct Task {
    struct promise_type {
        Task
        get_return_object() {
            return {std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_never
        initial_suspend() noexcept {
            return {};
        }
        std::suspend_always
        final_suspend() noexcept {
            return {};
        }
        void
        return_void() {}
        void
        unhandled_exception() {}
    };
    std::coroutine_handle<promise_type> handle;
};

/// A server whose coroutine takes the documented frame around the program's code and suspends under it -- an awaited
/// route.
class Routing : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;

    // Out of line: a coroutine whose start and destruction a caller sees can be given a frame on that caller's stack
    // (the allocation elided), where it reads as a handler's frame -- here, the allocation the program's would make.
    QB_NOINLINE Task
    route() {
        const handler_frame frame{*this};
        co_await std::suspend_always{};
    }
};

} // namespace quic_adapter_frame_suspension_test

/**
 * @test An endpoint destroyed while a coroutine holds one of its frames across a suspension is refused with the line
 *       that names the suspension
 * @brief Huly QB-1284: a frame held in a coroutine's frame across a `co_await`, the endpoint destroyed meanwhile from
 *        outside every handler and call -- a legitimate destruction --, stops the process as the frame ends; the line
 *        blamed a handler. The refusal reads the frame's place, off the thread's stack: its line names the suspension.
 *        The coroutine destroyed first, then the endpoint: clean.
 */
TEST(QuicAdapterLifetimeDeathTest, AFrameHeldAcrossASuspensionIsRefusedWithTheLineThatNamesIt) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_frame_suspension_test;
    {
        FakeQuicBackend *raw    = nullptr;
        auto             server = std::make_unique<t::Routing>(make_fake(raw));
        ASSERT_TRUE(server->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        const auto routed = server->route().handle;
        routed.destroy(); // the coroutine first: its frame ends while the endpoint lives
        server.reset();
    }
    EXPECT_DEATH(([] {
                     FakeQuicBackend *raw    = nullptr;
                     auto             server = std::make_unique<t::Routing>(make_fake(raw));
                     quic_adapter_lifetime_test::require(server->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""), "the server listens");
                     const auto routed = server->route().handle;
                     server.reset(); // from the top level, outside every handler and call
                     routed.destroy();
                 }()),
                 "a QUIC endpoint was destroyed while a coroutine held one of its frames across a suspension");
}

// =============================================================================
// HULY QB-1284: THE FRAMES THE ENDPOINT'S OWN FUNCTIONS HOLD ON A STACK SHARE ONE MARK
// =============================================================================

namespace quic_adapter_own_frame_test {

using quic_adapter_lifetime_test::a_client;
using quic_adapter_lifetime_test::DoomedByOneKind;
using quic_adapter_lifetime_test::DoomedClient;
using quic_adapter_lifetime_test::refused_cleanly;
using quic_adapter_lifetime_test::require;
using quic_adapter_lifetime_test::run_once;
using quic_adapter_lifetime_test::step;

/// The type the tests' door into an endpoint is defined for (`qb::io::async::quic::endpoint_test_peer`).
struct door_key {};

/// The endpoint's pointer to the mark of its outermost own frame on the stack, read through qb_test_private_member.h's
/// door, opened below.
struct stack_mark {
    using type = bool *qb::io::async::quic::endpoint::*;
};

/// An endpoint that dispatches an event from its own code, outside every call of it -- built in place, through the
/// wrapper the endpoint gives a derived class: named by its class, a class that overrides a handler hides it, and
/// its own `dispatch(event{...})` is that handler, bare --, and whose reap runs a step.
struct TellsFromItsOwnCode : DoomedByOneKind {
    using DoomedByOneKind::DoomedByOneKind;
    step at_reap;

    void
    tell_connected_now() {
        endpoint::dispatch(qb::io::async::quic::event::connected{0, "h3"});
    }

    /// Each of the endpoint's events, built in place and dispatched from the class's own code.
    void
    tell_now(qb::io::quic::backend_event::kind const which) {
        namespace event = qb::io::async::quic::event;
        using kinds     = qb::io::quic::backend_event::kind; // `kind` is the member that says which one runs the step
        switch (which) {
            case kinds::connected:
                return endpoint::dispatch(event::connected{0, "h3"});
            case kinds::connection_closed:
                return endpoint::dispatch(event::connection_closed{});
            case kinds::stream_started:
                return endpoint::dispatch(event::stream_started{});
            case kinds::stream_data:
                return endpoint::dispatch(event::stream_data{});
            case kinds::stream_data_acked:
                return endpoint::dispatch(event::stream_data_acked{});
            case kinds::stream_closed:
                return endpoint::dispatch(event::stream_closed{});
            case kinds::datagram:
                return endpoint::dispatch(event::datagram{});
            case kinds::stream_limit_raised:
                return endpoint::dispatch(event::stream_limit_raised{});
            case kinds::peer_stop_sending:
                return endpoint::dispatch(event::peer_stop_sending{});
        }
    }

protected:
    void
    after_dispatch_events() override {
        run_once(at_reap);
    }
};

/// An endpoint whose coroutine keeps a frame of it across a suspension -- the documented `handler_frame`, or a call's
/// scope --, and whose handler of `connected` runs a step.
class RoutesAcrossACall : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    step at_connected;

    QB_NOINLINE quic_adapter_frame_suspension_test::Task
                route(bool a_call) {
        if (a_call) {
            call_scope call{*this};
            co_await std::suspend_always{};
        } else {
            const handler_frame frame{*this};
            co_await std::suspend_always{};
        }
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        run_once(at_connected);
    }
};

} // namespace quic_adapter_own_frame_test
template struct qb::io::test::private_member_door<quic_adapter_own_frame_test::stack_mark, &qb::io::async::quic::endpoint::_own_frames>;

namespace qb::io::async::quic {
/// The door these cases run the program's code through, under each frame the endpoint's own functions hold where no call
/// of the endpoint puts it (the product declares the door and never defines it).
template <>
struct endpoint_test_peer<quic_adapter_own_frame_test::door_key> {
    using step = quic_adapter_own_frame_test::step;

    /// `program` under a call the endpoint makes itself: finished, or left to its destructor.
    static void
    under_its_own_call(endpoint &ep, step const &program, bool finished) {
        endpoint::own_call call{ep};
        program();
        if (finished)
            call.finish();
    }
    /// `program` under the packet drain's guard, where the code its packets run runs.
    static void
    under_its_packet_drain(endpoint &ep, step const &program) {
        endpoint::own_frame          frame{ep};
        endpoint::packet_drain_guard guard{ep, frame.frame, ep._backend.get(), false};
        program();
        guard.completed = true;
    }
    /// `program` under the event drain's guard, where the handlers of a batch run.
    static void
    under_its_event_drain(endpoint &ep, step const &program) {
        endpoint::own_frame               frame{ep};
        const endpoint::event_drain_guard guard{ep, frame.frame};
        program();
    }
    /// An event the caller names, told as the endpoint tells every event of its own.
    template <typename Event>
    static void
    tell_named(endpoint &ep, Event const &event) {
        endpoint::own_frame frame{ep};
        ep.tell(frame.frame, event);
    }
};
} // namespace qb::io::async::quic

/**
 * @test An endpoint destroyed under a call's scope the program opened is refused as the scope ends
 * @brief Huly QB-1284: `endpoint::call_scope` -- a layer's scope around its calls -- is a frame of the endpoint: at its
 *        end, `finish()` or its destructor, it reads its own mark before it takes the endpoint's count of calls back.
 *        Without that read both wrote into the freed endpoint: a heap-use-after-free under ASan.
 */
TEST(QuicAdapterLifetimeDeathTest, AnEndpointDestroyedUnderACallScopeTheProgramOpenedIsRefusedAsTheScopeEnds) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t          = quic_adapter_own_frame_test;
    const auto destroyed = [](bool finished) {
        std::unique_ptr<t::DoomedClient> client;
        t::a_client(client);
        {
            qb::io::async::quic::endpoint::call_scope layer{*client};
            client.reset(); // the layer's own work destroys its endpoint
            if (finished)
                layer.finish();
        }
        t::require(false, "the destruction stopped the process");
    };
    EXPECT_DEATH(destroyed(true), t::refused_cleanly()) << "finish()";
    EXPECT_DEATH(destroyed(false), t::refused_cleanly()) << "its destructor";
}

/**
 * @test An endpoint destroyed under a call it makes itself, under its packet drain's guard or under its event drain's
 *       guard, is refused at that frame's end, each alone
 * @brief Huly QB-1284: the three ends that read the endpoint after the program's code may have run under them -- a call
 *        the endpoint makes itself, the packet drain's guard, the event drain's guard -- read the mark of their frame
 *        first. Every handler and hook the endpoint runs is read at its own return before control reaches them, so no
 *        call of the endpoint reaches one of them first: the door runs the destruction under each alone. Without its
 *        read each wrote into the freed endpoint -- the count of calls, the drain's failure streak, the depth of
 *        drains: a heap-use-after-free under ASan.
 */
TEST(QuicAdapterLifetimeDeathTest, AnEndpointDestroyedUnderACallOrADrainGuardOfItsOwnIsRefusedAtThatFramesEnd) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_own_frame_test;
    using door  = qb::io::async::quic::endpoint_test_peer<t::door_key>;
    enum class frame { a_call_finished, a_call_left, the_packet_drain, the_event_drain };
    const auto destroyed_under = [](frame which) {
        std::unique_ptr<t::DoomedClient> client;
        t::a_client(client);
        auto         &ep      = static_cast<qb::io::async::quic::endpoint &>(*client);
        const t::step destroy = [&client] {
            client.reset();
        };
        switch (which) {
            case frame::a_call_finished:
                door::under_its_own_call(ep, destroy, true);
                break;
            case frame::a_call_left:
                door::under_its_own_call(ep, destroy, false);
                break;
            case frame::the_packet_drain:
                door::under_its_packet_drain(ep, destroy);
                break;
            case frame::the_event_drain:
                door::under_its_event_drain(ep, destroy);
                break;
        }
        t::require(false, "the destruction stopped the process");
    };
    EXPECT_DEATH(destroyed_under(frame::a_call_finished), t::refused_cleanly()) << "a call of its own, finished";
    EXPECT_DEATH(destroyed_under(frame::a_call_left), t::refused_cleanly()) << "a call of its own, left to its destructor";
    EXPECT_DEATH(destroyed_under(frame::the_packet_drain), t::refused_cleanly()) << "the packet drain's guard";
    EXPECT_DEATH(destroyed_under(frame::the_event_drain), t::refused_cleanly()) << "the event drain's guard";
}

/**
 * @test An endpoint destroyed from the handler of an event it was told by name, from one a derived class dispatches from
 *       its own code, and from its reap, is refused
 * @brief Huly QB-1284: every dispatch the endpoint makes goes through one door (`endpoint::tell()`), which takes the
 *        event by reference -- one the endpoint names runs its handler under the frame as one built in place does; a
 *        `dispatch(named)` written at a site bound the handler bare, around the frame. A class derived from the endpoint
 *        that dispatches an event of its own, built in place and outside every call, gets a frame of its own: the
 *        outermost of its stack. The reap (`after_dispatch_events()`) is read at its return as `drained()` is.
 */
TEST(QuicAdapterLifetimeDeathTest, AnEndpointDestroyedFromANamedEventsHandlerOrItsClassesOwnDispatchOrItsReapIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_own_frame_test;
    using door  = qb::io::async::quic::endpoint_test_peer<t::door_key>;
    enum class from { a_named_event, its_classes_own_dispatch, its_reap };
    const auto destroyed = [](from where) {
        FakeQuicBackend *raw = nullptr;
        auto             ep  = std::make_unique<t::TellsFromItsOwnCode>(make_fake(raw));
        t::require(ep->connect(qb::io::uri{"quic://127.0.0.1:4433"}), "the endpoint connects");
        const t::step destroy = [&ep] {
            ep.reset();
        };
        if (where == from::its_reap) {
            ep->at_reap = destroy;
            ep->poll();
        } else {
            ep->kind       = qb::io::quic::backend_event::kind::connected;
            ep->at_handler = destroy;
            if (where == from::a_named_event) {
                const qb::io::async::quic::event::connected named{0, "h3"};
                door::tell_named(*ep, named);
            } else
                ep->tell_connected_now();
        }
        t::require(false, "the handler was not told, or the destruction did not stop the process");
    };
    EXPECT_DEATH(destroyed(from::a_named_event), t::refused_cleanly()) << "an event told by name";
    EXPECT_DEATH(destroyed(from::its_classes_own_dispatch), t::refused_cleanly()) << "a derived class's own dispatch";
    EXPECT_DEATH(destroyed(from::its_reap), t::refused_cleanly()) << "after_dispatch_events()";
}

/**
 * @test Each of the endpoint's nine events a derived class dispatches from its own code runs under a frame
 * @brief Huly QB-1284: the wrapper the endpoint gives a derived class (`endpoint::dispatch(event{...})`, a member
 *        template) takes the endpoint's own events alone -- a type of the program's is left to the program's own
 *        `dispatch` --, and it takes each of the nine: a kind it did not take would reach the endpoint's own empty
 *        handler, called by its qualified name, and the class's handler would not run. One statement a kind: the
 *        class's handler destroys the endpoint, and the wrapper's frame refuses it.
 */
TEST(QuicAdapterLifetimeDeathTest, EachEventADerivedClassDispatchesFromItsOwnCodeRunsUnderAFrame) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t          = quic_adapter_own_frame_test;
    using kind           = qb::io::quic::backend_event::kind;
    const auto destroyed = [](kind which) {
        FakeQuicBackend *raw = nullptr;
        auto             ep  = std::make_unique<t::TellsFromItsOwnCode>(make_fake(raw));
        t::require(ep->connect(qb::io::uri{"quic://127.0.0.1:4433"}), "the endpoint connects");
        ep->kind       = which;
        ep->at_handler = [&ep] {
            ep.reset();
        };
        ep->tell_now(which);
        t::require(false, "the class's handler was not told, or the destruction did not stop the process");
    };
    for (const auto which :
         {kind::connected, kind::connection_closed, kind::stream_started, kind::stream_data, kind::stream_data_acked, kind::stream_closed,
          kind::datagram, kind::stream_limit_raised, kind::peer_stop_sending})
        EXPECT_DEATH(destroyed(which), t::refused_cleanly()) << "kind " << static_cast<int>(which);
}

/**
 * @test A frame a coroutine keeps across a suspension stands for no frame of the calls made meanwhile
 * @brief Huly QB-1284: the frames the endpoint's own functions hold share the mark of the outermost one on their stack,
 *        never a node of the chain of the frames the program built: a coroutine's `handler_frame`, or its call's scope,
 *        lives in the coroutine's frame, and the program may end that coroutine from a handler of a call made
 *        meanwhile. Read as the stack's mark, the node was read after the coroutine's frame was freed: a
 *        heap-use-after-free under ASan. The call goes on, and the endpoint is destroyed after it, clean.
 */
TEST(QuicAdapterLifetime, AFrameACoroutineKeepsStandsForNoFrameOfTheCallsMadeMeanwhile) {
    namespace t = quic_adapter_own_frame_test;
    for (const bool a_call : {false, true}) {
        SCOPED_TRACE(a_call ? "a call's scope kept across the suspension" : "a handler_frame kept across the suspension");
        FakeQuicBackend *raw    = nullptr;
        auto             server = std::make_unique<t::RoutesAcrossACall>(make_fake(raw));
        ASSERT_TRUE(server->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        const auto routed    = server->route(a_call).handle; // suspended under its frame
        bool       ended     = false;
        server->at_connected = [&] {
            routed.destroy(); // the program ends its coroutine under a call made meanwhile
            ended = true;
        };
        raw->queued_events.push_back(quic_adapter_lifetime_test::connected(5));
        raw->stats.active_connections = 1;
        server->poll();
        EXPECT_TRUE(ended) << "the handler was not told: the case proves nothing";
        EXPECT_NO_THROW(server->poll()) << "the endpoint did not go on";
        server.reset();
    }
}

/**
 * @test The endpoint holds no frame of its stack once its outermost call has returned or thrown
 * @brief Huly QB-1284: the outermost of the endpoint's own frames sets the endpoint's pointer to its mark, on the stack,
 *        and clears it at its end -- a call that returns, one that lets a held exception go on, a refused operation, a
 *        class's own drain and failed transport, a replaced backend, a close. Left set, the pointer named a dead
 *        frame: the next call read it, and the destructor wrote through it.
 */
TEST(QuicAdapterLifetime, TheEndpointHoldsNoFrameOfItsStackOnceItsOutermostCallReturnedOrThrew) {
    namespace t          = quic_adapter_own_frame_test;
    namespace h          = quic_adapter_held_test;
    FakeQuicBackend *raw = nullptr;
    h::HeldEndpoint  endpoint{make_fake(raw)};
    const auto       held = [&endpoint] {
        return static_cast<qb::io::async::quic::endpoint &>(endpoint).*qb::io::test::private_member<t::stack_mark>::pointer != nullptr;
    };
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_FALSE(held()) << "after connect()";

    bool under_a_handler = false;
    endpoint.on_data     = [&](h::HeldEndpoint &, qb::io::async::quic::event::stream_data const &) {
        under_a_handler = held();
    };
    raw->queued_events.push_back(h::data_event(0, 0, 'a'));
    endpoint.poll();
    EXPECT_TRUE(under_a_handler) << "a handler ran under no frame of the endpoint's own";
    EXPECT_FALSE(held()) << "after a poll() that told an event";

    endpoint.data_throws = {"", "handler boom"};
    raw->queued_events.push_back(h::data_event(0, 0, 'b'));
    EXPECT_EQ(h::what_poll_throws(endpoint), "handler boom");
    EXPECT_FALSE(held()) << "after a poll() that let a held exception go on";

    endpoint.send_stream_data(0, 0, std::string_view{"x"});
    EXPECT_FALSE(held()) << "after a send";
    raw->throw_on_data_send = true;
    EXPECT_ANY_THROW(endpoint.send_stream_data(0, 0, std::string_view{"x"}));
    EXPECT_FALSE(held()) << "after a send its backend refused";

    raw->queued_events.push_back(h::data_event(0, 0, 'c'));
    endpoint.drain_events_now();
    EXPECT_FALSE(held()) << "after a class's own drain";

    FakeQuicBackend *next = nullptr;
    endpoint.set_backend(make_fake(next));
    EXPECT_FALSE(held()) << "after a replaced backend";
    endpoint.fail_transport_now();
    EXPECT_FALSE(held()) << "after a class's own failed transport";
    endpoint.close();
    EXPECT_FALSE(held()) << "after close()";
}

namespace quic_adapter_failed_twice_test {

/// An endpoint that writes the connections it is told connected and closed, and fails its transport itself -- at the
/// top level, or once more from the handler of connection 0's close: a class's error path that runs after the failure
/// it reported.
class FailsTwice : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::string told;
    bool        again_from_the_close = false;

    void
    fail_now() {
        fail_transport(9, "failed by its class");
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told += " +" + std::to_string(ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += " -" + std::to_string(ev.connection_id);
        if (ev.connection_id == 0 && std::exchange(again_from_the_close, false)) {
            told += " [failed again]";
            fail_now();
        }
    }
};

/// How many times connection 0's close was told.
inline std::size_t
zeros(std::string const &told) {
    std::size_t n = 0;
    for (std::size_t at = 0; (at = told.find(" -0", at)) != std::string::npos; at += 3)
        ++n;
    return n;
}

} // namespace quic_adapter_failed_twice_test

/**
 * @test A transport failed a second time -- the class's own `fail_transport()` called again, at the top level or from
 *       the handler of connection 0's close -- tells connection 0's close once, on a server and on a client
 * @brief Huly QB-1284: nothing of a connection is told after its close. A second call queued connection 0's close
 *        again: that this close was told was recorded only for a close the backend reported -- a server's listener
 *        close, a client's connection close --, never for the close a failed transport queues itself, and nothing read
 *        that the transport had failed already (3.3.0 told the close at each call). A transport fails once: until a
 *        start returns, a failure after the first releases what it holds, tells nothing and moves no epoch. A server
 *        with peers 5 and 6, and a client, each failed, then failed again.
 */
TEST(QuicAdapterEndpoint, ATransportFailedTwiceTellsConnectionZerosCloseOnce) {
    namespace t = quic_adapter_failed_twice_test;
    for (const bool server_role : {true, false}) {
        for (const bool from_the_close : {false, true}) {
            std::string shape = server_role ? "a server" : "a client";
            shape += from_the_close ? ", failed again from connection 0's close" : ", failed again at the top level";
            SCOPED_TRACE(shape);
            FakeQuicBackend *raw = nullptr;
            t::FailsTwice    endpoint{make_fake(raw)};
            if (server_role) {
                ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
                raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
                raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 6, 0, 0, "h3", {}});
                raw->stats.active_connections = 2;
            } else {
                ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
                raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 0, 0, 0, "h3", {}});
            }
            endpoint.poll();
            endpoint.again_from_the_close = from_the_close;
            const auto epoch              = endpoint.transport_epoch();
            endpoint.fail_now();
            if (!from_the_close) {
                endpoint.told += " [failed again]";
                endpoint.fail_now();
            }
            for (int i = 0; i < 3; ++i)
                endpoint.poll();
            std::cout << "[  TWICE   ] " << shape << ":" << endpoint.told << '\n';
            EXPECT_EQ(t::zeros(endpoint.told), 1u) << "connection 0's close was not told once:" << endpoint.told;
            EXPECT_EQ(endpoint.told, server_role ? " +5 +6 -5 -6 -0 [failed again]" : " +0 -0 [failed again]");
            EXPECT_EQ(endpoint.transport_epoch(), epoch + 1) << "the epoch moved again: one transport, one end";
        }
    }
}

/**
 * @test A server that closed and listens again is told connection 0's close again when it then fails its transport
 * @brief Huly QB-1284: that the listener's close was told is a fact of one generation -- recorded where the backend's
 *        close of connection 0 is dispatched, cleared at each start. A server that closed (its listener's close told),
 *        listens again and fails its transport is told connection 0's close of the second generation: the first
 *        generation's fact, left standing, took it for told already. No case held the start's clearing. Over the fake,
 *        which reports a close() as the native backend does.
 */
TEST(QuicAdapterServer, AServerThatClosedListensAgainAndFailsIsToldConnectionZerosCloseAgain) {
    namespace t          = quic_adapter_failed_twice_test;
    FakeQuicBackend *raw = nullptr;
    t::FailsTwice    server{make_fake(raw)};
    raw->close_like_native = true; // close() queues connection_closed{0}, as the native listener does
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.close(3, "bye");
    for (int i = 0; i < 2; ++i)
        server.poll();
    ASSERT_EQ(t::zeros(server.told), 1u) << "the first generation's close was not told once:" << server.told;
    server.told += " [listens again]";
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.fail_now();
    for (int i = 0; i < 2; ++i)
        server.poll();
    std::cout << "[  AGAIN   ]" << server.told << '\n';
    EXPECT_EQ(server.told, " -0 [listens again] -0") << "no close of connection 0 for the second generation";
}

namespace quic_adapter_next_peer_test {

/// A server whose handler of peer 2's `connected` makes each call that takes no connection id -- connection 0, a
/// server's sole peer -- and writes what each did: the connection a stream was opened on, or what the open threw; the
/// connection the backend was asked to send on or to close.
class NextPeer : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    FakeQuicBackend         *raw = nullptr;
    std::string              told;
    std::vector<std::string> did;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told += " +" + std::to_string(ev.connection_id);
        if (ev.connection_id == 2)
            each_call_without_an_id();
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += " -" + std::to_string(ev.connection_id);
    }

private:
    template <typename Open>
    static std::string
    opened(Open &&open) {
        try {
            return "on " + std::to_string(open().connection_id());
        } catch (std::exception const &e) {
            return std::string("threw: ") + e.what();
        }
    }

    static std::string
    asked(bool reached, std::uint64_t connection_id) {
        return reached ? "to " + std::to_string(connection_id) : std::string("not asked");
    }

    void
    each_call_without_an_id() {
        did.push_back("open_bidirectional_stream() " + opened([this] { return open_bidirectional_stream(); }));
        did.push_back("open_unidirectional_stream() " + opened([this] { return open_unidirectional_stream(); }));
        const int sends = raw->send_stream_data_calls;
        send_stream_data(4, std::string_view{"x"});
        did.push_back("send_stream_data() " + asked(raw->send_stream_data_calls > sends, raw->sent_connection_id));
        const int datagrams = raw->send_datagram_calls;
        send_datagram(std::string_view{"x"});
        const bool datagram = raw->send_datagram_calls > datagrams;
        did.push_back("send_datagram() " + asked(datagram, raw->sent_datagram_connection_id));
        const int closes = raw->close_connection_calls;
        close_connection(0);
        did.push_back("close_connection(0) " + asked(raw->close_connection_calls > closes, raw->closed_connection_id));
    }
};

} // namespace quic_adapter_next_peer_test

/**
 * @test In the `connected` of a server's next peer, the calls without a connection id name no peer while a peer whose
 *       close comes later in the same batch is still listed
 * @brief Huly QB-1284: connection 0 names a server's sole peer, and a peer is one of its peers from its `connected` to
 *        its close. When peer 1's close and peer 2's handshake are read in one drain, qb's native backend tells the
 *        peers' closes last: the batch is `[connected 2][closed 1]` (quic-handshake's
 *        APeerWhoseHandshakeCompletesInTheDrainWhereAnotherPeerClosesIsToldConnectedFirst), and the endpoint keeps a
 *        backend's order. In 2's `connected` the server's peers are 1 and 2: the two opens throw, and the sends and the
 *        close are asked of connection 0 -- on a server with several peers, no connection. A batch that told 1's close
 *        first served peer 2. Name the peer by the id its `connected` carries.
 */
TEST(QuicAdapterServer, TheCallsWithoutAnIdInTheNextPeersConnectedNameNoPeerWhileAClosingPeerIsListed) {
    namespace t = quic_adapter_next_peer_test;
    for (const bool close_first : {false, true}) {
        SCOPED_TRACE(close_first ? "the batch [closed 1][connected 2]" : "the batch [connected 2][closed 1]");
        FakeQuicBackend *raw = nullptr;
        t::NextPeer      server{make_fake(raw)};
        server.raw = raw;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        tell_connected(server, *raw, {1});
        const qb::io::quic::backend_event connected_2{qb::io::quic::backend_event::kind::connected, 2, 0, 0, "h3", {}};
        qb::io::quic::backend_event       closed_1;
        closed_1.type              = qb::io::quic::backend_event::kind::connection_closed;
        closed_1.connection_id     = 1;
        closed_1.connection_reason = qb::io::quic::disconnect_reason::application_close;
        raw->queued_events.push_back(close_first ? closed_1 : connected_2);
        raw->queued_events.push_back(close_first ? connected_2 : closed_1);
        server.poll();
        std::string did;
        for (auto const &one : server.did)
            did += " | " + one;
        std::cout << "[  NEXT    ]" << server.told << " :: in 2's connected" << did << '\n';
        ASSERT_EQ(server.told, close_first ? " +1 -1 +2" : " +1 +2 -1");
        const std::string threw = "threw: Cannot open a QUIC stream on connection 0: the server has several peers";
        const auto        to    = close_first ? std::string("to 2") : std::string("to 0");

        const std::vector<std::string> expected{
            "open_bidirectional_stream() " + (close_first ? std::string("on 2") : threw),
            "open_unidirectional_stream() " + (close_first ? std::string("on 2") : threw),
            "send_stream_data() " + to,
            "send_datagram() " + to,
            "close_connection(0) " + to,
        };
        EXPECT_EQ(server.did, expected);
    }
}

namespace quic_adapter_peer_set_test {

/// A server whose program opens a stream on connection 0 -- a server's sole peer -- and writes what the open did.
class ZeroOpener : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::string told;

    std::string
    open_on_zero() {
        try {
            return "on " + std::to_string(open_bidirectional_stream().connection_id());
        } catch (std::exception const &e) {
            return std::string("threw: ") + e.what();
        }
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told += " +" + std::to_string(ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += " -" + std::to_string(ev.connection_id);
    }
};

} // namespace quic_adapter_peer_set_test

/**
 * @test An open on connection 0 names a server's sole peer, and is refused when it has none or several -- a peer told
 *       `connected` twice counted once
 * @brief Huly QB-1284: the endpoint keeps a server's peers as a set of ids, and the sole one by the XOR of the ids.
 *        None, one (told connected twice), two, then each one's close: the open names the sole peer or is refused
 *        with the message of its case.
 */
TEST(QuicAdapterServer, AnOpenOnConnectionZeroNamesTheSolePeerAndIsRefusedWithNoneOrSeveral) {
    namespace t          = quic_adapter_peer_set_test;
    FakeQuicBackend *raw = nullptr;
    t::ZeroOpener    server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    const std::string none    = "threw: Cannot open a QUIC stream: the server has no connected peer";
    const std::string several = "threw: Cannot open a QUIC stream on connection 0: the server has several peers";
    EXPECT_EQ(server.open_on_zero(), none);
    tell_connected(server, *raw, {7});
    tell_connected(server, *raw, {7}); // its `connected` told twice: one peer
    EXPECT_EQ(server.open_on_zero(), "on 7");
    tell_connected(server, *raw, {9});
    EXPECT_EQ(server.open_on_zero(), several);
    quic_adapter_generation_test::queue_close(*raw, 7, "seven ended");
    raw->stats.active_connections = 1;
    server.poll();
    EXPECT_EQ(server.open_on_zero(), "on 9");
    quic_adapter_generation_test::queue_close(*raw, 9, "nine ended");
    raw->stats.active_connections = 0;
    server.poll();
    EXPECT_EQ(server.open_on_zero(), none);
    EXPECT_EQ(server.told, " +7 +7 +9 -7 -9");
}

/**
 * @test The closes a server makes when it listens again come in the order of their ids, whatever the order its peers
 *       connected in, each once
 * @brief Huly QB-1284: a backend whose listener's close came without its connections' leaves them untold; the next
 *        start makes each one's close from the endpoint's peers (`take_out_previous_generation()`). The peers are a
 *        set now: the made closes are sorted where they are made. Peers 9, 3, 7 and 5 told connected in that order, 7's
 *        close carried twice by the batch the listener's close is in: 7's told first -- the batch's -- and once, then
 *        the made ones, 3, 5, 9.
 */
TEST(QuicAdapterServer, TheClosesAServerMakesWhenItListensAgainComeInTheOrderOfTheirIdsEachOnce) {
    quic_adapter_test::reset_quic_witnesses();
    FakeQuicBackend                                   *raw = nullptr;
    quic_adapter_generation_test::RestartingQuicServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    for (const std::uint64_t peer : {9u, 3u, 7u, 5u})
        quic_adapter_generation_test::queue_connected(*raw, peer);
    server.poll();
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         0,
         0,
         7,
         "listener closed",
         {},
         qb::io::quic::disconnect_reason::application_close});
    quic_adapter_generation_test::queue_close(*raw, 7, "seven ended");
    quic_adapter_generation_test::queue_close(*raw, 7, "seven ended");
    server.close_step = [](quic_adapter_generation_test::RestartingQuicServer &s) {
        static_cast<void>(s.listen_again());
    };
    server.poll();
    EXPECT_EQ(server.log, (std::vector<std::string>{
                              "connected 9", "connected 3", "connected 7", "connected 5", "closed 0 listener closed", "started again",
                              "closed 7 seven ended", "closed 3 ", "closed 5 ", "closed 9 "
                          }));
}

namespace quic_adapter_refresh_test {

/// A class written against 3.3.0 that makes the first step of a start itself, by the name 3.3.0 gave it, before it
/// starts again; it writes the connections it is told connected and closed.
struct StartsAgainItself : qb::io::async::quic::endpoint {
    using endpoint::endpoint;
    std::string told;

    void
    again() {
        refresh_native_backend_after_close();
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told += " +" + std::to_string(ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += " -" + std::to_string(ev.connection_id);
    }
};

} // namespace quic_adapter_refresh_test

/**
 * @test A class that calls refresh_native_backend_after_close(), 3.3.0's name, before it starts again still compiles,
 *       and starts again
 * @brief Huly QB-1284: the endpoint's protected `refresh_native_backend_after_close()` of 3.3.0 was gone, and a class
 *        derived from the endpoint that called it no longer compiled. The name is back and makes the first step of a
 *        start on a closed endpoint as it is today: a server whose listener's close came without its peers' is told
 *        each peer's close as the call ends, in the order of their ids, the epoch moves, and the listen() that follows
 *        tells none of them again. Not closed, the call does nothing.
 */
TEST(QuicAdapterServer, AClassThatRefreshesItsBackendAfterACloseBy330sNameStartsAgain) {
    namespace t              = quic_adapter_refresh_test;
    FakeQuicBackend     *raw = nullptr;
    t::StartsAgainItself server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    const auto listening = server.transport_epoch();
    server.again(); // not closed: nothing
    EXPECT_EQ(server.transport_epoch(), listening) << "the call moved the epoch of an endpoint that is not closed";

    raw->queued_events.push_back(quic_adapter_lifetime_test::connected(6));
    raw->queued_events.push_back(quic_adapter_lifetime_test::connected(5));
    raw->stats.active_connections = 2;
    server.poll();
    raw->queued_events.push_back(
        {qb::io::quic::backend_event::kind::connection_closed,
         0,
         0,
         7,
         "listener closed",
         {},
         qb::io::quic::disconnect_reason::application_close}); // the listener's close, without its peers'
    server.poll();
    ASSERT_EQ(server.told, " +6 +5 -0");

    const auto closed = server.transport_epoch();
    EXPECT_NO_THROW(server.again());
    EXPECT_EQ(server.told, " +6 +5 -0 -5 -6") << "the closes the step keeps were not told as it ended";
    EXPECT_NE(server.transport_epoch(), closed) << "the epoch did not move";

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    server.poll();
    EXPECT_EQ(server.told, " +6 +5 -0 -5 -6") << "the start that followed told a close again";
}

namespace quic_adapter_index_test {

/// A session of one's own that knows its stream id only: the registry keys it by the connection it was registered under.
class StreamOnly {
public:
    explicit StreamOnly(std::uint64_t stream_id) noexcept
        : _stream_id(stream_id) {}

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _stream_id;
    }

private:
    std::uint64_t _stream_id;
};

class Registry : public qb::io::async::quic::io_handler<Registry, StreamOnly> {};

/// The keys an index holds under a connection: chained by a close, or written since the last one.
template <typename Index>
std::size_t
listed_in(Index const &index, std::uint64_t connection_id) {
    std::size_t listed = 0;
    if (!index)
        return listed;
    for (auto const *at = index->chain_of(connection_id); at; at = at->next)
        listed += at->connection_id == connection_id;
    for (auto const *at = index->unchained; at != index->next_place; at = at->next ? at->next : at + 1)
        listed += at->connection_id == connection_id;
    return listed;
}

} // namespace quic_adapter_index_test

namespace qb::io::async::quic {
/// The door these cases read the registry's index through (the product declares it and never defines it).
template <>
struct io_handler_test_peer<quic_adapter_index_test::Registry> {
    using handler                      = io_handler<quic_adapter_index_test::Registry, quic_adapter_index_test::StreamOnly>;
    static constexpr std::size_t large = handler::qb_registry_::indexed_from_slots; ///< the slots of a large table
    /// The most sessions of a connection a close lets go by the index of a registry of so many sessions and slots.
    static std::size_t
    few(std::size_t slots, std::size_t sessions) {
        return (slots + 2 * sessions) / (handler::qb_registry_::slots_an_id + handler::qb_registry_::slots_a_key);
    }
    static bool
    indexed(handler const &h) {
        return h.qb_registry_._index != nullptr;
    }
    /// The keys a connection's close reads.
    static std::size_t
    listed(handler const &h, std::uint64_t connection_id) {
        return quic_adapter_index_test::listed_in(h.qb_registry_._index, connection_id);
    }
    /// The slots of the table the index was made for: as many chains.
    static std::size_t
    made_for(handler const &h) {
        return h.qb_registry_._index ? h.qb_registry_._index->slots : 0;
    }
    /// Whether the index has no place left: a key it is told of is listed nowhere.
    static bool
    full(handler const &h) {
        return h.qb_registry_._index && std::remove_cvref_t<decltype(h)>::qb_registry_::no_place_left_(h);
    }
};
} // namespace qb::io::async::quic

/**
 * @test A connection's close reads its own streams' entries, whatever the other connections hold
 * @brief Huly QB-1284: 4 096 connections x 10 streams. The first close walks the table, the second makes an index of the
 *        keys it holds, and from the third on a close reads the 10 stream ids the index lists for its connection --
 *        another connection's, which still names a stream that left, are not read, nor made again --, and clears its
 *        sessions. A session put in through sessions() makes the index's count differ: that close clears it with the
 *        others, and makes the index again (the stream that left is no longer listed).
 */
TEST(QuicRegistryIndex, AConnectionsCloseReadsItsOwnStreamsWhateverTheOthersHold) {
    using door = qb::io::async::quic::io_handler_test_peer<quic_adapter_index_test::Registry>;
    quic_adapter_index_test::Registry registry;
    constexpr std::uint64_t           connections = 4096, streams = 10;
    for (std::uint64_t c = 1; c <= connections; ++c)
        for (std::uint64_t s = 0; s < streams; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    std::size_t held = connections * streams;
    ASSERT_EQ(registry.session_count(), held);
    const auto close = [&](std::uint64_t connection_id) {
        registry.clearSessions(connection_id);
        held -= streams;
        EXPECT_EQ(registry.session_count(), held);
        for (std::uint64_t s = 0; s < streams; ++s)
            EXPECT_EQ(registry.session(connection_id, 4 * s), nullptr);
    };
    EXPECT_FALSE(door::indexed(registry)) << "a registry that closed no connection keeps an index";
    close(4);
    EXPECT_FALSE(door::indexed(registry));
    close(5);
    ASSERT_TRUE(door::indexed(registry));
    EXPECT_EQ(door::listed(registry, 5), 0u);

    ASSERT_EQ(door::listed(registry, 2), streams);
    registry.unregisterSession(2, 0); // its id stays listed until its connection closes
    --held;
    ASSERT_EQ(door::listed(registry, 2), streams);
    const auto read = door::listed(registry, 7);
    std::cout << "[  COUNT   ] " << connections << " connections x " << streams << " streams: connection 7's close reads " << read
              << " stream ids, against " << registry.session_count() << " sessions in the table\n";
    EXPECT_EQ(read, streams);
    close(7);
    EXPECT_NE(registry.session(8, 4), nullptr);
    EXPECT_EQ(door::listed(registry, 7), 0u);
    EXPECT_EQ(door::listed(registry, 2), streams) << "the close read the other connections' entries: it made the index again";

    registry.sessions().emplace(qb::io::async::quic::stream_key{9, 1000}, std::make_shared<quic_adapter_index_test::StreamOnly>(1000));
    ++held;
    registry.clearSessions(9);
    held -= streams + 1;
    EXPECT_EQ(registry.session(9, 1000), nullptr) << "a session put in through sessions() survived its connection's close";
    EXPECT_EQ(registry.session(9, 4), nullptr);
    EXPECT_EQ(door::listed(registry, 2), streams - 1) << "the index was not made again";
    EXPECT_EQ(registry.session_count(), held);
    close(10);
    EXPECT_EQ(door::listed(registry, 2), streams - 1);
}

/**
 * @test A session put in through sessions() that leaves through the registry leaves the closes right
 * @brief Huly QB-1284: the index never heard of it: the session's leaving counts one it holds, the count is no longer
 *        the table's size -- it wraps when every other session had left --, and the next close makes the index again.
 */
TEST(QuicRegistryIndex, ASessionPutInThroughSessionsLeavesThroughTheRegistry) {
    using door = qb::io::async::quic::io_handler_test_peer<quic_adapter_index_test::Registry>;
    using qb::io::async::quic::stream_key;
    using quic_adapter_index_test::StreamOnly;
    quic_adapter_index_test::Registry registry;
    registry.sessions().rehash(door::large);
    for (std::uint64_t c = 1; c <= 4; ++c)
        ASSERT_NE(registry.registerSession(c, 0), nullptr);
    registry.clearSessions(1);
    registry.clearSessions(2);
    ASSERT_TRUE(door::indexed(registry));
    registry.unregisterSession(3, 0);
    registry.unregisterSession(4, 0);
    ASSERT_EQ(registry.session_count(), 0u);
    registry.sessions().emplace(stream_key{5, 0}, std::make_shared<StreamOnly>(0));
    registry.unregisterSession(5, 0);
    EXPECT_EQ(registry.session_count(), 0u);
    for (std::uint64_t s = 0; s < 3; ++s)
        ASSERT_NE(registry.registerSession(6, 4 * s), nullptr);
    ASSERT_NE(registry.registerSession(7, 0), nullptr);
    registry.sessions().emplace(stream_key{6, 100}, std::make_shared<StreamOnly>(100));
    registry.unregisterSession(6, 100);
    registry.sessions().emplace(stream_key{6, 104}, std::make_shared<StreamOnly>(104));
    registry.clearSessions(6);
    EXPECT_EQ(registry.session_count(), 1u) << "a session of the closed connection is left";
    EXPECT_NE(registry.session(7, 0), nullptr);
    registry.clearSessions(7);
    EXPECT_EQ(registry.session_count(), 0u);
}

/**
 * @test An index with no place left is made again by the next close
 * @brief Huly QB-1284: an admission writes its key in a free place of the index and makes none: once every place is
 *        taken -- by streams that left on connections still open -- a session admitted is listed nowhere, while the
 *        count is the table's size again: as many were taken out through sessions(). The close of its connection clears it with that
 * connection's other sessions, and no other connection's, and makes the index again.
 */
TEST(QuicRegistryIndex, AnIndexWithNoPlaceLeftIsMadeAgainByTheNextClose) {
    using door = qb::io::async::quic::io_handler_test_peer<quic_adapter_index_test::Registry>;
    quic_adapter_index_test::Registry registry;
    registry.sessions().rehash(door::large);
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    registry.clearSessions(1);
    registry.clearSessions(2);
    ASSERT_TRUE(door::indexed(registry));
    std::uint64_t stream = 1000;
    for (std::uint64_t c = 100; c < 100 + door::large && !door::full(registry); ++c) {
        ASSERT_NE(registry.registerSession(c, 0), nullptr);
        registry.clearSessions(c); // by the index: it serves a close between two of these runs
        for (std::size_t i = 0; i < 16 && !door::full(registry); ++i, stream += 4) {
            ASSERT_NE(registry.registerSession(3, stream), nullptr);
            registry.unregisterSession(3, stream);
        }
    }
    ASSERT_TRUE(door::full(registry));
    ASSERT_NE(registry.registerSession(5, 100), nullptr);
    ASSERT_NE(registry.registerSession(6, 200), nullptr);
    EXPECT_EQ(door::listed(registry, 5), 4u) << "the case needs a session the index does not list";
    EXPECT_EQ(registry.sessions().erase({7, 0}) + registry.sessions().erase({7, 4}), 2u);
    registry.clearSessions(5);
    EXPECT_EQ(registry.session(5, 100), nullptr) << "the session the index does not list survived its connection's close";
    for (std::uint64_t s = 0; s < 4; ++s)
        EXPECT_EQ(registry.session(5, 4 * s), nullptr);
    EXPECT_EQ(registry.session_count(), 5u * 4u + 1u - 2u) << "the close cleared another connection's entries";
    EXPECT_FALSE(door::full(registry)) << "the close did not make the index again";
    EXPECT_EQ(door::listed(registry, 6), 5u);
    EXPECT_EQ(door::listed(registry, 3), 4u) << "streams that left are listed in an index made again";
    registry.clearSessions(6);
    EXPECT_EQ(registry.session_count(), 4u * 4u - 2u);
}

/**
 * @test A registry keeps an index only where its closes gain by it
 * @brief Huly QB-1284: a table of few slots is walked: no close there makes an index, however many follow. In a large
 *        table, a connection that holds many sessions for the table's size is let go in place, and leaves no index: one
 *        that was kept is dropped. A connection of more sessions than a close holds on its stack goes by the index too.
 */
TEST(QuicRegistryIndex, ARegistryKeepsAnIndexOnlyWhereItsClosesGainByIt) {
    using door      = qb::io::async::quic::io_handler_test_peer<quic_adapter_index_test::Registry>;
    const auto open = [](quic_adapter_index_test::Registry &registry, std::uint64_t connection_id, std::uint64_t streams) {
        for (std::uint64_t s = 0; s < streams; ++s)
            ASSERT_NE(registry.registerSession(connection_id, 4 * s), nullptr);
    };
    quic_adapter_index_test::Registry small;
    for (std::uint64_t c = 1; c <= door::large / 8; ++c)
        open(small, c, 1);
    ASSERT_LT(small.sessions().bucket_count(), door::large);
    for (std::uint64_t c = 1; c <= 8; ++c) {
        small.clearSessions(c);
        EXPECT_FALSE(door::indexed(small));
    }
    EXPECT_EQ(small.session_count(), door::large / 8 - 8);

    quic_adapter_index_test::Registry large;
    large.sessions().rehash(4096);
    const auto  slots = large.sessions().bucket_count();
    std::size_t few   = 1;
    while (few + 1 <= door::few(slots, few + 2))
        ++few;
    ASSERT_GT(few, 64u); // the ids a close holds on its stack
    open(large, 1, 1);
    struct step {
        std::uint64_t streams;
        bool          kept; ///< whether the registry holds an index after the close
    };
    const step    steps[] = {{few + 1, false}, {few + 1, false}, {few, false},     // the walk
                             {few, true},                                          // the index made
                             {few, true},                                          // and read
                             {few + 1, false}, {few, false},     {few + 1, false}, // not made for so many, and tried again after two walks
                             {few, false},     {few, false},     {few, true}};
    std::uint64_t connection_id = 2;
    for (auto const &[streams, kept] : steps) {
        open(large, connection_id, streams);
        large.clearSessions(connection_id);
        EXPECT_EQ(large.session_count(), 1u) << "connection " << connection_id;
        EXPECT_EQ(door::indexed(large), kept) << "connection " << connection_id;
        ++connection_id;
    }
}

/**
 * @test An index is made again once its table has other slots
 * @brief Huly QB-1284: it has as many chains as the table had slots: read on in a table that grew, each chain would hold
 *        more and more connections' keys. The close that finds the table grown makes it again, when it served one before.
 */
TEST(QuicRegistryIndex, AnIndexIsMadeAgainOnceItsTableGrew) {
    using door = qb::io::async::quic::io_handler_test_peer<quic_adapter_index_test::Registry>;
    quic_adapter_index_test::Registry registry;
    registry.sessions().rehash(door::large);
    for (std::uint64_t c = 1; c <= 8; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    for (std::uint64_t c = 1; c <= 3; ++c)
        registry.clearSessions(c); // the walk, the index made, the first close it serves
    const auto slots = registry.sessions().bucket_count();
    ASSERT_EQ(door::made_for(registry), slots);
    registry.sessions().rehash(4 * slots);
    registry.clearSessions(4);
    EXPECT_GE(registry.sessions().bucket_count(), 4 * slots);
    EXPECT_EQ(door::made_for(registry), registry.sessions().bucket_count());
    EXPECT_EQ(registry.session_count(), 4u * 4u);
}

/**
 * @test An index that serves no close is made ever more rarely
 * @brief Huly QB-1284: connections that go through many streams between two closes leave an index more keys to read than
 *        the table has slots to walk: the close walks, and drops it. It is made again after two walks, four, up to 64,
 *        the close that drops it being one more: 200 such closes make it eight times, where every other one would.
 */
TEST(QuicRegistryIndex, AnIndexThatServesNoCloseIsMadeEverMoreRarely) {
    using door = qb::io::async::quic::io_handler_test_peer<quic_adapter_index_test::Registry>;
    quic_adapter_index_test::Registry registry;
    registry.sessions().rehash(door::large);
    ASSERT_NE(registry.registerSession(1, 0), nullptr);
    std::vector<std::uint64_t> made;
    for (std::uint64_t c = 2; c < 202; ++c) {
        for (std::uint64_t s = 0; s < door::large / 8; ++s) {
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
            registry.unregisterSession(c, 4 * s);
        }
        ASSERT_NE(registry.registerSession(c, 4000), nullptr);
        registry.clearSessions(c);
        ASSERT_EQ(registry.session_count(), 1u);
        if (door::indexed(registry))
            made.push_back(c - 1);
    }
    EXPECT_EQ(made, (std::vector<std::uint64_t>{2, 5, 10, 19, 36, 69, 134, 199}));
}

namespace quic_adapter_close_test {

struct Registry;

/// A session of qb's own base whose destruction runs what the case handed its registry, once: the destructor a
/// connection's close runs when the registry let the session go as its last owner -- the program's code.
struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() noexcept;
};

struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {
    std::function<void(Session &)> on_destroyed; ///< run by the first session destroyed after it is set, then cleared

    /// The sessions let go while what they read of the registry lives: a case that failed leaves some.
    ~Registry() {
        on_destroyed = nullptr;
        clearSessions();
    }

    /// Data for a stream, fed as a facade of one's own feeds it: a stream the cap refuses is remembered as ended.
    void
    feed(std::uint64_t connection_id, std::uint64_t stream_id) {
        qb::io::async::quic::event::stream_data data;
        data.connection_id = connection_id;
        data.id            = stream_id;
        data.payload       = "data";
        static_cast<void>(feed_stream_data(data));
    }
};

inline Session::~Session() noexcept {
    if (auto act = std::exchange(server().on_destroyed, nullptr))
        act(*this);
}

} // namespace quic_adapter_close_test

namespace qb::io::async::quic {
/// The door these cases read the registry's index through (the product declares it and never defines it).
template <>
struct io_handler_test_peer<quic_adapter_close_test::Registry> {
    using handler                      = io_handler<quic_adapter_close_test::Registry, quic_adapter_close_test::Session>;
    static constexpr std::size_t large = handler::qb_registry_::indexed_from_slots; ///< the slots of a large table
    static bool
    indexed(handler const &h) {
        return h.qb_registry_._index != nullptr;
    }
    static std::size_t
    listed(handler const &h, std::uint64_t connection_id) {
        return quic_adapter_index_test::listed_in(h.qb_registry_._index, connection_id);
    }
    /// Whether the index has no place left: a key it is told of is listed nowhere.
    static bool
    full(handler const &h) {
        return h.qb_registry_._index && std::remove_cvref_t<decltype(h)>::qb_registry_::no_place_left_(h);
    }
};
} // namespace qb::io::async::quic

namespace quic_adapter_close_test {

using door = qb::io::async::quic::io_handler_test_peer<Registry>;

/// The closes of a connection, each case run through both: in place, in a table of few slots; and by the index of a
/// table made large, which two closes made.
struct QuicRegistryClose : public ::testing::TestWithParam<bool> {
    Registry registry;

    void
    SetUp() override {
        if (!GetParam())
            return;
        registry.sessions().rehash(8 * door::large);
        for (std::uint64_t c = 901; c <= 902; ++c) {
            ASSERT_NE(registry.registerSession(c, 0), nullptr);
            registry.clearSessions(c);
        }
        ASSERT_TRUE(door::indexed(registry));
        ASSERT_EQ(registry.session_count(), 0u);
    }
    void
    open(std::uint64_t first, std::uint64_t last, std::uint64_t streams) {
        for (std::uint64_t c = first; c <= last; ++c)
            for (std::uint64_t s = 0; s < streams; ++s)
                ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
    }
    /// The sessions the registry holds of a connection.
    [[nodiscard]] std::size_t
    held(std::uint64_t connection_id) {
        std::size_t count = 0;
        for (auto const &[key, session] : registry.sessions())
            count += key.connection_id == connection_id;
        return count;
    }
    /// The keys listed under a connection -- none in a table of few slots, which has no index.
    void
    expect_listed(std::uint64_t connection_id, std::size_t keys) {
        EXPECT_EQ(door::indexed(registry), GetParam());
        EXPECT_EQ(door::listed(registry, connection_id), GetParam() ? keys : 0u) << "connection " << connection_id;
    }
};

INSTANTIATE_TEST_SUITE_P(Tables, QuicRegistryClose, ::testing::Bool(),
                         [](auto const &param) { return std::string{param.param ? "ByTheIndex" : "InPlace"}; });

} // namespace quic_adapter_close_test

using quic_adapter_close_test::QuicRegistryClose;

/**
 * @test The close that walks a large table clears the ended streams and the sessions taken out of its connection
 * @brief Huly QB-1284: the first close in a table of many slots goes by no index: it reads each table whole, and leaves
 *        another connection's entries.
 */
TEST(QuicRegistryWalk, TheFirstCloseOfALargeTableClearsEveryTable) {
    using namespace quic_adapter_close_test;
    Registry registry;
    registry.sessions().rehash(door::large);
    for (std::uint64_t c = 1; c <= 2; ++c) {
        for (std::uint64_t s = 0; s < 3; ++s)
            ASSERT_NE(registry.registerSession(c, 4 * s), nullptr);
        registry.unregisterSession(c, 0);
        registry.set_max_sessions(1);
        registry.feed(c, 200);
        registry.set_max_sessions(0);
    }
    ASSERT_EQ(registry.__taken_out_count__(), 2u);
    ASSERT_TRUE(registry.__is_ended_stream__(1, 200));
    ASSERT_FALSE(door::indexed(registry));
    registry.clearSessions(1);
    EXPECT_FALSE(door::indexed(registry)) << "the close went by an index: the case proves nothing";
    EXPECT_EQ(registry.session_count(), 2u);
    EXPECT_EQ(registry.__taken_out_count__(), 1u) << "a session taken out for a connection that is gone was kept";
    EXPECT_FALSE(registry.__is_ended_stream__(1, 200)) << "a stream of a connection that is gone stays remembered as ended";
    EXPECT_TRUE(registry.__is_ended_stream__(2, 200)) << "the close cleared another connection's entries";
}

/**
 * @test A session admitted under a close within another connection's close outlives the first
 * @brief Huly QB-1284: a destructor the close of a connection runs closes a second one, whose destructor admits sessions
 *        of the first: they are not of those the first close found. That one walks the table, in place, whether the
 *        second did as well or, in a large table, made an index.
 */
TEST(QuicRegistryWalk, TheSessionsAdmittedUnderACloseWithinAnotherOutliveBoth) {
    using namespace quic_adapter_close_test;
    for (const bool by_the_index : {false, true}) {
        SCOPED_TRACE(by_the_index ? "the second close by an index" : "both in place");
        Registry registry;
        registry.sessions().rehash(by_the_index ? door::large : door::large / 4);
        const auto slots = registry.sessions().bucket_count();
        for (std::uint64_t s = 0; s < 4; ++s)
            ASSERT_NE(registry.registerSession(1, 4 * s), nullptr);
        ASSERT_NE(registry.registerSession(2, 0), nullptr);
        ASSERT_NE(registry.registerSession(3, 0), nullptr);
        registry.on_destroyed = [&](Session &) {
            registry.clearSessions(3); // in place: counted, it lets the next close of a large table make an index
            registry.on_destroyed = [&](Session &) {
                for (std::uint64_t s = 0; s < 40; ++s)
                    ASSERT_NE(registry.registerSession(1, 100 + 4 * s), nullptr);
            };
            registry.clearSessions(2);
            EXPECT_EQ(door::indexed(registry), by_the_index);
        };
        registry.clearSessions(1);
        EXPECT_FALSE(registry.on_destroyed);
        EXPECT_EQ(registry.sessions().bucket_count(), slots) << "the table grew: the case proves nothing";
        for (std::uint64_t s = 0; s < 4; ++s)
            EXPECT_EQ(registry.session(1, 4 * s), nullptr);
        EXPECT_EQ(registry.session_count(), 40u) << "a session admitted under the closes was let go by the first";
    }
}

/**
 * @test A connection's close leaves no entry of it behind, whatever the destructors it runs put back
 * @brief Huly QB-1284: the close takes the connection's ids off the index, then lets its sessions go; a destructor that
 *        takes a sibling out of the registry (its stream still ours: kept taken out), admits a stream and takes it out,
 *        or ends one, lists the closed connection again. Connection ids never come back on a server: each such close
 *        left an entry for good, and the second one a session taken out and a stream remembered as ended for a
 *        connection that is gone. The close reads what was listed under its connection meanwhile, clears it, and leaves
 *        the index holding nothing of the connection.
 */
TEST_P(QuicRegistryClose, LeavesNoEntryOfItsConnectionWhateverItsDestructorsPutBack) {
    open(1, 4, 4);

    registry.on_destroyed = [this](quic_adapter_close_test::Session &) {
        registry.unregisterSession(1, 12);
        registry.unregisterSession(1, 0);
    };
    registry.clearSessions(1);
    EXPECT_FALSE(registry.on_destroyed) << "no session of the connection was destroyed by its close";
    EXPECT_EQ(held(1), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), 0u);
    expect_listed(1, 0);

    registry.on_destroyed = [this](quic_adapter_close_test::Session &) {
        ASSERT_NE(registry.registerSession(2, 100), nullptr); // a stream of its own connection, admitted
        registry.unregisterSession(2, 100);                   // and taken out: its stream still ours
        registry.set_max_sessions(1);                         // another one refused at its first data: remembered as ended
        registry.feed(2, 200);
        registry.set_max_sessions(0);
    };
    registry.clearSessions(2);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(held(2), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), 0u) << "a session taken out for a connection that is gone was kept";
    EXPECT_FALSE(registry.__is_ended_stream__(2, 200)) << "a stream of a connection that is gone stays remembered as ended";
    expect_listed(2, 0);

    // The same, the destructor closing another connection after: that close reads what was listed before it.
    registry.on_destroyed = [this](quic_adapter_close_test::Session &) {
        ASSERT_NE(registry.registerSession(3, 100), nullptr);
        registry.unregisterSession(3, 100);
        registry.clearSessions(4);
    };
    registry.clearSessions(3);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(registry.__taken_out_count__(), 0u) << "a session taken out for a connection that is gone was kept";
    expect_listed(3, 0);
    expect_listed(4, 0);
    EXPECT_EQ(registry.session_count(), 0u);
}

/**
 * @test A session a destructor admits on a connection while it closes outlives that close
 * @brief Huly QB-1284: the close lets go the sessions the connection held when it began; one admitted under the
 *        connection by a destructor it runs stays registered, and an index lists it -- the next close of that connection
 *        id, or clearSessions(), lets it go. The table grows under the close: the rest of its sessions are found again.
 *        One admitted for a stream the close let go is a new session too, however often that stream was listed.
 */
TEST_P(QuicRegistryClose, LeavesTheSessionsItsDestructorsAdmit) {
    open(1, 1, 4);
    open(2, 2, 2);
    registry.on_destroyed = [this](quic_adapter_close_test::Session &) {
        for (std::uint64_t s = 0; s < 40; ++s) // more than the table's slots, in the small one
            ASSERT_NE(registry.registerSession(1, 100 + 4 * s), nullptr);
    };
    registry.clearSessions(1);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(held(1), 40u) << "a session admitted during the close was let go, or one of before it left";
    for (std::uint64_t s = 0; s < 4; ++s)
        EXPECT_EQ(registry.session(1, 4 * s), nullptr);
    for (std::uint64_t s = 4; s < 40; ++s)
        registry.unregisterSession(1, 100 + 4 * s);
    expect_listed(1, 40 + 36); // the streams that left are listed until the close, as sessions taken out too
    registry.clearSessions(1);
    EXPECT_EQ(held(1), 0u) << "the next close of the connection left some registered";
    expect_listed(1, 0);
    EXPECT_EQ(held(2), 2u);

    // A stream registered, taken out and registered again, then once more by its session's own destructor.
    ASSERT_NE(registry.registerSession(3, 0), nullptr);
    registry.unregisterSession(3, 0);
    ASSERT_NE(registry.registerSession(3, 0), nullptr);
    registry.unregisterSession(3, 0);
    ASSERT_NE(registry.registerSession(3, 0), nullptr);
    void const *admitted  = nullptr;
    registry.on_destroyed = [&](quic_adapter_close_test::Session &) {
        admitted = registry.registerSession(3, 0);
    };
    registry.clearSessions(3);
    EXPECT_FALSE(registry.on_destroyed);
    ASSERT_NE(admitted, nullptr);
    EXPECT_EQ(registry.session(3, 0), admitted) << "the session admitted during the close was let go by it";
    registry.clearSessions(3);
    EXPECT_EQ(held(3), 0u);
}

/**
 * @test A connection's close leaves the sessions admitted for it under the close of another
 * @brief Huly QB-1284: a destructor closes another connection, and a destructor of that close admits sessions of the
 *        first: they were admitted during both, and outlive both.
 */
TEST_P(QuicRegistryClose, LeavesTheSessionsAdmittedUnderACloseItsDestructorsMake) {
    open(1, 3, 3);
    std::size_t admitted  = 0;
    registry.on_destroyed = [&](quic_adapter_close_test::Session &) {
        registry.on_destroyed = [&](quic_adapter_close_test::Session &) {
            for (std::uint64_t s = 0; s < 16; ++s)
                admitted += registry.registerSession(1, 1000 + 4 * s) != nullptr;
        };
        registry.clearSessions(2);
    };
    registry.clearSessions(1);
    EXPECT_FALSE(registry.on_destroyed);
    ASSERT_EQ(admitted, 16u);
    EXPECT_EQ(held(1), 16u) << "sessions admitted under the inner close were let go by the outer";
    EXPECT_EQ(held(2), 0u);
    registry.clearSessions(1);
    EXPECT_EQ(held(1), 0u);
    EXPECT_EQ(registry.session_count(), 3u);
}

/**
 * @test A connection's close clears what its destructors list between another connection's admission and its close
 * @brief Huly QB-1284: a destructor admits a session on a connection of its own -- the first key listed since the close
 *        began --, then one of the closing connection, taken out, and closes the first: that close gives its place back,
 *        and the next free place is the one it was. The close under way counts it, and clears what was listed between.
 */
TEST_P(QuicRegistryClose, ClearsWhatItsDestructorsListBeforeTheyCloseAnotherConnection) {
    open(1, 2, 2);
    registry.on_destroyed = [this](quic_adapter_close_test::Session &) {
        ASSERT_NE(registry.registerSession(50, 0), nullptr);
        ASSERT_NE(registry.registerSession(1, 100), nullptr);
        registry.unregisterSession(1, 100);
        registry.clearSessions(50);
    };
    registry.clearSessions(1);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(held(1), 0u);
    EXPECT_EQ(held(50), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), 0u) << "a session taken out for a connection that is gone was kept";
    EXPECT_EQ(registry.session_count(), 2u);
    expect_listed(1, 0);
}

/**
 * @test A connection's close clears what its destructors list past the last place of the index
 * @brief Huly QB-1284: a destructor admits and takes out streams of another connection until the index has no place left,
 *        then admits one of its own connection, takes it out, and ends another: these are listed nowhere. It takes three
 *        sessions out through sessions(): the index counts as many as the table holds. The close reads the tables.
 */
TEST_P(QuicRegistryClose, ClearsWhatItsDestructorsListPastTheIndexesPlaces) {
    using quic_adapter_close_test::door;
    open(1, 4, 3);
    const std::uint64_t many = registry.sessions().bucket_count();
    std::uint64_t       out  = 0;
    registry.on_destroyed    = [&](quic_adapter_close_test::Session &) {
        for (; out < many && !door::full(registry); ++out) {
            ASSERT_NE(registry.registerSession(2, 1000 + 4 * out), nullptr);
            registry.unregisterSession(2, 1000 + 4 * out);
        }
        ASSERT_EQ(door::full(registry), GetParam());
        ASSERT_NE(registry.registerSession(1, 100), nullptr);
        registry.unregisterSession(1, 100);
        registry.set_max_sessions(1);
        registry.feed(1, 200);
        registry.set_max_sessions(0);
        ASSERT_TRUE(registry.__is_ended_stream__(1, 200));
        for (std::uint64_t s = 0; s < 3; ++s)
            ASSERT_EQ(registry.sessions().erase({3, 4 * s}), 1u);
    };
    registry.clearSessions(1);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(held(1), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), out) << "a session taken out for a connection that is gone was kept";
    EXPECT_FALSE(registry.__is_ended_stream__(1, 200)) << "a stream of a connection that is gone stays remembered as ended";
    registry.clearSessions(2);
    EXPECT_EQ(registry.__taken_out_count__(), 0u);
    EXPECT_EQ(registry.session_count(), 3u);
}

/**
 * @test A connection's close whose destructors change the table finds the rest of its sessions
 * @brief Huly QB-1284: a destructor puts sessions of another connection in through sessions(), past the table's slots --
 *        it grows under the close --, closes its own connection, or closes others that do the same: each close lets every
 *        session of its connection go once, and no other's.
 */
TEST_P(QuicRegistryClose, FindsTheRestOfItsSessionsInATableItsDestructorsChange) {
    using quic_adapter_close_test::Session;
    open(1, 6, 5);
    const auto slots      = registry.sessions().bucket_count();
    registry.on_destroyed = [&](Session &) {
        for (std::uint64_t s = 0; registry.sessions().bucket_count() == slots; ++s)
            registry.sessions().emplace(qb::io::async::quic::stream_key{7, 4 * s}, std::make_shared<Session>(registry, 4 * s));
    };
    registry.clearSessions(1);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_NE(registry.sessions().bucket_count(), slots);
    EXPECT_EQ(held(1), 0u);
    const auto put_in = held(7);
    EXPECT_GT(put_in, 0u);
    EXPECT_EQ(registry.session_count(), 5u * 5u + put_in);

    registry.on_destroyed = [&](Session &) {
        registry.on_destroyed = [&](Session &) {
            registry.on_destroyed = [&](Session &) {
                ASSERT_NE(registry.registerSession(2, 100), nullptr);
                registry.clearSessions(3);
            };
            registry.clearSessions(3);
        };
        registry.clearSessions(2);
        registry.clearSessions(4);
    };
    registry.clearSessions(2);
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(held(2), 1u) << "the session admitted during the closes";
    EXPECT_NE(registry.session(2, 100), nullptr);
    EXPECT_EQ(held(3), 0u);
    EXPECT_EQ(held(4), 0u);
    EXPECT_EQ(registry.session_count(), 2u * 5u + put_in + 1u) << "another connection's session was let go";
}

/**
 * @test A connection's close ends though a destructor puts its session back each time
 * @brief Huly QB-1284: the sessions a destructor puts in through sessions() may go with the close, but no close runs for
 *        ever on them: it lets go as many sessions as the table held when it began, at most.
 */
TEST_P(QuicRegistryClose, EndsThoughADestructorPutsItsSessionBackEachTime) {
    using quic_adapter_close_test::Session;
    open(1, 3, 3);
    std::size_t                    made = 0;
    std::function<void(Session &)> back;
    back = [&](Session &gone) {
        if (gone.connection_id() != 1 || ++made > 1000)
            return;
        registry.on_destroyed = back;
        registry.sessions().emplace(qb::io::async::quic::stream_key{1, gone.id()}, [&] {
            auto session = std::make_shared<Session>(registry, gone.id());
            session->assign_quic_ids(1, gone.id());
            return session;
        }());
    };
    registry.on_destroyed = back;
    registry.clearSessions(1);
    registry.on_destroyed = nullptr;
    EXPECT_GT(made, 0u);
    EXPECT_LE(made, 9u) << "the close went on with the sessions put back";
    EXPECT_EQ(held(2), 3u);
    EXPECT_EQ(held(3), 3u);
}

namespace quic_adapter_close_test {

/// The entry a walk of the table holds when it lets the first session of `connection_id` go: the key after it.
inline std::optional<qb::io::async::quic::stream_key>
walked_after_first_of(Registry &registry, std::uint64_t connection_id) {
    bool first = false;
    for (auto const &[key, session] : registry.sessions()) {
        if (first)
            return key;
        first = key.connection_id == connection_id;
    }
    return std::nullopt;
}

} // namespace quic_adapter_close_test

/**
 * @test A close holds no place in the table across the release of a session
 * @brief Huly QB-1284: a connection's close walks a table of few slots, and clearSessions() any table. The walks let each
 *        session go holding the entry after it, and the session's destructor -- the program's code -- may take that entry
 *        out: the walk then read freed memory (AddressSanitizer: heap-use-after-free). The first session each close lets
 *        go takes out the one a walk would read next: the closes clear what is theirs and nothing else.
 */
TEST_P(QuicRegistryClose, HoldsNoPlaceInTheTableAcrossTheReleaseOfASession) {
    using quic_adapter_close_test::Session;
    open(1, 8, 4);
    std::size_t left = 8 * 4;
    for (std::uint64_t closing = 1; closing <= 6; ++closing) {
        const auto next = quic_adapter_close_test::walked_after_first_of(registry, closing);
        if (!next)
            continue; // its first session is the walk's last
        registry.on_destroyed = [this, taken = *next](Session &) {
            registry.unregisterSession(taken.connection_id, taken.stream_id);
        };
        const auto of_it = held(closing);
        registry.clearSessions(closing);
        EXPECT_FALSE(registry.on_destroyed) << "no session of the connection was destroyed by its close";
        EXPECT_EQ(registry.session(next->connection_id, next->stream_id), nullptr);
        EXPECT_EQ(held(closing), 0u);
        left -= of_it + (next->connection_id == closing ? 0u : 1u);
        EXPECT_EQ(registry.session_count(), left);
    }

    // clearSessions(): the first session it lets go takes out the one its walk reads next, and finds none in the registry.
    auto second = registry.sessions().begin();
    ASSERT_NE(second, registry.sessions().end());
    ++second;
    ASSERT_NE(second, registry.sessions().end());
    registry.on_destroyed = [this, taken = second->first](Session &) {
        registry.unregisterSession(taken.connection_id, taken.stream_id);
    };
    registry.clearSessions();
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(registry.session_count(), 0u);
    EXPECT_EQ(registry.__taken_out_count__(), 0u);
    EXPECT_FALSE(quic_adapter_close_test::door::indexed(registry));
}

namespace quic_adapter_end_test {

struct Registry;
struct Session;

/// What the destructors of the sessions of a registry being destroyed did. It outlives the registry: the class derived
/// from the registry is destroyed before it.
struct record {
    std::function<void()>                               armed; ///< run by the first session destroyed after it is set, then cleared
    std::vector<std::uint64_t>                          order; ///< the stream ids, in the order their sessions were destroyed
    qb::io::async::quic::io_handler<Registry, Session> *registry = nullptr;
};
inline record seen;

struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() noexcept {
        seen.order.push_back(id());
        if (auto act = std::exchange(seen.armed, nullptr))
            act();
    }
};

/// A registry with no destructor of its own -- as qb's facades: its sessions are let go by the registry's.
struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {
    /// Data for a stream, fed as a facade of one's own feeds it: a stream the cap refuses is remembered as ended.
    void
    feed(std::uint64_t connection_id, std::uint64_t stream_id) {
        qb::io::async::quic::event::stream_data data;
        data.connection_id = connection_id;
        data.id            = stream_id;
        data.payload       = "data";
        static_cast<void>(feed_stream_data(data));
    }
};

#if !defined(_MSC_VER) // another layout of the tables' empty bases
/// A server carries its registry: a flag that stood alone took a word of each.
static_assert(sizeof(void *) != 8 || sizeof(Registry) <= 200, "a QUIC registry takes 200 bytes");
#endif

/// A registry holding 12 sessions on three connections, the record reset.
inline std::unique_ptr<Registry>
filled() {
    auto registry = std::make_unique<Registry>();
    for (std::uint64_t c = 1; c <= 3; ++c)
        for (std::uint64_t s = 0; s < 4; ++s)
            static_cast<void>(registry->registerSession(c, 16 * c + 4 * s));
    seen          = {};
    seen.registry = registry.get();
    return registry;
}

/// A value of a plain table, recording its destruction as a session does.
struct probe {
    std::uint64_t id = 0;
    ~probe() {
        seen.order.push_back(id);
    }
};

} // namespace quic_adapter_end_test

namespace qb::io::async::quic {
/// The door the cases of a registry's end read its index through (the product declares it and never defines it).
template <>
struct io_handler_test_peer<quic_adapter_end_test::Registry> {
    using handler                      = io_handler<quic_adapter_end_test::Registry, quic_adapter_end_test::Session>;
    static constexpr std::size_t large = handler::qb_registry_::indexed_from_slots; ///< the slots of a large table
    static bool
    indexed(handler const &h) {
        return h.qb_registry_._index != nullptr;
    }
};
} // namespace qb::io::async::quic

/**
 * @test A registry destroyed with its sessions lets them go while all of it lives, and takes nothing in meanwhile
 * @brief Huly QB-1284: the registry's destructor was defaulted and its table its first member: the sessions taken out,
 *        the ended streams and the index died before the table let its sessions go, and a session's destructor that
 *        took a sibling out read the index freed, one that registered a session read it too and grew the table under
 *        its clear (AddressSanitizer: heap-use-after-free in index_if_new_). The registry's destructor lets its
 *        sessions go in its body, refuses every admission from then on, and keeps nothing taken out.
 */
TEST(QuicRegistryEnd, ADestructorThatTakesASiblingOutWhileItsRegistryIsDestroyedReadsItWhole) {
    auto registry                     = quic_adapter_end_test::filled();
    quic_adapter_end_test::seen.armed = [] {
        quic_adapter_end_test::seen.registry->unregisterSession(2, 36);
    };
    registry.reset();
    EXPECT_EQ(quic_adapter_end_test::seen.order.size(), 12u) << "a session destroyed twice, or not at all";
    EXPECT_FALSE(quic_adapter_end_test::seen.armed) << "no session was destroyed";
}

TEST(QuicRegistryEnd, ARegistryBeingDestroyedAdmitsNoSession) {
    auto        registry              = quic_adapter_end_test::filled();
    bool        asked                 = false;
    void const *admitted              = &asked;
    quic_adapter_end_test::seen.armed = [&] {
        asked    = true;
        admitted = quic_adapter_end_test::seen.registry->registerSession(9, 0);
    };
    registry->sessions().rehash(1024); // the table does not grow below, at the parent either
    registry.reset();
    ASSERT_TRUE(asked);
    EXPECT_EQ(admitted, nullptr) << "a registry being destroyed admitted a session";
    EXPECT_EQ(quic_adapter_end_test::seen.order.size(), 12u);
}

/**
 * @test A registry being destroyed closes the connections a session's destructor closes, and makes no index
 * @brief Huly QB-1284: the destructor puts a large table in through sessions(), and closes its connections: a close there
 *        would make an index of the sessions left. The registry ends, no close after it reads one. Every session is
 *        destroyed once.
 */
TEST(QuicRegistryEnd, ARegistryBeingDestroyedMakesNoIndex) {
    using door = qb::io::async::quic::io_handler_test_peer<quic_adapter_end_test::Registry>;
    using quic_adapter_end_test::seen;
    using quic_adapter_end_test::Session;
    auto registry = quic_adapter_end_test::filled();
    registry->sessions().rehash(door::large);
    registry->clearSessions(3); // it walks: the next one makes an index
    ASSERT_FALSE(door::indexed(*registry));
    ASSERT_EQ(seen.order.size(), 4u);
    std::vector<std::shared_ptr<Session>> made; // before the registry's class is destroyed: a session names it
    for (std::uint64_t s = 0; s < 12; ++s)
        made.push_back(std::make_shared<Session>(*registry, 100 + s));
    std::size_t held = 0, left = 0, indexed = 0;
    seen.armed = [&] {
        seen.registry->sessions().rehash(door::large);
        for (auto &session : made) {
            const std::uint64_t stream_id = session->id();
            seen.registry->sessions().emplace(qb::io::async::quic::stream_key{stream_id % 3, stream_id}, std::move(session));
        }
        held = seen.registry->session_count();
        for (std::uint64_t c = 0; c < 3; ++c) {
            seen.registry->clearSessions(c);
            indexed += door::indexed(*seen.registry);
        }
        left = seen.registry->session_count();
    };
    registry.reset();
    EXPECT_FALSE(seen.armed) << "no session was destroyed";
    EXPECT_EQ(held, 12u);
    EXPECT_EQ(indexed, 0u) << "a close made an index for a registry that ends";
    EXPECT_EQ(left, 0u) << "a close under the registry's end left a session of its connection";
    EXPECT_EQ(seen.order.size(), 24u) << "a session destroyed twice, or not at all";
}

/**
 * @test A registry being destroyed lets go the sessions a destructor puts in through sessions()
 * @brief Huly QB-1284: more sessions than the table has slots, put in by the first destructor the registry's end runs: a
 *        table that grows then moves its slots, and it is not the one whose walk lets the sessions go (AddressSanitizer:
 *        heap-use-after-free, were it the same). Every session is destroyed once.
 */
TEST(QuicRegistryEnd, ARegistryBeingDestroyedLetsGoWhatADestructorPutsIn) {
    using quic_adapter_end_test::seen;
    using quic_adapter_end_test::Session;
    auto                                  registry = quic_adapter_end_test::filled();
    const auto                            slots    = registry->sessions().bucket_count();
    const std::uint64_t                   more     = 4 * slots;
    std::vector<std::shared_ptr<Session>> made; // before the registry's class is destroyed: a session names it
    for (std::uint64_t s = 0; s < more; ++s)
        made.push_back(std::make_shared<Session>(*registry, 4 * s));
    std::size_t slots_after = 0;
    seen.armed              = [&] {
        for (auto &session : made) {
            const std::uint64_t stream_id = session->id();
            seen.registry->sessions().emplace(qb::io::async::quic::stream_key{9, stream_id}, std::move(session));
        }
        slots_after = seen.registry->sessions().bucket_count();
    };
    registry.reset();
    EXPECT_GT(slots_after, slots) << "the table did not grow: the case proves nothing";
    EXPECT_EQ(seen.order.size(), 12u + more) << "a session destroyed twice, or not at all";
}

/**
 * @test The sessions the last destructor of a registry's end puts in go while the registry lives too
 * @brief Huly QB-1284: the last session let go puts others in through sessions(), behind the walk of the slots for some,
 *        and the destructor of one of them asks whether a stream ended: the registry reads its ended streams, which die
 *        after the body of its destructor (AddressSanitizer: heap-use-after-free, were they let go with the table).
 */
TEST(QuicRegistryEnd, TheSessionsPutInByTheLastDestructorGoWhileTheRegistryLives) {
    using quic_adapter_end_test::seen;
    using quic_adapter_end_test::Session;
    auto registry = quic_adapter_end_test::filled();
    registry->set_max_sessions(1); // a stream refused at its first data: remembered as ended
    registry->feed(1, 400);
    ASSERT_TRUE(registry->__is_ended_stream__(1, 400));
    std::vector<std::shared_ptr<Session>> made;
    for (std::uint64_t s = 0; s < 64; ++s)
        made.push_back(std::make_shared<Session>(*registry, 4 * s));
    std::size_t           ended = 0;
    std::function<void()> read  = [&] {
        ended += seen.registry->__is_ended_stream__(1, 400);
        seen.armed = read;
    };
    std::function<void()> last = [&] {
        if (seen.order.size() < 12u) {
            seen.armed = last;
            return;
        }
        for (auto &session : made) {
            const std::uint64_t stream_id = session->id();
            seen.registry->sessions().emplace(qb::io::async::quic::stream_key{9, stream_id}, std::move(session));
        }
        seen.armed = read;
    };
    seen.armed = last;
    registry.reset();
    seen.armed = nullptr;
    EXPECT_EQ(seen.order.size(), 12u + 64u) << "a session destroyed twice, or not at all";
    EXPECT_EQ(ended, 64u) << "a session let go after the registry's ended streams";
}

/**
 * @test A session's destructor puts another table in place of the one its registry lets go
 * @brief Huly QB-1284: the registry's end walked the slots of the table `sessions()` names; a destructor that swapped it
 *        out, or assigned it, freed those slots under the walk (AddressSanitizer: heap-use-after-free). The table leaves
 *        the registry first: the destructor finds it empty, and every session is destroyed once.
 */
TEST(QuicRegistryEnd, ADestructorPutsAnotherTableInPlaceOfItsRegistrysWhileItEnds) {
    using quic_adapter_end_test::seen;
    for (const bool swapped : {true, false}) {
        SCOPED_TRACE(swapped ? "swapped" : "assigned");
        auto        registry = quic_adapter_end_test::filled();
        std::size_t found    = 12;
        seen.armed           = [&] {
            found = seen.registry->session_count();
            quic_adapter_end_test::Registry::session_map_t other;
            if (swapped)
                other.swap(seen.registry->sessions());
            else
                seen.registry->sessions() = std::move(other);
        };
        registry.reset();
        EXPECT_FALSE(seen.armed) << "no session was destroyed";
        EXPECT_EQ(found, 0u) << "a destructor found the table being walked";
        EXPECT_EQ(seen.order.size(), 12u) << "a session destroyed twice, or not at all";
    }
}

/**
 * @test A whole clear takes its table out of the registry before its sessions go
 * @brief Huly QB-1284: the clear let each session go from the registry's own table, found again by its key: a destructor
 *        found the sessions not yet let go, and one that destroyed the registry left the clear reading it
 *        (AddressSanitizer: heap-use-after-free). As at the registry's end, a destructor finds no session, whatever it
 *        does to `sessions()`; a session it admits outlives the clear.
 */
TEST(QuicRegistryClear, ADestructorFindsNoSessionAndTheOneItAdmitsOutlivesTheClear) {
    using quic_adapter_end_test::seen;
    auto        registry = quic_adapter_end_test::filled();
    std::size_t found    = 12;
    seen.armed           = [&] {
        found = registry->session_count();
        registry->unregisterSession(2, 36);
        registry->sessions() = quic_adapter_end_test::Registry::session_map_t{};
        static_cast<void>(registry->registerSession(9, 0));
    };
    registry->clearSessions();
    EXPECT_FALSE(seen.armed) << "no session was destroyed";
    EXPECT_EQ(found, 0u) << "a destructor found the table being cleared";
    EXPECT_EQ(seen.order.size(), 12u) << "a session destroyed twice, or not at all";
    EXPECT_EQ(registry->session_count(), 1u);
    EXPECT_NE(registry->session(9, 0), nullptr) << "a session admitted under the clear went with it";
    EXPECT_EQ(registry->__taken_out_count__(), 0u);
    registry->clearSessions(9);
    EXPECT_EQ(seen.order.size(), 13u) << "the session admitted under the clear is not its connection's";
}

/// A registry with no endpoint of its own, whose frames would refuse it: the clear reads nothing of it any more.
TEST(QuicRegistryClear, ARegistryASessionItClearsDestroysIsReadNoMore) {
    using quic_adapter_end_test::seen;
    auto registry = quic_adapter_end_test::filled();
    seen.armed    = [&registry] {
        registry.reset();
    };
    registry->clearSessions();
    EXPECT_EQ(registry, nullptr) << "no session was destroyed";
    EXPECT_EQ(seen.order.size(), 12u) << "a session destroyed twice, or not at all";
}

/**
 * @test A whole clear made under a clear of the program's own of the registry's table
 * @brief Huly QB-1284: the program clears `sessions()`, whose walk of the slots runs a session's destructor, and that one
 *        clears the registry. The table had left it with its slots, freed at the clear's end under the walk outside
 *        (AddressSanitizer: heap-use-after-free): the registry takes them back.
 */
TEST(QuicRegistryClear, AClearUnderTheTablesOwnClearLeavesItTheSlotsItWalks) {
    using quic_adapter_end_test::seen;
    auto registry = quic_adapter_end_test::filled();
    seen.armed    = [&registry] {
        registry->clearSessions();
    };
    registry->sessions().clear();
    EXPECT_FALSE(seen.armed) << "no session was destroyed";
    EXPECT_EQ(seen.order.size(), 12u) << "a session destroyed twice, or not at all";
    EXPECT_EQ(registry->session_count(), 0u);
    EXPECT_NE(registry->registerSession(9, 0), nullptr);
}

namespace quic_adapter_clear_pin_test {

struct Registry;

/// A session whose destruction runs what the case armed, once.
struct Session : public qb::io::async::quic::client<Session, Registry> {
    using qb::io::async::quic::client<Session, Registry>::client;
    ~Session() noexcept;
};
/// A class of the program's with its own form of a session's disposal, which forwards the ids to the registry's.
struct Registry : public qb::io::async::quic::io_handler<Registry, Session> {
    using Base = qb::io::async::quic::io_handler<Registry, Session>;
    std::function<void()> on_handed_back;
    std::function<void()> on_destroyed;

    using Base::disconnected;
    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        if (auto act = std::exchange(on_handed_back, nullptr))
            act();
        Base::disconnected(connection_id, stream_id);
    }
};
Session::~Session() noexcept {
    if (auto act = std::exchange(server().on_destroyed, nullptr))
        act();
}

} // namespace quic_adapter_clear_pin_test

/**
 * @test Sessions notified by their ids from a destructor that a whole clear runs
 * @brief Huly QB-1284: the clear puts a frame on the registry to hear its end. It stands for no session: one of stream 0
 *        admitted under the clear is taken out by its ids as any other. And under a disposal it hides nothing: the ids of
 *        the session being disposed of, notified again, do not take out the one registered in its place.
 */
TEST(QuicRegistryClear, ItsFrameStandsForNoSessionAndHidesNoDisposal) {
    using namespace quic_adapter_clear_pin_test;
    Registry registry;
    ASSERT_NE(registry.registerSession(1, 4), nullptr);
    registry.on_destroyed = [&registry] {
        ASSERT_NE(registry.registerSession(0, 0), nullptr);
        registry.disconnected(0, 0);
    };
    registry.clearSessions();
    EXPECT_FALSE(registry.on_destroyed);
    EXPECT_EQ(registry.session_count(), 0u) << "the session of stream 0 was taken for the clear's own";

    ASSERT_NE(registry.registerSession(1, 4), nullptr);
    ASSERT_NE(registry.registerSession(1, 8), nullptr);
    const auto disposed     = registry.session_handle(1, 4);
    Session   *successor    = nullptr;
    registry.on_handed_back = [&registry, &successor] {
        registry.on_destroyed = [&registry, &successor] {
            successor = registry.registerSession(1, 4);
            registry.disconnected(1, 4);
        };
        registry.clearSessions();
    };
    disposed->dispose();
    ASSERT_NE(successor, nullptr) << "no session was destroyed under the clear: the case proves nothing";
    EXPECT_EQ(registry.session(1, 4), successor) << "the ids of the session disposed of took out its successor";
    registry.clearSessions();
}

/// The control: a registry that lets its sessions go in its own destructor's body first, as the close tests' do.
TEST(QuicRegistryEnd, ARegistryClearedBeforeItsDestructionReadsItWholeToo) {
    auto registry                     = quic_adapter_end_test::filled();
    quic_adapter_end_test::seen.armed = [] {
        quic_adapter_end_test::seen.registry->unregisterSession(2, 36);
    };
    registry->clearSessions();
    registry.reset();
    EXPECT_EQ(quic_adapter_end_test::seen.order.size(), 12u);
}

/**
 * @test A registry destroyed with its sessions lets them go in the order its table's own destruction did
 * @brief Huly QB-1284: what a program whose sessions' destructors do not reach the registry sees is unchanged: each
 *        session destroyed once, in the order a table of the same keys, taken in in the same order, destroys its values
 *        -- the order of 3.3.0's registry, whose table let them go as its last member died.
 */
TEST(QuicRegistryEnd, ARegistryDestroyedLetsItsSessionsGoInTheOrderItsTableDid) {
    using qb::io::async::quic::stream_key;
    std::vector<std::uint64_t> table_order;
    {
        qb::unordered_map<stream_key, std::shared_ptr<quic_adapter_end_test::probe>, qb::io::async::quic::stream_key_hash> table;
        for (std::uint64_t c = 1; c <= 3; ++c)
            for (std::uint64_t s = 0; s < 4; ++s)
                table.emplace(stream_key{c, 16 * c + 4 * s},
                              std::make_shared<quic_adapter_end_test::probe>(quic_adapter_end_test::probe{16 * c + 4 * s}));
        auto registry = quic_adapter_end_test::filled();
        ASSERT_EQ(registry->sessions().bucket_count(), table.bucket_count());
        quic_adapter_end_test::seen.order.clear();
        table       = {};
        table_order = std::exchange(quic_adapter_end_test::seen.order, {});
        registry.reset();
    }
    EXPECT_EQ(table_order.size(), 12u);
    EXPECT_EQ(quic_adapter_end_test::seen.order, table_order) << "the registry let its sessions go in another order";
}

namespace quic_adapter_end_frames_test {

struct Registry;

struct Session : public qb::io::async::quic::client<Session, Registry> {
    using Base = qb::io::async::quic::client<Session, Registry>;
    using Base::Base;
    ~Session() {
        destroyed += after_the_endpoint;
    }
    static inline bool after_the_endpoint = false; ///< the endpoint's destructor has run, its bytes overwritten
    static inline int  destroyed          = 0;     ///< sessions destroyed after that
};

/// Destroyed after the endpoint and before the registry: fills what the endpoint left with bytes that are no pointer and
/// no count. A frame of it taken from then on reads them, and the process stops.
struct Overwrites {
    unsigned char *at   = nullptr;
    std::size_t    size = 0;
    ~Overwrites() {
        for (std::size_t i = 0; i < size; ++i)
            static_cast<volatile unsigned char *>(at)[i] = 0x5a;
        Session::after_the_endpoint = true;
    }
};

/// A program's facade whose registry is a base declared before its endpoint: destroyed after it.
struct Registry
    : public qb::io::async::quic::io_handler<Registry, Session>
    , public Overwrites
    , public qb::io::async::quic::endpoint {
    explicit Registry(std::unique_ptr<qb::io::quic::backend> backend)
        : endpoint(std::move(backend)) {
        at   = reinterpret_cast<unsigned char *>(static_cast<endpoint *>(this));
        size = sizeof(endpoint);
    }
};

} // namespace quic_adapter_end_frames_test

/**
 * @test A registry destroyed takes no frame of its endpoint
 * @brief Huly QB-1284: the endpoint is the object being destroyed, or a base of it: a frame protects nothing there, and
 *        reads an endpoint a class that derives from the registry before it has destroyed already. The registry's end
 *        reads nothing of its endpoint, as its defaulted destructor did not.
 */
TEST(QuicRegistryEnd, ARegistryDestroyedTakesNoFrameOfItsEndpoint) {
    namespace n                    = quic_adapter_end_frames_test;
    n::Session::after_the_endpoint = false;
    n::Session::destroyed          = 0;
    FakeQuicBackend *raw           = nullptr;
    auto             registry      = std::make_unique<n::Registry>(make_fake(raw));
    for (std::uint64_t s = 0; s < 8; ++s)
        ASSERT_NE(registry->registerSession(1, 4 * s), nullptr);
    registry.reset();
    EXPECT_EQ(n::Session::destroyed, 8) << "the registry's sessions were not destroyed after its endpoint: the case proves nothing";
}

// =============================================================================
// QB-1284: THE REGISTRY FINDS THE ENDPOINT'S FRAMES AND CALLS THROUGH ITS BASE, NEVER BY A NAME IN THE PROGRAM'S CLASS
// =============================================================================

namespace quic_adapter_program_names_test {

class NamingServer;

/// A session whose destructor runs what the case armed.
class NamingSession : public qb::io::use<NamingSession>::quic::client<NamingServer> {
public:
    using Base = qb::io::use<NamingSession>::quic::client<NamingServer>;
    NamingSession(NamingServer &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
    ~NamingSession() {
        if (at_destruction)
            std::exchange(at_destruction, nullptr)();
    }
    static inline std::function<void()> at_destruction;
};

/// A server of the program's whose class has member types named as the endpoint names its own frames and calls: its
/// own business, as in 3.3.0. Nothing of the endpoint's is found by a name looked up in this class.
class NamingServer : public qb::io::async::quic::server<NamingServer, NamingSession> {
public:
    using server::server;

    /// A type nothing but the program builds: the registry never does.
    struct own_frame {
        explicit own_frame(NamingServer &) noexcept {
            ++built;
        }
        static inline int built = 0;
    };

    std::function<void()> at_session; ///< run from the creation hook
    void
    on(NamingSession &) {
        if (at_session)
            at_session();
    }

private:
    struct call_scope {};    ///< private: nothing outside the class can name it, and the endpoint's is hidden behind it
    struct handler_frame {}; ///< the same
};

} // namespace quic_adapter_program_names_test

/**
 * @test A program's server class with member types named `own_frame`, `own_call`, `call_scope` and `handler_frame` is
 *       served by the registry as any other: its types are built by nobody, the endpoint's frames and calls are there
 * @brief Huly QB-1284: the registry reached the endpoint's own frame and call by a name looked up in the program's
 *        class. A member type `own_frame` of the program's answered the lookup -- the registry built it around each
 *        piece of the program's code, and a session's destructor ran with no frame of the endpoint: the refusal of an
 *        endpoint destroyed there was gone; a member type `own_call` did not compile; a private `call_scope` made the
 *        registry take the server for a handler with no endpoint, its registration under no call. The endpoint is
 *        found through the class's base.
 */
TEST(QuicAdapterLifetime, AProgramsServerWithMemberTypesNamedAsTheEndpointsFramesIsServedByTheEndpointsOwn) {
    namespace n          = quic_adapter_program_names_test;
    namespace h          = quic_adapter_held_test;
    namespace t          = quic_adapter_own_frame_test;
    FakeQuicBackend *raw = nullptr;
    n::NamingServer  server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->stats.active_connections = 1;
    server.poll();
    auto &endpoint = static_cast<qb::io::async::quic::endpoint &>(server);

    n::NamingServer::own_frame::built = 0;
    int           hooks               = 0;
    std::uint32_t calls_open          = 0;
    server.at_session                 = [&] {
        ++hooks;
        calls_open = endpoint.*qb::io::test::private_member<h::calls_open>::pointer;
    };
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    ASSERT_EQ(hooks, 1) << "the creation hook did not run: the case proves nothing";
    EXPECT_EQ(calls_open, 1u) << "the registration ran under no call of the endpoint: the server was taken for a handler with none";
    EXPECT_EQ(n::NamingServer::own_frame::built, 0) << "the registry built the program's own type around the program's code";

    // A session the registry lets go outside every call -- clearSessions() --: its destructor runs under a frame of the
    // endpoint's own, the stack's mark set.
    bool reached = false, framed = false;
    n::NamingSession::at_destruction = [&] {
        reached = true;
        framed  = endpoint.*qb::io::test::private_member<t::stack_mark>::pointer != nullptr;
    };
    server.clearSessions();
    ASSERT_TRUE(reached) << "the session's destructor did not run: the case proves nothing";
    EXPECT_TRUE(framed) << "a session's destructor ran under no frame of the endpoint";
    EXPECT_EQ(n::NamingServer::own_frame::built, 0) << "the registry built the program's own type around a session's destructor";
}

namespace quic_adapter_program_names_test {

class CallNamingServer;

class CallNamingSession : public qb::io::use<CallNamingSession>::quic::client<CallNamingServer> {
public:
    using Base = qb::io::use<CallNamingSession>::quic::client<CallNamingServer>;
    CallNamingSession(CallNamingServer &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
};

/// A server of the program's with a member type named `own_call` -- its record of a call it made, say: its own business,
/// as in 3.3.0.
class CallNamingServer : public qb::io::async::quic::server<CallNamingServer, CallNamingSession> {
public:
    using server::server;

    struct own_call {
        std::uint64_t stream = 0;
    };

    std::function<void()> at_session; ///< run from the creation hook
    void
    on(CallNamingSession &) {
        if (at_session)
            at_session();
    }
};

} // namespace quic_adapter_program_names_test

/**
 * @test A program's server class with a member type named `own_call` compiles, and its registrations run under a call
 *       of the endpoint
 * @brief Huly QB-1284: the registry built `Endpoint::own_call{ep}`, the name looked up in the program's class: the
 *        program's type answered, and the class -- which compiled with 3.3.0 -- no longer did (the program's record
 *        cannot be made from a server, and has no `finish()`).
 */
TEST(QuicAdapterLifetime, AProgramsServerWithAMemberTypeNamedOwnCallCompilesAndRegistersUnderTheEndpointsCall) {
    namespace n             = quic_adapter_program_names_test;
    namespace h             = quic_adapter_held_test;
    FakeQuicBackend    *raw = nullptr;
    n::CallNamingServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->stats.active_connections = 1;
    server.poll();
    std::uint32_t calls_open = 0;
    server.at_session        = [&] {
        calls_open = static_cast<qb::io::async::quic::endpoint &>(server).*qb::io::test::private_member<h::calls_open>::pointer;
    };
    ASSERT_NE(server.register_stream_session(5, 0), nullptr);
    EXPECT_EQ(calls_open, 1u) << "the registration ran under no call of the endpoint";
}

namespace quic_adapter_program_names_test {

/// An endpoint class that overrides one handler and dispatches that event from its own code, both ways.
class TellsBareAndThroughTheEndpoint : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    bool framed = false; ///< whether the handler last ran under a frame of the endpoint's own

    void
    tell_unqualified() {
        dispatch(qb::io::async::quic::event::connected{0, "h3"}); // this class's handler: the endpoint's are hidden
    }
    void
    tell_through_the_endpoint() {
        endpoint::dispatch(qb::io::async::quic::event::connected{0, "h3"});
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        framed = this->*qb::io::test::private_member<quic_adapter_own_frame_test::stack_mark>::pointer != nullptr;
    }
};

} // namespace quic_adapter_program_names_test

/**
 * @test A class that overrides a handler runs it bare by its own unqualified dispatch, and under a frame of the
 *       endpoint by `endpoint::dispatch`
 * @brief Huly QB-1284: what the endpoint's `dispatch` template documents of a derived class's own dispatches. A class
 *        that overrides a handler hides that template: its own unqualified `dispatch(event{...})` is the handler
 *        itself, under no frame; written `endpoint::dispatch(event{...})`, the same event is told under one.
 */
TEST(QuicAdapterLifetime, AClassThatOverridesAHandlerRunsItBareByItsOwnDispatchAndFramedThroughTheEndpoints) {
    quic_adapter_program_names_test::TellsBareAndThroughTheEndpoint endpoint;
    endpoint.framed = true;
    endpoint.tell_unqualified();
    EXPECT_FALSE(endpoint.framed) << "the class's own dispatch reached a frame of the endpoint: its documentation says none";
    endpoint.tell_through_the_endpoint();
    EXPECT_TRUE(endpoint.framed) << "endpoint::dispatch() told the event under no frame";
}

// =============================================================================
// QB-1284: A SESSION FINDS ITS SERVER'S ENDPOINT THROUGH THE SERVER'S BASE, NEVER BY A NAME IN THE PROGRAM'S CLASS
// =============================================================================

namespace quic_adapter_program_names_test {

/// The chain of the frames the program holds on an endpoint, read through qb_test_private_member.h's door, opened below.
struct node_chain {
    using type = qb::io::async::quic::detail::endpoint_frame *qb::io::async::quic::endpoint::*;
};

class HidingServer;

/// A session whose handler of its own end runs what the case armed.
class HidingSession : public qb::io::use<HidingSession>::quic::client<HidingServer> {
public:
    using Base = qb::io::use<HidingSession>::quic::client<HidingServer>;
    HidingSession(HidingServer &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
    void
    on(qb::io::async::event::disconnected &&) {
        if (at_disconnected)
            std::exchange(at_disconnected, nullptr)();
    }
    static inline std::function<void()> at_disconnected;
};

/// A server of the program's with a private member type named `handler_frame`: its own business, as in 3.3.0 -- and the
/// endpoint's is hidden behind it for whoever looks the name up in this class.
class HidingServer : public qb::io::async::quic::server<HidingServer, HidingSession> {
public:
    using server::server;
    void
    on(HidingSession &) {}

private:
    struct handler_frame {};
};

} // namespace quic_adapter_program_names_test
template struct qb::io::test::private_member_door<quic_adapter_program_names_test::node_chain, &qb::io::async::quic::endpoint::_frames>;

/**
 * @test A session disposed of from outside every call runs its handler under a frame of its server's endpoint, also
 *       when the server's class has a private member type named `handler_frame`
 * @brief Huly QB-1284: a session's own dispose() found the frame of its server's endpoint by the name `handler_frame`
 *        looked up in the server's class -- the program's. A private member type of that name there hid the
 *        endpoint's: the session's on(event::disconnected) ran under no frame, and an endpoint destroyed from it was
 *        no longer refused. The endpoint is found through the server's base.
 */
TEST(QuicAdapterLifetime, ASessionsOwnDisposeRunsUnderAFrameOfTheEndpointWhateverItsServersClassNames) {
    namespace n          = quic_adapter_program_names_test;
    FakeQuicBackend *raw = nullptr;
    n::HidingServer  server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->stats.active_connections = 1;
    server.poll();
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    auto &endpoint = static_cast<qb::io::async::quic::endpoint &>(server);
    bool  reached = false, framed = false;
    n::HidingSession::at_disconnected = [&] {
        reached = true;
        framed  = endpoint.*qb::io::test::private_member<n::node_chain>::pointer != nullptr;
    };
    session->disconnect();
    session->dispose(); // its own, from outside every call of the endpoint: no frame but the session's
    ASSERT_TRUE(reached) << "the session's handler did not run: the case proves nothing";
    EXPECT_TRUE(framed) << "the session's on(event::disconnected) ran under no frame of its server's endpoint";
}

namespace quic_adapter_program_names_test {

class RecordingServer;

class RecordingSession : public qb::io::use<RecordingSession>::quic::client<RecordingServer> {
public:
    using Base = qb::io::use<RecordingSession>::quic::client<RecordingServer>;
    RecordingSession(RecordingServer &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
    void
    on(qb::io::async::event::disconnected &&) {
        if (at_disconnected)
            std::exchange(at_disconnected, nullptr)();
    }
    static inline std::function<void()> at_disconnected;
};

/// A server of the program's with a public member type named `handler_frame` that nothing builds from a server -- its
/// record of a frame it handled, say: its own business, as in 3.3.0.
class RecordingServer : public qb::io::async::quic::server<RecordingServer, RecordingSession> {
public:
    using server::server;
    struct handler_frame {
        std::uint64_t stream = 0;
    };
    void
    on(RecordingSession &) {}
};

} // namespace quic_adapter_program_names_test

/**
 * @test A server class with a public member type named `handler_frame` that no server builds compiles, and its
 *       sessions' own dispose() runs under the endpoint's frame
 * @brief Huly QB-1284: a session's dispose() built `handler_frame{server}` from the name looked up in its server's
 *        class: such a class -- which compiled with 3.3.0 -- no longer did (buffered_io.h: cannot convert the server to
 *        the type's first member). The frame is the endpoint's, found through the server's base.
 */
TEST(QuicAdapterLifetime, AServerWithAPublicMemberTypeNamedHandlerFrameCompilesAndItsSessionsDisposeIsFramed) {
    namespace n            = quic_adapter_program_names_test;
    FakeQuicBackend   *raw = nullptr;
    n::RecordingServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->stats.active_connections = 1;
    server.poll();
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    auto &endpoint = static_cast<qb::io::async::quic::endpoint &>(server);
    bool  reached = false, framed = false;
    n::RecordingSession::at_disconnected = [&] {
        reached = true;
        framed  = endpoint.*qb::io::test::private_member<n::node_chain>::pointer != nullptr;
    };
    session->disconnect();
    session->dispose();
    ASSERT_TRUE(reached) << "the session's handler did not run: the case proves nothing";
    EXPECT_TRUE(framed) << "the session's on(event::disconnected) ran under no frame of its server's endpoint";
}

// =============================================================================
// QB-1284: A READ TELLS ITS EVENTS BEFORE IT WRITES, AND ONE PACKET DRAIN FOLLOWS EACH PASS OF EVENTS THAT TOLD SOMETHING
// =============================================================================

namespace quic_adapter_read_order_test {

using quic_adapter_held_test::HeldEndpoint;

/// The socket's event with nothing to read: the endpoint's read turn, its drains alone.
inline void
a_read(qb::io::async::quic::endpoint &endpoint) {
    qb::io::async::event::io ready{qb::io::async::listener::current.loop()};
    endpoint.on(ready);
}

/// Whether a read's packets are owed, read through qb_test_private_member.h's door, opened below.
struct read_owes {
    using type = bool qb::io::async::quic::endpoint::*;
};

} // namespace quic_adapter_read_order_test
template struct qb::io::test::private_member_door<quic_adapter_read_order_test::read_owes, &qb::io::async::quic::endpoint::_read_packets_owed>;

/**
 * @test A read tells its events before it drains its packets, samples the statistics before them, and drains its
 *       packets once after them -- also when it told nothing, and when the backend's drain of events failed
 * @brief Huly QB-1284: the read's packet drain came before its events: what the library had to write by then -- an
 *        acknowledgement alone -- left before the handlers, and the answer a handler sent next carried none and waited
 *        behind it. Nothing is written before the handlers of what a read brought.
 */
TEST(QuicAdapterEndpoint, AReadTellsItsEventsBeforeItDrainsItsPacketsAndDrainsThemOnceAfterThem) {
    namespace t          = quic_adapter_read_order_test;
    FakeQuicBackend *raw = nullptr;
    t::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    raw->stats.smoothed_rtt_us          = 7;
    int           drains_at_the_handler = -1;
    std::uint64_t rtt_at_the_handler    = 0;
    auto          before                = raw->drain_packets_calls;
    endpoint.on_data                    = [&](t::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
        drains_at_the_handler = raw->drain_packets_calls - before;
        rtt_at_the_handler    = ep.stats().smoothed_rtt_us;
    };
    t::a_read(endpoint);
    EXPECT_EQ(drains_at_the_handler, 0) << "a packet drain came before the read's events";
    EXPECT_EQ(rtt_at_the_handler, 7u) << "the statistics the handler read were not sampled by this read";
    EXPECT_EQ(raw->drain_packets_calls, before + 1) << "the read's packets: one drain, after its batch";
    EXPECT_FALSE(static_cast<qb::io::async::quic::endpoint &>(endpoint).*qb::io::test::private_member<t::read_owes>::pointer)
        << "the read is over and its packets still read as owed";

    before = raw->drain_packets_calls;
    t::a_read(endpoint); // nothing to tell
    EXPECT_EQ(raw->drain_packets_calls, before + 1) << "a read that told nothing did not drain its packets once";

    before                         = raw->drain_packets_calls;
    raw->throw_on_next_event_drain = true;
    EXPECT_NE(quic_adapter_held_test::what_throws([&] { t::a_read(endpoint); }), "") << "the backend's failure did not go on";
    EXPECT_EQ(raw->drain_packets_calls, before + 1) << "a read whose backend's drain of events failed left its packets undrained";
}

namespace quic_adapter_read_order_test {

/// An endpoint that reads, at its `connected` and at its data, how many packet drains its backend has seen.
struct CountingEndpoint : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    FakeQuicBackend *raw          = nullptr;
    int              at_connected = -1;
    int              at_data      = -1;

    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        at_connected = raw->drain_packets_calls;
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        at_data = raw->drain_packets_calls;
    }
};

} // namespace quic_adapter_read_order_test

/**
 * @test A read that completes a handshake drains its packets before its `connected` is told, in both roles, and before
 *       no other event
 * @brief Huly QB-1284: a read tells its events before it writes its packets; the `connected` a read completes was told
 *        with the handshake's last flight still in the backend, and a handler that closed through the backend itself
 *        ended the connection before the library wrote it. The read's packets are drained once before `connected` --
 *        the batch's other events come after that drain, with none of their own -- and once after the batch.
 */
TEST(QuicAdapterEndpoint, AReadThatCompletesAHandshakeDrainsItsPacketsBeforeItsConnectedIsTold) {
    namespace t = quic_adapter_read_order_test;
    for (const bool server : {false, true}) {
        SCOPED_TRACE(server ? "server" : "client");
        FakeQuicBackend    *raw = nullptr;
        t::CountingEndpoint endpoint{make_fake(raw)};
        endpoint.raw = raw;
        if (server) {
            ASSERT_TRUE(endpoint.listen(qb::io::uri{"quic://127.0.0.1:0"}, "cert.pem", "key.pem"));
        } else {
            ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        }
        const std::uint64_t id = server ? 5 : 0;
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, id, 0, 0, "h3", {}});
        raw->queued_events.push_back(quic_adapter_held_test::data_event(id, 0, 'a'));
        const int before = raw->drain_packets_calls;
        t::a_read(endpoint);
        EXPECT_EQ(endpoint.at_connected - before, 1) << "connected was told before the read's packets were drained";
        EXPECT_EQ(endpoint.at_data - before, 1) << "a drain came before an event that completes no handshake";
        EXPECT_EQ(raw->drain_packets_calls - before, 2) << "the drain before connected, then the one after the batch";

        raw->queued_events.push_back(quic_adapter_held_test::data_event(id, 0, 'b'));
        const int then = raw->drain_packets_calls;
        t::a_read(endpoint); // no handshake completed: the read's packets after its events, as any read's
        EXPECT_EQ(endpoint.at_data - then, 0) << "a drain came before the events of a read that completes nothing";
        EXPECT_EQ(raw->drain_packets_calls - then, 1);
    }
}

/**
 * @test A class that fails its own transport from a handler of a read's events has the read's packets drained first
 * @brief Huly QB-1284: a read tells its events before it writes its packets; a class's own `fail_transport()` closes
 *        the socket, and from a read's handler it closed it with the read's packets still in the backend, where they
 *        had left before the handlers. They are drained first, as before a close or a backend replaced.
 */
TEST(QuicAdapterEndpoint, AClassThatFailsItsTransportFromAReadsHandlerHasTheReadsPacketsDrainedFirst) {
    namespace t          = quic_adapter_read_order_test;
    FakeQuicBackend *raw = nullptr;
    t::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    const int before      = raw->drain_packets_calls;
    int       at_the_fail = -1;
    endpoint.on_data      = [&](t::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
        ep.fail_transport_now();
        at_the_fail = raw->drain_packets_calls - before;
    };
    t::a_read(endpoint);
    EXPECT_EQ(at_the_fail, 1) << "the class failed its transport with the read's packets still owed";
    EXPECT_EQ(endpoint.closes, 1) << "the failure's close was not told";
}

namespace quic_adapter_backend_names_test {

/// A backend as a program writes one against 3.3.0 -- every function 3.3.0's backend asks for, and nothing of what the
/// library's backend gained since -- with two functions of its own under names the library's gained, of the library's
/// very signatures: the streams its own accounting has left -- none --, and a yes of its own.
struct CountsItsOwnStreams : qb::io::quic::backend {
    int opened = 0;

    [[nodiscard]] std::optional<std::uint64_t>
    local_streams_left(std::uint64_t, qb::io::quic::stream_direction) const noexcept {
        return 0;
    }
    [[nodiscard]] bool
    tells_received_stop_sending() const noexcept {
        return true;
    }

    void
    configure(qb::io::quic::settings const &) override {}
    void
    start_server(qb::io::endpoint const &, std::vector<std::string> const &, qb::io::quic::tls_config const &) override {}
    void
    start_client(qb::io::endpoint const &, qb::io::endpoint const &, std::vector<std::string> const &,
                 qb::io::quic::tls_config const &) override {}
    void
    on_udp_datagram(qb::io::quic::packet_view) override {}
    void
    on_timeout(std::chrono::steady_clock::time_point) override {}
    [[nodiscard]] std::chrono::steady_clock::time_point
    next_timeout() const override {
        return std::chrono::steady_clock::time_point::max();
    }
    [[nodiscard]] bool
    wants_write() const noexcept override {
        return false;
    }
    std::vector<qb::io::quic::packet>
    drain_packets() override {
        return {};
    }
    std::vector<qb::io::quic::backend_event>
    drain_events() override {
        return {};
    }
    [[nodiscard]] std::uint64_t
    open_stream(qb::io::quic::stream_direction) override {
        ++opened;
        return 0;
    }
    [[nodiscard]] std::uint64_t
    open_stream(std::uint64_t, qb::io::quic::stream_direction) override {
        ++opened;
        return 0;
    }
    void
    send_stream_data(std::uint64_t, std::uint64_t, std::span<const std::byte>, bool) override {}
    void
    extend_stream_credit(std::uint64_t, std::uint64_t, std::uint64_t) override {}
    void
    reset_stream(std::uint64_t, std::uint64_t, std::uint64_t) override {}
    void
    stop_stream(std::uint64_t, std::uint64_t, std::uint64_t) override {}
    void
    send_datagram(std::uint64_t, std::span<const std::byte>) override {}
    void
    close_connection(std::uint64_t, std::uint64_t, std::string_view) override {}
    void
    close(std::uint64_t, std::string_view) override {}
    [[nodiscard]] qb::io::quic::stats
    current_stats() const noexcept override {
        return {};
    }
};

} // namespace quic_adapter_backend_names_test

/**
 * @test A backend's own function under a name the library's backend gained since 3.3.0 is not taken for the library's
 * @brief Huly QB-1284: `backend::local_streams_left()` and `backend::tells_received_stop_sending()` were virtual, and a
 *        backend written against 3.3.0 that had a function of its own under one of those names, of the same signature,
 *        overrode it without saying so. Its own "none left" became the connection's stream credit: the endpoint said no
 *        stream could be opened, and a program that reads the credit first -- an HTTP/3 client -- never opened its
 *        stream. The two are public and not virtual; a backend answers through hooks whose last parameter is a type
 *        3.3.0 does not declare, and this one, which overrides neither, tells no credit and no received STOP_SENDING.
 */
TEST(QuicAdapterEndpoint, ABackendsOwnFunctionUnderANameTheLibraryGainedIsNotTakenForTheLibrarys) {
    namespace t                       = quic_adapter_backend_names_test;
    auto *const                   raw = new t::CountsItsOwnStreams;
    qb::io::async::quic::endpoint ep{std::unique_ptr<qb::io::quic::backend>{raw}};
    ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));

    EXPECT_EQ(ep.bidirectional_streams_left(), std::nullopt) << "the backend's own count was read as the connection's stream credit";
    EXPECT_EQ(ep.unidirectional_streams_left(), std::nullopt);
    const qb::io::quic::backend &as_the_library_names_it = *raw;
    EXPECT_FALSE(as_the_library_names_it.tells_received_stop_sending()) << "the backend's own function was taken for the library's";
    static_cast<void>(ep.open_bidirectional_stream());
    EXPECT_EQ(raw->opened, 1) << "the stream was not opened";
    // its own functions mean what they meant, for the code that names its class
    EXPECT_EQ(raw->local_streams_left(0, qb::io::quic::stream_direction::bidirectional), std::optional<std::uint64_t>{0});
    EXPECT_TRUE(raw->tells_received_stop_sending());
}

/**
 * @test One packet drain follows a batch whether or not a handler sent
 * @brief Huly QB-1284: a call's packet drain comes first, as before, and one follows each pass of events that told
 *        something: what the handlers left the backend to write -- an acknowledgement due by then -- leaves once they
 *        have all run, not at the next timer.
 */
TEST(QuicAdapterEndpoint, OnePacketDrainFollowsABatchWhetherOrNotAHandlerSent) {
    namespace t          = quic_adapter_read_order_test;
    FakeQuicBackend *raw = nullptr;
    t::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    auto before = raw->drain_packets_calls;
    endpoint.poll(); // no event: the call's own drain alone
    EXPECT_EQ(raw->drain_packets_calls, before + 1);

    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    before = raw->drain_packets_calls;
    endpoint.poll(); // a handler that sends nothing
    EXPECT_EQ(raw->drain_packets_calls, before + 2) << "the call's drain, then one after the batch";

    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'b'));
    endpoint.on_data = [](t::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
        ep.send_stream_data(0, 0, std::string_view{"x"});
    };
    before = raw->drain_packets_calls;
    endpoint.poll(); // a handler that sends: its send drains at once, as it did
    EXPECT_EQ(raw->drain_packets_calls, before + 3) << "the call's drain, the send's, one after the batch";

    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'c'));
    endpoint.on_data = [raw](t::HeldEndpoint &, qb::io::async::quic::event::stream_data const &) {
        raw->close_on_next_packet_drain = true; // what the drain after this batch writes ends the connection
    };
    endpoint.poll();
    EXPECT_EQ(endpoint.closes, 1) << "the close the drain after the batch queued waited for another call";
}

/**
 * @test A read writes first when a packet drain failed before it, and when it runs under a drain already on the stack
 * @brief Huly QB-1284: the two reads that keep the packets before the events. After a packet drain that failed, the
 *        read's drain is its retry, never behind handlers; under a drain on the stack -- a handler that runs the loop
 *        -- the read's events wait for that drain, and its packets must not.
 */
TEST(QuicAdapterEndpoint, AReadWritesFirstAfterAFailedPacketDrainAndUnderADrainOnTheStack) {
    namespace t          = quic_adapter_read_order_test;
    FakeQuicBackend *raw = nullptr;
    t::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    raw->throw_on_next_packet_drain = true;
    EXPECT_EQ(quic_adapter_held_test::what_throws([&] { endpoint.poll(); }), "packet drain boom");
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    int  drains_at_the_handler = -1;
    auto before                = raw->drain_packets_calls;
    endpoint.on_data           = [&](t::HeldEndpoint &, qb::io::async::quic::event::stream_data const &) {
        drains_at_the_handler = raw->drain_packets_calls - before;
    };
    t::a_read(endpoint);
    EXPECT_EQ(drains_at_the_handler, 1) << "the retry of the failed packet drain waited behind the read's handlers";

    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'b'));
    int nested       = -1;
    endpoint.on_data = [&](t::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
        const auto at = raw->drain_packets_calls;
        t::a_read(ep); // a read under this handler: its events wait for the drain on the stack
        nested = raw->drain_packets_calls - at;
    };
    endpoint.poll();
    EXPECT_EQ(nested, 1) << "a read under a drain on the stack did not drain its packets at once";
}

/**
 * @test A close made from a handler of a read's events drains the read's packets before the backend closes
 * @brief Huly QB-1284: with its events told first, a read still owes its packets when a handler closes -- and the
 *        library writes none of what it owed once closed: a client that closed from its `connected` never sent the
 *        flight that ends its handshake. They are drained first, the connection's close and the endpoint's alike; a
 *        close under a call, whose packets were drained before its events, drains nothing before it.
 */
TEST(QuicAdapterEndpoint, ACloseFromAHandlerOfAReadsEventsDrainsTheReadsPacketsFirst) {
    namespace t = quic_adapter_read_order_test;
    for (const bool the_endpoints : {false, true}) {
        SCOPED_TRACE(the_endpoints ? "close()" : "close_connection()");
        FakeQuicBackend *raw = nullptr;
        t::HeldEndpoint  endpoint{make_fake(raw)};
        ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        const auto closing = [the_endpoints](t::HeldEndpoint &ep, qb::io::async::quic::event::stream_data const &) {
            if (the_endpoints)
                ep.close();
            else
                ep.close_connection(0, 0, "bye");
        };
        const auto at_the_close = [&] {
            return the_endpoints ? raw->packet_drains_at_close : raw->packet_drains_at_close_connection;
        };
        raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
        endpoint.on_data = closing;
        auto before      = raw->drain_packets_calls;
        t::a_read(endpoint);
        EXPECT_EQ(at_the_close() - before, 1) << "the backend was closed with the read's packets still owed";
        if (the_endpoints)
            continue; // closed: no second turn
        raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'b'));
        endpoint.on_data = closing;
        before           = raw->drain_packets_calls;
        endpoint.poll();
        EXPECT_EQ(at_the_close() - before, 1) << "a close under a call drained packets of its own before the backend closed";
    }
}

/**
 * @test A backend that has events at every drain is told one batch more in a call, two more in a read, and the call
 *       returns
 * @brief Huly QB-1284: the packet drain that follows a pass of events asked for the events again each time, until a
 *        pass told nothing -- with a backend that never runs dry, never: the call did not return, where one batch a
 *        call was told. It asks once in a call; from there a pass repeats only when a handler or a credit asked, as
 *        before. The backend here is refilled by its handler, which asks nothing of the endpoint, and gives up after a
 *        thousand events: a call that had not returned by then fails here instead of hanging.
 */
TEST(QuicAdapterEndpoint, ABackendThatNeverRunsDryIsToldOneBatchMoreInACallAndTheCallReturns) {
    namespace t          = quic_adapter_read_order_test;
    FakeQuicBackend *raw = nullptr;
    t::HeldEndpoint  endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    int  told        = 0;
    bool gave_up     = false;
    endpoint.on_data = [&](t::HeldEndpoint &, qb::io::async::quic::event::stream_data const &) {
        if (++told < 1000)
            raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'n')); // never dry: one more at each event
        else
            gave_up = true;
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'a'));
    endpoint.poll();
    EXPECT_FALSE(gave_up) << "the call returned only once its backend ran dry";
    EXPECT_EQ(told, 2) << "a call's batch, and the one the drain after it asked for";

    told = 0;
    t::a_read(endpoint); // the event left queued, then the same
    EXPECT_FALSE(gave_up) << "the read returned only once its backend ran dry";
    EXPECT_EQ(told, 3) << "a read's batch, the one its own packets' drain asked for, and the one the drain after that asked for";
    raw->queued_events.clear();
}

// =============================================================================
// QB-1284: WHAT A READ OWES IS WRITTEN BEFORE THE SOCKET CLOSES OR THE BACKEND GOES -- AND A CLOSE LEFT TO A LATER
// PASS IS A REFUSED START'S ALONE, NEVER LOST
// =============================================================================

namespace quic_adapter_let_go_test {

using quic_adapter_read_order_test::a_read;

using quic_adapter_kill_test::counting_peer;

/// The address of `peer` as a QUIC endpoint connects to it.
inline qb::io::uri
uri_of(counting_peer const &peer) {
    return qb::io::uri{"quic://127.0.0.1:" + std::to_string(peer.socket.local_endpoint().port())};
}

/// What a read left its backend to write: one datagram for `peer` -- an acknowledgement, say.
inline void
owe_a_datagram(FakeQuicBackend &backend, counting_peer const &peer) {
    qb::io::quic::packet owed;
    owed.remote = peer.at();
    owed.payload.assign(24, std::byte{'a'});
    backend.queued_packets.push_back(std::move(owed));
}

inline qb::io::quic::backend_event
close_event(std::uint64_t connection_id) {
    qb::io::quic::backend_event ev;
    ev.type              = qb::io::quic::backend_event::kind::connection_closed;
    ev.connection_id     = connection_id;
    ev.connection_reason = qb::io::quic::disconnect_reason::application_close;
    return ev;
}

/// An endpoint whose handlers of a stream's data and of a close run what the case armed, and that writes down the ids
/// of the closes it is told; a class's own failure of its transport is the case's to make.
struct Armed : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    std::function<void(Armed &)>                                                        on_data;
    std::function<void(Armed &, qb::io::async::quic::event::connection_closed const &)> on_close;
    std::vector<std::uint64_t>                                                          closes;

    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        if (on_data)
            on_data(*this);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        closes.push_back(ev.connection_id);
        if (on_close)
            on_close(*this, ev);
    }
    void
    fail_now() {
        fail_transport(9, "a class's own failure");
    }
};

/// Passes of the loop, none waiting: a timer due now is served.
inline void
loop_passes(int n) {
    for (int i = 0; i < n; ++i) {
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

} // namespace quic_adapter_let_go_test

/**
 * @test A close from a handler of a read's events writes the read's packets first over a backend handed over too
 * @brief Huly QB-1284: close() wrote what a read owed only before the close of a backend a start of its own returned
 *        on; over one `set_backend()` put in place on a live endpoint -- reads serve it all the same -- its end closed
 *        the socket with the read's packets in the backend: the datagram the read owed was never written. Every
 *        socket closed and every backend taken away goes through one function that writes them first.
 */
TEST(QuicAdapterEndpoint, ACloseFromAReadsHandlerWritesTheReadsPacketsFirstOverABackendHandedOverToo) {
    namespace t = quic_adapter_let_go_test;
    for (const bool handed_over : {false, true}) {
        SCOPED_TRACE(handed_over ? "a backend set_backend() handed over" : "the backend connect() started");
        t::counting_peer peer;
        ASSERT_TRUE(peer.bound);
        FakeQuicBackend *raw = nullptr;
        t::Armed         endpoint{make_fake(raw)};
        ASSERT_TRUE(endpoint.connect(t::uri_of(peer)));
        endpoint.poll();
        const int        before = peer.after_a_quiet_wait();
        FakeQuicBackend *target = raw;
        if (handed_over)
            endpoint.set_backend(make_fake(target));
        t::owe_a_datagram(*target, peer);
        target->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'x'));
        endpoint.on_data = [](t::Armed &ep) {
            ep.close();
        };
        t::a_read(endpoint);
        EXPECT_EQ(endpoint.current_state(), qb::io::async::quic::endpoint::state::closed);
        EXPECT_EQ(peer.after_a_quiet_wait() - before, 1) << "the socket closed with the read's datagram in the backend";
    }
}

/**
 * @test A start that throws from a read's handler writes the read's packets before its socket closes, when the write
 *       before the old socket closed had failed
 * @brief Huly QB-1284: a start on a closed endpoint writes what a read owes before it releases the old socket; when
 *        that drain throws, the packets stay owed, and a start that then threw closed the socket it had bound without
 *        writing them -- the read's own drain after its handlers found the socket closed and dropped them. In both
 *        roles.
 */
TEST(QuicAdapterEndpoint, AStartThatThrowsFromAReadsHandlerWritesWhatTheReadOwesBeforeItsSocketCloses) {
    namespace t = quic_adapter_let_go_test;
    for (const bool server : {false, true}) {
        SCOPED_TRACE(server ? "listen()" : "connect()");
        t::counting_peer peer;
        ASSERT_TRUE(peer.bound);
        FakeQuicBackend  *raw = nullptr;
        t::Armed          endpoint{make_fake(raw)};
        const qb::io::uri at    = server ? qb::io::uri{"quic://127.0.0.1:0"} : t::uri_of(peer);
        const auto        start = [&](t::Armed &ep) {
            return server ? ep.listen(at, "cert.pem", "key.pem") : ep.connect(at);
        };
        ASSERT_TRUE(start(endpoint));
        endpoint.poll();
        const int before = peer.after_a_quiet_wait();
        t::owe_a_datagram(*raw, peer);
        raw->queued_events.push_back(t::close_event(0)); // the client's connection, the server's listener
        std::string start_threw;
        endpoint.on_close = [&](t::Armed &ep, qb::io::async::quic::event::connection_closed const &) {
            raw->throw_on_next_packet_drain = true; // the write before the old socket is released fails...
            raw->throw_on_start             = true; // ...and the start then throws

            start_threw = quic_adapter_held_test::what_throws([&] { static_cast<void>(start(ep)); });
        };
        EXPECT_EQ(quic_adapter_held_test::what_throws([&] { t::a_read(endpoint); }), "packet drain boom");
        EXPECT_EQ(start_threw, "start boom");
        EXPECT_EQ(peer.after_a_quiet_wait() - before, 1) << "the start's socket closed with the read's datagram in it";
    }
}

/**
 * @test A class's own failure of its transport from a peer's close is told by the call that told that close -- a
 *       poll(), a close()
 * @brief Huly QB-1284: a start from a close's handler refused at once has its close told at a later pass; any
 *        `fail_transport()` under a close's handler was left to that pass too. Its close came a pass later, two polls
 *        never told it, and under close() -- whose timer is set aside, then stopped -- nothing ever did. Only that
 *        start's close waits: every other one is told by the telling under way, as before.
 */
TEST(QuicAdapterEndpoint, AClassThatFailsItsTransportFromAPeersCloseIsToldItsCloseByTheCallThatToldThatClose) {
    namespace t = quic_adapter_let_go_test;
    for (const bool under_close : {false, true}) {
        SCOPED_TRACE(under_close ? "the peer's close told by close()" : "the peer's close told by poll()");
        FakeQuicBackend *raw = nullptr;
        t::Armed         server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "cert.pem", "key.pem"));
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        raw->stats.active_connections = 1;
        server.poll();
        server.on_close = [](t::Armed &ep, qb::io::async::quic::event::connection_closed const &ev) {
            if (ev.connection_id == 5)
                ep.fail_now();
        };
        raw->queued_events.push_back(t::close_event(5));
        raw->stats.active_connections = 0;
        if (under_close)
            server.close();
        else
            server.poll();
        EXPECT_EQ(server.closes, (std::vector<std::uint64_t>{5, 0})) << "the failure's close was left to a later pass";
        t::loop_passes(3);
        server.poll();
        EXPECT_EQ(server.closes, (std::vector<std::uint64_t>{5, 0})) << "told again";
        server.close();
    }
}

/**
 * @test A close left to a later pass is told by a close() or by a start that comes before that pass
 * @brief Huly QB-1284: the close of a start a close's handler made, refused at once, waits for the timer's next pass.
 *        A close() before it stops that timer, and a start releases the socket it serves: each lets the closes left
 *        waiting go, told in their order by its own drain or by the start's outcome. Left waiting, they were told by
 *        nothing -- the timer gone. Here the start throws: its close, the endpoint's own, is told after it.
 */
TEST(QuicAdapterEndpoint, ACloseLeftToALaterPassIsToldByACloseOrAStartBeforeThatPass) {
    namespace t = quic_adapter_let_go_test;
    for (const bool by_close : {true, false}) {
        SCOPED_TRACE(by_close ? "close()" : "connect(), which throws");
        FakeQuicBackend *raw = nullptr;
        t::Armed         client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        client.poll();
        client.on_close = [&](t::Armed &ep, qb::io::async::quic::event::connection_closed const &) {
            if (ep.closes.size() != 1)
                return;
            raw->fail_next_start_flush = true; // its first datagram refused by the system
            static_cast<void>(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        };
        raw->queued_events.push_back(t::close_event(0));
        client.poll();
        ASSERT_EQ(client.closes.size(), 1u) << "the refused start's close was not left to a later pass";
        if (by_close) {
            client.close();
        } else {
            raw->throw_on_start = true;
            const auto again    = [&] {
                static_cast<void>(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            };
            EXPECT_EQ(quic_adapter_held_test::what_throws(again), "start boom");
        }
        EXPECT_EQ(client.closes.size(), 2u) << "the close left to a later pass was not told before the call returned";
        t::loop_passes(3);
        EXPECT_EQ(client.closes.size(), 2u) << "told again, or only by a later pass";
        client.close();
    }
}

namespace quic_adapter_let_go_test {

/// An endpoint whose reap, once armed, keeps a close for another pass: its own close queued, then a start that throws
/// -- the take-out keeps that close -- and the next packet drain queues another, drained only if a pass asks.
struct OnceMore : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    FakeQuicBackend *raw    = nullptr;
    bool             armed  = false;
    bool             done   = false;
    int              closes = 0;

    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        ++closes;
    }
    void
    after_dispatch_events() override {
        if (!armed || std::exchange(done, true))
            return;
        raw->queued_events.push_back(close_event(0)); // the take-out keeps it: the endpoint's own close
        raw->throw_on_start = true;                   // the start throws: the close stays kept, told by another pass
        const auto again    = [&] {
            static_cast<void>(connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        };
        static_cast<void>(quic_adapter_held_test::what_throws(again));
        raw->close_on_next_packet_drain = true; // the next packet drain queues a close
    }
    void
    fail_now() {
        fail_transport(9, "a class's own failure");
    }
};

} // namespace quic_adapter_let_go_test

/**
 * @test The packet drain after a failed drain of events asks for no pass more, and leaves a call's one pass more to a
 *       later pass that tells
 * @brief Huly QB-1284: a pass whose drain of the backend's events throws ends there, its packet drain made; that drain
 *        asks for the events no more, and the one pass more a call's told passes may ask for is still the call's: a
 *        later pass of it -- closes a start the reap made kept, told -- asks once, and what its packet drain queued is
 *        drained in the call. Spent by the failed pass, it was left in the backend.
 */
TEST(QuicAdapterEndpoint, TheDrainAfterAFailedEventDrainLeavesTheCallsOnePassMoreToALaterPass) {
    namespace t          = quic_adapter_let_go_test;
    FakeQuicBackend *raw = nullptr;
    t::OnceMore      endpoint{make_fake(raw)};
    endpoint.raw = raw;
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.poll();
    raw->throw_on_next_event_drain = true;
    endpoint.armed                 = true;
    EXPECT_NE(quic_adapter_held_test::what_throws([&] { endpoint.fail_now(); }), "");
    EXPECT_TRUE(endpoint.done);
    EXPECT_EQ(raw->queued_events.size(), 0u) << "no pass asked for the events after the later pass's packet drain";
    raw->queued_events.clear();
}

// =============================================================================
// QB-1283: A HAND-OVER WITH NOTHING TO DELIVER IS ANSWERED IN LINE -- AND ONLY THAT ONE
// =============================================================================

namespace quic_adapter_hand_over_test {

/// A stream session of 4-byte frames whose frame handler runs what the case armed, and which counts its ends. `Eos`:
/// whether it has an on(event::eos) -- a session that has one is told at every hand-over, one that has none is not
/// handed over when it has nothing to deliver.
template <bool Eos>
class Session : public qb::io::use<Session<Eos>>::quic::session {
public:
    using Base = typename qb::io::use<Session<Eos>>::quic::session;
    explicit Session(std::uint64_t stream_id)
        : Base(stream_id) {}
    struct frame {
        std::string text;
    };
    static inline std::function<void(Session &, std::string const &)> at_frame;
    static inline std::function<void(Session &)>                      at_end; ///< run by its on(event::disconnected)
    static inline int                                                 ends = 0, eos = 0;

    void
    on(frame &&f) {
        if (at_frame)
            at_frame(*this, f.text);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++ends;
        if (at_end)
            at_end(*this);
    }
    void
    on(qb::io::async::event::eos &&)
    requires Eos
    {
        ++eos;
    }
    /// What a session with no protocol is told of its input: runs what the case armed.
    void
    on(qb::io::async::event::pending_read &&) {
        if (at_frame)
            at_frame(*this, {});
    }
};

template <bool Eos>
class FourBytes final : public qb::io::async::AProtocol<Session<Eos>> {
public:
    explicit FourBytes(Session<Eos> &session) noexcept
        : qb::io::async::AProtocol<Session<Eos>>(session) {}
    std::size_t
    getMessageSize() noexcept final {
        return this->_io.pendingRead() >= 4 ? 4 : 0;
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(typename Session<Eos>::frame{std::string(this->_io.in().begin(), size)});
    }
    void
    reset() noexcept final {}
};

template <bool Eos>
class Connector : public qb::io::async::quic::connector<Connector<Eos>, Session<Eos>> {
public:
    using qb::io::async::quic::connector<Connector<Eos>, Session<Eos>>::connector;
    bool raw             = false; ///< its sessions get no protocol: their input is told as it comes
    bool end_at_creation = false; ///< its sessions' protocol is ended as they are created, nothing published
    void
    on(Session<Eos> &session) {
        if (raw)
            return;
        session.template switch_protocol<FourBytes<Eos>>(session);
        if (end_at_creation)
            session.close_after_deliver();
    }
    void
    on(qb::io::async::quic::event::stream_data const &) {}
};

/// A stream session of a type of one's own whose reads may throw: its `pendingWrite()` is not `noexcept`, and throws once
/// its read armed it. No `on(event::eos)`: nothing else sends its hand-over the full way.
class ReadsThatMayThrow {
public:
    explicit ReadsThatMayThrow(std::uint64_t stream_id) noexcept
        : _stream_id(stream_id) {}

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return _stream_id;
    }
    [[nodiscard]] std::uint64_t
    connection_id() const noexcept {
        return _connection_id;
    }
    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) noexcept {
        _connection_id = connection_id;
        _stream_id     = stream_id;
    }
    void
    dispose() noexcept {}
    [[nodiscard]] std::size_t
    pendingWrite() const {
        if (std::exchange(throw_at_next_read, false))
            throw std::runtime_error("a read of the session's output threw");
        return _out.size();
    }
    [[nodiscard]] qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    bool
    append(std::string_view data) {
        std::memcpy(_in.allocate_back(data.size()), data.data(), data.size());
        return true;
    }
    /// Its read takes all of its input, and arms the throw of the next read of its output: its hand-over's.
    bool
    process() {
        _in.reset();
        throw_at_next_read = true;
        return true;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }

    static inline bool throw_at_next_read = false;

private:
    std::uint64_t             _connection_id = 0;
    std::uint64_t             _stream_id     = 0;
    qb::allocator::pipe<char> _in;
    qb::allocator::pipe<char> _out;
};

class OwnTypeConnector : public qb::io::async::quic::connector<OwnTypeConnector, ReadsThatMayThrow> {
public:
    using connector::connector;
};

} // namespace quic_adapter_hand_over_test

/**
 * @test A session that published nothing is still handed over when it ended, when its protocol ended it, and when it
 *       has an on(event::eos) to tell
 * @brief Huly QB-1283: after each data event the registry hands the session's output to the endpoint; a session that
 *        is connected, with nothing to deliver, no protocol's end and no on(event::eos), is answered in line. Each of
 *        the three others must still be handed over with an empty output: one that disconnected under its read has its
 *        stream reset, one whose protocol ended it (close_after_deliver()) has its stream finished, one that has an
 *        on(event::eos) is told it.
 */
TEST(QuicAdapterConnector, ASessionWithNothingToDeliverIsStillHandedOverWhenItEndedOrHasAnEosToTell) {
    namespace t = quic_adapter_hand_over_test;
    using quiet = t::Session<false>;
    {
        // A session with no protocol that disconnects from its on(event::pending_read): its read still says "go on",
        // and it is the hand-over that finds it ended, nothing published, and resets its stream.
        FakeQuicBackend    *raw = nullptr;
        t::Connector<false> client{make_fake(raw)};
        client.raw = true;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        quiet::ends     = 0;
        quiet::at_frame = [](quiet &session, std::string const &) {
            session.disconnect();
        };
        quic_adapter_test::queue_stream_data(*raw, 0, 1, "stop");
        client.poll();
        EXPECT_EQ(quiet::ends, 1) << "the session was not told its end";
        EXPECT_EQ(raw->reset_stream_calls, 1) << "a session that ended with nothing to deliver left its stream unreset";
        EXPECT_EQ(raw->send_stream_data_calls, 0);
    }
    {
        // A session whose protocol was ended before its first read -- close_after_deliver() from its creation hook,
        // nothing published --: its read takes nothing and leaves it connected, and it is the hand-over that ends it
        // and finishes its stream.
        FakeQuicBackend    *raw = nullptr;
        t::Connector<false> client{make_fake(raw)};
        client.end_at_creation = true;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        quiet::ends     = 0;
        quiet::at_frame = nullptr;
        quic_adapter_test::queue_stream_data(*raw, 0, 1, "end!");
        client.poll();
        EXPECT_EQ(raw->reset_stream_calls, 0) << "a session its protocol ended was reset";
        EXPECT_EQ(raw->send_stream_data_calls, 1) << "its stream was not finished: no FIN";
        EXPECT_TRUE(raw->sent_stream_fin);
        EXPECT_EQ(quiet::ends, 1);
    }
    quiet::at_frame = nullptr;
    {
        using telling          = t::Session<true>;
        FakeQuicBackend   *raw = nullptr;
        t::Connector<true> client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        telling::eos = 0;
        quic_adapter_test::queue_stream_data(*raw, 0, 1, "data"); // a frame its handler answers nothing to
        client.poll();
        EXPECT_EQ(telling::eos, 1) << "a session with an on(event::eos) was not told it after a read that published nothing";
        EXPECT_EQ(raw->send_stream_data_calls, 0);
    }
}

/**
 * @test A session of one's own type whose reads may throw is handed over the full way: what its read throws goes on,
 *       the process lives
 * @brief Huly QB-1283: the hand-over answered in line reads whether the session has an output in a `noexcept` test; a
 *        type of one's own whose `pendingWrite()` is not `noexcept` is handed over the full way, which settles what it
 *        throws and lets it go on, as before. Read in line, the throw ended the process (`std::terminate()`).
 */
TEST(QuicAdapterConnector, ASessionOfOnesOwnTypeWhoseReadsMayThrowIsHandedOverTheFullWay) {
    namespace t                              = quic_adapter_hand_over_test;
    t::ReadsThatMayThrow::throw_at_next_read = false;
    FakeQuicBackend    *raw                  = nullptr;
    t::OwnTypeConnector client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "data");
    EXPECT_EQ(quic_adapter_held_test::what_poll_throws(client), "a read of the session's output threw")
        << "what the read of the session's output threw at its hand-over did not go on";
    EXPECT_FALSE(t::ReadsThatMayThrow::throw_at_next_read) << "the session's read was not followed by its hand-over: the case "
                                                              "proves nothing";
    EXPECT_EQ(raw->send_stream_data_calls, 0);
}

/**
 * @test A session its own end lets go from the registry, told by its hand-over after a data event, is held across that
 *       hand-over
 * @brief Huly QB-1283: after each data event the registry hands the session's output over, the session held across it:
 *        the hand-over runs the program's code -- the session's on(event::disconnected) when its protocol ended it --,
 *        which may let it go. A session with nothing to hand over runs none, and is not held. Unheld, the session the
 *        handler let go was freed under its own end, and the hand-over read it after: a heap-use-after-free under ASan.
 */
TEST(QuicAdapterConnector, ASessionItsOwnEndLetsGoAtItsHandOverIsHeldAcrossIt) {
    namespace t             = quic_adapter_hand_over_test;
    using quiet             = t::Session<false>;
    FakeQuicBackend    *raw = nullptr;
    t::Connector<false> client{make_fake(raw)};
    client.end_at_creation = true; // its protocol ended as it is created: its first read's hand-over delivers and ends it
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    quiet::ends     = 0;
    quiet::at_frame = nullptr;
    bool let_go     = false;
    quiet::at_end   = [&client, &let_go](quiet &session) {
        client.unregisterSession(session.connection_id(), session.id());
        let_go = true;
    };
    quic_adapter_test::queue_stream_data(*raw, 0, 1, "end!");
    client.poll();
    quiet::at_end = nullptr;
    ASSERT_TRUE(let_go) << "the session's end was not told at its hand-over: the case proves nothing";
    EXPECT_EQ(quiet::ends, 1);
    EXPECT_EQ(client.stream_session(0, 1), nullptr) << "the session its own end let go is still registered";
}

namespace quic_adapter_program_names_test {

/// What the program calls a server: the game server a player is attached to. It is told of things too.
struct GameServer {
    int told = 0;
    template <typename Session>
    void
    disconnected(Session &) noexcept {
        ++told;
    }
};
inline GameServer the_game_server;

class AttachedHost;

/// A session of a QUIC server whose class declares a `server()` of its own, which returns the game server.
class AttachedSession : public qb::io::use<AttachedSession>::quic::client<AttachedHost> {
public:
    using Base = qb::io::use<AttachedSession>::quic::client<AttachedHost>;
    AttachedSession(AttachedHost &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
    [[nodiscard]] GameServer &
    server() noexcept {
        return the_game_server;
    }
    void
    on(qb::io::async::event::disconnected &&) {
        if (at_disconnected)
            std::exchange(at_disconnected, nullptr)();
    }
    static inline std::function<void()> at_disconnected;
};

class AttachedHost : public qb::io::async::quic::server<AttachedHost, AttachedSession> {
public:
    using server::server;
    void
    on(AttachedSession &) {}
};

} // namespace quic_adapter_program_names_test

/**
 * @test A session whose class declares a `server()` of its own runs its handler under a frame of the endpoint of the
 *       server it has, and that server is the one told of its end
 * @brief Huly QB-1284: a session's own dispose() reached its server by the name `server()` looked up in the session's
 *        class -- the program's. One of its own there, returning an object of the program's, answered: that object is
 *        no endpoint, so the session's on(event::disconnected) ran under no frame -- an endpoint destroyed from it was
 *        no longer refused --, and that object was told of the session's end in place of qb's server, which kept the
 *        session. The server is the one the session's base has.
 */
TEST(QuicAdapterLifetime, ASessionWithAServerOfItsOwnEndsUnderAFrameOfItsServersEndpointAndIsForgottenByIt) {
    namespace n          = quic_adapter_program_names_test;
    FakeQuicBackend *raw = nullptr;
    n::AttachedHost  server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
    raw->stats.active_connections = 1;
    server.poll();
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(server.session_count(), 1u);
    ASSERT_EQ(&session->server(), &n::the_game_server) << "the class's own server() is not the one its name finds: the case proves nothing";
    auto &endpoint = static_cast<qb::io::async::quic::endpoint &>(server);
    bool  reached = false, framed = false;
    n::the_game_server.told             = 0;
    n::AttachedSession::at_disconnected = [&] {
        reached = true;
        framed  = endpoint.*qb::io::test::private_member<n::node_chain>::pointer != nullptr;
    };
    session->disconnect();
    session->dispose(); // its own, from outside every call of the endpoint: no frame but the session's
    ASSERT_TRUE(reached) << "the session's handler did not run: the case proves nothing";
    EXPECT_TRUE(framed) << "the session's on(event::disconnected) ran under no frame of its server's endpoint";
    EXPECT_EQ(n::the_game_server.told, 0) << "the session's end was told to the object its own server() returns";
    EXPECT_EQ(server.session_count(), 0u) << "qb's server was not told of the session's end: it kept the session";
}

// =============================================================================
// QB-1284: A CREDIT GIVEN UNDER A DISPATCH ASKS FOR THE EVENTS AGAIN
// =============================================================================

namespace quic_adapter_credit_ask_test {

/// A datagram event that carries `text`.
inline qb::io::quic::backend_event
datagram(std::string_view text) {
    qb::io::quic::backend_event event;
    event.type          = qb::io::quic::backend_event::kind::datagram;
    event.connection_id = 0;
    for (const char c : text)
        event.payload.push_back(static_cast<std::byte>(c));
    return event;
}

/// An endpoint that writes down the datagrams it is told, each followed by a space, and runs what the case armed.
class Told final : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::string                                      told;
    std::function<void(Told &, std::string const &)> at;

protected:
    void
    dispatch(qb::io::async::quic::event::datagram const &ev) override {
        const std::string text(ev.payload);
        told += text + ' ';
        if (at)
            at(*this, text);
    }
};

} // namespace quic_adapter_credit_ask_test

/**
 * @test What a backend put in place under a credit already holds is told in the call that credited
 * @brief Huly QB-1284: a credit given under a dispatch asks the drain on the stack for its events again. A handler
 *        credits, then puts a second backend in place (`set_backend()`, which drops the packets owed with the first),
 *        in a pass after the one the drain makes for what a pass told, which is spent: without the credit's own ask,
 *        no pass follows, and what the second backend holds is told at the next drain -- after the call returned. A
 *        program 3.3.0 runs: it told it in the same call.
 */
TEST(QuicAdapterEndpoint, WhatABackendPutInPlaceUnderACreditHoldsIsToldInTheCallThatCredited) {
    namespace t          = quic_adapter_credit_ask_test;
    FakeQuicBackend *raw = nullptr;
    t::Told          endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    FakeQuicBackend *second = nullptr;
    auto             next   = make_fake(second);
    second->queued_events.push_back(t::datagram("z"));
    bool credited = false;
    endpoint.at   = [&raw, &next, &credited](t::Told &ep, std::string const &text) {
        if (text == "a") {
            raw->queued_events.push_back(t::datagram("p")); // what the backend queues under the send
            ep.send_stream_data(0, 0, std::string_view{"s"});
        } else if (text == "p") {
            ep.extend_stream_credit(0, 0, 1);
            credited = raw->extend_stream_credit_calls == 1;
            raw      = nullptr;              // the first backend goes with set_backend(): never read after
            ep.set_backend(std::move(next)); // the packets the credit owes go with it
        }
    };
    raw->queued_events.push_back(t::datagram("a"));
    endpoint.poll();
    endpoint.at = nullptr;
    ASSERT_TRUE(credited) << "the credit was not made under the dispatch: the case proves nothing";
    ASSERT_EQ(endpoint.backend(), second) << "the second backend was not put in place: the case proves nothing";
    EXPECT_EQ(endpoint.told, "a p z ") << "what the backend put in place under the credit holds was not told in the call "
                                          "that credited";
}

/**
 * @test What a backend queues under a credit given after a failed packet drain is told in the call that credited
 * @brief Huly QB-1284: a credit given under a dispatch asks the drain on the stack for its events again. A packet drain
 *        of that drain failed -- held, and never tried again in it --; a later handler credits, and the backend
 *        queues an event under the credit: no drain of packets follows to ask for the events, and without the
 *        credit's own ask that event is told at the next drain, after the call returned.
 */
TEST(QuicAdapterEndpoint, WhatABackendQueuesUnderACreditAfterAFailedPacketDrainIsToldInTheCallThatCredited) {
    namespace t          = quic_adapter_credit_ask_test;
    FakeQuicBackend *raw = nullptr;
    t::Told          endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.at = [raw](t::Told &ep, std::string const &text) {
        if (text == "a") {
            raw->queued_events.push_back(t::datagram("x")); // queued before the packet drain that follows this pass ...
            raw->throw_on_next_packet_drain = true;         // ... which fails
        } else if (text == "x") {
            raw->credit_step = [raw] {
                raw->queued_events.push_back(t::datagram("y")); // what the backend queues under the credit
            };
            ep.extend_stream_credit(0, 0, 1);
        }
    };
    raw->queued_events.push_back(t::datagram("a"));
    EXPECT_THROW(endpoint.poll(), std::runtime_error) << "the failed packet drain did not go on from the call";
    endpoint.at = nullptr;
    ASSERT_EQ(raw->extend_stream_credit_calls, 1) << "the credit was not made under the dispatch: the case proves nothing";
    ASSERT_FALSE(raw->throw_on_next_packet_drain) << "no packet drain failed: the case proves nothing";
    EXPECT_EQ(endpoint.told, "a x y ") << "what the backend queued under the credit was not told in the call that credited";
}

// =============================================================================
// QB-1283: A SESSION DISPOSED OF IS HANDED OVER THE FULL WAY, WHATEVER ITS CLASS'S OWN is_connected() SAYS
// =============================================================================

namespace quic_adapter_disposed_test {

class Connector;

/// A stream session of qb's own base, whose class has an `is_connected()` and an `is_disposed()` of the program's: the player
/// is there, whatever becomes of the stream. Its read, once armed, takes it out of the registry and registers another
/// session for its stream, which is disposed of at once: after the read, the registry holds a session disposed of whose class says it
/// is connected.
class SaysConnected : public qb::io::use<SaysConnected>::quic::session {
public:
    using Base = qb::io::use<SaysConnected>::quic::session;
    explicit SaysConnected(std::uint64_t stream_id)
        : Base(stream_id) {}

    [[nodiscard]] bool
    is_connected() const noexcept {
        return true;
    }
    [[nodiscard]] bool
    is_disposed() const noexcept {
        return false;
    }
    /// What a session with no protocol is told of its input.
    void on(qb::io::async::event::pending_read &&);

    static inline Connector *owner                = nullptr;
    static inline bool       replace_at_next_read = false;
    static inline bool       replaced             = false; ///< a session was registered in its place and disposed of
};

class Connector : public qb::io::async::quic::connector<Connector, SaysConnected> {
public:
    using connector::connector;
    int told = 0;
    void
    on(qb::io::async::quic::event::stream_data const &) {
        ++told;
    }
};

inline void
SaysConnected::on(qb::io::async::event::pending_read &&) {
    if (std::exchange(replace_at_next_read, false)) {
        const auto its_connection = connection_id(), its_stream = id();
        owner->unregisterSession(its_connection, its_stream); // this session leaves the registry: the read holds it
        if (auto *const fresh = owner->registerSession(its_connection, its_stream)) {
            fresh->dispose(); // another one has its stream, disposed of at once: with no server, it stays registered
            replaced = fresh->Base::is_disposed();
        }
    }
}

} // namespace quic_adapter_disposed_test

/**
 * @test A data event whose stream's session was disposed of under its read is not told to the facade, though that
 *       session says it is connected
 * @brief Huly QB-1283: after each data event the registry hands over the session it holds for the stream -- the one
 *        fed, or one a handler under the read registered in its place. One disposed of is answered `stream_end::gone`
 *        by the full hand-over, and the facade's `on(event::stream_data)` is not told the data. Whether it is disposed of is
 *        its io base's to say (Huly QB-1284): answered from the program's `is_connected()`, it was taken for a
 *        session with nothing to hand over, and the facade was told.
 */
TEST(QuicAdapterConnector, ADataEventWhoseStreamsSessionWasDisposedOfUnderItsReadIsNotToldToTheFacade) {
    namespace t          = quic_adapter_disposed_test;
    FakeQuicBackend *raw = nullptr;
    t::Connector     client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    t::SaysConnected::owner                = &client;
    t::SaysConnected::replace_at_next_read = true;
    quic_adapter_test::queue_stream_data(*raw, 0, 0, "data"); // a bidirectional stream: both halves ours
    client.poll();
    t::SaysConnected::owner = nullptr;
    ASSERT_FALSE(t::SaysConnected::replace_at_next_read) << "the session was not read: the case proves nothing";
    ASSERT_TRUE(t::SaysConnected::replaced) << "no session was registered in its place and disposed of: the case proves nothing";
    EXPECT_EQ(client.stream_session(0, 0), nullptr) << "the registry still holds the session disposed of";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream its disposal left unended was not reset";
    EXPECT_EQ(client.told, 0) << "the facade was told the data of a stream whose session the registry holds disposed of";
}

// =============================================================================
// QB-1283: A SESSION DISPOSED OF IS LEFT ALONE AT ITS HAND-OVER -- NOTHING OF ITS OUTPUT LEAVES -- AND ITS STREAM, LEFT
// UNENDED, IS ENDED AS EVERY STREAM A DISPOSAL LEFT UNENDED: REMEMBERED AS ENDED, RESET
// =============================================================================

namespace quic_adapter_disposed_output_test {

class Connector;

/// A stream session of qb's own base, whose class has an `is_connected()` and an `is_disposed()` of the program's: the player
/// is there, whatever becomes of the stream. Its read, once armed, takes it out of the registry and registers another
/// session for its stream, which writes nine bytes and is disposed of at once: after the read, the registry holds a session disposed of whose
/// class says it is connected.
class SaysConnected : public qb::io::use<SaysConnected>::quic::session {
public:
    using Base = qb::io::use<SaysConnected>::quic::session;
    explicit SaysConnected(std::uint64_t stream_id)
        : Base(stream_id) {}

    [[nodiscard]] bool
    is_connected() const noexcept {
        return true;
    }
    [[nodiscard]] bool
    is_disposed() const noexcept {
        return false;
    }
    /// What a session with no protocol is told of its input.
    void on(qb::io::async::event::pending_read &&);

    static inline Connector *owner                = nullptr;
    static inline bool       replace_at_next_read = false;
    static inline bool       replaced             = false; ///< a session was registered in its place and disposed of
};

class Connector : public qb::io::async::quic::connector<Connector, SaysConnected> {
public:
    using connector::connector;
    int told = 0;
    void
    on(qb::io::async::quic::event::stream_data const &) {
        ++told;
    }
};

inline void
SaysConnected::on(qb::io::async::event::pending_read &&) {
    if (std::exchange(replace_at_next_read, false)) {
        const auto its_connection = connection_id(), its_stream = id();
        owner->unregisterSession(its_connection, its_stream); // this session leaves the registry: the read holds it
        if (auto *const fresh = owner->registerSession(its_connection, its_stream)) {
            fresh->publish("disposed!", std::size_t{9}); // what it had written when it ended
            fresh->dispose();                            // another one has its stream, disposed of at once: with no server, it stays registered
            replaced = fresh->Base::is_disposed() && fresh->pendingWrite() == 9u;
        }
    }
}

} // namespace quic_adapter_disposed_output_test

/**
 * @test The hand-over of a session disposed of that says it is connected sends nothing of its output, and ends its stream
 *       as a disposal outside its end leaves it: forgotten, reset
 * @brief Huly QB-1283: a data event's hand-over sends the session the registry holds for the stream the full way when it
 *        was disposed of. That way read the disposal behind the `is_connected()` its class said alone: one that still says
 *        it is connected once disposed of had its output written on the stream, answered `gone`, and its stream left
 *        neither reset nor finished -- open on both sides until a datagram more came for it. A session its io base says
 *        is disposed of is left alone, and a stream its disposal left unended is ended as the registry ends every such
 *        stream: remembered as ended, the session forgotten, the stream reset with code 1.
 */
TEST(QuicAdapterConnector, AHandOverOfASessionDisposedOfThatSaysConnectedSendsNothingAndResetsItsStream) {
    namespace t          = quic_adapter_disposed_output_test;
    FakeQuicBackend *raw = nullptr;
    t::Connector     client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    t::SaysConnected::owner                = &client;
    t::SaysConnected::replace_at_next_read = true;
    t::SaysConnected::replaced             = false;
    quic_adapter_test::queue_stream_data(*raw, 0, 0, "data"); // a bidirectional stream: both halves ours
    client.poll();
    t::SaysConnected::owner = nullptr;
    ASSERT_TRUE(t::SaysConnected::replaced) << "no session with output was disposed of in place: the case proves nothing";
    EXPECT_EQ(raw->sent_stream_bytes, 0u) << "the output of a session disposed of reached its stream";
    EXPECT_EQ(raw->send_stream_data_calls, 0);
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream its disposal left unended was not reset";
    EXPECT_EQ(raw->reset_stream_code, 1u);
    EXPECT_EQ(client.stream_session(0, 0), nullptr) << "the registry still holds the session disposed of";
    EXPECT_EQ(client.told, 0) << "the facade was told the data of a stream whose session was disposed of";
}

/**
 * @test The flush of a session of qb's own disposed of directly, its output queued, sends nothing and ends its stream
 *       as a disposal outside its end leaves it
 * @brief Huly QB-1283: a session with no server hands nothing back at its `dispose()`, and stays registered. Its flush
 *        answered `gone` and gave its input back, and its stream stayed open -- reset only at a datagram more for it,
 *        where a session with a server has it reset after the endpoint's next drain. One rule for every stream a
 *        disposal left unended: remembered as ended, the session forgotten, the stream reset with code 1.
 */
TEST(QuicAdapterConnector, AFlushOfASessionDisposedOfDirectlyEndsItsStreamAsADisposalLeavesIt) {
    FakeQuicBackend  *raw = nullptr;
    SessionQuicClient client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    auto *const session = client.open_bidirectional_stream_session();
    ASSERT_NE(session, nullptr);
    const auto stream_id = session->id();
    session->publish("left!", std::size_t{5});
    session->dispose(); // its own, with no server to hand it back: it stays registered
    ASSERT_EQ(client.stream_session(0, stream_id), session) << "the session disposed of left the registry: the case proves nothing";
    EXPECT_FALSE(client.flush_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 0u) << "the output of a session disposed of reached its stream";
    EXPECT_EQ(raw->reset_stream_calls, 1) << "the stream its disposal left unended was not reset";
    EXPECT_EQ(raw->reset_stream_code, 1u);
    EXPECT_EQ(raw->reset_stream_id, stream_id);
    EXPECT_EQ(client.stream_session(0, stream_id), nullptr) << "the registry still holds the session disposed of";
}

// =============================================================================
// QB-1284: A BACKEND PUT IN PLACE ON A LIVE ENDPOINT STARTS ON A TRANSPORT THE OLD GENERATION'S LAST WRITE DID NOT FAIL
// =============================================================================

namespace quic_adapter_live_replace_test {

using quic_adapter_kill_test::counting_peer;
using quic_adapter_read_order_test::a_read;

/// A datagram for `to` of `size` bytes: one the system refuses when `size` passes what a UDP datagram carries.
inline qb::io::quic::packet
datagram_for(qb::io::endpoint const &to, std::size_t size) {
    qb::io::quic::packet packet;
    packet.remote = to;
    packet.payload.assign(size, std::byte{'w'});
    return packet;
}

/// An endpoint that writes down what it is told, in order, and runs what the case armed at a stream's data.
struct Told : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    std::function<void(Told &)> on_data;
    std::string                 told;

    void
    dispatch(qb::io::async::quic::event::stream_data const &) override {
        told += "data ";
        if (on_data)
            std::exchange(on_data, nullptr)(*this);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += "closed{" + std::to_string(ev.connection_id) + "} ";
    }
    void
    dispatch(qb::io::async::quic::event::datagram const &) override {
        told += "datagram ";
    }
};

} // namespace quic_adapter_live_replace_test

/**
 * @test A backend put in place on a live endpoint from a read's handler, the old generation's last write refused, is
 *       told nothing of that refusal and starts on a transport that serves it -- whose own failure is then its own
 * @brief Huly QB-1284: `set_backend()` writes what the read owes its old backend before that backend goes. A client
 *        whose write the system refused there failed its transport: the endpoint closed, the new backend sat on the
 *        closed socket, never served, and the program was told the old generation's failure as the endpoint's own close
 *        after it had put the new backend in place -- where the method says the old generation's end is not told. That
 *        write is the old generation's last: a refusal drops what it refuses, as a told close's last write does, and the
 *        socket serves the new backend under the rules of any transport.
 */
TEST(QuicAdapterEndpoint, ABackendPutInPlaceOnALiveEndpointIsNotFailedByTheOldGenerationsRefusedLastWrite) {
    namespace t = quic_adapter_live_replace_test;
    t::counting_peer peer;
    ASSERT_TRUE(peer.bound);
    FakeQuicBackend *raw = nullptr;
    t::Told          client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(peer.socket.local_endpoint().port())}));
    client.poll();
    const auto       state  = client.current_state();
    FakeQuicBackend *second = nullptr;
    auto             next   = make_fake(second);
    raw->queued_packets.push_back(t::datagram_for(peer.at(), qb::io::udp::socket::MaxDatagramSize + 8192)); // refused
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, 'x'));
    client.on_data = [&next](t::Told &ep) {
        ep.set_backend(std::move(next));
    };
    const int before = peer.after_a_quiet_wait();
    t::a_read(client);
    ASSERT_EQ(client.backend(), second) << "the second backend was not put in place: the case proves nothing";
    EXPECT_EQ(client.told, "data ") << "the old generation's refused write was told after the backend was replaced";
    EXPECT_TRUE(client.is_open());
    EXPECT_EQ(client.current_state(), state);
    // The socket serves the new backend: what it reports is told, what it writes leaves.
    qb::io::quic::backend_event dg;
    dg.type = qb::io::quic::backend_event::kind::datagram;
    dg.payload.push_back(std::byte{'d'});
    second->queued_events.push_back(std::move(dg));
    second->queued_packets.push_back(t::datagram_for(peer.at(), 24));
    client.poll();
    EXPECT_EQ(client.told, "data datagram ") << "the backend put in place was not served";
    EXPECT_EQ(peer.after_a_quiet_wait() - before, 1) << "what the backend put in place writes did not leave";
    // Its own refused write is its own transport's failure, told as such.
    second->queued_packets.push_back(t::datagram_for(peer.at(), qb::io::udp::socket::MaxDatagramSize + 8192));
    client.poll();
    EXPECT_EQ(client.told, "data datagram closed{0} ") << "the new generation's own failure was not told";
    EXPECT_FALSE(client.is_open());
}

// =============================================================================
// QB-1284: A CLIENT THAT STARTS AGAIN FROM EACH CLOSE IS TOLD ONE CLOSE A PASS, WHATEVER FAILS FIRST
// =============================================================================

namespace quic_adapter_redial_test {

/// A client that, from each close's handler, starts again and sends at once -- the start's own first flush accepted,
/// the send's datagram refused by the system (EMSGSIZE): its transport fails inside the handler. At most `cap` times.
struct Redialer : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    FakeQuicBackend *raw    = nullptr;
    int              closes = 0;
    int              cap    = 50;

    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        if (++closes > cap)
            return;
        if (!connect(qb::io::uri{"quic://127.0.0.1:4433"}))
            return;
        qb::io::quic::packet refused;
        refused.remote = raw->last_remote;
        refused.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
        raw->queued_packets.push_back(std::move(refused));
        send_stream_data(0, 0, std::string_view{"hello"});
    }
};

} // namespace quic_adapter_redial_test

/**
 * @test A client that starts again from each close and whose send right after is refused is told one close a pass
 * @brief Huly QB-1284: a start made from the handler of a close the endpoint tells, whose transport fails at once, has
 *        its close told at a later pass of the loop -- one redial a pass, the loop's other watchers served between two.
 *        Only a failure at the start's first flush waited: a start whose first flush was accepted and whose send made
 *        right after was refused had its close told by the telling under way, and so did the next, in the call that
 *        told the first -- a `poll()` that never returned while the program went on. The generation a close's handler
 *        starts is that handler's until it returns: whatever fails first, its close waits for a later pass.
 */
TEST(QuicAdapterEndpoint, AClientThatStartsAgainFromEachCloseAndSendsIsToldOneCloseAPass) {
    namespace t          = quic_adapter_redial_test;
    FakeQuicBackend *raw = nullptr;
    t::Redialer      client{make_fake(raw)};
    client.raw = raw;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.poll();
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "peer closed", {}});
    client.poll();
    EXPECT_EQ(client.closes, 1) << "closes of starts made from a close's handler were told inside the call that told the first";
    const auto passes = [] {
        for (int i = 0; i < 3; ++i) {
            qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    passes();
    EXPECT_GE(client.closes, 2) << "the close left to a later pass was never told";
    EXPECT_LE(client.closes, 4) << "more than one close a pass";
    client.cap = 0;
    client.close();
}

namespace quic_adapter_redial_test {

/// A client that, from the first close's handler, starts again -- its first flush accepted -- then closes, the close's
/// own datagram refused by the system: its transport fails under that `close()`.
struct StartsThenCloses : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    FakeQuicBackend *raw    = nullptr;
    int              closes = 0;

    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        if (++closes > 1)
            return;
        if (!connect(qb::io::uri{"quic://127.0.0.1:4433"}))
            return;
        qb::io::quic::packet refused;
        refused.remote = raw->last_remote;
        refused.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
        raw->queued_packets.push_back(std::move(refused));
        close();
    }
};

} // namespace quic_adapter_redial_test

/**
 * @test A failure under a `close()` that a close's handler makes after starting again is told by the call under way
 * @brief Huly QB-1284: the generation a close's handler starts is that handler's until it returns, and its failure waits
 *        for a later pass -- not a failure under a `close()` the handler makes: that close sets its timer aside, and a
 *        close left to the timer was told by nothing. It is told by the call that told the first close.
 */
TEST(QuicAdapterEndpoint, AFailureUnderACloseMadeAfterAStartFromACloseHandlerIsToldInTheCallUnderWay) {
    namespace t             = quic_adapter_redial_test;
    FakeQuicBackend    *raw = nullptr;
    t::StartsThenCloses client{make_fake(raw)};
    client.raw = raw;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.poll();
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, 0, 0, 0, "peer closed", {}});
    client.poll();
    EXPECT_EQ(client.closes, 2) << "the failure under the handler's close() was not told by the call under way";
    EXPECT_FALSE(client.is_open());
}

// =============================================================================
// QB-1284: A QUIC ENDPOINT'S stats() READS THE BACKEND'S CURRENT FIGURES
// =============================================================================

/**
 * @test `stats()` reads the backend's figures as they are at the call -- a failed transport's connections and streams
 *       still counted as none
 * @brief Huly QB-1284: the endpoint copied the backend's statistics after every drain, twice a send, for a `stats()` that
 *        returned the copy of the last drain: a reading was as old as that drain. The copy cost every send and every
 *        flush (about 60 instructions on arm64). `stats()` now reads the backend when it is asked: a reading is never
 *        older than the call that makes it. A failed transport's backend never learnt of the failure: its connections
 *        and streams are counted as none, as before.
 */
TEST(QuicAdapterEndpoint, StatsReadsTheBackendsFiguresAtTheCall) {
    FakeQuicBackend              *raw = nullptr;
    qb::io::async::quic::endpoint endpoint{make_fake(raw)};
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    endpoint.poll();
    raw->stats.bytes_sent     = 4242;
    raw->stats.active_streams = 3;
    EXPECT_EQ(endpoint.stats().bytes_sent, 4242u) << "stats() read a copy older than the call";
    EXPECT_EQ(endpoint.stats().active_streams, 3u);
    qb::io::quic::packet refused; // the client's write the system refuses: its transport fails
    refused.remote = raw->last_remote;
    refused.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
    raw->queued_packets.push_back(std::move(refused));
    endpoint.poll();
    ASSERT_FALSE(endpoint.is_open()) << "the transport did not fail: the case proves nothing";
    raw->stats.bytes_sent         = 5000;
    raw->stats.active_connections = 1;
    EXPECT_EQ(endpoint.stats().bytes_sent, 5000u) << "stats() read a copy older than the call";
    EXPECT_EQ(endpoint.stats().active_connections, 0u) << "a failed transport's connections were counted";
    EXPECT_EQ(endpoint.stats().active_streams, 0u) << "a failed transport's streams were counted";
}

// =============================================================================
// QB-1283, QB-1284: WHAT A HANDLER'S WORK MOVES ENDS OR FILTERS THE REST OF ITS BATCH; A CALL UNDER A PROGRAM'S SCOPE
// ENDS THE OWN FRAMES IT BEGAN
// =============================================================================

namespace quic_adapter_batch_moves_test {

/// An endpoint that writes down the events it is told, in order, and runs what the case armed at its first data.
struct Told : qb::io::async::quic::endpoint {
    using qb::io::async::quic::endpoint::endpoint;
    std::function<void(Told &)> at_first_data;
    std::string                 told;

    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        told += "data" + std::string(ev.payload) + " ";
        if (at_first_data)
            std::exchange(at_first_data, nullptr)(*this);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told += "closed{" + std::to_string(ev.connection_id) + "} ";
    }
    void
    fail_now() {
        fail_transport(9, "a class's own failure");
    }
};

/// The endpoint's pointer to the mark of the outermost own frame on the stack, read through qb_test_private_member.h's
/// door, opened below.
struct own_frames_pointer {
    using type = bool *qb::io::async::quic::endpoint::*;
};

} // namespace quic_adapter_batch_moves_test
template struct qb::io::test::private_member_door<quic_adapter_batch_moves_test::own_frames_pointer,
                                                  &qb::io::async::quic::endpoint::_own_frames>;

/**
 * @test A handler that fails the transport ends its batch: the rest of it is not told
 * @brief Huly QB-1283: what the backend reports after a failed transport's close is of a connection that is gone; a
 *        batch whose handler failed the transport stops there. Each event read the epoch; since one flag reads what a
 *        handler's work moved, the failure sets it -- a failure that set nothing told the rest of the batch.
 */
TEST(QuicAdapterEndpoint, AHandlerThatFailsTheTransportEndsItsBatch) {
    namespace t          = quic_adapter_batch_moves_test;
    FakeQuicBackend *raw = nullptr;
    t::Told          client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.poll();
    client.at_first_data = [](t::Told &ep) {
        ep.fail_now();
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, '1'));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, '2'));
    client.poll();
    EXPECT_EQ(client.told, "data1 closed{0} ") << "the rest of a batch was told after a handler failed the transport";
}

/**
 * @test A handler that puts another backend in place ends the old backend's batch: the rest of it is not told
 * @brief Huly QB-1283: what named the old connections is over once the backend is replaced -- the epoch moves -- and
 *        the rest of the old batch is of connections that are gone. Each event read the epoch; since one flag reads
 *        what a handler's work moved, the replacement sets it -- a replacement that set nothing told the rest.
 */
TEST(QuicAdapterEndpoint, AHandlerThatPutsAnotherBackendInPlaceEndsTheOldBatch) {
    namespace t          = quic_adapter_batch_moves_test;
    FakeQuicBackend *raw = nullptr;
    t::Told          client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.poll();
    FakeQuicBackend *second = nullptr;
    auto             next   = make_fake(second);
    client.at_first_data    = [&next](t::Told &ep) {
        ep.set_backend(std::move(next));
    };
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, '1'));
    raw->queued_events.push_back(quic_adapter_held_test::data_event(0, 0, '2'));
    raw = nullptr; // the first backend goes with set_backend(): never read after
    client.poll();
    ASSERT_EQ(client.backend(), second) << "the second backend was not put in place: the case proves nothing";
    EXPECT_EQ(client.told, "data1 ") << "the rest of the old backend's batch was told after the backend was replaced";
}

/**
 * @test A send made under a call scope the program opened ends the own frames it began
 * @brief Huly QB-1284: a call made under another call of the endpoint counts nothing and reads nothing at its end;
 *        under a `call_scope` the program opened -- a call of its own, a frame with a node -- the send's frame is the
 *        outermost own frame of its stack, and the send ends it: left set, the endpoint pointed at a mark on a stack
 *        that is gone, which the next frame read and the destructor wrote.
 */
TEST(QuicAdapterEndpoint, ASendUnderAProgramsCallScopeEndsTheOwnFramesItBegan) {
    namespace t          = quic_adapter_batch_moves_test;
    FakeQuicBackend *raw = nullptr;
    t::Told          client{make_fake(raw)};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    client.poll();
    auto &endpoint = static_cast<qb::io::async::quic::endpoint &>(client);
    {
        qb::io::async::quic::endpoint::call_scope scope{endpoint};
        client.send_stream_data(0, 0, std::string_view{"under a scope"});
        EXPECT_EQ(endpoint.*qb::io::test::private_member<t::own_frames_pointer>::pointer, nullptr)
            << "the send left the endpoint pointing at the mark of a frame that ended";
        scope.finish();
    }
    EXPECT_EQ(raw->send_stream_data_calls, 1) << "the send was not made: the case proves nothing";
}

// =============================================================================
// HULY QB-1284: A SESSION'S LAST OWNER IS RELEASED UNDER A FRAME AT EVERY PLACE OF THE REGISTRY, AND A FACADE TELLS
// NOTHING TO A CLASS WHOSE DESTRUCTOR HAS RUN
// =============================================================================

namespace quic_adapter_last_owner_test {

namespace lifetime = quic_adapter_lifetime_test;
using kind         = qb::io::quic::backend_event::kind;
using lifetime::step;

/// What a case reads, kept outside the facade and its backend: either may be destroyed by then.
struct trace {
    std::vector<qb::io::quic::backend_event> events;                     ///< what the backend hands at its next drain
    std::string                              told;                       ///< one letter a handler of the facade's class, in order
    std::string                              calls;                      ///< one letter a call the backend received, in order
    std::string                              told_after;                 ///< the same, once the class's destructor had run
    std::string                              answers;                    ///< one letter an answer a case asked for, in order
    unsigned                                 read               = 0;     ///< what the handlers read of the class's own member
    bool                                     facade_destroyed   = false; ///< the class's destructor ran
    bool                                     say                = false; ///< each handler says so on stderr, for a death statement
    bool                                     framed             = false; ///< a new session gets the 4-byte protocol
    bool                                     answers_at_frame   = false; ///< its frame answers
    bool                                     ends_at_frame      = false; ///< its protocol ends it at its frame
    int                                      sessions_made      = 0;
    int                                      sessions_destroyed = 0;
    std::uint64_t                            dying              = 0; ///< the stream of the session being destroyed
    step                                     at_destruction;         ///< run once, from the next session's destructor
    step                                     at_frame;               ///< run once, from the next frame a session's protocol reads
    step                                     at_told;                ///< run once, from the next handler of the facade's class
    step                                     at_disconnected;        ///< run once, from the next on(disconnected) of a session
};

inline trace &
the() {
    static trace one;
    return one;
}

/// A backend that does what it is asked and says so in the trace. As the native one, a reset and a stop report their
/// stream closed, a close its connection's.
class Backend final : public qb::io::quic::backend {
public:
    void
    configure(qb::io::quic::settings const &) override {}
    void
    start_server(qb::io::endpoint const &, std::vector<std::string> const &, qb::io::quic::tls_config const &) override {
        the().calls += 'L';
        _connections = 0;
    }
    void
    start_client(qb::io::endpoint const &, qb::io::endpoint const &, std::vector<std::string> const &,
                 qb::io::quic::tls_config const &) override {
        the().calls += 'O';
        _connections = 1;
    }
    void
    on_udp_datagram(qb::io::quic::packet_view) override {}
    void
    on_timeout(std::chrono::steady_clock::time_point) override {}
    std::chrono::steady_clock::time_point
    next_timeout() const override {
        return std::chrono::steady_clock::time_point::max();
    }
    bool
    wants_write() const noexcept override {
        return false;
    }
    std::vector<qb::io::quic::packet>
    drain_packets() override {
        return {};
    }
    std::vector<qb::io::quic::backend_event>
    drain_events() override {
        auto out = std::move(the().events);
        the().events.clear();
        for (auto const &event : out)
            if (event.type == kind::connected && event.connection_id != 0)
                ++_connections;
        return out;
    }
    std::uint64_t
    open_stream(qb::io::quic::stream_direction direction) override {
        return open_stream(0, direction);
    }
    std::uint64_t
    open_stream(std::uint64_t, qb::io::quic::stream_direction) override {
        the().calls += 'o';
        return 0;
    }
    void
    send_stream_data(std::uint64_t, std::uint64_t, std::span<const std::byte>, bool fin) override {
        the().calls += fin ? 'F' : 'S';
    }
    void
    extend_stream_credit(std::uint64_t, std::uint64_t, std::uint64_t) override {
        the().calls += 'C';
    }
    void
    reset_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t code) override {
        the().calls += 'R';
        the().events.push_back(
            {kind::stream_closed,
             connection_id,
             stream_id,
             code,
             "reset",
             {},
             qb::io::quic::disconnect_reason::none,
             qb::io::quic::stream_close_reason::reset});
    }
    void
    stop_stream(std::uint64_t connection_id, std::uint64_t stream_id, std::uint64_t code) override {
        the().calls += 'T';
        the().events.push_back(
            {kind::stream_closed,
             connection_id,
             stream_id,
             code,
             "stopped",
             {},
             qb::io::quic::disconnect_reason::none,
             qb::io::quic::stream_close_reason::stop_sending,
             true});
    }
    void
    send_datagram(std::uint64_t, std::span<const std::byte>) override {
        the().calls += 'G';
    }
    void
    close_connection(std::uint64_t connection_id, std::uint64_t, std::string_view) override {
        the().calls += 'K';
        the().events.push_back(lifetime::closed(connection_id));
    }
    void
    close(std::uint64_t, std::string_view) override {
        the().calls += 'X';
        _connections = 0;
        the().events.push_back(lifetime::closed(0));
    }
    qb::io::quic::stats
    current_stats() const noexcept override {
        qb::io::quic::stats stats{};
        stats.active_connections = _connections;
        return stats;
    }

private:
    std::size_t _connections = 0;
};

/// A stream session of either facade: its destructor, its on(eos) and its protocol's frame run steps a case arms.
template <typename Facade>
class Session : public qb::io::async::quic::client<Session<Facade>, Facade> {
public:
    using Base = qb::io::async::quic::client<Session<Facade>, Facade>;

    Session(Facade &facade, std::uint64_t stream_id)
        : Base(facade, stream_id) {
        ++the().sessions_made;
    }
    ~Session() {
        ++the().sessions_destroyed;
        the().dying = this->id();
        lifetime::run_once(the().at_destruction);
    }

    step at_eos;

    void
    on(qb::io::async::event::eos &&) {
        lifetime::run_once(at_eos);
    }
    void
    on(qb::io::async::event::disconnected &&) {
        lifetime::run_once(the().at_disconnected);
    }
    /// Its state as before any end: what a session that goes on past the end its read gave it sets first.
    void
    as_before_its_end() noexcept {
        this->reset_buffered_io_state();
    }
    /// A frame its protocol read.
    void
    frame() {
        lifetime::run_once(the().at_frame);
        if (the().answers_at_frame)
            this->publish("ack!", std::size_t{4});
        if (the().ends_at_frame)
            this->close_after_deliver();
    }
};

/// Frames of 4 bytes.
template <typename Facade>
class Framed : public qb::io::async::AProtocol<Session<Facade>> {
public:
    explicit Framed(Session<Facade> &session) noexcept
        : qb::io::async::AProtocol<Session<Facade>>(session) {}

    std::size_t
    getMessageSize() noexcept final {
        return this->_io.pendingRead() >= 4 ? 4 : 0;
    }
    void
    onMessage(std::size_t) final {
        this->_io.frame();
    }
    void
    reset() noexcept final {}
};

/// What a facade's class has of its own, destroyed before the facade -- a base named after it: a member on the heap
/// that each of its handlers reads, and the moment its destructor ran.
struct own_state {
    std::string name = std::string(64, 'n');

    ~own_state() {
        the().facade_destroyed = true;
    }
    void
    heard(char letter) {
        passed(letter);
        the().told += letter;
        if (the().say) {
            std::fprintf(stderr, "TOLD %c\n", letter);
            std::fflush(stderr);
        }
        lifetime::run_once(the().at_told);
    }
    /// A hook of the class that runs at every drain: noted only once the class's destructor has run.
    void
    passed(char letter) {
        if (the().facade_destroyed)
            the().told_after += letter;
        the().read += static_cast<unsigned char>(name[0]);
    }
};

/// A class on one of qb's two facades that hears every event kind the facade dispatches.
template <template <typename, typename> class Of>
class Facade
    : public Of<Facade<Of>, Session<Facade<Of>>>
    , public own_state {
public:
    using Base = Of<Facade<Of>, Session<Facade<Of>>>;
    using Base::Base;

    void
    on(qb::io::async::quic::event::connected const &) {
        heard('c');
    }
    void
    on(qb::io::async::quic::event::connection_closed const &) {
        heard('x');
    }
    void
    on(qb::io::async::quic::event::stream_started const &) {
        heard('s');
    }
    void
    on(qb::io::async::quic::event::stream_data const &) {
        heard('d');
    }
    void
    on(qb::io::async::quic::event::stream_data_acked const &) {
        heard('a');
    }
    void
    on(qb::io::async::quic::event::stream_closed const &) {
        heard('z');
    }
    void
    on(qb::io::async::quic::event::datagram const &) {
        heard('g');
    }
    void
    on(qb::io::async::quic::event::stream_limit_raised const &) {
        heard('l');
    }
    void
    on(qb::io::async::quic::event::peer_stop_sending const &) {
        heard('p');
    }
    void
    on(Session<Facade> &session) {
        if (the().framed)
            session.template switch_protocol<Framed<Facade>>(session);
    }

protected:
    /// The class's own work after each batch of events, and after each drain.
    void
    after_dispatch_events() override {
        passed('b');
    }
    void
    settled() override {
        passed('t');
    }

public:
    /// A stream's close its class tells itself, from its own code: the facade's handler, called outside every drain.
    void
    closed_from_its_own_code(qb::io::async::quic::event::stream_closed const &event) {
        this->dispatch(event);
    }
};

using Server = Facade<qb::io::async::quic::server>;
using Client = Facade<qb::io::async::quic::connector>;

/// A class on one of qb's two facades with its own form of a session's disposal, which forwards to the registry's.
template <template <typename, typename> class Of>
class Disposing
    : public Of<Disposing<Of>, Session<Disposing<Of>>>
    , public own_state {
public:
    using Base = Of<Disposing<Of>, Session<Disposing<Of>>>;
    using Base::Base;
    using Base::disconnected;

    void
    on(qb::io::async::quic::event::connected const &) {
        heard('c');
    }
    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        heard('q');
        qb::io::async::quic::io_handler<Disposing, Session<Disposing>>::disconnected(connection_id, stream_id);
    }
};

using DisposingServer = Disposing<qb::io::async::quic::server>;
using DisposingClient = Disposing<qb::io::async::quic::connector>;

/// A class on one of qb's two facades whose own form of a session's disposal, by the two ids, hides the registry's
/// forms: a session's dispose() calls it directly.
template <template <typename, typename> class Of>
class ToldByIds
    : public Of<ToldByIds<Of>, Session<ToldByIds<Of>>>
    , public own_state {
public:
    using Base = Of<ToldByIds<Of>, Session<ToldByIds<Of>>>;
    using Base::Base;

    void
    on(qb::io::async::quic::event::connected const &) {
        heard('c');
    }
    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        heard('q');
        this->unregisterSession(connection_id, stream_id);
    }
};

/// A class on one of qb's two facades with a function of its own named `disconnected`, which takes a session: what its
/// handlers call to end a user's. The registry's forms are there beside it.
template <template <typename, typename> class Of>
class EndsItsUsers
    : public Of<EndsItsUsers<Of>, Session<EndsItsUsers<Of>>>
    , public own_state {
public:
    using Base = Of<EndsItsUsers<Of>, Session<EndsItsUsers<Of>>>;
    using Base::Base;
    using Base::disconnected;

    void
    on(qb::io::async::quic::event::connected const &) {
        heard('c');
    }
    void
    disconnected(Session<EndsItsUsers> &) {
        heard('q');
    }
};

/// The same, whose function hides the registry's forms.
template <template <typename, typename> class Of>
class EndsItsUsersAlone
    : public Of<EndsItsUsersAlone<Of>, Session<EndsItsUsersAlone<Of>>>
    , public own_state {
public:
    using Base = Of<EndsItsUsersAlone<Of>, Session<EndsItsUsersAlone<Of>>>;
    using Base::Base;

    void
    on(qb::io::async::quic::event::connected const &) {
        heard('c');
    }
    void
    disconnected(Session<EndsItsUsersAlone> &) {
        heard('q');
    }
};

/// A class whose own destructor lets its sessions go: their destructors run while the class and its members live.
template <template <typename, typename> class Of>
class LetsGoItself
    : public Of<LetsGoItself<Of>, Session<LetsGoItself<Of>>>
    , public own_state {
public:
    using Base = Of<LetsGoItself<Of>, Session<LetsGoItself<Of>>>;
    using Base::Base;

    ~LetsGoItself() {
        this->clearSessions();
    }
    void
    on(qb::io::async::quic::event::connected const &) {
        heard('c');
    }
    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        heard('q');
        this->unregisterSession(connection_id, stream_id);
    }
};

template <typename F>
inline constexpr bool listens = std::is_base_of_v<qb::io::async::quic::server<F, Session<F>>, F>;

template <typename F>
bool
again(F &facade) {
    if constexpr (listens<F>)
        return facade.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", "");
    else
        return facade.connect(qb::io::uri{"quic://127.0.0.1:4433"});
}

/// A facade over the backend above with one connection up -- a server's peer 5, a client's own --, the trace empty.
/// Returns the connection its sessions are on.
template <typename F>
std::uint64_t
start(std::unique_ptr<F> &owner) {
    the()                        = trace{};
    owner                        = std::make_unique<F>(std::unique_ptr<qb::io::quic::backend>(new Backend));
    const std::uint64_t its_peer = listens<F> ? 5 : 0;
    lifetime::require(again(*owner), "the facade starts");
    the().events.push_back(lifetime::connected(its_peer));
    owner->poll();
    lifetime::require(the().told == "c", "its connection is told");
    the().told.clear();
    the().calls.clear();
    return its_peer;
}

inline qb::io::quic::backend_event
data(std::uint64_t connection_id, std::uint64_t stream_id, std::string_view bytes) {
    qb::io::quic::backend_event event;
    event.type          = kind::stream_data;
    event.connection_id = connection_id;
    event.stream_id     = stream_id;
    for (const char byte : bytes)
        event.payload.push_back(static_cast<std::byte>(byte));
    return event;
}

inline qb::io::quic::backend_event
whole_close(std::uint64_t connection_id, std::uint64_t stream_id) {
    return {
        kind::stream_closed,
        connection_id,
        stream_id,
        0,
        "finished",
        {},
        qb::io::quic::disconnect_reason::none,
        qb::io::quic::stream_close_reason::finished
    };
}

/// Where the registry releases the last owner of a session.
enum class place {
    hand_over,          ///< the data dispatch's hand-over of a session whose on(eos) took it out of the registry
    revived,            ///< the same of a session its protocol ended as it answered, whose on(eos) gave it a protocol again
    ended_read,         ///< the hand-over of a session its protocol ended under the read, taken out at its on(eos)
    ended_read_goes_on, ///< the same of a session whose on(eos) set it as before its end, with a protocol again
    read,               ///< the read of a session whose protocol's handler took it out of the registry
    unregister,         ///< unregisterSession(connection, stream)
    clear,              ///< clearSessions()
    clear_connection,   ///< clearSessions(connection)
    stream_closed,      ///< its stream's close, told by a drain
    connection_closed,  ///< its connection's close, told by a drain
};

inline constexpr place       every_place[] = {place::hand_over,     place::revived,          place::ended_read, place::ended_read_goes_on,
                                              place::read,          place::unregister,       place::clear,      place::clear_connection,
                                              place::stream_closed, place::connection_closed};
inline constexpr char const *place_name[]  = {
    "the data dispatch's hand-over",
    "the hand-over of a session that goes on past its protocol's end",
    "the hand-over of a session its read ended",
    "the hand-over of a session that goes on past the end its read gave it",
    "the read",
    "unregisterSession()",
    "clearSessions()",
    "clearSessions(connection)",
    "its stream's close",
    "its connection's close"
};

/// Whether the session goes on past its hand-over at `where`: its on(eos) is the last of the program's code there, and
/// the release follows it with nothing of the stream ended in between -- what the destructor does is compared with the
/// same act made from that handler. A session its read ended for good has its stream finished after its on(eos).
constexpr bool
goes_on_past_its_hand_over(place where) noexcept {
    return where == place::hand_over || where == place::revived || where == place::ended_read_goes_on;
}

/// What a session's destructor does there.
enum class act { destroy, close, other, send, restart };

inline constexpr act         every_served_act[] = {act::close, act::other, act::send, act::restart};
inline constexpr char const *act_name[]         = {
    "destroys the facade", "closes the endpoint", "unregisters another session", "sends", "closes the endpoint and starts it again"
};

template <typename F>
step
doing(act what, std::unique_ptr<F> &facade, std::uint64_t connection_id) {
    switch (what) {
        case act::destroy:
            return [&facade] {
                facade.reset();
            };
        case act::close:
            return [&facade] {
                facade->close();
            };
        case act::other:
            return [&facade, connection_id] {
                facade->unregisterSession(connection_id, 4);
            };
        case act::send:
            return [&facade, connection_id] {
                facade->send_stream_data(connection_id, 8, std::string_view{"sent"});
            };
        case act::restart:
            return [&facade] {
                facade->close();
                lifetime::require(again(*facade), "the facade starts again");
            };
    }
    return nullptr;
}

/// The registry made to release the last owner of a session at `where`: stream 0's, with stream 4's session registered
/// beside it. `in_eos`: what the session's on(eos) does once it took the session out, where the place tells one.
template <typename F>
void
reach(place where, std::unique_ptr<F> &facade, std::uint64_t connection_id, step in_eos = nullptr) {
    F         &f                 = *facade;
    const bool ended_by_its_read = where == place::ended_read || where == place::ended_read_goes_on;
    the().framed                 = where == place::revived || ended_by_its_read || where == place::read;
    the().answers_at_frame       = where == place::revived;
    the().ends_at_frame          = where == place::revived || ended_by_its_read;
    auto *const doomed           = f.register_stream_session(connection_id, 0);
    lifetime::require(doomed != nullptr && f.register_stream_session(connection_id, 4) != nullptr, "two sessions are registered");
    switch (where) {
        case place::hand_over:
            doomed->at_eos = [&f, connection_id, in_eos] {
                f.unregisterSession(connection_id, 0);
                if (in_eos)
                    in_eos();
            };
            the().events.push_back(data(connection_id, 0, "abcd"));
            f.poll();
            return;
        case place::revived:
            doomed->at_eos = [&f, doomed, connection_id, in_eos] {
                doomed->template switch_protocol<Framed<F>>(*doomed); // its protocol ended it: it goes on with another
                f.unregisterSession(connection_id, 0);
                if (in_eos)
                    in_eos();
            };
            the().events.push_back(data(connection_id, 0, "bye!"));
            f.poll();
            return;
        case place::ended_read:
            doomed->at_eos = [&f, connection_id, in_eos] {
                f.unregisterSession(connection_id, 0);
                if (in_eos)
                    in_eos();
            };
            the().events.push_back(data(connection_id, 0, "bye!"));
            f.poll();
            return;
        case place::ended_read_goes_on:
            doomed->at_eos = [&f, doomed, connection_id, in_eos] {
                doomed->as_before_its_end();
                doomed->template switch_protocol<Framed<F>>(*doomed);
                f.unregisterSession(connection_id, 0);
                if (in_eos)
                    in_eos();
            };
            the().events.push_back(data(connection_id, 0, "bye!"));
            f.poll();
            return;
        case place::read:
            the().at_frame = [&f, connection_id] {
                f.unregisterSession(connection_id, 0);
            };
            the().events.push_back(data(connection_id, 0, "abcd"));
            f.poll();
            return;
        case place::unregister:
            f.unregisterSession(connection_id, 0);
            return;
        case place::clear:
            f.clearSessions();
            return;
        case place::clear_connection:
            f.clearSessions(connection_id);
            return;
        case place::stream_closed:
            the().events.push_back(whole_close(connection_id, 0));
            f.poll();
            return;
        case place::connection_closed:
            the().events.push_back(lifetime::closed(connection_id));
            f.poll();
            return;
    }
}

/// A death statement: the facade destroyed by the destructor of the session the registry releases at `where`.
template <typename F>
void
destroyed_at(place where) {
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    the().say                        = true;
    the().at_destruction             = doing(act::destroy, facade, connection_id);
    reach(where, facade, connection_id);
    lifetime::require(false, "the destruction stopped the process");
}

/// The child's stderr holds the refusal's line, no sanitizer report, and no line of a handler of the facade's class:
/// the frame the session was released under stopped the process before the facade told its class anything.
class refused_before_anything_is_told : public ::testing::MatcherInterface<const std::string &> {
public:
    bool
    MatchAndExplain(const std::string &err, ::testing::MatchResultListener *) const override {
        return err.find(lifetime::refused) != std::string::npos && err.find("Sanitizer") == std::string::npos
               && err.find("runtime error:") == std::string::npos && err.find("TOLD") == std::string::npos;
    }
    void
    DescribeTo(std::ostream *os) const override {
        *os << "holds \"" << lifetime::refused << "\", no sanitizer report and no handler's line";
    }
};

inline ::testing::Matcher<const std::string &>
refused_with_nothing_told() {
    return ::testing::MakeMatcher(new refused_before_anything_is_told);
}

/// What the facade's class was told and what the backend was asked, for an act made at `where` -- from the destructor of
/// the session released there, or from that session's on(eos), a handler.
template <typename F>
std::pair<std::string, std::string>
told_and_asked(place where, act what, bool from_its_destructor) {
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    auto               made          = doing(what, facade, connection_id);
    if (from_its_destructor) {
        the().at_destruction = std::move(made);
        reach(where, facade, connection_id);
    } else
        reach(where, facade, connection_id, std::move(made));
    facade->poll(); // what the act left to a later pass
    std::pair<std::string, std::string> out{the().told, the().calls};
    facade.reset();
    return out;
}

/// An act the destructor of the session released at `where` makes, served: the registry holds the sessions that live,
/// the endpoint answers, and each session is destroyed once.
template <typename F>
void
served_at(place where, act what) {
    SCOPED_TRACE(std::string{"a session released at "} + place_name[static_cast<int>(where)] + ", whose destructor "
                 + act_name[static_cast<int>(what)]);
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    the().at_destruction             = doing(what, facade, connection_id);
    reach(where, facade, connection_id);
    ASSERT_NE(facade, nullptr);
    ASSERT_FALSE(the().at_destruction) << "no session was destroyed there: the case proves nothing";
    facade->poll(); // what the act left to a later pass
    EXPECT_EQ(facade->session_count(), static_cast<std::size_t>(the().sessions_made - the().sessions_destroyed))
        << "the registry holds a session that was destroyed, or lost one that lives";
    if (what == act::close) {
        EXPECT_EQ(facade->current_state(), State::closed);
        EXPECT_EQ(std::count(the().calls.begin(), the().calls.end(), 'X'), 1) << "the backend was not closed once: " << the().calls;
    } else if (what == act::restart) {
        EXPECT_NE(facade->current_state(), State::closed) << "the endpoint did not start again";
    }
    facade.reset();
    EXPECT_EQ(the().sessions_destroyed, the().sessions_made) << "a session was destroyed twice, or never";
    EXPECT_EQ(the().told_after, "") << "the facade's class was told once its destructor had run";
}

/// One backend event of `of` for the facade's connection, on `stream_id` where it names one.
template <typename F>
qb::io::quic::backend_event
an_event(kind of, std::uint64_t connection_id, std::uint64_t stream_id) {
    qb::io::quic::backend_event event;
    event.type          = of;
    event.connection_id = of == kind::connected && listens<F> ? 6 : connection_id; // a server's next peer
    event.stream_id     = of == kind::stream_started ? stream_id + 8 : stream_id;  // a stream that begins
    event.text          = "h3";
    if (of == kind::stream_data || of == kind::datagram)
        event.payload = {std::byte{'a'}, std::byte{'b'}, std::byte{'c'}, std::byte{'d'}};
    if (of == kind::stream_data_acked || of == kind::stream_limit_raised || of == kind::peer_stop_sending)
        event.error_code = 4;
    if (of == kind::connection_closed)
        event.connection_reason = qb::io::quic::disconnect_reason::application_close;
    if (of == kind::stream_closed)
        event.stream_reason = qb::io::quic::stream_close_reason::finished;
    return event;
}

/// The calls a session's destructor makes of its facade at the registry's end: a reset, a send, a credit, the
/// endpoint's close, a sibling unregistered whose own destructor resets, and a session registered -- refused.
inline constexpr char every_call[] = {'R', 'S', 'C', 'X', 'U', 'N'};

inline char const *
call_name(char call) {
    switch (call) {
        case 'R':
            return "reset_stream()";
        case 'S':
            return "send_stream_data()";
        case 'C':
            return "extend_stream_credit()";
        case 'X':
            return "close()";
        case 'N':
            return "registerSession(), refused";
        default:
            return "unregisterSession() of a sibling, whose destructor resets";
    }
}

/// A facade destroyed with two sessions registered: the first one destroyed calls its facade (`call`) while the backend
/// holds an event of `of` for each stream -- that call's drain brings them. Nothing of it reaches the facade's class,
/// whose destructor has run; each session is destroyed once; the backend is closed once, by the endpoint's own end.
template <typename F>
void
nothing_told_at_its_end(kind of, char call) {
    SCOPED_TRACE(std::string{"a session's destructor calls "} + call_name(call));
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    F *const           ending        = facade.get();
    ASSERT_TRUE(ending->register_stream_session(connection_id, 0) != nullptr && ending->register_stream_session(connection_id, 4) != nullptr);
    the().at_destruction = [ending, connection_id, of, call] {
        const std::uint64_t live = 4 - the().dying; // the stream of the session the registry still holds
        for (const std::uint64_t stream_id : {live, 4 - live})
            the().events.push_back(an_event<F>(of, connection_id, stream_id));
        switch (call) {
            case 'R':
                ending->reset_stream(connection_id, 4 - live, 1);
                break;
            case 'S':
                ending->send_stream_data(connection_id, 4 - live, std::string_view{"sent"});
                break;
            case 'C':
                ending->extend_stream_credit(connection_id, 4 - live, 16);
                break;
            case 'X':
                ending->close();
                break;
            case 'N':
                lifetime::require(ending->registerSession(connection_id, 8) == nullptr, "a registry that ends admits no session");
                break;
            default:
                the().at_destruction = [ending, connection_id, live] {
                    ending->reset_stream(connection_id, live, 1);
                };
                ending->unregisterSession(connection_id, live);
                break;
        }
    };
    facade.reset();
    ASSERT_FALSE(the().at_destruction) << "no session's destructor ran its call: the case proves nothing";
    EXPECT_EQ(the().told_after, "") << "the facade's class was told once its destructor had run";
    EXPECT_EQ(the().sessions_destroyed, the().sessions_made) << "a session was destroyed twice, or never";
    EXPECT_EQ(the().sessions_made, 2);
    // The endpoint's own end closes the backend, last; before it, only a destructor's own close() did.
    const auto closes = std::count(the().calls.begin(), the().calls.end(), 'X');
    EXPECT_TRUE(call == 'X' ? closes >= 1 : closes == 1) << "the backend's closes: " << the().calls;
    EXPECT_EQ(the().calls.back(), 'X') << "the backend was asked something after the endpoint's own close: " << the().calls;
}

/// A facade whose class has its own form of a session's disposal, destroyed with two sessions registered: the first
/// one destroyed disposes of the other, which the registry still holds -- or of itself. The registry forgets it by its
/// own form: the program's is a member of a class whose destructor has run.
template <typename F>
void
a_disposal_at_its_end_is_not_told(bool of_itself = false) {
    SCOPED_TRACE(of_itself ? "a session's destructor disposes of itself" : "a session's destructor disposes of the other");
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    Session<F> *const  sessions[]    = {facade->register_stream_session(connection_id, 0), facade->register_stream_session(connection_id, 4)};
    Session<F> *const  third         = facade->register_stream_session(connection_id, 8);
    ASSERT_TRUE(sessions[0] != nullptr && sessions[1] != nullptr && third != nullptr);
    third->dispose(); // while the class lives: it is told, by its own form
    ASSERT_EQ(the().told, "q") << "the class's own form of a disposal is not told while it lives: the case proves nothing";
    the().at_destruction = [&sessions, of_itself] {
        const int dying = the().dying == 0 ? 0 : 1;
        sessions[of_itself ? dying : 1 - dying]->dispose();
    };
    facade.reset();
    ASSERT_FALSE(the().at_destruction) << "no session's destructor ran its call: the case proves nothing";
    EXPECT_EQ(the().told_after, "") << "the facade's class was told once its destructor had run";
    EXPECT_EQ(the().sessions_destroyed, the().sessions_made) << "a session was destroyed twice, or never";
    EXPECT_EQ(the().sessions_made, 3);
}

/// A facade whose class has a function of its own named `disconnected` that takes a session: a session's disposal is the
/// registry's to hear, which forgets it, while the facade lives and as it ends.
template <typename F>
void
a_disposal_is_the_registrys_to_hear() {
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    Session<F> *const  sessions[]    = {facade->register_stream_session(connection_id, 0), facade->register_stream_session(connection_id, 4)};
    Session<F> *const  third         = facade->register_stream_session(connection_id, 8);
    ASSERT_TRUE(sessions[0] != nullptr && sessions[1] != nullptr && third != nullptr);
    third->dispose();
    EXPECT_EQ(the().told, "") << "the program's own function was called, found by its name";
    EXPECT_EQ(facade->session(connection_id, 8), nullptr) << "the session disposed of stayed registered";
    EXPECT_EQ(facade->session_count(), 2u);
    the().at_destruction = [&sessions] {
        sessions[the().dying == 0 ? 1 : 0]->dispose();
    };
    facade.reset();
    ASSERT_FALSE(the().at_destruction) << "no session's destructor ran its call: the case proves nothing";
    EXPECT_EQ(the().told_after, "") << "the facade's class was told once its destructor had run";
    EXPECT_EQ(the().sessions_destroyed, the().sessions_made) << "a session was destroyed twice, or never";
    EXPECT_EQ(the().sessions_made, 3);
}

/// A class whose destructor lets its sessions go itself, destroyed with two sessions registered: the first one
/// destroyed disposes of itself, and the class's own form is told -- the class lives, its members too.
template <typename F>
void
a_class_that_lets_its_sessions_go_itself_is_told() {
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    Session<F> *const  sessions[]    = {facade->register_stream_session(connection_id, 0), facade->register_stream_session(connection_id, 4)};
    ASSERT_TRUE(sessions[0] != nullptr && sessions[1] != nullptr);
    the().at_destruction = [&sessions] {
        sessions[the().dying == 0 ? 0 : 1]->dispose();
    };
    facade.reset();
    ASSERT_FALSE(the().at_destruction) << "no session's destructor ran its call: the case proves nothing";
    EXPECT_EQ(the().told, "q") << "the class's own form of a disposal, told while the class lives";
    EXPECT_EQ(the().told_after, "") << "the facade's class was told once its destructor had run";
    EXPECT_EQ(the().sessions_destroyed, the().sessions_made) << "a session was destroyed twice, or never";
    EXPECT_EQ(the().sessions_made, 2);
}

/// A facade destroyed with two sessions registered: the first one destroyed calls, on its server, every member the
/// facades give for a stream session -- for the sibling the registry held and for itself --, from its destructor
/// or from its on(disconnected) under a dispose() its destructor makes. Each is a member of an object that still
/// lives; what they answer and ask of the backend is what they did when the registry ended in its own destructor.
template <typename F>
void
the_session_members_at_its_end(bool from_its_disconnect, std::string_view answers, std::string_view asked) {
    SCOPED_TRACE(from_its_disconnect ? "called from the session's on(disconnected)" : "called from the session's destructor");
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    Session<F> *const  sessions[]    = {facade->register_stream_session(connection_id, 4), facade->register_stream_session(connection_id, 8)};
    ASSERT_TRUE(sessions[0] != nullptr && sessions[1] != nullptr);
    const auto calls = [connection_id, &sessions] {
        Session<F>         &dying = *sessions[the().dying / 4 - 1];
        Session<F>         &other = *sessions[2 - the().dying / 4];
        F                  &its   = dying.server();
        const std::uint64_t live  = other.id();
        const auto          say   = [](bool yes) {
            the().answers += yes ? 'y' : 'n';
        };
        say(its.stream_session(connection_id, live) == &other);
        say(its.stream_session(connection_id, dying.id()) == nullptr);
        say(its.stream_session(live) == &other);
        say(its.flush_stream_session(other));
        say(its.flush_stream_session(connection_id, live));
        say(its.flush_stream_session(live));
        say(its.flush_stream_session(dying));
        say(its.flush_stream_session(connection_id, dying.id()));
        say(its.open_bidirectional_stream_session(connection_id) == nullptr);
        say(its.open_unidirectional_stream_session(connection_id) == nullptr);
        say(its.finish_stream_session(dying));
        say(its.finish_stream_session(connection_id, dying.id()));
        say(its.finish_stream_session(other));
        say(its.finish_stream_session(connection_id, live));
        say(its.finish_stream_session(live));
    };
    if (from_its_disconnect) {
        the().at_disconnected = calls;
        the().at_destruction  = [&sessions] {
            sessions[the().dying / 4 - 1]->dispose();
        };
    } else
        the().at_destruction = calls;
    the().calls.clear();
    facade.reset();
    ASSERT_FALSE(the().at_destruction || the().at_disconnected) << "no session made its calls: the case proves nothing";
    EXPECT_EQ(the().answers, answers) << "what the members answered at the facade's end";
    EXPECT_EQ(the().calls, asked) << "what the backend was asked from the facade's end on";
    EXPECT_EQ(the().sessions_destroyed, the().sessions_made) << "a session was destroyed twice, or never";
    if (the().told_after != "")
        ADD_FAILURE() << "the facade's class was told once its destructor had run: " << the().told_after;
}

/// A death statement: the facade destroyed by the destructor of a session taken out of the registry, where its stream's
/// close settles it -- told by the class from its own code, outside every drain: the credit of what the session left
/// unread drains the endpoint's events at once, and a handler under it drops the program's owner.
template <typename F>
void
destroyed_where_a_close_settles_a_session_taken_out() {
    std::unique_ptr<F> facade;
    const auto         connection_id = start(facade);
    the().framed                     = true;
    lifetime::require(facade->register_stream_session(connection_id, 0) != nullptr, "a session is registered");
    the().events.push_back(data(connection_id, 0, "ab")); // two bytes its protocol leaves unread: owed to the peer
    facade->poll();
    auto owner = facade->session_handle(connection_id, 0);
    facade->unregisterSession(connection_id, 0);
    lifetime::require(owner != nullptr && facade->__taken_out_count__() == 1, "the session is taken out, the program's alone");
    the().events.push_back(an_event<F>(kind::datagram, connection_id, 0)); // told by the drain of that credit
    the().at_told = [&owner] {
        owner.reset();
    };
    the().at_destruction = doing(act::destroy, facade, connection_id);
    qb::io::async::quic::event::stream_closed whole;
    whole.connection_id = connection_id;
    whole.reason        = qb::io::quic::stream_close_reason::finished;
    facade->closed_from_its_own_code(whole);
    lifetime::require(false, "the destruction stopped the process");
}

inline std::string
name_of(::testing::TestParamInfo<kind> const &info) {
    static constexpr char const *names[] = {"Connected",    "ConnectionClosed", "StreamStarted",     "StreamData",     "StreamDataAcked",
                                            "StreamClosed", "Datagram",         "StreamLimitRaised", "PeerStopSending"};
    return names[static_cast<int>(info.param)];
}

} // namespace quic_adapter_last_owner_test

/**
 * @test A facade destroyed by the destructor of a session the registry releases, at each place it releases one, is refused
 *       before its class is told anything
 * @brief Huly QB-1284: every owner of a session the registry itself holds across the program's code is released under a
 *        frame of the endpoint -- the last one's release runs the session's destructor, the program's code. The data
 *        dispatch held the session across its hand-over by a plain owner, released as the dispatch returned: the
 *        session's on(eos) took it out of the registry, its destructor destroyed the facade, and the facade then told
 *        its class the data -- `on(stream_data)` run on a destroyed object, a heap-use-after-free under ASan, its line
 *        printed before the refusal in Release -- at its two hand-overs, of a session that goes on and of one its read
 *        ended. One statement per place and per facade.
 */
TEST(QuicAdapterLastOwnerDeathTest, AFacadeDestroyedByASessionsDestructorAtEachPlaceItsLastOwnerIsReleasedIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_last_owner_test;
    for (const auto where : t::every_place) {
        EXPECT_DEATH(t::destroyed_at<t::Server>(where), t::refused_with_nothing_told())
            << "quic::server, a session released at " << t::place_name[static_cast<int>(where)];
        EXPECT_DEATH(t::destroyed_at<t::Client>(where), t::refused_with_nothing_told())
            << "quic::connector, a session released at " << t::place_name[static_cast<int>(where)];
    }
}

/**
 * @test What a session's destructor does where the registry releases its last owner is served as from a handler
 * @brief Huly QB-1284: a destructor that closes the endpoint, unregisters another session, sends, or closes the
 *        endpoint and starts it again runs under the frame its owner is released under, as a handler runs: the
 *        registry holds the sessions that live and no other, the endpoint is in the state the act left, each session is
 *        destroyed once. The owner the data dispatch holds across its hand-over is released before the dispatch reads
 *        the transport again: what the destructor did there is read as what the session's on(eos) did -- the facade's
 *        class is told the same events and the backend asked the same calls, in the same order. A destructor that
 *        closed the endpoint and started it again: the data is the old connection's, and the class is not told it -- it
 *        was, the transport having been read before the release.
 */
TEST(QuicAdapterLastOwner, WhatASessionsDestructorDoesWhereItsLastOwnerIsReleasedIsServedAsFromAHandler) {
    namespace t = quic_adapter_last_owner_test;
    for (const auto where : t::every_place) {
        for (const auto what : t::every_served_act) {
            t::served_at<t::Server>(where, what);
            t::served_at<t::Client>(where, what);
            if (!t::goes_on_past_its_hand_over(where))
                continue; // no handler of the session is the last of the program's code at the other places
            SCOPED_TRACE(std::string{"a session released at "} + t::place_name[static_cast<int>(where)] + ", which "
                         + t::act_name[static_cast<int>(what)]);
            EXPECT_EQ(t::told_and_asked<t::Server>(where, what, true), t::told_and_asked<t::Server>(where, what, false)) << "quic::server";
            EXPECT_EQ(t::told_and_asked<t::Client>(where, what, true), t::told_and_asked<t::Client>(where, what, false)) << "quic::connector";
        }
        if (!t::goes_on_past_its_hand_over(where))
            continue;
        const auto restarted = t::told_and_asked<t::Server>(where, t::act::restart, true);
        EXPECT_EQ(restarted.first.find('d'), std::string::npos)
            << "the data of a connection the destructor closed was told to the class: " << restarted.first;
    }
}

/**
 * @test A facade destroyed where a stream's close settles a session taken out is refused before the registry is read
 * @brief Huly QB-1284: the registry settles a session taken out when its stream closes whole -- told its stream is
 *        gone, what it left unread given back. It kept an owner of the session across that credit: outside a drain the
 *        credit drains the endpoint's events, a handler under it dropped the program's owner, and the registry's became
 *        the last one, released under no frame of its own -- the session's destructor destroyed the facade, and the
 *        registry read its ended streams next, freed (a heap-use-after-free under ASan; in Release the read shows
 *        nothing). It keeps no owner across the credit: the session dies where the program dropped it, under the frame
 *        of that handler.
 */
TEST(QuicAdapterLastOwnerDeathTest, AFacadeDestroyedWhereACloseSettlesASessionTakenOutIsRefusedBeforeTheRegistryIsRead) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_adapter_last_owner_test;
    EXPECT_DEATH(t::destroyed_where_a_close_settles_a_session_taken_out<t::Server>(), quic_adapter_lifetime_test::refused_cleanly());
    EXPECT_DEATH(t::destroyed_where_a_close_settles_a_session_taken_out<t::Client>(), quic_adapter_lifetime_test::refused_cleanly());
}

/**
 * @test A facade destroyed with sessions registered tells its class nothing of what their destructors bring
 * @brief Huly QB-1284 (in 3.3.0 too): the registry lets its sessions go as the facade is destroyed, after the
 *        destructor of the program's class; a session's destructor that calls its facade -- a reset, a send, a credit,
 *        the endpoint's close, a sibling unregistered -- drains the endpoint's events, and the facade told them to the
 *        program's class: `on(...)` run on an object whose members are destroyed (a heap-use-after-free under ASan at
 *        the read of a member; a handler counted after the destructor in every build). The registry ends in a class
 *        between the endpoint and the facade: nothing it brings is told above the endpoint. One case per event kind
 *        the facades dispatch and per facade, each for the six calls.
 */
class QuicAdapterFacadeEndByKind : public ::testing::TestWithParam<qb::io::quic::backend_event::kind> {};

TEST_P(QuicAdapterFacadeEndByKind, AServerDestroyedWithSessionsTellsItsClassNothingOfThisKind) {
    namespace t = quic_adapter_last_owner_test;
    for (const char call : t::every_call)
        t::nothing_told_at_its_end<t::Server>(GetParam(), call);
}

TEST_P(QuicAdapterFacadeEndByKind, AConnectorDestroyedWithSessionsTellsItsClassNothingOfThisKind) {
    namespace t = quic_adapter_last_owner_test;
    for (const char call : t::every_call)
        t::nothing_told_at_its_end<t::Client>(GetParam(), call);
}

INSTANTIATE_TEST_SUITE_P(EveryKind, QuicAdapterFacadeEndByKind,
                         ::testing::Values(qb::io::quic::backend_event::kind::connected, qb::io::quic::backend_event::kind::connection_closed,
                                           qb::io::quic::backend_event::kind::stream_started, qb::io::quic::backend_event::kind::stream_data,
                                           qb::io::quic::backend_event::kind::stream_data_acked,
                                           qb::io::quic::backend_event::kind::stream_closed, qb::io::quic::backend_event::kind::datagram,
                                           qb::io::quic::backend_event::kind::stream_limit_raised,
                                           qb::io::quic::backend_event::kind::peer_stop_sending),
                         quic_adapter_last_owner_test::name_of);

/**
 * @test A facade destroyed with sessions registered tells its class no disposal of one by another's destructor
 * @brief Huly QB-1284 (in 3.3.0 too): a class that declares its own `disconnected(connection, stream)` is told each
 *        disposal of a session the registry holds. A session's destructor that disposed of another at the facade's end
 *        reached that function after the class's destructor. The registry forgets the session by its own form from its
 *        end on.
 */
TEST(QuicAdapterFacadeEnd, ADisposalByASessionsDestructorAtTheFacadesEndIsNotToldToItsClass) {
    namespace t = quic_adapter_last_owner_test;
    t::a_disposal_at_its_end_is_not_told<t::DisposingServer>();
    t::a_disposal_at_its_end_is_not_told<t::DisposingClient>();
}

/**
 * @test A facade destroyed with sessions registered tells no disposal to a class whose own form hides the registry's
 * @brief Huly QB-1284 (in 3.3.0 too): a class that declares `disconnected()` by the two ids and hides the registry's
 *        forms is called by a session's `dispose()` directly.
 *        A session's destructor that disposed of itself or of another at the facade's end called that member after the
 *        class's destructor. From its end on the registry forgets the session by its own form, the object that asks
 *        named, and the class is told nothing.
 */
TEST(QuicAdapterFacadeEnd, ADisposalAtTheFacadesEndIsNotToldToAClassWhoseOwnFormHidesTheRegistrys) {
    namespace t = quic_adapter_last_owner_test;
    for (const bool of_itself : {false, true}) {
        t::a_disposal_at_its_end_is_not_told<t::ToldByIds<qb::io::async::quic::server>>(of_itself);
        t::a_disposal_at_its_end_is_not_told<t::ToldByIds<qb::io::async::quic::connector>>(of_itself);
    }
}

/**
 * @test A function of the program's facade named `disconnected` that takes a session is told no disposal: the registry is
 * @brief Huly QB-1284: a session's `dispose()` called the form that takes the session, found by its name in its server's
 *        class: a program's own function for its handlers, which 3.3.0 never called -- it tells an end by the two ids --,
 *        and the session stayed registered for good. The registry forgets it, by its own form, beside the program's
 *        function or hidden by it.
 */
TEST(QuicAdapterFacadeEnd, AFunctionOfTheFacadesOwnThatTakesASessionIsToldNoDisposal) {
    namespace t = quic_adapter_last_owner_test;
    t::a_disposal_is_the_registrys_to_hear<t::EndsItsUsers<qb::io::async::quic::server>>();
    t::a_disposal_is_the_registrys_to_hear<t::EndsItsUsers<qb::io::async::quic::connector>>();
    t::a_disposal_is_the_registrys_to_hear<t::EndsItsUsersAlone<qb::io::async::quic::server>>();
    t::a_disposal_is_the_registrys_to_hear<t::EndsItsUsersAlone<qb::io::async::quic::connector>>();
}

/**
 * @test A session's destructor at the facade's end calls the facade's session members on an object that still lives
 * @brief Huly QB-1284: the registry ends in the class between the endpoint and the facade, and what a stream session
 *        may call on its server or connector there -- `stream_session()`, `flush_stream_session()`,
 *        `finish_stream_session()`, `open_bidirectional_stream_session()`, `open_unidirectional_stream_session()`, in
 *        each of their forms -- is a member of that class, not of the facade above it, whose destructor has run: no
 *        report of a member call on an object of another type, and the answers and the calls of the backend they made
 *        when the registry ended in its own destructor -- but for a sibling, which has left the registry with it.
 */
TEST(QuicAdapterFacadeEnd, TheSessionMembersASessionCallsAtTheFacadesEndAreThoseOfAnObjectThatLives) {
    namespace t = quic_adapter_last_owner_test;
    // From its destructor: neither session is found by its ids; the forms that take one flush it, and finish its stream
    // once; each stream opened is refused its session and reset; then the endpoint's own close. From its
    // on(disconnected) the dying session is disposed of: nothing is handed over for it.
    t::the_session_members_at_its_end<t::Server>(false, "nynynnynyyynynn", "oRoRFFX");
    t::the_session_members_at_its_end<t::Client>(false, "nynynnynyyynynn", "oRoRFFX");
    t::the_session_members_at_its_end<t::Server>(true, "nynynnnnyynnynn", "oRoRFX");
    t::the_session_members_at_its_end<t::Client>(true, "nynynnnnyynnynn", "oRoRFX");
}

/**
 * @test A class whose destructor lets its sessions go is told by them, while it lives
 * @brief Huly QB-1284: what a session's destructor may call at the registry's end is what still lives there -- the
 *        endpoint, the registry, the class that ends it --, not the members of the program's class. A program whose
 *        sessions need those as they end calls `clearSessions()` in its own destructor: the sessions go while the
 *        class and its members live, and its own form of a disposal is told.
 */
TEST(QuicAdapterFacadeEnd, AClassThatLetsItsSessionsGoInItsDestructorIsToldByThem) {
    namespace t = quic_adapter_last_owner_test;
    t::a_class_that_lets_its_sessions_go_itself_is_told<t::LetsGoItself<qb::io::async::quic::server>>();
    t::a_class_that_lets_its_sessions_go_itself_is_told<t::LetsGoItself<qb::io::async::quic::connector>>();
}

// =============================================================================
// QB-1284: A REGISTRATION ANSWERS THE SESSION IT MADE, WHATEVER IDS ITS TYPE SAYS
// =============================================================================

namespace quic_adapter_own_ids_test {
/// A session of a type of one's own that says none of a stream's ids: its server knows it by the address it was given. It
/// takes its stream's input and has no output.
class Nameless {
public:
    explicit Nameless(std::uint64_t) noexcept {}

    std::string taken;

    bool
    append(std::string_view data) {
        taken.append(data);
        return true;
    }
    bool
    process() noexcept {
        return true;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return 0;
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return 0;
    }
    void
    dispose() noexcept {}
};
class NamelessServer : public qb::io::async::quic::server<NamelessServer, Nameless> {
public:
    using server::server;
};
/// One whose ids are the program's numbering, not those it is registered under.
class Renumbered : public quic_adapter_test::OwnQuicStreamSession {
public:
    using quic_adapter_test::OwnQuicStreamSession::OwnQuicStreamSession;

    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return OwnQuicStreamSession::id() + 100;
    }
};
class RenumberedServer : public qb::io::async::quic::server<RenumberedServer, Renumbered> {
public:
    using server::server;
};
} // namespace quic_adapter_own_ids_test

/**
 * @test A server's registration of a session whose type says no ids, or says others, returns that session
 * @brief Huly QB-1284: the registration returned what the registry held under the ids the session says. It returned
 *        nullptr, with the session registered, for a type of one's own that says none or numbers its sessions otherwise.
 */
TEST(QuicAdapterServer, ARegistrationReturnsTheSessionOfATypeThatSaysNoIdsOrOthers) {
    namespace t          = quic_adapter_own_ids_test;
    const auto registers = [](auto &server) {
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        auto *const session = server.register_stream_session(5, 0);
        ASSERT_NE(session, nullptr);
        EXPECT_EQ(session, server.session(5, 0));
        EXPECT_EQ(server.registerSession(5, 0), session) << "the session already registered";
        EXPECT_EQ(server.session_count(), 1u);
    };
    FakeQuicBackend *raw = nullptr;
    {
        SCOPED_TRACE("no ids");
        t::NamelessServer server{make_fake(raw)};
        registers(server);
        quic_adapter_test::queue_stream_data(*raw, 5, 0, "data", false);
        server.poll();
        ASSERT_NE(server.session(5, 0), nullptr);
        EXPECT_EQ(server.session(5, 0)->taken, "data") << "its stream's input, with nothing to hand over after it";
    }
    {
        SCOPED_TRACE("other ids");
        t::RenumberedServer server{make_fake(raw)};
        registers(server);
    }
}

// =============================================================================
// QB-1284: ONE OWNER A HAND-OVER BY IDENTIFIERS, AND WHOSE SEND IS FRAMED
// =============================================================================

namespace quic_adapter_hand_over_owner_test {
/// A session with an `on(event::eos)`: its hand-over tells it, before its FIN.
class Hearing : public qb::io::use<Hearing>::quic::session {
public:
    using Base = qb::io::use<Hearing>::quic::session;
    using Base::Base;

    void
    on(qb::io::async::event::eos &&) {}
};
/// A server that reads, under a send of a hand-over, how many owners its one session has.
template <typename Session>
class Counting : public qb::io::async::quic::server<Counting<Session>, Session> {
public:
    using Counting::server::server;

    long owners = 0; ///< the most seen under a send

    void
    on(qb::io::async::quic::event::stream_data_acked const &) {
        for (auto const &[key, session] : this->sessions())
            owners = std::max(owners, session.use_count());
    }
};

/// A server whose class hands its sessions' output over with a send of its own, and has a `send_stream_data()` that
/// is not the endpoint's: each runs a step.
class Sending : public qb::io::async::quic::server<Sending, qb::io::test::DummyQuicStreamSession> {
public:
    using server::server;

    std::function<void()> at_send;

    void
    send_stream_data(std::uint64_t, std::uint64_t, std::span<const std::byte>, bool = false) {
        std::exchange(at_send, nullptr)();
    }
    void
    hand_over_with_its_send(qb::io::test::DummyQuicStreamSession &session) {
        static_cast<void>(drain_stream_output(
            session, [this](std::uint64_t, std::uint64_t, std::span<const std::byte>, bool) { std::exchange(at_send, nullptr)(); }));
    }
    void
    hand_over_with_its_class(qb::io::test::DummyQuicStreamSession &session) {
        static_cast<void>(__flush_session__(*this, session, server_role()));
    }
};
} // namespace quic_adapter_hand_over_owner_test

/**
 * @test A flush and a finish by identifiers keep one owner of their session
 * @brief Huly QB-1284: the owner the identifiers found is the one kept across the hand-over. A second one was copied after
 *        a second search of the registry, and released. A session with no on(eos) has none taken until something is told.
 */
TEST(QuicAdapterServer, AFlushAndAFinishByIdentifiersKeepOneOwnerOfTheirSession) {
    namespace t       = quic_adapter_hand_over_owner_test;
    const auto counts = []<typename Session>(std::type_identity<Session>, int form) {
        SCOPED_TRACE("form " + std::to_string(form));
        FakeQuicBackend     *raw = nullptr;
        t::Counting<Session> server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        auto *const session = server.register_stream_session(5, 0);
        ASSERT_NE(session, nullptr);
        session->publish("data", std::size_t{4});
        raw->ack_on_send_stream_data = true; // the ack told under the send
        const bool done              = form == 0   ? server.flush_stream_session(5, 0)
                                       : form == 1 ? server.flush_stream_session(0)
                                       : form == 2 ? server.finish_stream_session(5, 0)
                                                   : server.finish_stream_session(0);
        EXPECT_TRUE(done);
        EXPECT_EQ(raw->sent_stream_bytes, 4u);
        EXPECT_EQ(server.owners, 2) << "the registry's, and the hand-over's";
    };
    for (const int form : {0, 1, 2, 3}) {
        {
            SCOPED_TRACE("with an on(eos)");
            counts(std::type_identity<t::Hearing>{}, form);
        }
        counts(std::type_identity<qb::io::test::DummyQuicStreamSession>{}, form);
    }
}

/**
 * @test A session of a type of one's own flushed and finished under the identifiers it is registered under goes on
 * @brief Huly QB-1284: whether such a session goes on is read from the registry by the ids it says. It says others than
 *        those it is registered under: the registry held none under them before the hand-over, and holds none after.
 */
TEST(QuicAdapterServer, AnOwnTypesSessionThatSaysOtherIdsIsFlushedAndFinishedByItsOwn) {
    FakeQuicBackend                            *raw = nullptr;
    quic_adapter_own_ids_test::RenumberedServer server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("data");
    EXPECT_TRUE(server.flush_stream_session(5, 0)) << "a session still registered was said to be gone";
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_TRUE(server.finish_stream_session(5, 0)) << "no FIN went out for a session still registered";
    EXPECT_EQ(raw->fin_calls, 1);
}

/**
 * @test A server destroyed under a send of its class's own is refused there
 * @brief Huly QB-1284: the endpoint's own send reads the mark of the endpoint's destruction itself, and is made with no
 *        frame around it. A send of one's own does not: the one a facade hands in, and the `send_stream_data()` its class
 *        declares, found when the class hands itself in as the endpoint.
 */
TEST(QuicAdapterLifetimeDeathTest, AServerDestroyedUnderASendOfItsClasssOwnIsRefused) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t         = quic_adapter_hand_over_owner_test;
    namespace lifetime  = quic_adapter_lifetime_test;
    const auto destroys = [](bool its_class) {
        FakeQuicBackend *raw    = nullptr;
        auto             server = std::make_unique<t::Sending>(make_fake(raw));
        lifetime::require(server->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""), "the server listens");
        auto *const session = server->register_stream_session(5, 0);
        lifetime::require(session != nullptr, "a session is registered");
        session->publish("data", std::size_t{4});
        server->at_send = [&server] {
            server.reset();
        };
        if (its_class)
            server->hand_over_with_its_class(*session);
        else
            server->hand_over_with_its_send(*session);
        lifetime::require(false, "the destruction stopped the process");
    };
    EXPECT_DEATH(destroys(false), lifetime::refused_cleanly()) << "the send handed in";
    EXPECT_DEATH(destroys(true), lifetime::refused_cleanly()) << "the class's own send_stream_data()";
}

// =============================================================================
// QB-1284: A HAND-OVER GIVES ALL IT GIVES, THEN TELLS WHAT THAT BROUGHT
// =============================================================================

namespace quic_adapter_tells_last_test {
/// A server whose handler of a stream's acks, told by the backend under each send, runs a step.
class Teller : public qb::io::async::quic::server<Teller, qb::io::test::DummyQuicStreamSession> {
public:
    using server::server;

    std::function<void()> at_ack;

    void
    on(qb::io::async::quic::event::stream_data_acked const &) {
        if (at_ack)
            std::exchange(at_ack, nullptr)();
    }
};

using Session = qb::io::test::DummyQuicStreamSession;

/// What a server's own code runs once, when armed.
struct Armed {
    std::function<void()> step;

    void
    run() {
        if (step)
            std::exchange(step, nullptr)();
    }
};
/// Servers that hear nothing of a stream's acks, and run the step where a drain runs their code: in its last hook, in the
/// facade's, in a dispatch they replace; then the same two hooks replaced by a class derived from the server's own.
struct AfterEvents
    : qb::io::async::quic::server<AfterEvents, Session>
    , Armed {
    using server::server;
    void
    after_dispatch_events() override {
        run();
    }
};
struct Settling
    : qb::io::async::quic::server<Settling, Session>
    , Armed {
    using server::server;
    void
    settled() override {
        run();
    }
};
struct Dispatching
    : qb::io::async::quic::server<Dispatching, Session>
    , Armed {
    using server::dispatch;
    using server::server;
    void
    dispatch(qb::io::async::quic::event::stream_data_acked const &) override {
        run();
    }
};
struct Plain
    : qb::io::async::quic::server<Plain, Session>
    , Armed {
    using server::server;
};
struct DerivedAfterEvents : Plain {
    using Plain::Plain;
    void
    after_dispatch_events() override {
        run();
    }
};
struct DerivedSettling : Plain {
    using Plain::Plain;
    void
    settled() override {
        run();
    }
};
/// One whose names there are its own business: overridden in private, beside other functions of the same name.
class Overloading
    : public qb::io::async::quic::server<Overloading, Session>
    , public Armed {
public:
    using server::server;

private:
    using server::after_dispatch_events;
    void
    settled() override {
        run();
    }
    void
    settled(int) {}
    template <typename T>
    void
    after_dispatch_events(T) {}
};
/// A connector whose sessions are of a type of one's own, with a step at its connection's close.
class OwnConnector : public qb::io::async::quic::connector<OwnConnector, quic_adapter_test::OwnQuicStreamSession> {
public:
    using connector::connector;

    std::function<void()> at_close;

    void
    on(qb::io::async::quic::event::connection_closed const &) {
        if (at_close)
            std::exchange(at_close, nullptr)();
    }
};

/// An endpoint that hears every event, and runs its step at the first one told.
template <template <typename, typename> class Facade>
struct Hearing
    : Facade<Hearing<Facade>, Session>
    , Armed {
    using Facade<Hearing, Session>::Facade;

    void
    on(qb::io::async::quic::event::connected const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::connection_closed const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::stream_started const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::stream_data const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::stream_data_acked const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::stream_closed const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::datagram const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::stream_limit_raised const &) {
        run();
    }
    void
    on(qb::io::async::quic::event::peer_stop_sending const &) {
        run();
    }
};
} // namespace quic_adapter_tells_last_test

/**
 * @test What a handler told under a finish writes to the session leaves before the FIN
 * @brief Huly QB-1284: a finish gives its session's bytes, tells what they brought, and only then gives the FIN, as in 3.3.0. A
 *        handler that finishes the session itself there sends the FIN: one, which both finishes answer for.
 */
TEST(QuicAdapterServer, WhatAHandlerToldUnderAFinishWritesLeavesBeforeTheFin) {
    for (const bool by_ids : {false, true}) {
        for (const bool finishes : {false, true}) {
            SCOPED_TRACE(std::string(by_ids ? "by ids" : "by reference") + (finishes ? ", finished there" : ""));
            FakeQuicBackend                     *raw = nullptr;
            quic_adapter_tells_last_test::Teller server{make_fake(raw)};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            auto *const session = server.register_stream_session(5, 0);
            ASSERT_NE(session, nullptr);
            session->publish("data", std::size_t{4});
            raw->ack_on_send_stream_data = true;
            int fins                     = -1;
            server.at_ack                = [&] {
                fins = raw->fin_calls;
                session->publish("more", std::size_t{4});
                if (finishes) {
                    EXPECT_TRUE(server.finish_stream_session(*session));
                }
            };
            EXPECT_TRUE(by_ids ? server.finish_stream_session(5, 0) : server.finish_stream_session(*session));
            EXPECT_EQ(fins, 0) << "the FIN left before the handler ran";
            EXPECT_EQ(raw->sent_stream_bytes, 8u);
            EXPECT_EQ(raw->fin_calls, 1);
            EXPECT_FALSE(server.finish_stream_session(*session)) << "finished already";
        }
    }
}

/**
 * @test A stream whose close the send of its bytes brings is not finished
 * @brief Huly QB-1284: a finish that keeps no owner of its session until something is told reads it after a close released
 *        it from the registry, and sends no FIN on the stream that closed.
 */
TEST(QuicAdapterServer, AStreamItsBytesCloseIsNotFinished) {
    for (const bool by_ids : {false, true}) {
        SCOPED_TRACE(by_ids);
        FakeQuicBackend                     *raw = nullptr;
        quic_adapter_tells_last_test::Teller server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        auto *const session = server.register_stream_session(5, 0);
        ASSERT_NE(session, nullptr);
        session->publish("data", std::size_t{4});
        raw->close_stream_on_send = true;
        EXPECT_FALSE(by_ids ? server.finish_stream_session(5, 0) : server.finish_stream_session(*session));
        EXPECT_EQ(raw->fin_calls, 0);
        EXPECT_EQ(raw->reset_stream_calls, 0);
        EXPECT_EQ(server.session(5, 0), nullptr) << "its stream closed whole";
    }
}

/**
 * @test The packets of a finish's bytes go out when the program's code ends the finish there
 * @brief Huly QB-1284: a finish drains its packets once, after its FIN. A hook of the server's own that clears its sessions
 *        when the bytes were given leaves no FIN to send, and the bytes were the backend's by then.
 */
TEST(QuicAdapterServer, AFinishAHookEndsDrainsThePacketsOfWhatItGave) {
    FakeQuicBackend                       *raw = nullptr;
    quic_adapter_tells_last_test::Settling server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const session = server.register_stream_session(5, 0);
    ASSERT_NE(session, nullptr);
    session->publish("data", std::size_t{4});
    server.step = [&] {
        server.clearSessions();
    };
    const auto drained = raw->drain_packets_calls;
    EXPECT_FALSE(server.finish_stream_session(*session));
    EXPECT_EQ(raw->sent_stream_bytes, 4u);
    EXPECT_EQ(raw->fin_calls, 0);
    EXPECT_GT(raw->drain_packets_calls, drained) << "what was given waits for the next call";
}

/**
 * @test A handler that flushes the session again under the telling of its flush
 * @brief Huly QB-1284: it finds a finished hand-over: what went out is not in the session's output any more.
 */
TEST(QuicAdapterServer, AHandlerThatFlushesUnderTheTellingOfAFlushSendsNothingTwice) {
    for (const bool flushes : {false, true}) {
        SCOPED_TRACE(flushes);
        FakeQuicBackend                     *raw = nullptr;
        quic_adapter_tells_last_test::Teller server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        auto *const session = server.register_stream_session(5, 0);
        ASSERT_NE(session, nullptr);
        session->publish("data", std::size_t{4});
        raw->ack_on_send_stream_data = true;
        std::size_t left             = 99;
        server.at_ack                = [&] {
            left = session->pendingWrite();
            session->publish("again", std::size_t{5});
            if (flushes) {
                EXPECT_TRUE(server.flush_stream_session(*session));
            }
        };
        EXPECT_TRUE(server.flush_stream_session(*session));
        EXPECT_EQ(left, 0u);
        EXPECT_EQ(raw->sent_stream_bytes, 9u) << "what the handler had it publish goes out too, once";
        EXPECT_EQ(raw->send_stream_data_calls, 2);
    }
}

/**
 * @test A handler that takes the session out under the telling of its flush, its last owner
 * @brief Huly QB-1284: the flush holds no owner of the session until something is told; it takes the registry's before
 *        that, and reads its session after: taken out of the registry, it goes on while its stream does, and what it was
 *        given to write goes out.
 */
TEST(QuicAdapterServer, AHandlerThatTakesTheSessionOutUnderTheTellingOfItsFlush) {
    for (const bool by_ids : {false, true}) {
        for (const bool writes : {false, true}) {
            SCOPED_TRACE(std::string(by_ids ? "by ids" : "by reference") + (writes ? ", written to" : ""));
            FakeQuicBackend                     *raw = nullptr;
            quic_adapter_tells_last_test::Teller server{make_fake(raw)};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            auto *const session = server.register_stream_session(5, 0);
            ASSERT_NE(session, nullptr);
            session->publish("data", std::size_t{4});
            raw->ack_on_send_stream_data = true;
            server.at_ack                = [&] {
                server.unregisterSession(5, 0);
                if (writes)
                    session->publish("again", std::size_t{5});
            };
            EXPECT_TRUE(by_ids ? server.flush_stream_session(5, 0) : server.flush_stream_session(*session));
            EXPECT_EQ(raw->sent_stream_bytes, writes ? 9u : 4u);
            EXPECT_EQ(server.session_count(), 0u);
        }
    }
}

/**
 * @test A flush answers what its session became, wherever the drain it makes ran the program's code
 * @brief Huly QB-1284: a flush reads its session again when a facade told something. The hooks of a drain and a replaced
 *        dispatch are told by nobody: a class that replaces one -- the server's own, or one derived from it -- has its
 *        session read again after each flush.
 */
TEST(QuicAdapterServer, AFlushReadsItsSessionAgainWhereverItsDrainRanTheProgramsCode) {
    namespace t        = quic_adapter_tells_last_test;
    const auto flushes = []<typename Server>(std::type_identity<Server>) {
        for (const bool by_ids : {false, true}) {
            for (const bool ends : {false, true}) {
                SCOPED_TRACE(std::string(by_ids ? "by ids" : "by reference") + (ends ? ", ended" : ", written to"));
                FakeQuicBackend *raw = nullptr;
                Server           server{make_fake(raw)};
                ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
                auto *const session = server.register_stream_session(5, 0);
                ASSERT_NE(session, nullptr);
                session->publish("data", std::size_t{4});
                raw->ack_on_send_stream_data = true;
                server.step                  = [&] {
                    if (ends)
                        session->disconnect(1);
                    else
                        session->publish("again", std::size_t{5});
                };
                const bool goes_on = by_ids ? server.flush_stream_session(5, 0) : server.flush_stream_session(*session);
                EXPECT_FALSE(server.step) << "the step did not run: the case proves nothing";
                EXPECT_EQ(goes_on, !ends);
                EXPECT_EQ(raw->sent_stream_bytes, ends ? 4u : 9u);
                EXPECT_EQ(raw->reset_stream_calls, ends ? 1 : 0) << "a session that ended has its stream reset";
            }
        }
    };
    {
        SCOPED_TRACE("after_dispatch_events()");
        flushes(std::type_identity<t::AfterEvents>{});
    }
    {
        SCOPED_TRACE("settled()");
        flushes(std::type_identity<t::Settling>{});
    }
    {
        SCOPED_TRACE("dispatch()");
        flushes(std::type_identity<t::Dispatching>{});
    }
    {
        SCOPED_TRACE("after_dispatch_events() of a class derived from the server's");
        flushes(std::type_identity<t::DerivedAfterEvents>{});
    }
    {
        SCOPED_TRACE("settled() of a class derived from the server's");
        flushes(std::type_identity<t::DerivedSettling>{});
    }
    {
        SCOPED_TRACE("a private settled() among others of the name");
        flushes(std::type_identity<t::Overloading>{});
    }
}

/**
 * @test A flush hands over what a handler of any event told under it had its session write
 * @brief Huly QB-1284: each facade, a server's and a connector's, says that it tells before each of the nine events of an
 *        endpoint; a flush reads its session again then, and not otherwise. A close of the session's stream or connection
 *        told under the flush ends the hand-over: the session is gone.
 */
TEST(QuicAdapterFacades, AFlushHandsOverWhatAHandlerOfAnyEventToldUnderItWrote) {
    namespace t        = quic_adapter_tells_last_test;
    using event        = qb::io::quic::backend_event;
    const auto flushes = [](auto &endpoint, FakeQuicBackend *raw, std::uint64_t connection_id, std::uint64_t other) {
        for (const auto type :
             {event::kind::stream_limit_raised, event::kind::peer_stop_sending, event::kind::datagram, event::kind::stream_data_acked,
              event::kind::connected, event::kind::stream_started, event::kind::stream_data, event::kind::stream_closed,
              event::kind::connection_closed}) {
            SCOPED_TRACE("event " + std::to_string(static_cast<int>(type)));
            const bool closes = type == event::kind::stream_closed || type == event::kind::connection_closed;
            const bool others = type == event::kind::stream_started || type == event::kind::stream_data;
            const auto held   = [&] {
                static_cast<void>(endpoint.registerSession(connection_id, 0));
                return endpoint.session_handle(connection_id, 0);
            }();
            ASSERT_NE(held, nullptr);
            const auto before = raw->sent_stream_bytes;
            held->publish("data", std::size_t{4});
            endpoint.step = [&] {
                held->publish("again", std::size_t{5});
            };
            raw->queued_events.push_back({type, connection_id, others ? other : 0, 0, {}, {}});
            EXPECT_EQ(endpoint.flush_stream_session(*held), !closes);
            EXPECT_FALSE(endpoint.step) << "the event was not told: the case proves nothing";
            EXPECT_EQ(raw->sent_stream_bytes - before, closes ? 4u : 9u);
        }
    };
    {
        SCOPED_TRACE("a server");
        FakeQuicBackend                        *raw = nullptr;
        t::Hearing<qb::io::async::quic::server> server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        flushes(server, raw, 5, 4);
    }
    {
        SCOPED_TRACE("a connector");
        FakeQuicBackend                           *raw = nullptr;
        t::Hearing<qb::io::async::quic::connector> client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        flushes(client, raw, 0, 1);
    }
}

/**
 * @test A flush of another session under the telling of a flush
 * @brief Huly QB-1284: each flush finds its own session, and the outer one hands over what its session was given meanwhile.
 */
TEST(QuicAdapterServer, AFlushUnderTheTellingOfAnotherSessionsFlush) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_tells_last_test::Teller server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    auto *const one = server.register_stream_session(5, 0);
    auto *const two = server.register_stream_session(5, 4);
    ASSERT_NE(one, nullptr);
    ASSERT_NE(two, nullptr);
    one->publish("data", std::size_t{4});
    raw->ack_on_send_stream_data = true;
    bool inner                   = false;
    server.at_ack                = [&] {
        two->publish("others", std::size_t{6});
        inner = server.flush_stream_session(*two);
        one->publish("again", std::size_t{5});
    };
    EXPECT_TRUE(server.flush_stream_session(*one));
    EXPECT_TRUE(inner);
    EXPECT_EQ(raw->sent_stream_bytes, 15u);
    EXPECT_EQ(raw->sent_stream_id, 0u) << "the last send is the outer flush's second";
    EXPECT_EQ(one->pendingWrite(), 0u);
    EXPECT_EQ(two->pendingWrite(), 0u);
}

/**
 * @test A session no registry holds, flushed
 * @brief Huly QB-1284: the server hands over the output of a session of the program's own; what a handler under the flush
 *        has it write goes out too, as in 3.3.0.
 */
TEST(QuicAdapterServer, ASessionNoRegistryHoldsIsFlushedWhole) {
    FakeQuicBackend                     *raw = nullptr;
    quic_adapter_tells_last_test::Teller server{make_fake(raw)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
    quic_adapter_tells_last_test::Session session{0};
    session.assign_quic_ids(5, 0);
    session.publish("data", std::size_t{4});
    raw->ack_on_send_stream_data = true;
    server.at_ack                = [&] {
        session.publish("again", std::size_t{5});
    };
    EXPECT_TRUE(server.flush_stream_session(session));
    EXPECT_EQ(raw->sent_stream_bytes, 9u);
}

/**
 * @test A session that its protocol ended, one finished already and one whose stream has no half of ours, handed over
 * @brief Huly QB-1284: a hand-over that gives its session's output and nothing else is for a session that goes on. One its
 *        protocol ended has its output delivered, its stream finished, and ends; one finished already sends nothing more,
 *        whatever was written to it, and no second FIN; a stream the peer alone writes to takes no FIN. None of the three
 *        has an `on(event::eos)`.
 */
TEST(QuicAdapterServer, ASessionThatDoesNotGoOnIsHandedOverAsItIs) {
    using qb::io::test::EchoQuicServer;
    for (const bool by_ids : {false, true}) {
        SCOPED_TRACE(by_ids ? "by ids" : "by reference");
        const auto flush = [&](EchoQuicServer &server, auto &session, std::uint64_t id) {
            return by_ids ? server.flush_stream_session(5, id) : server.flush_stream_session(session);
        };
        const auto finish = [&](EchoQuicServer &server, auto &session, std::uint64_t id) {
            return by_ids ? server.finish_stream_session(5, id) : server.finish_stream_session(session);
        };
        for (const bool finishes : {false, true}) {
            SCOPED_TRACE(finishes ? "its protocol ended it, finished" : "its protocol ended it, flushed");
            FakeQuicBackend *raw = nullptr;
            EchoQuicServer   server{make_fake(raw)};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            ASSERT_NE(server.register_stream_session(5, 0), nullptr);
            const auto session = server.session_handle(5, 0);
            static_cast<void>(session->switch_protocol<qb::io::test::EchoQuicProtocol>(*session));
            session->publish("data", std::size_t{4});
            session->close_after_deliver();
            EXPECT_EQ(finishes ? finish(server, *session, 0) : flush(server, *session, 0), finishes) << "a FIN was sent; the session ended";
            EXPECT_EQ(raw->sent_stream_bytes, 4u);
            EXPECT_EQ(raw->fin_calls, 1);
            EXPECT_EQ(raw->reset_stream_calls, 0);
            EXPECT_FALSE(session->is_connected());
        }
        {
            SCOPED_TRACE("finished already");
            FakeQuicBackend *raw = nullptr;
            EchoQuicServer   server{make_fake(raw)};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            auto *const session = server.register_stream_session(5, 0);
            ASSERT_NE(session, nullptr);
            session->publish("data", std::size_t{4});
            EXPECT_TRUE(finish(server, *session, 0));
            std::memcpy(session->out().allocate_back(4), "late", 4);
            EXPECT_TRUE(flush(server, *session, 0)) << "it goes on until its stream closes";
            EXPECT_FALSE(finish(server, *session, 0));
            EXPECT_EQ(raw->sent_stream_bytes, 4u) << "written after its FIN";
            EXPECT_EQ(raw->fin_calls, 1);
        }
        {
            SCOPED_TRACE("no half of ours");
            FakeQuicBackend *raw = nullptr;
            EchoQuicServer   server{make_fake(raw)};
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
            auto *const session = server.register_stream_session(5, 2); // the client's, one way
            ASSERT_NE(session, nullptr);
            EXPECT_FALSE(finish(server, *session, 2));
            EXPECT_EQ(raw->fin_calls, 0);
        }
    }
}

/**
 * @test A hand-over sends nothing on the connection a handler under its own send opened
 * @brief Huly QB-1284: the connection closes under a first send; its handler writes to the old session and connects again, as
 *        the book shows it. A type of one's own carries no "stream gone": the transport the hand-over began on is what keeps
 *        its second send, and its FIN, from the new connection.
 */
TEST(QuicAdapterConnector, AHandOverSendsNothingOnTheConnectionAHandlerUnderItsSendOpened) {
    for (const bool finish : {false, true}) {
        SCOPED_TRACE(finish ? "a finish" : "a flush");
        quic_adapter_test::own_eos_hook                = nullptr;
        FakeQuicBackend                           *raw = nullptr;
        quic_adapter_tells_last_test::OwnConnector client{make_fake(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        ASSERT_NE(client.registerSession(0, 0), nullptr);
        const auto held = client.session_handle(0, 0);
        ASSERT_NE(held, nullptr);
        held->publish("one!");
        client.at_close = [&] {
            held->publish("two!");
            EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        };
        raw->close_on_send_stream_data = true;
        static_cast<void>(finish ? client.finish_stream_session(*held) : client.flush_stream_session(*held));
        ASSERT_FALSE(client.at_close) << "the close was not told: the case proves nothing";
        ASSERT_EQ(raw->start_client_calls, 2);
        EXPECT_EQ(raw->send_stream_data_calls, 1) << "what the old connection's session wrote went out on the new one";
        EXPECT_EQ(raw->fin_calls, 0);
    }
}

/**
 * @test What the backend refused is not counted as written
 * @brief Huly QB-1284: a session's count of the bytes it wrote grows with what its stream took. The bytes a refused send
 *        carried are taken off it; those of the send before its stream's refused FIN stay.
 */
TEST(QuicAdapterServer, WhatTheBackendRefusedIsNotCountedAsWritten) {
    for (const int form : {0, 1, 2}) {
        SCOPED_TRACE(form == 0 ? "a flush" : form == 1 ? "a finish, its bytes refused" : "a finish, its FIN refused");
        FakeQuicBackend                     *raw = nullptr;
        quic_adapter_tells_last_test::Teller server{make_fake(raw)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        ASSERT_NE(server.register_stream_session(5, 0), nullptr);
        const auto session = server.session_handle(5, 0);
        session->publish("data", std::size_t{4});
        EXPECT_TRUE(server.flush_stream_session(*session));
        ASSERT_EQ(session->bytes_written(), 4u);
        session->publish("more!", std::size_t{5});
        (form == 2 ? raw->throw_on_fin_send : raw->throw_on_data_send) = true;
        EXPECT_THROW(static_cast<void>(form == 0 ? server.flush_stream_session(*session) : server.finish_stream_session(*session)),
                     std::runtime_error);
        EXPECT_EQ(session->bytes_written(), form == 2 ? 9u : 4u);
        EXPECT_FALSE(session->is_connected());
        EXPECT_EQ(raw->reset_stream_calls, 1);
    }
}

// =============================================================================
// The mark of a refused stream goes with the stream's close (Huly QB-1284)
// =============================================================================

namespace quic_adapter_mark_test {
using event_of_data = qb::io::async::quic::event::stream_data;

/// What a creation hook does to the stream its session is made for.
enum class act {
    nothing,
    resets,
    resets_then_throws,
    throws,
    unregisters,
    closes_the_connection,
    closes_the_connection_then_throws,
    closes_the_server,
    clears_its_connection,
    clears_every_session,
    stops_then_throws,
    resets_another_then_throws
};
/// Where a stream's session is made: the application opens the stream, a facade of one's own feeds its first data outside
/// any dispatch, a drain of the endpoint's events dispatches them.
enum class door { opened, fed, dispatched };
constexpr std::uint64_t peer = 42;

/// A server of sessions of one type. It also feeds a stream itself, outside any dispatch, as a facade of one's own may.
template <typename Session>
class Server : public qb::io::async::quic::server<Server<Session>, Session> {
public:
    using qb::io::async::quic::server<Server<Session>, Session>::server;

    std::function<void(Session &)> hook;

    void
    on(Session &session) {
        if (hook)
            hook(session);
    }
    bool
    admit(event_of_data const &ev) {
        return this->__admit_stream_data__(*this, ev, this->server_role());
    }
};

/// A server and its one peer, over a backend that tells a stream's whole close at each reset of it, or once
/// (`told_once`): a second reset of the same stream then tells nothing.
template <typename Session>
struct Rig {
    FakeQuicBackend *raw = nullptr;
    Server<Session>  server{make_fake(raw)};
    bool const       told_once;

    explicit Rig(bool once)
        : told_once(once) {
        EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        tell_connected(server, *raw, {peer});
        raw->close_like_native = true; // close_connection() tells the connection's close
    }
    void
    reset(std::uint64_t stream_id) {
        server.reset_stream(peer, stream_id, 5);
        raw->reset_reports_close = !told_once;
    }
    /// The stream 0 of the peer through one door. Its session, when an open made one.
    Session *
    enter(door by) {
        if (by == door::opened)
            return server.open_bidirectional_stream_session(peer); // the fake opens stream 0
        if (by == door::fed)
            static_cast<void>(server.admit({peer, 0, std::string_view{"data"}, false}));
        else {
            quic_adapter_test::queue_stream_data(*raw, peer, 0, "data");
            server.poll();
        }
        return nullptr;
    }
    void
    run(act what, std::uint64_t stream_id) {
        if (what == act::resets || what == act::resets_then_throws)
            reset(stream_id);
        if (what == act::stops_then_throws)
            server.stop_stream(peer, stream_id, 5); // the close of one half
        if (what == act::resets_another_then_throws) {
            raw->reset_reports_close = true;
            server.reset_stream(peer, stream_id + 40, 5);
            raw->reset_reports_close = false;
        }
        if (what == act::closes_the_connection || what == act::closes_the_connection_then_throws) {
            server.close_connection(peer);
            raw->reset_reports_close = false; // nothing more is told of a connection that is gone, as natively
        }
        if (what == act::resets_then_throws || what == act::throws || what == act::stops_then_throws || what == act::resets_another_then_throws
            || what == act::closes_the_connection_then_throws)
            throw std::runtime_error("the creation hook");
        if (what == act::unregisters)
            server.unregisterSession(peer, stream_id);
        if (what == act::closes_the_server)
            server.close();
        if (what == act::clears_its_connection)
            server.clearSessions(peer);
        if (what == act::clears_every_session)
            server.clearSessions();
    }
};

/// Each act of a hook on the stream it runs for, through one door: refused but by the first, and no mark left.
template <typename Session>
void
no_mark_outlives_a_refused_stream(door by) {
    for (const bool told_once : {false, true}) {
        for (const auto what :
             {act::nothing, act::resets, act::resets_then_throws, act::throws, act::unregisters, act::closes_the_connection,
              act::closes_the_connection_then_throws, act::closes_the_server}) {
            SCOPED_TRACE("door " + std::to_string(static_cast<int>(by)) + ", act " + std::to_string(static_cast<int>(what))
                         + (told_once ? ", told once" : ", told at each reset"));
            Rig<Session> rig{told_once};
            rig.server.hook = [&rig, what](Session &session) {
                rig.run(what, session.id());
            };
            static_cast<void>(rig.enter(by));
            EXPECT_EQ(rig.server.session_count(), what == act::nothing ? 1u : 0u);
            EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 0)) << "the stream closed and its mark stayed";
        }
    }
}

/// A stream opened under another's creation hook, its own hook resetting one of the two: that one's session is
/// refused, the other's kept, and neither leaves a mark.
template <typename Session>
void
no_mark_outlives_a_stream_reset_under_two_hooks() {
    for (const bool told_once : {false, true}) {
        for (const std::uint64_t reset : {0u, 3u}) { // the outer stream, bidirectional; the inner one, unidirectional
            SCOPED_TRACE("stream " + std::to_string(reset) + (told_once ? ", told once" : ", told at each reset"));
            Rig<Session> rig{told_once};
            Session     *inner = nullptr;
            rig.server.hook    = [&](Session &session) {
                if (session.id() == 0)
                    inner = rig.server.open_unidirectional_stream_session(peer);
                else
                    rig.reset(reset);
            };
            auto *const outer = rig.server.open_bidirectional_stream_session(peer);
            EXPECT_EQ(outer == nullptr, reset == 0);
            EXPECT_EQ(inner == nullptr, reset == 3);
            EXPECT_EQ(rig.server.session_count(), 1u);
            EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 0)) << "the outer stream's mark stayed";
            EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 3)) << "the inner stream's mark stayed";
        }
    }
}

/// A refused stream whose close is still to come -- a backend that tells none at the reset -- is remembered as ended:
/// nothing more of it admits a session. The close of one half told under the hook, or of another stream, is not its close,
/// nor is its connection's sessions being cleared by the program.
template <typename Session>
void
a_refused_stream_still_open_is_marked() {
    for (const auto by : {door::opened, door::fed, door::dispatched}) {
        for (const auto what :
             {act::throws, act::unregisters, act::stops_then_throws, act::resets_another_then_throws, act::clears_its_connection,
              act::clears_every_session}) {
            SCOPED_TRACE("door " + std::to_string(static_cast<int>(by)) + ", act " + std::to_string(static_cast<int>(what)));
            Rig<Session> rig{false};
            rig.raw->reset_reports_close = false;
            rig.server.hook              = [&rig, what](Session &session) {
                rig.run(what, session.id());
            };
            static_cast<void>(rig.enter(by));
            EXPECT_EQ(rig.raw->reset_stream_id, 0u);
            // Under a dispatch the close of the peer's half is told once the data's handlers returned: nothing more comes.
            const bool none_to_come = what == act::stops_then_throws && by == door::dispatched;
            EXPECT_EQ(rig.server.__is_ended_stream__(peer, 0), !none_to_come);
        }
    }
}

/// A refusal the cap makes, no hook run, after one whose hook had reset its stream: the second stream is still open.
template <typename Session>
void
a_refusal_after_a_reset_one_is_marked() {
    Rig<Session> rig{true};
    ASSERT_NE(rig.server.open_bidirectional_stream_session(peer), nullptr); // stream 0, held
    rig.server.hook = [&rig](Session &session) {
        rig.reset(session.id());
    };
    EXPECT_EQ(rig.server.open_unidirectional_stream_session(peer), nullptr); // stream 3
    EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 3));
    rig.server.set_max_sessions(1);
    EXPECT_EQ(rig.server.open_unidirectional_stream_session(peer), nullptr);
    EXPECT_TRUE(rig.server.__is_ended_stream__(peer, 3)) << "the refusal took the answer of the one before it";
}

/// Two refusals, one under the other's hook, each of a stream its hook reset or left open: each stream is marked by its
/// own refusal alone, when its close is still to come.
template <typename Session>
void
two_nested_refusals_each_answer_for_their_stream() {
    for (const bool outer_resets : {false, true}) {
        for (const bool inner_resets : {false, true}) {
            SCOPED_TRACE(std::string{outer_resets ? "the outer one reset" : "the outer one open"}
                         + (inner_resets ? ", the inner one reset" : ", the inner one open"));
            Rig<Session> rig{true};
            const auto   ends = [&rig](std::uint64_t stream_id, bool resets) {
                rig.raw->reset_reports_close = resets; // the close of a reset stream, told there; the refusal's reset tells none
                if (resets)
                    rig.server.reset_stream(peer, stream_id, 5);
                rig.raw->reset_reports_close = false;
                throw std::runtime_error("the creation hook");
            };
            rig.server.hook = [&](Session &session) {
                if (session.id() == 0) {
                    EXPECT_EQ(rig.server.open_unidirectional_stream_session(peer), nullptr); // stream 3
                }
                ends(session.id(), session.id() == 0 ? outer_resets : inner_resets);
            };
            EXPECT_EQ(rig.server.open_bidirectional_stream_session(peer), nullptr); // stream 0
            EXPECT_EQ(rig.server.__is_ended_stream__(peer, 0), !outer_resets);
            EXPECT_EQ(rig.server.__is_ended_stream__(peer, 3), !inner_resets);
        }
    }
}

/// The connection of two streams, one opened under the other's creation hook, closed by the inner hook: neither leaves a
/// mark. A connection the endpoint was never told `connected`, another one's sessions cleared under its stream's hook, is
/// still there: that stream is marked.
template <typename Session>
void
a_mark_goes_by_its_own_connection() {
    {
        Rig<Session> rig{true};
        rig.server.hook = [&](Session &session) {
            if (session.id() == 0) {
                EXPECT_EQ(rig.server.open_unidirectional_stream_session(peer), nullptr); // stream 3
            } else
                rig.run(act::closes_the_connection, session.id());
        };
        EXPECT_EQ(rig.server.open_bidirectional_stream_session(peer), nullptr); // stream 0
        EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 0)) << "the outer stream's mark stayed past its connection";
        EXPECT_FALSE(rig.server.__is_ended_stream__(peer, 3)) << "the inner stream's mark stayed past its connection";
    }
    Rig<Session> rig{true};
    rig.raw->reset_reports_close = false;
    rig.server.hook              = [&](Session &) {
        rig.server.clearSessions(peer);
        throw std::runtime_error("the creation hook");
    };
    static_cast<void>(rig.server.admit({9, 0, std::string_view{"data"}, false}));
    EXPECT_TRUE(rig.server.__is_ended_stream__(9, 0)) << "a stream not closed yet was not remembered as ended";
}

/// A server whose stream 0 a session left with four bytes of its input unread: taken out of the registry, held here. The
/// next session registered for that stream gives them back, and outside a dispatch that credit drains the events the fake
/// then queues (`credit_step`). A reset tells no close but one the case asks for.
struct Owing : Rig<qb::io::test::DummyQuicStreamSession> {
    using session_type = qb::io::test::DummyQuicStreamSession;
    std::shared_ptr<session_type> held;
    std::vector<std::uint64_t>    hooks; ///< the streams a creation hook ran for since

    Owing()
        : Rig{true} {
        raw->reset_reports_close = false;
        static_cast<void>(server.admit({peer, 0, std::string_view{"data"}, false}));
        held = server.session_handle(peer, 0);
        server.unregisterSession(peer, 0);
        EXPECT_EQ(server.__taken_out_count__(), 1u);
        EXPECT_EQ(raw->extended_bytes, 0u) << "nothing is owed: the case proves nothing";
    }
    /// Opens stream 0 again, `hook` run for each session made, `queue` once inside the credit.
    session_type *
    open(std::function<void(session_type &)> hook, std::function<void()> queue) {
        server.hook = [this, hook = std::move(hook)](session_type &session) {
            hooks.push_back(session.id());
            hook(session);
        };
        raw->credit_step    = std::move(queue);
        auto *const session = server.open_bidirectional_stream_session(peer);
        EXPECT_GE(raw->extended_bytes, 4u) << "what the first session held was not given back";
        EXPECT_FALSE(raw->credit_step) << "no credit was made: the case proves nothing";
        return session;
    }
    void
    close_told(std::uint64_t stream_id) {
        raw->reset_reports_close = true;
        server.reset_stream(peer, stream_id, 5);
        raw->reset_reports_close = false;
    }
};
} // namespace quic_adapter_mark_test

/**
 * @test A stream the application opens leaves no mark once it closed, whatever its creation hook did
 * @brief Huly QB-1284: a refused stream is remembered as ended until its close. Its creation hook that had reset it, or
 *        closed its connection, had heard that close before the refusal marked it: with a backend that tells it once the
 *        mark stayed until the connection ended, and past the connection's own end it stayed for good.
 */
TEST(QuicAdapterServer, ARefusedStreamItsHookResetLeavesNoMarkWhenItWasOpened) {
    using quic_adapter_mark_test::door;
    quic_adapter_mark_test::no_mark_outlives_a_refused_stream<qb::io::test::DummyQuicStreamSession>(door::opened);
    quic_adapter_mark_test::no_mark_outlives_a_refused_stream<quic_adapter_test::OwnQuicStreamSession>(door::opened);
}

/**
 * @test A stream's first data leaves no mark once the stream closed, whatever its creation hook did
 * @brief Huly QB-1284: the refusal of a stream's data marked it as an open's did, after the only close it is told -- the
 *        stream's, or its connection's -- when the data is fed outside a dispatch. Under a dispatch both are told once
 *        the data's handlers returned, after the mark, and take it away.
 */
TEST(QuicAdapterServer, ARefusedStreamItsHookResetLeavesNoMarkWhenItWasFed) {
    using quic_adapter_mark_test::door;
    for (const auto by : {door::fed, door::dispatched}) {
        quic_adapter_mark_test::no_mark_outlives_a_refused_stream<qb::io::test::DummyQuicStreamSession>(by);
        quic_adapter_mark_test::no_mark_outlives_a_refused_stream<quic_adapter_test::OwnQuicStreamSession>(by);
    }
}

/// @test A stream opened under another's creation hook, and one of the two reset there, leave no mark (Huly QB-1284)
TEST(QuicAdapterServer, AStreamResetUnderTwoCreationHooksLeavesNoMark) {
    quic_adapter_mark_test::no_mark_outlives_a_stream_reset_under_two_hooks<qb::io::test::DummyQuicStreamSession>();
    quic_adapter_mark_test::no_mark_outlives_a_stream_reset_under_two_hooks<quic_adapter_test::OwnQuicStreamSession>();
}

/// @test A refused stream whose close is still to come is remembered as ended (Huly QB-1284)
TEST(QuicAdapterServer, ARefusedStreamWhoseCloseIsStillToComeIsMarked) {
    quic_adapter_mark_test::a_refused_stream_still_open_is_marked<qb::io::test::DummyQuicStreamSession>();
    quic_adapter_mark_test::a_refused_stream_still_open_is_marked<quic_adapter_test::OwnQuicStreamSession>();
    quic_adapter_mark_test::a_refusal_after_a_reset_one_is_marked<qb::io::test::DummyQuicStreamSession>();
    quic_adapter_mark_test::a_refusal_after_a_reset_one_is_marked<quic_adapter_test::OwnQuicStreamSession>();
}

/// @test Two streams refused, one under the other's creation hook, are each marked by their own refusal (Huly QB-1284)
TEST(QuicAdapterServer, TwoRefusalsOneUnderTheOthersHookEachAnswerForTheirStream) {
    quic_adapter_mark_test::two_nested_refusals_each_answer_for_their_stream<qb::io::test::DummyQuicStreamSession>();
    quic_adapter_mark_test::two_nested_refusals_each_answer_for_their_stream<quic_adapter_test::OwnQuicStreamSession>();
}

/// @test A connection closed or cleared under a creation hook answers for its own streams alone (Huly QB-1284)
TEST(QuicAdapterServer, AMarkGoesWithItsOwnConnectionsClose) {
    quic_adapter_mark_test::a_mark_goes_by_its_own_connection<qb::io::test::DummyQuicStreamSession>();
    quic_adapter_mark_test::a_mark_goes_by_its_own_connection<quic_adapter_test::OwnQuicStreamSession>();
}

/**
 * @test A stream refused with its close told leaves no mark when the registration's credit admits another stream
 * @brief Huly QB-1284: what a session taken out of the stream owed is given back before the open returns, and outside a
 *        dispatch that credit drains the endpoint's events. The refusal was marked after it, by what the last admission
 *        had answered: another stream's, whose hook had accepted it.
 */
TEST(QuicAdapterServer, ARefusedStreamItsHookResetLeavesNoMarkWhenItsCreditAdmitsAnotherStream) {
    quic_adapter_mark_test::Owing rig;
    auto *const                   session = rig.open(
        [&rig](qb::io::test::DummyQuicStreamSession &made) {
            if (made.id() == 0)
                rig.close_told(0);
        },
        [&rig] { quic_adapter_test::queue_stream_data(*rig.raw, quic_adapter_mark_test::peer, 4, "data"); });
    EXPECT_EQ(session, nullptr);
    EXPECT_EQ(rig.hooks, (std::vector<std::uint64_t>{0, 4}));
    EXPECT_FALSE(rig.server.__is_ended_stream__(quic_adapter_mark_test::peer, 0)) << "the stream closed and its mark stayed";
    EXPECT_EQ(rig.server.session_count(), 1u);
}

/**
 * @test A refused stream still open is marked before the registration's credit tells anything more of it
 * @brief Huly QB-1284: another stream refused under that credit, its close told, left the first one unmarked; and what
 *        the batch still held for the first one admitted a second session in the middle of it.
 */
TEST(QuicAdapterServer, ARefusedStreamStillOpenIsMarkedBeforeItsCreditTellsMoreOfIt) {
    quic_adapter_mark_test::Owing rig;
    auto *const                   session = rig.open(
        [&rig](qb::io::test::DummyQuicStreamSession &made) {
            if (made.id() == 0)
                rig.server.unregisterSession(quic_adapter_mark_test::peer, 0);
            else
                rig.close_told(made.id());
        },
        [&rig] {
            quic_adapter_test::queue_stream_data(*rig.raw, quic_adapter_mark_test::peer, 4, "data");
            quic_adapter_test::queue_stream_data(*rig.raw, quic_adapter_mark_test::peer, 0, "more");
        });
    EXPECT_EQ(session, nullptr);
    EXPECT_EQ(rig.hooks, (std::vector<std::uint64_t>{0, 4})) << "a second session was admitted in the middle of the stream";
    EXPECT_TRUE(rig.server.__is_ended_stream__(quic_adapter_mark_test::peer, 0)) << "a stream not closed yet was not remembered as ended";
    EXPECT_FALSE(rig.server.__is_ended_stream__(quic_adapter_mark_test::peer, 4));
    EXPECT_EQ(rig.server.session_count(), 0u);
}

/**
 * @test A stream opened whose session the registration's credit loses is marked and reset only while it is its own
 * @brief Huly QB-1284: the session was admitted, and the drain of the credit owed told its stream's whole close, or its
 *        connection's: the open marked and reset a stream already closed, and no close came to take that mark away. A
 *        session a handler took out there leaves its stream refused, as before; one another session replaced there leaves
 *        the stream that session's.
 */
TEST(QuicAdapterServer, AStreamOpenedWhoseSessionItsCreditLosesIsMarkedOnlyWhileItIsItsOwn) {
    namespace t = quic_adapter_mark_test;
    enum class loss { its_stream_closed, its_connection_closed, taken_out, replaced };
    for (const auto how : {loss::its_stream_closed, loss::its_connection_closed, loss::taken_out, loss::replaced}) {
        SCOPED_TRACE("loss " + std::to_string(static_cast<int>(how)));
        t::Owing    rig;
        auto *const session = rig.open(
            [&rig, how](qb::io::test::DummyQuicStreamSession &made) {
                if (made.id() != 4)
                    return;
                rig.server.unregisterSession(t::peer, 0);
                if (how == loss::replaced) {
                    EXPECT_NE(rig.server.register_stream_session(t::peer, 0), nullptr);
                }
            },
            [&rig, how] {
                if (how == loss::its_stream_closed)
                    quic_adapter_test::queue_stream_closed(*rig.raw, t::peer, 0, qb::io::quic::stream_close_reason::finished);
                else if (how == loss::its_connection_closed)
                    rig.raw->queued_events.push_back({qb::io::quic::backend_event::kind::connection_closed, t::peer, 0, 0, "gone", {}});
                else
                    quic_adapter_test::queue_stream_data(*rig.raw, t::peer, 4, "data"); // its hook does it
            });
        EXPECT_EQ(session, nullptr);
        EXPECT_EQ(rig.server.__is_ended_stream__(t::peer, 0), how == loss::taken_out);
        EXPECT_EQ(rig.raw->reset_stream_calls, how == loss::taken_out ? 1 : 0);
        EXPECT_EQ(rig.server.stream_session(t::peer, 0) != nullptr, how == loss::replaced);
    }
}

namespace quic_adapter_outlive_test {
/// What a session was told, kept outside it.
struct told {
    int disconnected = 0, messages = 0, timeouts = 0;
};
template <template <typename, typename> class Facade>
struct Host;

/// A session with an inactivity timer, that reads nothing of its facade.
template <template <typename, typename> class Facade>
class Session
    : public qb::io::async::quic::client<Session<Facade>, Host<Facade>>
    , public qb::io::use<Session<Facade>>::timeout {
public:
    using Protocol               = qb::protocol::text::command<Session>;
    told                 *counts = nullptr;
    std::function<void()> at_end; ///< its destructor's

    explicit Session(Host<Facade> &host)
        : qb::io::async::quic::client<Session<Facade>, Host<Facade>>(host) {}
    ~Session() {
        if (at_end)
            at_end();
    }
    void
    on(typename Protocol::message &&) {
        ++counts->messages;
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++counts->disconnected;
    }
    void
    on(qb::io::async::event::timer const &) {
        ++counts->timeouts;
    }
};
template <template <typename, typename> class Facade>
struct Host : public Facade<Host<Facade>, Session<Facade>> {
    using Facade<Host<Facade>, Session<Facade>>::Facade;
};

/// How a session its program owns leaves its facade before the facade is destroyed.
enum class left { held, unregistered, cleared, its_connection_cleared, closed_whole, closed_by_half, replaced, extracted_twice };
constexpr std::uint64_t peer = 42;

/// A facade over the fake backend, its peer connected.
template <template <typename, typename> class Facade>
struct Rig {
    FakeQuicBackend              *raw = nullptr;
    std::unique_ptr<Host<Facade>> host{std::make_unique<Host<Facade>>(make_fake(raw))};

    Rig() {
        if constexpr (std::is_same_v<Facade<Host<Facade>, Session<Facade>>, qb::io::async::quic::server<Host<Facade>, Session<Facade>>>)
            EXPECT_TRUE(host->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        else
            EXPECT_TRUE(host->connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        tell_connected(*host, *raw, {peer});
    }
    [[nodiscard]] std::shared_ptr<Session<Facade>>
    session(std::uint64_t stream_id, told &counts) {
        auto *const made = host->register_stream_session(peer, stream_id);
        EXPECT_NE(made, nullptr);
        made->counts = &counts;
        return host->session_handle(peer, stream_id);
    }
    void
    leave(left how) {
        switch (how) {
            case left::held:
                return;
            case left::unregistered:
                return host->unregisterSession(peer, 0);
            case left::cleared:
                return host->clearSessions();
            case left::its_connection_cleared:
                return host->clearSessions(peer);
            case left::closed_whole:
            case left::closed_by_half:
                quic_adapter_test::queue_stream_closed(*raw, peer, 0, qb::io::quic::stream_close_reason::reset, how == left::closed_by_half);
                host->poll();
                return;
            case left::replaced:
                host->unregisterSession(peer, 0);
                EXPECT_NE(host->register_stream_session(peer, 0), nullptr);
                return;
            case left::extracted_twice: // taken out, then its stream closed whole
                host->unregisterSession(peer, 0);
                return leave(left::closed_whole);
        }
    }
};

template <template <typename, typename> class Facade>
void
a_session_ends_without_a_word_past_its_facade() {
    for (const auto how :
         {left::held, left::unregistered, left::cleared, left::its_connection_cleared, left::closed_whole, left::closed_by_half, left::replaced,
          left::extracted_twice}) {
        SCOPED_TRACE("left " + std::to_string(static_cast<int>(how)));
        told        counts;
        Rig<Facade> rig;
        const auto  owned = rig.session(0, counts);
        rig.leave(how);
        EXPECT_EQ(rig.host->session_handle(peer, 0) == owned, how == left::held);
        EXPECT_TRUE(owned->is_connected());
        rig.host.reset();
        if (how == left::held) { // its facade's end was its own
            EXPECT_FALSE(owned->is_connected());
            owned->publish(std::string_view{"late\n"});
            EXPECT_EQ(owned->pendingWrite(), 0u);
        }
        owned->dispose();
        EXPECT_FALSE(owned->is_connected());
        EXPECT_EQ(counts.disconnected, 0) << "a session whose facade was destroyed told it had disconnected";
        EXPECT_EQ(counts.messages, 0);
    }
}

/// A timer of the loop that fires after another one would have.
struct Later : public qb::io::async::with_timeout<Later> {
    bool fired = false;
    explicit Later(qb::duration after)
        : with_timeout(after) {}
    void
    on(qb::io::async::event::timer const &) {
        fired = true;
    }
};

/// Whether a frame of that type may be made with `new`.
template <typename Frame, typename Registry>
concept made_with_new = requires(Registry &registry) { new Frame(registry, nullptr, 0, 0); };
using Registry        = qb::io::async::quic::io_handler<Host<qb::io::async::quic::server>, Session<qb::io::async::quic::server>>;
using Frame           = qb::io::async::quic::detail::disposal<Registry>;
static_assert(!std::is_copy_constructible_v<Frame> && !std::is_move_constructible_v<Frame> && !std::is_move_assignable_v<Frame>,
              "a disposal's frame is its call's");
static_assert(!made_with_new<Frame, Registry>, "a disposal's frame is a local of its call");
} // namespace quic_adapter_outlive_test

/**
 * @test A session its program owns past its facade's destruction ends without a word
 * @brief Huly QB-1284: its `dispose()` built a frame in the facade's endpoint, ran its handler and told the facade of its
 *        end: a read of a destroyed object -- for a session the facade still held, and for one it had let go before: taken
 *        out, its sessions cleared, its stream closed. A session held to the end is disposed of by its facade: not
 *        connected any more, it takes no output and dispatches nothing.
 */
TEST(QuicAdapterFacadeEnd, ASessionItsProgramOwnsPastItsFacadesEndEndsWithoutAWord) {
    quic_adapter_outlive_test::a_session_ends_without_a_word_past_its_facade<qb::io::async::quic::server>();
    quic_adapter_outlive_test::a_session_ends_without_a_word_past_its_facade<qb::io::async::quic::connector>();
}

/**
 * @test The inactivity timer of a session its program owns stops with its facade
 * @brief Huly QB-1284: the loop told `on(event::timer)` to a session whose facade was gone.
 */
TEST(QuicAdapterFacadeEnd, TheTimerOfASessionItsProgramOwnsStopsWithItsFacade) {
    namespace t = quic_adapter_outlive_test;
    using namespace std::chrono_literals;
    t::told                             counts;
    t::Rig<qb::io::async::quic::server> rig;
    const auto                          owned = rig.session(0, counts);
    owned->setTimeout(1ms);
    rig.host.reset();
    EXPECT_EQ(owned->getTimeout(), qb::duration::zero());
    t::Later later{20ms};
    while (!later.fired)
        qb::io::async::run(EVRUN_ONCE);
    EXPECT_EQ(counts.timeouts, 0);
}

/**
 * @test A session a destructor puts back while its facade is destroyed ends without a word too
 * @brief Huly QB-1284: a destructor at the facade's end finds none of the sessions the registry held; one its program had
 *        taken out, and owns, may be put in through `sessions()` there. It ends with the facade as those held to its end.
 */
TEST(QuicAdapterFacadeEnd, ASessionADestructorPutsBackWhileItsFacadeIsDestroyedEndsWithoutAWord) {
    namespace t = quic_adapter_outlive_test;
    t::told                             counts;
    t::Rig<qb::io::async::quic::server> rig;
    static_cast<void>(rig.session(0, counts));
    const auto owned = rig.session(4, counts), sibling = rig.session(8, counts);
    rig.host->unregisterSession(t::peer, 4);
    ASSERT_TRUE(owned->is_connected());
    auto *const host                         = rig.host.get();
    bool        found                        = true;
    host->stream_session(t::peer, 0)->at_end = [&owned, &found, host] {
        found = host->stream_session(t::peer, 8) != nullptr;
        host->sessions().emplace(qb::io::async::quic::stream_key{t::peer, 4}, owned);
    };
    rig.host.reset();
    EXPECT_FALSE(found) << "a destructor found a session of a registry that ends";
    for (auto const &session : {owned, sibling}) {
        EXPECT_FALSE(session->is_connected());
        session->dispose();
    }
    EXPECT_EQ(counts.disconnected, 0);
}

namespace quic_adapter_outlive_test {
struct SelfOwningHost;
/// A session whose objects give owners of themselves.
class SelfOwning
    : public qb::io::async::quic::client<SelfOwning, SelfOwningHost>
    , public std::enable_shared_from_this<SelfOwning> {
public:
    int disconnected = 0;
    using qb::io::async::quic::client<SelfOwning, SelfOwningHost>::client;
    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected;
    }
};
struct SelfOwningHost : public qb::io::async::quic::server<SelfOwningHost, SelfOwning> {
    using qb::io::async::quic::server<SelfOwningHost, SelfOwning>::server;
};
} // namespace quic_adapter_outlive_test

/**
 * @test A session that gave its program an owner of itself ends with its facade as one the facade handed out
 * @brief Huly QB-1284: the registry gives no owner here, and is not asked for its table.
 */
TEST(QuicAdapterFacadeEnd, ASessionThatGaveAnOwnerOfItselfEndsWithItsFacade) {
    namespace t           = quic_adapter_outlive_test;
    FakeQuicBackend *raw  = nullptr;
    auto             host = std::make_unique<t::SelfOwningHost>(make_fake(raw));
    ASSERT_NE(host->register_stream_session(t::peer, 0), nullptr);
    ASSERT_NE(host->register_stream_session(t::peer, 4), nullptr);
    const auto kept   = host->stream_session(t::peer, 0)->shared_from_this();
    const auto let_go = host->stream_session(t::peer, 4)->shared_from_this();
    host->clearSessions();
    ASSERT_NE(host->register_stream_session(t::peer, 8), nullptr);
    const auto last = host->stream_session(t::peer, 8)->shared_from_this();
    host.reset();
    EXPECT_FALSE(last->is_connected());
    for (auto const &session : {kept, let_go, last}) {
        session->dispose();
        EXPECT_FALSE(session->is_connected());
        EXPECT_EQ(session->disconnected, 0);
    }
}

/**
 * @test A session let go while its facade lives still tells its own end
 * @brief Huly QB-1284: the notice such a session keeps of its facade changes nothing while the facade is there.
 */
TEST(QuicAdapterFacadeEnd, ASessionItsProgramOwnsTellsItsEndWhileItsFacadeLives) {
    namespace t = quic_adapter_outlive_test;
    for (const auto how :
         {t::left::held, t::left::unregistered, t::left::cleared, t::left::its_connection_cleared, t::left::closed_whole,
          t::left::closed_by_half, t::left::replaced, t::left::extracted_twice}) {
        SCOPED_TRACE("left " + std::to_string(static_cast<int>(how)));
        t::told                             counts;
        t::Rig<qb::io::async::quic::server> rig;
        const auto                          owned = rig.session(0, counts);
        rig.leave(how);
        owned->dispose();
        EXPECT_EQ(counts.disconnected, 1);
        EXPECT_EQ(rig.host->session_count(), how == t::left::replaced ? 1u : 0u);
    }
}
