/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/quic/quic-handshake.cpp
 * @brief Native QUIC backend validation + real loopback handshakes — the qb-io QUIC system suite.
 *
 * The genuinely system-tier half harvested out of `system/test-quic.cpp`: every case here needs the real
 * libngtcp2 backend (`make_native_backend()`, behind `QB_HAS_QUIC`), and most open a real UDP loopback
 * socket and complete a real TLS handshake with the shipped local certificate. The mock-driven
 * delegation/dispatch tests are gone — they are pure unit and live in `unit/quic/quic-adapter.cpp`.
 *
 * Two policies are applied throughout:
 *   - CERT ABSENCE IS A HARD FAILURE in a QUIC build, not a silent skip. The harness ships
 *     `resources/ssl/cert.pem` + `key.pem`; if they are missing the build/packaging is broken and these
 *     tests must say so (`ASSERT_TRUE(require_ssl_files())`), never report green while testing nothing.
 *     Whether QUIC itself is compiled in is still a legitimate capability gate (`QB_HAS_QUIC`).
 *   - DE-FLAKE the loopback handshakes: the fixed `seconds(3)` + 1 ms busy-sleep loops are replaced by the
 *     shared deadline-bounded `qb::io::test::pump_until` (drives the framework's own `run_for`), which
 *     fails LOUDLY on timeout instead of asserting in a hand-rolled wall-clock loop. Ephemeral ports
 *     everywhere (`quic://127.0.0.1:0`), no fixed ports.
 *
 * Coverage:
 *   - availability / native gating;
 *   - native backend input validation (ALPN, server TLS files) and the pre-connection no-op stability +
 *     send-queue / datagram cap enforcement (typed disconnect_reason + human-text substring);
 *   - the two-backend in-process handshake that hand-delivers packets and drives a child connection;
 *   - real loopback handshakes: client→server stream + datagram, ALPN mismatch never connects, one server
 *     demuxing two clients by connection id;
 *   - ADDED: a SERVER-INITIATED stream over the live loopback
 *     (server opens a stream session and pushes to the client), and a GRACEFUL-CLOSE handshake that
 *     asserts the client observes the server's application close end-to-end (typed disconnect_reason).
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

#include <algorithm>
#include <atomic>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <numeric>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>
#include <qb/system/container/unordered_map.h>

#ifdef QB_HAS_QUIC
#include <ngtcp2/ngtcp2.h>
#include <ngtcp2/ngtcp2_crypto.h>
#include <ngtcp2/ngtcp2_crypto_ossl.h>
#include <openssl/ssl.h>
#endif
#if !defined(_WIN32)
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include "../../shared/coroutine_test_support.h"
#include "../../shared/quic_test_doubles.h"
#include "../../shared/ssl_fixtures.h"
#ifdef QB_HAS_QUIC
#include "../../shared/tls_pump.h"
#endif

using qb::io::test::CallbackQuicClient;
using qb::io::test::CallbackQuicServer;
using qb::io::test::pump_until;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

// =============================================================================
// AVAILABILITY / NATIVE GATING (always compiled — asserts the build's QUIC state)
// =============================================================================

/**
 * @test The library reports its QUIC availability consistently with the build flag
 * @brief Under QB_HAS_QUIC: available(), backend name "libngtcp2", non-empty version, crypto
 *        initialised, native_backend_ready(). Otherwise: the negative path with a non-empty reason.
 */
TEST(QuicHandshakeAvailability, ReportsBuildQuicState) {
#ifdef QB_HAS_QUIC
    EXPECT_TRUE(qb::io::quic::available());
    const auto backend = qb::io::quic::native_backend_info();
    EXPECT_EQ(backend.name, "libngtcp2");
    EXPECT_FALSE(backend.version.empty());
    EXPECT_TRUE(backend.crypto_initialized);
    EXPECT_TRUE(qb::io::quic::native_backend_ready());
#else
    EXPECT_FALSE(qb::io::quic::available());
    EXPECT_FALSE(qb::io::quic::unavailable_reason().empty());
    EXPECT_FALSE(qb::io::quic::native_backend_ready());
#endif
}

/**
 * @test A backend-less endpoint connect() behaves per build
 * @brief With QUIC, a default endpoint lazily creates the native backend and moves to connecting; without
 *        QUIC, connect() throws and the endpoint stays idle.
 */
TEST(QuicHandshakeAvailability, EndpointUsesNativeBackendWhenAvailable) {
    qb::io::async::quic::endpoint endpoint;

#ifdef QB_HAS_QUIC
    ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
    EXPECT_TRUE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), qb::io::async::quic::endpoint::state::connecting);
    ASSERT_NE(endpoint.backend(), nullptr);
#else
    EXPECT_THROW({ [[maybe_unused]] auto &&discarded_ = endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}); }, std::runtime_error);
    EXPECT_FALSE(endpoint.is_open());
    EXPECT_EQ(endpoint.current_state(), qb::io::async::quic::endpoint::state::idle);
#endif
}

#ifdef QB_HAS_QUIC

using qb::io::test::deliver_quic_packets;
using qb::io::test::quic_payload;

/// Ends a wait that has failed: only a hang reaches it. A loaded host stops a thread for seconds, and a wait that is met costs none of it.
constexpr std::chrono::seconds kHang{30};

namespace quic_handshake_pending_writer_test {

// A direct driver drains when ready, then captures the fresh SDK expiry.
// Receive counters are immediate; encoded TX counters belong to the writer phase.
struct DrainObservation {
    qb::io::quic::stats                   before;
    qb::io::quic::stats                   after;
    std::chrono::steady_clock::time_point expiry_before;
    std::chrono::steady_clock::time_point expiry_after;
    bool                                  drained        = false;
    bool                                  writable_after = false;
};

DrainObservation
deliver_ready_quic_packets(qb::io::quic::backend &from, qb::io::quic::backend &to) {
    // Readiness takes precedence over the existing SDK timer. A deadline sampled
    // before a writer is an observation only; it is never armed for a ready source.
    if (!from.wants_write()) {
        const auto expiry = from.next_timeout();
        const auto now    = std::chrono::steady_clock::now();
        if (expiry <= now)
            from.on_timeout(now);
    }
    DrainObservation observation;
    observation.before        = from.current_stats();
    observation.expiry_before = from.next_timeout();
    observation.drained       = from.wants_write();
    if (observation.drained)
        qb::io::test::deliver_quic_packets(from, to);
    observation.after          = from.current_stats();
    observation.expiry_after   = from.next_timeout();
    observation.writable_after = from.wants_write();
    EXPECT_EQ(observation.after.packets_received, observation.before.packets_received);
    EXPECT_EQ(observation.after.bytes_received, observation.before.bytes_received);
    EXPECT_GE(observation.after.packets_sent, observation.before.packets_sent);
    EXPECT_GE(observation.after.bytes_sent, observation.before.bytes_sent);
    return observation;
}

// A library that measured a long round trip -- a handshake a loaded host stalled reads as one -- spaces its packets: once one
// left, the next waits for its pacing instant, a fraction of that round trip later, and until then only acknowledgements leave
// (ngtcp2_conn_get_expiry2() gives the instant with the other deadlines). A case that hands packets over a fixed number of times
// can be through before it. These wait for what the case needs, each sender's timer served at its deadline, as an
// endpoint does; kHang ends a wait that has failed.

/// What `from` has to send handed to `to`, nothing the other way, until `done`.
template <typename Done>
bool
deliver_until(qb::io::quic::backend &from, qb::io::quic::backend &to, Done const &done) {
    const auto give_up = std::chrono::steady_clock::now() + kHang;
    for (;;) {
        qb::io::test::deliver_quic_packets(from, to);
        if (done())
            return true;
        if (std::chrono::steady_clock::now() >= give_up)
            return false;
        std::this_thread::sleep_until(std::min(from.next_timeout(), give_up));
        from.on_timeout(std::chrono::steady_clock::now());
    }
}

/// All that `from` has to send handed to `to`, what its pacing holds included, nothing of `to` drained: until its next deadline
/// is more than a round trip away -- a loss timer's --, which a pacing instant never is.
bool
deliver_all(qb::io::quic::backend &from, qb::io::quic::backend &to) {
    return deliver_until(from, to, [&] {
        const std::chrono::microseconds round_trip{from.current_stats().smoothed_rtt_us};
        return !from.wants_write() && from.next_timeout() > std::chrono::steady_clock::now() + round_trip;
    });
}

/// Both ways, until `done`.
template <typename Done>
bool
exchange_until(qb::io::quic::backend &a, qb::io::quic::backend &b, Done const &done) {
    const auto give_up = std::chrono::steady_clock::now() + kHang;
    while (!done()) {
        if (std::chrono::steady_clock::now() >= give_up)
            return false;
        for (auto *const side : {&a, &b})
            if (const auto now = std::chrono::steady_clock::now(); side->next_timeout() <= now)
                side->on_timeout(now);
        qb::io::test::deliver_quic_packets(a, b);
        qb::io::test::deliver_quic_packets(b, a);
    }
    return true;
}

} // namespace quic_handshake_pending_writer_test

using quic_handshake_pending_writer_test::deliver_all;
using quic_handshake_pending_writer_test::deliver_ready_quic_packets;
using quic_handshake_pending_writer_test::deliver_until;
using quic_handshake_pending_writer_test::exchange_until;

// =============================================================================
// NATIVE BACKEND INPUT VALIDATION
// =============================================================================

/**
 * @test The native backend rejects invalid ALPN before opening native resources
 * @brief Empty, blank, and oversize ALPN entries each throw std::invalid_argument from start_client.
 */
TEST(QuicHandshakeNativeBackend, RejectsInvalidAlpnBeforeOpeningNativeResources) {
    auto                     backend = qb::io::quic::make_native_backend();
    qb::io::quic::tls_config tls;
    tls.verify_peer = false;
    const qb::io::endpoint local{"127.0.0.1", 0};
    const qb::io::endpoint remote{"127.0.0.1", 4433};

    EXPECT_THROW(backend->start_client(local, remote, {}, tls), std::invalid_argument);
    EXPECT_THROW(backend->start_client(local, remote, {""}, tls), std::invalid_argument);
    EXPECT_THROW(backend->start_client(local, remote, {std::string(256, 'x')}, tls), std::invalid_argument);
}

/**
 * @test The native backend has no close to tell before a start
 * @brief Huly QB-1389: its `close()` reports nothing on one that nobody started, or that refused its start; started
 *        afterwards as a fresh one, its close is told once.
 */
TEST(QuicHandshakeNativeBackend, ClosedBeforeAnyStartItTellsNothing) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    using kind = qb::io::quic::backend_event::kind;
    const qb::io::endpoint   local{"127.0.0.1", 0};
    const qb::io::endpoint   remote{"127.0.0.1", 4433};
    qb::io::quic::tls_config tls;
    tls.verify_peer = false;
    for (const bool server : {false, true})
        for (const bool refused : {false, true}) {
            SCOPED_TRACE(std::string{server ? "a server" : "a client"} + (refused ? " whose start was refused" : " nobody started"));
            auto       backend = qb::io::quic::make_native_backend();
            const auto start   = [&](qb::io::quic::tls_config const &with, std::vector<std::string> const &alpn) {
                server ? backend->start_server(local, alpn, with) : backend->start_client(local, remote, alpn, with);
            };
            if (refused) {
                EXPECT_THROW(start(tls, {}), std::invalid_argument);
            }
            backend->close(7, "bye");
            EXPECT_TRUE(backend->drain_events().empty()) << "the close of a connection that never was";
            EXPECT_FALSE(backend->wants_write());

            auto whole             = tls;
            whole.certificate_file = ssl_resource_path("cert.pem");
            whole.private_key_file = ssl_resource_path("key.pem");
            start(whole, {"h3"});
            backend->close(7, "bye");
            const auto events = backend->drain_events();
            EXPECT_EQ(std::count_if(events.begin(), events.end(), [](auto const &event) { return event.type == kind::connection_closed; }), 1);
        }
}

/**
 * @test The native backend tells whether a start returned on it, whoever made it
 * @brief Huly QB-1389: what an endpoint asks a backend the program gave it. A refused start does not count, a close since
 *        does not take it back.
 */
TEST(QuicHandshakeNativeBackend, TellsWhetherAStartReturnedOnIt) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    const qb::io::endpoint   local{"127.0.0.1", 0};
    const qb::io::endpoint   remote{"127.0.0.1", 4433};
    qb::io::quic::tls_config tls;
    tls.verify_peer = false;
    auto client     = qb::io::quic::make_native_backend();
    EXPECT_EQ(client->started(), std::optional<bool>{false});
    EXPECT_THROW(client->start_client(local, remote, {}, tls), std::invalid_argument);
    EXPECT_EQ(client->started(), std::optional<bool>{false});
    client->start_client(local, remote, {"h3"}, tls);
    EXPECT_EQ(client->started(), std::optional<bool>{true});
    client->close(0, "");
    EXPECT_EQ(client->started(), std::optional<bool>{true});

    auto server = qb::io::quic::make_native_backend();
    EXPECT_THROW(server->start_server(local, {"h3"}, tls), std::invalid_argument);
    EXPECT_EQ(server->started(), std::optional<bool>{false});
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(local, {"h3"}, tls);
    EXPECT_EQ(server->started(), std::optional<bool>{true});
}

/**
 * @test The native backend validates server TLS configuration
 * @brief Missing cert/key fields throw invalid_argument; present-but-unreadable paths throw runtime_error.
 */
TEST(QuicHandshakeNativeBackend, ValidatesServerTlsConfiguration) {
    auto                   backend = qb::io::quic::make_native_backend();
    const qb::io::endpoint local{"127.0.0.1", 0};

    qb::io::quic::tls_config missing_files;
    EXPECT_THROW(backend->start_server(local, {"h3"}, missing_files), std::invalid_argument);

    qb::io::quic::tls_config unreadable_files;
    unreadable_files.certificate_file = ssl_resource_path("missing-cert.pem");
    unreadable_files.private_key_file = ssl_resource_path("missing-key.pem");
    EXPECT_THROW(backend->start_server(local, {"h3"}, unreadable_files), std::runtime_error);
}

/**
 * @test Pre-connection operations are stable and report failures
 * @brief Before any connection, the query methods are inert no-ops, open_stream throws, the synthetic
 *        reset/stop events carry the right stream ids/reasons, and close_connection emits an
 *        application_close with the supplied error code.
 */
TEST(QuicHandshakeNativeBackend, PreConnectionOperationsAreStableAndReportFailures) {
    auto                   backend = qb::io::quic::make_native_backend();
    const qb::io::endpoint local{"127.0.0.1", 0};
    const qb::io::endpoint remote{"127.0.0.1", 4433};
    auto                   payload = quic_payload();

    EXPECT_FALSE(backend->wants_write());
    EXPECT_EQ(backend->next_timeout(), std::chrono::steady_clock::time_point::max());
    EXPECT_TRUE(backend->drain_packets().empty());
    EXPECT_TRUE(backend->drain_events().empty());
    EXPECT_EQ(backend->current_stats().active_connections, 0u);
    EXPECT_THROW(
        { [[maybe_unused]] auto &&discarded_ = backend->open_stream(qb::io::quic::stream_direction::bidirectional); }, std::runtime_error);

    qb::io::quic::packet_view datagram{remote, local, std::span<const std::byte>{payload.data(), payload.size()}};
    backend->on_udp_datagram(datagram);
    backend->on_timeout(std::chrono::steady_clock::now());
    backend->extend_stream_credit(0, 4, 0);
    backend->extend_stream_credit(0, 4, 64);

    backend->reset_stream(0, 7, 11);
    backend->stop_stream(0, 8, 12);
    auto events = backend->drain_events();
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].type, qb::io::quic::backend_event::kind::stream_closed);
    EXPECT_EQ(events[0].stream_id, 7u);
    EXPECT_EQ(events[0].stream_reason, qb::io::quic::stream_close_reason::reset);
    EXPECT_EQ(events[1].type, qb::io::quic::backend_event::kind::stream_closed);
    EXPECT_EQ(events[1].stream_id, 8u);
    EXPECT_EQ(events[1].stream_reason, qb::io::quic::stream_close_reason::stop_sending);

    backend->close_connection(0, 99, "closed before connect"); // a client's own connection: id 0 (any other names none)
    events = backend->drain_events();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events.front().type, qb::io::quic::backend_event::kind::connection_closed);
    EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a CONNECTION_CLOSE: none was exchanged (QB-1284)";
    EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::application_close);
}

/**
 * @test A client's handshake timeout is counted from its start, not from the making of its backend
 * @brief The backend is made, more than the timeout passes, then the client is started and its timer served once: it is not told closed.
 *        A turn the host held for the timeout or more is played again.
 */
TEST(QuicHandshakeNativeBackend, AClientsHandshakeTimeoutIsCountedFromItsStart) {
    using clock = std::chrono::steady_clock;
    constexpr std::chrono::milliseconds timeout{200};
    bool                                judged = false;
    for (const auto give_up = clock::now() + std::chrono::seconds(30); !judged && clock::now() < give_up;) {
        auto                   client = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.handshake_timeout = timeout;
        client->configure(settings);
        std::this_thread::sleep_for(timeout + std::chrono::milliseconds(50));
        qb::io::quic::tls_config tls;
        tls.server_name    = "localhost";
        tls.verify_peer    = false;
        const auto started = clock::now();
        client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, tls);
        client->on_timeout(clock::now());
        const auto closes = std::ranges::count_if(
            client->drain_events(), [](auto const &event) { return event.type == qb::io::quic::backend_event::kind::connection_closed; });
        if (clock::now() - started >= timeout)
            continue;
        judged = true;
        EXPECT_EQ(closes, 0) << "the time before the start was counted";
    }
    EXPECT_TRUE(judged) << "the host held every turn";
}

/**
 * @test A client's timer served with a time sampled before its start closes nothing
 * @brief on_timeout() takes its caller's time. One row gives a time between the making of the backend and the start, one a time before both:
 *        the client is told no close and its first flight leaves. The library asserts that no time given to it goes back.
 */
TEST(QuicHandshakeNativeBackend, AClientsTimerServedWithATimeBeforeItsStartClosesNothing) {
    using clock = std::chrono::steady_clock;
    for (const auto earlier : {std::chrono::milliseconds(1), std::chrono::milliseconds(1000)}) {
        SCOPED_TRACE(std::to_string(earlier.count()) + " ms before the start");
        auto client = qb::io::quic::make_native_backend();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        qb::io::quic::tls_config tls;
        tls.server_name    = "localhost";
        tls.verify_peer    = false;
        const auto sampled = clock::now() - earlier;
        client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, tls);
        client->on_timeout(sampled);
        for (auto const &event : client->drain_events())
            EXPECT_NE(event.type, qb::io::quic::backend_event::kind::connection_closed) << event.text;
        EXPECT_FALSE(client->drain_packets().empty());
    }
}

/**
 * @test Pre-connection send queue and datagram caps are enforced with typed reasons
 * @brief Exhausts each cap (stream byte queue, stream frame queue, datagrams-disabled, configured-max
 *        datagram size, datagram frame queue, datagram byte queue) and asserts both the typed
 *        disconnect_reason AND a substring of the human-readable text.
 */
TEST(QuicHandshakeNativeBackend, EnforcesPreConnectionSendQueueLimits) {
    auto payload = quic_payload();

    {
        auto                   backend = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.max_pending_stream_frames = 0;
        settings.max_pending_stream_bytes  = 3;
        backend->configure(settings);
        backend->send_stream_data(0, 1, std::span<const std::byte>{payload}, false);

        auto events = backend->drain_events();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
        EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a close: no code was exchanged (Huly QB-1284)";
        EXPECT_EQ(events.front().code_space, qb::io::quic::close_code_space::none) << "no code exchanged: in no space";
        EXPECT_NE(events.front().text.find("byte queue"), std::string::npos);
    }

    {
        auto                   backend = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.max_pending_stream_frames = 0;
        settings.max_pending_stream_bytes  = 64;
        backend->configure(settings);
        backend->send_stream_data(0, 1, std::span<const std::byte>{payload}, false);
        EXPECT_TRUE(backend->drain_events().empty()) << "the first frame fits the queue";
        EXPECT_FALSE(backend->wants_write()) << "queued data with no connection to carry it is not a due writer attempt";

        settings.max_pending_stream_frames = 1;
        backend->configure(settings);
        backend->send_stream_data(0, 1, std::span<const std::byte>{payload}, false);

        auto events = backend->drain_events();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
        EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a close: no code was exchanged (Huly QB-1284)";
        EXPECT_EQ(events.front().code_space, qb::io::quic::close_code_space::none) << "no code exchanged: in no space";
        EXPECT_NE(events.front().text.find("frame queue"), std::string::npos);
    }

    {
        auto backend = qb::io::quic::make_native_backend();
        backend->send_datagram(0, {});
        EXPECT_TRUE(backend->drain_events().empty());

        backend->send_datagram(0, std::span<const std::byte>{payload});
        auto events = backend->drain_events();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::protocol_error);
        EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a close: no code was exchanged (Huly QB-1284)";
        EXPECT_EQ(events.front().code_space, qb::io::quic::close_code_space::none) << "no code exchanged: in no space";
    }

    {
        auto                   backend = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.enable_datagrams        = true;
        settings.max_datagram_frame_size = 3;
        backend->configure(settings);
        backend->send_datagram(0, std::span<const std::byte>{payload});

        auto events = backend->drain_events();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
        EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a close: no code was exchanged (Huly QB-1284)";
        EXPECT_EQ(events.front().code_space, qb::io::quic::close_code_space::none) << "no code exchanged: in no space";
        EXPECT_NE(events.front().text.find("configured maximum"), std::string::npos);
    }

    {
        auto                   backend = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.enable_datagrams            = true;
        settings.max_datagram_frame_size     = 64;
        settings.max_pending_datagram_frames = 1;
        backend->configure(settings);
        backend->send_datagram(0, std::span<const std::byte>{payload});
        backend->send_datagram(0, std::span<const std::byte>{payload});

        auto events = backend->drain_events();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
        EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a close: no code was exchanged (Huly QB-1284)";
        EXPECT_EQ(events.front().code_space, qb::io::quic::close_code_space::none) << "no code exchanged: in no space";
        EXPECT_NE(events.front().text.find("frame queue"), std::string::npos);
    }

    {
        auto                   backend = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.enable_datagrams            = true;
        settings.max_datagram_frame_size     = 64;
        settings.max_pending_datagram_frames = 0;
        settings.max_pending_datagram_bytes  = 3;
        backend->configure(settings);
        backend->send_datagram(0, std::span<const std::byte>{payload});

        auto events = backend->drain_events();
        ASSERT_EQ(events.size(), 1u);
        EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
        EXPECT_EQ(events.front().error_code, 0u) << "no connection wrote a close: no code was exchanged (Huly QB-1284)";
        EXPECT_EQ(events.front().code_space, qb::io::quic::close_code_space::none) << "no code exchanged: in no space";
        EXPECT_NE(events.front().text.find("byte queue"), std::string::npos);
    }
}

/**
 * @test A started server stays open across no-connection traffic and a final close emits application_close
 * @brief Drives empty/malformed datagrams, timeouts, and child-connection operations against an
 *        unknown connection id (all inert), then closes and asserts the application_close event.
 *        Requires the shipped certs (loud fail).
 */
TEST(QuicHandshakeNativeBackend, ServerParentNoConnectionPathsRemainOpen) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    auto                     backend = qb::io::quic::make_native_backend();
    const qb::io::endpoint   local{"127.0.0.1", 0};
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    backend->start_server(local, {"h3"}, tls);

    auto                      payload = quic_payload();
    qb::io::quic::packet_view empty_datagram{local, local, std::span<const std::byte>{}};
    qb::io::quic::packet_view malformed_datagram{local, local, std::span<const std::byte>{payload.data(), payload.size()}};

    backend->on_udp_datagram(empty_datagram);
    backend->on_udp_datagram(malformed_datagram);
    backend->on_timeout(std::chrono::steady_clock::now());
    EXPECT_EQ(backend->next_timeout(), std::chrono::steady_clock::time_point::max());
    EXPECT_FALSE(backend->wants_write());
    EXPECT_TRUE(backend->drain_packets().empty());
    EXPECT_TRUE(backend->drain_events().empty());
    EXPECT_EQ(backend->current_stats().active_connections, 0u);

    backend->send_stream_data(99, 1, std::span<const std::byte>{payload}, false);
    backend->send_datagram(99, std::span<const std::byte>{payload});
    backend->extend_stream_credit(99, 1, 8);
    backend->reset_stream(99, 1, 2);
    backend->stop_stream(99, 1, 3);
    backend->close_connection(99, 4, "missing");
    EXPECT_TRUE(backend->drain_events().empty());
    EXPECT_THROW(
        { [[maybe_unused]] auto &&discarded_ = backend->open_stream(99, qb::io::quic::stream_direction::bidirectional); }, std::runtime_error);

    backend->close(5, "server closed");
    auto events = backend->drain_events();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events.front().connection_reason, qb::io::quic::disconnect_reason::application_close);
    EXPECT_EQ(events.front().error_code, 5u);
}

// =============================================================================
// TWO-BACKEND IN-PROCESS HANDSHAKE (no event loop; hand-delivered packets)
// =============================================================================

/**
 * @test Two native backends complete a handshake and route child-connection operations
 * @brief A server and client backend driven against each other by hand-delivering drained packets;
 *        within a bounded deadline both reach `connected`, then the server opens streams on the child
 *        connection, sends data/datagram/reset/stop/credit, and a close_connection emits the typed
 *        application_close carrying the child connection id and error code.
 */
TEST(QuicHandshakeNativeBackend, DirectBackendsRouteServerChildOperations) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::quic::settings settings;
    settings.enable_datagrams        = true;
    settings.max_datagram_frame_size = 1200;

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    EXPECT_FALSE(server->smoothed_rtt(0).has_value());
    EXPECT_FALSE(client->smoothed_rtt(0).has_value());
    EXPECT_FALSE(server->peer_endpoint(0).has_value());
    EXPECT_FALSE(client->peer_endpoint(0).has_value());
    EXPECT_FALSE(server->set_accepting_connections(false));
    server->configure(settings);
    client->configure(settings);

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    const auto    deadline             = std::chrono::steady_clock::now() + kHang;
    while ((!client_connected || server_connection_id == 0) && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(*client, *server);
        deliver_ready_quic_packets(*server, *client);

        for (auto const &event : client->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                client_connected = true;
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                server_connection_id = event.connection_id;
    }

    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);
    EXPECT_EQ(server->current_stats().active_connections, 1u);

    ASSERT_TRUE(server->smoothed_rtt(server_connection_id).has_value());
    ASSERT_TRUE(client->smoothed_rtt(0).has_value());
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::microseconds>(*server->smoothed_rtt(server_connection_id)).count(),
              server->current_stats().smoothed_rtt_us);
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::microseconds>(*client->smoothed_rtt(0)).count(), client->current_stats().smoothed_rtt_us);
    // Id 0 names the sole connection the server holds, for a reader as for an open (Huly QB-1284).
    EXPECT_EQ(server->smoothed_rtt(0), server->smoothed_rtt(server_connection_id));
    EXPECT_FALSE(server->smoothed_rtt(server_connection_id + 1).has_value());
    EXPECT_FALSE(client->smoothed_rtt(1).has_value());
    // Each side tells the other's address (Huly QB-1379).
    ASSERT_TRUE(server->peer_endpoint(server_connection_id).has_value());
    ASSERT_TRUE(server->peer_endpoint(0).has_value());
    ASSERT_TRUE(client->peer_endpoint(0).has_value());
    EXPECT_EQ(server->peer_endpoint(server_connection_id)->to_string(), client_endpoint.to_string());
    EXPECT_EQ(server->peer_endpoint(0)->to_string(), client_endpoint.to_string()) << "id 0 names the sole connection";
    EXPECT_EQ(client->peer_endpoint(0)->to_string(), server_endpoint.to_string());
    EXPECT_FALSE(server->peer_endpoint(server_connection_id + 1).has_value());
    EXPECT_FALSE(client->peer_endpoint(1).has_value());
    EXPECT_FALSE(client->set_accepting_connections(false));
    ASSERT_TRUE(server->set_accepting_connections(false)); // the established child below remains routable

    auto explicit_stream = server->open_stream(server_connection_id, qb::io::quic::stream_direction::bidirectional);
    auto implicit_stream = server->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    EXPECT_NE(explicit_stream, implicit_stream);

    auto payload = quic_payload();
    server->send_stream_data(server_connection_id, explicit_stream, std::span<const std::byte>{payload}, false);
    server->send_datagram(server_connection_id, std::span<const std::byte>{payload});
    server->reset_stream(server_connection_id, explicit_stream, 17);
    server->stop_stream(server_connection_id, implicit_stream, 18);
    server->extend_stream_credit(server_connection_id, explicit_stream, 32);

    server->close_connection(server_connection_id, 19, "server child closed");
    EXPECT_FALSE(server->smoothed_rtt(server_connection_id).has_value());
    auto events = server->drain_events();
    auto closed = std::find_if(events.begin(), events.end(),
                               [](auto const &event) { return event.type == qb::io::quic::backend_event::kind::connection_closed; });
    ASSERT_NE(closed, events.end());
    EXPECT_FALSE(server->peer_endpoint(server_connection_id).has_value()) << "a connection whose close was told";
    EXPECT_EQ(closed->connection_id, server_connection_id);
    EXPECT_EQ(closed->error_code, 19u);
    EXPECT_EQ(closed->connection_reason, qb::io::quic::disconnect_reason::application_close);
}

/**
 * @test The peer's address has no value until the handshake completes, on both sides
 * @brief Huly QB-1379: a client knows from its start where it sends, a server from the first packet where a client says it is.
 *        Neither is an address the peer has proven it receives at: each side tells it from the end of its handshake on.
 */
TEST(QuicHandshakeNativeBackend, ThePeersAddressHasNoValueBeforeTheHandshakeCompletes) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure({});
    client->configure({});
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    // Each side, asked after each delivery until it has told its connection's end of the handshake.
    struct side {
        qb::io::quic::backend &backend;
        char const            *name;
        int                    asked     = 0; ///< how many times while it held a connection still in its handshake
        bool                   connected = false;

        void
        look() {
            for (auto const &event : backend.drain_events())
                connected |= event.type == qb::io::quic::backend_event::kind::connected;
            if (connected || backend.current_stats().active_connections == 0)
                return;
            ++asked;
            EXPECT_FALSE(backend.peer_endpoint(0).has_value()) << name << " tells an address its peer has not proven";
        }
    } at_server{*server, "the server"}, at_client{*client, "the client"};
    // Here, whatever the number of the server's flights: a client may complete its handshake with the first one it reads.
    at_client.look();
    ASSERT_EQ(at_client.asked, 1) << "a client that started, no server having answered it, was not asked";
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while ((!at_client.connected || !at_server.connected) && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(*client, *server);
        at_server.look();
        deliver_ready_quic_packets(*server, *client);
        at_client.look();
    }
    ASSERT_TRUE(at_client.connected && at_server.connected);
    ASSERT_GT(at_server.asked, 0) << "the server held no connection before the end of its handshake: the case proves nothing";
    ASSERT_TRUE(client->peer_endpoint(0).has_value() && server->peer_endpoint(0).has_value());
    EXPECT_EQ(client->peer_endpoint(0)->to_string(), server_endpoint.to_string());
    EXPECT_EQ(server->peer_endpoint(0)->to_string(), client_endpoint.to_string());
}

/**
 * @test A client whose packets come from another address: the server tells the new one once it has validated that path
 * @brief Huly QB-1379: a NAT gives the client another port in the middle of a connection (RFC 9000 section 9.3). Until the
 *        client has answered the challenge sent to its new address, the address told is the one already validated: a peer
 *        cannot take another's by writing it on a packet.
 */
TEST(QuicHandshakeNativeBackend, ThePeersAddressFollowsAMoveOnceItsPathIsValidated) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    using kind = qb::io::quic::backend_event::kind;

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint first{"127.0.0.1", 54321};
    const qb::io::endpoint second{"127.0.0.1", 54322};

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure({});
    client->configure({});
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(first, server_endpoint, {"h3"}, client_tls);

    // The NAT: the client's packets come from `seen_as`, and what the server sends to either address reaches the client.
    qb::io::endpoint seen_as          = first;
    bool             client_connected = false;
    std::uint64_t    id               = 0;
    std::size_t      read             = 0; // the client's packets the server was handed
    const auto       deadline         = std::chrono::steady_clock::now() + kHang;
    const auto       exchange         = [&](bool answers) {
        for (auto *side : {client.get(), server.get()})
            if (!side->wants_write() && side->next_timeout() <= std::chrono::steady_clock::now())
                side->on_timeout(std::chrono::steady_clock::now());
        for (auto &packet : client->drain_packets())
            if (answers) {
                server->on_udp_datagram({seen_as, server_endpoint, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}});
                ++read;
            }
        for (auto &packet : server->drain_packets())
            client->on_udp_datagram({server_endpoint, first, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}});
        for (auto const &event : client->drain_events())
            client_connected = client_connected || event.type == kind::connected;
        for (auto const &event : server->drain_events())
            if (event.type == kind::connected)
                id = event.connection_id;
    };
    while ((!client_connected || id == 0) && std::chrono::steady_clock::now() < deadline)
        exchange(true);
    ASSERT_TRUE(client_connected);
    ASSERT_NE(id, 0u);
    ASSERT_TRUE(server->peer_endpoint(id).has_value());
    EXPECT_EQ(server->peer_endpoint(id)->to_string(), first.to_string());

    // The client speaks from its new address, and answers nothing more: the challenge stays unanswered. Its pacer may hold
    // what it is given: the exchange goes on until the server has read a packet from there.
    seen_as           = second;
    const auto stream = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, stream, std::as_bytes(std::span{"moved", 5}), false);
    for (const auto before = read; read == before && std::chrono::steady_clock::now() < deadline;)
        exchange(true);
    for (int turn = 0; turn < 5; ++turn)
        exchange(false);
    ASSERT_TRUE(server->peer_endpoint(id).has_value());
    EXPECT_EQ(server->peer_endpoint(id)->to_string(), first.to_string()) << "an address told before its path was validated";

    // It answers: the path is validated, and the address told is the new one. A challenge that was lost is made again about a
    // second later: a client that spoke without a pause until then spent its stream's credit, filled its queue, and that
    // bound closed the connection.
    auto       next  = std::chrono::steady_clock::now();
    const auto speak = [&](std::string_view word) {
        if (const auto now = std::chrono::steady_clock::now(); now >= next) {
            client->send_stream_data(0, stream, std::as_bytes(std::span{word}), false);
            next = now + std::chrono::milliseconds{1};
        }
    };
    while (server->peer_endpoint(id) && server->peer_endpoint(id)->to_string() != second.to_string()
           && std::chrono::steady_clock::now() < deadline) {
        speak("again");
        exchange(true);
    }
    ASSERT_TRUE(server->peer_endpoint(id).has_value());
    EXPECT_EQ(server->peer_endpoint(id)->to_string(), second.to_string());

    // It goes back to its first address, proven already: told again, whether or not the library validates it once more.
    seen_as = first;
    while (server->peer_endpoint(id) && server->peer_endpoint(id)->to_string() != first.to_string()
           && std::chrono::steady_clock::now() < deadline) {
        speak("home");
        exchange(true);
    }
    ASSERT_TRUE(server->peer_endpoint(id).has_value());
    EXPECT_EQ(server->peer_endpoint(id)->to_string(), first.to_string());
    EXPECT_EQ(client->peer_endpoint(0)->to_string(), server_endpoint.to_string());
}

// =============================================================================
// A CONNECTION THE LISTENER NO LONGER KNOWS (Huly QB-1284)
// =============================================================================

namespace quic_handshake_unknown_connection_test {

using qb::io::quic::backend;

/// Hands the server's packets to the client each is for, by the client's port.
void
deliver_to_clients(backend &server, std::vector<std::pair<std::uint16_t, backend *>> const &clients) {
    for (auto &packet : server.drain_packets())
        for (auto const &[port, client] : clients)
            if (packet.remote.port() == port) {
                qb::io::quic::packet_view view{
                    packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}
                };
                client->on_udp_datagram(view);
            }
}

/// A client backend started against `server_address` from 127.0.0.1:`port`.
std::unique_ptr<backend>
a_client(qb::io::endpoint const &server_address, std::uint16_t port, qb::io::quic::settings const &settings) {
    auto                     client = qb::io::quic::make_native_backend();
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    client->configure(settings);
    client->start_client(qb::io::endpoint{"127.0.0.1", port}, server_address, {"h3"}, tls);
    return client;
}

/// Drives `client` and `server` until the client is connected and the server told a new connection: its id, 0 if none.
std::uint64_t
handshake(backend &server, backend &client, std::uint16_t port, std::vector<std::pair<std::uint16_t, backend *>> const &clients) {
    bool          connected = false;
    std::uint64_t id        = 0;
    const auto    deadline  = std::chrono::steady_clock::now() + kHang;
    while ((!connected || id == 0) && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(client, server);
        deliver_to_clients(server, clients);
        for (auto const &event : client.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                connected = true;
        for (auto const &event : server.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                id = event.connection_id;
    }
    static_cast<void>(port);
    return connected ? id : 0;
}

/// Drives `client` and `server` until the client alone is connected: its last handshake flight is still queued, so the
/// server has told no `connected` for it yet. Whether the client got there.
bool
client_connects(backend &server, backend &client, std::vector<std::pair<std::uint16_t, backend *>> const &clients) {
    bool       connected = false;
    const auto deadline  = std::chrono::steady_clock::now() + kHang;
    while (!connected && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(client, server);
        deliver_to_clients(server, clients);
        for (auto const &event : client.drain_events())
            connected = connected || event.type == qb::io::quic::backend_event::kind::connected;
        for (auto const &event : server.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                return false; // the server is told first: the shape this helper makes did not hold
    }
    return connected;
}

/// The server's listener settings, and the client's.
qb::io::quic::settings
settings_with(std::uint64_t pending_frames) {
    qb::io::quic::settings settings;
    settings.max_streams_bidi          = 8;
    settings.max_pending_stream_frames = pending_frames;
    return settings;
}

} // namespace quic_handshake_unknown_connection_test

/**
 * @test An open for a connection the listener no longer holds is refused -- never opened on the peer left, whose credit
 *       it spent (3.3.0 did: its fallback for id 0 served every id it held no child for).
 * @brief Two peers, A and B. A closes: while the listener still holds it -- its close listed and told, until the drain
 *        that erases it -- an open for A is taken, on A, inert; once it is erased, an open for A throws. B's credit
 *        untouched throughout. Id 0 names the sole peer left, B.
 */
TEST(QuicHandshakeNativeBackend, AnOpenForAConnectionTheListenerNoLongerHoldsIsRefusedNeverOpenedOnAnotherPeer) {
    namespace t = quic_handshake_unknown_connection_test;
    ASSERT_TRUE(require_ssl_files());
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    auto server          = qb::io::quic::make_native_backend();
    server->configure(t::settings_with(4096));
    server->start_server(server_address, {"h3"}, tls);
    auto       a       = t::a_client(server_address, 54321, t::settings_with(4096));
    auto       b       = t::a_client(server_address, 54322, t::settings_with(4096));
    const auto clients = std::vector<std::pair<std::uint16_t, qb::io::quic::backend *>>{{54321, a.get()}, {54322, b.get()}};
    const auto id_a    = t::handshake(*server, *a, 54321, clients);
    ASSERT_NE(id_a, 0u) << "A never connected";
    const auto id_b = t::handshake(*server, *b, 54322, clients);
    ASSERT_NE(id_b, 0u) << "B never connected";
    const auto bidi     = qb::io::quic::stream_direction::bidirectional;
    const auto b_credit = server->local_streams_left(id_b, bidi);
    ASSERT_TRUE(b_credit.has_value() && *b_credit > 0) << "B's credit is the case's witness";
    EXPECT_THROW({ [[maybe_unused]] auto &&s = server->open_stream(0, bidi); }, std::runtime_error) << "id 0 with two peers";
    EXPECT_THROW({ [[maybe_unused]] auto &&s = server->open_stream(id_b + 99, bidi); }, std::runtime_error) << "an id never given";

    a->close(0, "A leaves");
    qb::io::test::deliver_quic_packets(*a, *server);
    bool told = false;
    for (auto const &event : server->drain_events())
        told = told || (event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id == id_a);
    ASSERT_TRUE(told) << "A's close was not told";
    EXPECT_NO_THROW({ [[maybe_unused]] auto &&s = server->open_stream(id_a, bidi); }) << "A, still held: taken, inert";
    EXPECT_EQ(server->local_streams_left(id_b, bidi), b_credit) << "an open for A spent B's credit";
    static_cast<void>(server->drain_events()); // the drain that lets A go
    EXPECT_THROW({ [[maybe_unused]] auto &&s = server->open_stream(id_a, bidi); }, std::runtime_error) << "an open for A, gone";
    EXPECT_EQ(server->local_streams_left(id_b, bidi), b_credit) << "an open for A, gone, spent B's credit: opened on B";
    EXPECT_NO_THROW({ [[maybe_unused]] auto &&s = server->open_stream(0, bidi); }) << "id 0: the sole peer left";
    EXPECT_EQ(server->local_streams_left(id_b, bidi), std::optional<std::uint64_t>{*b_credit - 1}) << "id 0 opens on B";
}

/**
 * @test A peer that closes in the batch that ends its handshake -- its `connected` and its close told together -- still
 *       takes an open while the listener holds it, alone and beside another peer: inert -- on that connection, no other
 *       peer's credit spent, nothing of it written, a send through it dropped --; once the drain after its close erases
 *       it, an open for it throws (Huly QB-1284). The credit readers answer 0 for it.
 */
TEST(QuicHandshakeNativeBackend, APeerThatClosesInItsHandshakesBatchTakesAnOpenInertWhileTheListenerHoldsIt) {
    namespace t = quic_handshake_unknown_connection_test;
    ASSERT_TRUE(require_ssl_files());
    const auto bidi = qb::io::quic::stream_direction::bidirectional;
    for (const bool beside : {false, true}) {
        SCOPED_TRACE(beside ? "beside another peer" : "alone");
        const qb::io::endpoint   server_address{"127.0.0.1", 4433};
        qb::io::quic::tls_config tls;
        tls.certificate_file = ssl_resource_path("cert.pem");
        tls.private_key_file = ssl_resource_path("key.pem");
        auto server          = qb::io::quic::make_native_backend();
        server->configure(t::settings_with(4096));
        server->start_server(server_address, {"h3"}, tls);
        auto          a       = t::a_client(server_address, 54321, t::settings_with(4096));
        auto          b       = t::a_client(server_address, 54322, t::settings_with(4096));
        const auto    clients = std::vector<std::pair<std::uint16_t, qb::io::quic::backend *>>{{54321, a.get()}, {54322, b.get()}};
        std::uint64_t id_b    = 0;
        if (beside) {
            id_b = t::handshake(*server, *b, 54322, clients);
            ASSERT_NE(id_b, 0u) << "B never connected";
        }
        const auto b_credit = beside ? server->local_streams_left(id_b, bidi) : std::nullopt;
        ASSERT_TRUE(t::client_connects(*server, *a, clients)) << "A's handshake did not stop at the client's side first";
        // Its last handshake flight, read, nothing of it drained yet: delivered until the client holds nothing back -- a flight
        // its pacing holds would leave the server's handshake unfinished when the close comes.
        ASSERT_TRUE(deliver_all(*a, *server)) << "A's last handshake flight never left";
        a->close(0, "A leaves at once");
        qb::io::test::deliver_quic_packets(*a, *server); // its close, read: the server drains both in one batch
        std::uint64_t id_a   = 0;
        bool          closed = false;
        for (auto const &event : server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::connected)
                id_a = event.connection_id;
            if (event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id == id_a && id_a != 0)
                closed = true;
        }
        ASSERT_NE(id_a, 0u) << "the server told no connected for A";
        ASSERT_TRUE(closed) << "A's close did not come in the batch of its connected: the case's shape did not hold";
        EXPECT_EQ(server->local_streams_left(id_a, bidi), std::optional<std::uint64_t>{0}) << "the credit of a connection listed closed";
        std::uint64_t stream = 0;
        EXPECT_NO_THROW(stream = server->open_stream(id_a, bidi)) << "A, still held: taken";
        const std::string chunk(100, 'x');
        server->send_stream_data(id_a, stream, std::span<const std::byte>{reinterpret_cast<const std::byte *>(chunk.data()), chunk.size()},
                                 false);
        EXPECT_EQ(qb::io::quic::test::queued_stream(*server, id_a), (std::pair<std::uint64_t, std::uint64_t>{0, 0}))
            << "a send through an open on a connection listed closed was queued";
        std::size_t written = 0;
        for (auto const &packet : server->drain_packets())
            written += packet.remote.port() == 54321 ? 1 : 0;
        EXPECT_EQ(written, 0u) << "an open on a connection listed closed wrote to it";
        if (beside) {
            EXPECT_EQ(server->local_streams_left(id_b, bidi), b_credit) << "an open for A spent B's credit";
        }
        static_cast<void>(server->drain_events()); // the drain that erases A, and its ngtcp2 connection with it
        EXPECT_FALSE(qb::io::quic::test::queued_stream(*server, id_a).has_value()) << "A still held after the drain that erases it";
        EXPECT_THROW({ [[maybe_unused]] auto &&s = server->open_stream(id_a, bidi); }, std::runtime_error) << "A, erased";
        if (beside) {
            EXPECT_EQ(server->local_streams_left(id_b, bidi), b_credit) << "an open for A, erased, spent B's credit";
        }
    }
}

/**
 * @test Stream data for a connection whose peer's close was read -- draining, its close not drained yet -- is taken and
 *       inert: queued up to the bound (`max_pending_stream_frames`), written nowhere, never past the bound, and freed
 *       with the connection when the listener lets it go (Huly QB-1284: inert and bounded).
 */
TEST(QuicHandshakeNativeBackend, StreamDataForADrainingConnectionIsQueuedUpToItsBoundWrittenNowhereAndFreedWithIt) {
    namespace t = quic_handshake_unknown_connection_test;
    ASSERT_TRUE(require_ssl_files());
    constexpr std::uint64_t  bound = 4;
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    auto server          = qb::io::quic::make_native_backend();
    server->configure(t::settings_with(bound));
    server->start_server(server_address, {"h3"}, tls);
    auto       a       = t::a_client(server_address, 54321, t::settings_with(bound));
    const auto clients = std::vector<std::pair<std::uint16_t, qb::io::quic::backend *>>{{54321, a.get()}};
    const auto id      = t::handshake(*server, *a, 54321, clients);
    ASSERT_NE(id, 0u) << "the peer never connected";
    const auto stream = server->open_stream(id, qb::io::quic::stream_direction::bidirectional);

    a->close(0, "the peer leaves");
    qb::io::test::deliver_quic_packets(*a, *server); // read: the connection drains; its close is not drained yet
    ASSERT_EQ(qb::io::quic::test::queued_stream(*server, id), (std::pair<std::uint64_t, std::uint64_t>{0, 0}));
    EXPECT_NO_THROW({ [[maybe_unused]] auto &&s = server->open_stream(id, qb::io::quic::stream_direction::bidirectional); })
        << "a connection the listener still knows, draining, takes an open";
    const std::string chunk(100, 'x');
    for (int i = 0; i < 10; ++i)
        server->send_stream_data(id, stream, std::span<const std::byte>{reinterpret_cast<const std::byte *>(chunk.data()), chunk.size()},
                                 false);
    const auto queued = qb::io::quic::test::queued_stream(*server, id);
    std::cout << "[  DRAIN   ] queued after 10 sends to a draining connection: "
              << (queued ? std::to_string(queued->first) + " frames, " + std::to_string(queued->second) + " bytes" : "no connection") << '\n';
    ASSERT_TRUE(queued.has_value());
    EXPECT_LE(queued->first, bound) << "queued past its bound";
    EXPECT_GT(queued->first, 0u) << "the case proves nothing: nothing was queued";
    std::size_t to_the_peer = 0;
    for (auto const &packet : server->drain_packets())
        to_the_peer += packet.remote.port() == 54321 ? 1 : 0;
    EXPECT_EQ(to_the_peer, 0u) << "a draining connection wrote";
    int closes = 0;
    for (auto const &event : server->drain_events())
        closes += event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id == id ? 1 : 0;
    EXPECT_EQ(closes, 1) << "its close told once";
    static_cast<void>(server->drain_events()); // the drain that lets it go
    EXPECT_FALSE(qb::io::quic::test::queued_stream(*server, id).has_value()) << "the connection, and what it queued, still held";
}

// =============================================================================
// Address-validation Retry (RFC 9000 §8.1). With enable_stateless_retry on (the default), the
// server answers a first, untokened Initial with a Retry and allocates NO connection state; the
// client must re-send its Initial carrying the token (proving it can receive at its claimed source
// address) before the handshake proceeds. An off-path spoofed-Initial flood cannot make the server
// allocate state. With the setting off, the server accepts the Initial directly. Both must handshake.
// =============================================================================
namespace {
void
drive_two_backend_handshake(qb::io::quic::backend &client, qb::io::quic::backend &server, bool &client_connected,
                            std::uint64_t &server_connection_id) {
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while ((!client_connected || server_connection_id == 0) && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(server, client);
        deliver_ready_quic_packets(client, server);
        for (auto const &event : client.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                client_connected = true;
        for (auto const &event : server.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                server_connection_id = event.connection_id;
    }
}
} // namespace

/**
 * @test A server's certificate and key are loaded whatever alphabet their names are written in, and an absent one is refused
 * @brief On Windows the start threw std::system_error for a name the process's code page lacks (Huly QB-1393): the backend
 *        names the files to OpenSSL twice, as it starts and as it accepts a client.
 */
TEST(QuicHandshakeNativeBackend, AServersFilesAreLoadedWhateverAlphabetTheirNamesAreWrittenIn) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace fs    = std::filesystem;
    const auto root = fs::current_path() / fs::path(u8"quic-cl\u00e9-\u043a\u043b\u044e\u0447-\u9375");
    fs::create_directories(root);
    qb::io::quic::tls_config tls;
    tls.certificate_file = root / fs::path(u8"\u043a\u043b\u044e\u0447.cert.pem");
    tls.private_key_file = root / fs::path(u8"\u9375.key.pem");
    fs::copy_file(ssl_resource_path("cert.pem"), tls.certificate_file, fs::copy_options::overwrite_existing);
    fs::copy_file(ssl_resource_path("key.pem"), tls.private_key_file, fs::copy_options::overwrite_existing);

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 5433};
    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    ASSERT_NO_THROW(server->start_server(server_endpoint, {"h3"}, tls));
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);
    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    EXPECT_TRUE(client_connected);

    fs::remove_all(root);
    EXPECT_THROW(qb::io::quic::make_native_backend()->start_server(server_endpoint, {"h3"}, tls), std::runtime_error);
    try {
        qb::io::quic::make_native_backend()->start_server(server_endpoint, {"h3"}, tls);
    } catch (std::exception const &refused) {
        EXPECT_STREQ(refused.what(), "Failed to load QUIC server certificate");
    }
}

/**
 * @test At a server backend, id 0 names its sole connection for a reader as for an open
 * @brief Huly QB-1284: `open_stream(0)` took the sole connection the listener holds, while `local_streams_left(0)` and
 *        `smoothed_rtt(0)` answered none: a direct user of the backend that reads the credit first, as the readers
 *        say, waited for ever at 0. Two native backends, handshaken by hand: the readers of id 0 answer what those of
 *        the connection's own id answer, and the open of id 0 is on that connection.
 */
TEST(QuicHandshakeNativeBackend, AServersIdZeroNamesItsSoleConnectionForAReaderAsForAnOpen) {
    ASSERT_TRUE(require_ssl_files());
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    const qb::io::endpoint   client_address{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    auto server            = qb::io::quic::make_native_backend();
    auto client            = qb::io::quic::make_native_backend();
    server->start_server(server_address, {"h3"}, server_tls);
    client->start_client(client_address, server_address, {"h3"}, client_tls);
    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    ASSERT_TRUE(client_connected && server_connection_id != 0) << "the two backends did not handshake";
    const auto by_id   = server->local_streams_left(server_connection_id, qb::io::quic::stream_direction::bidirectional);
    const auto by_zero = server->local_streams_left(0, qb::io::quic::stream_direction::bidirectional);
    const auto rtt_id  = server->smoothed_rtt(server_connection_id);
    const auto rtt_0   = server->smoothed_rtt(0);
    std::cout << "[  ID 0    ] credit by its id " << (by_id ? std::to_string(*by_id) : "none") << ", by 0 "
              << (by_zero ? std::to_string(*by_zero) : "none") << "; rtt by its id " << (rtt_id ? "a value" : "none") << ", by 0 "
              << (rtt_0 ? "a value" : "none") << '\n';
    ASSERT_TRUE(by_id.has_value() && *by_id > 0) << "the connection's own credit";
    EXPECT_EQ(by_zero, by_id) << "id 0 named another connection, or none, for the credit";
    EXPECT_EQ(rtt_0.has_value(), rtt_id.has_value()) << "id 0 named another connection, or none, for the RTT";
    if (rtt_0 && rtt_id) {
        EXPECT_EQ(*rtt_0, *rtt_id);
    }
    EXPECT_NO_THROW(static_cast<void>(server->open_stream(0, qb::io::quic::stream_direction::bidirectional))) << "the open of id 0";
    EXPECT_EQ(server->local_streams_left(0, qb::io::quic::stream_direction::bidirectional), by_id.value() - 1)
        << "the open of id 0 was not on the connection its reader names";
}

/**
 * @test A close the peer sent is told with the space of its code: a transport close -- an application's close sent inside
 *       the handshake, APPLICATION_ERROR (12) -- `peer_transport`, an application close `peer_application`; this side's
 *       own `local_application`
 * @brief Huly QB-1284: `transport_error` carries a peer's transport code, a system error (the loop's kill: ENOMEM, 12) and
 *        the backend's own error; `{transport_error, 12}` was told for a peer's APPLICATION_ERROR and for the kill alike.
 *        `code_space` says which space `error_code` is in. Two native backends, handshaken (or not) by hand.
 */
TEST(QuicHandshakeNativeBackend, AReceivedCloseIsToldWithTheSpaceOfItsCode) {
    ASSERT_TRUE(require_ssl_files());
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    const qb::io::endpoint   client_address{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    qb::io::quic::settings settings;
    settings.enable_stateless_retry = false;
    const auto closed_of            = [](qb::io::quic::backend &side) -> std::optional<qb::io::quic::backend_event> {
        for (auto &event : side.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                return event;
        return std::nullopt;
    };
    const auto spelled = [](std::optional<qb::io::quic::backend_event> const &event) {
        return event ? "reason " + std::to_string(static_cast<int>(event->connection_reason)) + ", code " + std::to_string(event->error_code)
                           + ", space " + std::to_string(static_cast<int>(event->code_space))
                     : std::string("no close");
    };
    {
        // Inside the handshake: the client's application close is sent as a transport close, APPLICATION_ERROR (RFC 9000
        // 10.2.3) -- the server reads a QUIC transport code, 12, while the client tells the code it gave: two numbers,
        // pinned both, because that is where the application's code survives and the peer's reading differs.
        auto server = qb::io::quic::make_native_backend();
        auto client = qb::io::quic::make_native_backend();
        server->configure(settings);
        client->configure(settings);
        server->start_server(server_address, {"h3"}, server_tls);
        client->start_client(client_address, server_address, {"h3"}, client_tls);
        qb::io::test::deliver_quic_packets(*client, *server); // its Initial: the server makes its connection
        client->close(7, "the application leaves");
        qb::io::test::deliver_quic_packets(*client, *server);
        const auto server_closed = closed_of(*server), client_closed = closed_of(*client);
        std::cout << "[  SPACE   ] inside the handshake: the server told " << spelled(server_closed) << "; the client "
                  << spelled(client_closed) << '\n';
        ASSERT_TRUE(server_closed && client_closed);
        EXPECT_EQ(server_closed->connection_reason, qb::io::quic::disconnect_reason::transport_error);
        EXPECT_EQ(server_closed->error_code, 0x0cu) << "APPLICATION_ERROR";
        EXPECT_EQ(server_closed->code_space, qb::io::quic::close_code_space::peer_transport);
        EXPECT_EQ(client_closed->connection_reason, qb::io::quic::disconnect_reason::application_close);
        EXPECT_EQ(client_closed->error_code, 7u);
        EXPECT_EQ(client_closed->code_space, qb::io::quic::close_code_space::local_application);
    }
    {
        // After the handshake: an application close, the code the client gave.
        auto server = qb::io::quic::make_native_backend();
        auto client = qb::io::quic::make_native_backend();
        server->start_server(server_address, {"h3"}, server_tls);
        client->start_client(client_address, server_address, {"h3"}, client_tls);
        bool          client_connected     = false;
        std::uint64_t server_connection_id = 0;
        drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
        ASSERT_TRUE(client_connected && server_connection_id != 0) << "the two backends did not handshake";
        client->close(42, "done");
        std::optional<qb::io::quic::backend_event> server_closed;
        const auto                                 deadline = std::chrono::steady_clock::now() + kHang;
        while (!server_closed && std::chrono::steady_clock::now() < deadline) {
            qb::io::test::deliver_quic_packets(*client, *server);
            server_closed = closed_of(*server);
        }
        const auto client_closed = closed_of(*client);
        std::cout << "[  SPACE   ] after the handshake: the server told " << spelled(server_closed) << "; the client " << spelled(client_closed)
                  << '\n';
        ASSERT_TRUE(server_closed && client_closed);
        EXPECT_EQ(server_closed->connection_reason, qb::io::quic::disconnect_reason::application_close);
        EXPECT_EQ(server_closed->error_code, 42u);
        EXPECT_EQ(server_closed->code_space, qb::io::quic::close_code_space::peer_application);
        EXPECT_EQ(client_closed->code_space, qb::io::quic::close_code_space::local_application);
    }
}

/**
 * @test A server's connection 0 tells the code its `close()` gave, with or without a peer; each peer's close tells what
 *       its own frame carried
 * @brief Huly QB-1284: connection 0 of a server is its listener, which writes no frame of its own -- the rule "the code
 *        a frame carried, 0 in no space when none left" does not speak of it. It tells the code `close()` was given and
 *        `local_application`, as 3.3.0 told the code: a program matching its own shutdown code on that event keeps
 *        working with no peer connected. A server with no peer, then one with a peer: the peer's close tells the code its
 *        CONNECTION_CLOSE carried, the code the client reads.
 */
TEST(QuicHandshakeNativeBackend, AServersConnectionZeroTellsTheCodeItsCloseGaveWithOrWithoutAPeer) {
    ASSERT_TRUE(require_ssl_files());
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    const qb::io::endpoint   client_address{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    const auto closes_of   = [](qb::io::quic::backend &side) {
        std::vector<qb::io::quic::backend_event> closes;
        for (auto &event : side.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                closes.push_back(std::move(event));
        return closes;
    };
    {
        SCOPED_TRACE("a server with no peer");
        auto server = qb::io::quic::make_native_backend();
        server->start_server(server_address, {"h3"}, server_tls);
        static_cast<void>(server->drain_events());
        server->close(9, "the server leaves");
        const auto closes = closes_of(*server);
        ASSERT_EQ(closes.size(), 1u) << "the listener's close was not told once";
        EXPECT_EQ(closes[0].connection_id, 0u);
        EXPECT_EQ(closes[0].error_code, 9u) << "connection 0 did not tell the code close() gave";
        EXPECT_EQ(closes[0].code_space, qb::io::quic::close_code_space::local_application);
    }
    {
        SCOPED_TRACE("a server with one peer");
        auto server = qb::io::quic::make_native_backend();
        auto client = qb::io::quic::make_native_backend();
        server->start_server(server_address, {"h3"}, server_tls);
        client->start_client(client_address, server_address, {"h3"}, client_tls);
        bool          client_connected     = false;
        std::uint64_t server_connection_id = 0;
        drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
        ASSERT_TRUE(client_connected && server_connection_id != 0) << "the two backends did not handshake";
        static_cast<void>(server->drain_events());
        static_cast<void>(client->drain_events());
        server->close(9, "the server leaves");
        const auto closes = closes_of(*server);
        qb::io::test::deliver_quic_packets(*server, *client);
        const auto  read = closes_of(*client);
        std::string spelled;
        for (auto const &one : closes)
            spelled += (spelled.empty() ? "" : ", ") + std::to_string(one.connection_id) + ":" + std::to_string(one.error_code) + ":"
                       + std::to_string(static_cast<int>(one.code_space));
        std::cout << "[  SPACE   ] a server's close with one peer, as id:code:space: " << spelled << "; the client read "
                  << (read.empty() ? std::string("nothing") : std::to_string(read[0].error_code)) << '\n';
        bool zero = false, peer = false;
        for (auto const &one : closes) {
            EXPECT_EQ(one.error_code, 9u) << "connection " << one.connection_id;
            EXPECT_EQ(one.code_space, qb::io::quic::close_code_space::local_application) << "connection " << one.connection_id;
            zero = zero || one.connection_id == 0;
            peer = peer || one.connection_id == server_connection_id;
        }
        EXPECT_TRUE(zero) << "connection 0's close was not told";
        EXPECT_TRUE(peer) << "the peer's close was not told";
        ASSERT_EQ(read.size(), 1u) << "the client read no close";
        EXPECT_EQ(read[0].error_code, 9u) << "the peer's close told a code its frame did not carry";
        EXPECT_EQ(read[0].code_space, qb::io::quic::close_code_space::peer_application);
    }
}

namespace quic_handshake_stop_test {

/// A handshaken native pair: two backends, the server's id of its connection.
struct pair {
    std::unique_ptr<qb::io::quic::backend> server     = qb::io::quic::make_native_backend();
    std::unique_ptr<qb::io::quic::backend> client     = qb::io::quic::make_native_backend();
    std::uint64_t                          connection = 0;

    bool
    connect() {
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = ssl_resource_path("cert.pem");
        server_tls.private_key_file = ssl_resource_path("key.pem");
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
        client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
        bool client_connected = false;
        drive_two_backend_handshake(*client, *server, client_connected, connection);
        static_cast<void>(server->drain_events());
        static_cast<void>(client->drain_events());
        return client_connected && connection != 0;
    }
};

/// What a side was told of `stream`, in order: "stop:<code>" for a peer's STOP_SENDING, "close:<reason>:<half>" for a
/// `stream_closed`, "data:<bytes>" for data, "conn-closed" for its connection's close.
void
collect(qb::io::quic::backend &side, std::uint64_t stream, std::vector<std::string> &told) {
    for (auto const &event : side.drain_events()) {
        if (event.type == qb::io::quic::backend_event::kind::connection_closed)
            told.push_back("conn-closed");
        if (event.stream_id != stream)
            continue;
        if (event.type == qb::io::quic::backend_event::kind::peer_stop_sending)
            told.push_back("stop:" + std::to_string(event.error_code));
        else if (event.type == qb::io::quic::backend_event::kind::stream_closed)
            told.push_back("close:" + std::to_string(static_cast<int>(event.stream_reason)) + ":" + (event.one_half ? "half" : "whole"));
        else if (event.type == qb::io::quic::backend_event::kind::stream_data && !event.payload.empty())
            told.push_back("data:" + std::to_string(event.payload.size()));
    }
}

std::string
spelled(std::vector<std::string> const &told) {
    std::string out;
    for (auto const &one : told)
        out += (out.empty() ? "" : " ") + one;
    return out.empty() ? "nothing" : out;
}

std::span<const std::byte>
bytes(std::string const &text) {
    return {reinterpret_cast<const std::byte *>(text.data()), text.size()};
}

} // namespace quic_handshake_stop_test

/**
 * @test A STOP_SENDING the peer sends is told at its receipt, with its code -- once, as a fact of its own: the stream goes
 *       on, what is sent there from then on is dropped for that stream alone, the connection untouched
 * @brief Huly QB-1284: the native backend set ngtcp2's `stream_stop_sending` (a stop of OUR read) and not
 *        `recv_stop_sending` (the peer's frame): the side whose sending the peer stopped learnt it only at the stream's
 *        close, once the RESET_STREAM ngtcp2 answered with was acknowledged. Each role opens a stream -- bidirectional and
 *        unidirectional --, the other stops it (0x77) and its packets are held after: the opener is told
 *        `peer_stop_sending` 0x77 and no `stream_closed`; it sends 5 x 4000 bytes there: no event, its credit intact, no
 *        byte of them reaches the stopper; the event is not told again, whatever follows. Where the backend says it cannot
 *        hear the frame, nothing at all is told at the receipt -- the case holds the reader's word both ways.
 */
TEST(QuicHandshakeNativeBackend, APeersStopSendingIsToldAtItsReceiptOnceAndTheStreamGoesOn) {
    namespace t = quic_handshake_stop_test;
    ASSERT_TRUE(require_ssl_files());
    for (const bool server_opens : {true, false}) {
        for (const auto direction : {qb::io::quic::stream_direction::bidirectional, qb::io::quic::stream_direction::unidirectional}) {
            SCOPED_TRACE(std::string(server_opens ? "the server opens, the client stops" : "the client opens, the server stops")
                         + (direction == qb::io::quic::stream_direction::bidirectional ? ", bidirectional" : ", unidirectional"));
            t::pair p;
            ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
            auto      &opener    = server_opens ? *p.server : *p.client;
            auto      &stopper   = server_opens ? *p.client : *p.server;
            const auto on_opener = server_opens ? p.connection : 0, on_stopper = server_opens ? 0 : p.connection;
            const auto stream = opener.open_stream(on_opener, direction);
            opener.send_stream_data(on_opener, stream, t::bytes("first"), false);
            std::vector<std::string> at_stopper, at_receipt;
            ASSERT_TRUE(deliver_until(opener, stopper, [&] {
                t::collect(stopper, stream, at_stopper);
                return !at_stopper.empty();
            })) << "the stream did not reach the side that stops it";
            static_cast<void>(opener.drain_events());
            const bool hears  = opener.tells_received_stop_sending();
            const auto flying = stopper.current_stats().bytes_in_flight;
            stopper.stop_stream(on_stopper, stream, 0x77);
            static_cast<void>(stopper.drain_events());
            // The STOP_SENDING reaches the opener; nothing more from here. Where the opener cannot tell it, its packet in flight.
            EXPECT_TRUE(deliver_until(stopper, opener, [&] {
                t::collect(opener, stream, at_receipt);
                return hears ? !at_receipt.empty() : stopper.current_stats().bytes_in_flight > flying;
            })) << "the stop did not reach the opener";
            std::cout << "[  STOP    ] the opener, told at the receipt (it says it hears the frame: " << (hears ? "yes" : "no")
                      << "): " << t::spelled(at_receipt) << '\n';
            EXPECT_EQ(at_receipt, hears ? std::vector<std::string>{"stop:119"} : std::vector<std::string>{})
                << "the peer's stop told otherwise than its reader says, or with another code, or a close of the stream";
            const std::string more(4000, 'm');
            for (int i = 0; i < 5; ++i)
                opener.send_stream_data(on_opener, stream, t::bytes(more), false);
            auto                     written = opener.drain_packets();
            std::vector<std::string> after_sends;
            t::collect(opener, stream, after_sends);
            EXPECT_EQ(after_sends, std::vector<std::string>{}) << "a send on the stopped stream told something";
            EXPECT_GT(opener.local_streams_left(on_opener, qb::io::quic::stream_direction::bidirectional).value_or(0), 0u)
                << "a send on one stopped stream ended the connection";
            for (auto &packet : written) {
                qb::io::quic::packet_view view{
                    packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}
                };
                stopper.on_udp_datagram(view);
            }
            std::vector<std::string> stopper_told;
            t::collect(stopper, stream, stopper_told);
            EXPECT_EQ(
                std::count_if(stopper_told.begin(), stopper_told.end(), [](std::string const &one) { return one.rfind("data:", 0) == 0; }), 0)
                << "bytes sent after the stop reached the stopper: " << t::spelled(stopper_told);
            std::vector<std::string> later;
            for (int round = 0; round < 6; ++round) { // every acknowledgement delivered from here: the stream ends as ever
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                const auto now = std::chrono::steady_clock::now();
                if (opener.next_timeout() <= now)
                    opener.on_timeout(now);
                if (stopper.next_timeout() <= now)
                    stopper.on_timeout(now);
                qb::io::test::deliver_quic_packets(opener, stopper);
                qb::io::test::deliver_quic_packets(stopper, opener);
                t::collect(opener, stream, later);
            }
            std::cout << "[  STOP    ] the opener, told after (every acknowledgement delivered): " << t::spelled(later) << '\n';
            EXPECT_EQ(std::count(later.begin(), later.end(), std::string("stop:119")), 0) << "the peer's stop told again";
            EXPECT_EQ(std::count(later.begin(), later.end(), std::string("conn-closed")), 0) << "the connection ended";
        }
    }
}

/**
 * @test On a bidirectional stream the peer stopped, what the peer sends still arrives: its sending half is its own
 * @brief Huly QB-1284: the peer's STOP_SENDING ends this side's sending, never its reading -- the server opens a
 *        bidirectional stream, the client stops it, then sends on the same stream: the server reads it.
 */
TEST(QuicHandshakeNativeBackend, OnAStreamThePeerStoppedWhatThePeerSendsStillArrives) {
    namespace t = quic_handshake_stop_test;
    ASSERT_TRUE(require_ssl_files());
    t::pair p;
    ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
    const auto stream = p.server->open_stream(p.connection, qb::io::quic::stream_direction::bidirectional);
    p.server->send_stream_data(p.connection, stream, t::bytes("first"), false);
    std::vector<std::string> at_client, told;
    ASSERT_TRUE(deliver_until(*p.server, *p.client, [&] {
        t::collect(*p.client, stream, at_client);
        return !at_client.empty();
    })) << "the stream did not reach the client";
    p.client->stop_stream(0, stream, 0x77);
    p.client->send_stream_data(0, stream, t::bytes("later"), true);
    EXPECT_TRUE(exchange_until(*p.client, *p.server, [&] {
        t::collect(*p.server, stream, told);
        return std::find(told.begin(), told.end(), std::string("data:5")) != told.end();
    })) << "the peer's later data did not arrive";
    std::cout << "[  STOP    ] the server, told on the stream the client stopped then wrote on: " << t::spelled(told) << '\n';
}

/**
 * @test This side's own stop of reading is told once, at the call; nothing is told of a stream after the whole close a
 *       call of ours told
 * @brief Huly QB-1284: ngtcp2 calls `stream_stop_sending` for the code a call of ours passed -- `stop_stream()`, or
 *        `reset_stream()` --, and the backend told it again: a stop was told twice ("stream stopped", then "stream stop
 *        sending"); a reset, told whole at the call, was followed by that stop, the peer's answering reset and a second
 *        whole close. The client stops a stream the server opened, then resets another: one event each, whatever follows.
 */
TEST(QuicHandshakeNativeBackend, OurOwnStopIsToldOnceAndNothingFollowsTheWholeCloseOfOurReset) {
    namespace t = quic_handshake_stop_test;
    ASSERT_TRUE(require_ssl_files());
    for (const bool reset : {false, true}) {
        SCOPED_TRACE(reset ? "the client resets the stream" : "the client stops reading the stream");
        t::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        const auto stream = p.server->open_stream(p.connection, qb::io::quic::stream_direction::bidirectional);
        p.server->send_stream_data(p.connection, stream, t::bytes("first"), false);
        std::vector<std::string> at_client;
        ASSERT_TRUE(deliver_until(*p.server, *p.client, [&] {
            t::collect(*p.client, stream, at_client);
            return !at_client.empty();
        })) << "the stream did not reach the client";
        if (reset)
            p.client->reset_stream(0, stream, 0x66);
        else
            p.client->stop_stream(0, stream, 0x77);
        std::vector<std::string> told;
        for (int round = 0; round < 8; ++round) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            const auto now = std::chrono::steady_clock::now();
            if (p.server->next_timeout() <= now)
                p.server->on_timeout(now);
            if (p.client->next_timeout() <= now)
                p.client->on_timeout(now);
            t::collect(*p.client, stream, told);
            qb::io::test::deliver_quic_packets(*p.client, *p.server);
            qb::io::test::deliver_quic_packets(*p.server, *p.client);
        }
        t::collect(*p.client, stream, told);
        std::cout << "[  STOP    ] the client, told of its own " << (reset ? "reset" : "stop") << ": " << t::spelled(told) << '\n';
        if (reset) {
            EXPECT_EQ(told, std::vector<std::string>{"close:-1:whole"}) << "something told after the whole close of our reset";
        } else {
            EXPECT_EQ(std::count(told.begin(), told.end(), std::string("close:-2:half")), 1) << "our stop told otherwise than once";
        }
    }
}

/**
 * @test A reset of a stream the backend does not hold marks nothing: the peer's stream of that id, opened after, is told
 *       as any other, its close included
 * @brief Huly QB-1284: a stream a call of ours reset is told nothing more until ngtcp2 closes it -- which it does only
 *        for a stream it holds. The backend asks ngtcp2 whether it holds the id by writing the stream's user data
 *        again: qb-io gives none, so writing null changes nothing and answers NOT_FOUND for any other id, in every
 *        ngtcp2 version. The server resets the client's next unidirectional id before the client opens it, told nothing; the client
 *        then opens it, sends one byte and FIN: the server is told its data and its whole close, `finished`.
 */
TEST(QuicHandshakeNativeBackend, AResetOfAStreamTheBackendDoesNotHoldMarksNothing) {
    namespace t = quic_handshake_stop_test;
    ASSERT_TRUE(require_ssl_files());
    t::pair p;
    ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
    const auto first = p.client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    p.client->send_stream_data(0, first, t::bytes("a"), true); // the client's first uni stream: the next id is first + 4
    std::vector<std::string> of_the_first;
    ASSERT_TRUE(exchange_until(*p.client, *p.server, [&] {
        t::collect(*p.server, first, of_the_first);
        return of_the_first.size() >= 2;
    })) << "the client's first stream did not end";
    const auto next = first + 4;
    p.server->reset_stream(p.connection, next, 0x9); // no stream of that id yet: ngtcp2 holds none
    EXPECT_TRUE(p.server->drain_events().empty()) << "a close was told of a stream that does not exist";
    ASSERT_EQ(p.client->open_stream(0, qb::io::quic::stream_direction::unidirectional), next);
    p.client->send_stream_data(0, next, t::bytes("b"), true);
    std::vector<std::string> told;
    EXPECT_TRUE(exchange_until(*p.client, *p.server, [&] {
        t::collect(*p.server, next, told);
        return told.size() >= 2;
    })) << "the client's second stream did not end";
    for (int round = 0; round < 8; ++round) { // anything told of it past the two
        qb::io::test::deliver_quic_packets(*p.client, *p.server);
        qb::io::test::deliver_quic_packets(*p.server, *p.client);
        t::collect(*p.server, next, told);
    }
    std::cout << "[  STOP    ] the server, told of the stream it reset before it existed: " << t::spelled(told) << '\n';
    EXPECT_EQ(told, (std::vector<std::string>{"data:1", "close:1:whole"})) << "the peer's stream of a reset id was told otherwise";
}

/**
 * @test The peer's address has no value once the connection's close was told, on either side, whichever closed
 * @brief Huly QB-1379: between a close, its own or its peer's, and the drain of the events that tells it, each side still tells
 *        the address; from that drain on, none does. A client told it for as long as its backend lived.
 */
TEST(QuicHandshakeNativeBackend, ThePeersAddressHasNoValueOnceTheCloseWasTold) {
    namespace t = quic_handshake_stop_test;
    ASSERT_TRUE(require_ssl_files());
    for (const bool by_the_client : {true, false}) {
        SCOPED_TRACE(by_the_client ? "the client closes" : "the server closes");
        t::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        const auto told_by = [](qb::io::quic::backend &side, std::uint64_t id) {
            EXPECT_TRUE(side.peer_endpoint(id).has_value()) << "no address before the close was told";
            bool told = false;
            for (auto const &event : side.drain_events())
                told |= event.type == qb::io::quic::backend_event::kind::connection_closed;
            EXPECT_TRUE(told) << "the drain told no close";
            EXPECT_FALSE(side.peer_endpoint(id).has_value()) << "the address of a connection whose close was told";
            static_cast<void>(side.drain_events());
            EXPECT_FALSE(side.peer_endpoint(id).has_value()) << "and at a drain later";
        };
        const auto the_client = [&] {
            SCOPED_TRACE("the client is asked");
            told_by(*p.client, 0);
        };
        const auto the_server = [&] {
            SCOPED_TRACE("the server is asked");
            told_by(*p.server, p.connection);
        };
        if (by_the_client) {
            p.client->close(7, "done");
            qb::io::test::deliver_quic_packets(*p.client, *p.server);
            the_client();
            the_server();
            EXPECT_FALSE(p.client->smoothed_rtt(0).has_value()) << "the estimate of a connection the client closed";
        } else {
            p.server->close_connection(p.connection, 7, "done");
            qb::io::test::deliver_quic_packets(*p.server, *p.client);
            the_server();
            the_client();
            EXPECT_TRUE(p.client->smoothed_rtt(0).has_value()) << "the last estimate goes with the peer's close: 3.3.0 kept it";
        }
    }
}

namespace quic_handshake_order_test {

/// A native server backend and `n` native clients, each from its own port, handshaken one after the other.
struct peers {
    std::unique_ptr<qb::io::quic::backend>              server = qb::io::quic::make_native_backend();
    std::vector<std::unique_ptr<qb::io::quic::backend>> clients;

    /// The ids of the peers the server told connected, in their order.
    std::vector<std::uint64_t>
    connect(std::size_t n) {
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = ssl_resource_path("cert.pem");
        server_tls.private_key_file = ssl_resource_path("key.pem");
        server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
        std::vector<std::uint64_t> connected;
        for (std::size_t i = 0; i < n; ++i) {
            clients.push_back(qb::io::quic::make_native_backend());
            qb::io::quic::tls_config client_tls;
            client_tls.server_name = "localhost";
            client_tls.verify_peer = false;
            clients.back()->start_client(qb::io::endpoint{"127.0.0.1", static_cast<std::uint16_t>(54321 + i)},
                                         qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
            bool          client_connected = false;
            std::uint64_t id               = 0;
            drive_two_backend_handshake(*clients.back(), *server, client_connected, id);
            if (client_connected && id != 0)
                connected.push_back(id);
            static_cast<void>(server->drain_events());
            static_cast<void>(clients.back()->drain_events());
        }
        return connected;
    }

    /// The ids whose close the server told, in their order -- connection 0's included.
    std::vector<std::uint64_t>
    closes() {
        std::vector<std::uint64_t> told;
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                told.push_back(event.connection_id);
        return told;
    }
};

std::string
spelled(std::vector<std::uint64_t> const &ids) {
    std::string out;
    for (const auto id : ids)
        out += " " + std::to_string(id);
    return out;
}

} // namespace quic_handshake_order_test

/**
 * @test The peers a server's close() ends are told in the order of their ids, whatever its table's order
 * @brief Huly QB-1284: the native server drained its connections' events in the order of its table, a hash table --
 *        the closes of one close() came out `1 2` here and `[closed 0][closed 2][closed 1]` under MSVC, three peers `3 1
 *        2` under Linux. One act that ends several peers tells their closes in the order of their ids; the other events
 *        of a drain keep their order. Seven peers, closed by the server's close().
 */
TEST(QuicHandshakeNativeBackend, ThePeersAServersCloseEndsAreToldInTheOrderOfTheirIds) {
    namespace t = quic_handshake_order_test;
    ASSERT_TRUE(require_ssl_files());
    t::peers   p;
    const auto connected = p.connect(7);
    ASSERT_EQ(connected.size(), 7u) << "the peers did not all connect:" << t::spelled(connected);
    p.server->close(5, "the server's close");
    auto told = p.closes();
    std::cout << "[  ORDER   ] connected" << t::spelled(connected) << "; closes told" << t::spelled(told) << '\n';
    told.erase(std::remove(told.begin(), told.end(), std::uint64_t{0}), told.end()); // connection 0's: where it stands
    ASSERT_EQ(told.size(), 7u) << "not every peer's close was told";
    EXPECT_TRUE(std::is_sorted(told.begin(), told.end())) << "the peers' closes were told out of their ids' order:" << t::spelled(told);
}

/**
 * @test A connection's close is the last event told of it: what it was told before its close in the same drain is still
 *       told, in its own order
 * @brief Huly QB-1284: the closes a drain gathers are put in the order of their ids -- and a connection's close must
 *        stay after its own events of that drain: placed by swapping, a close that changed places went before its own
 *        connection's data, which was then told after the connection's close (an open server dispatches it, and lists
 *        again a peer whose `connected` follows its close). Seven native peers each send 1000 bytes on a stream of their
 *        own; then, before any drain, the server's close() -- or each peer's own close, read with its data; one drain:
 *        for each peer, every byte told, then its close, last; the closes in the order of the ids.
 */
TEST(QuicHandshakeNativeBackend, AConnectionsCloseIsTheLastEventToldOfItInADrain) {
    namespace t = quic_handshake_order_test;
    ASSERT_TRUE(require_ssl_files());
    for (const bool peers_close : {false, true}) {
        SCOPED_TRACE(peers_close ? "each peer's own close, read with its data" : "the server's close()");
        t::peers   p;
        const auto connected = p.connect(7);
        ASSERT_EQ(connected.size(), 7u) << "the peers did not all connect:" << t::spelled(connected);
        const std::string payload(1000, 'q');
        for (auto &client : p.clients) {
            const auto stream = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
            client->send_stream_data(0, stream, std::span<const std::byte>{reinterpret_cast<const std::byte *>(payload.data()), payload.size()},
                                     false);
            ASSERT_TRUE(deliver_all(*client, *p.server)) << "a peer's bytes never left"; // a close drops what is not written
            if (peers_close) {
                client->close(7, "the peer's close"); // nothing of the server drained since its data
                qb::io::test::deliver_quic_packets(*client, *p.server);
            }
        }
        if (!peers_close)
            p.server->close(5, "the server's close"); // before any drain: every peer's data waits with its close
        std::map<std::uint64_t, std::size_t> bytes;
        std::map<std::uint64_t, bool>        closed;
        std::vector<std::uint64_t>           closes;
        std::size_t                          after_close = 0;
        for (auto const &event : p.server->drain_events()) {
            if (event.connection_id == 0)
                continue;
            if (event.type == qb::io::quic::backend_event::kind::connection_closed) {
                closed[event.connection_id] = true;
                closes.push_back(event.connection_id);
            } else if (closed[event.connection_id]) {
                ++after_close;
            } else if (event.type == qb::io::quic::backend_event::kind::stream_data) {
                bytes[event.connection_id] += event.payload.size();
            }
        }
        std::cout << "[  ORDER   ] closes told" << t::spelled(closes) << "; events told after their connection's close: " << after_close
                  << '\n';
        EXPECT_EQ(after_close, 0u) << "a connection was told events after its own close";
        ASSERT_EQ(closes.size(), 7u);
        EXPECT_TRUE(std::is_sorted(closes.begin(), closes.end())) << "the closes were told out of their ids' order:" << t::spelled(closes);
        for (const auto id : connected)
            EXPECT_EQ(bytes[id], payload.size()) << "peer " << id << ": its bytes were not all told before its close";
    }
}

namespace quic_admission_test {
class Refusal : public ::testing::TestWithParam<int> {};
} // namespace quic_admission_test

using quic_admission_test::Refusal;

TEST_P(Refusal, InitialIsClosedWithoutAConnectionAndAdmissionCanResume) {
    ASSERT_TRUE(require_ssl_files());
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    const qb::io::endpoint   client_address{"127.0.0.1", 54321};
    qb::io::quic::tls_config tls;
    tls.certificate_file          = ssl_resource_path("cert.pem");
    tls.private_key_file          = ssl_resource_path("key.pem");
    auto                   server = qb::io::quic::make_native_backend();
    qb::io::quic::settings settings;
    settings.enable_stateless_retry = GetParam() != 0;
    server->configure(settings);
    server->start_server(server_address, {"h3"}, tls);
    tls.verify_peer = false;
    tls.server_name = "localhost";
    auto client     = qb::io::quic::make_native_backend();
    client->start_client(client_address, server_address, {"h3"}, tls);
    if (GetParam() == 2) {
        deliver_quic_packets(*client, *server);
        ASSERT_EQ(server->current_stats().active_connections, 0u);
        ASSERT_TRUE(server->wants_write());
        deliver_quic_packets(*server, *client); // obtain Retry before admission is disabled
    }
    auto initials = client->drain_packets();
    ASSERT_FALSE(initials.empty());
    ASSERT_TRUE(server->set_accepting_connections(false));
    ASSERT_TRUE(server->set_accepting_connections(false));
    for (auto const &initial : initials) {
        server->on_udp_datagram({initial.local, initial.remote, initial.payload});
        ASSERT_TRUE(server->wants_write());
        auto refusal = server->drain_packets();
        ASSERT_EQ(refusal.size(), 1u);
        EXPECT_LE(refusal.front().payload.size(), initial.payload.size());
        EXPECT_FALSE(server->wants_write());
        EXPECT_EQ(server->next_timeout(), std::chrono::steady_clock::time_point::max());
        client->on_udp_datagram({refusal.front().local, refusal.front().remote, refusal.front().payload});
    }
    EXPECT_EQ(server->current_stats().active_connections, 0u);
    EXPECT_TRUE(server->drain_events().empty()) << "refusal must not close the listener or publish a child";
    const auto events = client->drain_events();
    EXPECT_TRUE(std::none_of(events.begin(), events.end(),
                             [](auto const &event) { return event.type == qb::io::quic::backend_event::kind::connected; }));
    EXPECT_TRUE(std::any_of(events.begin(), events.end(), [](auto const &event) {
        return event.type == qb::io::quic::backend_event::kind::connection_closed
               && event.connection_reason == qb::io::quic::disconnect_reason::transport_error && event.error_code == NGTCP2_CONNECTION_REFUSED;
    })) << "the native peer must decode the refusal as a transport CONNECTION_CLOSE, CONNECTION_REFUSED, not a timeout";

    ASSERT_TRUE(server->set_accepting_connections(true));
    auto fresh = qb::io::quic::make_native_backend();
    fresh->start_client(client_address, server_address, {"h3"}, tls);
    bool          connected = false;
    std::uint64_t id        = 0;
    drive_two_backend_handshake(*fresh, *server, connected, id);
    EXPECT_TRUE(connected);
    EXPECT_NE(id, 0u);
    EXPECT_EQ(server->current_stats().active_connections, 1u);
}

INSTANTIATE_TEST_SUITE_P(QuicAdmission, Refusal, ::testing::Values(0, 1, 2));

TEST(QuicHandshakeNativeBackend, RefusalDropsMalformedInputAndBoundsCoalescedOutput) {
    ASSERT_TRUE(require_ssl_files());
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    auto server          = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, tls);
    ASSERT_TRUE(server->set_accepting_connections(false));
    tls.verify_peer = false;
    tls.server_name = "localhost";
    auto client     = qb::io::quic::make_native_backend();
    client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, tls);
    auto initial = client->drain_packets();
    ASSERT_FALSE(initial.empty());
    const auto &packet = initial.front();
    ASSERT_GE(packet.payload.size(), 1200u);
    ngtcp2_pkt_hd hd{};
    const auto    header_size =
        ngtcp2_pkt_decode_hd_long(&hd, reinterpret_cast<const std::uint8_t *>(packet.payload.data()), packet.payload.size());
    ASSERT_GT(header_size, 0);
    ASSERT_EQ(hd.type, NGTCP2_PKT_INITIAL);
    // The decoder stops BEFORE the protected packet number. Length is a varint, not necessarily two bytes
    // (ngtcp2 currently reserves four). Locate it from the preceding CID and token fields instead of backwards.
    const auto token_offset = std::size_t{7} + hd.dcid.datalen + hd.scid.datalen;
    ASSERT_LT(token_offset, static_cast<std::size_t>(header_size));
    const auto token_length_width = std::size_t{1} << (std::to_integer<unsigned>(packet.payload[token_offset]) >> 6);
    const auto length_offset      = token_offset + token_length_width + hd.tokenlen;
    ASSERT_LT(length_offset, static_cast<std::size_t>(header_size));
    const auto length_width = std::size_t{1} << (std::to_integer<unsigned>(packet.payload[length_offset]) >> 6);
    ASSERT_EQ(length_offset + length_width, static_cast<std::size_t>(header_size));
    const auto with_length = [&](std::array<std::byte, 8> const &encoded) {
        std::vector<std::byte> changed(packet.payload.begin(), packet.payload.begin() + length_offset);
        changed.insert(changed.end(), encoded.begin(), encoded.end());
        changed.insert(changed.end(), packet.payload.begin() + header_size, packet.payload.end());
        return changed;
    };
    std::vector<std::vector<std::byte>> malformed;
    malformed.emplace_back(packet.payload.begin(), packet.payload.begin() + 1199);
    std::array<std::byte, 8> encoded_length;
    encoded_length.fill(std::byte{0xff}); // maximum QUIC varint: declared Length exceeds the complete datagram
    malformed.push_back(with_length(encoded_length));
    encoded_length.fill(std::byte{0});
    encoded_length.front() = std::byte{0xc0}; // eight-byte encoding keeps the datagram at least 1200 bytes
    encoded_length.back()  = std::byte{0x01}; // declared Length has no room for the packet-number sample
    malformed.push_back(with_length(encoded_length));
    for (std::size_t i = 1; i <= 2; ++i) {
        SCOPED_TRACE(i);
        ngtcp2_pkt_hd mutated{};
        const auto   *bytes = reinterpret_cast<const std::uint8_t *>(malformed[i].data());
        ASSERT_GE(malformed[i].size(), 1200u);
        ASSERT_EQ(ngtcp2_accept(&mutated, bytes, malformed[i].size()), 0)
            << "the targeted Length defect must reach the additional refusal validation";
        ASSERT_EQ(ngtcp2_pkt_decode_hd_long(&mutated, bytes, malformed[i].size()), static_cast<ngtcp2_ssize>(length_offset + 8));
        if (i == 1) {
            ASSERT_GT(mutated.len, malformed[i].size() - length_offset - 8);
        } else {
            ASSERT_EQ(mutated.len, 1u);
        }
    }
    malformed.push_back(packet.payload);
    std::fill(malformed.back().begin() + 1, malformed.back().begin() + 5, std::byte{0xff}); // unsupported version
    malformed.emplace_back(1200, std::byte{0});                                             // unknown short-header packet
    for (std::size_t i = 0; i < malformed.size(); ++i) {
        SCOPED_TRACE(i);
        server->on_udp_datagram({packet.local, packet.remote, malformed[i]});
        EXPECT_FALSE(server->wants_write());
        EXPECT_TRUE(server->drain_packets().empty());
        EXPECT_TRUE(server->drain_events().empty());
        EXPECT_EQ(server->current_stats().active_connections, 0u);
    }
    auto coalesced = packet.payload;
    coalesced.insert(coalesced.end(), packet.payload.begin(), packet.payload.end());
    server->on_udp_datagram({packet.local, packet.remote, coalesced});
    const auto response = server->drain_packets();
    ASSERT_EQ(response.size(), 1u) << "one received datagram funds at most one stateless refusal";
    EXPECT_LE(response.front().payload.size(), coalesced.size());
    EXPECT_EQ(server->current_stats().active_connections, 0u);
}

TEST(QuicHandshakeNativeBackend, StatelessRetryChallengesBeforeAllocatingConnection) {
    ASSERT_TRUE(require_ssl_files());

    qb::io::quic::settings settings;
    settings.enable_stateless_retry = true; // the default, made explicit

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure(settings);
    client->configure(settings);

    const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint   client_endpoint{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    // First (untokened) Initial reaches the server: it answers with a Retry and allocates nothing.
    ASSERT_TRUE(client->wants_write());
    const auto initial = deliver_ready_quic_packets(*client, *server);
    EXPECT_TRUE(initial.drained);
    EXPECT_EQ(server->current_stats().active_connections, 0u)
        << "a Retry-enabled server must not allocate a connection for an unvalidated (untokened) Initial";

    // Retry is parent-owned encoded control output: no child is needed for readiness.
    ASSERT_TRUE(server->wants_write());
    const auto retry = deliver_ready_quic_packets(*server, *client);
    EXPECT_TRUE(retry.drained);
    EXPECT_FALSE(retry.writable_after) << "consumed control output must not stay writable";
    EXPECT_EQ(retry.expiry_after, server->next_timeout());
    EXPECT_EQ(retry.expiry_after, std::chrono::steady_clock::time_point::max());

    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    EXPECT_TRUE(client_connected) << "the Retry round-trip must complete the handshake";
    EXPECT_NE(server_connection_id, 0u);
    EXPECT_EQ(server->current_stats().active_connections, 1u);
}

/**
 * @test A CSPRNG failure while generating the Retry secret fails closed, then recovers
 * @brief The listener's Retry secret keys every token it mints and verifies. With the first CSPRNG fill
 *        failing, the first Initial datagram must leave the secret NOT ready (never a zeroed key
 *        cached as valid), produce no Retry and admit no connection. Once the CSPRNG works again, the
 *        same Initial meets a freshly generated, non-zero secret, a Retry goes out and the handshake
 *        completes (Huly QB-334: the zeroed secret was marked ready for the life of the listener).
 */
TEST(QuicHandshakeNativeBackend, StatelessRetrySecretFailureFailsClosedThenRecovers) {
    ASSERT_TRUE(require_ssl_files());

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();

    const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint   client_endpoint{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    ASSERT_TRUE(client->wants_write());
    const auto initial = client->drain_packets();
    ASSERT_FALSE(initial.empty());
    const auto deliver = [&](qb::io::quic::packet const &datagram) {
        server->on_udp_datagram(
            {datagram.local, datagram.remote, std::span<const std::byte>{datagram.payload.data(), datagram.payload.size()}});
    };
    EXPECT_FALSE(qb::io::quic::test::retry_secret_ready(*server));

    // The first fill of the first datagram is the secret's.
    qb::io::quic::test::fail_next_random_fills(1);
    deliver(initial.front());
    EXPECT_FALSE(qb::io::quic::test::retry_secret_ready(*server)) << "a failed CSPRNG fill must not leave a secret ready";
    EXPECT_FALSE(server->wants_write()) << "no Retry may be minted without a secret";
    EXPECT_TRUE(server->drain_packets().empty());
    EXPECT_EQ(server->current_stats().active_connections, 0u) << "an Initial must not be admitted unvalidated either";

    for (auto const &datagram : initial)
        deliver(datagram);
    EXPECT_TRUE(qb::io::quic::test::retry_secret_ready(*server));
    EXPECT_FALSE(qb::io::quic::test::retry_secret_zeroed(*server)) << "the recovered secret must be fresh CSPRNG output";
    ASSERT_TRUE(server->wants_write()) << "the recovered listener answers with a Retry";

    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    EXPECT_TRUE(client_connected) << "the Retry round-trip with the recovered secret must complete the handshake";
    EXPECT_NE(server_connection_id, 0u);
}

TEST(QuicHandshakeNativeBackend, DisabledStatelessRetryAcceptsInitialWithoutChallenge) {
    ASSERT_TRUE(require_ssl_files());

    qb::io::quic::settings settings;
    settings.enable_stateless_retry = false;

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure(settings);
    client->configure(settings);

    const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint   client_endpoint{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    // Retry disabled: the first Initial is accepted directly — a connection exists immediately.
    const auto before_read = server->current_stats();
    ASSERT_TRUE(client->wants_write());
    const auto initial = deliver_ready_quic_packets(*client, *server);
    EXPECT_TRUE(initial.drained);
    const auto after_read = server->current_stats();
    EXPECT_GT(after_read.packets_received, before_read.packets_received);
    EXPECT_GT(after_read.bytes_received, before_read.bytes_received);
    EXPECT_EQ(server->current_stats().active_connections, 1u)
        << "with Retry disabled the server accepts the first Initial without a challenge round-trip";

    // One inbound Initial must expose a control-only writer opportunity.
    // Observe the encoded TX counters again after packet drainage.
    ASSERT_TRUE(server->wants_write()) << "Initial control output is invisible to a readiness-gated driver";
    const auto control = deliver_ready_quic_packets(*server, *client);
    EXPECT_TRUE(control.drained);
    EXPECT_FALSE(control.writable_after) << "one consumed read must not leave an always-writable source";
    EXPECT_GT(control.after.packets_sent, 0u) << "encoded TX at read/drain=" << std::to_string(after_read.packets_sent) << "/"
                                              << std::to_string(control.after.packets_sent);
    EXPECT_EQ(control.after.packets_received, after_read.packets_received);
    EXPECT_EQ(control.after.bytes_received, after_read.bytes_received);
    EXPECT_EQ(control.expiry_after, server->next_timeout())
        << "expiry before/after ticks=" << std::to_string(control.expiry_before.time_since_epoch().count()) << "/"
        << std::to_string(control.expiry_after.time_since_epoch().count());
    EXPECT_NE(control.expiry_after, std::chrono::steady_clock::time_point::max());

    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    EXPECT_TRUE(client_connected);
    EXPECT_EQ(server->current_stats().active_connections, 1u);
}

// =============================================================================
// REAL LOOPBACK HANDSHAKES (event loop + UDP socket + TLS)
// =============================================================================

namespace {

// A server stream-session that records inbound text and can echo on demand — used for the live tests.
class HandshakeStreamSession : public qb::io::use<HandshakeStreamSession>::quic::session {
public:
    using Base = qb::io::use<HandshakeStreamSession>::quic::session;
    using Base::Base;
};

// Bring up a server on an ephemeral port and a client connected to it; pump (loudly bounded) until both
// endpoints reach `connected`. ALPN defaults to {"h3"}.
template <typename Server, typename Client>
void
establish_loopback(Server &server, Client &client, std::vector<std::string> const &alpn = {"h3"}) {
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), alpn));
    ASSERT_GT(server.local_endpoint().port(), 0);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;

    const auto uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    ASSERT_TRUE(client.connect(qb::io::uri{uri}, client_tls, alpn));

    ASSERT_TRUE(pump_until(
        [&] {
            return server.current_state() == qb::io::async::quic::endpoint::state::connected
                   && client.current_state() == qb::io::async::quic::endpoint::state::connected;
        },
        kHang))
        << "QUIC loopback handshake did not complete";
}

} // namespace

/**
 * @test A native client and server complete a real loopback handshake and exchange a stream + datagram
 * @brief Both endpoints reach `connected`; a client stream "ping" arrives server-side and a "capsule"
 *        datagram is received; the datagram stats are non-zero on both ends.
 */
TEST(QuicHandshakeLoopback, ClientAndServerCompleteHandshakeAndExchangeData) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    qb::io::quic::settings settings;
    settings.enable_datagrams        = true;
    settings.max_datagram_frame_size = 1200;

    CallbackQuicServer server;
    server.set_settings(settings);
    qb::io::async::quic::endpoint client;
    client.set_settings(settings);

    establish_loopback(server, client);

    EXPECT_EQ(server.stats().active_connections, 1u);
    EXPECT_EQ(client.stats().active_connections, 1u);
    EXPECT_EQ(server.connected, 1);

    auto stream = client.open_bidirectional_stream();
    client.send_stream_data(stream.id(), "ping", true);

    EXPECT_TRUE(pump_until([&] { return server.received == "ping"; }, kHang)) << "server never received the stream payload";
    EXPECT_GE(server.stream_started, 1);

    client.send_datagram("capsule");
    EXPECT_TRUE(pump_until([&] { return server.datagram_received == "capsule"; }, kHang)) << "server never received the datagram";
    EXPECT_GE(client.stats().datagrams_sent, 1u);
    EXPECT_GE(server.stats().datagrams_received, 1u);

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test An ALPN mismatch never establishes a connection
 * @brief A server advertising {"custom-quic"} and a client offering {"h3"} drives the client to `closed`
 *        and the server never observes `connected`.
 */
TEST(QuicHandshakeLoopback, AlpnMismatchDoesNotEstablishConnection) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    CallbackQuicServer server;
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"custom-quic"}));
    ASSERT_GT(server.local_endpoint().port(), 0);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;

    CallbackQuicClient client;
    const auto         uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    ASSERT_TRUE(client.connect(qb::io::uri{uri}, client_tls, {"h3"}));

    EXPECT_TRUE(pump_until([&] { return client.current_state() == qb::io::async::quic::endpoint::state::closed; }, kHang))
        << "the ALPN-mismatched client should be driven to closed";
    EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::closed);
    EXPECT_EQ(server.connected, 0);

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test One server demultiplexes two clients by connection id
 * @brief Two clients connect to one server; both reach `connected` and the server sees two connections.
 *        Each client sends a distinct payload and the server receives both. Closing one client keeps the
 *        listener open with exactly one remaining active connection and the other client still connected.
 */
TEST(QuicHandshakeLoopback, ServerRoutesMultipleClientsByConnectionId) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    CallbackQuicServer server;
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    ASSERT_GT(server.local_endpoint().port(), 0);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;

    CallbackQuicClient first;
    CallbackQuicClient second;
    const auto         uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    ASSERT_TRUE(first.connect(qb::io::uri{uri}, client_tls, {"h3"}));
    ASSERT_TRUE(second.connect(qb::io::uri{uri}, client_tls, {"h3"}));

    EXPECT_TRUE(pump_until(
        [&] {
            return first.current_state() == qb::io::async::quic::endpoint::state::connected
                   && second.current_state() == qb::io::async::quic::endpoint::state::connected && server.connected >= 2;
        },
        kHang))
        << "both clients should connect";
    EXPECT_EQ(server.connected, 2);
    EXPECT_EQ(server.stats().active_connections, 2u);

    auto first_stream  = first.open_bidirectional_stream();
    auto second_stream = second.open_bidirectional_stream();
    first.send_stream_data(first_stream.id(), "first-client\n", true);
    second.send_stream_data(second_stream.id(), "second-client\n", true);

    EXPECT_TRUE(pump_until(
        [&] { return server.received.find("first-client") != std::string::npos && server.received.find("second-client") != std::string::npos; },
        kHang))
        << "server should demux both client payloads";

    first.close();
    EXPECT_TRUE(pump_until([&] { return server.is_open() && server.stats().active_connections == 1u; }, kHang))
        << "closing one client should leave the listener open with one connection";
    EXPECT_TRUE(server.is_open());
    EXPECT_EQ(server.stats().active_connections, 1u);
    EXPECT_NE(server.current_state(), qb::io::async::quic::endpoint::state::closed);
    EXPECT_EQ(second.current_state(), qb::io::async::quic::endpoint::state::connected);

    second.close();
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test Closing one connection must not disturb how the server routes the survivors.
 * @brief The parent retires a closed connection's entries from `_server_cid_index` by the key set
 *        the child records (its reconciled SCIDs plus the accept path's local/original CID keys)
 *        rather than by sweeping the index for its id — the sweep costs O(active connections) per
 *        close, which is a permanent tax under churn and a multi-second stall when many
 *        connections close at once. The routing hazard of a keyed retirement is dropping one entry
 *        too many, and the case above never checks it: it asserts the survivor is still `connected`
 *        but never makes it speak again, and a connection whose CIDs were evicted stays `connected`
 *        while its datagrams silently miss the index and get mis-accepted as brand-new. Here the
 *        two survivors each send NEW payloads AFTER the middle connection is gone, so a
 *        misrouted CID fails instead of passing quietly.
 */
TEST(QuicHandshakeLoopback, ClosingOneConnectionLeavesTheSurvivorsRoutable) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    CallbackQuicServer server;
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    ASSERT_GT(server.local_endpoint().port(), 0);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;

    CallbackQuicClient left;
    CallbackQuicClient middle;
    CallbackQuicClient right;
    const auto         uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    ASSERT_TRUE(left.connect(qb::io::uri{uri}, client_tls, {"h3"}));
    ASSERT_TRUE(middle.connect(qb::io::uri{uri}, client_tls, {"h3"}));
    ASSERT_TRUE(right.connect(qb::io::uri{uri}, client_tls, {"h3"}));

    ASSERT_TRUE(pump_until([&] { return server.connected >= 3 && server.stats().active_connections == 3u; }, kHang))
        << "all three clients should connect";

    // Make every connection speak once, so each one owns index entries before the close.
    auto left_stream   = left.open_bidirectional_stream();
    auto middle_stream = middle.open_bidirectional_stream();
    auto right_stream  = right.open_bidirectional_stream();
    left.send_stream_data(left_stream.id(), "left-before\n", true);
    middle.send_stream_data(middle_stream.id(), "middle-before\n", true);
    right.send_stream_data(right_stream.id(), "right-before\n", true);

    ASSERT_TRUE(pump_until(
        [&] {
            return server.received.find("left-before") != std::string::npos && server.received.find("middle-before") != std::string::npos
                   && server.received.find("right-before") != std::string::npos;
        },
        kHang))
        << "server should demux all three clients before the close";

    // Retire the middle connection: drain_events() runs the keyed retirement for its id.
    middle.close();
    ASSERT_TRUE(pump_until([&] { return server.stats().active_connections == 2u; }, kHang))
        << "the middle connection should be retired, leaving two";

    // Two rounds of post-close traffic are needed, and both are load-bearing.
    //
    // `active_connections` subtracts the DEFERRED close list, so it reaches 2 while the retirement
    // is still only queued, and the retirement itself runs in drain_events() — which is driven by
    // traffic, not by wall time. So round 1 below is what actually flushes it: that datagram is
    // still routed through the pre-retirement index, and the retirement runs after it. Only round 2
    // exercises the index the retirement left behind.
    //
    // Both were verified against a retirement deliberately wiping every survivor entry from the
    // index: with a single round (or with a timed settle instead of round 1) this case stayed
    // GREEN through a total index wipe. It fails, as it should, only with round 2 present.
    auto left_settle = left.open_bidirectional_stream();
    left.send_stream_data(left_settle.id(), "left-settle\n", true);
    ASSERT_TRUE(pump_until([&] { return server.received.find("left-settle") != std::string::npos; }, kHang))
        << "round 1 should reach the server and let drain_events() run the retirement";

    // The survivors must still route. New payloads, so nothing can be satisfied by what the
    // server already received above.
    auto left_after  = left.open_bidirectional_stream();
    auto right_after = right.open_bidirectional_stream();
    left.send_stream_data(left_after.id(), "left-after\n", true);
    right.send_stream_data(right_after.id(), "right-after\n", true);

    EXPECT_TRUE(pump_until(
        [&] { return server.received.find("left-after") != std::string::npos && server.received.find("right-after") != std::string::npos; },
        kHang))
        << "after one connection closed, the survivors' datagrams no longer reach their sessions: "
           "retiring the closed connection's CID entries evicted index entries that still belonged "
           "to a live connection, so its packets miss the index and are treated as new connections";

    EXPECT_EQ(server.stats().active_connections, 2u) << "a misrouted survivor would be re-accepted as a fresh connection";
    EXPECT_EQ(left.current_state(), qb::io::async::quic::endpoint::state::connected);
    EXPECT_EQ(right.current_state(), qb::io::async::quic::endpoint::state::connected);

    left.close();
    right.close();
    server.close();
    qb::io::async::listener::current.clear();
}

enum class QuicServerStreamConnection { explicit_id, sole_peer };

class QuicServerInitiatedStreamTest : public ::testing::TestWithParam<QuicServerStreamConnection> {};

/**
 * @test A server-initiated stream is delivered to the client over the live loopback (ADDED)
 * @brief After the handshake, the SERVER opens a bidirectional stream session on the connection and pushes
 *        "from-server\n"; the client (a connector carrying HandshakeStreamSession) registers the inbound
 *        stream and receives the bytes. The prior native tests only pushed client→server — this proves the
 *        reverse direction end-to-end. The session is opened with the connection id from `connected`, and
 *        with the default connection 0, which must address the sole peer by its real id (Huly QB-330: the
 *        session kept the id 0, and the native backend dropped its output).
 */
TEST_P(QuicServerInitiatedStreamTest, ReachesClient) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    // Server that can open a local stream session and push to it; client that records inbound stream bytes.
    struct ServerProbe : qb::io::async::quic::server<ServerProbe, HandshakeStreamSession> {
        int connected = 0;
        void
        on(qb::io::async::quic::event::connected const &ev) {
            ++connected;
            connection_id = ev.connection_id;
        }
        std::uint64_t connection_id = 0;
    };
    struct ClientProbe : qb::io::async::quic::connector<ClientProbe, HandshakeStreamSession> {
        std::string received;
        void
        on(qb::io::async::quic::event::stream_data const &ev) {
            received.append(ev.payload.data(), ev.payload.size());
        }
    };

    ServerProbe server;
    ClientProbe client;
    establish_loopback(server, client);

    ASSERT_TRUE(pump_until([&] { return server.connection_id != 0; }, kHang)) << "server never learned the connection id";

    auto *session = GetParam() == QuicServerStreamConnection::explicit_id ? server.open_bidirectional_stream_session(server.connection_id)
                                                                          : server.open_bidirectional_stream_session();
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->connection_id(), server.connection_id) << "the session must carry the real connection id";
    session->publish(std::string_view{"from-server\n", 12});
    server.flush_stream_session(*session);

    EXPECT_TRUE(pump_until([&] { return client.received.find("from-server") != std::string::npos; }, kHang))
        << "client never received the server-initiated stream data";

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

INSTANTIATE_TEST_SUITE_P(QuicHandshakeLoopback, QuicServerInitiatedStreamTest,
                         ::testing::Values(QuicServerStreamConnection::explicit_id, QuicServerStreamConnection::sole_peer),
                         [](::testing::TestParamInfo<QuicServerStreamConnection> const &info) {
                             return info.param == QuicServerStreamConnection::explicit_id ? std::string{"ExplicitConnection"}
                                                                                          : std::string{"SolePeerConnection"};
                         });

/**
 * @test A graceful server close is observed end-to-end with a typed disconnect reason (ADDED)
 * @brief After the handshake the server closes the connection with an application error code; the client
 *        observes a connection_closed callback carrying disconnect_reason::application_close (the prior
 *        close tests only checked the listener stayed open, never the client-side reason).
 */
TEST(QuicHandshakeLoopback, GracefulCloseDeliversTypedDisconnectReasonToClient) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    CallbackQuicServer server;
    CallbackQuicClient client;
    establish_loopback(server, client);

    // The client opens a stream so the server learns a routable connection, then the client closes
    // gracefully with an application error code; the peer must observe the close.
    auto stream = client.open_bidirectional_stream();
    client.send_stream_data(stream.id(), "bye\n", true);
    EXPECT_TRUE(pump_until([&] { return server.received == "bye\n"; }, kHang));

    client.close(0x1234, "client graceful close");

    EXPECT_TRUE(pump_until([&] { return server.closed >= 1; }, kHang)) << "server never observed the client's graceful close";
    EXPECT_NE(server.last_close_reason, qb::io::quic::disconnect_reason::none) << "the close must carry a typed disconnect reason";

    server.close();
    qb::io::async::listener::current.clear();
}

namespace quic_unicast_test {

/// Whether the UDP socket of this process bound to @p port asks for broadcast (SO_BROADCAST): 1 or 0, -1 when no such
/// socket is found. POSIX: a descriptor is a small integer, so every one of them is asked.
int
broadcast_of_udp_socket_bound_to([[maybe_unused]] std::uint16_t port) {
#if defined(_WIN32)
    return -1;
#else
    for (int fd = 0; fd < 4096; ++fd) {
        int       type = 0;
        socklen_t size = sizeof type;
        if (::getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &size) != 0 || type != SOCK_DGRAM)
            continue;
        sockaddr_storage local{};
        socklen_t        length = sizeof local;
        if (::getsockname(fd, reinterpret_cast<sockaddr *>(&local), &length) != 0)
            continue;
        std::uint16_t bound = 0;
        if (local.ss_family == AF_INET)
            bound = ntohs(reinterpret_cast<sockaddr_in const &>(local).sin_port);
        else if (local.ss_family == AF_INET6)
            bound = ntohs(reinterpret_cast<sockaddr_in6 const &>(local).sin6_port);
        if (bound != port)
            continue;
        int on = 0;
        size   = sizeof on;
        if (::getsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, &size) != 0)
            return -1;
        return on != 0 ? 1 : 0;
    }
    return -1;
#endif
}

} // namespace quic_unicast_test

/**
 * @test A QUIC endpoint never asks for broadcast: a client given the broadcast address cannot start (Huly QB-1246)
 * @brief qb::io::udp::socket::init() asks every socket it opens for broadcast (SO_BROADCAST), the endpoint's included.
 *        A client endpoint given 255.255.255.255 then sent its Initial to every host of the local network -- on macOS
 *        too, unless its interface cannot broadcast (EADDRNOTAVAIL) -- and waited for its handshake timeout. The
 *        endpoint turns broadcast off on its socket: the system refuses that first datagram at once (EACCES,
 *        WSAEACCES), and the endpoint delivers the close inside its own connect(), as for any address it cannot reach.
 *        A server's socket does not ask for it either: it answers the address a datagram came from (read on POSIX).
 */
TEST(QuicHandshakeLoopback, AnEndpointNeverAsksForBroadcast) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicClient       client;
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://255.255.255.255:4433"}, tls, {"h3"})) << "no socket was opened and bound";
        EXPECT_EQ(client.closed, 1) << "the first datagram left for every host of the network: the socket asked for broadcast";
        EXPECT_EQ(client.last_close_reason, qb::io::quic::disconnect_reason::transport_error);
        EXPECT_EQ(client.current_state(), qb::io::async::quic::endpoint::state::closed);
        client.close();
    }

    {
        CallbackQuicServer server;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        ASSERT_GT(server.local_endpoint().port(), 0);
#if !defined(_WIN32)
        EXPECT_EQ(quic_unicast_test::broadcast_of_udp_socket_bound_to(server.local_endpoint().port()), 0)
            << "the server's socket asks for broadcast (1), or was not found (-1)";
#endif
        server.close();
    }

    qb::io::async::listener::current.clear();
}

/**
 * @test A client whose first datagram the system refuses is closed once, and arms no timer after it
 * @brief Huly QB-1283 (pre-existing): connect() failed its transport -- the broadcast address, which its
 *        socket may not send to (EACCES) -- and the packet drain around the failure re-armed the backend's timer: at
 *        the first PTO, about a second for a client that never heard its peer, ngtcp2's probe was written on the closed
 *        socket, the write failed (EBADF; WSAENOTSOCK on Windows), the transport failed again and on(connection_closed)
 *        was told again -- at every PTO until the handshake's timeout. Past the first PTO, it was told once. Then the
 *        program closes it: the backend's CONNECTION_CLOSE went to the closed socket, failed the
 *        transport again and told the close a second time, and the backend's own close event a third -- it is told
 *        once.
 */
TEST(QuicHandshakeLoopback, AClientWhoseFirstDatagramIsRefusedIsClosedOnceAndArmsNoTimer) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicClient       client;
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://255.255.255.255:4433"}, tls, {"h3"})) << "no socket was opened and bound";
        ASSERT_EQ(client.closed, 1) << "the transport did not fail in connect(): no witness of what follows";
        // Past the first PTO, and fifty passes more: a stop of the thread that spans the PTO leaves its timer the passes it needs.
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
        for (int late = 0; late < 50 && client.closed == 1;) {
            late += std::chrono::steady_clock::now() >= until ? 1 : 0;
            if (!qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_EQ(client.closed, 1) << "the close of a failed transport was told again: its timer was armed after it";
        client.close();
        for (int pass = 0; pass < 50; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
        EXPECT_EQ(client.closed, 1) << "closing a failed transport told its close again";
    }

    qb::io::async::listener::current.clear();
}

/**
 * @test A native backend the caller attached refuses a second start, and the next connect() binds again
 * @brief Huly QB-1283 (pre-existing): close() lets the endpoint refresh a native backend it made itself; one
 *        the caller attached (set_backend()) it reuses, and the native backend's start_client() built a new ngtcp2
 *        connection over the first -- which leaked -- keeping the first one's queues, offsets and events. It refuses a
 *        second start, and connect() closes the socket it bound before the refusal goes on: a fresh backend connects.
 */
TEST(QuicHandshakeLoopback, ANativeBackendTheCallerAttachedRefusesASecondStart) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicClient       client;
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        client.set_backend(qb::io::quic::make_native_backend());
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}, tls, {"h3"})) << "the first start failed: no witness";
        client.close();
        EXPECT_THROW(static_cast<void>(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}, tls, {"h3"})), std::logic_error)
            << "a second start of the same native backend was taken: a connection built over the first";
        client.set_backend(qb::io::quic::make_native_backend());
        EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}, tls, {"h3"})) << "the refused start left its socket bound";
        client.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}

/**
 * @test A server's close tells each connection's close, and a re-listen admits the next client's streams afresh
 * @brief Huly QB-1283: the close()'s batch once stopped at the listener's own close, which the
 *        native backend reports first: no connection's close was told, and their sessions stayed registered. The
 *        re-listen's backend numbers its connections from 1 again: the next client's first stream went to the closed
 *        server's session of that connection -- its creation hook never ran.
 */
TEST(QuicHandshakeLoopback, AServersCloseTellsEachConnectionsCloseAndARelistenAdmitsTheNextClientsStreamsAfresh) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicServer server;
        CallbackQuicClient first;
        establish_loopback(server, first);
        auto opened = first.open_bidirectional_stream();
        first.send_stream_data(opened.id(), "ping", false);
        ASSERT_TRUE(pump_until([&] { return server.stream_sessions == 1; }, kHang)) << "no session for the first stream";

        server.close();
        EXPECT_EQ(server.closed, 2) << "the close of the connection the server's close ended was not told";
        EXPECT_EQ(server.session_count(), 0u) << "the closed server kept its connection's sessions";

        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        CallbackQuicClient second;
        ASSERT_TRUE(second.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, tls, {"h3"}));
        ASSERT_TRUE(pump_until([&] { return second.connected == 1; }, kHang)) << "the re-listened server refused";
        auto again = second.open_bidirectional_stream();
        second.send_stream_data(again.id(), "pong", false);
        ASSERT_TRUE(pump_until([&] { return server.received.find("pong") != std::string::npos; }, kHang));
        EXPECT_EQ(server.stream_sessions, 2) << "the next client's stream went to the session of a closed connection";

        first.close();
        second.close();
        server.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}
/**
 * @test An endpoint's own native backend whose start threw is replaced at the next connect()
 * @brief Huly QB-1283: a start that threw after the one-start flag left the endpoint's own backend
 *        started; the endpoint refreshes it only after a close, and a failed connect() leaves it idle -- every later
 *        connect() threw std::logic_error, whose message tells to let the endpoint make its own.
 */
TEST(QuicHandshakeLoopback, AnEndpointsOwnNativeBackendWhoseStartThrewIsReplacedAtTheNextConnect) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicClient       client; // its backend the endpoint's own
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        qb::io::quic::test::fail_next_random_fills(1); // the client connection's first CSPRNG fill: past the flag
        EXPECT_THROW(static_cast<void>(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}, tls, {"h3"})), std::runtime_error);
        EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}, tls, {"h3"}))
            << "the endpoint's own backend, started by the start that threw, refused the next one";
        client.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}
/**
 * @test A native backend whose server start its validation refused connects as a client
 * @brief Huly QB-1283: the refused start_server() had set the server's state before its validation; a
 *        client start on that backend -- the docs let a refused start be followed by another -- routed its reads to the
 *        server's accept path: its handshake never completed.
 */
TEST(QuicHandshakeLoopback, ANativeBackendWhoseServerStartItsValidationRefusedConnectsAsAClient) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicServer server;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        auto                     backend = qb::io::quic::make_native_backend();
        qb::io::quic::tls_config missing_files;
        EXPECT_THROW(backend->start_server(qb::io::endpoint{"127.0.0.1", 0}, {"h3"}, missing_files), std::invalid_argument);
        CallbackQuicClient       client{std::move(backend)};
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, tls, {"h3"}));
        EXPECT_TRUE(pump_until([&] { return client.connected == 1; }, kHang)) << "the refused server start's state took the client's reads";
        client.close();
        server.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}

/**
 * @test A listen() whose backend's start threw leaves its port free for the next one
 * @brief Huly QB-1283 (pre-existing): listen() closes the socket it bound when the backend's
 *        start throws -- connect()'s half had a witness, listen()'s none.
 */
TEST(QuicHandshakeLoopback, AListenWhoseStartThrewLeavesItsPortFreeForTheNext) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        CallbackQuicServer server;
        // Between the refused listen() and the next one the port is nobody's: another process may be given it. Three ports in a row are the
        // code's.
        bool bound = false;
        for (int ports = 0; !bound && ports < 3; ++ports) {
            EXPECT_THROW(static_cast<void>(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("missing-cert.pem"),
                                                         ssl_resource_path("missing-key.pem"), {"h3"})),
                         std::runtime_error);
            const auto port = server.local_endpoint().port();
            ASSERT_GT(port, 0) << "the refused listen() bound nothing: the case proves nothing";
            bound = server.listen(qb::io::uri{"quic://127.0.0.1:" + std::to_string(port)}, ssl_resource_path("cert.pem"),
                                  ssl_resource_path("key.pem"), {"h3"});
        }
        EXPECT_TRUE(bound) << "the refused start left its port bound";
        server.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}

namespace quic_handshake_rotation_test {

/// A server that closes at its first stream data -- a rotation of its certificate, say -- and listens again: from that
/// handler, or from the handler of its listener's close. It records the ids of the connections it is told connected and
/// closed, and whether each close came after its listen() again.
class RotatingQuicServer : public qb::io::async::quic::server<RotatingQuicServer, qb::io::test::DummyQuicStreamSession> {
public:
    std::vector<std::uint64_t> connected_ids;
    std::vector<std::uint64_t> closed_ids;
    std::vector<bool>          closed_after_relisten;
    bool                       from_listener_close = false; ///< listen again from the listener's close, not from the data
    bool                       rotate              = true;
    bool                       relistened          = false;

    void
    on(qb::io::async::quic::event::connected const &ev) {
        connected_ids.push_back(ev.connection_id);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        closed_ids.push_back(ev.connection_id);
        closed_after_relisten.push_back(relistened);
        if (from_listener_close && ev.connection_id == 0 && !relistened)
            relistened = listen_again();
    }
    void
    on(qb::io::async::quic::event::stream_data const &) {
        if (!std::exchange(rotate, false))
            return;
        close(); // under the dispatch: its closes wait for the dispatch's drain
        if (!from_listener_close)
            relistened = listen_again();
    }

private:
    bool
    listen_again() {
        return listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"});
    }
};

} // namespace quic_handshake_rotation_test

/**
 * @test A server that listens again from a handler is told the close of its connection after it
 * @brief Huly QB-1283: a close() under a dispatch leaves its closes to the dispatch's drain; the
 *        listen() after it replaced the native backend and destroyed them -- no close told, and what was built on that
 *        connection (qbm-http's HTTP/3 connections, whose ids the next backend gives again) stayed. The connection's
 *        close is told after the handler; the listener's own close is superseded by the start.
 */
TEST(QuicHandshakeLoopback, AServerThatListensAgainFromAHandlerIsToldTheCloseOfItsConnectionAfterIt) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        quic_handshake_rotation_test::RotatingQuicServer server;
        CallbackQuicClient                               client;
        establish_loopback(server, client);
        ASSERT_EQ(server.connected_ids.size(), 1u);
        auto opened = client.open_bidirectional_stream();
        client.send_stream_data(opened.id(), "ping", false);
        ASSERT_TRUE(pump_until([&] { return !server.rotate; }, kHang)) << "the server was given no data";
        EXPECT_TRUE(server.relistened) << "the server did not listen again";
        EXPECT_EQ(server.closed_ids, server.connected_ids) << "the close of its connection went with the backend the listen() replaced";
        EXPECT_EQ(server.closed_after_relisten, std::vector<bool>(server.closed_ids.size(), true))
            << "a close was told under the handler that listened again";
        client.close();
        server.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}

/**
 * @test A server that listens again from its listener's close is told the close of its connection after it
 * @brief Huly QB-1283: a close() under a dispatch, its batch told by the drain after: the listener's
 *        close first, then the connection's. A listen() from the listener's close's handler replaced the backend under
 *        that batch, and the drain stopped there -- the connection's close never told. The start takes it from the rest
 *        of the batch, and the next drain tells it.
 */
TEST(QuicHandshakeLoopback, AServerThatListensAgainFromItsListenersCloseIsToldTheCloseOfItsConnectionAfterIt) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    {
        quic_handshake_rotation_test::RotatingQuicServer server;
        server.from_listener_close = true;
        CallbackQuicClient client;
        establish_loopback(server, client);
        ASSERT_EQ(server.connected_ids.size(), 1u);
        auto opened = client.open_bidirectional_stream();
        client.send_stream_data(opened.id(), "ping", false);
        ASSERT_TRUE(pump_until([&] { return server.relistened && server.closed_ids.size() >= 2; }, kHang))
            << "the server did not listen again, or its connection's close was never told";
        EXPECT_EQ(server.closed_ids, (std::vector<std::uint64_t>{0, server.connected_ids.front()}));
        EXPECT_EQ(server.closed_after_relisten, (std::vector<bool>{false, true}));
        client.close();
        server.close();
        for (int pass = 0; pass < 20; ++pass)
            static_cast<void>(qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT));
    }

    qb::io::async::listener::current.clear();
}

// =============================================================================
// ADDED COVERAGE — peer-side native callbacks driven by the two-backend pump
//
// The existing DirectBackendsRouteServerChildOperations test exercises the
// *originating* side of stream/datagram operations (server calls send/reset/stop
// and observes its own synthetic events) but never pumps the resulting wire
// frames to the peer, so the receiving-side ngtcp2 callbacks — recv_datagram_cb,
// acked_stream_data_offset_cb / stream_data_acked, ack_datagram_cb /
// release_inflight_datagram and stream_reset_cb — stayed
// uncovered. These tests hand-deliver packets in BOTH directions until those
// peer callbacks fire (or a loud deadline trips), exercising src/quic.cpp's
// receive-and-acknowledge machinery deterministically without an event loop.
// =============================================================================

// The peer whose writes the handshake leaves paced (Huly QB-1224). On an idle host ngtcp2's pacer holds
// nothing, so a test that expects a write on the wire as soon as the call that queued it returns passes,
// and fails only on a runner preempted during the handshake (QB-1223). direct_handshake() can be that
// runner every time: it pauses after each delivery of the paced peer's packets, so the other peer answers
// and acknowledges them after the pause, and every RTT sample of the paced peer spans it, min_rtt with
// them. In the 1-RTT space the other peer reports that wait as ack delay, which is not subtracted when that
// would take a sample below min_rtt (RFC 9002, section 5.3; before the handshake is confirmed ngtcp2 drops
// such a sample). For the client this needs the stateless Retry (on by default): it discards start_client's
// Initial, sent before the first counted delivery, whose sample would otherwise set both smoothed_rtt and
// min_rtt without a pause; without it the ClientPaced check below fails loudly. The other peer's samples do
// not span the pause: the paced peer answers before pausing. ngtcp2 then holds a write of the paced peer
// that follows its previous packet by less than about a tenth of the smoothed RTT, until its timer
// (next_timeout()/on_timeout()) or the first drain past that time. Every test whose assertions wait
// on a write after direct_handshake() runs unpaced and with each peer paced (QuicPacedExchangeTest and
// the suites that combine it with their own parameter); the connection-cap test stays unpaced.
enum class QuicPacedPeer { none, server, client };

namespace {

// Long enough that a held write outlasts the few quick exchanges a test might allow it (Huly QB-1224).
constexpr std::chrono::milliseconds kHandshakePause{20};

// A broken handshake times out in every case that makes one, and at 30 s each the binary would end at
// ctest's limit instead of reporting them: a handshake that follows a timed-out one waits 1 s, several
// times a paced handshake, and says why. The next one that connects clears this.
bool g_direct_handshake_timed_out = false;

// Bring two native backends to `connected` by hand-delivering packets, pacing `paced` (above); collects
// the server child connection id observed on the server's `connected` event. Fails the case on a
// timeout, and when a paced peer's smoothed RTT shows no pause.
// Returns the server child connection id (0 == handshake did not complete).
std::uint64_t
direct_handshake(qb::io::quic::backend &client, qb::io::quic::backend &server, bool &client_connected, QuicPacedPeer paced) {
    std::uint64_t server_connection_id = 0;
    const auto    budget               = g_direct_handshake_timed_out ? std::chrono::milliseconds(1000) : std::chrono::milliseconds(kHang);
    const auto    deadline             = std::chrono::steady_clock::now() + budget;
    // Counted around the whole delivery: a write its timer made due is one of the peer's packets too.
    const auto deliver = [](qb::io::quic::backend &from, qb::io::quic::backend &to, bool paced_side) {
        const auto sent = from.current_stats().packets_sent;
        deliver_ready_quic_packets(from, to);
        if (paced_side && from.current_stats().packets_sent > sent)
            std::this_thread::sleep_for(kHandshakePause);
    };
    while ((!client_connected || server_connection_id == 0) && std::chrono::steady_clock::now() < deadline) {
        deliver(client, server, paced == QuicPacedPeer::client);
        deliver(server, client, paced == QuicPacedPeer::server);
        for (auto const &event : client.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                client_connected = true;
        for (auto const &event : server.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                server_connection_id = event.connection_id;
    }
    if (!client_connected || server_connection_id == 0)
        ADD_FAILURE() << "direct handshake timed out after " << budget.count() << " ms"
                      << (g_direct_handshake_timed_out ? " (a short deadline: the previous one timed out)" : "");
    g_direct_handshake_timed_out = !client_connected || server_connection_id == 0;
    // A pause that no longer reaches an RTT sample (a handshake of another shape) would leave the paced
    // cases testing nothing their unpaced twin does not: they fail instead. Each paced sample spans the
    // pause and load only lengthens it; half the pause is margin. ngtcp2's initial estimate means no sample
    // was taken -- true while the backend keeps ngtcp2's initial_rtt. That the estimate holds writes back
    // is ngtcp2's pacing, which follows the smoothed RTT under the congestion control the backend leaves at
    // ngtcp2's default (CUBIC). The test's own unpaced samples then pull the estimate down by an eighth
    // each: its first writes after the handshake are the most held.
    if (paced != QuicPacedPeer::none && client_connected && server_connection_id != 0) {
        const auto rtt = paced == QuicPacedPeer::server ? server.smoothed_rtt(server_connection_id) : client.smoothed_rtt(0);
        EXPECT_TRUE(rtt.has_value() && *rtt >= kHandshakePause / 2 && *rtt != std::chrono::nanoseconds{NGTCP2_DEFAULT_INITIAL_RTT})
            << "the handshake pause did not reach the paced peer's smoothed RTT ("
            << (rtt ? std::chrono::duration_cast<std::chrono::microseconds>(*rtt).count() : -1) << " us)";
    }
    return server_connection_id;
}

void
deliver_quota_packets(qb::io::quic::backend &client, qb::io::quic::backend &server) {
    deliver_ready_quic_packets(client, server);
    deliver_ready_quic_packets(server, client);
}

bool
wait_for_quota_event(qb::io::quic::backend &client, qb::io::quic::backend &server, qb::io::quic::backend_event::kind kind,
                     std::uint64_t stream_id, bool require_close_control = false) {
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while (std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(client, server);
        bool found = false;
        for (auto const &event : server.drain_events())
            if (event.type == kind && event.stream_id == stream_id)
                found = true;
        // Only the full-close quota owner requests this witness; reset/stop
        // notifications in neighbouring cases are not treated as quota credit.
        if (found && require_close_control) {
            EXPECT_TRUE(server.wants_write()) << "full close credit is hidden before its existing final drain";
        }
        const auto control = deliver_ready_quic_packets(server, client);
        (void) client.drain_events();
        if (found) {
            if (require_close_control) {
                EXPECT_TRUE(control.drained);
                EXPECT_FALSE(control.writable_after) << "MAX_STREAMS/control consumption left readiness sticky";
                EXPECT_EQ(control.expiry_after, server.next_timeout())
                    << "expiry before/after ticks=" << std::to_string(control.expiry_before.time_since_epoch().count()) << "/"
                    << std::to_string(control.expiry_after.time_since_epoch().count());
            }
            return true;
        }
    }
    return false;
}

// Opens a client stream once the server's MAX_STREAMS has renewed a slot. That frame is a write like any
// other: ngtcp2's pacer can hold it longer than a fixed number of exchanges lasts, so they run to a deadline.
bool
open_once_renewed(qb::io::quic::backend &client, qb::io::quic::backend &server, qb::io::quic::stream_direction direction,
                  std::uint64_t &stream_id) {
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while (std::chrono::steady_clock::now() < deadline) {
        deliver_quota_packets(client, server);
        try {
            stream_id = client.open_stream(0, direction);
            return true;
        } catch (std::runtime_error const &) {
            // no slot yet
        }
    }
    return false;
}

std::string
paced_peer_name(QuicPacedPeer paced) {
    return paced == QuicPacedPeer::server ? "ServerPaced" : paced == QuicPacedPeer::client ? "ClientPaced" : "Unpaced";
}

} // namespace

// Each case runs unpaced and with the server's or the client's writes paced (QuicPacedPeer, above).
class QuicPacedExchangeTest : public ::testing::TestWithParam<QuicPacedPeer> {};

INSTANTIATE_TEST_SUITE_P(QuicHandshakeNativeBackend, QuicPacedExchangeTest,
                         ::testing::Values(QuicPacedPeer::none, QuicPacedPeer::server, QuicPacedPeer::client),
                         [](::testing::TestParamInfo<QuicPacedPeer> const &info) { return paced_peer_name(info.param); });

TEST_P(QuicPacedExchangeTest, RemoteStreamQuotaRenewsForBothDirectionsAtOneSlot) {
    ASSERT_TRUE(require_ssl_files());

    for (auto direction : {qb::io::quic::stream_direction::unidirectional, qb::io::quic::stream_direction::bidirectional}) {
        auto                   server = qb::io::quic::make_native_backend();
        auto                   client = qb::io::quic::make_native_backend();
        qb::io::quic::settings limits;
        limits.max_streams_uni  = 1;
        limits.max_streams_bidi = 1;
        server->configure(limits);

        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = ssl_resource_path("cert.pem");
        server_tls.private_key_file = ssl_resource_path("key.pem");
        server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
        bool       client_connected     = false;
        const auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
        ASSERT_TRUE(client_connected);
        ASSERT_NE(server_connection_id, 0u);

        for (int i = 0; i < 4; ++i) {
            std::uint64_t stream_id = 0;
            bool          opened    = false;
            const auto    deadline  = std::chrono::steady_clock::now() + kHang;
            while (!opened && std::chrono::steady_clock::now() < deadline) {
                deliver_quota_packets(*client, *server);
                try {
                    stream_id = client->open_stream(0, direction);
                    opened    = true;
                } catch (std::runtime_error const &) {
                    (void) client->drain_events();
                    (void) server->drain_events();
                }
            }
            ASSERT_TRUE(opened) << "remote stream quota was not renewed at slot " << i;
            EXPECT_THROW((void) client->open_stream(0, direction), std::runtime_error)
                << "the single advertised slot must be exhausted before its full close";
            client->send_stream_data(0, stream_id, std::span<const std::byte>{}, true);
            if (direction == qb::io::quic::stream_direction::bidirectional) {
                ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_started, stream_id));
                server->send_stream_data(server_connection_id, stream_id, std::span<const std::byte>{}, true);
            }
            ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_closed, stream_id, true));
        }
    }
}

TEST_P(QuicPacedExchangeTest, HigherRemoteStreamIdBeforeLowerRenewsExactlyTwoSlots) {
    ASSERT_TRUE(require_ssl_files());
    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    qb::io::quic::settings limits;
    limits.max_streams_uni = 2;
    server->configure(limits);
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
    bool client_connected = false;
    ASSERT_NE(direct_handshake(*client, *server, client_connected, GetParam()), 0u);
    ASSERT_TRUE(client_connected);

    const auto first  = client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    const auto second = client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    ASSERT_EQ(second, first + 4);
    // The higher ID reaches the peer first. The lower ID is materialized only
    // when its own data arrives; it must then trigger stream_open before close.
    client->send_stream_data(0, second, std::span<const std::byte>{}, true);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_closed, second));
    constexpr std::array<std::byte, 1> lower_payload{std::byte{0x61}};
    client->send_stream_data(0, first, lower_payload, false);
    bool       lower_started = false;
    bool       lower_closed  = false;
    const auto deadline      = std::chrono::steady_clock::now() + kHang;
    while (!lower_started && std::chrono::steady_clock::now() < deadline) {
        deliver_quota_packets(*client, *server);
        for (auto const &event : server->drain_events()) {
            if (event.stream_id != first)
                continue;
            lower_started |= event.type == qb::io::quic::backend_event::kind::stream_started;
            lower_closed |= event.type == qb::io::quic::backend_event::kind::stream_closed;
        }
    }
    ASSERT_TRUE(lower_started) << "referencing the lower ID must invoke stream_open";
    EXPECT_FALSE(lower_closed) << "the lower stream remains open until its FIN";
    client->send_stream_data(0, first, std::span<const std::byte>{}, true);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_closed, first));
    std::uint64_t renewed = 0;
    EXPECT_TRUE(open_once_renewed(*client, *server, qb::io::quic::stream_direction::unidirectional, renewed));
    EXPECT_TRUE(open_once_renewed(*client, *server, qb::io::quic::stream_direction::unidirectional, renewed));
    EXPECT_THROW((void) client->open_stream(0, qb::io::quic::stream_direction::unidirectional), std::runtime_error)
        << "both streams invoked stream_open, so their closes must renew exactly two slots";
}

TEST_P(QuicPacedExchangeTest, RemoteStreamQuotaRenewsAfterResetAndStop) {
    ASSERT_TRUE(require_ssl_files());
    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    qb::io::quic::settings limits;
    limits.max_streams_uni = 1;
    server->configure(limits);
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
    bool       client_connected     = false;
    const auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    constexpr std::array<std::byte, 1> payload{std::byte{0x61}};
    const auto                         first = client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    client->send_stream_data(0, first, payload, false);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_started, first));
    client->reset_stream(0, first, 0x123);
    // Native mutations require the explicit packet drain used by endpoint wrappers.
    deliver_quic_packets(*client, *server);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_closed, first));
    std::uint64_t second = 0;
    ASSERT_TRUE(open_once_renewed(*client, *server, qb::io::quic::stream_direction::unidirectional, second))
        << "the reset stream's close must renew its slot";
    client->send_stream_data(0, second, payload, false);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_started, second));
    server->stop_stream(server_connection_id, second, 0x456);
    deliver_quic_packets(*server, *client);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_closed, second));
    std::uint64_t third = 0;
    EXPECT_TRUE(open_once_renewed(*client, *server, qb::io::quic::stream_direction::unidirectional, third))
        << "the stopped stream's close must renew its slot";
}

/**
 * @test The peer's reset of a stream is told as one half first, and the stream's close as whole
 * @brief Huly QB-1283: ngtcp2's close of a stream after any reset or stop carries an application error code,
 *        which the backend reports as `reset` -- the reason alone cannot tell the peer's reset of its own half from the
 *        stream's whole close, and a session held past the first was never told of the second. The backend says it:
 *        the peer's RESET_STREAM closes one half (`one_half`), ngtcp2's close the whole stream -- the peer's
 *        STOP_SENDING reports nothing until then --; a stop of our own read closes one half, and so does the peer's
 *        reset answering it.
 */
TEST_P(QuicPacedExchangeTest, APeersResetClosesOneHalfThenTheStreamClosesWhole) {
    ASSERT_TRUE(require_ssl_files());
    auto                     server = qb::io::quic::make_native_backend();
    auto                     client = qb::io::quic::make_native_backend();
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
    bool       client_connected     = false;
    const auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    constexpr std::array<std::byte, 1> payload{std::byte{0x61}};
    const auto                         stream = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, stream, payload, false);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_started, stream));
    client->reset_stream(0, stream, 0x7); // RESET_STREAM and STOP_SENDING: the peer ends both halves
    std::vector<bool> closes, stops;      // `one_half` of each close the server reports of the stream, and of the second one, in order
    std::uint64_t     second = 0;
    std::string       marks;                   // what the server is given on the streams that mark a full exchange
    std::size_t       acked = 0, answered = 0; // of the marks, by the server; what the client is given on a stream of the server's
    const auto        until = [&](auto const &done) {
        return exchange_until(*client, *server, [&] {
            for (auto const &event : server->drain_events()) {
                if (event.type == qb::io::quic::backend_event::kind::stream_closed && event.stream_id == stream)
                    closes.push_back(event.one_half);
                else if (event.type == qb::io::quic::backend_event::kind::stream_closed && second != 0 && event.stream_id == second)
                    stops.push_back(event.one_half);
                else if (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id > std::max(stream, second))
                    marks.append(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
            }
            for (auto const &event : client->drain_events()) {
                acked += event.type == qb::io::quic::backend_event::kind::stream_data_acked && event.stream_id > std::max(stream, second);
                answered += event.type == qb::io::quic::backend_event::kind::stream_data;
            }
            return done();
        });
    };
    // One more stream's byte, read and acknowledged: what either side had to send before it has arrived, and its answer too. A window
    // on the clock can pass with no exchange at all where the host stops the thread.
    const auto a_full_exchange = [&] {
        const auto before = std::pair{marks.size(), acked};
        client->send_stream_data(0, client->open_stream(0, qb::io::quic::stream_direction::bidirectional), payload, false);
        return until([&] { return marks.size() > before.first && acked > before.second; });
    };
    ASSERT_TRUE(until([&] { return !closes.empty() && !closes.back(); })) << "the server was never told the stream closed whole";
    ASSERT_TRUE(a_full_exchange()) << "the exchange after the close never ended";
    EXPECT_EQ(closes, (std::vector<bool>{true, false}))
        << "the peer's RESET_STREAM closes one half, ngtcp2's close the stream whole, once, last (its STOP_SENDING reports none)";

    second = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, second, payload, false);
    ASSERT_TRUE(wait_for_quota_event(*client, *server, qb::io::quic::backend_event::kind::stream_started, second));
    server->stop_stream(server_connection_id, second, 0x9);
    for (auto const &event : server->drain_events()) // the stop's own report, at once
        if (event.type == qb::io::quic::backend_event::kind::stream_closed && event.stream_id == second)
            stops.push_back(event.one_half);
    ASSERT_FALSE(stops.empty()) << "the stop of our read reported no close";
    // ngtcp2's own report of the stop, then the peer's reset answering it: a byte of the server's behind its STOP_SENDING (ngtcp2 tells
    // that frame's receipt from 1.24.0 on only), then one of the client's behind its answer.
    server->send_stream_data(server_connection_id, server->open_stream(server_connection_id, qb::io::quic::stream_direction::bidirectional),
                             payload, false);
    ASSERT_TRUE(until([&] { return answered > 0; })) << "what the server sent behind its stop never came";
    ASSERT_TRUE(a_full_exchange()) << "the peer's answer never came";
    EXPECT_EQ(std::count(stops.begin(), stops.end(), false), 0)
        << "a close of one half of the stopped stream was told as its whole close, of " << stops.size();
}

/**
 * @test The peer ACKs server stream data, driving acked_stream_data_offset_cb / stream_data_acked
 * @brief After a direct handshake the server sends a bidirectional stream payload; pumping in both
 *        directions delivers the bytes to the client (recv_stream_data_cb -> stream_data event) and
 *        carries the client's ACK back so the server fires acked_stream_data_offset_cb, emitting a
 *        stream_data_acked event whose byte count matches the sent payload. Covers quic.cpp:2420-2446.
 */
TEST_P(QuicPacedExchangeTest, ServerStreamDataIsAckedByPeer) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool client_connected     = false;
    auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    const std::string message = "acked-stream-payload";
    const auto        stream  = server->open_stream(server_connection_id, qb::io::quic::stream_direction::bidirectional);
    server->send_stream_data(server_connection_id, stream,
                             std::span<const std::byte>{reinterpret_cast<const std::byte *>(message.data()), message.size()}, true);

    bool          client_got_data = false;
    bool          server_got_ack  = false;
    std::uint64_t acked_bytes     = 0;
    const auto    deadline        = std::chrono::steady_clock::now() + kHang;
    while ((!client_got_data || !server_got_ack) && std::chrono::steady_clock::now() < deadline) {
        deliver_quic_packets(*client, *server);
        deliver_quic_packets(*server, *client);
        for (auto const &event : client->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data && !event.payload.empty())
                client_got_data = true;
        }
        for (auto const &event : server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data_acked) {
                server_got_ack = true;
                acked_bytes += event.error_code; // src/quic.cpp packs the acked datalen into error_code
            }
        }
    }

    EXPECT_TRUE(client_got_data) << "client never received the server's stream payload";
    ASSERT_TRUE(server_got_ack) << "server never observed the peer ACK (acked_stream_data_offset_cb did not fire)";
    // ACKs may coalesce or arrive in pieces; the cumulative acked datalen must total the sent payload.
    EXPECT_EQ(acked_bytes, message.size());
}

/**
 * @test The peer ACKs a server DATAGRAM, driving ack_datagram_cb / release_inflight_datagram(acked)
 * @brief With DATAGRAM enabled on both ends, the server sends a datagram after the handshake; pumping
 *        delivers it to the client (recv_datagram_cb increments datagrams_received) and carries the
 *        ACK back so the server's ack_datagram_cb runs release_inflight_datagram(acked=true),
 *        incrementing datagrams_acked. Covers quic.cpp:2389-2402 (the acked branch), reached from ack_datagram_cb().
 */
TEST_P(QuicPacedExchangeTest, ServerDatagramIsAckedByPeer) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::quic::settings settings;
    settings.enable_datagrams        = true;
    settings.max_datagram_frame_size = 1200;

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure(settings);
    client->configure(settings);

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool client_connected     = false;
    auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    auto payload = quic_payload();
    server->send_datagram(server_connection_id, std::span<const std::byte>{payload});

    bool       client_got_datagram = false;
    const auto deadline            = std::chrono::steady_clock::now() + kHang;
    while ((!client_got_datagram || server->current_stats().datagrams_acked == 0) && std::chrono::steady_clock::now() < deadline) {
        deliver_quic_packets(*client, *server);
        deliver_quic_packets(*server, *client);
        for (auto const &event : client->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::datagram)
                client_got_datagram = true;
        }
        (void) server->drain_events();
    }

    EXPECT_TRUE(client_got_datagram) << "client never received the server datagram";
    EXPECT_GE(client->current_stats().datagrams_received, 1u);
    EXPECT_GE(server->current_stats().datagrams_acked, 1u) << "server never saw the datagram ACK (ack_datagram_cb did not fire)";
}

namespace quic_handshake_held_datagrams_test {

/// `first` to `last`, in order.
std::vector<int>
from_to(int first, int last) {
    std::vector<int> all;
    for (int i = first; i <= last; ++i)
        all.push_back(i);
    return all;
}

/// A server of the settings given and its client, connected: what the server receives waits in it for a drain of its events.
struct Held {
    std::unique_ptr<qb::io::quic::backend> server = qb::io::quic::make_native_backend(), client = qb::io::quic::make_native_backend();
    bool                                   up = false;

    explicit Held(qb::io::quic::settings settings) {
        settings.enable_datagrams        = true;
        settings.max_datagram_frame_size = 1200;
        qb::io::quic::settings plain;
        plain.enable_datagrams        = true;
        plain.max_datagram_frame_size = 1200;
        server->configure(settings);
        client->configure(plain);
        const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433}, client_endpoint{"127.0.0.1", 54321};
        qb::io::quic::tls_config server_tls, client_tls;
        server_tls.certificate_file = ssl_resource_path("cert.pem");
        server_tls.private_key_file = ssl_resource_path("key.pem");
        client_tls.server_name      = "localhost";
        client_tls.verify_peer      = false;
        server->start_server(server_endpoint, {"h3"}, server_tls);
        client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);
        bool connected = false;
        up             = direct_handshake(*client, *server, connected, QuicPacedPeer::none) != 0 && connected;
    }
    /// DATAGRAMs of 100 octets, `first` to `last` by their first octet, each in a packet of its own: sent, received -- the server
    /// acknowledged them -- and left there.
    bool
    receive(int first, int last) {
        const auto settled = [&] {
            const auto stats = client->current_stats();
            return stats.datagrams_acked + stats.datagrams_lost;
        };
        const auto before = settled();
        for (int i = first; i <= last; ++i) {
            const std::vector<std::byte> payload(100, static_cast<std::byte>(i));
            client->send_datagram(0, payload);
        }
        return exchange_until(*client, *server, [&] { return settled() == before + static_cast<std::uint64_t>(last - first + 1); });
    }
    /// The DATAGRAMs a drain of the server's events tells.
    std::vector<int>
    told() {
        std::vector<int> all;
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::datagram && event.payload.size() == 100)
                all.push_back(static_cast<int>(event.payload[0]));
        return all;
    }
};

} // namespace quic_handshake_held_datagrams_test

/**
 * @test The DATAGRAMs received that no drain takes wait within the bounds of the DATAGRAMs to send, once a read is over
 * @brief An endpoint that cannot list a peer for want of memory drains no event until it can, and reads on: the DATAGRAMs its
 *        connections receive wait in the backend. Those that came with more packets than one read of the endpoint
 *        (`udp_rx_batch_size`) since the first of them are bounded in number and in octets, as those to send are, and past a bound
 *        the newest is dropped, not counted as received; the connection goes on. What one read brings is taken whole, whatever
 *        the bounds, and a bound of 0 is none. Drained, the server takes them again (Huly QB-1400).
 */
TEST(QuicHeldDatagrams, WaitWithinTheBoundsOfThoseToSendOnceAReadIsOver) {
    namespace t = quic_handshake_held_datagrams_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    struct shape {
        char const   *name;
        std::uint64_t read, frames, bytes;
        int           kept; ///< of 40
    };
    for (const shape s :
         {shape{"a bound of 8", 4, 8, 0, 8}, shape{"a bound of 850 octets", 4, 0, 850, 8}, shape{"no bound", 4, 0, 0, 40},
          shape{"one read, a bound of 8", 256, 8, 0, 40}, shape{"a read of no size, a bound of 8", 0, 8, 0, 40}}) {
        SCOPED_TRACE(s.name);
        qb::io::quic::settings settings;
        settings.udp_rx_batch_size           = s.read;
        settings.max_pending_datagram_frames = s.frames;
        settings.max_pending_datagram_bytes  = s.bytes;
        t::Held peers{settings};
        ASSERT_TRUE(peers.up);
        const auto packets = peers.server->current_stats().packets_received;
        ASSERT_TRUE(peers.receive(1, 40)) << "the server did not receive the DATAGRAMs";
        ASSERT_GE(peers.server->current_stats().packets_received, packets + 40) << "several came in one packet: the case proves nothing";
        EXPECT_EQ(peers.server->current_stats().datagrams_received, static_cast<std::uint64_t>(s.kept));
        EXPECT_EQ(peers.told(), t::from_to(1, s.kept));
        for (int round = 0; round < 3; ++round) { // drained as an endpoint does: all told
            ASSERT_TRUE(peers.receive(41 + 4 * round, 44 + 4 * round));
            EXPECT_EQ(peers.told(), t::from_to(41 + 4 * round, 44 + 4 * round));
        }
    }
}

enum class QuicTxCredit { stream, connection };

class QuicCreditBlockedHeadTest : public ::testing::TestWithParam<std::tuple<QuicTxCredit, QuicPacedPeer>> {};

/**
 * @test A head stream without flow-control credit holds back neither other work nor the writer
 * @brief The server advertises 16 bytes of credit: per stream, or for the whole connection. The client
 *        queues 64 bytes on a head stream, then 6 bytes on a second stream and a DATAGRAM. The head sends
 *        its 16 bytes and stops; the DATAGRAM (never flow controlled) must still arrive, and with
 *        per-stream credit so must the second stream's bytes. Once only refused data is left, the client
 *        must not report itself writable: a writer attempt would produce nothing until credit arrives,
 *        and an endpoint would keep EV_WRITE armed on it. When the server grants credit, the rest of
 *        the head and the second stream follow (Huly QB-333: the writer only ever tried the head chunk,
 *        broke out on its refusal, and wants_write() stayed true while any data was queued).
 */
TEST_P(QuicCreditBlockedHeadTest, BlockedHeadLeavesOtherWorkSendableAndTheWriterIdle) {
    ASSERT_TRUE(require_ssl_files());

    const bool             per_stream = std::get<0>(GetParam()) == QuicTxCredit::stream;
    qb::io::quic::settings server_settings;
    qb::io::quic::settings client_settings;
    server_settings.enable_datagrams = client_settings.enable_datagrams = true;
    server_settings.max_datagram_frame_size = client_settings.max_datagram_frame_size = 1200;
    if (per_stream)
        server_settings.max_stream_data_bidi_remote = 16;
    else
        server_settings.connection_recv_window = 16;

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure(server_settings);
    client->configure(client_settings);
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
    bool       client_connected     = false;
    const auto server_connection_id = direct_handshake(*client, *server, client_connected, std::get<1>(GetParam()));
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    const auto bytes = [](std::string const &text) {
        return std::span<const std::byte>{reinterpret_cast<const std::byte *>(text.data()), text.size()};
    };
    const std::string head_payload(64, 'h');
    const std::string other_payload = "other!";
    const auto        head          = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, head, bytes(head_payload), false);
    const auto other = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, other, bytes(other_payload), false);
    client->send_datagram(0, bytes("dgram"));

    std::size_t head_bytes  = 0;
    std::size_t other_bytes = 0;
    std::size_t stray_bytes = 0;
    std::string datagrams;
    const auto  pump = [&](auto &&done) {
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            deliver_ready_quic_packets(*client, *server);
            deliver_ready_quic_packets(*server, *client);
            (void) client->drain_events();
            for (auto const &event : server->drain_events()) {
                if (event.type == qb::io::quic::backend_event::kind::stream_data)
                    (event.stream_id == head ? head_bytes : event.stream_id == other ? other_bytes : stray_bytes) += event.payload.size();
                else if (event.type == qb::io::quic::backend_event::kind::datagram)
                    datagrams.append(reinterpret_cast<const char *>(event.payload.data()), event.payload.size());
            }
        }
    };

    pump([&] { return head_bytes == 16 && datagrams == "dgram" && (!per_stream || other_bytes == other_payload.size()); });
    EXPECT_EQ(head_bytes, 16u) << "the head sends exactly its credit";
    EXPECT_EQ(datagrams, "dgram") << "a DATAGRAM must not wait behind a stream without credit";
    EXPECT_EQ(other_bytes, per_stream ? other_payload.size() : 0u) << "another stream with credit must not wait behind the head";

    // Drain the attempt the last read made due: then only refused data is left, and only a read, a
    // credit grant or the SDK timer (next_timeout) can make another attempt due.
    deliver_quic_packets(*client, *server);
    EXPECT_FALSE(client->wants_write()) << "data refused for lack of credit must not keep the writer due";

    server->extend_stream_credit(server_connection_id, head, head_payload.size());
    pump([&] { return head_bytes == head_payload.size() && other_bytes == other_payload.size(); });
    EXPECT_EQ(head_bytes, head_payload.size()) << "credit must resume the head stream";
    EXPECT_EQ(other_bytes, other_payload.size());
    EXPECT_EQ(stray_bytes, 0u);
}

INSTANTIATE_TEST_SUITE_P(QuicHandshakeNativeBackend, QuicCreditBlockedHeadTest,
                         ::testing::Combine(::testing::Values(QuicTxCredit::stream, QuicTxCredit::connection),
                                            ::testing::Values(QuicPacedPeer::none, QuicPacedPeer::server, QuicPacedPeer::client)),
                         [](::testing::TestParamInfo<std::tuple<QuicTxCredit, QuicPacedPeer>> const &info) {
                             return (std::get<0>(info.param) == QuicTxCredit::stream ? std::string{"StreamCredit"}
                                                                                     : std::string{"ConnectionCredit"})
                                    + paced_peer_name(std::get<1>(info.param));
                         });

namespace quic_handshake_credit_test {

// A connected native client/server pair whose server grants `stream_window` bytes per client stream and
// `connection_window` bytes per connection, with a pump that collects the server's bytes per stream.
struct CreditPair {
    std::unique_ptr<qb::io::quic::backend>   server        = qb::io::quic::make_native_backend();
    std::unique_ptr<qb::io::quic::backend>   client        = qb::io::quic::make_native_backend();
    std::uint64_t                            connection_id = 0;
    std::map<std::uint64_t, std::string>     received;
    std::vector<qb::io::quic::backend_event> client_events, server_events; // the server's but its streams' data

    CreditPair(std::uint64_t stream_window, std::uint64_t connection_window, QuicPacedPeer paced, qb::io::quic::settings client_settings = {}) {
        qb::io::quic::settings server_settings;
        server_settings.max_stream_data_bidi_remote = stream_window;
        server_settings.connection_recv_window      = connection_window;
        server->configure(server_settings);
        client->configure(client_settings);
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = ssl_resource_path("cert.pem");
        server_tls.private_key_file = ssl_resource_path("key.pem");
        server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        client->start_client(qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
        bool client_connected = false;
        connection_id         = direct_handshake(*client, *server, client_connected, paced);
    }

    void
    send(std::uint64_t stream, std::string const &text) {
        client->send_stream_data(0, stream, std::span<const std::byte>{reinterpret_cast<const std::byte *>(text.data()), text.size()}, false);
    }

    void
    step() {
        deliver_ready_quic_packets(*client, *server);
        deliver_ready_quic_packets(*server, *client);
        for (auto &event : client->drain_events())
            client_events.push_back(std::move(event));
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::stream_data)
                received[event.stream_id].append(reinterpret_cast<const char *>(event.payload.data()), event.payload.size());
            else
                server_events.push_back(event);
    }

    // Whether the server was told the `kind` of `stream`.
    bool
    server_told(qb::io::quic::backend_event::kind kind, std::uint64_t stream) {
        return pump([&] {
            return std::any_of(server_events.begin(), server_events.end(),
                               [&](auto const &event) { return event.type == kind && event.stream_id == stream; });
        });
    }

    // Until all the client can send has arrived: it has nothing to write, and no deadline within a round trip, which the instant of a write
    // its pacing holds back always is. What the credits hold back is no write to make.
    bool
    all_it_can_send() {
        for (const auto give_up = std::chrono::steady_clock::now() + kHang; std::chrono::steady_clock::now() < give_up;) {
            step();
            const std::chrono::microseconds round_trip{client->current_stats().smoothed_rtt_us};
            if (!client->wants_write() && client->next_timeout() > std::chrono::steady_clock::now() + round_trip) {
                step();
                return true;
            }
        }
        return false;
    }

    template <typename Done>
    bool
    pump(Done &&done) {
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (!done() && std::chrono::steady_clock::now() < deadline)
            step();
        return done();
    }
};

} // namespace quic_handshake_credit_test

/**
 * @test A stream refused for its own credit with another stream queued behind it parks, in order
 * @brief The server grants 16 bytes per stream and 17 for the whole connection. A grant stream takes 1
 *        byte and the head 16, which spends both credits at once: the next attempt is refused for the
 *        CONNECTION and nothing is parked, so a second stream's 6 bytes queue behind the head. Crediting
 *        the grant stream returns connection credit only: the head is now refused for its OWN credit
 *        with the second stream behind it, so parking moves the head out from in front of it and the
 *        second stream's bytes go out at once. Bytes sent on the parked head wait behind its refused
 *        ones; once the head is credited, all of them arrive in order (Huly QB-333).
 */
TEST_P(QuicPacedExchangeTest, CreditBlockedStreamParksBehindQueuedWorkInOrder) {
    ASSERT_TRUE(require_ssl_files());
    quic_handshake_credit_test::CreditPair pair{16, 17, GetParam()};
    ASSERT_NE(pair.connection_id, 0u);
    auto &received = pair.received;

    const auto grant = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.send(grant, "g");
    ASSERT_TRUE(pair.pump([&] { return received[grant] == "g"; }));

    const std::string head_payload(64, 'h');
    const auto        head = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.send(head, head_payload);
    ASSERT_TRUE(pair.pump([&] { return received[head].size() == 16; })) << "16 bytes of stream (and connection) credit";
    const auto other = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.send(other, "other!");
    ASSERT_TRUE(pair.all_it_can_send()) << "the client never ran out of what it can send";
    EXPECT_TRUE(received[other].empty()) << "no connection credit is left for the second stream";

    pair.server->extend_stream_credit(pair.connection_id, grant, 8);
    ASSERT_TRUE(pair.pump([&] { return received[other] == "other!"; }))
        << "the returned connection credit must reach the second stream past the head refused for its own credit";
    EXPECT_EQ(received[head].size(), 16u);

    pair.send(head, "TAIL");
    ASSERT_TRUE(pair.all_it_can_send()) << "the client never ran out of what it can send";
    EXPECT_EQ(received[head].size(), 16u) << "bytes sent on a parked stream wait behind its refused ones";

    pair.server->extend_stream_credit(pair.connection_id, head, head_payload.size());
    ASSERT_TRUE(pair.pump([&] { return received[head].size() == head_payload.size() + 4; }));
    EXPECT_EQ(received[head], head_payload + "TAIL") << "the parked stream must resume in order";
    for (auto const &event : pair.client_events)
        EXPECT_NE(event.type, qb::io::quic::backend_event::kind::connection_closed) << event.text;
}

/**
 * @test Resetting a stream parked for lack of credit releases its queued data from the send caps
 * @brief The client may queue 3 frames. A stream refused for its own credit is parked with its first
 *        chunk and two more; a reset must drop all three from the queue accounting, so three new frames
 *        on another stream are accepted (no buffer_overflow close) and delivered (Huly QB-333).
 */
TEST_P(QuicPacedExchangeTest, ResetOfACreditBlockedStreamReleasesItsQueuedData) {
    ASSERT_TRUE(require_ssl_files());
    qb::io::quic::settings client_settings;
    client_settings.max_pending_stream_frames = 3;
    quic_handshake_credit_test::CreditPair pair{16, 1024 * 1024, GetParam(), client_settings};
    ASSERT_NE(pair.connection_id, 0u);
    auto &received = pair.received;

    const auto head = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.send(head, std::string(64, 'h'));
    ASSERT_TRUE(pair.pump([&] { return received[head].size() == 16; }));
    pair.send(head, "more");
    pair.send(head, "most");
    pair.client->reset_stream(0, head, 0x7);
    qb::io::test::deliver_quic_packets(*pair.client, *pair.server); // the drain an endpoint makes after the call: a reset queues no packet
    ASSERT_TRUE(pair.server_told(qb::io::quic::backend_event::kind::stream_closed, head)) << "the reset never arrived";

    const auto next = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.send(next, "a");
    pair.send(next, "b");
    pair.send(next, "c");
    ASSERT_TRUE(pair.pump([&] { return received[next] == "abc"; })) << "the reset stream's frames must no longer count against the cap";
    for (auto const &event : pair.client_events)
        EXPECT_NE(event.connection_reason, qb::io::quic::disconnect_reason::buffer_overflow) << event.text;
    EXPECT_EQ(received[head].size(), 16u) << "nothing of the reset stream may be sent after the reset";
}

class QuicStreamResetTest : public ::testing::TestWithParam<std::tuple<std::uint64_t, QuicPacedPeer>> {};

/**
 * @test The peer observes a RESET_STREAM frame, and both full closes keep it a reset
 * @brief The server opens a stream, sends data, then resets it; pumping carries the RESET_STREAM frame
 *        to the client whose stream_reset_cb fires and queues a stream_closed event with
 *        stream_close_reason::reset and the application error code. Pumping on until ngtcp2 closes the
 *        stream on BOTH peers, each stream_close_cb must report reset with that code and neither may
 *        synthesise a FIN nobody sent. Application error code 0 is a valid reset code: ngtcp2 flags it
 *        as set, and it must not read as a clean finish (Huly QB-335; the 0x42 case is the control).
 */
TEST_P(QuicStreamResetTest, PeerObservesStreamResetFromServer) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool client_connected     = false;
    auto server_connection_id = direct_handshake(*client, *server, client_connected, std::get<1>(GetParam()));
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    const std::string message = "to-be-reset";
    const auto        stream  = server->open_stream(server_connection_id, qb::io::quic::stream_direction::bidirectional);
    server->send_stream_data(server_connection_id, stream,
                             std::span<const std::byte>{reinterpret_cast<const std::byte *>(message.data()), message.size()}, false);

    // Let the stream be created on the peer before resetting it.
    bool       client_saw_stream = false;
    const auto open_deadline     = std::chrono::steady_clock::now() + kHang;
    while (!client_saw_stream && std::chrono::steady_clock::now() < open_deadline) {
        deliver_quic_packets(*client, *server);
        deliver_quic_packets(*server, *client);
        for (auto const &event : client->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::stream_started || event.type == qb::io::quic::backend_event::kind::stream_data)
                client_saw_stream = true;
        (void) server->drain_events();
    }
    ASSERT_TRUE(client_saw_stream) << "peer never saw the server stream open";

    const std::uint64_t code = std::get<0>(GetParam());
    server->reset_stream(server_connection_id, stream, code);

    // stream_reset_cb's event carries a text; stream_close_cb's, the full close, carries none; the whole close a call
    // of ours tells at the call carries "stream reset" -- and is the last of that stream told (Huly QB-1284).
    struct Observed {
        bool                              peer_reset      = false;
        std::uint64_t                     peer_reset_code = ~std::uint64_t{0};
        bool                              closed          = false;
        int                               closes          = 0;
        qb::io::quic::stream_close_reason close_reason    = qb::io::quic::stream_close_reason::none;
        std::uint64_t                     close_code      = ~std::uint64_t{0};
        int                               fins            = 0;
    };
    const auto observe = [stream](qb::io::quic::backend &backend, Observed &seen) {
        for (auto const &event : backend.drain_events()) {
            if (event.stream_id != stream)
                continue;
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.error_code == 1)
                ++seen.fins;
            if (event.type != qb::io::quic::backend_event::kind::stream_closed)
                continue;
            if (event.text == "stream reset by peer") {
                seen.peer_reset      = true;
                seen.peer_reset_code = event.error_code;
            } else if (event.text.empty() || event.text == "stream reset") {
                seen.closed       = true;
                seen.close_reason = event.stream_reason;
                seen.close_code   = event.error_code;
                ++seen.closes;
            }
        }
    };
    Observed   client_seen;
    Observed   server_seen;
    const auto reset_deadline = std::chrono::steady_clock::now() + kHang;
    while ((!client_seen.closed || !server_seen.closed) && std::chrono::steady_clock::now() < reset_deadline) {
        deliver_ready_quic_packets(*server, *client);
        deliver_ready_quic_packets(*client, *server);
        observe(*client, client_seen);
        observe(*server, server_seen);
    }

    ASSERT_TRUE(client_seen.peer_reset) << "peer never observed the RESET_STREAM (stream_reset_cb did not fire)";
    EXPECT_EQ(client_seen.peer_reset_code, code);
    ASSERT_TRUE(client_seen.closed) << "the client never fully closed the reset stream";
    EXPECT_EQ(client_seen.close_reason, qb::io::quic::stream_close_reason::reset) << "a reset must not close as finished";
    EXPECT_EQ(client_seen.close_code, code);
    EXPECT_EQ(client_seen.fins, 0) << "the server never sent a FIN: none may be synthesised";
    ASSERT_TRUE(server_seen.closed) << "the server never fully closed the stream it reset";
    EXPECT_EQ(server_seen.close_reason, qb::io::quic::stream_close_reason::reset);
    EXPECT_EQ(server_seen.close_code, code);
    EXPECT_EQ(server_seen.closes, 1) << "the server's own reset told its whole close again when ngtcp2 closed the stream";
    EXPECT_EQ(server_seen.fins, 0);
}

INSTANTIATE_TEST_SUITE_P(QuicHandshakeNativeBackend, QuicStreamResetTest,
                         ::testing::Combine(::testing::Values(std::uint64_t{0x42}, std::uint64_t{0}),
                                            ::testing::Values(QuicPacedPeer::none, QuicPacedPeer::server, QuicPacedPeer::client)),
                         [](::testing::TestParamInfo<std::tuple<std::uint64_t, QuicPacedPeer>> const &info) {
                             return (std::get<0>(info.param) == 0 ? std::string{"ApplicationCodeZero"} : std::string{"ApplicationCode0x42"})
                                    + paced_peer_name(std::get<1>(info.param));
                         });

/**
 * @test A malformed UDP datagram against a started parent server is rejected, not accepted
 * @brief The parent rejects this malformed datagram while decoding its connection ID/version in
 *        find_or_accept_server_connection, before creating a child. The test checks zero active
 *        connections and no connected event, then verifies that closing the parent still emits
 *        application_close. It does not require a child handshake_failed event.
 */
TEST(QuicHandshakeNativeBackend, MalformedInitialDatagramIsRejectedByServer) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    auto                     server = qb::io::quic::make_native_backend();
    const qb::io::endpoint   local{"127.0.0.1", 0};
    const qb::io::endpoint   remote{"127.0.0.1", 4433};
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(local, {"h3"}, tls);

    // This 64-byte long-header-shaped payload carries an unsupported QUIC version.
    // The parent's CID/version checks reject it before any child connection or handshake is created.
    std::array<std::byte, 64> junk{};
    junk[0] = std::byte{0xC0}; // long header form bit set, but no valid QUIC initial follows
    for (std::size_t i = 1; i < junk.size(); ++i)
        junk[i] = static_cast<std::byte>(i);

    qb::io::quic::packet_view bad_initial{remote, local, std::span<const std::byte>{junk.data(), junk.size()}};
    server->on_udp_datagram(bad_initial);

    // The parent must not have admitted a connection, and the rejection surfaces no connected event.
    EXPECT_EQ(server->current_stats().active_connections, 0u);
    bool saw_connected = false;
    for (auto const &event : server->drain_events())
        if (event.type == qb::io::quic::backend_event::kind::connected)
            saw_connected = true;
    EXPECT_FALSE(saw_connected) << "a malformed initial must never produce a connected event";

    // The parent remains usable: a clean close still emits the typed application_close.
    server->close(7, "after rejecting junk");
    auto events = server->drain_events();
    auto closed = std::find_if(events.begin(), events.end(),
                               [](auto const &event) { return event.type == qb::io::quic::backend_event::kind::connection_closed; });
    ASSERT_NE(closed, events.end());
    EXPECT_EQ(closed->connection_reason, qb::io::quic::disconnect_reason::application_close);
    EXPECT_EQ(closed->error_code, 7u);
}

/**
 * @test The server observes its own STOP_SENDING when it stops reading a stream.
 * @brief The client opens a bidirectional stream and writes. The server stops reading it via stop_stream()
 *        (quic.cpp:955-973). The backend queues the local close event synchronously with the application error.
 *        The callback table (quic.cpp:1774-1778) leaves the local notification to that call. Where available,
 *        recv_stop_sending reports the peer's receipt separately. This test checks the server's event.
 */
TEST_P(QuicPacedExchangeTest, ServerObservesStopSendingWhenItStopsReading) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool client_connected     = false;
    auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    // Client opens a stream and sends data so the server learns a routable stream id.
    const std::string message = "client-writes";
    const auto        stream  = client->open_stream(qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, stream, std::span<const std::byte>{reinterpret_cast<const std::byte *>(message.data()), message.size()}, false);

    std::uint64_t server_stream_id = 0;
    bool          server_saw_data  = false;
    const auto    open_deadline    = std::chrono::steady_clock::now() + kHang;
    while (!server_saw_data && std::chrono::steady_clock::now() < open_deadline) {
        deliver_quic_packets(*client, *server);
        deliver_quic_packets(*server, *client);
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::stream_data && !event.payload.empty()) {
                server_saw_data  = true;
                server_stream_id = event.stream_id;
            }
        (void) client->drain_events();
    }
    ASSERT_TRUE(server_saw_data) << "server never received the client stream data";
    EXPECT_EQ(server_stream_id, stream);

    constexpr std::uint64_t app_error = 0x9;
    server->stop_stream(server_connection_id, server_stream_id, app_error);

    // stop_stream() queues the server's event (quic.cpp:968-969). The local callback is deliberately
    // absent (quic.cpp:1774). Bound the wait for the server to report the application error.
    int                               server_stop_sending_count = 0;
    qb::io::quic::stream_close_reason observed_reason           = qb::io::quic::stream_close_reason::none;
    std::uint64_t                     observed_error            = 0;
    const auto                        stop_deadline             = std::chrono::steady_clock::now() + kHang;
    while (server_stop_sending_count == 0 && std::chrono::steady_clock::now() < stop_deadline) {
        for (auto const &event : server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_closed
                && event.stream_reason == qb::io::quic::stream_close_reason::stop_sending) {
                ++server_stop_sending_count;
                observed_reason = event.stream_reason;
                observed_error  = event.error_code;
            }
        }
        deliver_quic_packets(*server, *client);
        deliver_quic_packets(*client, *server);
        (void) client->drain_events();
    }

    ASSERT_GT(server_stop_sending_count, 0) << "server never observed its own STOP_SENDING";
    EXPECT_EQ(observed_reason, qb::io::quic::stream_close_reason::stop_sending);
    EXPECT_EQ(observed_error, app_error) << "stop_sending must carry the application error code passed to stop_stream";
    EXPECT_EQ(server_stream_id, stream);
}

/**
 * @test A server at its connection cap silently drops a second client's initial without a server DoS
 * @brief The parent server is configured with max_connections == 1. A first client completes the
 *        two-backend handshake (one admitted connection). A SECOND client, with a distinct local
 *        endpoint and connection id, then drives its own initial datagrams at the parent; every one hits
 *        the connection-cap arm of accept_new_server_connection which DROPS the
 *        datagram — it must NOT queue_close_event on the parent (that would shut the whole listener down
 *        via the sentinel connection_id 0). So: the second client never reaches `connected`, the server
 *        keeps exactly one active connection, the server emits no parent connection_closed event, and the
 *        first connection stays usable (a clean close still surfaces the typed application_close).
 */
TEST(QuicHandshakeNativeBackend, ServerAtConnectionCapDropsSecondClientWithoutSelfClosing) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::quic::settings server_settings;
    server_settings.max_connections = 1;

    auto server = qb::io::quic::make_native_backend();
    server->configure(server_settings);

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint first_endpoint{"127.0.0.1", 54321};
    const qb::io::endpoint second_endpoint{"127.0.0.1", 54322};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;

    auto first = qb::io::quic::make_native_backend();
    first->start_client(first_endpoint, server_endpoint, {"h3"}, client_tls);

    bool first_connected = false;
    // No assertion waits on a write over the admitted connection after its handshake -- the pump below
    // only keeps it serviced, and the parent close is local: unpaced.
    auto first_connection_id = direct_handshake(*first, *server, first_connected, QuicPacedPeer::none);
    ASSERT_TRUE(first_connected) << "the first client must connect to fill the single connection slot";
    ASSERT_NE(first_connection_id, 0u);
    EXPECT_EQ(server->current_stats().active_connections, 1u);

    // A second, distinct client now contends for a slot the cap forbids: its first flight, then its first probe, about a second on, and
    // fifty exchanges after it, where an admission takes three. The parent must keep dropping its initials and never admit it.
    auto second = qb::io::quic::make_native_backend();
    second->start_client(second_endpoint, server_endpoint, {"h3"}, client_tls);

    ASSERT_TRUE(deliver_all(*second, *server)) << "the second client's first flight never left";
    const auto sent_before        = second->current_stats().packets_sent;
    bool       second_connected   = false;
    bool       server_self_closed = false;
    int        after_its_probe    = 0;
    const auto deadline           = std::chrono::steady_clock::now() + kHang;
    while (!second_connected && after_its_probe < 50 && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(*second, *server);
        after_its_probe += second->current_stats().packets_sent > sent_before ? 1 : 0;
        deliver_quic_packets(*server, *second);
        // Keep the admitted first connection serviced so it does not idle out under the pump.
        deliver_quic_packets(*first, *server);
        deliver_quic_packets(*server, *first);
        for (auto const &event : second->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                second_connected = true;
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id == 0)
                server_self_closed = true;
        (void) first->drain_events();
    }

    EXPECT_FALSE(second_connected) << "a server at its connection cap must not admit a second client";
    EXPECT_TRUE(second_connected || after_its_probe == 50) << "the second client never tried again: the case proves less than it says";
    EXPECT_FALSE(server_self_closed) << "the cap-drop must NOT close the whole listener (sentinel connection_id 0)";
    EXPECT_EQ(server->current_stats().active_connections, 1u) << "the cap holds the server at exactly one connection";

    // The first (admitted) connection is still routable: a clean parent close emits the typed event.
    server->close(13, "cap test done");
    auto events = server->drain_events();
    auto closed = std::find_if(events.begin(), events.end(),
                               [](auto const &event) { return event.type == qb::io::quic::backend_event::kind::connection_closed; });
    ASSERT_NE(closed, events.end());
    EXPECT_EQ(closed->connection_reason, qb::io::quic::disconnect_reason::application_close);
    EXPECT_EQ(closed->error_code, 13u);
}

/**
 * @test A clean stream close synthesises a trailing FIN on the LOCAL endpoint's un-FIN'd read half
 * @brief The server opens a bidirectional stream, writes a payload, then FINs its write half with a
 *        zero-length final frame. The client receives that FIN through recv_stream_data_cb (so the
 *        CLIENT records `_stream_fin_seen` and is barred from synthesising) and replies with a bare
 *        zero-length FIN of its own. ngtcp2 delivers the client's zero-length FIN to the SERVER without
 *        any recv_stream_data_cb call, so the server's `_stream_fin_seen[id]` stays false; when ngtcp2
 *        fully closes the stream without NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET, the server's
 *        stream_close_cb synthesises a trailing stream_data carrying error_code == 1 (the FIN
 *        marker, empty payload), runs erase_queued_stream_data / _next_stream_offsets cleanup,
 *        then queues stream_closed(finished). A numeric app_error_code of zero alone is not the gate.
 *
 * SEMANTICS — like STOP_SENDING earlier in this file, the FIN-synthesis is a LOCAL teardown artefact:
 * it fires on the endpoint that sent a FIN and never received an inbound data+FIN (here the SERVER),
 * NOT on the peer. The original form of this test wrongly expected the CLIENT to synthesise after a
 * graceful CONNECTION close — doubly wrong, because (a) a connection close transitions ngtcp2 to
 * draining and never fires per-stream stream_close_cb (only a connection_closed event is produced on
 * each side), and (b) the client learned the FIN through recv_stream_data_cb and therefore suppresses
 * synthesis. This corrected form observes the synthesis on the SERVER and asserts the client does NOT
 * synthesise.
 *
 * Determinism: bounded two-backend pumps that FAIL LOUD on a deadline; no event loop, and no sleep but the
 * paced handshake's.
 */
TEST_P(QuicPacedExchangeTest, CleanStreamCloseSynthesisesFinOnLocalUnFinnedReadHalf) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();

    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool client_connected     = false;
    auto server_connection_id = direct_handshake(*client, *server, client_connected, GetParam());
    ASSERT_TRUE(client_connected);
    ASSERT_NE(server_connection_id, 0u);

    // Server opens a bidi stream and writes a payload, then FINs its write half with a zero-length
    // final frame. The server's read half is never fed an inbound data+FIN (the client only replies
    // with a bare zero-length FIN), so the server's _stream_fin_seen[id] stays false and its
    // stream_close_cb takes the SYNTHESIS arm when the stream is fully torn down.
    const std::string message = "fin-payload";
    const auto        stream  = server->open_stream(server_connection_id, qb::io::quic::stream_direction::bidirectional);
    server->send_stream_data(server_connection_id, stream,
                             std::span<const std::byte>{reinterpret_cast<const std::byte *>(message.data()), message.size()}, false);

    // Let the payload land on the peer first (so the stream exists there).
    bool       client_got_payload = false;
    const auto open_deadline      = std::chrono::steady_clock::now() + kHang;
    while (!client_got_payload && std::chrono::steady_clock::now() < open_deadline) {
        deliver_quic_packets(*client, *server);
        deliver_quic_packets(*server, *client);
        for (auto const &event : client->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::stream_data && !event.payload.empty()
                && event.error_code == 0) // a non-FIN data frame
                client_got_payload = true;
        (void) server->drain_events();
    }
    ASSERT_TRUE(client_got_payload) << "client never received the server's stream payload";

    // Clean bidirectional close. The server FINs its write half (zero-length final frame); the client
    // receives that FIN through recv_stream_data_cb (so the CLIENT records _stream_fin_seen and will
    // NOT synthesise), then FINs its own half with a bare zero-length frame. ngtcp2 delivers the
    // client's zero-length FIN to the server WITHOUT a recv_stream_data_cb call, so the server's
    // _stream_fin_seen stays false: stream_close_cb without NGTCP2_STREAM_CLOSE_FLAG_APP_ERROR_CODE_SET
    // then takes the synthesis arm and emits a trailing FIN-marked stream_data (error_code == 1,
    // empty payload) followed by stream_closed(finished). Numeric app_error_code alone is not the gate.
    //
    // SEMANTICS — like stop_sending/STOP_SENDING earlier in this file, the FIN-synthesis is a LOCAL
    // teardown artefact: it fires on the endpoint that sent a FIN and never received an inbound data+FIN
    // (here the SERVER), NOT on the peer. A peer that learned the FIN via recv_stream_data_cb (the
    // CLIENT) suppresses synthesis and only observes stream_closed(finished). A graceful CONNECTION
    // close does NOT reach this arm at all: ngtcp2 transitions the connection to draining and never
    // fires per-stream stream_close_cb, so only a connection_closed event is produced on each side.
    server->send_stream_data(server_connection_id, stream, std::span<const std::byte>{}, true);

    // Let the server's FIN reach the client (so the client's read half completes via recv_stream_data_cb,
    // recording _stream_fin_seen on the client) before the client closes its own write half.
    const auto server_fin_deadline = std::chrono::steady_clock::now() + kHang;
    bool       client_received_fin = false;
    while (!client_received_fin && std::chrono::steady_clock::now() < server_fin_deadline) {
        deliver_quic_packets(*server, *client);
        deliver_quic_packets(*client, *server);
        for (auto const &event : client->drain_events()) {
            // The client learns the FIN as real stream data (error_code == 1 via recv_stream_data_cb).
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.error_code == 1)
                client_received_fin = true;
        }
        (void) server->drain_events();
    }
    ASSERT_TRUE(client_received_fin) << "client never received the server's FIN as stream data";

    // Client FINs its own half (bare zero-length frame). Both halves are now closing, so the stream
    // fully closes on both endpoints and ngtcp2 fires stream_close_cb on each side.
    client->send_stream_data(0, stream, std::span<const std::byte>{}, true); // the client's own connection: id 0

    bool       server_saw_synthetic_fin    = false;
    bool       server_saw_finished         = false;
    bool       synthetic_fin_payload_empty = true;
    bool       client_saw_finished         = false;
    bool       client_synthesised          = false;
    const auto close_deadline              = std::chrono::steady_clock::now() + kHang;
    while ((!server_saw_synthetic_fin || !server_saw_finished || !client_saw_finished) && std::chrono::steady_clock::now() < close_deadline) {
        deliver_quic_packets(*client, *server);
        deliver_quic_packets(*server, *client);
        for (auto const &event : server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.error_code == 1) {
                server_saw_synthetic_fin    = true;
                synthetic_fin_payload_empty = event.payload.empty();
            }
            if (event.type == qb::io::quic::backend_event::kind::stream_closed
                && event.stream_reason == qb::io::quic::stream_close_reason::finished)
                server_saw_finished = true;
        }
        for (auto const &event : client->drain_events()) {
            // The client already recorded the inbound FIN, so its stream_close_cb must NOT synthesise.
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.error_code == 1)
                client_synthesised = true;
            if (event.type == qb::io::quic::backend_event::kind::stream_closed
                && event.stream_reason == qb::io::quic::stream_close_reason::finished)
                client_saw_finished = true;
        }
    }

    EXPECT_TRUE(server_saw_synthetic_fin)
        << "the local FIN-and-clean-close of an un-FIN'd read half must synthesise a trailing FIN-marked stream_data (error_code == 1)";
    EXPECT_TRUE(synthetic_fin_payload_empty) << "the synthesised FIN event must carry an empty payload";
    EXPECT_TRUE(server_saw_finished) << "the gracefully torn-down stream must also produce stream_closed(finished)";
    EXPECT_TRUE(client_saw_finished) << "the peer (which learned the FIN through recv_stream_data_cb) must observe stream_closed(finished)";
    EXPECT_FALSE(client_synthesised) << "the peer must NOT synthesise a FIN: it already received one via recv_stream_data_cb";
}

enum class QuicReadHalfAction { none, local_stop, peer_reset };

class QuicReadHalfRetransmissionTest : public ::testing::TestWithParam<std::tuple<QuicReadHalfAction, QuicPacedPeer>> {};

/**
 * @test A lost packet is retransmitted intact after a local read stop or a peer write reset
 * @brief The open-read case is the packet-loss control. The two read-end cases must keep
 *        unacknowledged TX storage alive until ngtcp2 retransmits and acknowledges it. ngtcp2 paces
 *        both peers, so no write is expected on the wire at once: the opener is pumped to a deadline,
 *        the payload's packet -- the one dropped -- is taken at the server's next_timeout() once in
 *        flight, and the peer's RESET_STREAM at the client's.
 */
TEST_P(QuicReadHalfRetransmissionTest, UnackedBidiWriteSurvivesPacketLoss) {
    ASSERT_TRUE(require_ssl_files());

    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};

    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = ssl_resource_path("cert.pem");
    server_tls.private_key_file = ssl_resource_path("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);

    bool       client_connected = false;
    const auto connection_id    = direct_handshake(*client, *server, client_connected, std::get<1>(GetParam()));
    ASSERT_TRUE(client_connected);
    ASSERT_NE(connection_id, 0u);

    const auto        stream = client->open_stream(qb::io::quic::stream_direction::bidirectional);
    const std::string opener = "open";
    client->send_stream_data(0, stream, std::span<const std::byte>{reinterpret_cast<const std::byte *>(opener.data()), opener.size()}, false);
    // Pumped to a deadline, not for a number of rounds: the client's pacer can hold the opener behind its
    // last handshake packet, and each drain offers it to ngtcp2 again at the current time. A deadline would
    // also outlast a dropped opener's retransmission, so every datagram handed to the server is counted
    // against the ones it read.
    bool          server_saw_opener = false;
    std::uint64_t client_datagrams  = 0;
    const auto    server_read_from  = server->current_stats().packets_received;
    const auto    opener_deadline   = std::chrono::steady_clock::now() + kHang;
    while (!server_saw_opener && std::chrono::steady_clock::now() < opener_deadline) {
        for (auto const &packet : client->drain_packets()) {
            ++client_datagrams;
            server->on_udp_datagram({packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}});
        }
        deliver_quic_packets(*server, *client);
        for (auto const &event : server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id == stream && !event.payload.empty())
                server_saw_opener = true;
        }
        (void) client->drain_events();
    }
    ASSERT_TRUE(server_saw_opener);
    ASSERT_EQ(server->current_stats().packets_received - server_read_from, client_datagrams) << "the server dropped a client datagram";

    // The witness loses the packet that carries the payload. send_stream_data() offers the bytes to
    // ngtcp2 and writes what it lets out NOW, but ngtcp2 paces: the server's last flight of the
    // handshake, a round trip ago, set a next send time that grows with the smoothed RTT, and until
    // then a write yields nothing or an ACK alone. A driver gets the packet from on_timeout() at
    // next_timeout(), so the server is advanced that way -- the client hears nothing, so nothing sent
    // meanwhile can be acknowledged -- until the payload's bytes are in flight.
    const std::string payload(512, 'Q');
    const auto        before = server->current_stats();
    server->send_stream_data(connection_id, stream,
                             std::span<const std::byte>{reinterpret_cast<const std::byte *>(payload.data()), payload.size()}, false);
    auto       lost_packets      = server->drain_packets();
    const auto payload_in_flight = [&] {
        return server->current_stats().bytes_in_flight >= before.bytes_in_flight + payload.size();
    };
    const auto pacing_deadline = std::chrono::steady_clock::now() + kHang;
    while (!payload_in_flight() && std::chrono::steady_clock::now() < pacing_deadline) {
        const auto expiry = server->next_timeout();
        ASSERT_NE(expiry, std::chrono::steady_clock::time_point::max()) << "a write ngtcp2 deferred must leave the server a timer";
        std::this_thread::sleep_until(std::min(expiry, pacing_deadline));
        server->on_timeout(std::chrono::steady_clock::now());
        for (auto &packet : server->drain_packets())
            lost_packets.push_back(std::move(packet));
    }
    // An ACK is never in flight and no other frame of that size is pending: only the payload's STREAM
    // frame adds its 512 bytes, so the packets about to be dropped carry it.
    ASSERT_TRUE(payload_in_flight()) << "the TX witness needs the payload's packet in flight, unacknowledged, to lose";
    ASSERT_FALSE(lost_packets.empty());
    if (std::get<0>(GetParam()) == QuicReadHalfAction::local_stop)
        server->stop_stream(connection_id, stream, 0x29);
    if (std::get<0>(GetParam()) == QuicReadHalfAction::peer_reset) {
        // The peer only resets its write half. A full reset would also send STOP_SENDING,
        // legitimately cancelling the server's write and masking the TX lifetime bug.
        qb::io::quic::test::reset_stream_write(*client, stream, 0x2a);
        // The client's pacer can hold the RESET_STREAM as the server's held the payload: the client is
        // advanced through its own timer until the server reports the reset. Only client packets travel,
        // and the client never saw the payload, so the server's TX stays unacknowledged.
        std::size_t reset_events   = 0;
        const auto  reset_deadline = std::chrono::steady_clock::now() + kHang;
        for (;;) {
            deliver_quic_packets(*client, *server);
            for (auto const &event : server->drain_events()) {
                if (event.type == qb::io::quic::backend_event::kind::stream_closed && event.stream_id == stream
                    && event.text == "stream reset by peer" && event.error_code == 0x2a)
                    ++reset_events;
            }
            if (reset_events > 0 || std::chrono::steady_clock::now() >= reset_deadline)
                break;
            std::this_thread::sleep_until(std::min(client->next_timeout(), reset_deadline));
            client->on_timeout(std::chrono::steady_clock::now());
        }
        ASSERT_EQ(reset_events, 1u) << "the peer RESET_STREAM must reach stream_reset_cb with server TX unacknowledged";
    }

    std::string   received;
    std::uint64_t acked_bytes = 0;
    std::size_t   ack_events  = 0;
    const auto    deadline    = std::chrono::steady_clock::now() + kHang;
    // Until the loss is told too: the packet dropped is lost once a later one is acknowledged and the library's reordering time
    // has passed, 9/8 of the round trip.
    const auto lost = [&] {
        return server->current_stats().packets_lost > before.packets_lost;
    };
    while ((received.size() < payload.size() || acked_bytes < payload.size() || !lost()) && std::chrono::steady_clock::now() < deadline) {
        const auto expiry = server->next_timeout();
        ASSERT_NE(expiry, std::chrono::steady_clock::time_point::max());
        // Either side's timer: the server's loses the packet and sends it again, the client's lets its acknowledgement go.
        std::this_thread::sleep_until(std::min({expiry, client->next_timeout(), deadline}));
        for (auto *const side : {server.get(), client.get()})
            if (const auto now = std::chrono::steady_clock::now(); side->next_timeout() <= now)
                side->on_timeout(now);
        deliver_quic_packets(*server, *client);
        deliver_quic_packets(*client, *server);
        for (auto const &event : client->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id == stream) {
                received.append(reinterpret_cast<const char *>(event.payload.data()), event.payload.size());
            }
        }
        for (auto const &event : server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data_acked && event.stream_id == stream) {
                acked_bytes += event.error_code;
                ++ack_events;
            }
        }
    }

    EXPECT_EQ(received.size(), payload.size());
    EXPECT_TRUE(received == payload) << "retransmission used bytes from a retired TX buffer";
    EXPECT_EQ(acked_bytes, payload.size()) << "the retained TX must release when the peer ACKs it";
    EXPECT_EQ(ack_events, 1u) << "a single retransmitted frame must be acknowledged once";
    EXPECT_TRUE(lost()) << "the payload must have reached the peer through a retransmission";
}

namespace {
std::string
read_half_case_name(::testing::TestParamInfo<std::tuple<QuicReadHalfAction, QuicPacedPeer>> const &info) {
    const auto action = std::get<0>(info.param);
    return (action == QuicReadHalfAction::none         ? std::string{"ReadOpen"}
            : action == QuicReadHalfAction::local_stop ? std::string{"LocalStop"}
                                                       : std::string{"PeerReset"})
           + paced_peer_name(std::get<1>(info.param));
}
} // namespace

// One instantiation: the peer's reset rows drive the write-half reset hook of the suite's qb-io variant.
INSTANTIATE_TEST_SUITE_P(ReadOpenStoppedAndPeerReset, QuicReadHalfRetransmissionTest,
                         ::testing::Combine(::testing::Values(QuicReadHalfAction::none, QuicReadHalfAction::local_stop,
                                                              QuicReadHalfAction::peer_reset),
                                            ::testing::Values(QuicPacedPeer::none, QuicPacedPeer::server, QuicPacedPeer::client)),
                         read_half_case_name);

// =============================================================================
// Hostname binding of a verify_peer client. The native client context trusts OpenSSL's default verify
// paths and nothing else, so each client is built with SSL_CERT_FILE pointing at the committed
// localhost certificate the server presents: the chain then verifies, and the name the client binds
// is the only thing left to decide the handshake.
// =============================================================================
namespace quic_handshake_hostname_test {

// The committed localhost pair (system/resources/ssl), not ssl_resource_path(): which pair that search
// returns depends on the working directory, and only this one carries the name the positive case asks for.
std::filesystem::path
localhost_fixture(const char *name) {
    return std::filesystem::path(__FILE__).lexically_normal().parent_path().parent_path() / "resources" / "ssl" / name;
}

using qb::io::test::scoped_ssl_cert_file;

// Whether a verify_peer client asking for `server_name` completes its handshake with a server presenting
// the localhost certificate the client's trust store holds.
enum class handshake_outcome { connected, refused, undecided };

std::ostream &
operator<<(std::ostream &os, handshake_outcome outcome) {
    return os << (outcome == handshake_outcome::connected ? "connected" : outcome == handshake_outcome::refused ? "refused" : "undecided");
}

handshake_outcome
verified_client_handshake(std::string const &server_name) {
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->configure(qb::io::quic::settings{});
    client->configure(qb::io::quic::settings{});

    const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
    const qb::io::endpoint   client_endpoint{"127.0.0.1", 54321};
    qb::io::quic::tls_config server_tls;
    server_tls.certificate_file = localhost_fixture("cert.pem");
    server_tls.private_key_file = localhost_fixture("key.pem");
    server->start_server(server_endpoint, {"h3"}, server_tls);

    qb::io::quic::tls_config client_tls;
    client_tls.server_name = server_name;
    client_tls.verify_peer = true;
    {
        scoped_ssl_cert_file trust{localhost_fixture("cert.pem").string()}; // read when the client context is built
        client->start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);
    }

    // The client's own verdict: `connected`, or `connection_closed` when its handshake fails -- a refusal
    // observed, not inferred from a deadline passing quietly.
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while (std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(*server, *client);
        deliver_ready_quic_packets(*client, *server);
        for (auto const &event : client->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::connected)
                return handshake_outcome::connected;
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                return handshake_outcome::refused;
        }
        [[maybe_unused]] auto const server_events = server->drain_events();
    }
    return handshake_outcome::undecided;
}

} // namespace quic_handshake_hostname_test

/**
 * @test A verify_peer client binds its server name, and a name OpenSSL refuses to bind fails closed
 * @brief Against a trusted localhost certificate: `localhost` connects (the trust setup works, so the
 *        refusals are the name's), `wrong.example.com` does not (the name is checked, not only the chain),
 *        and neither does `x`. OpenSSL 4.0 validates a name before installing it as the target and refuses
 *        a single character; the client called `SSL_set1_host` and ignored its result, so under OpenSSL 4 it
 *        verified the chain alone and accepted the certificate for `x` -- a certificate for any host. The
 *        target is installed through `X509_VERIFY_PARAM` now and a refused one fails the handshake, as the
 *        TCP transport's does (Huly QB-1076). Under OpenSSL 3 `x` is installed and simply does not match.
 */
TEST(QuicHandshakeNativeBackend, VerifiedClientBindsItsServerNameAndFailsClosedOnARefusedOne) {
    using quic_handshake_hostname_test::handshake_outcome;
    using quic_handshake_hostname_test::localhost_fixture;
    using quic_handshake_hostname_test::verified_client_handshake;
    ASSERT_TRUE(std::filesystem::exists(localhost_fixture("cert.pem"))) << localhost_fixture("cert.pem");
    ASSERT_TRUE(std::filesystem::exists(localhost_fixture("key.pem"))) << localhost_fixture("key.pem");

    EXPECT_EQ(verified_client_handshake("localhost"), handshake_outcome::connected)
        << "the trusted-certificate setup itself is broken, so the two refusals below would prove nothing";
    EXPECT_EQ(verified_client_handshake("wrong.example.com"), handshake_outcome::refused)
        << "a certificate issued for localhost was accepted for wrong.example.com: only the chain was checked";
    EXPECT_EQ(verified_client_handshake("x"), handshake_outcome::refused)
        << "a server name OpenSSL refused to bind left the chain check alone: any trusted certificate was accepted";
}

#endif // QB_HAS_QUIC

// The closes the native backend writes, read on the peer through the received-close hook (Huly QB-1275).
#ifdef QB_HAS_QUIC
namespace quic_handshake_close_code_test {
constexpr int           kTransportClose        = 0;     // NGTCP2_CCERR_TYPE_TRANSPORT
constexpr std::uint64_t kInternalError         = 0x1;   // RFC 9000 §20.1 INTERNAL_ERROR
constexpr std::uint64_t kNoApplicationProtocol = 0x178; // RFC 9001 §4.8: CRYPTO_ERROR + no_application_protocol (120)
constexpr std::uint16_t kServerPort            = 4433;
constexpr std::uint16_t kClientPort            = 54321;

qb::io::quic::tls_config
server_tls() {
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    return tls;
}

qb::io::quic::tls_config
client_tls() {
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    return tls;
}

// What each side reported while pumped: whether it connected, and its own first connection_closed event.
struct sides {
    bool                                       client_connected = false;
    bool                                       server_connected = false;
    std::optional<qb::io::quic::backend_event> client_closed;
    std::optional<qb::io::quic::backend_event> server_closed;
};

void
record(std::vector<qb::io::quic::backend_event> const &events, bool &connected, std::optional<qb::io::quic::backend_event> &closed) {
    for (auto const &event : events) {
        connected |= event.type == qb::io::quic::backend_event::kind::connected;
        if (event.type == qb::io::quic::backend_event::kind::connection_closed && !closed)
            closed = event;
    }
}

// Pumps both ways until `peer` has received a CONNECTION_CLOSE and both sides reported their close (or the budget is
// spent), keeping the last close `peer` read: a server drops its connection once closed. {0, 0} -- a transport NO_ERROR
// -- is also what ngtcp2 answers before any close arrived, so it never ends the wait (no case here expects NO_ERROR).
std::pair<int, std::uint64_t>
pump_until_close_received(qb::io::quic::backend &client, qb::io::quic::backend &server, qb::io::quic::backend &peer, sides &seen) {
    const auto                    deadline = std::chrono::steady_clock::now() + kHang;
    std::pair<int, std::uint64_t> received{-1, 0};
    while (std::chrono::steady_clock::now() < deadline) {
        for (auto *from : {&client, &server}) {
            qb::io::test::deliver_quic_packets(*from, from == &client ? server : client);
            if (auto const now = qb::io::quic::test::received_close(peer); now.first >= 0 && !(now.first == 0 && now.second == 0))
                received = now;
        }
        record(client.drain_events(), seen.client_connected, seen.client_closed);
        record(server.drain_events(), seen.server_connected, seen.server_closed);
        if (received.first >= 0 && seen.client_closed && seen.server_closed)
            break;
    }
    return received;
}
} // namespace quic_handshake_close_code_test

/**
 * @test A local stream TX-queue overflow closes the connection with a TRANSPORT close, INTERNAL_ERROR (0x1), never the
 *       local disconnect_reason cast onto the wire (Huly QB-1275).
 * @brief `disconnect_reason::buffer_overflow` is -7: cast to a QUIC error code it is 2^64-7, past the 62-bit varint,
 *        which the close then clamped -- the peer read an application close, code 0, after a complete handshake.
 *        The client's queue holds one frame; its second send overflows it.
 */
TEST(QuicHandshakeCloseCode, AStreamQueueOverflowClosesWithATransportInternalError) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    qb::io::quic::settings client_settings;
    client_settings.max_pending_stream_frames = 1;
    client->configure(client_settings);
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    ASSERT_TRUE(client_connected && server_connection_id != 0);

    std::array<std::byte, 8> payload{};
    auto const               stream = client->open_stream(qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, stream, payload, false); // queued: the queue's one frame
    client->send_stream_data(0, stream, payload, false); // overflows it: the client closes
    t::sides   seen;
    auto const received = t::pump_until_close_received(*client, *server, *server, seen);
    EXPECT_EQ(received.first, t::kTransportClose) << "type " << received.first << ", code 0x" << std::hex << received.second;
    EXPECT_EQ(received.second, t::kInternalError) << "code 0x" << std::hex << received.second;
    ASSERT_TRUE(seen.client_closed) << "the client reported no close";
    EXPECT_EQ(seen.client_closed->connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
    EXPECT_EQ(seen.client_closed->code_space, qb::io::quic::close_code_space::local_transport)
        << "a queue limit's close: the transport code this side wrote, INTERNAL_ERROR";
}

/// @test The same through the byte limit: `max_pending_stream_bytes` overrun is a TRANSPORT INTERNAL_ERROR too (Huly QB-1275).
TEST(QuicHandshakeCloseCode, AStreamByteQueueOverflowClosesWithATransportInternalError) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    qb::io::quic::settings client_settings;
    client_settings.max_pending_stream_bytes = 8;
    client->configure(client_settings);
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    ASSERT_TRUE(client_connected && server_connection_id != 0);

    std::array<std::byte, 8> payload{};
    auto const               stream = client->open_stream(qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, stream, payload, false); // queued: the queue's 8 bytes
    client->send_stream_data(0, stream, payload, false); // past them: the client closes
    t::sides   seen;
    auto const received = t::pump_until_close_received(*client, *server, *server, seen);
    EXPECT_EQ(received.first, t::kTransportClose) << "type " << received.first << ", code 0x" << std::hex << received.second;
    EXPECT_EQ(received.second, t::kInternalError) << "code 0x" << std::hex << received.second;
    ASSERT_TRUE(seen.client_closed) << "the client reported no close";
    EXPECT_EQ(seen.client_closed->connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
}

/**
 * @test A server that shares no ALPN with the client refuses the handshake with the no_application_protocol alert:
 *       the client receives a TRANSPORT close, CRYPTO_ERROR 0x178, and neither side reports `connected` (RFC 9001 §8.1,
 *       Huly QB-1275).
 * @brief Before 3.4 the server answered NOACK and the handshake went on without an ALPN; only the client closed, from its
 *        check at the handshake's completion -- before its Finished went out, so the server never completed -- with an
 *        application close, which a Handshake packet carries as APPLICATION_ERROR 0x0c. Both sides report the refusal
 *        as `handshake_failed`: the client read a TLS alert in the server's close.
 */
TEST(QuicHandshakeCloseCode, AServerSharingNoAlpnRefusesTheHandshakeWithNoApplicationProtocol) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"custom-quic"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    t::sides   seen;
    auto const received = t::pump_until_close_received(*client, *server, *client, seen);
    EXPECT_EQ(received.first, t::kTransportClose) << "type " << received.first << ", code 0x" << std::hex << received.second;
    EXPECT_EQ(received.second, t::kNoApplicationProtocol) << "code 0x" << std::hex << received.second;
    EXPECT_FALSE(seen.client_connected);
    EXPECT_FALSE(seen.server_connected);
    ASSERT_TRUE(seen.client_closed && seen.server_closed) << "a side reported no close";
    EXPECT_EQ(seen.client_closed->connection_reason, qb::io::quic::disconnect_reason::handshake_failed)
        << "the client read the server's refusal as a close of a connected peer";
    EXPECT_EQ(seen.server_closed->connection_reason, qb::io::quic::disconnect_reason::handshake_failed);
}

/**
 * @test A client whose server completed the handshake without selecting an ALPN closes it with the same alert,
 *       CRYPTO_ERROR 0x178 on the wire, and never reports `connected` (RFC 9001 §8.1, Huly QB-1275).
 * @brief The server here answers NOACK, as qb's own did: the client's check at the handshake's completion is the net, and
 *        its own close says so -- `handshake_failed`, "QUIC ALPN negotiation failed" -- so the close came from that check,
 *        not from the TLS stack refusing the handshake first.
 */
TEST(QuicHandshakeCloseCode, AClientWhoseServerSelectedNoAlpnClosesWithNoApplicationProtocol) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    struct restore_alpn_answer {
        ~restore_alpn_answer() {
            qb::io::quic::test::answer_alpn_with_noack_for_server(false);
        }
    } const restore;
    qb::io::quic::test::answer_alpn_with_noack_for_server(true);
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"custom-quic"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    t::sides   seen;
    auto const received = t::pump_until_close_received(*client, *server, *server, seen);
    EXPECT_EQ(received.first, t::kTransportClose) << "type " << received.first << ", code 0x" << std::hex << received.second;
    EXPECT_EQ(received.second, t::kNoApplicationProtocol) << "code 0x" << std::hex << received.second;
    EXPECT_FALSE(seen.client_connected);
    ASSERT_TRUE(seen.client_closed) << "the client reported no close";
    EXPECT_EQ(seen.client_closed->connection_reason, qb::io::quic::disconnect_reason::handshake_failed);
    EXPECT_EQ(seen.client_closed->text, "QUIC ALPN negotiation failed");
    EXPECT_EQ(seen.client_closed->code_space, qb::io::quic::close_code_space::local_transport)
        << "the ALPN failure's close: the transport code this side writes, CRYPTO_ERROR + no_application_protocol";
    ASSERT_TRUE(seen.server_closed) << "the server reported no close";
    EXPECT_EQ(seen.server_closed->code_space, qb::io::quic::close_code_space::peer_transport)
        << "the server read the client's transport close: a QUIC code, CRYPTO_ERROR + the alert";
}

/// @test The positive control: a shared ALPN negotiates, and each side's `connected` event carries it (Huly QB-1275).
TEST(QuicHandshakeCloseCode, ASharedAlpnNegotiatesAndTheConnectedEventsCarryIt) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"custom-quic", "h3"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    std::string client_alpn, server_alpn;
    const auto  deadline = std::chrono::steady_clock::now() + kHang;
    while ((client_alpn.empty() || server_alpn.empty()) && std::chrono::steady_clock::now() < deadline) {
        qb::io::test::deliver_quic_packets(*client, *server);
        qb::io::test::deliver_quic_packets(*server, *client);
        for (auto const &event : client->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                client_alpn = event.text;
        for (auto const &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connected)
                server_alpn = event.text;
    }
    EXPECT_EQ(client_alpn, "h3");
    EXPECT_EQ(server_alpn, "h3");
    EXPECT_EQ(qb::io::quic::test::received_close(*client), (std::pair<int, std::uint64_t>{t::kTransportClose, 0}))
        << "a close was received on a negotiated connection";
}

namespace quic_handshake_close_code_test {

/// A client of ngtcp2's own, with an ALPN list or with none: qb's starts with one, and its own check of the ALPN the
/// server selected would close before the server's handshake completes.
class plain_client {
public:
    explicit plain_client(std::string const &alpn) {
        const std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)> context{SSL_CTX_new(TLS_client_method()), &SSL_CTX_free};
        SSL_CTX_set_min_proto_version(context.get(), TLS1_3_VERSION);
        _ssl.reset(SSL_new(context.get()));
        EXPECT_EQ(ngtcp2_crypto_ossl_ctx_new(&_crypto, nullptr), 0);
        ngtcp2_crypto_ossl_ctx_set_ssl(_crypto, _ssl.get());
        EXPECT_EQ(ngtcp2_crypto_ossl_configure_client_session(_ssl.get()), 0);
        if (!alpn.empty()) {
            const std::string wire = static_cast<char>(alpn.size()) + alpn;
            EXPECT_EQ(
                SSL_set_alpn_protos(_ssl.get(), reinterpret_cast<unsigned char const *>(wire.data()), static_cast<unsigned int>(wire.size())),
                0);
        }
        SSL_set_connect_state(_ssl.get());
        _ref.get_conn = [](ngtcp2_crypto_conn_ref *ref) {
            return static_cast<plain_client *>(ref->user_data)->_connection;
        };
        _ref.user_data = this;
        SSL_set_app_data(_ssl.get(), &_ref);

        ngtcp2_callbacks calls{};
        calls.client_initial           = ngtcp2_crypto_client_initial_cb;
        calls.recv_retry               = ngtcp2_crypto_recv_retry_cb;
        calls.version_negotiation      = ngtcp2_crypto_version_negotiation_cb;
        calls.recv_crypto_data         = ngtcp2_crypto_recv_crypto_data_cb;
        calls.encrypt                  = ngtcp2_crypto_encrypt_cb;
        calls.decrypt                  = ngtcp2_crypto_decrypt_cb;
        calls.hp_mask                  = ngtcp2_crypto_hp_mask_cb;
        calls.update_key               = ngtcp2_crypto_update_key_cb;
        calls.delete_crypto_aead_ctx   = ngtcp2_crypto_delete_crypto_aead_ctx_cb;
        calls.delete_crypto_cipher_ctx = ngtcp2_crypto_delete_crypto_cipher_ctx_cb;
        calls.get_path_challenge_data  = ngtcp2_crypto_get_path_challenge_data_cb;
        calls.rand                     = [](std::uint8_t *to, std::size_t size, ngtcp2_rand_ctx const *) {
            std::memset(to, 0x5a, size);
        };
        calls.get_new_connection_id = [](ngtcp2_conn *, ngtcp2_cid *id, std::uint8_t *token, std::size_t size, void *self) {
            std::array<std::uint8_t, NGTCP2_MAX_CIDLEN> bytes{};
            bytes.fill(++static_cast<plain_client *>(self)->_ids);
            ngtcp2_cid_init(id, bytes.data(), size);
            std::memset(token, bytes[0], NGTCP2_STATELESS_RESET_TOKENLEN);
            return 0;
        };

        ngtcp2_settings settings;
        ngtcp2_settings_default(&settings);
        settings.initial_ts = now();
        ngtcp2_transport_params params;
        ngtcp2_transport_params_default(&params);
        std::array<std::uint8_t, NGTCP2_MIN_INITIAL_DCIDLEN> bytes{};
        ngtcp2_cid                                           its, ours;
        bytes.fill(0xa1);
        ngtcp2_cid_init(&its, bytes.data(), bytes.size());
        bytes.fill(0xb2);
        ngtcp2_cid_init(&ours, bytes.data(), bytes.size());
        ngtcp2_path_storage at;
        set_path(at);
        EXPECT_EQ(ngtcp2_conn_client_new(&_connection, &its, &ours, &at.path, NGTCP2_PROTO_VER_V1, &calls, &settings, &params, nullptr, this),
                  0);
        ngtcp2_conn_set_tls_native_handle(_connection, _crypto);
    }
    plain_client(plain_client const &)            = delete;
    plain_client &operator=(plain_client const &) = delete;
    ~plain_client() {
        ngtcp2_conn_del(_connection);
        SSL_set_app_data(_ssl.get(), nullptr);
        ngtcp2_crypto_ossl_ctx_del(_crypto);
    }

    /// What it has to send, handed to `server`; then what `server` answers, read. It sends nothing after a close it read.
    void
    exchange_with(qb::io::quic::backend &server) {
        std::array<std::uint8_t, NGTCP2_MAX_UDP_PAYLOAD_SIZE> buffer;
        ngtcp2_path_storage                                   at;
        while (!_closed) {
            set_path(at);
            const auto written = ngtcp2_conn_write_pkt(_connection, &at.path, nullptr, buffer.data(), buffer.size(), now());
            ASSERT_GE(written, 0) << ngtcp2_strerror(static_cast<int>(written));
            if (written == 0)
                break;
            server.on_udp_datagram({_local, _remote, std::as_bytes(std::span{buffer.data(), static_cast<std::size_t>(written)})});
        }
        for (auto const &packet : server.drain_packets()) {
            if (_closed)
                break;
            set_path(at);
            ngtcp2_pkt_info info{};
            const int answer = ngtcp2_conn_read_pkt(_connection, &at.path, &info, reinterpret_cast<std::uint8_t const *>(packet.payload.data()),
                                                    packet.payload.size(), now());
            _closed          = answer == NGTCP2_ERR_DRAINING;
            ASSERT_TRUE(answer == 0 || _closed) << ngtcp2_strerror(answer);
        }
    }

private:
    static ngtcp2_tstamp
    now() {
        return static_cast<ngtcp2_tstamp>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    /// In place, in the caller's: its pointers name its own addresses, and a copy's would name the original's.
    void
    set_path(ngtcp2_path_storage &at) const {
        ngtcp2_path_storage_init(&at, reinterpret_cast<ngtcp2_sockaddr const *>(&_local.sa_), _local.len(),
                                 reinterpret_cast<ngtcp2_sockaddr const *>(&_remote.sa_), _remote.len(), nullptr);
    }

    qb::io::endpoint                          _local{"127.0.0.1", kClientPort};
    qb::io::endpoint                          _remote{"127.0.0.1", kServerPort};
    std::unique_ptr<SSL, decltype(&SSL_free)> _ssl{nullptr, &SSL_free};
    ngtcp2_crypto_ossl_ctx                   *_crypto     = nullptr;
    ngtcp2_conn                              *_connection = nullptr;
    ngtcp2_crypto_conn_ref                    _ref{};
    std::uint8_t                              _ids    = 0;
    bool                                      _closed = false; ///< it read the server's close
};

} // namespace quic_handshake_close_code_test

/**
 * @test A server whose client offers no ALPN at all closes the handshake with the same alert, CRYPTO_ERROR 0x178, and never
 *       reports `connected` (RFC 9001 §8.1, Huly QB-1275).
 * @brief TLS asks for the server's choice only when the client offers a list: with none the handshake completes, and the
 *        server's check there is the net. The control, the same client with the server's ALPN, is told connected.
 */
TEST(QuicHandshakeCloseCode, AServerWhoseClientOffersNoAlpnClosesWithNoApplicationProtocol) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    for (char const *const alpn : {"", "h3"}) {
        SCOPED_TRACE(*alpn ? "the server's ALPN offered" : "no ALPN offered");
        auto server = qb::io::quic::make_native_backend();
        server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::server_tls());
        t::plain_client client{alpn};
        t::sides        seen;
        const auto      deadline = std::chrono::steady_clock::now() + kHang;
        while (!seen.server_connected && !seen.server_closed && std::chrono::steady_clock::now() < deadline) {
            ASSERT_NO_FATAL_FAILURE(client.exchange_with(*server));
            t::record(server->drain_events(), seen.server_connected, seen.server_closed);
        }
        if (*alpn) {
            EXPECT_TRUE(seen.server_connected) << "this client does not connect at all: the case above proves nothing";
            continue;
        }
        EXPECT_FALSE(seen.server_connected) << "a server told a client connected with which it agreed on no protocol";
        ASSERT_TRUE(seen.server_closed) << "the server reported no close";
        EXPECT_EQ(seen.server_closed->connection_reason, qb::io::quic::disconnect_reason::handshake_failed);
        EXPECT_EQ(seen.server_closed->text, "QUIC ALPN negotiation failed");
        EXPECT_EQ(seen.server_closed->error_code, t::kNoApplicationProtocol);
        EXPECT_EQ(seen.server_closed->code_space, qb::io::quic::close_code_space::local_transport);
    }
}

// A peer's CONNECTION_CLOSE is told as the peer sent it (Huly QB-1284): an
// application close `application_close`, a TLS alert `handshake_failed`, any other transport close `transport_error`,
// each with the code the peer sent and its reason when it is text. Before, every received close was told code 0 and
// "QUIC connection close received", and a transport close `application_close`.
namespace quic_handshake_close_code_test {
constexpr std::string_view kNoPhrase = "QUIC connection close received";

/// The close the client sends after a complete handshake -- `code`, `phrase` --, as the server's connection tells it.
std::optional<qb::io::quic::backend_event>
told_to_the_server(std::uint64_t code, std::string_view phrase) {
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", kServerPort}, {"h3"}, server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", kClientPort}, qb::io::endpoint{"127.0.0.1", kServerPort}, {"h3"}, client_tls());
    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    EXPECT_TRUE(client_connected && server_connection_id != 0) << "the handshake did not complete";
    client->close(code, phrase);
    sides seen;
    static_cast<void>(pump_until_close_received(*client, *server, *server, seen));
    return seen.server_closed;
}

std::string
spelled(std::optional<qb::io::quic::backend_event> const &closed) {
    if (!closed)
        return "no close told";
    std::ostringstream out;
    out << "reason " << static_cast<int>(closed->connection_reason) << ", code 0x" << std::hex << closed->error_code << ", \"" << closed->text
        << "\" (" << std::dec << closed->text.size() << " bytes)";
    return out.str();
}
} // namespace quic_handshake_close_code_test

/// @test An application close is told `application_close` with the peer's application code and its reason phrase.
TEST(QuicHandshakeCloseCode, APeersApplicationCloseIsToldWithItsCodeAndItsPhrase) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto const closed = t::told_to_the_server(0x10c, "going away");
    ASSERT_TRUE(closed) << "the server reported no close";
    EXPECT_EQ(closed->connection_reason, qb::io::quic::disconnect_reason::application_close) << t::spelled(closed);
    EXPECT_EQ(closed->error_code, 0x10cu) << t::spelled(closed);
    EXPECT_EQ(closed->text, "going away") << t::spelled(closed);
}

/// @test An application close with no reason phrase is told with its code and the constant phrase.
TEST(QuicHandshakeCloseCode, APeersCloseWithNoReasonIsToldItsCodeAndTheConstantPhrase) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto const closed = t::told_to_the_server(7, "");
    ASSERT_TRUE(closed) << "the server reported no close";
    EXPECT_EQ(closed->connection_reason, qb::io::quic::disconnect_reason::application_close) << t::spelled(closed);
    EXPECT_EQ(closed->error_code, 7u) << t::spelled(closed);
    EXPECT_EQ(closed->text, t::kNoPhrase) << t::spelled(closed);
}

/// @test A transport close that is no TLS alert -- the client's stream queue overrun, INTERNAL_ERROR (0x1) -- is told
///       `transport_error` with the QUIC transport error code and the peer's phrase; it was told `application_close`.
TEST(QuicHandshakeCloseCode, APeersTransportCloseIsToldATransportErrorWithItsCode) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto                   server = qb::io::quic::make_native_backend();
    auto                   client = qb::io::quic::make_native_backend();
    qb::io::quic::settings client_settings;
    client_settings.max_pending_stream_frames = 1;
    client->configure(client_settings);
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    bool          client_connected     = false;
    std::uint64_t server_connection_id = 0;
    drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
    ASSERT_TRUE(client_connected && server_connection_id != 0);
    std::array<std::byte, 8> payload{};
    auto const               stream = client->open_stream(qb::io::quic::stream_direction::bidirectional);
    client->send_stream_data(0, stream, payload, false); // queued: the queue's one frame
    client->send_stream_data(0, stream, payload, false); // overflows it: the client closes
    t::sides seen;
    static_cast<void>(t::pump_until_close_received(*client, *server, *server, seen));
    ASSERT_TRUE(seen.server_closed) << "the server reported no close";
    EXPECT_EQ(seen.server_closed->connection_reason, qb::io::quic::disconnect_reason::transport_error) << t::spelled(seen.server_closed);
    EXPECT_EQ(seen.server_closed->error_code, t::kInternalError) << t::spelled(seen.server_closed);
    EXPECT_EQ(seen.server_closed->text, "QUIC stream TX frame queue limit exceeded") << t::spelled(seen.server_closed);
}

/// @test A TLS alert -- a server sharing no ALPN, no_application_protocol -- stays `handshake_failed` and carries the
///       code the peer sent, CRYPTO_ERROR + the alert (0x178), and its phrase.
TEST(QuicHandshakeCloseCode, APeersTlsAlertIsToldAHandshakeFailureWithTheAlertsCode) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"custom-quic"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    t::sides seen;
    static_cast<void>(t::pump_until_close_received(*client, *server, *client, seen));
    ASSERT_TRUE(seen.client_closed) << "the client reported no close";
    EXPECT_EQ(seen.client_closed->connection_reason, qb::io::quic::disconnect_reason::handshake_failed) << t::spelled(seen.client_closed);
    EXPECT_EQ(seen.client_closed->error_code, t::kNoApplicationProtocol) << t::spelled(seen.client_closed);
    EXPECT_EQ(seen.client_closed->text, std::string("QUIC packet read failed: ") + ngtcp2_strerror(NGTCP2_ERR_CRYPTO)
                                            + ", TLS alert: " + SSL_alert_desc_string_long(SSL_AD_NO_APPLICATION_PROTOCOL))
        << t::spelled(seen.client_closed); // the server's phrase: its read's words, ngtcp2's error and the alert said there
    // The other end: the library error in the server's read is told with the code its close wrote, the one the client
    // read -- never ngtcp2's number (Huly QB-1284: it was -liberr).
    ASSERT_TRUE(seen.server_closed) << "the server reported no close";
    EXPECT_EQ(seen.server_closed->connection_reason, qb::io::quic::disconnect_reason::handshake_failed) << t::spelled(seen.server_closed);
    EXPECT_EQ(seen.server_closed->error_code, t::kNoApplicationProtocol) << t::spelled(seen.server_closed);
}

/// @test A client that refuses its server's certificate says which alert it closed with, in words, on both ends (Huly
///       QB-1427): "ERR_CRYPTO" alone was the text of every refusal. The certificate is made here: no host trusts it.
TEST(QuicHandshakeCloseCode, ACertificateTheClientDoesNotTrustIsNamedOnBothEnds) {
    namespace t                                       = quic_handshake_close_code_test;
    constexpr std::uint64_t                kUnknownCa = 0x130; // RFC 9001 §4.8: CRYPTO_ERROR + unknown_ca (48)
    const qb::io::test::generated_identity self_signed{"localhost"};
    ASSERT_TRUE(self_signed.ok());
    qb::io::quic::tls_config its;
    its.certificate_file = self_signed.cert();
    its.private_key_file = self_signed.key();
    auto server          = qb::io::quic::make_native_backend();
    auto client          = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, its);
    auto tls        = t::client_tls();
    tls.verify_peer = true;
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, tls);
    t::sides seen;
    static_cast<void>(t::pump_until_close_received(*client, *server, *server, seen));
    ASSERT_TRUE(seen.client_closed && seen.server_closed) << "a side reported no close";
    for (auto const *closed : {&seen.client_closed, &seen.server_closed}) {
        EXPECT_EQ((*closed)->connection_reason, qb::io::quic::disconnect_reason::handshake_failed) << t::spelled(*closed);
        EXPECT_EQ((*closed)->error_code, kUnknownCa) << t::spelled(*closed);
        EXPECT_EQ((*closed)->text, "QUIC packet read failed: ERR_CRYPTO, TLS alert: unknown CA") << t::spelled(*closed);
    }
}

/// @test A reason phrase is told when it is text -- UTF-8 with no control character --, else the constant: a control
///       character, a byte no UTF-8 character takes, an overlong form, a surrogate. A last character cut is dropped.
TEST(QuicHandshakeCloseCode, APeersReasonIsToldWhenItIsTextElseTheConstantPhrase) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    struct row {
        std::string_view sent;
        std::string_view told;
    };
    using namespace std::string_view_literals;
    for (auto const &[sent, told] :
         {row{"caf\xc3\xa9 \xe2\x98\x95"sv, "caf\xc3\xa9 \xe2\x98\x95"sv}, // UTF-8 text, kept
          row{"line\nbreak"sv, t::kNoPhrase},                              // a control character
          row{"esc\x1b[2J"sv, t::kNoPhrase},                               // ESC: a terminal's sequence
          row{"del\x7f"sv, t::kNoPhrase},                                  // DEL
          row{"c1\xc2\x9b"sv, t::kNoPhrase},                               // a C1 control, U+009B
          row{"nul\0x"sv, t::kNoPhrase},                                   // NUL
          row{"bad\xff"sv, t::kNoPhrase},                                  // no UTF-8 character takes 0xff
          row{"lone\x80"sv, t::kNoPhrase},                                 // a continuation byte alone
          row{"broken\xc3\x41"sv, t::kNoPhrase},                           // a lead byte, then no continuation
          row{"overlong\xc0\xaf"sv, t::kNoPhrase},                         // '/' overlong
          row{"overlong\xe0\x80\xaf"sv, t::kNoPhrase},                     // '/' overlong, three bytes
          row{"surrogate\xed\xa0\x80"sv, t::kNoPhrase},                    // U+D800
          row{"past\xf4\x90\x80\x80"sv, t::kNoPhrase},                     // U+110000
          row{"cut\xe2\x82"sv, "cut"sv}}) {                                // its last character cut
        auto const closed = t::told_to_the_server(1, sent);
        ASSERT_TRUE(closed) << "the server reported no close";
        EXPECT_EQ(closed->text, told) << t::spelled(closed);
        EXPECT_EQ(closed->error_code, 1u) << t::spelled(closed);
    }
}

/// @test The bound: ngtcp2 keeps 1024 bytes of a longer reason; a character it cut is dropped, the text before it told.
TEST(QuicHandshakeCloseCode, APeersLongReasonIsToldUpToTheBoundAtACharacter) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    std::string sent;
    while (sent.size() < 1100)
        sent += "\xe2\x82\xac"; // EURO SIGN, three bytes: 1024 is no multiple of three
    auto const closed = t::told_to_the_server(1, sent);
    ASSERT_TRUE(closed) << "the server reported no close";
    std::cout << "[  BOUND   ] sent " << sent.size() << " bytes, told " << closed->text.size() << '\n';
    EXPECT_EQ(closed->text, sent.substr(0, 1023)) << t::spelled(closed);
}

// The code a LOCAL close tells is the one its CONNECTION_CLOSE carries, the one the peer reads (Huly QB-1284:
// `error_code` is the QUIC code of the CONNECTION_CLOSE that ended the connection, the peer's or this side's, 0 when
// none was exchanged; ngtcp2's own error is said in the phrase). Both ends of one close tell one number. Before,
// a local failure told 0 where the wire carried INTERNAL_ERROR (0x1) or the alert (0x178), and a library error its
// negative number cast to 64 bits.
namespace quic_handshake_close_code_test {

/// Two native backends connected over the in-memory loopback, the client configured with `client_settings`.
struct connected_pair {
    std::unique_ptr<qb::io::quic::backend> server = qb::io::quic::make_native_backend();
    std::unique_ptr<qb::io::quic::backend> client = qb::io::quic::make_native_backend();

    explicit connected_pair(qb::io::quic::settings const &client_settings = {}, qb::io::quic::settings const &server_settings = {}) {
        client->configure(client_settings);
        server->configure(server_settings);
        server->start_server(qb::io::endpoint{"127.0.0.1", kServerPort}, {"h3"}, server_tls());
        client->start_client(qb::io::endpoint{"127.0.0.1", kClientPort}, qb::io::endpoint{"127.0.0.1", kServerPort}, {"h3"}, client_tls());
        bool          client_connected     = false;
        std::uint64_t server_connection_id = 0;
        drive_two_backend_handshake(*client, *server, client_connected, server_connection_id);
        EXPECT_TRUE(client_connected && server_connection_id != 0) << "the handshake did not complete";
    }
};

/// Both ends told the close, with one code -- `expected`, what the wire carried.
void
expect_one_code(sides const &seen, std::uint64_t expected, char const *what) {
    ASSERT_TRUE(seen.client_closed && seen.server_closed) << what << ": a side reported no close";
    EXPECT_EQ(seen.client_closed->error_code, expected) << what << ": the client's " << spelled(seen.client_closed);
    EXPECT_EQ(seen.server_closed->error_code, expected) << what << ": the server's " << spelled(seen.server_closed);
}

} // namespace quic_handshake_close_code_test

/// @test The client's local failures -- each stream queue overrun, each DATAGRAM refusal -- write INTERNAL_ERROR, and the
///       client tells 0x1 as its peer does.
TEST(QuicHandshakeCloseCode, ALocalFailureTellsTheCodeItWrote) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    std::array<std::byte, 8> payload{};
    struct row {
        char const *what;
        void (*configure)(qb::io::quic::settings &);
        void (*provoke)(qb::io::quic::backend &, std::span<const std::byte>);
    };
    const row rows[] = {
        {"the stream frame queue", [](qb::io::quic::settings &s) { s.max_pending_stream_frames = 1; },
         [](qb::io::quic::backend &c, std::span<const std::byte> p) {
             auto const id = c.open_stream(qb::io::quic::stream_direction::bidirectional);
             c.send_stream_data(0, id, p, false);
             c.send_stream_data(0, id, p, false);
         }},
        {"the stream byte queue", [](qb::io::quic::settings &s) { s.max_pending_stream_bytes = 8; },
         [](qb::io::quic::backend &c, std::span<const std::byte> p) {
             auto const id = c.open_stream(qb::io::quic::stream_direction::bidirectional);
             c.send_stream_data(0, id, p, false);
             c.send_stream_data(0, id, p, false);
         }},
        {"a DATAGRAM not enabled", [](qb::io::quic::settings &) {},
         [](qb::io::quic::backend &c, std::span<const std::byte> p) { c.send_datagram(0, p); }},
        {"a DATAGRAM past its maximum",
         [](qb::io::quic::settings &s) {
             s.enable_datagrams        = true;
             s.max_datagram_frame_size = 3;
         },
         [](qb::io::quic::backend &c, std::span<const std::byte> p) { c.send_datagram(0, p); }},
        {"the DATAGRAM frame queue",
         [](qb::io::quic::settings &s) {
             s.enable_datagrams            = true;
             s.max_datagram_frame_size     = 64;
             s.max_pending_datagram_frames = 1;
         },
         [](qb::io::quic::backend &c, std::span<const std::byte> p) {
             c.send_datagram(0, p);
             c.send_datagram(0, p);
         }},
        {"the DATAGRAM byte queue",
         [](qb::io::quic::settings &s) {
             s.enable_datagrams            = true;
             s.max_datagram_frame_size     = 64;
             s.max_pending_datagram_frames = 0;
             s.max_pending_datagram_bytes  = 3;
         },
         [](qb::io::quic::backend &c, std::span<const std::byte> p) { c.send_datagram(0, p); }},
    };
    for (auto const &[what, configure, provoke] : rows) {
        qb::io::quic::settings client_settings, server_settings;
        configure(client_settings);
        server_settings.enable_datagrams        = client_settings.enable_datagrams;
        server_settings.max_datagram_frame_size = client_settings.enable_datagrams ? 64 : server_settings.max_datagram_frame_size;
        t::connected_pair pair{client_settings, server_settings};
        provoke(*pair.client, payload);
        t::sides seen;
        static_cast<void>(t::pump_until_close_received(*pair.client, *pair.server, *pair.server, seen));
        t::expect_one_code(seen, t::kInternalError, what);
    }
}

/// @test The writer's failure -- a packet write ngtcp2 fails, NGTCP2_ERR_NOMEM -- is told with the code its
///       CONNECTION_CLOSE carries, by both ends; ngtcp2's words are in the phrase, never its number in the code.
TEST(QuicHandshakeCloseCode, AWritersFailureTellsTheCodeItWrote) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    t::connected_pair        pair;
    std::array<std::byte, 8> payload{};
    auto const               stream = pair.client->open_stream(qb::io::quic::stream_direction::bidirectional);
    qb::io::quic::test::fail_next_connection_writes(1);
    pair.client->send_stream_data(0, stream, payload, false);
    t::sides seen;
    static_cast<void>(t::pump_until_close_received(*pair.client, *pair.server, *pair.server, seen));
    ASSERT_TRUE(seen.client_closed && seen.server_closed) << "a side reported no close";
    EXPECT_EQ(seen.client_closed->error_code, seen.server_closed->error_code)
        << t::spelled(seen.client_closed) << " / " << t::spelled(seen.server_closed);
    EXPECT_LT(seen.client_closed->error_code, std::uint64_t{1} << 62) << "a library's number told as a QUIC code";
    EXPECT_NE(seen.client_closed->text.find(ngtcp2_strerror(NGTCP2_ERR_NOMEM)), std::string::npos) << t::spelled(seen.client_closed);
}

/// @test The ALPN check's close -- the client's, whose server selected no ALPN -- is told 0x178 by both ends, the code
///       the read that fails writes.
TEST(QuicHandshakeCloseCode, TheAlpnChecksCloseTellsTheCodeItWrote) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    struct restore_alpn_answer {
        ~restore_alpn_answer() {
            qb::io::quic::test::answer_alpn_with_noack_for_server(false);
        }
    } const restore;
    qb::io::quic::test::answer_alpn_with_noack_for_server(true);
    auto server = qb::io::quic::make_native_backend();
    auto client = qb::io::quic::make_native_backend();
    server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"custom-quic"}, t::server_tls());
    client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::client_tls());
    t::sides seen;
    static_cast<void>(t::pump_until_close_received(*client, *server, *server, seen));
    t::expect_one_code(seen, t::kNoApplicationProtocol, "the ALPN check");
}

/// @test An application close's code as written: one past the varint's range goes as 0 on the wire, and is told 0 by
///       both ends.
TEST(QuicHandshakeCloseCode, AnApplicationCloseTellsTheCodeItWrote) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    t::connected_pair pair;
    pair.client->close((std::uint64_t{1} << 62) + 5, "too large a code");
    t::sides seen;
    static_cast<void>(t::pump_until_close_received(*pair.client, *pair.server, *pair.server, seen));
    // The peer received NO_ERROR's 0: pump_until_close_received() waits for both sides' closes.
    t::expect_one_code(seen, 0, "an application close past the varint");
}

/// @test The idle timeout writes nothing: both ends tell 0.
TEST(QuicHandshakeCloseCode, TheIdleTimeoutTellsZeroOnBothEnds) {
    namespace t = quic_handshake_close_code_test;
    ASSERT_TRUE(require_ssl_files());
    constexpr std::chrono::milliseconds idle{200};
    qb::io::quic::settings              settings;
    settings.idle_timeout = idle;
    const auto deadline   = std::chrono::steady_clock::now() + kHang;
    for (;;) {
        qb::io::test::stop_witness stops;
        auto                       client = qb::io::quic::make_native_backend(), server = qb::io::quic::make_native_backend();
        client->configure(settings);
        server->configure(settings);
        server->start_server(qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"}, t::server_tls());
        client->start_client(qb::io::endpoint{"127.0.0.1", t::kClientPort}, qb::io::endpoint{"127.0.0.1", t::kServerPort}, {"h3"},
                             t::client_tls());
        t::sides   seen;
        const auto serve_the_timers = [&] {
            for (auto *const side : {client.get(), server.get()})
                if (const auto now = std::chrono::steady_clock::now(); side->next_timeout() <= now)
                    side->on_timeout(now);
        };
        const auto drain_the_events = [&] {
            t::record(client->drain_events(), seen.client_connected, seen.client_closed);
            t::record(server->drain_events(), seen.server_connected, seen.server_closed);
        };
        while ((!seen.client_connected || !seen.server_connected) && !seen.client_closed && !seen.server_closed
               && std::chrono::steady_clock::now() < deadline) {
            serve_the_timers();
            qb::io::test::deliver_quic_packets(*client, *server);
            qb::io::test::deliver_quic_packets(*server, *client);
            stops.look();
            drain_the_events();
        }
        // A stop of the thread ended the handshake, or is in the round trip it measured: an idle timeout is never less than three
        // probe timeouts (RFC 9000, section 10.1). Played again, after a stop alone.
        if (stops.held() >= idle / 2) {
            ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "no handshake went without a stop of the thread";
            continue;
        }
        ASSERT_TRUE(seen.client_connected && seen.server_connected) << "the handshake never ended, and the thread was not stopped";
        while ((!seen.client_closed || !seen.server_closed) && std::chrono::steady_clock::now() < deadline) { // nothing travels from there
            std::this_thread::sleep_until(std::min({client->next_timeout(), server->next_timeout(), deadline}));
            serve_the_timers();
            drain_the_events();
        }
        ASSERT_TRUE(seen.client_closed && seen.server_closed) << "an idle side reported no close";
        EXPECT_EQ(seen.client_closed->connection_reason, qb::io::quic::disconnect_reason::idle_timeout);
        EXPECT_EQ(seen.client_closed->error_code, 0u);
        EXPECT_EQ(seen.server_closed->error_code, 0u);
        return;
    }
}
#endif // QB_HAS_QUIC

namespace quic_handshake_idle_test {

/// An endpoint that counts the closes it is told.
class CountingEndpoint final : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    int closes = 0;

protected:
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        ++closes;
    }
};

} // namespace quic_handshake_idle_test

/**
 * @test A DATAGRAM sent before any start acts on nothing
 * @brief Huly QB-1283: the endpoint made its native backend for the send, unconfigured -- DATAGRAMs off
 *        whatever its settings said --, and the backend refused it as its connection's close: an endpoint never started
 *        was told its connection closed and went closed. Before a start an operation that addresses a connection acts
 *        on nothing, and makes no backend.
 */
TEST(QuicHandshakeLoopback, ADatagramSentBeforeAnyStartActsOnNothing) {
    qb::io::quic::settings settings;
    settings.enable_datagrams = true;
    quic_handshake_idle_test::CountingEndpoint endpoint{settings};
    endpoint.send_datagram(std::string_view{"x"});
    EXPECT_EQ(endpoint.closes, 0) << "an endpoint never started was told its connection closed";
    EXPECT_EQ(endpoint.current_state(), qb::io::async::quic::endpoint::state::idle);
    EXPECT_EQ(endpoint.backend(), nullptr) << "a backend was made for an operation that acts on nothing";
}
#ifdef QB_HAS_QUIC // a native backend: QUIC builds only (qb's cmake lane, clang 19 and arm64 without ngtcp2: it threw)
/**
 * @test A connection whose close is queued has no deadline
 * @brief Huly QB-1283 (pre-existing): ngtcp2's expiry stays in the past once a connection timed out -- its
 *        handshake or its idle timeout --, and the native backend reported it: an endpoint whose client the backend
 *        closed re-armed its timer at it after every drain and spun its loop. Once its close is queued, on_timeout()
 *        has nothing left to do: no deadline.
 */
TEST(QuicHandshakeNativeBackend, AConnectionWhoseCloseIsQueuedHasNoDeadline) {
    qb::io::quic::settings settings;
    settings.handshake_timeout = std::chrono::milliseconds(50);
    auto backend               = qb::io::quic::make_native_backend();
    backend->configure(settings);
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    backend->start_client(qb::io::endpoint{"127.0.0.1", 54329}, qb::io::endpoint{"127.0.0.1", 9}, {"h3"}, tls);
    bool       closed   = false;
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while (!closed && std::chrono::steady_clock::now() < deadline) {
        const auto now = std::chrono::steady_clock::now();
        if (backend->next_timeout() <= now)
            backend->on_timeout(now);
        static_cast<void>(backend->drain_packets()); // its Initial and its probes, to no one
        for (auto const &event : backend->drain_events())
            closed |= event.type == qb::io::quic::backend_event::kind::connection_closed;
    }
    ASSERT_TRUE(closed) << "the handshake did not time out";
    EXPECT_EQ(backend->next_timeout(), std::chrono::steady_clock::time_point::max())
        << "a connection whose close is queued kept a deadline: ngtcp2's, in the past for good";
}

/**
 * @test A handshake that times out is told a transport close of INTERNAL_ERROR, the code its CONNECTION_CLOSE carries
 * @brief Huly QB-1284: ngtcp2 ends a handshake that did not complete in time with NGTCP2_ERR_HANDSHAKE_TIMEOUT, and its
 *        documentation has the caller write the terminal packet: one CONNECTION_CLOSE, of INTERNAL_ERROR (1) -- ngtcp2's
 *        mapping. This side tells `transport_error`, code 1 in `local_transport`, "QUIC timeout handling failed:
 *        ERR_HANDSHAKE_TIMEOUT"; 3.3.0 told 236, ngtcp2's error number, which no frame carried. Against a peer that reads
 *        and never answers -- which reads that close as sent: `transport_error`, 1, `peer_transport` -- and against no
 *        peer at all. One packet is written at the pass that closes.
 */
TEST(QuicHandshakeNativeBackend, AHandshakeThatTimesOutIsToldTheInternalErrorItsCloseCarries) {
    ASSERT_TRUE(require_ssl_files());
    for (const bool peer_reads : {true, false}) {
        SCOPED_TRACE(peer_reads ? "a peer that reads and never answers" : "no peer at all");
        qb::io::quic::settings settings;
        settings.handshake_timeout      = std::chrono::milliseconds(300);
        settings.enable_stateless_retry = false; // the client's Initial makes the peer's connection at once
        auto client                     = qb::io::quic::make_native_backend();
        auto server                     = qb::io::quic::make_native_backend();
        client->configure(settings);
        server->configure(settings);
        const qb::io::endpoint server_address{"127.0.0.1", 4433};
        if (peer_reads) {
            qb::io::quic::tls_config server_tls;
            server_tls.certificate_file = ssl_resource_path("cert.pem");
            server_tls.private_key_file = ssl_resource_path("key.pem");
            server->start_server(server_address, {"h3"}, server_tls);
        }
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        client->start_client(qb::io::endpoint{"127.0.0.1", 54330}, server_address, {"h3"}, tls);
        const auto give = [&](std::vector<qb::io::quic::packet> const &packets) {
            if (peer_reads)
                for (auto const &p : packets)
                    server->on_udp_datagram({p.local, p.remote, std::span<const std::byte>{p.payload.data(), p.payload.size()}});
            static_cast<void>(server->drain_packets()); // what the peer writes back never reaches the client
        };
        give(client->drain_packets());
        std::optional<qb::io::quic::backend_event> told;
        std::vector<qb::io::quic::packet>          closing;
        const auto                                 guard = std::chrono::steady_clock::now() + kHang; // against a hang, not a verdict
        while (!told && std::chrono::steady_clock::now() < guard) {
            const auto now = std::chrono::steady_clock::now();
            if (client->next_timeout() > now) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            client->on_timeout(now);
            auto written = client->drain_packets();
            for (auto &event : client->drain_events())
                if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                    told = std::move(event);
            if (told)
                closing = std::move(written);
            else
                give(written);
        }
        ASSERT_TRUE(told.has_value()) << "the handshake did not time out";
        EXPECT_EQ(told->connection_reason, qb::io::quic::disconnect_reason::transport_error);
        EXPECT_EQ(told->error_code, 0x1u) << "INTERNAL_ERROR, the code the CONNECTION_CLOSE carries";
        EXPECT_EQ(told->code_space, qb::io::quic::close_code_space::local_transport);
        EXPECT_EQ(told->text, "QUIC timeout handling failed: ERR_HANDSHAKE_TIMEOUT");
        ASSERT_EQ(closing.size(), 1u) << "the pass that closed wrote no CONNECTION_CLOSE, or more than one packet";
        if (!peer_reads)
            continue;
        static_cast<void>(server->drain_events());
        give(closing);
        std::optional<qb::io::quic::backend_event> read;
        for (auto &event : server->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                read = std::move(event);
        ASSERT_TRUE(read.has_value()) << "the peer read no close from the packet of the pass that closed";
        EXPECT_EQ(read->connection_reason, qb::io::quic::disconnect_reason::transport_error);
        EXPECT_EQ(read->error_code, 0x1u);
        EXPECT_EQ(read->code_space, qb::io::quic::close_code_space::peer_transport);
    }
}
#endif // QB_HAS_QUIC
// the connection-write hook
#ifdef QB_HAS_QUIC
/**
 * @test A close a start's own first flush queued is due at once, and nothing more once drained
 * @brief Huly QB-1283: the first fix of a closed client's spin reported no deadline once a close was
 *        queued -- and a close the start's own first flush queued, which no drain follows, was then told by nothing: no
 *        timer, no datagram. It is due at once until drained.
 */
TEST(QuicHandshakeNativeBackend, ACloseAStartsFirstFlushQueuedIsDueAtOnceUntilDrained) {
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    auto backend    = qb::io::quic::make_native_backend();
    qb::io::quic::test::fail_next_connection_writes(1); // its first write: the Initial
    backend->start_client(qb::io::endpoint{"127.0.0.1", 54333}, qb::io::endpoint{"127.0.0.1", 9}, {"h3"}, tls);
    qb::io::quic::test::fail_next_connection_writes(0);
    EXPECT_LE(backend->next_timeout(), std::chrono::steady_clock::now()) << "a close the start queued waited for no deadline";
    const auto events = backend->drain_events();
    EXPECT_EQ(std::count_if(events.begin(), events.end(),
                            [](auto const &event) { return event.type == qb::io::quic::backend_event::kind::connection_closed; }),
              1);
    EXPECT_EQ(backend->next_timeout(), std::chrono::steady_clock::time_point::max()) << "once drained, a closed connection kept a deadline";
}

/**
 * @test A connect whose first flush queued a close is told it by the loop
 * @brief Huly QB-1283: the endpoint's start drains the packets of its first flush and not its events; a
 *        close that flush queued is told by the loop, the backend due at once.
 */
TEST(QuicHandshakeLoopback, AConnectWhoseFirstFlushQueuedACloseIsToldItByTheLoop) {
    qb::io::async::init();
    {
        qb::io::quic::settings                     settings;
        quic_handshake_idle_test::CountingEndpoint endpoint{settings};
        qb::io::quic::tls_config                   tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        qb::io::quic::test::fail_next_connection_writes(1);
        const bool connected = endpoint.connect(qb::io::uri{"quic://127.0.0.1:9"}, tls, {"h3"});
        qb::io::quic::test::fail_next_connection_writes(0);
        ASSERT_TRUE(connected) << "no socket was bound";
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (endpoint.closes == 0 && std::chrono::steady_clock::now() < deadline)
            if (!qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        EXPECT_EQ(endpoint.closes, 1) << "a close the connect's own first flush queued was told by nothing";
        endpoint.close();
    }
    qb::io::async::listener::current.clear();
}
#endif // QB_HAS_QUIC

#ifdef QB_HAS_QUIC
namespace quic_handshake_credit_test {

/// An endpoint that keeps its closes and the credit it read inside each `connection_closed`.
class CreditEndpoint final : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    int                            closes = 0;
    int                            reason = 0;
    qb::io::quic::close_code_space space  = qb::io::quic::close_code_space::none;
    std::optional<std::uint64_t>   bidi_at_connected, bidi_at_close, uni_at_close;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        bidi_at_connected = bidirectional_streams_left(ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        ++closes;
        reason        = static_cast<int>(ev.reason);
        space         = ev.code_space;
        bidi_at_close = bidirectional_streams_left(ev.connection_id);
        uni_at_close  = unidirectional_streams_left(ev.connection_id);
    }
};

std::string
spelled(std::optional<std::uint64_t> const &value) {
    return value ? std::to_string(*value) : std::string("none");
}

/// Three ends of a connection: the idle timeout, with no CONNECTION_CLOSE -- only its close event queued, ngtcp2 neither
/// closing nor draining --; a DATAGRAM refused and a packet write that failed, which write theirs (closing).
enum class silent_close { idle_timeout, datagram_refused, packet_write_failed };

char const *
name_of(silent_close how) {
    switch (how) {
        case silent_close::idle_timeout:
            return "the idle timeout";
        case silent_close::datagram_refused:
            return "a DATAGRAM its configuration refuses";
        case silent_close::packet_write_failed:
            return "a packet write that failed";
    }
    return "?";
}

} // namespace quic_handshake_credit_test

/**
 * @test A connection that ended with no CONNECTION_CLOSE reads no credit: 1 and more come from a live connection alone
 * @brief Huly QB-1284: the idle timeout queues the close event only -- this side never closing, ngtcp2 neither closing
 *        nor draining --, and the credit readers answered the credit the connection had (100 / 100 for a client of a
 *        default server), inside `on(connection_closed)` and after it; a DATAGRAM the configuration refuses and a packet
 *        write that failed write their CONNECTION_CLOSE, closing, and read 0 by that: held beside it. A client of each.
 */
TEST(QuicHandshakeLoopback, AConnectionEndedWithNoConnectionCloseReadsNoCredit) {
    namespace t = quic_handshake_credit_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::async::init();
    for (const auto how : {t::silent_close::idle_timeout, t::silent_close::datagram_refused, t::silent_close::packet_write_failed}) {
        SCOPED_TRACE(t::name_of(how));
        constexpr std::chrono::milliseconds idle{600};
        qb::io::quic::settings              settings;
        if (how == t::silent_close::idle_timeout)
            settings.idle_timeout = idle;
        const auto give_up = std::chrono::steady_clock::now() + kHang;
        for (bool played = false; !played;) {
            t::CreditEndpoint        server{settings}, client{settings};
            qb::io::quic::tls_config tls;
            tls.server_name = "localhost";
            tls.verify_peer = false;
            ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
            ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, tls, {"h3"}));
            // Its credit is read inside its `connected`: a stop of the thread after that pass lets the idle timeout close it before the
            // pump looks.
            qb::io::test::stop_witness stops{std::chrono::milliseconds(10)}; // a step of the pump is 5 ms
            ASSERT_TRUE(pump_until(
                [&] {
                    stops.look();
                    return client.bidi_at_connected || client.closes > 0;
                },
                kHang))
                << "the client was told nothing";
            played = client.bidi_at_connected.has_value();
            if (!played) { // its idle timeout ended the handshake: played again, after a stop alone
                ASSERT_EQ(how, t::silent_close::idle_timeout) << "the client was told a close, and never connected";
                ASSERT_GE(stops.held(), idle / 2) << "the handshake never ended, and the thread was not stopped";
                ASSERT_LT(std::chrono::steady_clock::now(), give_up) << "no handshake outlived its idle timeout";
                continue;
            }
            ASSERT_EQ(client.bidi_at_connected, 100u) << "the client's credit before its close";
            switch (how) {
                case t::silent_close::idle_timeout:
                    break; // nothing sent: the 600 ms elapse
                case t::silent_close::datagram_refused: {
                    const std::byte payload[] = {std::byte{1}};
                    client.send_datagram(payload); // DATAGRAMs are off in its settings
                    break;
                }
                case t::silent_close::packet_write_failed: {
                    auto stream = client.open_bidirectional_stream();
                    qb::io::quic::test::fail_next_connection_writes(1);
                    client.send_stream_data(stream.id(), std::string_view{"x"}, false);
                    qb::io::quic::test::fail_next_connection_writes(0);
                    break;
                }
            }
            ASSERT_TRUE(pump_until([&] { return client.closes > 0; }, kHang)) << "the client was told no close";
            std::cout << "[  CREDIT  ] " << t::name_of(how) << ": reason " << client.reason << ", read inside on(connection_closed) "
                      << t::spelled(client.bidi_at_close) << " / " << t::spelled(client.uni_at_close);
            static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100)));
            const auto bidi_after = client.bidirectional_streams_left(), uni_after = client.unidirectional_streams_left();
            std::cout << ", 100 ms after " << t::spelled(bidi_after) << " / " << t::spelled(uni_after) << '\n';
            EXPECT_EQ(client.bidi_at_close, std::optional<std::uint64_t>{0}) << "a credit read inside the close's handler";
            EXPECT_EQ(client.uni_at_close, std::optional<std::uint64_t>{0});
            EXPECT_EQ(bidi_after, std::optional<std::uint64_t>{0}) << "a credit read after the close was told";
            EXPECT_EQ(uni_after, std::optional<std::uint64_t>{0});
            EXPECT_EQ(client.space, how == t::silent_close::idle_timeout ? qb::io::quic::close_code_space::none
                                                                         : qb::io::quic::close_code_space::local_transport)
                << "the space of the close's code: none for the idle timeout -- no code exchanged --, the transport code this "
                   "side wrote for a refused DATAGRAM and a failed write";
            client.close();
            server.close();
        }
        qb::io::async::listener::current.clear();
    }
}

/**
 * @test A server's close() tells connection 0's close first in its drain -- before the events of its peers read with
 *       it, and before their closes
 * @brief Huly QB-1284: events.h -- a server's `close()` tells connection 0's close FIRST, then each peer's. The
 *        endpoint drops every event a closed server's batch carries after that close but the peers' closes: told after
 *        the peers' data, connection 0's close let that data through to a server that had closed. The order cases
 *        above leave connection 0 out of what they compare. Three peers send 1000 bytes each; the server's close()
 *        before any drain; one drain: its first event is connection 0's close, told once, and it holds events that are
 *        no close (the case's premise).
 */
TEST(QuicHandshakeNativeBackend, AServersCloseTellsConnectionZerosCloseFirstInItsDrain) {
    namespace t = quic_handshake_order_test;
    ASSERT_TRUE(require_ssl_files());
    t::peers   p;
    const auto connected = p.connect(3);
    ASSERT_EQ(connected.size(), 3u) << "the peers did not all connect:" << t::spelled(connected);
    const std::string                payload(1000, 'q');
    const std::span<const std::byte> bytes{reinterpret_cast<const std::byte *>(payload.data()), payload.size()};
    for (auto &client : p.clients) {
        const auto stream = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
        client->send_stream_data(0, stream, bytes, false);
        ASSERT_TRUE(deliver_all(*client, *p.server)) << "a peer's bytes never left";
    }
    p.server->close(5, "the server's close");
    std::string told;
    std::size_t at = 0, zero_at = 0, zeros = 0, others = 0;
    for (auto const &event : p.server->drain_events()) {
        if (event.type == qb::io::quic::backend_event::kind::connection_closed) {
            told += " -" + std::to_string(event.connection_id);
            if (event.connection_id == 0) {
                zero_at = at;
                ++zeros;
            }
        } else {
            told += " .";
            ++others;
        }
        ++at;
    }
    std::cout << "[  ORDER   ] one drain after the server's close():" << told << "   (. an event that is no close)\n";
    ASSERT_GT(others, 0u) << "the drain holds no event but the closes: the case's premise";
    ASSERT_EQ(zeros, 1u) << "connection 0's close was not told once:" << told;
    EXPECT_EQ(zero_at, 0u) << "connection 0's close is not the drain's first event:" << told;
}

/**
 * @test A peer whose handshake completes in the drain where another peer closes is told `connected` before that close
 * @brief Huly QB-1284: in one drain the native backend tells a server's events in the order events.h says -- connection
 *        0's close first when the server closed, then every other event, then the peers' closes, last and in the order
 *        of their ids. Peer A closes; then peer B starts and completes its handshake; the server reads both before one
 *        drain: B's `connected` is told before A's close, on every platform (3.3.0 told the two in its hash table's
 *        order). In B's `connected` A is still one of the server's peers: a call without a connection id names no sole
 *        peer there (quic-adapter's TheCallsWithoutAnIdInTheNextPeersConnectedNameNoPeerWhileAClosingPeerIsListed).
 */
TEST(QuicHandshakeNativeBackend, APeerWhoseHandshakeCompletesInTheDrainWhereAnotherPeerClosesIsToldConnectedFirst) {
    namespace t = quic_handshake_unknown_connection_test;
    ASSERT_TRUE(require_ssl_files());
    const qb::io::endpoint   server_address{"127.0.0.1", 4433};
    qb::io::quic::tls_config tls;
    tls.certificate_file = ssl_resource_path("cert.pem");
    tls.private_key_file = ssl_resource_path("key.pem");
    auto server          = qb::io::quic::make_native_backend();
    server->start_server(server_address, {"h3"}, tls);
    auto a             = t::a_client(server_address, 54321, {});
    auto b             = t::a_client(server_address, 54322, {});
    using client_at    = std::pair<std::uint16_t, qb::io::quic::backend *>;
    const auto clients = std::vector<client_at>{{54321, a.get()}, {54322, b.get()}};
    const auto id_a    = t::handshake(*server, *a, 54321, clients);
    ASSERT_NE(id_a, 0u) << "A never connected";
    a->close(7, "A leaves");
    qb::io::test::deliver_quic_packets(*a, *server); // A's close, read: it waits in the server, nothing drained
    // B's handshake, the server's events not drained: its packets alone move.
    bool       b_connected = false;
    const auto deadline    = std::chrono::steady_clock::now() + kHang;
    while (!b_connected && std::chrono::steady_clock::now() < deadline) {
        deliver_ready_quic_packets(*b, *server);
        t::deliver_to_clients(*server, clients);
        for (auto const &event : b->drain_events())
            b_connected = b_connected || event.type == qb::io::quic::backend_event::kind::connected;
    }
    ASSERT_TRUE(b_connected) << "B's handshake did not complete";
    // Its last handshake flight, read, nothing of the server drained: delivered until B holds nothing back -- a flight its
    // pacing holds would leave the server's handshake unfinished.
    ASSERT_TRUE(deliver_all(*b, *server)) << "B's last handshake flight never left";
    std::string told;
    int         close_at = -1, connected_at = -1, at = 0;
    for (auto const &event : server->drain_events()) {
        if (event.type == qb::io::quic::backend_event::kind::connection_closed) {
            told += " -" + std::to_string(event.connection_id);
            if (event.connection_id == id_a)
                close_at = at;
        } else if (event.type == qb::io::quic::backend_event::kind::connected) {
            told += " +" + std::to_string(event.connection_id);
            connected_at = at;
        }
        ++at;
    }
    std::cout << "[  ORDER   ] one drain told" << told << " (A is " << id_a << ")\n";
    ASSERT_GE(close_at, 0) << "A's close is not in this drain: the case's premise";
    ASSERT_GE(connected_at, 0) << "B's connected is not in this drain: the case's premise";
    EXPECT_LT(connected_at, close_at) << "B's connected was not told before A's close:" << told;
}

namespace quic_drain_order_test {

using event_kind = qb::io::quic::backend_event::kind;

/// splitmix64: one sequence on every standard library, which std's distributions are not.
struct splitmix64 {
    std::uint64_t state;

    std::uint64_t
    next() noexcept {
        std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z               = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z               = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    std::uint64_t
    below(std::uint64_t const bound) noexcept {
        return next() % bound;
    }
};

/// An event of connection `id`, its place in the list as queued held in `stream_id`: a field the order never reads.
qb::io::quic::backend_event
event_of(event_kind const type, std::uint64_t const id, std::size_t const place) {
    qb::io::quic::backend_event event;
    event.type          = type;
    event.connection_id = id;
    event.stream_id     = place;
    return event;
}

/// The places of `list`'s events, in its order.
std::vector<std::uint64_t>
places(std::vector<qb::io::quic::backend_event> const &list) {
    std::vector<std::uint64_t> out;
    out.reserve(list.size());
    for (auto const &event : list)
        out.push_back(event.stream_id);
    return out;
}

/// The order the drain's contract states, restated naively: connection 0's closes first, in their queued order; every
/// other event in its queued order; the peers' closes last, by ascending id.
std::vector<std::uint64_t>
contract_order(std::vector<qb::io::quic::backend_event> const &list) {
    std::vector<std::uint64_t>                           out;
    std::vector<std::uint64_t>                           others;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> peers; // {id, place}
    for (auto const &event : list) {
        if (event.type != event_kind::connection_closed)
            others.push_back(event.stream_id);
        else if (event.connection_id == 0)
            out.push_back(event.stream_id);
        else
            peers.emplace_back(event.connection_id, event.stream_id);
    }
    std::stable_sort(peers.begin(), peers.end(), [](auto const &a, auto const &b) { return a.first < b.first; });
    out.insert(out.end(), others.begin(), others.end());
    for (auto const &peer : peers)
        out.push_back(peer.second);
    return out;
}

/// The ids 1..n in the order a native server's table holds them -- a `qb::unordered_map` keyed by them, filled as its
/// accepts fill it --: the order its drain gathers its connections in.
std::vector<std::uint64_t>
table_order(std::size_t const n) {
    qb::unordered_map<std::uint64_t, int> table;
    for (std::uint64_t id = 1; id <= n; ++id)
        table.emplace(id, 0);
    std::vector<std::uint64_t> ids;
    ids.reserve(n);
    for (auto const &entry : table)
        ids.push_back(entry.first);
    return ids;
}

/// The drain of one act that ends every peer of `ids` -- a close(), a restart --: connection 0's close, then each peer's
/// close alone, or one other event of it and then its close, in the table's order.
std::vector<qb::io::quic::backend_event>
one_act_ends_every_peer(std::vector<std::uint64_t> const &ids, bool const an_event_before_each_close) {
    std::vector<qb::io::quic::backend_event> list;
    list.reserve(1 + ids.size() * (an_event_before_each_close ? 2 : 1));
    list.push_back(event_of(event_kind::connection_closed, 0, list.size()));
    for (const auto id : ids) {
        if (an_event_before_each_close)
            list.push_back(event_of(event_kind::stream_closed, id, list.size()));
        list.push_back(event_of(event_kind::connection_closed, id, list.size()));
    }
    return list;
}

/// A list as drains leave one: what gathers an allocation refused moved -- each peer's events in their order, its close
/// last if it has one --, connection 0's close queued after them or not, an event of connection 0 or of a peer after
/// its close now and then, and a gather of other peers. The ids are drawn without repetition: a list holds one close
/// of a peer at most, and one of connection 0.
std::vector<qb::io::quic::backend_event>
a_drain_list(splitmix64 &random) {
    constexpr event_kind                     kOther[] = {event_kind::connected,           event_kind::stream_started,   event_kind::stream_data,
                                                         event_kind::stream_data_acked,   event_kind::stream_closed,    event_kind::datagram,
                                                         event_kind::stream_limit_raised, event_kind::peer_stop_sending};
    std::vector<qb::io::quic::backend_event> list;
    std::vector<std::uint64_t>               used;
    const auto                               fresh_id = [&] {
        for (;;) {
            const std::uint64_t id = 1 + random.below(200);
            if (std::find(used.begin(), used.end(), id) == used.end()) {
                used.push_back(id);
                return id;
            }
        }
    };
    const auto gather = [&](std::size_t const peers) {
        for (std::size_t p = 0; p < peers; ++p) {
            const auto id = fresh_id();
            for (auto e = random.below(4); e > 0; --e)
                list.push_back(event_of(kOther[random.below(std::size(kOther))], id, list.size()));
            if (random.below(10) < 8)
                list.push_back(event_of(event_kind::connection_closed, id, list.size()));
            if (random.below(10) == 0) // an event of it after its close
                list.push_back(event_of(kOther[random.below(std::size(kOther))], id, list.size()));
        }
    };
    gather(random.below(6)); // what refused gathers moved
    if (random.below(2) == 0)
        list.push_back(event_of(event_kind::connection_closed, 0, list.size())); // a close() made in between
    if (random.below(4) == 0)
        list.push_back(event_of(kOther[random.below(std::size(kOther))], 0, list.size()));
    gather(random.below(12)); // the drain's own gather
    return list;
}

/// ceil(log2(n)), 0 for n <= 1.
std::uint64_t
ceil_log2(std::uint64_t const n) {
    std::uint64_t k = 0;
    while ((std::uint64_t{1} << k) < n)
        ++k;
    return k;
}

} // namespace quic_drain_order_test

/**
 * @test A native server's drain tells its list in the order its contract states, on every list
 * @brief Huly QB-1284: connection 0's close first, every other event in its queued order, the peers' closes last by
 *        ascending id -- the step's result asserted equal to the contract restated naively in the test, over 20 000
 *        seeded lists as drains leave them (refused gathers' leftovers, connection 0's close among them, events of
 *        connection 0 and after a peer's close, peers without a close, empty lists) and over the two lists of one act
 *        that ends 1 000 peers in the server's table order.
 */
TEST(QuicNativeDrainOrder, TheListIsToldInTheOrderItsContractStates) {
    namespace t = quic_drain_order_test;
    t::splitmix64 random{0x51b1};
    for (int round = 0; round < 20000; ++round) {
        auto       list     = t::a_drain_list(random);
        const auto expected = t::contract_order(list);
        qb::io::quic::test::order_drain_list(list);
        ASSERT_EQ(t::places(list), expected) << "list " << round << " of the seed";
    }
    for (const bool an_event_before_each_close : {false, true}) {
        auto       list     = t::one_act_ends_every_peer(t::table_order(1000), an_event_before_each_close);
        const auto expected = t::contract_order(list);
        qb::io::quic::test::order_drain_list(list);
        EXPECT_EQ(t::places(list), expected) << (an_event_before_each_close ? "an event before each close" : "the closes alone");
    }
}

/**
 * @test The order step costs one pass over the list and a sort of its closes
 * @brief Huly QB-1284: one act that ends many peers -- close(), a restart, a failed transport -- puts as many closes in
 *        one drain. The step's element moves and comparisons of a connection id, counted on the step itself by the
 *        hooks' counting element, for 1 000, 10 000 and 100 000 peers in the server's table order, their closes alone or
 *        each after one other event of its connection: each count under 4 (n + c log2 c), n the events and c the closes.
 *        A list whose closes already stand in their order costs no move and a comparison a close. No clock is read.
 */
TEST(QuicNativeDrainOrder, TheStepCostsOnePassAndASortOfTheCloses) {
    namespace t = quic_drain_order_test;
    for (const bool an_event_before_each_close : {false, true})
        for (const std::size_t peers : {std::size_t{1000}, std::size_t{10000}, std::size_t{100000}}) {
            const auto          list        = t::one_act_ends_every_peer(t::table_order(peers), an_event_before_each_close);
            const std::uint64_t n           = list.size();
            const std::uint64_t c           = peers + 1;
            const std::uint64_t bound       = 4 * (n + c * t::ceil_log2(c));
            const auto [moves, comparisons] = qb::io::quic::test::order_drain_list_cost(list);
            std::cout << "[  COST    ] " << peers << " peers, "
                      << (an_event_before_each_close ? "an event before each close" : "the closes alone") << ": " << moves << " moves, "
                      << comparisons << " comparisons, bound " << bound << '\n';
            EXPECT_LE(moves, bound);
            EXPECT_LE(comparisons, bound);
            if (HasFailure())
                return; // over its bound here, the step would run far longer at the next size: no clock stops it
        }
    // Every close already in its place: connection 0's first, the peers' last and ascending.
    std::vector<qb::io::quic::backend_event> list;
    list.push_back(t::event_of(t::event_kind::connection_closed, 0, 0));
    for (std::uint64_t id = 1; id <= 1000; ++id)
        list.push_back(t::event_of(t::event_kind::stream_data, id, list.size()));
    for (std::uint64_t id = 1; id <= 1000; ++id)
        list.push_back(t::event_of(t::event_kind::connection_closed, id, list.size()));
    const auto [moves, comparisons] = qb::io::quic::test::order_drain_list_cost(list);
    EXPECT_EQ(moves, 0u) << "a list in order was moved";
    EXPECT_LE(comparisons, 2u * 1001u) << "a list in order cost more than a comparison or two a close";
}

namespace quic_handshake_told_once_test {
namespace stop = quic_handshake_stop_test;

template <typename Done>
bool
exchange_until(stop::pair &p, Done const &done) {
    return ::exchange_until(*p.client, *p.server, done);
}

/// A stream the client opens after, sent and finished, told closed by the server: what the library still had to tell of the
/// streams before it is told by then. `told` takes what `stream` was told meanwhile.
bool
another_stream_ends(stop::pair &p, std::uint64_t stream, std::vector<std::string> &told) {
    const auto after = p.client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    p.client->send_stream_data(0, after, stop::bytes("after"), true);
    bool ended = false;
    return exchange_until(p, [&] {
        for (auto const &event : p.server->drain_events()) {
            if (event.type != qb::io::quic::backend_event::kind::stream_closed)
                continue;
            ended = ended || event.stream_id == after;
            if (event.stream_id == stream)
                told.push_back("close:" + std::to_string(static_cast<int>(event.stream_reason)) + ":" + (event.one_half ? "half" : "whole"));
        }
        return ended;
    });
}

/// A stream the client opened, its last bytes and its end read by the server in one datagram: the library has closed it, the
/// server's events hold the bytes and the whole close, not drained. Bidirectional: the server had finished its half before.
/// The client's word for it, told the close once the server acknowledged the end; none if it never came.
std::optional<std::uint64_t>
closed_in_the_read_of_its_last_data(stop::pair &p, qb::io::quic::stream_direction direction) {
    const auto stream = p.client->open_stream(0, direction);
    if (direction == qb::io::quic::stream_direction::bidirectional) {
        p.client->send_stream_data(0, stream, stop::bytes("first"), false);
        std::vector<std::string> at_server;
        if (!exchange_until(p, [&] {
                stop::collect(*p.server, stream, at_server);
                return !at_server.empty();
            }))
            return std::nullopt;
        p.server->send_stream_data(p.connection, stream, {}, true);
        // Its end read by the client, then acknowledged: the end of the client's half is from there the end of the whole stream.
        bool ended = false;
        if (!exchange_until(p, [&] {
                for (auto const &event : p.client->drain_events())
                    ended =
                        ended
                        || (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id == stream && event.error_code == 1);
                return ended && p.server->current_stats().bytes_in_flight == 0;
            }))
            return std::nullopt;
        static_cast<void>(p.server->drain_events());
    }
    p.client->send_stream_data(0, stream, stop::bytes("last"), true);
    std::vector<std::string> at_client;
    if (!exchange_until(p, [&] {
            stop::collect(*p.client, stream, at_client);
            return std::find(at_client.begin(), at_client.end(), std::string("close:1:whole")) != at_client.end();
        }))
        return std::nullopt;
    return stream;
}

/// A stream session that ends on its first message: it disconnects, or throws.
class EndingSession : public qb::io::use<EndingSession>::quic::session {
public:
    using Base = qb::io::use<EndingSession>::quic::session;
    using Base::Base;
    bool throws = false;
};

class EndingProtocol : public qb::io::async::AProtocol<EndingSession> {
public:
    explicit EndingProtocol(EndingSession &session) noexcept
        : AProtocol(session) {}
    std::size_t
    getMessageSize() noexcept final {
        return _io.pendingRead() >= 4 ? 4 : 0;
    }
    void
    onMessage(std::size_t) final {
        if (_io.throws)
            throw std::runtime_error("the session's own failure");
        _io.disconnect(3);
    }
    void
    reset() noexcept final {}
};

/// The server of those sessions: every close told of each stream.
class EndingServer : public qb::io::async::quic::server<EndingServer, EndingSession> {
public:
    using server::server;
    bool                                                                    throws = false;
    std::map<std::uint64_t, std::vector<qb::io::quic::stream_close_reason>> closes;

    void
    on(EndingSession &session) {
        session.throws = throws;
        session.switch_protocol<EndingProtocol>(session);
    }
    void
    on(qb::io::async::quic::event::stream_closed const &ev) {
        closes[ev.id].push_back(ev.reason);
    }
};

} // namespace quic_handshake_told_once_test

/**
 * @test A reset made after a stream's whole close tells nothing more of it
 * @brief Huly QB-1284: a reset told a whole close whether or not the library still held the stream. One that closed in the
 *        read of its last data -- its close still among the events, or drained already -- was told it twice, `finished`,
 *        then `reset`, as in 3.3.0. A unidirectional stream of the client and a bidirectional one whose server's half had
 *        ended, the reset made before the server's events are drained and after: told its bytes and one whole close,
 *        `finished`, whatever ends after it.
 */
TEST(QuicHandshakeNativeBackend, AResetOfAStreamThatHasClosedTellsNothingMoreOfIt) {
    namespace t = quic_handshake_told_once_test;
    ASSERT_TRUE(require_ssl_files());
    for (const auto direction : {qb::io::quic::stream_direction::unidirectional, qb::io::quic::stream_direction::bidirectional})
        for (const bool drained : {false, true}) {
            SCOPED_TRACE(std::string(direction == qb::io::quic::stream_direction::bidirectional ? "bidirectional" : "unidirectional")
                         + (drained ? ", its close drained before the reset" : ", its close not drained yet"));
            t::stop::pair p;
            ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
            const auto stream = t::closed_in_the_read_of_its_last_data(p, direction);
            ASSERT_TRUE(stream) << "the stream did not close";
            std::vector<std::string> told;
            if (drained)
                t::stop::collect(*p.server, *stream, told);
            p.server->reset_stream(p.connection, *stream, 0x9);
            t::stop::collect(*p.server, *stream, told);
            EXPECT_TRUE(t::another_stream_ends(p, *stream, told)) << "a stream after it did not end";
            EXPECT_EQ(told, (std::vector<std::string>{"data:4", "close:1:whole"})) << t::stop::spelled(told);
        }
}

/**
 * @test A reset of a stream that has closed, or that was reset already, still drops what was sent there since
 * @brief Huly QB-1284: it tells nothing, and what the program queued on the stream goes, as in 3.3.0. The server's window is
 *        full of another stream's bytes, so that what it sends on the ended stream waits behind them: counted by the hooks,
 *        gone after the reset.
 */
TEST(QuicHandshakeNativeBackend, AResetThatTellsNothingStillDropsWhatWasSentThere) {
    namespace t = quic_handshake_told_once_test;
    ASSERT_TRUE(require_ssl_files());
    for (const bool closed : {true, false}) {
        SCOPED_TRACE(closed ? "a stream that closed" : "a stream reset already");
        t::stop::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        std::uint64_t ended = 0;
        if (closed) {
            const auto stream = t::closed_in_the_read_of_its_last_data(p, qb::io::quic::stream_direction::bidirectional);
            ASSERT_TRUE(stream) << "the stream did not close";
            ended = *stream;
        } else {
            ended = p.server->open_stream(p.connection, qb::io::quic::stream_direction::bidirectional);
            p.server->reset_stream(p.connection, ended, 0x7);
        }
        const auto full = p.server->open_stream(p.connection, qb::io::quic::stream_direction::bidirectional);
        p.server->send_stream_data(p.connection, full, t::stop::bytes(std::string(200000, 'f')), false);
        const auto queued = [&] {
            return qb::io::quic::test::queued_stream(*p.server, p.connection).value();
        };
        const auto before = queued();
        p.server->send_stream_data(p.connection, ended, t::stop::bytes("late"), false);
        ASSERT_EQ(queued(), (std::pair{before.first + 1, before.second + 4})) << "nothing waits: the case proves nothing";
        p.server->reset_stream(p.connection, ended, 0x9);
        EXPECT_EQ(queued(), before);
    }
}

/**
 * @test A stream reset twice is told one whole close, and its peer one reset, the first
 * @brief Huly QB-1284: each reset told a whole close of the stream, as in 3.3.0, though the library sends one RESET_STREAM.
 */
TEST(QuicHandshakeNativeBackend, AStreamResetTwiceIsToldOneClose) {
    namespace t = quic_handshake_told_once_test;
    ASSERT_TRUE(require_ssl_files());
    t::stop::pair p;
    ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
    const auto stream = p.server->open_stream(p.connection, qb::io::quic::stream_direction::bidirectional);
    p.server->send_stream_data(p.connection, stream, t::stop::bytes("first"), false);
    p.server->reset_stream(p.connection, stream, 0x7);
    p.server->reset_stream(p.connection, stream, 0x8);
    std::vector<std::string> told;
    t::stop::collect(*p.server, stream, told);
    p.server->reset_stream(p.connection, stream, 0x9);
    t::stop::collect(*p.server, stream, told);
    std::vector<std::uint64_t> heard; // the codes the peer was told
    EXPECT_TRUE(t::exchange_until(p, [&] {
        for (auto const &event : p.client->drain_events())
            if (event.type == qb::io::quic::backend_event::kind::stream_closed && event.stream_id == stream)
                heard.push_back(event.error_code);
        return !heard.empty();
    })) << "the peer was told no reset";
    EXPECT_TRUE(t::another_stream_ends(p, stream, told)) << "a stream after it did not end";
    EXPECT_EQ(told, std::vector<std::string>{"close:-1:whole"}) << t::stop::spelled(told);
    EXPECT_EQ(heard, std::vector<std::uint64_t>(heard.size(), 0x7));
}

/**
 * @test A stop made after a stream's whole close tells nothing; one made before it is told, then the whole close
 * @brief Huly QB-1284: a stop told its half close whether or not the stream was still there, as in 3.3.0: a program that had
 *        freed the stream at its whole close was told one more event of it. Told nothing on a stream that closed, its close
 *        drained or not, on one a call of ours reset, on an id never opened -- whose stream, opened after, is told as any
 *        other. On an open stream the stop is told at the call, and the whole close still comes after it: the peer's end, or
 *        a reset of ours, which is told at its call as well.
 */
TEST(QuicHandshakeNativeBackend, AStopIsToldBeforeTheWholeCloseNeverAfterIt) {
    namespace t = quic_handshake_told_once_test;
    ASSERT_TRUE(require_ssl_files());
    using strings = std::vector<std::string>;
    for (const auto direction : {qb::io::quic::stream_direction::unidirectional, qb::io::quic::stream_direction::bidirectional})
        for (const bool drained : {false, true}) {
            SCOPED_TRACE(std::string(direction == qb::io::quic::stream_direction::bidirectional ? "bidirectional" : "unidirectional")
                         + (drained ? ", its close drained before the stop" : ", its close not drained yet"));
            t::stop::pair p;
            ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
            const auto stream = t::closed_in_the_read_of_its_last_data(p, direction);
            ASSERT_TRUE(stream) << "the stream did not close";
            strings told;
            if (drained)
                t::stop::collect(*p.server, *stream, told);
            p.server->stop_stream(p.connection, *stream, 0x9);
            t::stop::collect(*p.server, *stream, told);
            EXPECT_TRUE(t::another_stream_ends(p, *stream, told)) << "a stream after it did not end";
            EXPECT_EQ(told, (strings{"data:4", "close:1:whole"})) << t::stop::spelled(told);
        }
    {
        SCOPED_TRACE("after a reset of ours");
        t::stop::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        const auto stream = p.server->open_stream(p.connection, qb::io::quic::stream_direction::bidirectional);
        p.server->send_stream_data(p.connection, stream, t::stop::bytes("first"), false);
        p.server->reset_stream(p.connection, stream, 0x7);
        p.server->stop_stream(p.connection, stream, 0x9);
        strings told;
        t::stop::collect(*p.server, stream, told);
        EXPECT_TRUE(t::another_stream_ends(p, stream, told)) << "a stream after it did not end";
        EXPECT_EQ(told, strings{"close:-1:whole"}) << t::stop::spelled(told);
    }
    {
        SCOPED_TRACE("an id never opened, then opened");
        t::stop::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        const auto first = p.client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
        p.server->stop_stream(p.connection, first, 0x9);
        EXPECT_TRUE(p.server->drain_events().empty()) << "a close was told of a stream the server does not know";
        p.client->send_stream_data(0, first, t::stop::bytes("b"), true);
        strings told;
        EXPECT_TRUE(t::exchange_until(p, [&] {
            t::stop::collect(*p.server, first, told);
            return told.size() >= 2;
        })) << "the stream of a stopped id did not end";
        EXPECT_TRUE(t::another_stream_ends(p, first, told)) << "a stream after it did not end";
        EXPECT_EQ(told, (strings{"data:1", "close:1:whole"})) << t::stop::spelled(told);
    }
    {
        SCOPED_TRACE("an open stream: the stop, then the whole close");
        t::stop::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        const auto stream = p.client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
        p.client->send_stream_data(0, stream, t::stop::bytes("first"), false);
        strings told;
        ASSERT_TRUE(t::exchange_until(p, [&] {
            t::stop::collect(*p.server, stream, told);
            return !told.empty();
        })) << "the server was not told the first bytes";
        p.server->stop_stream(p.connection, stream, 0x9);
        t::stop::collect(*p.server, stream, told);
        EXPECT_EQ(told, (strings{"data:5", "close:-2:half"})) << "the stop was not told at the call: " << t::stop::spelled(told);
        EXPECT_TRUE(t::exchange_until(p, [&] {
            t::stop::collect(*p.server, stream, told);
            return !told.empty() && told.back().ends_with(":whole");
        })) << "the whole close was not told after the stop";
        EXPECT_TRUE(t::another_stream_ends(p, stream, told)) << "a stream after it did not end";
        EXPECT_EQ(std::count(told.begin(), told.end(), std::string("close:-2:half")), 1) << t::stop::spelled(told);
        EXPECT_EQ(std::count_if(told.begin(), told.end(), [](auto const &one) { return one.ends_with(":whole"); }), 1)
            << t::stop::spelled(told);
    }
    for (const auto direction : {qb::io::quic::stream_direction::unidirectional, qb::io::quic::stream_direction::bidirectional}) {
        SCOPED_TRACE(std::string("an open stream: the stop, then a reset of ours, ")
                     + (direction == qb::io::quic::stream_direction::bidirectional ? "bidirectional" : "unidirectional"));
        t::stop::pair p;
        ASSERT_TRUE(p.connect()) << "the two backends did not handshake";
        const auto stream = p.client->open_stream(0, direction);
        p.client->send_stream_data(0, stream, t::stop::bytes("first"), false);
        strings told;
        ASSERT_TRUE(t::exchange_until(p, [&] {
            t::stop::collect(*p.server, stream, told);
            return !told.empty();
        })) << "the server was not told the first bytes";
        p.server->stop_stream(p.connection, stream, 0x9);
        p.server->reset_stream(p.connection, stream, 0x7);
        t::stop::collect(*p.server, stream, told);
        EXPECT_EQ(told, (strings{"data:5", "close:-2:half", "close:-1:whole"})) << "not told in the order of the calls, at the calls";
        EXPECT_TRUE(t::another_stream_ends(p, stream, told)) << "a stream after it did not end";
        EXPECT_EQ(told, (strings{"data:5", "close:-2:half", "close:-1:whole"})) << "told more after both: " << t::stop::spelled(told);
    }
}

/**
 * @test A stream that closes in the read its session ends on is told closed once
 * @brief Huly QB-1284: over real sockets, a client's unidirectional stream whose message and end come in one datagram. Its
 *        session disconnects on the message, or throws: the server resets the stream, which has closed already, and the
 *        program was told `finished` and then `reset` -- a program that frees or counts at the close did it twice. Then a
 *        second stream, the same: one close each.
 */
TEST(QuicHandshakeLoopback, AStreamThatClosesInTheReadItsSessionEndsOnIsToldClosedOnce) {
    namespace t = quic_handshake_told_once_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();
    for (const bool throws : {false, true}) {
        SCOPED_TRACE(throws ? "the session throws" : "the session disconnects");
        t::EndingServer server;
        server.throws = throws;
        qb::io::async::quic::endpoint client;
        establish_loopback(server, client);
        for (int i = 0; i < 2; ++i) {
            const auto stream = client.open_unidirectional_stream();
            client.send_stream_data(stream.id(), "boom", true);
            ASSERT_TRUE(pump_until([&] { return !server.closes[stream.id()].empty(); }, kHang)) << "the server was told no close";
        }
        for (auto const &[id, reasons] : server.closes) {
            EXPECT_EQ(reasons.size(), 1u) << "stream " << id;
            EXPECT_EQ(reasons.front(), qb::io::quic::stream_close_reason::finished) << "stream " << id;
        }
        client.close();
        server.close();
    }
    qb::io::async::listener::current.clear();
}

// Two hooks of these cases alone, defined with the others (quic_test_doubles.h) in qb-io's hooks variant (Huly QB-1284).
namespace qb::io::quic::test {
// The deadline the library gives now for a native server's connection, whatever the server keeps for it: a read, nothing of
// the server's moves. next_timeout() cannot say it: it brings the kept deadline up to date first.
std::optional<std::chrono::steady_clock::time_point> library_deadline(backend &server, std::uint64_t connection_id);
// The close of a connection whose deadline is deferred, told and listed with no settling in between: no public call and no
// failed allocation leaves that. False when the server holds no such connection, or its deadline is not deferred.
bool list_close_with_deferred_deadline(backend &server, std::uint64_t connection_id);
} // namespace qb::io::quic::test

namespace quic_server_expiry_test {
namespace h     = qb::io::quic::test;
using direction = qb::io::quic::stream_direction;
using clock     = std::chrono::steady_clock;

// A handshake that a loaded host stalls reads as a long round trip, and the library then holds a small send back for its
// pacing. Nothing here takes a datagram for granted after a send: what is held leaves at its side's own next deadline, where
// that side's timer is served as an endpoint serves it. kHang ends a wait that has failed, it paces none.
class QuicServerExpiry : public ::testing::Test {
protected:
    quic_handshake_order_test::peers p;
    std::uint64_t                    id = 0, stream = 0;
    const std::array<std::byte, 1>   bytes{std::byte{1}};

    void
    SetUp() override {
        ASSERT_TRUE(require_ssl_files());
        const auto ids = p.connect(1);
        ASSERT_EQ(ids.size(), 1u);
        id     = ids.front();
        stream = client().open_stream(direction::bidirectional);
        ASSERT_NO_FATAL_FAILURE(read_from_client(bytes));
        static_cast<void>(p.server->next_timeout()); // settle the read so every case starts from a clean key
        ASSERT_TRUE(h::kept_deadline(*p.server, id));
    }

    qb::io::quic::backend &
    client() {
        return *p.clients.front();
    }

    struct nothing {
        void
        operator()() const {}
    };

    static void
    serve_timer_at_its_deadline(qb::io::quic::backend &side, clock::time_point give_up) {
        std::this_thread::sleep_until(std::min(side.next_timeout(), give_up));
        side.on_timeout(clock::now());
    }

    /// `data` sent by the client and read by the server, until the server has told all of it. The server makes no write and
    /// its deadline is not asked. `before_datagram` runs before each datagram is read, `before_events` before each drain
    /// of the server's events -- the last one is the drain that told the end of `data`.
    template <typename BeforeDatagram = nothing, typename BeforeEvents = nothing>
    void
    read_from_client(std::span<const std::byte> data, BeforeDatagram before_datagram = {}, BeforeEvents before_events = {}) {
        const auto  give_up = clock::now() + kHang;
        std::size_t told    = 0;
        client().send_stream_data(0, stream, data, false);
        for (;;) {
            for (auto const &packet : client().drain_packets()) {
                before_datagram();
                p.server->on_udp_datagram({packet.local, packet.remote, packet.payload});
            }
            before_events();
            for (auto const &event : p.server->drain_events())
                if (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id == stream)
                    told += event.payload.size();
            if (told >= data.size())
                return;
            ASSERT_LT(clock::now(), give_up) << "the server was told " << told << " of the client's " << data.size() << " bytes";
            serve_timer_at_its_deadline(client(), give_up);
        }
    }

    /// Until what the server just sent has left a packet to collect.
    void
    wait_for_a_server_packet() {
        const auto give_up = clock::now() + kHang;
        while (!p.server->wants_write()) { // a send takes the pending attempt: from there only a packet makes it true
            ASSERT_LT(clock::now(), give_up) << "the server's send left no packet";
            serve_timer_at_its_deadline(*p.server, give_up);
        }
    }

    /// Everything exchanged and acknowledged both ways, each timer served when due: the server's next deadline is then its
    /// idle timeout, thirty seconds after the last packet.
    void
    quiet(std::vector<qb::io::quic::backend_event> *told = nullptr) { // what the server tells meanwhile
        const auto give_up = clock::now() + kHang;
        for (;;) {
            for (auto *const side : {&client(), p.server.get()})
                if (const auto now = clock::now(); side->next_timeout() <= now)
                    side->on_timeout(now);
            qb::io::test::deliver_quic_packets(client(), *p.server);
            qb::io::test::deliver_quic_packets(*p.server, client());
            static_cast<void>(client().drain_events());
            auto events = p.server->drain_events();
            if (told)
                std::move(events.begin(), events.end(), std::back_inserter(*told));
            const auto now = clock::now();
            ASSERT_LT(now, give_up) << "the connection never went quiet";
            if (client().wants_write() || p.server->wants_write())
                continue;
            const auto next = p.server->next_timeout();
            if (client().current_stats().bytes_in_flight == 0 && p.server->current_stats().bytes_in_flight == 0
                && next > now + std::chrono::seconds(1))
                return;
            std::this_thread::sleep_until(std::min({next, client().next_timeout(), give_up}));
        }
    }

    // One slot, so changing its key cannot change the heap order. Even when the library happens to
    // return exactly the same deadline, a missing refresh now leaves a different key for the oracle.
    void
    stale() {
        ASSERT_TRUE(h::plant_kept_state_error(*p.server, id, h::kept_state_family::deadline));
    }

    /// The kept deadline moved back to `now` or before, whatever the library's is.
    void
    stale_until_due(clock::time_point now) {
        for (int i = 0; i < 64 && *h::kept_deadline(*p.server, id) > now; ++i)
            stale();
        ASSERT_LE(*h::kept_deadline(*p.server, id), now);
    }

    std::uint64_t
    reads() const {
        return h::expiry_reads(*p.server, id).value();
    }

    std::uint64_t
    attempts() const {
        return h::write_attempts(*p.server, id).value();
    }

    void
    expect_due(std::uint64_t before) {
        const auto next = p.server->next_timeout(); // a direct caller can ask before the packet drain
        ASSERT_EQ(reads(), before + 1);
        const auto deadline = h::kept_deadline(*p.server, id);
        ASSERT_TRUE(deadline);
        ASSERT_NE(*deadline, clock::time_point::max());
        EXPECT_EQ(next, *deadline);
        EXPECT_EQ(p.server->next_timeout(), next);
        EXPECT_EQ(reads(), before + 1);
        // Only the listener sees this instant. Its child writes at the real clock, never a future time.
        const auto writes = h::write_attempts(*p.server, id).value();
        h::give_drain_time(*deadline);
        static_cast<void>(p.server->drain_packets());
        h::give_drain_time(std::nullopt);
        EXPECT_GT(h::write_attempts(*p.server, id).value(), writes);
    }

    void
    TearDown() override {
        h::give_drain_time(std::nullopt);
    }
};

/**
 * @test A read refreshes the deadline of the connection the packet reached
 * @brief QB-1284: a second packet for the established connection, with its stored deadline displaced.
 */
TEST_F(QuicServerExpiry, Read) {
    const auto before = reads();
    ASSERT_NO_FATAL_FAILURE(read_from_client(bytes, [this] { stale(); }));
    EXPECT_EQ(reads(), before);
    expect_due(before);
}

/**
 * @test The write made by a send refreshes the server deadline
 * @brief QB-1284: the server sends on a stream its peer opened.
 */
TEST_F(QuicServerExpiry, Write) {
    const auto before = reads();
    stale();
    p.server->send_stream_data(id, stream, bytes, false);
    expect_due(before);
}

/**
 * @test A packet drain that attempts a write refreshes the deadline
 * @brief QB-1284: the read in setup left an attempt due.
 */
TEST_F(QuicServerExpiry, PacketDrain) {
    const auto before = reads();
    stale();
    static_cast<void>(p.server->drain_packets());
    expect_due(before);
}

/**
 * @test Returning credit refreshes the server deadline before the next drain
 * @brief QB-1284: return the one byte the peer sent.
 */
TEST_F(QuicServerExpiry, Credit) {
    const auto before = reads();
    stale();
    p.server->extend_stream_credit(id, stream, 1);
    EXPECT_EQ(reads(), before);
    expect_due(before);
}

/**
 * @test Opening a stream refreshes the server deadline
 * @brief QB-1284: a server-initiated stream on an established connection.
 */
TEST_F(QuicServerExpiry, Open) {
    const auto before = reads();
    stale();
    static_cast<void>(p.server->open_stream(id, direction::unidirectional));
    expect_due(before);
}

/**
 * @test Resetting a stream refreshes the server deadline
 * @brief QB-1284: the reset's write is still owed when the server reads its deadline.
 */
TEST_F(QuicServerExpiry, Reset) {
    const auto before = reads();
    stale();
    p.server->reset_stream(id, stream, 1);
    expect_due(before);
}

/**
 * @test Stopping a stream refreshes the server deadline
 * @brief QB-1284: the server stops the half its peer writes.
 */
TEST_F(QuicServerExpiry, Stop) {
    const auto before = reads();
    stale();
    p.server->stop_stream(id, stream, 1);
    expect_due(before);
}

/**
 * @test Resets and stops made in any order share the sample of the write they owe, and each is told once
 * @brief QB-1284: each call read the library's deadline and settled every statistic of the listener, which no reset and no
 *        stop moves. Six streams of the server ended out of the order of their ids, one stopped then reset, one reset
 *        twice: no sample until the packet drain, one there, the statistics as they were, and one whole close for each
 *        stream reset, at its call, with nothing after it: only the stream stopped alone is told its peer's answer.
 */
TEST_F(QuicServerExpiry, ResetsAndStopsInAnyOrderShareOneSampleAndAreToldOnce) {
    using told_close = std::pair<std::uint64_t, bool>; // a stream, and whether one half of it alone closed
    std::vector<std::uint64_t> opened;
    for (int i = 0; i < 6; ++i) {
        opened.push_back(p.server->open_stream(id, direction::bidirectional));
        p.server->send_stream_data(id, opened.back(), bytes, false);
    }
    ASSERT_NO_FATAL_FAILURE(quiet());
    const auto before = reads();
    const auto counts = p.server->current_stats();
    for (const std::size_t i : {3u, 0u, 5u, 1u, 5u})
        p.server->reset_stream(id, opened[i], 7);
    for (const std::size_t i : {4u, 2u})
        p.server->stop_stream(id, opened[i], 7);
    p.server->reset_stream(id, opened[2], 7);
    const auto closes = [](std::vector<qb::io::quic::backend_event> const &events) {
        std::vector<told_close> of;
        for (auto const &event : events)
            if (event.type == qb::io::quic::backend_event::kind::stream_closed)
                of.emplace_back(event.stream_id, event.one_half);
        return of;
    };
    EXPECT_EQ(closes(p.server->drain_events()), (std::vector<told_close>{
                                                    {opened[3], false},
                                                    {opened[0], false},
                                                    {opened[5], false},
                                                    {opened[1], false},
                                                    {opened[4], true},
                                                    {opened[2], true},
                                                    {opened[2], false}
                                                }));
    EXPECT_EQ(reads(), before) << "a call, or the drain of events, sampled the deadline";
    EXPECT_EQ(p.server->current_stats().active_streams, counts.active_streams);
    EXPECT_EQ(p.server->current_stats().bytes_sent, counts.bytes_sent);
    const auto writes = attempts();
    qb::io::test::deliver_quic_packets(*p.server, client());
    EXPECT_GT(attempts(), writes) << "what the calls owed was not written";
    EXPECT_EQ(reads(), before + 1);
    std::vector<qb::io::quic::backend_event> after;
    ASSERT_NO_FATAL_FAILURE(quiet(&after));
    EXPECT_EQ(closes(after), (std::vector<told_close>{{opened[4], true}})) << "told more than the peer's reset of the half we stopped";
}

/**
 * @test A timer pass reinstalls the deadline after the writer runs
 * @brief QB-1284: move the key without advancing the library clock. The timer shares its writer's mark.
 */
TEST_F(QuicServerExpiry, Timeout) {
    const auto before = reads();
    const auto now    = clock::now();
    ASSERT_NO_FATAL_FAILURE(stale_until_due(now));
    p.server->on_timeout(now);
    expect_due(before);
}

/**
 * @test Draining data events does not sample the library's expiry again
 * @brief QB-1284: a stream event kept the child on the ready list, its delivery makes no library call. The deadline is
 *        asked after the read: the drain that tells the byte finds a clean key and leaves it.
 */
TEST_F(QuicServerExpiry, EventsKeepTheReadDeadline) {
    std::uint64_t                    before = 0;
    std::optional<clock::time_point> deadline;
    ASSERT_NO_FATAL_FAILURE(read_from_client(bytes, {}, [&] {
        static_cast<void>(p.server->next_timeout());
        before   = reads();
        deadline = h::kept_deadline(*p.server, id);
    }));
    ASSERT_TRUE(deadline);
    EXPECT_EQ(h::kept_deadline(*p.server, id), deadline);
    EXPECT_EQ(reads(), before);
}

/**
 * @test Collecting a server send before its next deadline needs no second write or expiry sample
 * @brief QB-1284: the send already drained the writer. Its packet still has to reach the listener.
 */
TEST_F(QuicServerExpiry, CollectWrittenPackets) {
    p.server->send_stream_data(id, stream, bytes, false);
    ASSERT_NO_FATAL_FAILURE(wait_for_a_server_packet());
    const auto before = reads();
    const auto writes = h::write_attempts(*p.server, id);
    h::give_drain_time(clock::time_point::min());
    const auto packets = p.server->drain_packets();
    h::give_drain_time(std::nullopt);
    EXPECT_FALSE(packets.empty());
    EXPECT_EQ(h::write_attempts(*p.server, id), writes);
    EXPECT_EQ(reads(), before);
}

/**
 * @test Returning zero bytes does not read the library deadline
 * @brief QB-1284: the credit call returned before entering the library.
 */
TEST_F(QuicServerExpiry, ZeroCredit) {
    const auto before = reads();
    p.server->extend_stream_credit(id, stream, 0);
    EXPECT_EQ(reads(), before);
}

/**
 * @test A read and all its credits need only the writer's expiry sample
 * @brief QB-1284: the drain of events between the read and the credits cannot force an early sample.
 */
TEST_F(QuicServerExpiry, AReadAndItsCreditsShareOneSample) {
    const auto                     before = reads();
    const std::array<std::byte, 8> body{};
    ASSERT_NO_FATAL_FAILURE(read_from_client(body)); // its events drained
    for (std::size_t i = 0; i < body.size(); ++i)
        p.server->extend_stream_credit(id, stream, 1);
    ASSERT_EQ(reads(), before);
    static_cast<void>(p.server->drain_packets());
    EXPECT_EQ(reads(), before + 1);
    static_cast<void>(p.server->next_timeout());
    EXPECT_EQ(reads(), before + 1);
}

/**
 * @test A credit is counted as work to write even where a reset or a stop already deferred its connection's deadline
 * @brief QB-1284: a reset and a stop owe an attempt that wants_write() does not tell, and defer the deadline; the credit
 *        after them took the deferral for its own and told nothing. A driver gated on wants_write() drained nothing.
 */
TEST_F(QuicServerExpiry, ACreditAfterAResetOrAStopIsWorkToWrite) {
    for (bool const reset : {true, false}) {
        SCOPED_TRACE(reset ? "a reset" : "a stop");
        const auto other = client().open_stream(direction::bidirectional); // its own: a stream reset has nothing left to stop
        client().send_stream_data(0, other, bytes, false);
        ASSERT_NO_FATAL_FAILURE(quiet());
        ASSERT_FALSE(p.server->wants_write());
        const auto before = reads();
        if (reset)
            p.server->reset_stream(id, other, 7);
        else
            p.server->stop_stream(id, other, 7);
        ASSERT_FALSE(p.server->wants_write()) << "the premise: a direct driver drains after it unasked";
        p.server->extend_stream_credit(id, stream, 1);
        EXPECT_TRUE(p.server->wants_write());
        EXPECT_EQ(reads(), before) << "its deadline is still the writer's to read";
        EXPECT_FALSE(p.server->drain_packets().empty());
        ASSERT_NO_FATAL_FAILURE(quiet());
    }
}

/**
 * @test A packet already waiting for collection cannot pay a later read's or credit's write attempt
 * @brief QB-1284: keep the send's packet and exclude the deadline as a cause for the write. One drain must suffice.
 */
TEST_F(QuicServerExpiry, AReadOrCreditAfterASendStillGetsItsWrite) {
    for (bool const credit : {false, true}) {
        SCOPED_TRACE(credit ? "returned credit" : "received packet");
        p.server->send_stream_data(id, stream, bytes, false);
        ASSERT_NO_FATAL_FAILURE(wait_for_a_server_packet());
        if (credit)
            p.server->extend_stream_credit(id, stream, 1);
        else
            ASSERT_NO_FATAL_FAILURE(read_from_client(bytes));
        const auto before = attempts();
        h::give_drain_time(clock::time_point::min());
        const auto packets = p.server->drain_packets();
        h::give_drain_time(std::nullopt);
        EXPECT_FALSE(packets.empty());
        EXPECT_EQ(attempts(), before + 1);
        EXPECT_FALSE(p.server->wants_write());
        static_cast<void>(p.server->drain_events());
    }
}

/**
 * @test A close takes the place of a pending expiry
 * @brief QB-1284: a close is immediately due, then leaves the heap when told, without a library sample.
 */
TEST_F(QuicServerExpiry, CloseReplacesADeferredDeadline) {
    const auto before = reads();
    p.server->extend_stream_credit(id, stream, 1);
    p.server->close_connection(id, 0, "done");
    EXPECT_LE(p.server->next_timeout(), clock::now());
    EXPECT_EQ(reads(), before);
    static_cast<void>(p.server->drain_events());
    EXPECT_EQ(p.server->next_timeout(), clock::time_point::max());
    EXPECT_FALSE(h::kept_deadline(*p.server, id));
}

/**
 * @test A close listed while its connection's deadline is deferred lets that deadline go; a build with assertions says so
 * @brief QB-1284: each call that tells a close reads the deadline as it settles, so the state is staged through a hook. The
 *        next drain of events erases the connection: linked still, the listener's list would keep its address, and
 *        next_timeout() read the connection freed.
 */
TEST_F(QuicServerExpiry, AListedCloseLetsGoOfADeferredDeadline) {
    p.server->extend_stream_credit(id, stream, 1); // the deadline waits for the write
#ifndef NDEBUG
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(static_cast<void>(h::list_close_with_deferred_deadline(*p.server, id)), "listed closed with its deadline still deferred");
#else
    ASSERT_TRUE(h::list_close_with_deferred_deadline(*p.server, id));
    // The oracle walks the list after this call. next_timeout() would empty the list first and hide a link left behind.
    EXPECT_EQ(p.server->current_stats().active_connections, 0u);
    EXPECT_FALSE(h::kept_deadline(*p.server, id));
    static_cast<void>(p.server->drain_events()); // erased
    EXPECT_FALSE(h::write_attempts(*p.server, id));
    EXPECT_EQ(p.server->next_timeout(), clock::time_point::max());
#endif
}

/**
 * @test A timer call can be the first reader of the deadline after a credit
 * @brief QB-1284: the kept key is due, the library's own deadline seconds away. The pass is given the clock's time, one the
 *        connection could be served at: served all the same, it would show as a write attempt.
 */
TEST_F(QuicServerExpiry, TimerChecksThePendingDeadlineBeforeTakingTheDue) {
    ASSERT_NO_FATAL_FAILURE(quiet());
    const auto now = clock::now();
    ASSERT_NO_FATAL_FAILURE(stale_until_due(now));
    const auto before  = attempts();
    const auto samples = reads();
    p.server->extend_stream_credit(id, stream, 1);
    p.server->on_timeout(now);
    EXPECT_EQ(attempts(), before) << "a connection was served before its deadline";
    EXPECT_EQ(reads(), samples + 1);
    EXPECT_GT(p.server->next_timeout(), now);
    for (auto const &event : p.server->drain_events())
        EXPECT_NE(event.type, qb::io::quic::backend_event::kind::connection_closed) << event.text;
    EXPECT_TRUE(h::kept_deadline(*p.server, id)) << "the connection is no longer open";
}

/**
 * @test A timer pass serves the connection a read made due before the deadline the listener keeps
 * @brief QB-1284: the connection quiet, its kept deadline seconds away, a read gives the library an acknowledgement to send
 *        within milliseconds. Nothing is drained and nothing asks the deadline: the timer, called once the library's own is
 *        reached, is the first to read it. One pass, one write attempt, the acknowledgement written.
 */
TEST_F(QuicServerExpiry, ATimerPassServesWhatAReadMadeDueBeforeTheKeptDeadline) {
    ASSERT_NO_FATAL_FAILURE(quiet());
    const auto kept = h::kept_deadline(*p.server, id);
    ASSERT_NO_FATAL_FAILURE(read_from_client(bytes));
    ASSERT_EQ(h::kept_deadline(*p.server, id), kept) << "the read's deadline was sampled: the case proves nothing";
    const auto due = h::library_deadline(*p.server, id).value();
    ASSERT_LT(due, *kept) << "the read made nothing due earlier: the case proves nothing";
    const auto before = attempts();
    std::this_thread::sleep_until(due);
    p.server->on_timeout(clock::now());
    EXPECT_EQ(attempts(), before + 1) << "the timer pass left out a connection that was due";
    h::give_drain_time(clock::time_point::min());
    EXPECT_FALSE(p.server->drain_packets().empty());
    EXPECT_EQ(attempts(), before + 1) << "the packet was the drain's, not the timer's";
}

/**
 * @test A packet drain gives one attempt to a connection whose kept deadline is due and whose own is not
 * @brief QB-1284: the kept key is due, the library's deadline seconds away, and a credit has made a write due. The drain compares the
 *        kept key without asking the library: the attempt it owes and the credit's are one, and the only reading is the one after it.
 */
TEST_F(QuicServerExpiry, ADrainGivesOneAttemptWhenOnlyTheKeptDeadlineIsDue) {
    ASSERT_NO_FATAL_FAILURE(quiet());
    const auto now = clock::now();
    ASSERT_NO_FATAL_FAILURE(stale_until_due(now));
    p.server->extend_stream_credit(id, stream, 1);
    ASSERT_LE(*h::kept_deadline(*p.server, id), now) << "the credit's deadline was sampled: the case proves nothing";
    ASSERT_GT(h::library_deadline(*p.server, id).value(), now) << "the library's deadline is due too: the case proves nothing";
    const auto before  = attempts();
    const auto samples = reads();
    h::give_drain_time(now);
    static_cast<void>(p.server->drain_packets());
    EXPECT_EQ(attempts(), before + 1);
    EXPECT_EQ(reads(), samples + 1) << "the drain asked the library before its write";
}

/**
 * @test A packet drain serves the connection a read made due before the deadline the listener keeps
 * @brief QB-1284: the connection quiet, its kept deadline seconds away, a read gives the library an acknowledgement to send within
 *        milliseconds. Nothing asks the deadline: the drain, made once the library's own is reached, does not find the connection due. The
 *        write the read left pending serves it in that same drain: one attempt, the acknowledgement written.
 */
TEST_F(QuicServerExpiry, ADrainServesWhatAReadMadeDueBeforeTheKeptDeadline) {
    ASSERT_NO_FATAL_FAILURE(quiet());
    const auto kept = h::kept_deadline(*p.server, id);
    ASSERT_NO_FATAL_FAILURE(read_from_client(bytes));
    ASSERT_EQ(h::kept_deadline(*p.server, id), kept) << "the read's deadline was sampled: the case proves nothing";
    const auto due = h::library_deadline(*p.server, id).value();
    ASSERT_LT(due, *kept) << "the read made nothing due earlier: the case proves nothing";
    const auto before  = attempts();
    const auto samples = reads();
    std::this_thread::sleep_until(due);
    h::give_drain_time(due); // before the kept deadline however late the thread wakes
    EXPECT_FALSE(p.server->drain_packets().empty()) << "the acknowledgement was not written";
    EXPECT_EQ(attempts(), before + 1);
    EXPECT_EQ(reads(), samples + 1) << "the drain asked the library before its write";
}

} // namespace quic_server_expiry_test

/**
 * @test A turn that tells the close of every connection of a native server visits each connection a few times, not once
 *       a close
 * @brief Huly QB-1284: the endpoint reads its backend's statistics at every close it dispatches (current_stats()), which
 *        a listener answers from the sums it keeps. 200 connections, the server's close(), then one turn as the endpoint
 *        makes it -- its deadline and its write test twice, its packets and its events twice, the statistics three times
 *        and once for every close told --: the connections the listener's walks visited in that turn, counted by its
 *        listener's own count (the hooks' variant): the packet drain that sends each close and the event drain that
 *        tells it, 2 c at most for c = 200 closes; and the active connections the statistics count at each close told,
 *        none: a close listed is no longer an active connection, before the drain after erases it. No clock is read.
 */
TEST(QuicNativeServerTurn, ATurnThatTellsEveryCloseVisitsEachConnectionAFewTimesNotOnceAClose) {
    namespace t = quic_handshake_order_test;
    ASSERT_TRUE(require_ssl_files());
    t::peers          p;
    const auto        connected = p.connect(200);
    const std::size_t c         = connected.size();
    ASSERT_EQ(c, 200u) << "the peers did not all connect";
    p.server->close(5, "the server's close");
    const auto    before = qb::io::quic::test::server_children_visited(*p.server);
    std::size_t   told   = 0;
    std::uint64_t active = 0; // the most connections counted active at a close told: the closes are listed, not erased
    for (int half = 0; half < 2; ++half) {
        static_cast<void>(p.server->next_timeout());
        static_cast<void>(p.server->wants_write());
        static_cast<void>(p.server->drain_packets());
        for (auto const &event : p.server->drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id != 0) {
                ++told;
                // the endpoint's read at each close it dispatches
                active = std::max(active, p.server->current_stats().active_connections);
            }
        }
    }
    for (int sample = 0; sample < 3; ++sample)
        static_cast<void>(p.server->current_stats());
    const auto visited = qb::io::quic::test::server_children_visited(*p.server) - before;
    const auto bound   = 2 * c;
    std::cout << "[  COST    ] " << c << " closes told in one turn: " << visited << " connections visited, bound " << bound << '\n';
    ASSERT_EQ(told, c) << "not every close was told in the turn";
    EXPECT_LE(visited, bound);
    EXPECT_EQ(active, 0u) << "a connection whose close is listed is counted active when its close is told";
    EXPECT_EQ(p.server->current_stats().active_connections, 0u) << "a connection told closed is still counted";
}

/**
 * @test A timer pass of a native server with nothing due visits no connection, and its deadline is read without a walk
 * @brief Huly QB-1284: a timer pass serves the connections due at its time only, and next_timeout() reads the earliest
 *        kept deadline without a walk. 200 connections held idle: a pass at a time before the earliest deadline, and
 *        the deadline read twice, visit none. The clock is read as the time the library is given, never in a verdict.
 */
TEST(QuicNativeServerTurn, ATimerPassWithNothingDueVisitsNoConnection) {
    namespace t = quic_handshake_order_test;
    ASSERT_TRUE(require_ssl_files());
    t::peers   p;
    const auto c = p.connect(200).size();
    ASSERT_EQ(c, 200u) << "the peers did not all connect";
    // ngtcp2 takes no time earlier than one it was given (an assertion of its conn_update_timestamp): a pass's time is
    // the clock read after the last call, as the library's input. Passes at that time serve what is due until the
    // earliest deadline lies after it -- then a time exists at which nothing is due.
    auto at   = std::chrono::steady_clock::now();
    auto next = p.server->next_timeout();
    for (int pass = 0; pass < 100 && next <= at; ++pass) {
        p.server->on_timeout(at);
        at   = std::chrono::steady_clock::now();
        next = p.server->next_timeout();
    }
    ASSERT_NE(next, std::chrono::steady_clock::time_point::max()) << "an idle connection has no deadline: the case proves nothing";
    ASSERT_GT(next, at) << "the connections never had a deadline ahead of the time they were given";
    const auto before = qb::io::quic::test::server_children_visited(*p.server);
    p.server->on_timeout(at); // before the earliest deadline: nothing is due
    EXPECT_EQ(p.server->next_timeout(), next) << "a pass with nothing due moved the earliest deadline";
    const auto idle_pass = qb::io::quic::test::server_children_visited(*p.server) - before;
    std::cout << "[  COST    ] " << c << " idle connections, a timer pass with nothing due and two reads of the deadline: " << idle_pass
              << " connections visited\n";
    EXPECT_EQ(idle_pass, 0u);
}

/**
 * @test A turn of a native server in which one connection among 200 idle ones has work visits that connection alone, and
 *       gives no other a write attempt
 * @brief Huly QB-1284: a drain visits the connections that have work and those due at its time. 200 connections held
 *        idle; one peer sends a stream's bytes, read by the server; the turn the endpoint makes of it (the deadline and
 *        the write test twice, the packets and the events twice): the packet drain that answers the read and the event
 *        drain that tells its bytes visit that connection, twice in all, and no other connection is given a write
 *        attempt (counted per connection by the hooks). Then a send made outside any dispatch, on that connection: its
 *        flush visits that one alone. The drains' time is given (the hooks), one at which no idle connection is due:
 *        the clock is read as the time the library is given, never in a verdict.
 */
TEST(QuicNativeServerTurn, OneConnectionWithWorkAmongIdleOnesIsTheOnlyOneATurnVisitsOrWritesTo) {
    namespace t = quic_handshake_order_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers   p;
    const auto ids = p.connect(200);
    ASSERT_EQ(ids.size(), 200u) << "the peers did not all connect";
    auto at   = std::chrono::steady_clock::now(); // what the handshakes left due: served at the clock's time, drained
    auto next = p.server->next_timeout();
    for (int pass = 0; pass < 100 && next <= at; ++pass) {
        p.server->on_timeout(at);
        static_cast<void>(p.server->drain_packets());
        static_cast<void>(p.server->drain_events());
        at   = std::chrono::steady_clock::now();
        next = p.server->next_timeout();
    }
    for (int round = 0; round < 2; ++round) {
        static_cast<void>(p.server->drain_packets());
        static_cast<void>(p.server->drain_events());
    }
    ASSERT_GT(p.server->next_timeout(), at) << "a connection is still due: the connections are not idle";
    h::give_drain_time(at); // the turn's drains at a time no idle connection is due at, whatever the clock reads meanwhile
    std::vector<std::uint64_t> attempts, reads;
    for (const auto id : ids) {
        attempts.push_back(h::write_attempts(*p.server, id).value_or(0));
        reads.push_back(h::expiry_reads(*p.server, id).value());
    }
    constexpr std::size_t k      = 100; // the active one
    auto                 &client = *p.clients[k];
    const auto            stream = client.open_stream(qb::io::quic::stream_direction::bidirectional);
    const auto            bytes  = std::array<std::byte, 5>{std::byte{'h'}, std::byte{'e'}, std::byte{'l'}, std::byte{'l'}, std::byte{'o'}};
    client.send_stream_data(0, stream, bytes, false);
    const auto before = h::server_children_visited(*p.server);
    qb::io::test::deliver_quic_packets(client, *p.server);
    for (int half = 0; half < 2; ++half) {
        static_cast<void>(p.server->next_timeout());
        static_cast<void>(p.server->wants_write());
        static_cast<void>(p.server->drain_packets());
        static_cast<void>(p.server->drain_events());
    }
    const auto turn = h::server_children_visited(*p.server) - before;
    std::cout << "[  COST    ] " << ids.size() << " connections, one with a stream's bytes, its turn: " << turn << " connections visited\n";
    EXPECT_LE(turn, 2u) << "a drain visited a connection that has no work";
    std::size_t others_written = 0;
    for (std::size_t i = 0; i < ids.size(); ++i)
        if (i != k && h::write_attempts(*p.server, ids[i]).value_or(0) != attempts[i])
            ++others_written;
    EXPECT_EQ(others_written, 0u) << "connections with nothing due were given a write attempt";
    EXPECT_GT(h::write_attempts(*p.server, ids[k]).value_or(0), attempts[k]) << "the connection with work was not written to";

    for (std::size_t i = 0; i < ids.size(); ++i)
        if (i != k) {
            EXPECT_EQ(h::expiry_reads(*p.server, ids[i]), reads[i]) << "a turn sampled an idle peer's expiry";
        }

    const auto before_send = h::server_children_visited(*p.server);
    p.server->send_stream_data(ids[k], stream, bytes, false); // outside any dispatch: the endpoint flushes after it
    static_cast<void>(p.server->drain_packets());
    const auto flush = h::server_children_visited(*p.server) - before_send;
    h::give_drain_time(std::nullopt);
    std::cout << "[  COST    ] a send outside a dispatch on one connection among " << ids.size() << ", its flush: " << flush
              << " connection(s) visited\n";
    EXPECT_EQ(flush, 1u);
}

/**
 * @test A drain of a native server gives a write attempt to the connection whose deadline is due at its time, and to no
 *       idle connection, with no timer pass
 * @brief Huly QB-1284: what ngtcp2 sends once a time has passed -- an ACK after its delay, the rest of a flight -- goes
 *        out at the first packet drain after it, timer pass or not: a drain visits the connections with work and those
 *        due at its time. 200 connections held idle (what the
 *        handshakes left served, by passes at the clock's time); then one drain whose time is the earliest deadline
 *        (given through the hooks: it is compared with the kept deadlines only, never given to ngtcp2): the connection
 *        whose deadline it is gets one write attempt, every other connection none.
 */
TEST(QuicNativeServerTurn, ADrainGivesAWriteAttemptToTheConnectionDueAtItsTimeAndToNoIdleOne) {
    namespace t = quic_handshake_order_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers   p;
    const auto ids = p.connect(200);
    ASSERT_EQ(ids.size(), 200u) << "the peers did not all connect";
    auto at   = std::chrono::steady_clock::now();
    auto next = p.server->next_timeout();
    for (int pass = 0; pass < 100 && next <= at; ++pass) { // what is due at the clock's time, served and drained
        p.server->on_timeout(at);
        static_cast<void>(p.server->drain_packets());
        static_cast<void>(p.server->drain_events());
        at   = std::chrono::steady_clock::now();
        next = p.server->next_timeout();
    }
    for (int round = 0; round < 2; ++round) { // the write each pass owed, given; what it left, drained
        static_cast<void>(p.server->drain_packets());
        static_cast<void>(p.server->drain_events());
    }
    next = p.server->next_timeout();
    ASSERT_NE(next, std::chrono::steady_clock::time_point::max()) << "no connection has a deadline: the case proves nothing";
    std::vector<std::uint64_t> attempts;
    for (const auto id : ids)
        attempts.push_back(h::write_attempts(*p.server, id).value_or(0));
    h::give_drain_time(next);
    static_cast<void>(p.server->drain_packets());
    static_cast<void>(p.server->drain_events());
    h::give_drain_time(std::nullopt);
    std::size_t written = 0, attempts_given = 0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto given = h::write_attempts(*p.server, ids[i]).value_or(0) - attempts[i];
        written += given > 0 ? 1 : 0;
        attempts_given += given;
    }
    std::cout << "[  COST    ] " << ids.size() << " idle connections, a drain at the earliest deadline: " << written << " connection(s) given "
              << attempts_given << " write attempt(s)\n";
    EXPECT_EQ(written, 1u) << "the connection due at the drain's time is the only one a drain must write to";
    EXPECT_EQ(attempts_given, 1u);
}

/**
 * @test Two native servers on two threads each count the connections their own listener visits
 * @brief Huly QB-1284: the oracle's count of the visits is the listener's, written by its own calls only -- two servers
 *        on two cores share no object. Each thread connects 20 peers to its server, then makes one turn of it; the two
 *        turns are the same, so each reads the same count of its own. Under ThreadSanitizer, a count that both write is
 *        a race it reports.
 */
TEST(QuicNativeServerTurn, TwoServersOnTwoThreadsEachCountTheirOwnListenersVisits) {
    namespace t = quic_handshake_order_test;
    ASSERT_TRUE(require_ssl_files());
    std::array<std::uint64_t, 2> visited{};
    std::array<std::size_t, 2>   connected{};
    const auto                   serve = [&](std::size_t k) {
        t::peers p;
        connected[k]      = p.connect(20).size();
        const auto before = qb::io::quic::test::server_children_visited(*p.server);
        static_cast<void>(p.server->next_timeout());
        static_cast<void>(p.server->drain_packets());
        static_cast<void>(p.server->drain_events());
        visited[k] = qb::io::quic::test::server_children_visited(*p.server) - before;
    };
    // Their drains at a time before every deadline: what a drain visits is then the same in both turns, whatever the
    // clock reads (a connection due at a drain's time is visited too). Given before the threads start: they only read it.
    qb::io::quic::test::give_drain_time(std::chrono::steady_clock::time_point{});
    std::thread one(serve, 0), two(serve, 1);
    one.join();
    two.join();
    qb::io::quic::test::give_drain_time(std::nullopt);
    ASSERT_EQ(connected[0], 20u);
    ASSERT_EQ(connected[1], 20u);
    EXPECT_EQ(visited[0], visited[1]) << "a server's count holds another listener's visits";
}

namespace quic_handshake_ready_test {

// A native server and in-memory peers, each handshaken by hand (no socket, no loop); the server's packets routed to
// the peer whose address they carry.
struct peers {
    std::unique_ptr<qb::io::quic::backend>              server = qb::io::quic::make_native_backend();
    std::vector<std::unique_ptr<qb::io::quic::backend>> clients;
    std::vector<std::uint64_t>                          ids;

    void
    start(std::size_t n, qb::io::quic::settings const &client_settings) {
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = ssl_resource_path("cert.pem");
        server_tls.private_key_file = ssl_resource_path("key.pem");
        server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, server_tls);
        for (std::size_t i = 0; i < n; ++i) {
            auto c = qb::io::quic::make_native_backend();
            c->configure(client_settings);
            qb::io::quic::tls_config client_tls;
            client_tls.server_name = "localhost";
            client_tls.verify_peer = false;
            c->start_client(qb::io::endpoint{"127.0.0.1", static_cast<std::uint16_t>(54321 + i)}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"},
                            client_tls);
            bool          connected = false;
            std::uint64_t id        = 0;
            drive_two_backend_handshake(*c, *server, connected, id);
            static_cast<void>(server->drain_events());
            static_cast<void>(c->drain_events());
            ids.push_back(connected ? id : 0);
            clients.push_back(std::move(c));
        }
    }

    // The server's packets to their peers: the number routed.
    std::size_t
    route_server() {
        std::size_t routed = 0;
        for (auto &packet : server->drain_packets()) {
            const std::size_t i = static_cast<std::size_t>(packet.remote.port()) - 54321;
            if (i < clients.size()) {
                clients[i]->on_udp_datagram(
                    {packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}});
                ++routed;
            }
        }
        return routed;
    }

    void
    route_clients() {
        for (auto &c : clients)
            deliver_quic_packets(*c, *server);
    }

    // The timers that are due, as an endpoint's loop serves them: what a pacing holds back leaves by them.
    void
    serve_timers() {
        const auto serve = [](qb::io::quic::backend &side) {
            if (const auto now = std::chrono::steady_clock::now(); side.next_timeout() <= now)
                side.on_timeout(now);
        };
        serve(*server);
        for (auto &c : clients)
            serve(*c);
    }

    // Everything exchanged and acknowledged, each timer served when due, the server's events drained: nothing is in flight, or
    // held back for the pacing, and the server's next deadline is an idle timeout. False past ten seconds.
    [[nodiscard]] bool
    quiet() {
        const auto give_up = std::chrono::steady_clock::now() + kHang;
        while (std::chrono::steady_clock::now() < give_up) {
            auto next   = give_up;
            bool moving = false;
            serve_timers();
            route_server();
            route_clients();
            static_cast<void>(server->drain_events());
            const auto look = [&](qb::io::quic::backend &side) {
                moving = moving || side.wants_write() || side.current_stats().bytes_in_flight != 0;
                next   = std::min(next, side.next_timeout());
            };
            look(*server);
            for (auto &c : clients)
                look(*c);
            if (!moving && server->next_timeout() > std::chrono::steady_clock::now() + std::chrono::seconds(1))
                return true;
            if (!server->wants_write())
                std::this_thread::sleep_until(std::min(next, std::chrono::steady_clock::now() + std::chrono::milliseconds(1)));
        }
        return false;
    }
};

inline std::span<const std::byte>
bytes_of(std::string const &text) {
    return {reinterpret_cast<const std::byte *>(text.data()), text.size()};
}

} // namespace quic_handshake_ready_test

/**
 * @test A connection whose peer withholds its credit is neither visited nor given a write attempt by a drain, and its
 *       bytes arrive once the peer grants it
 * @brief Huly QB-1284: a connection is in its listener's list while a write attempt made now can give a datagram or an
 *        event. Bytes that wait for the peer's credit wait for a read, which makes the attempt due. 100 peers that let
 *        the server send 16 bytes on a stream it opens; the server sends 64 on one stream of each; then one turn with no
 *        input (the packets and the events twice, at a time no deadline has reached, given through the hooks): no
 *        connection visited, no write attempt, no packet. Then every peer grants the credit: every byte arrives.
 */
TEST(QuicNativeServerTurn, AConnectionWhosePeerWithholdsItsCreditIsNeitherVisitedNorAttemptedUntilItGrantsIt) {
    namespace t = quic_handshake_ready_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers               p;
    qb::io::quic::settings withholding;
    withholding.max_stream_data_bidi_remote = 16; // what a peer lets the server send on a stream the server opens
    constexpr std::size_t n                 = 100;
    p.start(n, withholding);
    ASSERT_EQ(static_cast<std::size_t>(std::count_if(p.ids.begin(), p.ids.end(), [](auto id) { return id != 0; })), n)
        << "the peers did not all connect";
    const std::string          payload(64, 'w');
    std::vector<std::uint64_t> streams, got(n, 0);
    for (const auto id : p.ids) {
        streams.push_back(p.server->open_stream(id, qb::io::quic::stream_direction::bidirectional));
        p.server->send_stream_data(id, streams.back(), t::bytes_of(payload), false);
    }
    const auto take = [&] {
        for (std::size_t i = 0; i < n; ++i)
            for (auto const &event : p.clients[i]->drain_events())
                if (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id == streams[i])
                    got[i] += event.payload.size();
    };
    // What the credit lets through, and the acknowledgements, until a round brings the server nothing it has to answer: on a
    // loaded host a peer's packet can come in the tenth, and the turn below would then have an input.
    for (int round = 0; round < 10 || p.server->wants_write(); ++round) {
        ASSERT_LT(round, 1000) << "the peers never went quiet";
        p.serve_timers();
        p.route_server();
        p.route_clients();
        static_cast<void>(p.server->drain_events());
        take();
    }
    std::size_t parked = 0;
    for (const auto id : p.ids)
        if (auto queued = h::queued_stream(*p.server, id); queued && queued->first > 0)
            ++parked;
    ASSERT_EQ(parked, n) << "the peers' credit held nothing back: the case proves nothing";
    std::vector<std::uint64_t> attempts;
    for (const auto id : p.ids)
        attempts.push_back(h::write_attempts(*p.server, id).value_or(0));
    h::give_drain_time(std::chrono::steady_clock::time_point{}); // before every deadline: nothing is due at the drains
    const auto  before  = h::server_children_visited(*p.server);
    std::size_t packets = 0;
    for (int half = 0; half < 2; ++half) {
        packets += p.server->drain_packets().size();
        static_cast<void>(p.server->drain_events());
    }
    const auto visited = h::server_children_visited(*p.server) - before;
    h::give_drain_time(std::nullopt);
    std::uint64_t given = 0;
    for (std::size_t i = 0; i < n; ++i)
        given += h::write_attempts(*p.server, p.ids[i]).value_or(0) - attempts[i];
    std::cout << "[  COST    ] " << n << " connections whose peer withholds its credit, one turn with no input: " << visited
              << " connections visited, " << given << " write attempts, " << packets << " packets\n";
    EXPECT_EQ(visited, 0u);
    EXPECT_EQ(given, 0u);
    EXPECT_EQ(packets, 0u);
    for (std::size_t i = 0; i < n; ++i)
        p.clients[i]->extend_stream_credit(0, streams[i], 1 << 20);
    std::uint64_t total = 0;
    for (const auto give_up = std::chrono::steady_clock::now() + kHang;
         total < n * payload.size() && std::chrono::steady_clock::now() < give_up;) {
        p.serve_timers();
        p.route_clients();
        static_cast<void>(p.server->drain_events());
        p.route_server();
        take();
        total = std::accumulate(got.begin(), got.end(), std::uint64_t{0});
    }
    EXPECT_EQ(total, n * payload.size()) << "the bytes held for the peers' credit did not all arrive once it was granted";
}

/**
 * @test A DATAGRAM alone refreshes the listener's deadline after its write
 * @brief QB-1284: start with a clean key so no pending stream read can supply the refresh.
 */
TEST(QuicNativeServerTurn, ADatagramWriteRefreshesItsDeadline) {
    namespace t = quic_handshake_ready_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers               p;
    qb::io::quic::settings datagrams;
    datagrams.enable_datagrams        = true;
    datagrams.max_datagram_frame_size = 1200;
    p.server->configure(datagrams);
    p.start(1, datagrams);
    ASSERT_NE(p.ids[0], 0u);
    const auto id = p.ids[0];
    static_cast<void>(p.server->next_timeout());
    const auto before = h::expiry_reads(*p.server, id).value();
    ASSERT_TRUE(h::plant_kept_state_error(*p.server, id, h::kept_state_family::deadline));
    p.server->send_datagram(id, t::bytes_of("data"));
    const auto next = p.server->next_timeout();
    EXPECT_EQ(h::expiry_reads(*p.server, id).value(), before + 1);
    EXPECT_EQ(next, h::kept_deadline(*p.server, id).value());
}

/**
 * @test A connection whose DATAGRAM waits behind a full congestion window is neither visited nor given a write attempt by a
 *       drain, and the DATAGRAM arrives once the acknowledgements are read
 * @brief Huly QB-1284: a DATAGRAM the library cannot send yet waits for what a read brings -- the acknowledgement that
 *        opens the window --, not for a drain. DATAGRAMs on at both ends; one peer; the server sends 60 000 stream bytes
 *        and, its timer served at the pacing instants and the peer's acknowledgements never handed back, fills the
 *        window; then it sends a DATAGRAM of 100 bytes, its packets handed to the peer: the peer has no DATAGRAM and the
 *        window has no room for another packet. One turn with no input (the packets and the events, at a time no
 *        deadline has reached, given through the hooks): no connection visited, no write attempt, no packet. Then both
 *        ways, timers at the clock's time: the DATAGRAM arrives.
 */
TEST(QuicNativeServerTurn, ADatagramWaitingBehindAFullWindowLeavesItsConnectionUnvisitedUntilAReadOpensIt) {
    namespace t = quic_handshake_ready_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers               p;
    qb::io::quic::settings datagrams;
    datagrams.enable_datagrams        = true;
    datagrams.max_datagram_frame_size = 1200;
    p.server->configure(datagrams);
    p.start(1, datagrams);
    ASSERT_NE(p.ids[0], 0u) << "the peer did not connect";
    const auto    id   = p.ids[0];
    auto         &peer = *p.clients[0];
    std::uint64_t told = 0;
    const auto    take = [&] {
        for (auto const &event : peer.drain_events())
            told += event.type == qb::io::quic::backend_event::kind::datagram ? 1 : 0;
    };
    const auto both_ways = [&](std::chrono::microseconds pause) { // timers at the clock's time, both ways
        std::this_thread::sleep_for(pause);
        if (p.server->next_timeout() <= std::chrono::steady_clock::now())
            p.server->on_timeout(std::chrono::steady_clock::now());
        if (peer.next_timeout() <= std::chrono::steady_clock::now())
            peer.on_timeout(std::chrono::steady_clock::now());
        p.route_server();
        take();
        p.route_clients();
        static_cast<void>(p.server->drain_events());
    };
    ASSERT_TRUE(p.quiet()) << "the handshake's tail was never acknowledged";
    const auto stream = p.server->open_stream(id, qb::io::quic::stream_direction::bidirectional);
    p.server->send_stream_data(id, stream, t::bytes_of(std::string(60000, 'f')), false);
    // The window filled: what the pacing holds back leaves at the server's timer passes, the peer's acknowledgements never
    // handed back -- until no other packet fits.
    for (int pass = 0; pass < 100; ++pass) {
        p.route_server();
        take();
        const auto now = p.server->current_stats();
        if (now.bytes_in_flight + 1200 > now.congestion_window)
            break;
        const auto at = p.server->next_timeout();
        if (at > std::chrono::steady_clock::now() + p.server->smoothed_rtt(id).value_or(qb::duration::zero()))
            break; // nothing held for the pacing, a fraction of a round trip: the window is as full as it gets
        while (std::chrono::steady_clock::now() < at) {
        }
        p.server->on_timeout(std::chrono::steady_clock::now());
    }
    p.server->send_datagram(id, t::bytes_of(std::string(100, 'd')));
    p.route_server();
    take();
    const auto stats = p.server->current_stats();
    ASSERT_EQ(told, 0u) << "the DATAGRAM left with the window's bytes: the case proves nothing";
    ASSERT_GT(stats.bytes_in_flight + 1200, stats.congestion_window) << "the window has room: the DATAGRAM is not held by it";
    const auto attempts = h::write_attempts(*p.server, id).value_or(0);
    h::give_drain_time(std::chrono::steady_clock::time_point{}); // before every deadline: nothing is due at the drains
    const auto before  = h::server_children_visited(*p.server);
    const auto packets = p.server->drain_packets().size();
    static_cast<void>(p.server->drain_events());
    const auto visited = h::server_children_visited(*p.server) - before;
    h::give_drain_time(std::nullopt);
    std::cout << "[  COST    ] a DATAGRAM behind a full window (" << stats.bytes_in_flight << " bytes in flight of " << stats.congestion_window
              << "), one turn with no input: " << visited << " connection(s) visited, "
              << h::write_attempts(*p.server, id).value_or(0) - attempts << " write attempt(s), " << packets << " packet(s)\n";
    EXPECT_EQ(visited, 0u);
    EXPECT_EQ(h::write_attempts(*p.server, id).value_or(0), attempts);
    EXPECT_EQ(packets, 0u);
    for (const auto give_up = std::chrono::steady_clock::now() + kHang; told == 0 && std::chrono::steady_clock::now() < give_up;)
        both_ways(std::chrono::microseconds(200));
    EXPECT_EQ(told, 1u) << "the DATAGRAM held behind the window did not arrive once the acknowledgements were read";
}

/**
 * @test A write the library holds back for its pacing leaves at the timer passes its expiry asks for, with no drain
 *       giving the connection an attempt
 * @brief Huly QB-1284: bytes that wait for the library's pacing instant do not put a connection in its listener's list:
 *        the library's expiry makes it due, and the timer pass writes them. One peer; the server sends 12 000 bytes at
 *        once, again after the peer's acknowledgement of the last burst came back, 100 ms late, until the library holds
 *        part of a burst back -- the peer reading what the send wrote, fewer bytes than were sent -- (not observed in 50
 *        bursts: a failure of its own); the hold is the pacing's as the library reports it: room in the window for
 *        another packet, the next deadline less than a round trip away. Then nothing is handed to the server: a drain at
 *        a time no deadline has reached (given through the hooks) visits nothing, gives no attempt and no packet; the
 *        timer passes at the server's deadlines, each followed by the drain of its packets, bring the peer every held
 *        byte, the server's next deadline never more than a second away while bytes are held.
 */
TEST(QuicNativeServerTurn, AWriteTheLibraryHoldsForItsPacingLeavesAtTheTimerPassesWithNoDrainAttemptingIt) {
    namespace t = quic_handshake_ready_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers p;
    p.start(1, {});
    ASSERT_NE(p.ids[0], 0u) << "the peer did not connect";
    const auto id     = p.ids[0];
    auto      &client = *p.clients[0];
    ASSERT_TRUE(p.quiet()) << "the handshake's tail was never acknowledged";
    const auto        stream = p.server->open_stream(id, qb::io::quic::stream_direction::bidirectional);
    const std::string burst(12000, 'p');
    std::uint64_t     sent = 0, got = 0;
    const auto        take = [&] {
        for (auto const &event : client.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.stream_id == stream)
                got += event.payload.size();
    };
    int  bursts = 0;
    bool held   = false;
    for (; bursts < 50 && !held; ++bursts) {
        p.server->send_stream_data(id, stream, t::bytes_of(burst), false);
        sent += burst.size();
        p.route_server(); // what the send wrote
        take();
        held = got < sent;
        if (!held) {
            // The peer's acknowledgement comes back 100 ms late. The pacing instant is a share of the measured round trip:
            // acknowledged at once, each burst brings it nearer, until the next packet is always written after it.
            const auto acknowledgement = client.drain_packets();
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            for (auto const &packet : acknowledgement)
                p.server->on_udp_datagram({packet.local, packet.remote, packet.payload});
            ASSERT_TRUE(p.quiet()) << "a burst was never acknowledged";
        }
    }
    ASSERT_TRUE(held) << "no write held back for the library's pacing in " << bursts << " bursts of " << burst.size()
                      << " bytes: not observed, the case proves nothing";
    // The kind of hold, as the library reports it: room in the window for another full packet -- not the window's --, and
    // the next deadline the pacing instant, a fraction of the round trip away -- not a loss timer's, more than one.
    const auto at_hold = p.server->current_stats();
    EXPECT_LE(at_hold.bytes_in_flight + 1200, at_hold.congestion_window)
        << "the window had no room for another packet: the hold staged is the window's, not the pacing's";
    EXPECT_LT(p.server->next_timeout(), std::chrono::steady_clock::now() + p.server->smoothed_rtt(id).value_or(qb::duration::zero()))
        << "the server's next deadline is not the pacing instant";
    const auto attempts = h::write_attempts(*p.server, id).value_or(0);
    h::give_drain_time(std::chrono::steady_clock::time_point{});
    const auto before = h::server_children_visited(*p.server);
    const auto early  = p.server->drain_packets().size();
    static_cast<void>(p.server->drain_events());
    const auto visited = h::server_children_visited(*p.server) - before;
    h::give_drain_time(std::nullopt);
    EXPECT_EQ(early, 0u) << "a drain that is not the timer's sent held bytes";
    EXPECT_EQ(visited, 0u) << "a drain visited a connection whose bytes wait for the library's expiry";
    EXPECT_EQ(h::write_attempts(*p.server, id).value_or(0), attempts) << "a drain gave it a write attempt";
    const auto held_back = sent - got;
    int        passes    = 0;
    for (; passes < 20 && got < sent; ++passes) {
        const auto at = p.server->next_timeout();
        ASSERT_LE(at, std::chrono::steady_clock::now() + std::chrono::seconds(1))
            << "held bytes and the server's next deadline more than a second away";
        while (std::chrono::steady_clock::now() < at) {
        }
        p.server->on_timeout(std::chrono::steady_clock::now());
        p.route_server();
        take();
    }
    std::cout << "[  COUNT   ] burst " << bursts << " of " << burst.size() << " bytes held " << held_back << " of them back; they left in "
              << passes << " timer passes\n";
    EXPECT_EQ(got, sent) << "held bytes did not arrive through the timer passes";
}

/**
 * @test A reset and a stop a native server makes leave at its next packet drain, its events drained first or not
 * @brief Huly QB-1284: a reset or a stop leaves its frame in the library and nothing else that says a write is due; the
 *        call owes the connection its write attempt. One peer, two streams the server opened and wrote on, the
 *        connection quiet; the server resets one (code 7) and stops the other (code 9), its events drained BEFORE its
 *        packets -- the order a user of the backend may take --; one packet drain, its datagrams handed to the peer, no
 *        timer pass. A packet drain just before each call sends nothing; the one after it sends a datagram -- the call's
 *        frame, all it left to write --; the peer is told the reset with its code, and the stop with its code where its
 *        library tells a STOP_SENDING it received (ngtcp2 1.24.0 and later; tells_received_stop_sending()).
 */
TEST(QuicNativeServerTurn, AResetAndAStopOfAServerLeaveAtItsNextPacketDrainItsEventsDrainedFirst) {
    namespace t = quic_handshake_ready_test;
    ASSERT_TRUE(require_ssl_files());
    t::peers p;
    p.start(1, {});
    ASSERT_NE(p.ids[0], 0u) << "the peer did not connect";
    const auto id    = p.ids[0];
    auto      &peer  = *p.clients[0];
    const auto reset = p.server->open_stream(id, qb::io::quic::stream_direction::bidirectional);
    const auto stop  = p.server->open_stream(id, qb::io::quic::stream_direction::bidirectional);
    p.server->send_stream_data(id, reset, t::bytes_of("to be reset"), false);
    p.server->send_stream_data(id, stop, t::bytes_of("to be stopped"), false);
    // Each call alone, the connection quiet: a packet drain before it, which has nothing to send; the call, its events
    // drained before its packets; one packet drain, its datagrams handed to the peer; what the peer was told.
    struct outcome {
        std::size_t before = 0, after = 0;
        bool        told = false;
    };
    const auto make = [&](auto act, qb::io::quic::backend_event::kind kind, std::uint64_t stream, std::uint64_t code) {
        outcome o;
        EXPECT_TRUE(p.quiet()) << "the bytes, or the call before, were never acknowledged";
        static_cast<void>(peer.drain_events());
        o.before = p.route_server();
        act();
        static_cast<void>(p.server->drain_events());
        o.after = p.route_server();
        for (auto const &event : peer.drain_events())
            o.told = o.told || (event.stream_id == stream && event.type == kind && event.error_code == code);
        return o;
    };
    const auto reset_made = make([&] { p.server->reset_stream(id, reset, 7); }, qb::io::quic::backend_event::kind::stream_closed, reset, 7);
    EXPECT_EQ(reset_made.before, 0u) << "the connection was not quiet before the reset: the case proves nothing";
    EXPECT_GT(reset_made.after, 0u) << "the server's next packet drain after the reset sent nothing";
    EXPECT_TRUE(reset_made.told) << "the peer was not told the reset at the server's next packet drain";
    const auto stop_made = make([&] { p.server->stop_stream(id, stop, 9); }, qb::io::quic::backend_event::kind::peer_stop_sending, stop, 9);
    EXPECT_EQ(stop_made.before, 0u) << "the connection was not quiet before the stop: the case proves nothing";
    // The stop's frame is all it leaves to write: the drain after it sends a datagram where the one before it sent none.
    // A peer whose library tells a STOP_SENDING it received (ngtcp2 1.24.0 and later) is told it with its code too.
    EXPECT_GT(stop_made.after, 0u) << "the server's next packet drain after the stop sent nothing";
    if (peer.tells_received_stop_sending()) {
        EXPECT_TRUE(stop_made.told) << "the peer was not told the stop at the server's next packet drain";
    }
}

/**
 * @test The oracle of a native server's turn names a wrong kept datum of each family, and work its list does not know
 * @brief Huly QB-1284: in the build that names it, the oracle checks a listener's kept state after each of its calls,
 *        and after a drain gives each connection neither listed nor due the write attempt a walk gave it. One peer,
 *        a stream the server opened and wrote on, the connection quiet; then, each in its own process, one datum
 *        planted through the hooks and the call that checks it: the connection's part of the statistics, its kept
 *        deadline, its readiness (a write due its list does not hold) -- read at the next statistics read --, and a
 *        reset the library holds for it with nothing owing its write attempt -- found at the next drain. Each ends the
 *        process on the oracle's line for it.
 */
TEST(QuicServerOracleDeathTest, EachFamilyOfAWrongKeptDatumAndWorkTheListDoesNotKnowIsNamed) {
    namespace t = quic_handshake_ready_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files());
    t::peers p;
    p.start(1, {});
    ASSERT_NE(p.ids[0], 0u) << "the peer did not connect";
    const auto id     = p.ids[0];
    const auto stream = p.server->open_stream(id, qb::io::quic::stream_direction::bidirectional);
    p.server->send_stream_data(id, stream, t::bytes_of("planted"), false);
    ASSERT_TRUE(p.quiet()) << "the connection is not quiet: the case proves nothing";
    using family = h::kept_state_family;
    EXPECT_DEATH(
        {
            static_cast<void>(h::plant_kept_state_error(*p.server, id, family::statistic));
            static_cast<void>(p.server->current_stats());
        },
        "kept state is wrong: a connection's part of the statistics is not its statistics");
    EXPECT_DEATH(
        {
            static_cast<void>(h::plant_kept_state_error(*p.server, id, family::deadline));
            static_cast<void>(p.server->current_stats());
        },
        "kept state is wrong: a connection's kept deadline is not the library's reading");
    EXPECT_DEATH(
        {
            static_cast<void>(h::plant_kept_state_error(*p.server, id, family::readiness));
            static_cast<void>(p.server->current_stats());
        },
        "kept state is wrong: a connection with work");
    EXPECT_DEATH(
        {
            static_cast<void>(h::plant_kept_state_error(*p.server, id, family::unowed_write, stream));
            static_cast<void>(p.server->drain_packets());
        },
        "kept state is wrong: a connection not in the list of the connections that have work had something to write");
    // Unplanted, the same calls are quiet.
    static_cast<void>(p.server->current_stats());
    static_cast<void>(p.server->drain_packets());
}

namespace quic_handshake_due_test {

// A server endpoint that keeps the ids of the connections it was told connected, in their order.
class TellingServer : public qb::io::async::quic::endpoint {
public:
    std::vector<std::uint64_t> connected;
    using endpoint::endpoint;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        connected.push_back(ev.connection_id);
    }
};

/// The waits of one connection, fed at the end of each packet drain. A wait is a maximal stretch in which the connection
/// is due -- its kept deadline at or before the drain's end -- and its timer has not served it: whatever leaves it not
/// due ends the wait, the timer's service (a drain after a timer call that gave it an attempt) or an attempt after which
/// its kept deadline is ahead. A wait's attempts are those of the drains that gave it one and wrote it nothing (an
/// attempt that wrote is work); its passes, from its first attempt's to its last's.
struct due_waits {
    struct wait {
        std::uint64_t first_pass = 0, last_pass = 0, attempts = 0;
        std::int64_t  deadline_us = 0; ///< the kept deadline it was due at, in microseconds of the steady clock
    };
    std::vector<wait> waits; ///< the waits that held an attempt, closed
    std::uint64_t     served = 0, in_all = 0;
    wait              current;
    bool              open        = false;
    std::int64_t      deadline_us = 0; ///< the kept deadline read at the last drain's end

    static std::int64_t
    us(std::chrono::steady_clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::microseconds>(t.time_since_epoch()).count();
    }

    void
    drain(std::uint64_t pass, bool timers, std::uint64_t given, std::size_t to_it, std::chrono::steady_clock::time_point deadline_after,
          std::chrono::steady_clock::time_point now) {
        const auto before = deadline_us;
        deadline_us       = us(deadline_after);
        if (given == 0)
            return; // no attempt: nothing of it changed
        if (timers) {
            ++served; // the timer's drain after a pass that served it
            close();
            return;
        }
        if (to_it == 0) { // an attempt that wrote nothing: one of the wait it is due in
            if (!open) {
                open                = true;
                current             = {};
                current.first_pass  = pass;
                current.deadline_us = before;
            }
            current.last_pass = pass;
            current.attempts += given;
            in_all += given;
        }
        if (deadline_after > now)
            close(); // the attempt left it not due: its wait ends
    }

    void
    close() {
        if (open && current.attempts > 0)
            waits.push_back(current);
        open = false;
    }

    [[nodiscard]] wait
    longest() const {
        wait most;
        for (auto const &w : waits)
            if (w.last_pass - w.first_pass >= most.last_pass - most.first_pass)
                most = w;
        return most;
    }
};

} // namespace quic_handshake_due_test

/**
 * @test An attempt that leaves a due connection not due ends its wait: the drains one run recorded on Linux read as
 *       waits of one loop pass each
 * @brief Huly QB-1284: the silent connection's packet drains of a run where the timer's own write left the connection
 *        due again a few microseconds later (its pacing): the second drain of that pass attempted it, and the attempt left
 *        its deadline one probe timeout ahead. Five thousand passes later that deadline fell inside a pass, a drain
 *        attempted it, and the next pass's timer served it. Those are two waits of one pass each; counted from one timer
 *        service to the next, they read as one wait over 5 051 passes. The table is the run's own: the drains that gave
 *        the connection an attempt, with the kept deadline read after each and the drain's end.
 */
TEST(QuicNativeServerTurn, AnAttemptThatLeavesTheConnectionNotDueEndsItsWait) {
    struct event {
        std::uint64_t pass;
        bool          timers;
        std::uint64_t given;
        std::size_t   to_it;
        double        deadline_after_us, now_us;
    };
    // pass, after a timer call, attempts given, packets to it, kept deadline after the drain, the drain's end
    const event recorded[] = {
        {634, false, 1, 0, 26650.228, 26657.985},    {635, true, 2, 2, 80316.751, 26693.877},    {1875, false, 1, 0, 80316.751, 80333.655},
        {1876, true, 2, 2, 187638.126, 80368.572},   {4288, true, 2, 2, 187672.376, 187672.669}, {4288, false, 1, 0, 402213.342, 187715.813},
        {9338, false, 1, 0, 402213.342, 402224.646}, {9339, true, 2, 2, 831351.973, 402263.329},
    };
    const auto at = [](double us) {
        return std::chrono::steady_clock::time_point{std::chrono::nanoseconds{static_cast<std::int64_t>(us * 1000.0)}};
    };
    quic_handshake_due_test::due_waits waits;
    for (auto const &e : recorded)
        waits.drain(e.pass, e.timers, e.given, e.to_it, at(e.deadline_after_us), at(e.now_us));
    const auto longest = waits.longest();
    std::cout << "[  COUNT   ] " << waits.served << " services, " << waits.in_all << " attempts in " << waits.waits.size()
              << " waits; the longest over passes " << longest.first_pass << ".." << longest.last_pass << "\n";
    EXPECT_EQ(waits.served, 4u);
    EXPECT_EQ(waits.waits.size(), 4u);
    EXPECT_EQ(longest.last_pass - longest.first_pass + 1, 1u)
        << "a wait over passes " << longest.first_pass << ".." << longest.last_pass << " (deadline " << longest.deadline_us << " us)";
    for (auto const &w : waits.waits)
        EXPECT_EQ(w.attempts, 1u) << "the wait of pass " << w.first_pass;
}

/**
 * @test A server connection that stays due after its write attempt gets, before its timer serves it, the drains of one
 *       loop pass at most
 * @brief Huly QB-1284: a drain attempts the connections due at its time, and a connection still due after its attempt
 *        -- a loss timer ngtcp2 clears in its expiry call alone -- is attempted again by every drain until the
 *        endpoint's timer serves it. The timer is armed at that deadline, and a loop pass runs its expired timers before
 *        its reads: the attempts it gets in between are those of the drains that follow the deadline in the pass it
 *        passed in. A timer pass that fails in a row is the exception: the endpoint then arms its timer no sooner than
 *        the streak's retry, and every drain until then attempts the due connection again. A peer whose loop stops once
 *        the server is told its connection -- its own `connected` comes earlier: its handshake completes once its
 *        Finished is queued, and the write that carries it may be left to a later pass of its loop, which a loop
 *        stopped there never makes -- is sent 1 000 bytes it never acknowledges (its loss timer expires again and
 *        again), while a second peer sends 16 bytes before every pass of the server's loop, the passes counted, until
 *        the silent connection's timer has served it four times (not observed in 60 s: a failure of its own; once, when a
 *        stop of a thread in the handshake makes its round trip a second or more, on which its timer waits). A wait is
 *        a maximal stretch in which the silent connection is due -- its kept deadline, read through the hooks where
 *        each drain ends, at or before that end -- and its timer has not served it: the timer's service ends it, and so
 *        does an attempt after which its deadline is ahead (a deadline the library sets a few microseconds after the
 *        timer's own write, for its pacing, is settled by the next drain's attempt). Each wait: its attempts -- drains
 *        other than the timer's that gave it one and wrote it nothing -- fall in ONE loop pass, and number no more than
 *        that pass's packet drains; and a pass that begins with its kept deadline reached serves it.
 */
TEST(QuicNativeServerTurn, AConnectionStillDueAfterItsAttemptGetsTheDrainsOfOneLoopPassAtMostBeforeItsTimer) {
    namespace t = quic_handshake_due_test;
    namespace h = qb::io::quic::test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();
    auto             serving = std::make_unique<qb::io::test::CountingNativeBackend>();
    auto            *s       = serving.get();
    t::TellingServer server{std::move(serving)};
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    const auto               uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;

    // The silent peer: its own loop, on a thread, stopped once the server was told the connection -- nothing it receives
    // is acknowledged after. Not at its own `connected`: its handshake completes once its Finished is queued, and the
    // write that carries it may be left to a later pass of its loop -- stopped there, it never sent it, and the server
    // waited for it until its handshake timeout.
    std::atomic<int>            silent_state{0};    // 1: connected and silent, 2: failed
    std::atomic<bool>           server_told{false}; // the server was told the silent peer's connection
    std::atomic<unsigned short> silent_port{0};
    std::atomic<bool>           release{false};
    std::thread                 silent([&] {
        qb::io::async::init();
        {
            CallbackQuicClient peer;
            if (!peer.connect(qb::io::uri{uri}, tls, {"h3"})) {
                silent_state.store(2);
                return;
            }
            silent_port.store(peer.local_endpoint().port());
            const auto give_up = std::chrono::steady_clock::now() + kHang;
            while (!release.load() && (peer.connected == 0 || !server_told.load()) && std::chrono::steady_clock::now() < give_up)
                qb::io::async::listener::current.run(EVRUN_NOWAIT);
            silent_state.store(peer.connected ? 1 : 2);
            while (!release.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            peer.close();
        }
        qb::io::async::listener::current.clear();
    });
    struct release_on_exit {
        std::atomic<bool> &release;
        std::thread       &thread;
        ~release_on_exit() {
            release.store(true);
            if (thread.joinable())
                thread.join();
        }
    } joined{release, silent};
    ASSERT_TRUE(pump_until(
        [&] {
            if (server.connected.size() == 1)
                server_told.store(true);
            return silent_state.load() != 0 && server.connected.size() == 1;
        },
        kHang));
    ASSERT_EQ(silent_state.load(), 1) << "the silent peer did not connect";
    const auto silent_id = server.connected.front();

    CallbackQuicClient busy;
    ASSERT_TRUE(busy.connect(qb::io::uri{uri}, tls, {"h3"}));
    ASSERT_TRUE(pump_until(
        [&] { return busy.current_state() == qb::io::async::quic::endpoint::state::connected && server.connected.size() == 2; }, kHang));
    auto busy_stream = busy.open_bidirectional_stream();

    const auto unacknowledged = server.open_bidirectional_stream(silent_id);
    server.send_stream_data(silent_id, unacknowledged.id(), std::string_view{std::string(1000, 'q')});

    // The silent connection's waits, fed where each drain ends (quic_handshake_due_test::due_waits).
    std::uint64_t                      attempts = h::write_attempts(s->native(), silent_id).value_or(0);
    std::uint64_t                      pass     = 0;
    quic_handshake_due_test::due_waits waits;
    s->after_drain = [&](std::vector<qb::io::quic::packet> const &packets, bool timers) {
        const auto now_attempts = h::write_attempts(s->native(), silent_id).value_or(attempts);
        const auto given        = now_attempts - attempts;
        attempts                = now_attempts;
        const auto to_silent    = static_cast<std::size_t>(std::count_if(
            packets.begin(), packets.end(), [&](qb::io::quic::packet const &p) { return p.remote.port() == silent_port.load(); }));
        const auto deadline     = h::kept_deadline(s->native(), silent_id).value_or(std::chrono::steady_clock::time_point::max());
        waits.drain(pass, timers, given, to_silent, deadline, std::chrono::steady_clock::now());
    };
    std::vector<std::uint64_t> drains_of_pass{0}; // [pass]: its packet drains
    std::uint64_t              most_drains_in_a_pass = 0, due_at_start = 0, not_served_when_due = 0, first_not_served = 0;
    // Its loss timer waits three round trips, then twice as long at each: four of them are 45 round trips. A stop of a thread in the
    // handshake is part of the round trip the server measured, and past a second the four do not end within the minute: one is waited for.
    const std::chrono::microseconds round_trip{server.stats().smoothed_rtt_us};
    const std::uint64_t             wanted  = round_trip < std::chrono::seconds(1) ? 4 : 1;
    const auto                      ceiling = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (waits.served < wanted && std::chrono::steady_clock::now() < ceiling) {
        busy.send_stream_data(busy_stream.id(), std::string_view{"sixteen bytes..."});
        const auto drains = s->writer_attempts;
        const auto before = attempts;
        // Due when the pass begins: the pass serves it, its timer or, the timer not expired yet at the loop's own time, one of its drains.
        const auto deadline = h::kept_deadline(s->native(), silent_id);
        const bool due      = deadline && *deadline <= std::chrono::steady_clock::now();
        ++pass;
        qb::io::async::run(EVRUN_ONCE);
        drains_of_pass.push_back(s->writer_attempts - drains);
        most_drains_in_a_pass = std::max<std::uint64_t>(most_drains_in_a_pass, drains_of_pass.back());
        due_at_start += due ? 1 : 0;
        if (due && attempts == before && not_served_when_due++ == 0)
            first_not_served = pass;
    }
    s->after_drain     = nullptr;
    const auto longest = waits.longest();
    std::cout << "[  COUNT   ] " << pass << " passes, " << s->timer_calls << " timer calls, the silent connection served by " << waits.served
              << " of them; " << waits.in_all << " attempts while it was due, in " << waits.waits.size() << " waits, the longest over passes "
              << longest.first_pass << ".." << longest.last_pass << "; the packet drains of a pass: at most " << most_drains_in_a_pass
              << "; due when a pass began: " << due_at_start << " pass(es), " << not_served_when_due << " of them not serving it\n";
    ASSERT_GE(waits.served, wanted) << "the silent connection's loss timer was not served by the timer as often as its round trip of "
                                    << round_trip.count() << " us lets it in 60 s";
    for (auto const &w : waits.waits) {
        EXPECT_EQ(w.first_pass, w.last_pass) << "a wait over passes " << w.first_pass << ".." << w.last_pass << ", due at " << w.deadline_us
                                             << " us: attempted in more than one loop pass before its timer served it";
        EXPECT_LE(w.attempts, drains_of_pass[w.first_pass])
            << "a wait in pass " << w.first_pass << ", due at " << w.deadline_us << " us: more attempts than the pass's drains";
    }
    EXPECT_EQ(not_served_when_due, 0u) << "a pass that began with the connection due did not serve it, the first: pass " << first_not_served;
    busy.close();
    server.close();
    release.store(true);
    silent.join();
    qb::io::async::listener::current.clear();
}

// =============================================================================
// A SERVER'S FIRST EXCHANGE WITH A CLIENT, ITS DATAGRAMS COUNTED
// =============================================================================

namespace quic_first_exchange_test {

using qb::io::quic::backend;
using kind = qb::io::quic::backend_event::kind;

qb::io::endpoint
server_address() {
    return qb::io::endpoint{"127.0.0.1", 4433};
}

// A native server fed by hand, what its connections are given counted beside its own statistics.
struct counted_server {
    std::unique_ptr<backend> server  = qb::io::quic::make_native_backend();
    std::uint64_t            packets = 0;
    std::uint64_t            bytes   = 0;

    counted_server(bool retry, std::filesystem::path const &certificate = ssl_resource_path("cert.pem"), std::uint64_t max_connections = 0) {
        qb::io::quic::settings settings;
        settings.max_connections        = max_connections;
        settings.enable_stateless_retry = retry;
        settings.handshake_timeout      = std::chrono::seconds(60);
        settings.idle_timeout           = std::chrono::seconds(60);
        qb::io::quic::tls_config tls;
        tls.certificate_file = certificate;
        tls.private_key_file = ssl_resource_path("key.pem");
        server->configure(settings);
        server->start_server(server_address(), {"h3"}, tls);
    }

    /// One datagram, given to no connection: a Retry answers it, or the server refuses it.
    void
    hand_unread(qb::io::quic::packet const &datagram, std::span<const std::byte> payload) {
        server->on_udp_datagram({datagram.local, datagram.remote, payload}); // from the client, to the server
    }

    /// One datagram for a connection of the server's, which it takes: counted.
    void
    hand(qb::io::quic::packet const &datagram) {
        hand_unread(datagram, datagram.payload);
        ++packets;
        bytes += datagram.payload.size();
    }

    ::testing::AssertionResult
    says_what_it_was_given() const {
        const auto said = server->current_stats();
        if (said.packets_received == packets && said.bytes_received == bytes)
            return ::testing::AssertionSuccess();
        return ::testing::AssertionFailure() << "its connections were given " << packets << " datagram(s) of " << bytes
                                             << " bytes in all, its statistics say " << said.packets_received << " and " << said.bytes_received;
    }
};

struct peer {
    std::uint16_t            port;
    std::uint16_t            seen_from = port; ///< where the server sees it: another port once an address translator changed it
    std::unique_ptr<backend> client    = qb::io::quic::make_native_backend();
    bool                     connected = false;

    explicit peer(std::uint16_t from, std::vector<std::string> const &protocols = {"h3"})
        : port(from) {
        qb::io::quic::settings settings;
        settings.handshake_timeout = std::chrono::seconds(60);
        settings.idle_timeout      = std::chrono::seconds(60);
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        client->configure(settings);
        client->start_client(qb::io::endpoint{"127.0.0.1", port}, server_address(), protocols, tls);
    }

    void
    take(qb::io::quic::packet const &datagram) {
        client->on_udp_datagram({datagram.local, qb::io::endpoint{"127.0.0.1", port}, datagram.payload});
    }

    /// What its client sent, as the server gets it.
    std::vector<qb::io::quic::packet>
    translated(std::vector<qb::io::quic::packet> sent) const {
        for (auto &datagram : sent)
            datagram.local = qb::io::endpoint{"127.0.0.1", seen_from};
        return sent;
    }
};

/// Protocols enough for a first flight of two datagrams, whatever key shares the library sends.
std::vector<std::string>
names_for_two_datagrams() {
    std::vector<std::string> names{"h3"};
    for (char const c : {'a', 'b', 'c', 'd', 'e'})
        names.emplace_back(240, c);
    return names;
}

/// The server's packets to the peers, each to the one it is addressed to.
void
route(backend &server, std::vector<std::unique_ptr<peer>> const &peers) {
    for (auto const &datagram : server.drain_packets())
        for (auto const &p : peers)
            if (datagram.remote.port() == p->seen_from)
                p->take(datagram);
}

void
serve_timer(backend &side) {
    if (const auto now = std::chrono::steady_clock::now(); side.next_timeout() <= now)
        side.on_timeout(now);
}

/// Exchanges `p`'s datagrams and the server's until `done`, the server's statistics compared after each one it is given: whether it got there.
template <typename Done>
::testing::AssertionResult
exchange(counted_server &s, std::vector<std::unique_ptr<peer>> const &peers, Done const &done) {
    for (const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);;) {
        for (auto const &p : peers) {
            serve_timer(*p->client);
            for (auto const &datagram : p->translated(p->client->drain_packets())) {
                s.hand(datagram);
                if (auto said = s.says_what_it_was_given(); !said)
                    return said;
            }
        }
        serve_timer(*s.server);
        route(*s.server, peers);
        for (auto const &p : peers)
            for (auto const &event : p->client->drain_events())
                p->connected = p->connected || event.type == kind::connected;
        if (done())
            return ::testing::AssertionSuccess();
        if (std::chrono::steady_clock::now() >= give_up)
            return ::testing::AssertionFailure() << "not reached in 30 s";
    }
}

/// All `side` sends while nothing answers it, its timer served as long as it is due within `horizon`: what its pacing holds, and the
/// probes when `horizon` reaches them.
std::vector<qb::io::quic::packet>
unanswered(backend &side, std::chrono::milliseconds horizon) {
    std::vector<qb::io::quic::packet> sent;
    for (const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);;) {
        for (auto &datagram : side.drain_packets())
            sent.push_back(std::move(datagram));
        const auto due = side.next_timeout();
        const auto now = std::chrono::steady_clock::now();
        if (due > now + horizon || now >= give_up)
            return sent;
        std::this_thread::sleep_until(due);
        serve_timer(side);
    }
}

constexpr std::chrono::milliseconds kPaced{200};   ///< a new connection's first probe is a second away
constexpr std::chrono::milliseconds kProbes{3000}; ///< the probes too; the handshake's timeout is a minute away

std::uint64_t
bytes_in(std::vector<qb::io::quic::packet> const &datagrams) {
    std::uint64_t bytes = 0;
    for (auto const &datagram : datagrams)
        bytes += datagram.payload.size();
    return bytes;
}

// The shipped certificate followed by copies of it: a chain of as many certificates as asked, about 900 bytes each.
class long_chain {
    std::filesystem::path _path = std::filesystem::temp_directory_path()
                                  / ("qb-long-chain-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".pem");

public:
    explicit long_chain(int certificates) {
        std::ifstream     in(ssl_resource_path("cert.pem"), std::ios::binary);
        const std::string one{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::ofstream     out(_path, std::ios::binary | std::ios::trunc);
        for (int copies = 0; copies < certificates; ++copies)
            out << one << '\n';
    }
    ~long_chain() {
        std::error_code ignored;
        std::filesystem::remove(_path, ignored);
    }
    long_chain(long_chain const &)            = delete;
    long_chain &operator=(long_chain const &) = delete;

    std::filesystem::path const &
    path() const noexcept {
        return _path;
    }
};

/// The first flight of `p`, as a connection of the server's gets it: after the Retry that answers it, where the server sends one.
std::vector<qb::io::quic::packet>
flight_to_accept(counted_server &s, peer &p, bool retry) {
    auto flight = unanswered(*p.client, kPaced);
    if (retry) {
        for (auto const &datagram : flight)
            s.hand_unread(datagram, datagram.payload);
        EXPECT_TRUE(s.says_what_it_was_given()) << "a datagram that a Retry answers is no connection's";
        for (auto const &datagram : s.server->drain_packets())
            p.take(datagram);
        flight = unanswered(*p.client, kPaced);
    }
    return flight;
}

/// The token an Initial carries, where its header holds it (RFC 9000 §17.2.2): after the first byte, the version and the two connection
/// ids, each behind its length, the token behind its own, a variable-length integer. Empty when it carries none.
std::span<std::byte>
token_in(std::vector<std::byte> &initial) {
    const auto at = [&](std::size_t i) {
        return std::to_integer<std::size_t>(initial.at(i));
    };
    std::size_t next = 5;
    next += 1 + at(next);
    next += 1 + at(next);
    const std::size_t width = std::size_t{1} << (at(next) >> 6);
    std::size_t       size  = at(next) & 0x3f;
    for (std::size_t i = 1; i < width; ++i)
        size = size << 8 | at(next + i);
    return std::span{initial}.subspan(next + width, size);
}

class QuicFirstExchange : public ::testing::TestWithParam<bool> {};

} // namespace quic_first_exchange_test

using quic_first_exchange_test::QuicFirstExchange;

INSTANTIATE_TEST_SUITE_P(Retry, QuicFirstExchange, ::testing::Values(true, false),
                         [](::testing::TestParamInfo<bool> const &info) { return std::string(info.param ? "On" : "Off"); });

/**
 * @test A server's statistics count each datagram its connections are given once, the first of each connection included
 * @brief One client, then a second beside it, each through its handshake and a stream's bytes: after every datagram handed to the
 *        server, `packets_received` and `bytes_received` are those handed over. Each connection is told connected once, its bytes once.
 */
TEST_P(QuicFirstExchange, TheStatisticsAreThoseOfTheDatagramsGiven) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    t::counted_server                     s(GetParam());
    std::vector<std::unique_ptr<t::peer>> peers;
    std::map<std::uint64_t, int>          told_connected;
    std::map<std::uint64_t, std::string>  told_bytes;
    for (std::uint16_t const port : {std::uint16_t{54321}, std::uint16_t{54322}}) {
        auto &p = *peers.emplace_back(std::make_unique<t::peer>(port));
        for (auto const &datagram : t::flight_to_accept(s, p, GetParam())) {
            s.hand(datagram);
            ASSERT_TRUE(s.says_what_it_was_given()) << "connection " << peers.size() << ", a datagram of its first flight";
        }
        const auto listen = [&] {
            for (auto const &event : s.server->drain_events())
                if (event.type == t::kind::connected)
                    ++told_connected[event.connection_id];
                else if (event.type == t::kind::stream_data)
                    for (auto const byte : event.payload)
                        told_bytes[event.connection_id] += static_cast<char>(byte);
        };
        ASSERT_TRUE(t::exchange(s, peers,
                                [&] {
                                    listen();
                                    return p.connected && told_connected.size() == peers.size();
                                }))
            << "connection " << peers.size();
        auto const        stream = p.client->open_stream(qb::io::quic::stream_direction::bidirectional);
        std::string const text   = "sent once by " + std::to_string(port);
        p.client->send_stream_data(0, stream, std::as_bytes(std::span{text}), true);
        ASSERT_TRUE(t::exchange(s, peers,
                                [&] {
                                    listen();
                                    std::size_t in_all = 0;
                                    for (auto const &[id, bytes] : told_bytes)
                                        in_all += bytes.size();
                                    return in_all >= text.size() * peers.size();
                                }))
            << "connection " << peers.size();
    }
    for (auto const &[id, times] : told_connected)
        EXPECT_EQ(times, 1) << "connection " << id << " was told connected";
    ASSERT_EQ(told_bytes.size(), 2u);
    EXPECT_EQ(told_bytes.begin()->second, "sent once by 54321");
    EXPECT_EQ(told_bytes.rbegin()->second, "sent once by 54322");
}

/**
 * @test A first datagram altered on the way makes no connection: counted by none, nothing told, nothing sent; the client's own, after it, is
 *       counted once
 * @brief Its packet does not decrypt: the library asks to drop the connection made for it (NGTCP2_ERR_DROP_CONN). 3.3.0 told the close of a
 *        connection nobody had been told of.
 */
TEST_P(QuicFirstExchange, AnAlteredFirstDatagramMakesNoConnection) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    t::counted_server                     s(GetParam());
    std::vector<std::unique_ptr<t::peer>> peers;
    auto                                 &p      = *peers.emplace_back(std::make_unique<t::peer>(54321));
    const auto                            flight = t::flight_to_accept(s, p, GetParam());
    ASSERT_FALSE(flight.empty());
    auto altered = flight.front().payload;
    altered.back() ^= std::byte{1}; // in the packet's authentication tag, or in what it covers
    s.hand_unread(flight.front(), altered);
    EXPECT_TRUE(s.says_what_it_was_given());
    EXPECT_TRUE(s.server->drain_packets().empty());
    EXPECT_TRUE(s.server->drain_events().empty()) << "a close told of a connection never told";
    EXPECT_EQ(s.server->current_stats().active_connections, 0u);
    EXPECT_EQ(s.server->next_timeout(), std::chrono::steady_clock::time_point::max()) << "it left a deadline";
    for (auto const &datagram : flight) {
        s.hand(datagram);
        ASSERT_TRUE(s.says_what_it_was_given()) << "the client's own datagram";
    }
    EXPECT_TRUE(t::exchange(s, peers, [&] { return p.connected; }));
}

/**
 * @test A client whose first flight takes several datagrams is connected without its probe when the first is lost, or comes last
 * @brief What the server reads first is then a later part of the ClientHello, from an address nothing proves with Retry off: the library asks
 *        for a Retry and for the connection to be dropped (NGTCP2_ERR_RETRY). One Retry a datagram, under a tenth of it, no connection, nothing
 *        told; the client's flight with the token is a connection's. With Retry on, that is the flight the case disturbs: the token proves the
 *        address, and the server keeps the part until the rest comes. A client's first probe is a second away: it is not waited for.
 */
TEST_P(QuicFirstExchange, AFirstFlightWhoseFirstDatagramIsLostOrLast) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    enum class first { lost, last, after_the_answer, once_connected };
    for (const auto how : {first::lost, first::last, first::after_the_answer, first::once_connected}) {
        SCOPED_TRACE(how == first::lost               ? "lost"
                     : how == first::last             ? "last"
                     : how == first::after_the_answer ? "after the server's answer to the others"
                                                      : "once both are connected");
        // A connection at most: the one a late first datagram made gives its place back to its client.
        t::counted_server                     s(GetParam(), ssl_resource_path("cert.pem"), how == first::once_connected ? 0 : 1);
        std::vector<std::unique_ptr<t::peer>> peers;
        auto                                 &p      = *peers.emplace_back(std::make_unique<t::peer>(54321, t::names_for_two_datagrams()));
        const auto                            flight = t::flight_to_accept(s, p, GetParam());
        ASSERT_GE(flight.size(), 2u) << "the first flight is one datagram: the case proves nothing";
        std::vector<qb::io::quic::packet> answers;
        for (auto datagram = flight.begin() + 1; datagram != flight.end(); ++datagram) {
            if (GetParam()) {
                s.hand(*datagram);
                continue;
            }
            s.hand_unread(*datagram, datagram->payload);
            EXPECT_EQ(s.server->current_stats().active_connections, 0u);
            EXPECT_EQ(s.server->next_timeout(), std::chrono::steady_clock::time_point::max()) << "a connection's deadline was left";
            EXPECT_TRUE(s.server->drain_events().empty()) << "told of a connection never told";
            EXPECT_TRUE(qb::io::quic::test::retry_secret_ready(*s.server) && !qb::io::quic::test::retry_secret_zeroed(*s.server));
            if (how == first::last)
                continue; // answered with the first, read before the drain
            auto retry = s.server->drain_packets();
            ASSERT_EQ(retry.size(), 1u);
            EXPECT_LT(retry.front().payload.size(), datagram->payload.size() / 10);
            answers.push_back(std::move(retry.front()));
        }
        EXPECT_TRUE(s.says_what_it_was_given());
        if (how == first::last || how == first::after_the_answer)
            s.hand(flight.front());
        for (auto const &datagram : answers)
            p.take(datagram);
        std::map<std::uint64_t, int> told_connected;
        int                          closes = 0;
        for (int round = 0; round < 10 && !(p.connected && !told_connected.empty()); ++round) {
            for (auto const &datagram : t::unanswered(*s.server, t::kPaced))
                p.take(datagram);
            for (auto const &event : p.client->drain_events()) {
                p.connected = p.connected || event.type == t::kind::connected;
                closes += event.type == t::kind::connection_closed;
            }
            for (auto const &datagram : t::unanswered(*p.client, t::kPaced))
                s.hand_unread(datagram, datagram.payload);
            for (auto const &event : s.server->drain_events()) {
                told_connected[event.connection_id] += event.type == t::kind::connected;
                closes += event.type == t::kind::connection_closed;
            }
        }
        EXPECT_TRUE(p.connected) << "the client waits for its probe";
        ASSERT_EQ(told_connected.size(), 1u);
        EXPECT_EQ(told_connected.begin()->second, 1);
        EXPECT_EQ(closes, 0);
        if (how == first::once_connected)
            s.hand_unread(flight.front(), flight.front().payload);
        EXPECT_EQ(s.server->current_stats().active_connections, 1u) << "the late datagram's connection is left to its timeout";
        p.client->close(0, "done");
        for (auto const &datagram : p.client->drain_packets())
            s.hand_unread(datagram, datagram.payload);
        closes = 0;
        for (int drain = 0; drain < 2; ++drain) // the second lets it go, the keys that route to it with it: the server's oracle holds it
            for (auto const &event : s.server->drain_events())
                closes += event.type == t::kind::connection_closed;
        EXPECT_EQ(closes, 1);
        EXPECT_EQ(s.server->current_stats().active_connections, 0u);
    }
}

/**
 * @test The Retry of a server without Retry proves the address it was sent to, and lets no other address's connection go
 * @brief The last datagram of a first flight comes first: a Retry answers it. The client's flight with the token, come from another port, is
 *        any client's: three times its bytes at most. Come from its own while the first datagram, late, made a connection of another port, it
 *        leaves that one alone, and is refused when that one is all the server's cap allows.
 */
TEST(QuicFirstAnswer, ARetryWithoutRetryProvesItsAddressAlone) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    enum class from_another_port { the_token, the_first_datagram, the_first_datagram_at_the_cap };
    using enum from_another_port;
    const t::long_chain chain(24);
    for (const auto row : {the_token, the_first_datagram, the_first_datagram_at_the_cap}) {
        SCOPED_TRACE(row == the_token ? "the token" : row == the_first_datagram ? "the first datagram" : "the first datagram, a cap of one");
        t::counted_server s(false, chain.path(), row == the_first_datagram_at_the_cap ? 1 : 0);
        t::peer           p(54321, t::names_for_two_datagrams());
        auto              flight = t::flight_to_accept(s, p, false);
        ASSERT_GE(flight.size(), 2u) << "the first flight is one datagram: the case proves nothing";
        s.hand_unread(flight.back(), flight.back().payload);
        const auto retry = s.server->drain_packets();
        ASSERT_EQ(retry.size(), 1u);
        if (row != the_token) {
            flight.front().local = qb::io::endpoint{"127.0.0.1", 54399};
            s.hand(flight.front());
            ASSERT_EQ(s.server->current_stats().active_connections, 1u);
        }
        p.take(retry.front());
        if (row == the_token)
            p.seen_from = 54399;
        auto again = p.translated(t::unanswered(*p.client, t::kPaced));
        ASSERT_FALSE(again.empty() || t::token_in(again.front().payload).empty()) << "the client did not take the Retry";
        for (auto const &datagram : again)
            s.hand(datagram);
        EXPECT_EQ(s.server->current_stats().active_connections, row == the_first_datagram ? 2u : 1u);
        if (row == the_token) {
            EXPECT_EQ(t::bytes_in(t::unanswered(*s.server, t::kProbes)), 3 * s.bytes);
        }
    }
}

/**
 * @test A client that comes back with its token once the close of its first attempt was told is connected, and that close is told once
 * @brief The late first datagram's connection is closed by the server, its close told and listed: the next drain of events lets it go. The
 *        token comes before that drain, and leaves it to it.
 */
TEST(QuicFirstAnswer, ATokenAfterTheCloseOfItsFirstAttemptWasTold) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    t::counted_server                     s(false);
    std::vector<std::unique_ptr<t::peer>> peers;
    auto                                 &p      = *peers.emplace_back(std::make_unique<t::peer>(54321, t::names_for_two_datagrams()));
    const auto                            flight = t::flight_to_accept(s, p, false);
    ASSERT_GE(flight.size(), 2u) << "the first flight is one datagram: the case proves nothing";
    s.hand_unread(flight.back(), flight.back().payload);
    const auto retry = s.server->drain_packets();
    ASSERT_EQ(retry.size(), 1u);
    s.hand(flight.front());
    s.server->close_connection(1, 0, "not now");
    std::map<std::uint64_t, int> closes;
    const auto                   tell = [&] {
        bool told = false;
        for (auto const &event : s.server->drain_events()) {
            told = told || event.type == t::kind::connected;
            closes[event.connection_id] += event.type == t::kind::connection_closed;
        }
        return told;
    };
    ASSERT_FALSE(tell());
    ASSERT_EQ(closes[1], 1) << "no close is listed: the case proves nothing";
    p.take(retry.front());
    bool told = false;
    for (const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
         !(p.connected && told) && std::chrono::steady_clock::now() < give_up;) {
        t::serve_timer(*p.client);
        for (auto const &datagram : p.client->drain_packets())
            s.hand_unread(datagram, datagram.payload);
        told = tell() || told;
        t::serve_timer(*s.server);
        t::route(*s.server, peers);
        for (auto const &event : p.client->drain_events())
            p.connected = p.connected || event.type == t::kind::connected;
    }
    EXPECT_TRUE(p.connected && told);
    EXPECT_EQ(closes[1], 1);
    EXPECT_EQ(s.server->current_stats().active_connections, 1u);
}

/**
 * @test A copy of a first flight's first datagram makes no second connection once the token came between a told close and its drain
 * @brief The last datagram of a first flight comes first: a Retry answers it. The first one, late, makes a connection, seen from the
 *        client's port or from another; the server closes it, its close told and listed. The token's flight comes before the drain that
 *        lets it go: its connection has the first flight's connection id from there. After that drain a copy of the first datagram makes
 *        none, from either port.
 */
TEST(QuicFirstAnswer, ALateCopyMakesNoConnectionOnceATokenFollowedAToldClose) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    const auto seen_from = [](qb::io::quic::packet datagram, std::uint16_t port) {
        datagram.local = qb::io::endpoint{"127.0.0.1", port};
        return datagram;
    };
    constexpr std::uint16_t own = 54321, another = 54399;
    for (const auto first_from : {own, another}) {
        SCOPED_TRACE("the first datagram seen from port " + std::to_string(first_from));
        t::counted_server s(false);
        t::peer           p(own, t::names_for_two_datagrams());
        const auto        flight = t::flight_to_accept(s, p, false);
        ASSERT_GE(flight.size(), 2u) << "the first flight is one datagram: the case proves nothing";
        s.hand_unread(flight.back(), flight.back().payload);
        const auto retry = s.server->drain_packets();
        ASSERT_EQ(retry.size(), 1u);
        s.hand(seen_from(flight.front(), first_from));
        s.server->close_connection(1, 0, "not now");
        const auto closes = [&] {
            const auto told = s.server->drain_events();
            return std::count_if(told.begin(), told.end(), [](auto const &event) { return event.type == t::kind::connection_closed; });
        };
        ASSERT_EQ(closes(), 1) << "no close is listed: the case proves nothing";
        p.take(retry.front());
        auto again = t::unanswered(*p.client, t::kPaced);
        ASSERT_FALSE(again.empty() || t::token_in(again.front().payload).empty()) << "the client did not take the Retry";
        for (auto const &datagram : again)
            s.hand(datagram);
        ASSERT_EQ(s.server->current_stats().active_connections, 1u);
        EXPECT_EQ(closes(), 0); // the drain that lets the first one go
        for (const auto copy_from : {own, another}) {
            s.hand(seen_from(flight.front(), copy_from));
            EXPECT_EQ(s.server->current_stats().active_connections, 1u) << "a second connection, by the copy from port " << copy_from;
        }
    }
}

/**
 * @test A client that is connected does not lose its connection to the token of a Retry its first flight met
 * @brief The last datagram of its first flight comes first and a Retry answers it, which it never gets: it connects by the first flight. An
 *        Initial with that Retry's token then comes from its address: the token checks, and names that connection's first id. The connection
 *        was told: let go there, the program would hear of no close.
 */
TEST(QuicFirstAnswer, ATokenOfItsFirstFlightLeavesAConnectedClientItsConnection) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    t::counted_server                     s(false);
    std::vector<std::unique_ptr<t::peer>> peers;
    auto                                 &p      = *peers.emplace_back(std::make_unique<t::peer>(54321, t::names_for_two_datagrams()));
    const auto                            flight = t::flight_to_accept(s, p, false);
    ASSERT_GE(flight.size(), 2u) << "the first flight is one datagram: the case proves nothing";
    s.hand_unread(flight.back(), flight.back().payload);
    const auto retry = s.server->drain_packets();
    ASSERT_EQ(retry.size(), 1u);
    for (auto const &datagram : flight)
        s.hand(datagram);
    bool told = false;
    ASSERT_TRUE(t::exchange(s, peers, [&] {
        for (auto const &event : s.server->drain_events())
            told = told || event.type == t::kind::connected;
        return p.connected && told;
    }));

    // The Retry: a first byte, the version, the client's id, the server's, each behind its length, the token, a tag of 16 bytes (RFC 9000
    // §17.2.5). The Initial: to the server's id, from the client's, the token behind its length, the rest behind its own.
    auto const       &said   = retry.front().payload;
    const std::size_t to     = 5 + 1 + std::to_integer<std::size_t>(said.at(5));
    const std::size_t rest   = to + 1 + std::to_integer<std::size_t>(said.at(to));
    const auto        size   = said.size() - 16 - rest;
    auto              forged = flight.front();
    auto             &bytes  = forged.payload;
    const auto        length = [&bytes](std::size_t n) { // a variable-length integer of two bytes
        bytes.push_back(std::byte(0x40 | n >> 8));
        bytes.push_back(std::byte(n & 0xff));
    };
    bytes.assign(1, std::byte{0xc3});
    bytes.insert(bytes.end(), said.begin() + 1, said.begin() + 5);
    bytes.insert(bytes.end(), said.begin() + to, said.begin() + rest);
    bytes.insert(bytes.end(), said.begin() + 5, said.begin() + to);
    length(size);
    bytes.insert(bytes.end(), said.begin() + rest, said.begin() + rest + size);
    length(1200 - bytes.size() - 2);
    bytes.resize(1200);
    s.hand_unread(forged, bytes);
    EXPECT_EQ(s.server->current_stats().active_connections, 1u) << "the connection went, and no close was told";
    EXPECT_TRUE(s.server->drain_events().empty());
}

/**
 * @test A client the server's TLS refuses -- they share no protocol -- is told once: one close to the program, one to the client
 * @brief The datagram whose read ends the connection is counted by none, as any datagram whose read fails; those before it once each.
 */
TEST_P(QuicFirstExchange, NoSharedProtocolTellsOneClose) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    t::counted_server                     s(GetParam());
    std::vector<std::unique_ptr<t::peer>> peers;
    auto                                 &p      = *peers.emplace_back(std::make_unique<t::peer>(54321, std::vector<std::string>{"other"}));
    int                                   closes = 0, others = 0;
    auto                                  flight = t::flight_to_accept(s, p, GetParam());
    for (const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
         closes == 0 && std::chrono::steady_clock::now() < give_up;) {
        for (auto const &datagram : flight) {
            s.hand_unread(datagram, datagram.payload);
            for (auto const &event : s.server->drain_events())
                ++(event.type == t::kind::connection_closed ? closes : others);
            if (closes != 0)
                break; // this one ended it
            ++s.packets;
            s.bytes += datagram.payload.size();
            ASSERT_TRUE(s.says_what_it_was_given());
        }
        if (closes == 0)
            t::route(*s.server, peers);
        t::serve_timer(*p.client);
        flight = p.client->drain_packets();
    }
    ASSERT_EQ(closes, 1);
    EXPECT_EQ(others, 0);
    EXPECT_EQ(t::unanswered(*s.server, t::kProbes).size(), 1u) << "its CONNECTION_CLOSE";
    EXPECT_TRUE(s.server->drain_events().empty()) << "told again";
}

/**
 * @test A client that comes back from another address is sent there three times what came from there at most, until that address answers
 *       (RFC 9000 §9.3.1): the token echoed in its handshake proves the address it was given to, and no other
 * @brief A connected client asks for 100 000 bytes. Asked from its own address, the answer's first flight is many times the request. Asked
 *        from another port, that address is sent three times the request at most, probes included, as long as it says nothing more; then it
 *        answers, and the whole answer arrives there.
 */
TEST_P(QuicFirstExchange, AnotherAddressIsSentThreeTimesWhatItSent) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    const std::string answer(100'000, 'a');
    for (const bool moved : {false, true}) {
        SCOPED_TRACE(moved ? "asked from another address" : "asked from its own address");
        t::counted_server                     s(GetParam());
        std::vector<std::unique_ptr<t::peer>> peers;
        auto                                 &p         = *peers.emplace_back(std::make_unique<t::peer>(54321));
        bool                                  connected = false;
        for (auto const &datagram : t::flight_to_accept(s, p, GetParam()))
            s.hand(datagram);
        ASSERT_TRUE(t::exchange(s, peers, [&] {
            for (auto const &event : s.server->drain_events())
                connected = connected || event.type == t::kind::connected;
            return p.connected && connected && p.client->current_stats().bytes_in_flight == 0 && s.server->current_stats().bytes_in_flight == 0;
        }));
        if (moved)
            p.seen_from = 54399;
        const auto stream = p.client->open_stream(qb::io::quic::stream_direction::bidirectional);
        p.client->send_stream_data(0, stream, std::as_bytes(std::span{"?", 1}), false);
        const auto request = p.translated(t::unanswered(*p.client, t::kPaced));
        for (auto const &datagram : request)
            s.hand(datagram);
        bool asked = false;
        for (auto const &event : s.server->drain_events())
            if (event.type == t::kind::stream_data) {
                asked = true;
                s.server->send_stream_data(event.connection_id, event.stream_id, std::as_bytes(std::span{answer}), true);
            }
        ASSERT_TRUE(asked) << "the server did not read the request";
        const auto    sent  = t::unanswered(*s.server, t::kPaced);
        std::uint64_t there = 0;
        for (auto const &datagram : sent)
            if (datagram.remote.port() == p.seen_from)
                there += datagram.payload.size();
        EXPECT_GT(there, 0u);
        std::cout << "[  SENT    ] " << there << " bytes for a request of " << t::bytes_in(request) << ", " << t::bytes_in(sent) << " in all\n";
        if (!moved) {
            EXPECT_GT(there, 3 * t::bytes_in(request)) << "the answer is too small to tell a limit";
            continue;
        }
        EXPECT_LE(there, 3 * t::bytes_in(request)) << "an address that has not answered was sent more than three times its bytes";
        for (auto const &datagram : sent)
            if (datagram.remote.port() == p.seen_from)
                p.take(datagram);
        std::size_t arrived = 0;
        for (const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
             arrived < answer.size() && std::chrono::steady_clock::now() < give_up;) {
            t::serve_timer(*p.client);
            for (auto const &datagram : p.translated(p.client->drain_packets()))
                s.hand(datagram);
            t::serve_timer(*s.server);
            t::route(*s.server, peers);
            for (auto const &event : p.client->drain_events())
                if (event.type == t::kind::stream_data)
                    arrived += event.payload.size();
        }
        EXPECT_EQ(arrived, answer.size()) << "the answer did not go on once the address had answered";
        EXPECT_TRUE(s.says_what_it_was_given());
    }
}

/**
 * @test A server with no Retry sends an address it has not validated three times what it received from it at most (RFC 9000 §8.1)
 * @brief A certificate chain larger than that, and a client that does not answer: what the server sends, its probes included, stops at
 *        exactly three times the client's bytes. Then the client reads it and the handshake goes on to its end.
 */
TEST(QuicFirstAnswer, WithoutRetry) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    const t::long_chain                   chain(24);
    t::counted_server                     s(false, chain.path());
    std::vector<std::unique_ptr<t::peer>> peers;
    auto                                 &p = *peers.emplace_back(std::make_unique<t::peer>(54321));
    for (auto const &datagram : t::unanswered(*p.client, t::kPaced))
        s.hand(datagram);
    const auto sent = t::unanswered(*s.server, t::kProbes);
    EXPECT_EQ(t::bytes_in(sent), 3 * s.bytes) << sent.size() << " packets sent for " << s.packets;
    for (auto const &datagram : sent)
        p.take(datagram);
    EXPECT_TRUE(t::exchange(s, peers, [&] { return p.connected; }));
}

/**
 * @test Under Retry, a datagram that carries no token is answered by the Retry alone, however often it comes
 * @brief One packet each, smaller than a tenth of the datagram; nothing follows it, no connection is made, nothing is told.
 */
TEST(QuicFirstAnswer, WithRetry) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    const t::long_chain chain(24);
    t::counted_server   s(true, chain.path());
    t::peer             p(54321);
    const auto          flight = t::unanswered(*p.client, t::kPaced);
    ASSERT_FALSE(flight.empty());
    for (int times = 0; times < 5; ++times)
        for (auto const &datagram : flight) {
            s.hand_unread(datagram, datagram.payload);
            const auto retries = t::unanswered(*s.server, t::kProbes);
            ASSERT_EQ(retries.size(), 1u);
            ASSERT_LT(t::bytes_in(retries), datagram.payload.size() / 10);
        }
    EXPECT_TRUE(s.says_what_it_was_given()) << "no connection was made";
    EXPECT_TRUE(s.server->drain_events().empty());
}

/**
 * @test The token echoed validates the client's address (RFC 9000 §8.1.2): the server's whole handshake flight leaves at once
 * @brief A chain larger than three times what the client sent, smaller than the first congestion window: the client is connected by the
 *        answer to its second flight, the one with the token.
 */
TEST(QuicFirstAnswer, AfterTheToken) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    const t::long_chain chain(8);
    t::counted_server   s(true, chain.path());
    t::peer             p(54321);
    const auto          flight = t::flight_to_accept(s, p, true);
    ASSERT_FALSE(flight.empty()) << "the client did not take the Retry";
    for (auto const &datagram : flight)
        s.hand(datagram);
    const auto sent = t::unanswered(*s.server, t::kPaced);
    EXPECT_GT(t::bytes_in(sent), 3 * s.bytes) << "held to the limit of an address that is not validated";
    for (auto const &datagram : sent)
        p.take(datagram);
    for (auto const &event : p.client->drain_events())
        p.connected = p.connected || event.type == t::kind::connected;
    EXPECT_TRUE(p.connected) << "a third flight of the client's is needed";
}

/**
 * @test A token that fails its check makes no connection: nothing is sent for it, nothing is told
 * @brief Altered; and whole, from another address than the one it was given to. The client's own, after them, is served.
 */
TEST(QuicFirstAnswer, ATokenThatFailsItsCheck) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    t::counted_server                     s(true);
    std::vector<std::unique_ptr<t::peer>> peers;
    auto                                 &p      = *peers.emplace_back(std::make_unique<t::peer>(54321));
    const auto                            flight = t::flight_to_accept(s, p, true);
    ASSERT_FALSE(flight.empty()) << "the client did not take the Retry";

    auto       altered = flight.front().payload;
    const auto token   = t::token_in(altered);
    ASSERT_FALSE(token.empty()) << "it carries no token";
    token[token.size() / 2] ^= std::byte{1};
    s.hand_unread(flight.front(), altered);

    auto elsewhere  = flight.front();
    elsewhere.local = qb::io::endpoint{"127.0.0.1", 54399}; // its sender's
    s.hand_unread(elsewhere, elsewhere.payload);

    EXPECT_TRUE(t::unanswered(*s.server, t::kProbes).empty());
    EXPECT_TRUE(s.server->drain_events().empty());
    EXPECT_EQ(s.server->current_stats().active_connections, 0u);
    EXPECT_TRUE(s.says_what_it_was_given());

    for (auto const &datagram : flight)
        s.hand(datagram);
    EXPECT_TRUE(t::exchange(s, peers, [&] { return p.connected; }));
}

/**
 * @test A server with no Retry takes no token for a proof: a client that carries one is sent three times its bytes at most
 * @brief The token is another server's, whose Retry the client took before its datagrams went to this one.
 */
TEST(QuicFirstAnswer, ATokenWithoutRetry) {
    namespace t = quic_first_exchange_test;
    ASSERT_TRUE(require_ssl_files());
    const t::long_chain chain(24);
    t::counted_server   another(true);
    t::counted_server   s(false, chain.path());
    t::peer             p(54321);
    auto                flight = t::flight_to_accept(another, p, true);
    ASSERT_FALSE(flight.empty()) << "the client did not take the Retry";
    ASSERT_FALSE(t::token_in(flight.front().payload).empty()) << "it carries no token";
    for (auto const &datagram : flight)
        s.hand(datagram);
    const auto sent = t::unanswered(*s.server, t::kProbes);
    EXPECT_EQ(t::bytes_in(sent), 3 * s.bytes) << sent.size() << " packets sent for " << s.packets;
}
#endif // QB_HAS_QUIC
