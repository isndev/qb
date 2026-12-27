/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/quic/quic-endpoint-loop.cpp
 * @brief `qb::io::async::quic::endpoint` event-loop body — the live UDP/timer/watcher paths.
 *
 * `unit/quic/quic-adapter.cpp` already proves every facade-to-backend *delegation* and event
 * *dispatch* branch with the in-memory `FakeQuicBackend` (no socket, no loop). `system/quic/
 * quic-handshake.cpp` proves the happy-path loopback handshake end-to-end. What neither covers — and
 * what this file targets — are the `endpoint`'s own *event-loop body* branches that only execute when
 * a REAL libngtcp2 backend produces real packets/timeouts AND the framework's libev watchers actually
 * fire (`endpoint.h:890-960,1086-1133,2557-2608`):
 *
 *   - the `on(event::io)` EV_READ receive loop bounded by `settings.udp_rx_batch_size` — the
 *     budget-limited datagram drain (the live handshake leaves the budget unlimited, so the
 *     `budget-- > 0` ceiling and the mid-loop `ret == 0` break are never reached there);
 *   - `flush_udp_packets` over the REAL bound socket throttled by `settings.udp_tx_batch_size`
 *     (multi-poll flush against a live peer — the unit test only throttles the mock);
 *   - `drain_packets_under` arming EV_WRITE when the backend `wants_write()` and reverting to
 *     EV_READ once the pending queue empties;
 *   - `arm_timer` computing a real future deadline from `backend::next_timeout()` and `on(timer&)`
 *     firing `backend::on_timeout` so an idle connection is torn down by the timer path (not by an
 *     inbound packet);
 *   - the destructor's `close_as_it_is_destroyed()` + `unregister_watchers()` running on a still-connected live endpoint.
 *
 * Every case here needs the native backend (`QB_HAS_QUIC`), a real UDP loopback socket and the shipped
 * TLS cert (cert absence is a HARD failure, never a silent skip). The handshakes are
 * de-flaked with the shared deadline-bounded `pump_until`. Ephemeral ports only.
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

#include <atomic>
#include <chrono>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <algorithm>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>
#include <qb/io/udp/socket.h>

#include "qb_test_private_member.h"
#include "../../shared/coroutine_test_support.h"
#include "../../shared/loop_kill.h"
#include "../../shared/quic_test_doubles.h"
#include "../../shared/ssl_fixtures.h"

using qb::io::test::CallbackQuicClient;
using qb::io::test::CallbackQuicServer;
using qb::io::test::pump_until;
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;

/// Ends a wait that has failed: only a hang reaches it. A loaded host stops a thread for seconds, and a wait that is met costs none of it.
constexpr std::chrono::seconds kHang{30};

/// The attempts given up in a row because the library's pacing held the flight at `connected`: a case makes the next one, and fails here.
/// A room, not a proof: chosen three times the longest row seen, 66 on macOS at a load of 61, 12 in 2 183 rows on x86-64. Attempts on a
/// loaded host are not independent, so no probability is claimed.
constexpr int kHeldInARow = 200;

using State = qb::io::async::quic::endpoint::state;

namespace {

// Bring up a server on an ephemeral port and a client connected to it; pump (loudly bounded) until both
// endpoints reach `connected`. ALPN defaults to {"h3"}. Mirrors the establish_loopback in
// quic-handshake.cpp but is duplicated here so this TU is self-contained (the helper is in an anonymous
// namespace there and not shared).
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

    ASSERT_TRUE(pump_until([&] { return server.current_state() == State::connected && client.current_state() == State::connected; }, kHang))
        << "QUIC loopback handshake did not complete";
}

} // namespace

// =============================================================================
// RX BATCH BUDGET — the budget-bounded EV_READ datagram drain in on(event::io)
// =============================================================================

/**
 * @test A tiny udp_rx_batch_size still delivers a multi-packet payload across several poll cycles
 * @brief `on(event::io)` reads at most `settings.udp_rx_batch_size` datagrams per EV_READ wakeup
 *        (endpoint.h:2557-2606). With the budget pinned to 1 on the server, a client payload that the
 *        backend fragments across multiple QUIC packets cannot all be consumed in a single readable
 *        wakeup — the loop hits the `budget-- > 0` ceiling and yields, and the framework re-arms
 *        EV_READ so the remainder is drained on subsequent wakeups. Driving a payload to the server
 *        with rx_batch==1 therefore EXERCISES the budget ceiling (the live handshake leaves the budget
 *        unlimited, so that branch is otherwise never taken) while still delivering the whole message.
 *        Asserted on the delivered bytes, not on internal counters.
 */
TEST(QuicEndpointLoop, RxBatchBudgetDeliversMultiPacketPayloadAcrossPolls) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    qb::io::quic::settings server_settings;
    server_settings.udp_rx_batch_size = 1; // one datagram per readable wakeup -> forces the budget ceiling

    CallbackQuicServer            server;
    qb::io::async::quic::endpoint client;
    server.set_settings(server_settings);

    establish_loopback(server, client);

    // A payload large enough that ngtcp2 splits it across more than one QUIC packet, so the server's
    // rx_batch==1 read loop must span several EV_READ wakeups to consume it all.
    const std::string payload(48 * 1024, 'q');
    auto              stream = client.open_bidirectional_stream();
    client.send_stream_data(stream.id(), payload, true);

    EXPECT_TRUE(pump_until([&] { return server.received.size() == payload.size(); }, kHang))
        << "the rx-batch-limited server never assembled the full multi-packet payload";
    EXPECT_EQ(server.received, payload);
    EXPECT_GE(server.stream_started, 1);

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

// =============================================================================
// TX BATCH BUDGET — flush_udp_packets over the live socket, throttled per poll
// =============================================================================

/**
 * @test A tiny udp_tx_batch_size still flushes a large response across several poll cycles
 * @brief `flush_udp_packets` sends at most `settings.udp_tx_batch_size` datagrams per call before
 *        leaving the remainder queued for the next EV_WRITE/poll (endpoint.h:1086-1133). With the budget
 *        pinned to 1 on the server, a large server-initiated payload cannot drain in a single flush:
 *        `watch_the_socket` must observe the still-non-empty pending queue, arm EV_WRITE
 *        (endpoint.h:1235-1237), and the subsequent writable wakeups must flush the rest. The client
 *        receiving the whole payload proves the throttled multi-poll flush over the REAL socket (the
 *        unit test only throttles the mock backend; here the bytes travel a live loopback datagram
 *        path and the EV_WRITE re-arm is genuinely taken).
 */
TEST(QuicEndpointLoop, TxBatchBudgetFlushesLargePayloadAcrossPolls) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    // A server that records the connection id and can push a large stream to the client.
    struct PushServer : qb::io::async::quic::server<PushServer, qb::io::test::DummyQuicStreamSession> {
        std::uint64_t connection_id = 0;
        void
        on(qb::io::async::quic::event::connected const &ev) {
            connection_id = ev.connection_id;
        }
    };
    struct RecvClient : qb::io::async::quic::connector<RecvClient, qb::io::test::DummyQuicStreamSession> {
        std::string received;
        void
        on(qb::io::async::quic::event::stream_data const &ev) {
            received.append(ev.payload.data(), ev.payload.size());
        }
    };

    qb::io::quic::settings server_settings;
    server_settings.udp_tx_batch_size = 1; // one datagram per flush -> forces EV_WRITE re-arm + multi-poll drain

    PushServer server;
    RecvClient client;
    server.set_settings(server_settings);

    establish_loopback(server, client);

    ASSERT_TRUE(pump_until([&] { return server.connection_id != 0; }, kHang)) << "server never learned the connection id";

    const std::string payload(48 * 1024, 'z');
    auto             *session = server.open_bidirectional_stream_session(server.connection_id);
    ASSERT_NE(session, nullptr);
    session->publish(std::string_view{payload.data(), payload.size()});
    ASSERT_TRUE(server.flush_stream_session(server.connection_id, session->id()));

    EXPECT_TRUE(pump_until([&] { return client.received.size() == payload.size(); }, kHang))
        << "the tx-batch-limited server never flushed the full large payload";
    EXPECT_EQ(client.received, payload);

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

// =============================================================================
// TIMER PATH — arm_timer / on(timer&) drive an idle-timeout teardown
// =============================================================================

/**
 * @test The endpoint's timer watcher tears down an idle connection without any inbound packet
 * @brief `arm_timer` programs the libev timer from `backend::next_timeout()` and `on(event::timer&)`
 *        feeds `backend::on_timeout(now)` (endpoint.h:890-960,2281-2302). With a very short idle_timeout
 *        on the client and the server then stopped (no more packets ever arrive), the ONLY thing that
 *        can close the client is its own timer firing: the connection must transition to `closed`
 *        purely through the timer path. This is the one teardown the packet-driven tests never reach
 *        (every other close is triggered by an inbound datagram or an explicit close() call). A loud,
 *        generous deadline guards against a hang if the timer never fires.
 */
TEST(QuicEndpointLoop, IdleTimeoutClosesConnectionViaTimerPath) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();

    // A stop of the client's thread or of the server's can let the idle timeout end the handshake itself: then the case is played again.
    constexpr std::chrono::milliseconds idle{300};
    const auto                          give_up = std::chrono::steady_clock::now() + kHang;
    for (bool played = false; !played;) {
        std::chrono::steady_clock::duration server_held{}; // read once its thread has ended: a stop is seen at its end
        std::atomic<unsigned short>         port{0};
        std::atomic<bool>                   server_failed{false};
        std::atomic<bool>                   stop{false};
        std::thread                         worker([&] {
            qb::io::async::init();
            CallbackQuicServer server;
            if (!server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"})) {
                server_failed.store(true);
                return;
            }
            qb::io::test::stop_witness stops;
            port.store(server.local_endpoint().port());
            while (!stop.load() && server.connected == 0) {
                qb::io::async::listener::current.run(EVRUN_NOWAIT);
                stops.look();
            }
            stops.look();
            server_held = stops.held();
            // Keep the UDP socket and backend alive, but stop all server progress.
            // No CONNECTION_CLOSE can reach the client before its idle verdict.
            while (!stop.load())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            server.close();
            qb::io::async::listener::current.clear();
        });
        struct worker_cleanup {
            std::atomic<bool> &stop;
            std::thread       &worker;
            ~worker_cleanup() {
                stop.store(true);
                if (worker.joinable())
                    worker.join();
            }
        } cleanup{stop, worker};

        ASSERT_TRUE(pump_until([&] { return port.load() != 0 || server_failed.load(); }, kHang));
        ASSERT_FALSE(server_failed.load());
        qb::io::quic::settings settings;
        settings.idle_timeout = idle;
        CallbackQuicClient client;
        client.set_settings(settings);
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        qb::io::test::stop_witness stops{std::chrono::milliseconds(10)}; // a step of the pump is 5 ms
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(port.load())}, tls, {"h3"}));
        // Told connected, never "its state is connected at a look of this loop": the idle timeout can come between two looks.
        EXPECT_TRUE(pump_until(
            [&] {
                if (client.connected == 0)
                    stops.look();
                return client.current_state() == State::closed;
            },
            kHang))
            << "the idle client was never closed by its timer path";
        played = client.connected != 0;
        if (!played) {
            const auto client_held = stops.held();
            stop.store(true);
            worker.join();
            ASSERT_GE(client_held + server_held, idle / 2) << "the client never connected, and no thread was stopped";
            ASSERT_LT(std::chrono::steady_clock::now(), give_up) << "no handshake outlived its idle timeout";
            continue;
        }
        EXPECT_EQ(client.connected, 1);
        EXPECT_EQ(client.current_state(), State::closed);
        EXPECT_GE(client.closed, 1);
        EXPECT_EQ(client.last_close_reason, qb::io::quic::disconnect_reason::idle_timeout);
        client.close();
    }
    qb::io::async::listener::current.clear();
}

// =============================================================================
// DESTRUCTOR TEARDOWN — close_as_it_is_destroyed() + unregister_watchers() on a live, connected endpoint
// =============================================================================

TEST(QuicEndpointLoop, ReconnectAfterCloseRearmsIoWatcherOnNewSocket) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();

    CallbackQuicServer server;
    CallbackQuicClient client;
    establish_loopback(server, client);
    ASSERT_GE(server.connected, 1);

    const auto uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    client.close();
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    ASSERT_TRUE(client.connect(qb::io::uri{uri}, tls, {"h3"}));
    ASSERT_TRUE(pump_until([&] { return client.current_state() == State::connected && server.connected >= 2; }, kHang))
        << "reconnect did not deliver the new socket's read events";

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test Destroying a still-connected live endpoint closes it and drops its watchers cleanly
 * @brief The endpoint destructor runs `close_as_it_is_destroyed()` then `unregister_watchers()` (endpoint.h:1780-1788). The
 *        unit-tier ListenerClearDoesNotDangleEndpointWatchers proves this for a MOCK-backed endpoint
 *        torn down by an explicit listener clear; here a NATIVE-backed client is brought to `connected`
 *        over the live loopback and then destroyed while still open, so the destructor runs
 *        against a real libngtcp2 connection (draining + socket close) and unregister_watchers() drops
 *        the real libev IO + timer watchers. The listener returning to its pre-connect size proves no
 *        watcher leaked; running cleanly under the suite's ASan config proves no dangling handle.
 */
TEST(QuicEndpointLoop, DestructorClosesAndUnregistersWatchersOnLiveEndpoint) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    qb::io::async::init();

    CallbackQuicServer server;
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    ASSERT_GT(server.local_endpoint().port(), 0);

    const auto baseline = qb::io::async::listener::current.size();

    {
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;

        CallbackQuicClient client;
        const auto         uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
        ASSERT_TRUE(client.connect(qb::io::uri{uri}, client_tls, {"h3"}));

        ASSERT_TRUE(pump_until([&] { return client.current_state() == State::connected && server.connected >= 1; }, kHang))
            << "the client never connected";
        EXPECT_TRUE(client.is_open());

        // client goes out of scope here: ~endpoint() must close() the live connection and
        // unregister_watchers() must drop both registered libev watchers.
    }

    // The two watchers the live client registered (IO + timer) are gone; the listener is back to the
    // size it had before the client connected (the server's own two watchers remain).
    EXPECT_EQ(qb::io::async::listener::current.size(), baseline) << "the destructor leaked a watcher";

    server.close();
    qb::io::async::listener::current.clear();
}

TEST(QuicEndpointLoop, RemoteUnidirectionalStreamQuotaRenewsAfterClose) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();

    CallbackQuicServer            server;
    qb::io::async::quic::endpoint client;
    auto                          settings = server.settings();
    settings.max_streams_uni               = 1;
    server.set_settings(settings);
    establish_loopback(server, client);

    for (int i = 0; i < 4; ++i) {
        bool          opened    = false;
        std::uint64_t stream_id = 0;
        ASSERT_TRUE(pump_until(
            [&] {
                try {
                    auto stream = client.open_unidirectional_stream();
                    stream_id   = stream.id();
                    opened      = true;
                    return true;
                } catch (std::runtime_error const &) {
                    return false; // peer has not yet delivered its next MAX_STREAMS
                }
            },
            kHang))
            << "remote unidirectional slot " << i << " was not restored";
        ASSERT_TRUE(opened);

        const char byte = static_cast<char>('a' + i);
        client.send_stream_data(stream_id, std::string_view{&byte, 1}, true);
        ASSERT_TRUE(pump_until([&] { return server.received.size() == static_cast<std::size_t>(i + 1); }, kHang));
    }
    EXPECT_EQ(server.received, "abcd");
    EXPECT_EQ(server.stream_started, 4);
    EXPECT_EQ(server.last_stream_direction, qb::io::quic::stream_direction::unidirectional);
    EXPECT_EQ(server.last_stream_origin, qb::io::quic::stream_origin::remote);
    EXPECT_EQ(server.connected, 1);

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test A stream without flow-control credit does not keep the endpoint's writer spinning
 * @brief The server grants 16 bytes per client stream and never more on its own. The client queues 64
 *        bytes: 16 go out, the rest waits for credit. An idle endpoint must then make no writer attempt
 *        per loop pass: over 1000 non-blocking passes the client's backend may be drained only for the
 *        few packets or timers that really arrive, never once per pass for the UDP socket's permanent
 *        writability. When the server grants credit the remaining 48 bytes follow (Huly QB-333: the
 *        refused data kept `wants_write()` true, so EV_WRITE stayed armed and every pass re-ran the
 *        writer for nothing).
 */
TEST(QuicEndpointLoop, CreditBlockedStreamLeavesTheWriterIdle) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();

    struct CreditServer : qb::io::async::quic::server<CreditServer, qb::io::test::DummyQuicStreamSession> {
        std::uint64_t connection_id = 0;
        std::string   received;
        void
        on(qb::io::async::quic::event::connected const &ev) {
            connection_id = ev.connection_id;
        }
        void
        on(qb::io::async::quic::event::stream_data const &ev) {
            received.append(ev.payload.data(), ev.payload.size());
        }
    };

    qb::io::quic::settings server_settings;
    server_settings.max_stream_data_bidi_remote = 16;
    CreditServer server;
    server.set_settings(server_settings);
    auto               counting = std::make_unique<qb::io::test::CountingNativeBackend>();
    auto              *probe    = counting.get();
    CallbackQuicClient client{std::move(counting)};
    establish_loopback(server, client);
    ASSERT_TRUE(pump_until([&] { return server.connection_id != 0; }, kHang));

    const std::string payload(64, 'b');
    auto              stream = client.open_bidirectional_stream();
    client.send_stream_data(stream.id(), std::string_view{payload});
    ASSERT_TRUE(pump_until([&] { return server.received.size() == 16; }, kHang)) << "the stream's 16 bytes of credit";

    constexpr std::size_t passes = 1000;
    const auto            before = probe->writer_attempts;
    for (std::size_t i = 0; i < passes; ++i)
        qb::io::async::run(EVRUN_NOWAIT);
    const auto attempts = probe->writer_attempts - before;
    RecordProperty("writer_attempts_in_idle_passes", std::to_string(attempts) + "/" + std::to_string(passes));
    EXPECT_LT(attempts, passes / 10) << attempts << " writer attempts in " << passes << " idle passes with only credit-refused data queued";
    EXPECT_EQ(server.received.size(), 16u);

    server.extend_stream_credit(server.connection_id, stream.id(), payload.size());
    EXPECT_TRUE(pump_until([&] { return server.received.size() == payload.size(); }, kHang)) << "credit must resume the stream";
    EXPECT_EQ(server.received, payload);

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_turn_test {

// A server endpoint that keeps the id of the connection it was told connected.
class TurnServer : public qb::io::async::quic::endpoint {
public:
    std::uint64_t connection_id = 0;
    using endpoint::endpoint;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        connection_id = ev.connection_id;
    }
};

// Both ends quiet: neither has a deadline in the next two seconds -- the handshake's acknowledgements and their timers
// are done.
[[nodiscard]] inline bool
quiet(qb::io::test::CountingNativeBackend const &a, qb::io::test::CountingNativeBackend const &b) {
    return pump_until(
        [&] {
            const auto horizon = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            return a.next_timeout() > horizon && b.next_timeout() > horizon;
        },
        kHang);
}

// Whether a server given work holds it with no timer of its own to send it: nothing left since `sent_before`, and its
// next deadline more than a second away.
[[nodiscard]] inline bool
held_past_its_timer(qb::io::test::CountingNativeBackend const &server, std::uint64_t sent_before) {
    return server.packets_out == sent_before && server.next_timeout() > std::chrono::steady_clock::now() + std::chrono::seconds(1);
}

} // namespace quic_endpoint_loop_turn_test

/**
 * @test What a server writes on a quiet connection leaves in the drain after the write, or at the timer the library
 *       asks for -- never at a later deadline of the connection's
 * @brief Huly QB-1284: the write a send makes is attempted in the drain after it, under a running loop and over the
 *        qb-io that installs. A connection quiet at both ends (no deadline in the next two seconds), then five writes
 *        made outside any dispatch, each after the connection is quiet again: the loop passes until the client holds
 *        the bytes, every pass but the client's read one of the server's timer (its calls counted). A server that left
 *        the bytes unsent with its next deadline over a second away holds them for a later deadline: refused at once.
 *        These writes are small: the library holds none of them back. A write it holds for its pacing is staged, and
 *        followed to its timer passes, by QuicNativeServerTurn's case in quic-handshake.
 */
TEST(QuicEndpointLoop, WhatAServerWritesLeavesInTheDrainAfterTheWriteOrAtTheTimerTheLibraryAsksFor) {
    namespace t = quic_endpoint_loop_turn_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();
    auto               serving = std::make_unique<qb::io::test::CountingNativeBackend>();
    auto               reading = std::make_unique<qb::io::test::CountingNativeBackend>();
    auto              *s       = serving.get();
    auto              *c       = reading.get();
    t::TurnServer      server{std::move(serving)};
    CallbackQuicClient client{std::move(reading)};
    establish_loopback(server, client);
    ASSERT_TRUE(pump_until([&] { return server.connection_id != 0; }, kHang));
    const auto  stream = server.open_bidirectional_stream(server.connection_id);
    std::string expected;
    std::string spelled;
    for (int k = 0; k < 5; ++k) {
        ASSERT_TRUE(t::quiet(*s, *c)) << "write " << k << ": the connection never became quiet, the case proves nothing";
        const std::string bytes(24, static_cast<char>('k' + k));
        expected += bytes;
        const auto sent_before   = s->packets_out;
        const auto timers_before = s->timer_calls;
        server.send_stream_data(server.connection_id, stream.id(), std::string_view{bytes});
        int  passes = 0;
        bool held   = false;
        while (client.received.size() < expected.size() && passes < 10) {
            if (t::held_past_its_timer(*s, sent_before)) {
                held = true;
                break;
            }
            qb::io::async::run(EVRUN_ONCE);
            ++passes;
        }
        const auto timer_passes = s->timer_calls - timers_before;
        spelled += std::to_string(passes) + "/" + std::to_string(timer_passes) + " ";
        ASSERT_FALSE(held) << "write " << k << ": its bytes were held, the server's next deadline over a second away";
        ASSERT_EQ(client.received, expected) << "write " << k << ": its bytes did not arrive in " << passes << " passes";
        EXPECT_LE(static_cast<std::uint64_t>(passes), 1 + timer_passes)
            << "write " << k << ": a pass that was neither the client's read nor the server's timer";
    }
    std::cout << "[  COUNT   ] per write, the loop passes to the client's read / the server's timer calls among them: " << spelled << '\n';
    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_credit_test {

/// A stream session whose protocol ends it at its first 4-byte frame: it answers "ack!" and closes after delivering
/// it (close_after_deliver()). Installed on stream 0 only; the sessions of the other streams have no protocol and hold
/// what they are fed, unread -- never given back.
class EndingSession : public qb::io::use<EndingSession>::quic::session {
public:
    using Base = qb::io::use<EndingSession>::quic::session;
    using Base::Base;

    struct frame {};

    void
    on(frame &&) {
        publish("ack!", std::size_t{4});
        close_after_deliver();
    }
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
        _io.on(EndingSession::frame{});
    }
    void
    reset() noexcept final {}
};

class GivingBackServer : public qb::io::async::quic::server<GivingBackServer, EndingSession> {
public:
    std::uint64_t connection_id = 0;
    std::uint64_t held          = 0; ///< what the sessions of the other streams were fed: held, never read

    void
    on(qb::io::async::quic::event::connected const &ev) {
        connection_id = ev.connection_id;
    }
    void
    on(EndingSession &session) {
        if (session.id() == 0)
            session.switch_protocol<EndingProtocol>(session);
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        if (ev.id != 0)
            held += ev.payload.size();
    }
};

} // namespace quic_endpoint_loop_credit_test

/**
 * @test What a stream brings after its session ended is given back over ngtcp2: the connection's window is not lost
 * @brief Huly QB-1283: the server's session on stream 0
 *        ends by its own protocol at its first frame -- "ack!", then its stream finished -- while the client goes on
 *        sending more than the stream's and the connection's initial windows on it. The server drops what follows,
 *        stops the stream (the client hears it closed) and forgets it once that stop has closed it. ngtcp2 credits
 *        only what it never delivered: every byte it delivered for stream 0 is the server's to give back. The proof
 *        is a second stream whose session holds everything, unread: it carries nearly the connection's whole initial
 *        window, which it can only when what stream 0 delivered was given back -- without, the connection stalls.
 */
TEST(QuicEndpointLoop, WhatAStreamBringsAfterItsSessionEndedIsGivenBackToTheConnection) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();

    // ngtcp2 sends MAX_DATA only once what was given back passes a quarter of the connection's window (its
    // conn_should_send_max_data()), and the client sends stream 0 a few packets before the stop reaches it -- 3.5 KB
    // measured, a 16 KiB window's quarter never passed: the window is 2 KiB, whose quarter one packet of stream 0
    // passes.
    constexpr std::uint64_t stream_window     = 32 * 1024;
    constexpr std::uint64_t connection_window = 2 * 1024;
    qb::io::quic::settings  server_settings;
    server_settings.max_stream_data_bidi_remote = stream_window;
    server_settings.connection_recv_window      = connection_window;

    quic_endpoint_loop_credit_test::GivingBackServer server;
    CallbackQuicClient                               client;
    server.set_settings(server_settings);
    establish_loopback(server, client);
    ASSERT_TRUE(pump_until([&] { return server.connection_id != 0; }, kHang));

    // Its first frame ends the session; the rest is more than both windows.
    const std::string ended = "bye!" + std::string(96 * 1024, 'e');
    auto              first = client.open_bidirectional_stream();
    ASSERT_EQ(first.id(), 0u);
    client.send_stream_data(first.id(), std::string_view{ended});
    EXPECT_TRUE(pump_until([&] { return client.stream_closed >= 1; }, kHang)) << "the server never stopped the stream whose session ended";
    EXPECT_TRUE(pump_until([&] { return !server.__is_ended_stream__(server.connection_id, first.id()); }, kHang))
        << "the server still remembers the stream as ended once it closed";
    EXPECT_EQ(server.stream_session(server.connection_id, first.id()), nullptr);

    // A held stream: nothing of it is read, so nothing of it is given back. It fits in the connection's initial window
    // only once what stream 0 delivered was given back.
    const std::string held(connection_window - 256, 'h');
    auto              second = client.open_bidirectional_stream();
    client.send_stream_data(second.id(), std::string_view{held});
    EXPECT_TRUE(pump_until([&] { return server.held == held.size(); }, kHang))
        << "the connection stalled at " << server.held << " of " << held.size()
        << " bytes: what stream 0 delivered after its session ended was never given back";
    EXPECT_EQ(server.held, held.size());

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

// =============================================================================
// THE STREAM LIMIT THIS SIDE OPENS TO -- read, and its raise told (Huly QB-1284)
// =============================================================================

namespace quic_endpoint_loop_limit_test {

using qb::io::async::quic::event::stream_limit_raised;
using qb::io::quic::stream_direction;

/// An endpoint that keeps what it is told, in order, and the credit it read inside each raise's handler.
class LimitEndpoint : public qb::io::async::quic::endpoint {
public:
    std::vector<std::string>                  told;
    std::vector<stream_limit_raised>          raised;
    std::vector<std::optional<std::uint64_t>> left_when_told;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told.push_back("connected " + std::to_string(ev.connection_id));
    }
    void
    dispatch(stream_limit_raised const &ev) override {
        told.push_back(std::string(ev.direction == stream_direction::bidirectional ? "bidirectional" : "unidirectional") + " limit "
                       + std::to_string(ev.limit) + " on " + std::to_string(ev.connection_id));
        raised.push_back(ev);
        left_when_told.push_back(ev.direction == stream_direction::bidirectional ? bidirectional_streams_left(ev.connection_id)
                                                                                 : unidirectional_streams_left(ev.connection_id));
    }
};

using LimitClient = LimitEndpoint;

/// A server that ends its half of each stream the client ended: the stream closes at both ends, and the server's
/// MAX_STREAMS gives its slot back.
class EndingServer : public LimitEndpoint {
protected:
    using LimitEndpoint::dispatch;
    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        if (ev.fin && ev.id % 4 == 0) // a stream the client opened, bidirectional: our half ended too
            send_stream_data(ev.connection_id, ev.id, std::string_view{}, true);
    }
};

std::string
spelled(std::vector<std::string> const &told) {
    std::string out;
    for (auto const &one : told)
        out += (out.empty() ? "" : ", ") + one;
    return out.empty() ? "nothing" : out;
}

/// The server of a pair: `bidirectional` and `unidirectional` streams the client may open.
void
limit_streams(EndingServer &server, std::uint64_t bidirectional, std::uint64_t unidirectional) {
    auto settings             = server.settings();
    settings.max_streams_bidi = bidirectional;
    settings.max_streams_uni  = unidirectional;
    server.set_settings(settings);
}

} // namespace quic_endpoint_loop_limit_test

/**
 * @test The credit reads what is left of the limit, an open past it throws and leaves the connection, and a raise is
 *       told with the new cumulative limit once a stream ended at both ends -- nothing told while none ends.
 */
TEST(QuicStreamLimit, TheCreditReadsWhatIsLeftAndARaiseIsToldWithTheNewLimit) {
    namespace t = quic_endpoint_loop_limit_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();

    t::EndingServer server;
    t::LimitClient  client;
    t::limit_streams(server, 2, 1);
    EXPECT_EQ(client.bidirectional_streams_left(), std::optional<std::uint64_t>{0}) << "a credit before any start";
    // Started, the peer's transport parameters not received yet: ngtcp2 tells its credit, 0 (Huly QB-1284).
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    EXPECT_EQ(server.bidirectional_streams_left(), std::optional<std::uint64_t>{0}) << "a listener's credit with no peer";
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, client_tls, {"h3"}));
    EXPECT_EQ(client.current_state(), State::connecting);
    EXPECT_EQ(client.bidirectional_streams_left(), std::optional<std::uint64_t>{0}) << "ngtcp2's credit before the peer's parameters";
    EXPECT_EQ(client.unidirectional_streams_left(), std::optional<std::uint64_t>{0});
    ASSERT_TRUE(pump_until([&] { return server.current_state() == State::connected && client.current_state() == State::connected; }, kHang))
        << "QUIC loopback handshake did not complete";
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100))); // what the handshake leaves, read
    std::cout << "[  LIMIT   ] told by the handshake: the client " << t::spelled(client.told) << "; the server " << t::spelled(server.told)
              << '\n';
    // ngtcp2 tells the limit the peer's transport parameters set, at the handshake: told, right after `connected`.
    EXPECT_EQ(client.told, (std::vector<std::string>{"connected 0", "bidirectional limit 2 on 0", "unidirectional limit 1 on 0"}));
    ASSERT_FALSE(server.told.empty());
    const std::string peer = server.told.front().substr(std::string("connected ").size());
    EXPECT_EQ(server.told,
              (std::vector<std::string>{"connected " + peer, "bidirectional limit 100 on " + peer, "unidirectional limit 100 on " + peer}))
        << "the server's: the client's default limits";
    const std::size_t at_connect = client.raised.size();

    EXPECT_EQ(client.bidirectional_streams_left(), 2u);
    EXPECT_EQ(client.unidirectional_streams_left(), 1u);
    auto first = client.open_bidirectional_stream();
    EXPECT_EQ(client.bidirectional_streams_left(), 1u);
    auto second = client.open_bidirectional_stream();
    EXPECT_EQ(client.bidirectional_streams_left(), 0u);
    std::string refused;
    try {
        static_cast<void>(client.open_bidirectional_stream());
        ADD_FAILURE() << "an open past the credit did not throw";
    } catch (std::runtime_error const &e) {
        refused = e.what();
    }
    std::cout << "[  LIMIT   ] an open past the credit: \"" << refused << "\"\n";
    EXPECT_EQ(client.current_state(), State::connected) << "an open past the credit took the connection";
    EXPECT_EQ(client.bidirectional_streams_left(), 0u);

    // Nothing ends: nothing raised.
    client.send_stream_data(second.id(), std::string_view{"x"}, false);
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(200)));
    EXPECT_EQ(client.raised.size(), at_connect) << "a raise told while no stream ended: " << t::spelled(client.told);

    // The first stream ends at both ends: the server's MAX_STREAMS raises the limit to 3, told once.
    client.send_stream_data(first.id(), std::string_view{"a"}, true);
    ASSERT_TRUE(pump_until([&] { return client.raised.size() > at_connect; }, kHang)) << "no raise told once a stream ended at both ends";
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100)));
    std::cout << "[  LIMIT   ] told after one stream ended: " << t::spelled(client.told) << '\n';
    ASSERT_EQ(client.raised.size(), at_connect + 1) << t::spelled(client.told);
    EXPECT_EQ(client.raised.back().connection_id, first.connection_id());
    EXPECT_EQ(client.raised.back().direction, t::stream_direction::bidirectional);
    EXPECT_EQ(client.raised.back().limit, 3u);
    EXPECT_EQ(client.left_when_told.back(), 1u) << "the credit read inside the raise's handler";
    EXPECT_EQ(client.bidirectional_streams_left(), 1u);
    static_cast<void>(client.open_bidirectional_stream());
    EXPECT_EQ(client.bidirectional_streams_left(), 0u);

    // The unidirectional twin: its one stream ended, the limit raised to 2.
    auto uni = client.open_unidirectional_stream();
    EXPECT_EQ(client.unidirectional_streams_left(), 0u);
    client.send_stream_data(uni.id(), std::string_view{"u"}, true);
    ASSERT_TRUE(pump_until([&] { return client.raised.size() > at_connect + 1; }, kHang)) << "no raise told once a unidirectional stream ended";
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100)));
    ASSERT_EQ(client.raised.size(), at_connect + 2) << t::spelled(client.told);
    EXPECT_EQ(client.raised.back().direction, t::stream_direction::unidirectional);
    EXPECT_EQ(client.raised.back().limit, 2u);
    EXPECT_EQ(client.unidirectional_streams_left(), 1u);
    EXPECT_EQ(client.bidirectional_streams_left(), 0u) << "a unidirectional raise read as a bidirectional one";

    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test The credit of a connection that is not up is 0: one this side is closing, one whose peer's close it read
 *       (draining), an id that names no connection of the endpoint -- and a server reads its sole peer's.
 */
TEST(QuicStreamLimit, AConnectionThatIsNotUpReadsNoCredit) {
    namespace t = quic_endpoint_loop_limit_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();

    for (const bool this_side : {true, false}) {
        SCOPED_TRACE(this_side ? "this side closes" : "the peer closes");
        t::EndingServer server;
        t::LimitClient  client;
        t::limit_streams(server, 2, 1);
        establish_loopback(server, client);
        EXPECT_EQ(client.bidirectional_streams_left(), 2u);
        EXPECT_EQ(client.bidirectional_streams_left(12345), 0u) << "an id that names no connection of the client";
        EXPECT_EQ(server.bidirectional_streams_left(), 100u) << "the server's credit: the client's default limit";
        EXPECT_EQ(server.unidirectional_streams_left(), 100u);
        if (this_side) {
            client.close_connection(0, 0, "closing");
            EXPECT_EQ(client.bidirectional_streams_left(), 0u) << "a credit on a connection this side is closing";
            EXPECT_EQ(client.unidirectional_streams_left(), 0u);
        } else {
            server.close_connection(0, 0, "closing");
            ASSERT_TRUE(pump_until([&] { return client.current_state() == State::closed; }, kHang)) << "the peer's close was not read";
            EXPECT_EQ(client.bidirectional_streams_left(), 0u) << "a credit on a connection whose peer closed it";
        }
        client.close();
        server.close();
        qb::io::async::listener::current.clear();
    }
}

namespace quic_endpoint_loop_client_id_test {

/// An endpoint -- a client, or a connector that listens then connects -- that keeps what it is told, in one line.
class TellingEndpoint : public qb::io::async::quic::endpoint {
public:
    std::vector<std::string> told;
    std::uint64_t            last_connected = 0;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        last_connected = ev.connection_id;
        told.push_back("+" + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told.push_back("-" + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::stream_started const &ev) override {
        told.push_back("stream " + std::to_string(ev.id) + " on " + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        told.push_back("data on " + std::to_string(ev.connection_id) + ": " + std::string(ev.payload));
    }
    void
    dispatch(qb::io::async::quic::event::stream_closed const &ev) override {
        told.push_back("stream " + std::to_string(ev.id) + " closed on " + std::to_string(ev.connection_id));
    }
};

std::string
spelled(std::vector<std::string> const &told) {
    std::string out;
    for (auto const &one : told)
        out += (out.empty() ? "" : ", ") + one;
    return out.empty() ? "nothing" : out;
}

/// Every call of `client` that takes a connection id, with `id`, an id naming no connection of it: the open's answer,
/// then what the server was told and whether the client's own connection is still up.
std::string
act_on(TellingEndpoint &client, std::uint64_t id) {
    std::string open = "opened";
    try {
        static_cast<void>(client.open_bidirectional_stream(id));
    } catch (std::exception const &e) {
        open = e.what();
    }
    const std::byte one[] = {std::byte{'d'}};
    client.send_stream_data(id, 0, std::string_view{"x"}, true);
    client.send_datagram(id, one);
    client.reset_stream(id, 0, 7);
    client.stop_stream(id, 0, 7);
    client.extend_stream_credit(id, 0, 100);
    client.close_connection(id, 7, "an id naming no connection of the client");
    return open;
}

} // namespace quic_endpoint_loop_client_id_test

/**
 * @test On a client, an id that is neither 0 nor its connection's own names no connection: the open throws "unknown
 *       connection", and a send, a DATAGRAM, a reset, a stop, a credit and a close act on nothing -- in 3.3.0 each acted
 *       on the client's one connection (an open there, its close for any id) (Huly QB-1284). And the same for a
 *       connector that listened, then connected: an id of its server generation names nothing after the role changed.
 */
TEST(QuicStreamLimit, AClientActsOnNoConnectionForAnIdThatIsNotItsOwn) {
    namespace t = quic_endpoint_loop_client_id_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    {
        t::TellingEndpoint server, client;
        establish_loopback(server, client);
        const auto credit = client.bidirectional_streams_left();
        const auto open   = t::act_on(client, 12345);
        static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(200)));
        std::cout << "[  CLIENT  ] id 12345 on a client: the open \"" << open << "\"; the server was told " << t::spelled(server.told)
                  << "; the client " << (client.current_state() == State::connected ? "still connected" : "not connected") << '\n';
        EXPECT_EQ(open, "Cannot open a QUIC stream on an unknown connection");
        EXPECT_EQ(client.bidirectional_streams_left(), credit) << "an open for another id spent the client's credit";
        EXPECT_EQ(client.current_state(), State::connected) << "a close for another id closed the client's connection";
        EXPECT_EQ(t::spelled(server.told), "+" + std::to_string(server.last_connected)) << "an act for another id reached the server";
        EXPECT_EQ(t::spelled(client.told), "+" + std::to_string(client.last_connected)) << "a reset or a stop for another id was told";
        client.close();
        server.close();
        qb::io::async::listener::current.clear();
    }
    {
        // A connector of its own server generation first: it listens, a peer connects, its id is kept.
        t::TellingEndpoint connector, peer, server, client;
        establish_loopback(connector, peer);
        const auto generation_id = connector.last_connected;
        ASSERT_NE(generation_id, 0u);
        peer.close();
        connector.close();
        static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(50)));
        // Then it connects: the id of its server generation names nothing of its client connection.
        connector.told.clear();
        establish_loopback(server, connector);
        const auto open = t::act_on(connector, generation_id);
        static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(200)));
        std::cout << "[  CLIENT  ] id " << generation_id << " of its server generation on a connector that connected: the open \"" << open
                  << "\"; the server was told " << t::spelled(server.told) << '\n';
        EXPECT_EQ(open, "Cannot open a QUIC stream on an unknown connection");
        EXPECT_EQ(connector.current_state(), State::connected) << "a close for its old peer's id closed its client connection";
        EXPECT_EQ(t::spelled(server.told), "+" + std::to_string(server.last_connected)) << "an act for its old peer's id reached the server";
        connector.close();
        server.close();
        qb::io::async::listener::current.clear();
    }
}

namespace quic_endpoint_loop_after_close_test {

/// A server whose handler of a peer's first data closes that connection, then opens a stream on it and resets it, and
/// resets the peer's stream: what it is told after, in order.
class ClosingServer : public qb::io::async::quic::endpoint {
public:
    std::vector<std::string> told;
    bool                     act = true;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told.push_back("+" + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told.push_back("-" + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::stream_closed const &ev) override {
        told.push_back("stream " + std::to_string(ev.id) + " closed on " + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        if (!std::exchange(act, false))
            return;
        close_connection(ev.connection_id, 3, "bye");
        try {
            const auto stream = open_bidirectional_stream(ev.connection_id);
            reset_stream(ev.connection_id, stream.id(), 9);
        } catch (std::exception const &) {
            // an open refused: nothing to reset
        }
        reset_stream(ev.connection_id, ev.id, 9);
        stop_stream(ev.connection_id, ev.id, 9);
        told.push_back("[closed, then reset and stopped]");
    }
};

} // namespace quic_endpoint_loop_after_close_test

/**
 * @test Nothing of a connection is told after its `connection_closed`: a reset or a stop made from a handler after its
 *       close queues no `stream_closed` behind that close
 * @brief Huly QB-1284 (3.3.0 too): a server's handler closes a peer's connection, then resets a stream of it -- one it
 *        opened there, inert, and the peer's -- and stops one: the connection, closing, queued each `stream_closed`
 *        behind its close, and the endpoint told them after it. The connection's close releases what waits on its
 *        streams.
 */
TEST(QuicStreamLimit, NothingOfAConnectionIsToldAfterItsClose) {
    namespace t = quic_endpoint_loop_after_close_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    t::ClosingServer              server;
    qb::io::async::quic::endpoint client;
    establish_loopback(server, client);
    auto stream = client.open_bidirectional_stream();
    client.send_stream_data(stream.id(), std::string_view{"hello"}, false);
    ASSERT_TRUE(
        pump_until([&] { return std::any_of(server.told.begin(), server.told.end(), [](auto const &one) { return one[0] == '-'; }); }, kHang))
        << "the server was told no close";
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(200)));
    std::string spelled;
    for (auto const &one : server.told)
        spelled += (spelled.empty() ? "" : ", ") + one;
    std::cout << "[  CLOSED  ] the server told: " << spelled << '\n';
    const auto close = std::find_if(server.told.begin(), server.told.end(), [](auto const &one) { return one[0] == '-'; });
    ASSERT_NE(close, server.told.end());
    EXPECT_EQ(std::next(close), server.told.end()) << "something of the connection was told after its close: " << spelled;
    client.close();
    server.close();
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_pacing_test {

/// Whether the library's pacer may keep back something `backend` has to send, after a drain of its packets: its next deadline
/// is then a pacing instant, a fraction of the round trip away. A loss timer, what is left once all went, is more than one
/// from the packet it follows: near too when the thread stopped since that packet left. So `false` says all went; `true` is
/// no attempt, made again.
inline bool
holds_back(qb::io::quic::backend &backend) {
    return backend.next_timeout() <= std::chrono::steady_clock::now() + std::chrono::microseconds(backend.current_stats().smoothed_rtt_us);
}

} // namespace quic_endpoint_loop_pacing_test

namespace quic_endpoint_loop_limit_test {

/// A client that ends its connection from its own `connected`: its close follows its last handshake flight at once. When the
/// library's pacer holds that flight back, as on a loaded host, the close would end the handshake before it: the client
/// then stays, `held`, unless it `leaves_held`.
class LeavingClient : public LimitEndpoint {
public:
    bool held        = false;
    bool leaves_held = false;

protected:
    using LimitEndpoint::dispatch;
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        LimitEndpoint::dispatch(ev);
        held = quic_endpoint_loop_pacing_test::holds_back(*backend());
        if (!held || leaves_held)
            close();
    }
};

/// A server that reads both credits inside its `connected`, keeps the closes it is told, and counts its drains: a
/// `connected` and a peer's close told in one drain were read in one batch.
class ReadingServer : public LimitEndpoint {
public:
    std::vector<std::pair<std::optional<std::uint64_t>, std::optional<std::uint64_t>>> at_connected;
    std::vector<qb::io::async::quic::event::connection_closed>                         closed;
    std::size_t                                                                        drains = 0, drain_of_connected = 0;
    std::optional<std::size_t>                                                         drain_of_peers_close;

protected:
    using LimitEndpoint::dispatch;
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        LimitEndpoint::dispatch(ev);
        drain_of_connected = drains;
        at_connected.emplace_back(bidirectional_streams_left(ev.connection_id), unidirectional_streams_left(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        closed.push_back(ev);
        if (ev.connection_id != 0 && !drain_of_peers_close)
            drain_of_peers_close = drains;
    }
    void
    dispatch(qb::io::async::quic::event::drained const &) override {
        ++drains;
    }
};

} // namespace quic_endpoint_loop_limit_test

/**
 * @test A peer that closes from its own `connected`: the server reads its credit inside ITS `connected` -- the peer's
 *       close read in the batch that ended the handshake -- and is told 0 / 0, as the readers document: 0 answers "spent"
 *       and "not up" alike (Huly QB-1284).
 * @brief The shape is the server's: its `connected` and the peer's close told in ONE drain. Two loopback datagrams
 *        written back to back are not always both readable at the server's read (macOS: 1 attempt in 1500 measured):
 *        an attempt whose close came in a later drain read a live connection at its `connected`, 1 and more -- held as
 *        such -- and the next attempt is made, up to 20; one attempt in the shape is required, and holds 0 / 0.
 */
TEST(QuicStreamLimit, AConnectionItsPeerClosedAtOnceReadsNoCreditAtItsConnected) {
    namespace t = quic_endpoint_loop_limit_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    const auto spelled = [](std::optional<std::uint64_t> const &value) {
        return value ? std::to_string(*value) : std::string("none");
    };
    int in_shape = 0, apart = 0, held = 0;
    for (int attempt = 0; attempt < 20 && in_shape == 0;) {
        t::ReadingServer server;
        t::LeavingClient client;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, client_tls, {"h3"}));
        ASSERT_TRUE(pump_until([&] { return client.held || server.drain_of_peers_close.has_value(); }, kHang))
            << "the server was told no close of its peer";
        if (client.held) { // no attempt: the client did not leave
            ASSERT_LT(++held, kHeldInARow) << "the library held the client's flight at every connected";
            client.close();
            server.close();
            continue;
        }
        ASSERT_EQ(server.at_connected.size(), 1u) << "the server was told no connected: " << t::spelled(server.told);
        const auto [bidirectional, unidirectional] = server.at_connected[0];
        const bool one_drain                       = *server.drain_of_peers_close == server.drain_of_connected;
        std::cout << "[  LIMIT   ] attempt " << attempt << ": the server's credit at its connected " << spelled(bidirectional) << " / "
                  << spelled(unidirectional) << ", the peer's close told " << (one_drain ? "in the same drain" : "in a later drain") << '\n';
        if (one_drain) {
            ++in_shape;
            EXPECT_EQ(bidirectional, std::optional<std::uint64_t>{0}) << "the peer's close was read with the handshake";
            EXPECT_EQ(unidirectional, std::optional<std::uint64_t>{0});
        } else {
            ++apart;
            EXPECT_GE(bidirectional.value_or(0), 1u) << "read before the peer's close was: a live connection";
            EXPECT_GE(unidirectional.value_or(0), 1u);
        }
        server.close();
        ++attempt;
    }
    std::cout << "[  LIMIT   ] attempts in the case's shape: " << in_shape << ", with the close in a later drain: " << apart
              << ", given up with the client's flight held: " << held << '\n';
    ASSERT_EQ(in_shape, 1) << "no attempt read the peer's close in the batch of its connected: the case's shape never held";
    qb::io::async::listener::current.clear();
}

/**
 * @test A client that closes from its own `connected` while the library's pacer holds its last handshake flight: its server,
 *       whose handshake that flight ends, is told the close alone -- no `connected` --, once, with APPLICATION_ERROR in
 *       the transport's space in place of the application's code (`event::connected`'s doc; RFC 9000 section 10.2.3).
 * @brief The hold is a share of the round trip the client measured, counted from its last packet. The loop stands still
 *        before each pass until the client measured one -- 50 ms a pass at first --, then runs at once; the client reads
 *        one datagram a pass, so it acknowledges the first of its server's flight before it reads the last, which
 *        completes its handshake within the hold. A host too slow for that gets a longer round trip, hence a longer
 *        hold, up to four attempts; one in the shape is required. What the cases around go by holds each time: a client that
 *        reads no hold in its `connected` has its server told of the connection.
 */
TEST(QuicStreamLimit, AServerIsToldTheCloseAloneOfAClientThatLeavesWhileItsLastFlightIsHeld) {
    namespace t = quic_endpoint_loop_limit_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    int alone = 0;
    for (auto still = std::chrono::milliseconds(50); still <= std::chrono::milliseconds(400) && alone == 0; still *= 2) {
        t::ReadingServer       server;
        t::LeavingClient       client;
        qb::io::quic::settings settings;
        settings.udp_rx_batch_size = 1;
        client.set_settings(settings);
        client.leaves_held = true;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, client_tls, {"h3"}));
        const auto assumed = client.smoothed_rtt(); // the library's, before the client measured any
        ASSERT_TRUE(assumed.has_value());
        for (int pass = 0; pass < 50 && client.smoothed_rtt() == assumed; ++pass) {
            std::this_thread::sleep_for(still);
            qb::io::async::run(EVRUN_NOWAIT);
        }
        const auto measured = client.smoothed_rtt();
        ASSERT_NE(measured, assumed) << "the client measured no round trip";
        ASSERT_TRUE(client.told.empty()) << "the datagram that gave the round trip completed the handshake: " << t::spelled(client.told);
        ASSERT_TRUE(pump_until([&] { return server.drain_of_peers_close.has_value(); }, kHang)) << "the server was told no close of its peer";
        EXPECT_EQ(t::spelled(client.told), "connected 0");
        std::cout << "[  LIMIT   ] a round trip of " << measured->count() / 1000000 << " ms: the server was told " << t::spelled(server.told)
                  << ", then the close, code " << server.closed[0].error_code << '\n';
        EXPECT_TRUE(client.held || !server.at_connected.empty()) << "the client read that all went, and its server was told no connected";
        if (server.at_connected.empty()) {
            ++alone;
            ASSERT_EQ(server.closed.size(), 1u);
            EXPECT_NE(server.closed[0].connection_id, 0u);
            EXPECT_EQ(server.closed[0].error_code, 0x0cu) << "APPLICATION_ERROR, in place of the application's code";
            EXPECT_EQ(server.closed[0].code_space, qb::io::quic::close_code_space::peer_transport);
        }
        server.close();
    }
    EXPECT_EQ(alone, 1) << "no attempt had its client's last flight held";
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_read_close_test {

/// What the handler of the close a client's read made does next.
enum class next { nothing, close, close_then_connect, connect, listen, set_backend };

inline char const *
spelled(next n) {
    switch (n) {
        case next::nothing:
            return "nothing";
        case next::close:
            return "close()";
        case next::close_then_connect:
            return "close() then connect()";
        case next::connect:
            return "connect()";
        case next::listen:
            return "listen()";
        case next::set_backend:
            return "set_backend()";
    }
    return "?";
}

/// A client whose read of its server's flight fails (it verifies a self-signed certificate) and whose handler of that
/// close -- the first close it is told -- does `act`: a start goes to `elsewhere`, where nothing answers.
class RefusingClient : public qb::io::async::quic::endpoint {
public:
    next                            act = next::nothing;
    std::string                     elsewhere;
    int                             closes  = 0;
    bool                            started = false;
    bool                            owed    = false; ///< the backend still had something to write in the handler
    qb::io::quic::disconnect_reason reason  = qb::io::quic::disconnect_reason::none;

protected:
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        if (closes++ > 0)
            return;
        reason = ev.reason;
        owed   = backend() && backend()->wants_write();
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        switch (act) {
            case next::nothing:
                break;
            case next::close:
                close();
                break;
            case next::close_then_connect:
                close();
                started = connect(qb::io::uri{elsewhere}, tls, {"h3"});
                break;
            case next::connect:
                started = connect(qb::io::uri{elsewhere}, tls, {"h3"});
                break;
            case next::listen:
                started = listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"});
                break;
            case next::set_backend:
                set_backend(qb::io::quic::make_native_backend());
                started = true;
                break;
        }
    }
};

} // namespace quic_endpoint_loop_read_close_test

/**
 * @test The close a client's read made -- its CONNECTION_CLOSE queued in the backend by that read -- reaches the server
 *       whatever the close's handler does next: nothing, close(), a connect() or a listen() on the closed endpoint, a
 *       set_backend()
 * @brief Huly QB-1284: a read tells its events before it writes its packets. A client whose read of its server's
 *        flight fails -- a certificate it refuses -- has its CONNECTION_CLOSE written by the backend in that read, and is
 *        told the close while that packet is still in the backend. A start from the handler -- the reconnect the book
 *        shows -- or a backend put in place destroyed that backend with the packet unwritten: the server learnt of the
 *        end by its handshake timeout. The read's packets are drained first, from the backend about to go. The server's
 *        connection must end within ten seconds of the client's close, and its handshake timeout is thirty.
 */
TEST(QuicEndpointLoop, TheCloseAClientsReadMadeReachesItsServerWhateverTheClosesHandlerDoesNext) {
    namespace t = quic_endpoint_loop_read_close_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    for (const auto act :
         {t::next::nothing, t::next::close, t::next::close_then_connect, t::next::connect, t::next::listen, t::next::set_backend}) {
        SCOPED_TRACE(t::spelled(act));
        qb::io::udp::socket elsewhere; // where a start from the handler goes: nothing answers there
        ASSERT_EQ(elsewhere.bind(qb::io::uri{"quic://127.0.0.1:0"}), 0);
        qb::io::quic::settings patient;
        patient.handshake_timeout = std::chrono::seconds(30);
        qb::io::async::quic::endpoint server{patient};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        t::RefusingClient client;
        client.act       = act;
        client.elsewhere = "quic://127.0.0.1:" + std::to_string(elsewhere.local_endpoint().port());
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = true; // the server's self-signed certificate is refused at the read of its flight
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, tls, {"h3"}));
        ASSERT_TRUE(pump_until([&] { return client.closes > 0; }, kHang)) << "the client was told no close";
        ASSERT_EQ(client.reason, qb::io::quic::disconnect_reason::handshake_failed) << "the case proves nothing: not the read's refusal";
        const bool ended = pump_until([&] { return server.backend()->current_stats().active_connections == 0; }, std::chrono::seconds(10));
        std::cout << "[READ CLOSE] " << t::spelled(act) << ": the backend still owed packets in the handler " << client.owed
                  << ", started again " << client.started << ", the server's connection ended " << ended << '\n';
        if (act == t::next::close_then_connect || act == t::next::connect || act == t::next::listen) {
            EXPECT_TRUE(client.started) << "the start from the handler did not start";
        }
        EXPECT_TRUE(ended) << "the client's CONNECTION_CLOSE, written by its read's backend, never reached the server";
        client.close();
        server.close();
    }
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_connected_test {

/// What an endpoint of either role is told, and whether its backend still owed packets when it was told `connected`;
/// from its first `connected` it closes the connection through the backend itself (`backend()`), never through the
/// endpoint, with `code`, when `leaves` is set and the library's pacer holds nothing back.
class Telling : public qb::io::async::quic::endpoint {
public:
    bool                            leaves = false;
    std::uint64_t                   code   = 0;
    bool                            owed   = false; ///< the backend wanted to write in the first `connected` handler
    bool                            held   = false; ///< the library's pacer kept a packet for a later pass there
    std::vector<std::string>        told;
    qb::io::quic::disconnect_reason reason      = qb::io::quic::disconnect_reason::none;
    std::uint64_t                   closed_with = ~std::uint64_t{0};

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told.push_back("+" + std::to_string(ev.connection_id));
        if (told.size() > 1)
            return;
        owed = backend() && backend()->wants_write();
        held = quic_endpoint_loop_pacing_test::holds_back(*backend());
        if (!leaves || held)
            return;
        if (ev.connection_id == 0)
            backend()->close(code, "bye");
        else
            backend()->close_connection(ev.connection_id, code, "bye");
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told.push_back("-" + std::to_string(ev.connection_id));
        if (reason == qb::io::quic::disconnect_reason::none) {
            reason      = ev.reason;
            closed_with = ev.error_code;
        }
    }
};

inline std::string
spelled(std::vector<std::string> const &told) {
    std::string all;
    for (auto const &one : told)
        all += (all.empty() ? "" : ", ") + one;
    return all;
}

} // namespace quic_endpoint_loop_connected_test

/**
 * @test The `connected` a read completes is told after that read's packet drain, in both roles: what the library gives
 *       of the read's packets is written before the handler runs -- the handshake's last flight, unless its pacer holds it
 * @brief Huly QB-1284: a read tells its events before it writes its packets. The read that completes a handshake told
 *        `connected` with nothing of it drained -- the client's Finished, the server's HANDSHAKE_DONE in the backend
 *        --, and a close made there through the backend itself (`backend()->close()`) ended the connection before the
 *        library wrote them: the client's server, its handshake never complete, was told a transport close, its
 *        application's code replaced by APPLICATION_ERROR, never `connected`. 3.3.0 drained the read's packets first.
 *        The drain writes what the library gives: its pacer may hold the flight for a later pass on a path of several
 *        milliseconds (3.3.0 too), where no drain makes it leave sooner. A loaded host makes such a path of this loopback:
 *        a connection whose flight is held when `connected` is told is given up, and another one made.
 *        Row "client": the client closes through its backend from its `connected` (code 7); its server must be told
 *        `connected`, then the close, with that code. Row "server": the server does from its own (code 9). In both,
 *        the backend wants to write nothing when `connected` is told: the drain ran.
 */
TEST(QuicEndpointLoop, TheConnectedAReadCompletesIsToldAfterThatReadsPacketDrain) {
    namespace t = quic_endpoint_loop_connected_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    int given_up = 0; // in the row: the leaver's flight was held
    for (int row = 0; row < 2;) {
        const bool the_client_leaves = row == 0;
        SCOPED_TRACE(the_client_leaves ? "client" : "server");
        t::Telling server;
        t::Telling client;
        auto      &leaver = the_client_leaves ? client : server;
        leaver.leaves     = true;
        leaver.code       = the_client_leaves ? 7 : 9;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, tls, {"h3"}));
        auto &peer = the_client_leaves ? server : client; // told the close the other made
        ASSERT_TRUE(pump_until([&] { return leaver.held || peer.reason != qb::io::quic::disconnect_reason::none; }, kHang))
            << "the peer was told no close: " << t::spelled(peer.told);
        const auto the_drain_ran = [&] {
            EXPECT_FALSE(client.owed) << "the client's backend still wanted to write when it was told connected: no drain ran";
            EXPECT_FALSE(server.owed) << "the server's backend still wanted to write when it was told connected: no drain ran";
        };
        if (leaver.held) {
            the_drain_ran();
            ASSERT_LT(++given_up, kHeldInARow) << "the library held the flight at every connected";
            client.close();
            server.close();
            continue;
        }
        std::cout << "[CONNECTED ] " << (the_client_leaves ? "client" : "server") << " closes from its connected: owed there "
                  << (the_client_leaves ? client : server).owed << "; its peer was told " << t::spelled(peer.told) << ", reason "
                  << static_cast<int>(peer.reason) << ", code " << peer.closed_with << "; given up before it " << given_up << '\n';
        the_drain_ran();
        ASSERT_FALSE(peer.told.empty());
        EXPECT_EQ(peer.told.front()[0], '+')
            << "the peer was told the close of a connection it was not told connected: the flight the library gave stayed unwritten";
        EXPECT_EQ(peer.reason, qb::io::quic::disconnect_reason::application_close);
        EXPECT_EQ(peer.closed_with, the_client_leaves ? 7u : 9u) << "the application's code did not reach the peer";
        client.close();
        server.close();
        ++row;
        given_up = 0;
    }
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_redial_test {

/// What the system refuses at once since the endpoint's socket no longer asks for broadcast (EACCES, WSAEACCES).
constexpr char const *refused_at_once = "quic://255.255.255.255:4433";

/// A client that starts again, from the handler of each close it is told once `armed`, to `uri` -- up to `cap` closes;
/// it counts the closes each pass of the loop told it (`pass` names the pass) and how deep its `connect()` nests.
class Redialer : public qb::io::async::quic::endpoint {
public:
    std::string        uri     = refused_at_once;
    int                cap     = 3;
    bool               armed   = true;
    int                closes  = 0;
    int                depth   = 0;
    int                deepest = 0;
    int const         *pass    = nullptr;
    std::map<int, int> per_pass;

    bool
    dial(std::string const &to) {
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        ++depth;
        deepest       = std::max(deepest, depth);
        const bool ok = connect(qb::io::uri{to}, tls, {"h3"});
        --depth;
        return ok;
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        ++closes;
        if (pass)
            ++per_pass[*pass];
        if (armed && closes < cap)
            static_cast<void>(dial(uri));
    }
};

/// The most closes one pass of the loop told.
inline int
most_in_a_pass(Redialer const &client) {
    int most = 0;
    for (auto const &[pass, closes] : client.per_pass)
        most = std::max(most, closes);
    return most;
}

} // namespace quic_endpoint_loop_redial_test

/**
 * @test A client that starts again from each close, to an address the system refuses at once, is told one close a pass
 *       of the loop: its first `connect()` returns, having told its own close only
 * @brief Huly QB-1284: the close of a start made from a close's handler, whose transport failed at its first datagram,
 *        was told by the telling under way -- in 3.3.0 by recursion, the redials nested until the stack overflowed;
 *        since, by iteration, and the first `connect()` never returned. It is told at a later pass: one redial a
 *        pass. The first close, of a `connect()` the program made, is still told inside it.
 */
TEST(QuicEndpointLoop, AClientThatStartsAgainFromEachCloseOfAStartRefusedAtOnceIsToldOneCloseAPass) {
    namespace t = quic_endpoint_loop_redial_test;
    qb::io::async::init();
    t::Redialer client;
    client.cap  = 3;
    int pass    = 0;
    client.pass = &pass;
    ASSERT_TRUE(client.dial(t::refused_at_once)) << "no socket was opened and bound";
    EXPECT_EQ(client.closes, 1) << "the first connect() told the closes of the redials its handlers made";
    EXPECT_LE(client.deepest, 2) << "the redials nested: each under the close the one before told";
    while (client.closes < client.cap && pass < 2000) {
        ++pass;
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        if (client.per_pass[pass] == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    std::cout << "[ REDIAL   ] " << client.closes << " closes, at most " << t::most_in_a_pass(client) << " in one pass of the loop, over "
              << pass << " passes; deepest connect() " << client.deepest << '\n';
    EXPECT_EQ(client.closes, client.cap) << "the redials' closes were not all told";
    EXPECT_LE(t::most_in_a_pass(client), 1) << "one pass of the loop told the closes of several redials";
    client.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test Another watcher of the loop is served between two redials of such a client, and can stop it: a timer fires
 *       after a few attempts, not after the client's last
 * @brief Huly QB-1284: told inside one call, the redials kept every other watcher of the loop waiting -- a timer, a
 *        socket, the program's own stop -- until the last; with no cap, for ever. A timer armed before the first
 *        `connect()` fires between two attempts, and the program that stops there sees no attempt more.
 */
TEST(QuicEndpointLoop, ATimerIsServedBetweenTwoRedialsAndStopsThem) {
    namespace t = quic_endpoint_loop_redial_test;
    qb::io::async::init();
    t::Redialer client;
    client.cap        = 200;
    bool fired        = false;
    int  closes_at_it = -1;
    qb::io::async::callback(
        [&] {
            fired        = true;
            closes_at_it = client.closes;
        },
        std::chrono::milliseconds(1));
    ASSERT_TRUE(client.dial(t::refused_at_once)) << "no socket was opened and bound";
    for (int pass = 0; !fired && pass < 100000; ++pass)
        qb::io::async::run(EVRUN_ONCE);
    ASSERT_TRUE(fired) << "the timer never fired";
    const int closes_stopped = client.closes;
    std::cout << "[ REDIAL   ] the timer fired at close " << closes_at_it << " of at most " << client.cap << "; the loop stopped at "
              << closes_stopped << '\n';
    EXPECT_LT(closes_at_it, client.cap) << "the timer waited for every redial";
    EXPECT_LE(closes_stopped, closes_at_it + 1) << "the redials went on once the program stopped its loop";
    client.armed = false;
    client.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test The redial from the close a read told -- its peer's close -- is told at a later pass too
 * @brief Huly QB-1284: the close a read tells is a close being told: the close of a start its handler makes, refused at
 *        once, waited for no later pass and was told by that read's own drain, with the next redial's after it.
 */
TEST(QuicEndpointLoop, TheRedialFromTheCloseAReadToldIsToldAtALaterPass) {
    namespace t = quic_endpoint_loop_redial_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    qb::io::async::quic::endpoint server;
    t::Redialer                   client;
    client.armed = false;
    client.cap   = 3;
    int pass     = 0;
    client.pass  = &pass;
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    ASSERT_TRUE(client.dial("quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())));
    ASSERT_TRUE(pump_until([&] { return client.current_state() == qb::io::async::quic::endpoint::state::connected; }, kHang))
        << "the client never connected";
    client.armed = true;
    server.close(); // its CONNECTION_CLOSE: the client's read tells the close, whose handler redials
    while (client.closes < client.cap && pass < 20000) {
        ++pass;
        qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
        if (client.per_pass[pass] == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    std::cout << "[ REDIAL   ] from a read's close: " << client.closes << " closes, at most " << t::most_in_a_pass(client)
              << " in one pass, over " << pass << " passes\n";
    EXPECT_EQ(client.closes, client.cap) << "the closes were not all told";
    EXPECT_LE(t::most_in_a_pass(client), 1) << "the read that told the peer's close told its redials' closes too";
    client.armed = false;
    client.close();
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_limit_test {

/// A client that, from its own `connected`, opens a stream, writes a byte on it and ends its connection: its data and its
/// close follow its last handshake flight at once. When the library's pacer holds that flight back, as on a loaded host, the
/// close would end the handshake before it: the client then stays, `held`.
class WritingLeavingClient : public LimitEndpoint {
public:
    bool held = false;

protected:
    using LimitEndpoint::dispatch;
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        LimitEndpoint::dispatch(ev);
        held = quic_endpoint_loop_pacing_test::holds_back(*backend());
        if (held)
            return;
        const auto stream = open_bidirectional_stream();
        send_stream_data(stream.id(), std::string_view{"x"}, true);
        close();
    }
};

/// A server that opens a stream on the connection each handler names -- `connected`, `stream_data`, `connection_closed`
/// -- and writes what the open answered.
class OpeningServer : public LimitEndpoint {
public:
    std::vector<std::string> opened;

protected:
    using LimitEndpoint::dispatch;
    void
    open_from(char const *handler, std::uint64_t connection_id) {
        try {
            const auto stream = open_bidirectional_stream(connection_id);
            send_stream_data(connection_id, stream.id(), std::string_view{"y"}, false);
            opened.push_back(std::string(handler) + " taken");
        } catch (std::exception const &e) {
            opened.push_back(std::string(handler) + " threw: " + e.what());
        }
    }
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        LimitEndpoint::dispatch(ev);
        open_from("connected", ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        open_from("stream_data", ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        if (ev.connection_id != 0)
            open_from("connection_closed", ev.connection_id);
    }
};

class OpeningFacadeServer;

/// A stream session of the facade below: nothing of its own.
class OpenedSession : public qb::io::use<OpenedSession>::quic::client<OpeningFacadeServer> {
public:
    using Base = qb::io::use<OpenedSession>::quic::client<OpeningFacadeServer>;
    OpenedSession(OpeningFacadeServer &server, std::uint64_t stream_id)
        : Base(server, stream_id) {}
};

/// A server facade that opens a stream session from a peer's `connected` and from its `connection_closed`, and writes
/// what each open answered.
class OpeningFacadeServer : public qb::io::async::quic::server<OpeningFacadeServer, OpenedSession> {
public:
    std::vector<std::string> opened;
    bool                     closed = false;

    void
    on(OpenedSession &) {}
    void
    open_from(char const *handler, std::uint64_t connection_id) {
        try {
            opened.push_back(std::string(handler) + (open_bidirectional_stream_session(connection_id) ? " taken" : " refused"));
        } catch (std::exception const &e) {
            opened.push_back(std::string(handler) + " threw: " + e.what());
        }
    }
    void
    on(qb::io::async::quic::event::connected const &ev) {
        open_from("connected", ev.connection_id);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        if (ev.connection_id == 0)
            return;
        open_from("connection_closed", ev.connection_id);
        closed = true;
    }
};

} // namespace quic_endpoint_loop_limit_test

/**
 * @test A connection whose close came in the batch that ends its handshake -- its close listed before its `connected` is
 *       told -- takes an open from its `connected` and `stream_data` handlers: the listener holds it, and its ngtcp2
 *       connection, until the drain after that close; the open is inert, and nothing it touches is freed (run under
 *       ASan + UBSan too). From its own `connection_closed`, its close told, an open throws "unknown connection" -- and
 *       a server facade that opens a session there keeps none after the close (it kept one nothing cleared) (Huly
 *       QB-1284).
 */
TEST(QuicStreamLimit, AConnectionItsPeerClosedAtOnceTakesAnOpenUntilItsCloseIsTold) {
    namespace t = quic_endpoint_loop_limit_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    // A server and its client, until the server was told the close and has nothing left to do for that connection: no word of it can
    // follow. False: the client's flight was held back, and it did not leave.
    const auto told_the_close = [&](auto &server, t::WritingLeavingClient &client, auto const &closed) {
        EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        EXPECT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, client_tls, {"h3"}));
        EXPECT_TRUE(pump_until([&] { return client.held || closed(); }, kHang))
            << "the server was told no close: " << t::spelled(server.opened);
        if (client.held) {
            client.close();
            return false;
        }
        EXPECT_TRUE(pump_until([&] { return server.backend()->next_timeout() == std::chrono::steady_clock::time_point::max(); }, kHang))
            << "the server still holds the connection whose close it told";
        return true;
    };
    for (int given_up = 0;; ++given_up) {
        ASSERT_LT(given_up, kHeldInARow) << "the library held the client's flight at every connected";
        t::OpeningServer        server;
        t::WritingLeavingClient client;
        if (!told_the_close(server, client, [&] {
                return std::any_of(server.opened.begin(), server.opened.end(),
                                   [](auto const &o) { return o.rfind("connection_closed", 0) == 0; });
            }))
            continue;
        std::cout << "[  LIMIT   ] the opens of a connection closed at once: " << t::spelled(server.opened) << "; given up before it "
                  << given_up << '\n';
        for (auto const &one : server.opened) {
            if (one.rfind("connection_closed", 0) == 0)
                EXPECT_EQ(one, "connection_closed threw: Cannot open a QUIC stream on an unknown connection") << "its close told: " << one;
            else
                EXPECT_NE(one.find(" taken"), std::string::npos) << "its close not told yet: " << one;
        }
        EXPECT_NE(std::find(server.opened.begin(), server.opened.end(), "connected taken"), server.opened.end()) << t::spelled(server.opened);
        server.close();
        break;
    }
    qb::io::async::listener::current.clear();

    // The same through a server facade: a session opened at `connected` is cleared by the close that follows, and one
    // opened at `connection_closed` is never made -- the open throws --, so the facade holds no session after the close.
    for (int given_up = 0;; ++given_up) {
        ASSERT_LT(given_up, kHeldInARow) << "the library held the client's flight at every connected";
        t::OpeningFacadeServer  facade;
        t::WritingLeavingClient leaving;
        if (!told_the_close(facade, leaving, [&] { return facade.closed; }))
            continue;
        std::cout << "[  LIMIT   ] a facade's opens of a connection closed at once: " << t::spelled(facade.opened) << "; sessions after "
                  << facade.session_count() << "; given up before it " << given_up << '\n';
        EXPECT_NE(std::find(facade.opened.begin(), facade.opened.end(), "connected taken"), facade.opened.end()) << t::spelled(facade.opened);
        EXPECT_NE(std::find(facade.opened.begin(), facade.opened.end(),
                            "connection_closed threw: Cannot open a QUIC stream on an unknown connection"),
                  facade.opened.end())
            << t::spelled(facade.opened);
        EXPECT_EQ(facade.session_count(), 0u) << "a session is left in the facade after its connection's close";
        facade.close();
        break;
    }
    qb::io::async::listener::current.clear();
}

// =============================================================================
// EVERY `connected` HAS ITS CLOSE BEFORE ITS ID IS GIVEN AGAIN (Huly QB-1284)
// =============================================================================

namespace quic_endpoint_loop_generation_test {

/// A server that writes what it is told in one line: "+N" a connection N, "-N" its close (N 0: the endpoint's own).
class GenerationServer : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::vector<std::string> told;

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        told.push_back("+" + std::to_string(ev.connection_id));
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        told.push_back("-" + std::to_string(ev.connection_id));
    }
};

std::string
spelled(std::vector<std::string> const &told) {
    std::string out;
    for (auto const &one : told)
        out += (out.empty() ? "" : " ") + one;
    return out;
}

/// The first place `told` gives an id `connected` while its earlier `connected` has no close yet; empty when none.
std::string
an_id_given_twice(std::vector<std::string> const &told) {
    std::map<std::string, bool> open;
    for (auto const &one : told) {
        const auto id = one.substr(1);
        if (one[0] == '+') {
            if (open[id])
                return "connection " + id + " told connected again before its close";
            open[id] = true;
        } else
            open[id] = false;
    }
    return {};
}

/// How many of `told`'s connections were told connected and have no close.
std::size_t
left_open(std::vector<std::string> const &told) {
    std::map<std::string, bool> open;
    for (auto const &one : told)
        open[one.substr(1)] = one[0] == '+';
    return static_cast<std::size_t>(std::count_if(open.begin(), open.end(), [](auto const &entry) { return entry.second; }));
}

} // namespace quic_endpoint_loop_generation_test

/**
 * @test A server's connections, through every end of its transport a program can reach and a restart: each one told
 *       `connected` is told its close exactly once before an id of the next generation -- whose ids start at 1 again --
 *       is told `connected`. `close()` tells the endpoint's own close first, its connections' behind it. A `listen()` on
 *       a listening endpoint starts nothing and ends nothing.
 */
TEST(QuicEndpointGeneration, EveryConnectedIsToldItsCloseBeforeItsIdIsGivenAgainThroughARestart) {
    namespace g = quic_endpoint_loop_generation_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    g::GenerationServer      server;
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    const auto two_peers   = [&](std::vector<std::unique_ptr<g::GenerationServer>> &clients) {
        const auto to = qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())};
        for (int i = 0; i < 2; ++i) {
            clients.push_back(std::make_unique<g::GenerationServer>());
            ASSERT_TRUE(clients.back()->connect(to, client_tls, {"h3"}));
        }
        ASSERT_TRUE(pump_until([&] { return g::left_open(server.told) == 2; }, kHang))
            << "two peers did not connect: " << g::spelled(server.told);
    };
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    std::vector<std::unique_ptr<g::GenerationServer>> first;
    two_peers(first);
    const auto before_listen = server.told;
    const bool again = server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"});
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100)));
    std::cout << "[  GENER   ] a listen() on a listening endpoint answered " << (again ? "true" : "false") << "; told "
              << g::spelled(server.told) << '\n';
    EXPECT_EQ(server.told, before_listen) << "a listen() on a listening endpoint ended or started something";

    const auto closed_at = server.told.size();
    server.close();
    ASSERT_TRUE(pump_until([&] { return g::left_open(server.told) == 0; }, kHang)) << g::spelled(server.told);
    ASSERT_GT(server.told.size(), closed_at);
    EXPECT_EQ(server.told[closed_at], "-0") << "close() tells the endpoint's own close first: " << g::spelled(server.told);

    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    std::vector<std::unique_ptr<g::GenerationServer>> second;
    two_peers(second);
    std::cout << "[  GENER   ] through close() and a restart: " << g::spelled(server.told) << '\n';
    EXPECT_EQ(g::an_id_given_twice(server.told), "") << g::spelled(server.told);
    EXPECT_NE(std::find(server.told.begin() + static_cast<std::ptrdiff_t>(closed_at), server.told.end(), "+1"), server.told.end())
        << "the next generation's ids start again at 1 -- the case proves nothing of a reused id otherwise";
    server.close();
    ASSERT_TRUE(pump_until([&] { return g::left_open(server.told) == 0; }, kHang)) << g::spelled(server.told);
    EXPECT_EQ(g::an_id_given_twice(server.told), "") << g::spelled(server.told);
    for (auto &c : first)
        c->close();
    for (auto &c : second)
        c->close();
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_generation_test {

/// A replacement hook may run user code, including another start of the endpoint.
class StartInHook : public GenerationServer {
public:
    using GenerationServer::GenerationServer;
    bool as_client = false;
    bool crossed   = false; ///< the hook starts the endpoint in the other role
    bool called    = false;
    bool accepted  = false;
    bool threw     = false;

    bool
    start(bool in_the_hook = false) {
        if (as_client != (in_the_hook && crossed))
            return connect(qb::io::uri{"quic://127.0.0.1:4433"});
        return listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"});
    }

protected:
    using GenerationServer::dispatch;
    void
    dispatch(qb::io::async::quic::backend_replaced const &) noexcept override {
        if (std::exchange(called, true))
            return;
        try {
            accepted = start(true);
        } catch (...) {
            threw = true;
        }
    }
};

/// A replacement hook that closes its endpoint, once.
class CloseInHook : public GenerationServer {
public:
    using GenerationServer::GenerationServer;
    bool called = false;

protected:
    using GenerationServer::dispatch;
    void
    dispatch(qb::io::async::quic::backend_replaced const &) noexcept override {
        if (!std::exchange(called, true))
            close();
    }
};

} // namespace quic_endpoint_loop_generation_test

/**
 * @test During a restart a hook cannot start a second generation on the same backend, in the same role or in the other.
 * @brief Each outer start reaches the backend once. Only those two starts own a close. A `listen()` under a `connect()`
 *        that starts again is refused as a second `connect()` is, and the reverse (Huly QB-1400).
 */
TEST(QuicEndpointGeneration, AStartFromTheReplacementHookIsRefusedDuringARestart) {
    qb::io::async::init();
    for (int shape = 0; shape < 4; ++shape) {
        const bool client = shape % 2 != 0, crossed = shape >= 2;
        SCOPED_TRACE(std::string(client ? "connect" : "listen") + ", its hook starts in " + (crossed ? "the other role" : "the same role"));
        auto                                            backend = std::make_unique<qb::io::test::FakeQuicBackend>();
        auto                                           *raw     = backend.get();
        quic_endpoint_loop_generation_test::StartInHook ep{std::move(backend)};
        ep.as_client = client;
        ep.crossed   = crossed;
        ASSERT_TRUE(ep.start());
        ep.close();
        ASSERT_FALSE(ep.called);
        ASSERT_TRUE(ep.start());
        ASSERT_TRUE(ep.called);
        EXPECT_FALSE(ep.threw);
        EXPECT_FALSE(ep.accepted);
        EXPECT_EQ(raw->start_client_calls, client ? 2 : 0);
        EXPECT_EQ(raw->start_server_calls, client ? 0 : 2);
        ep.close();
        EXPECT_EQ(raw->close_calls, 2);
    }
    qb::io::async::listener::current.clear();
}

/**
 * @test A close() from the hook of a restart closes no backend, and the restart goes on
 * @brief The generation that closed is over before the hook is told of the replacement: the backend in place was closed
 *        with it, and no start has returned on it since. Each start that returned owns one close (Huly QB-1400).
 */
TEST(QuicEndpointGeneration, ACloseFromTheReplacementHookClosesNoBackendTwice) {
    qb::io::async::init();
    for (bool client : {false, true}) {
        SCOPED_TRACE(client ? "connect" : "listen");
        auto                                            backend = std::make_unique<qb::io::test::FakeQuicBackend>();
        auto                                           *raw     = backend.get();
        quic_endpoint_loop_generation_test::CloseInHook ep{std::move(backend)};
        const auto                                      start = [&] {
            return client ? ep.connect(qb::io::uri{"quic://127.0.0.1:4433"})
                          : ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"});
        };
        ASSERT_TRUE(start());
        ep.close();
        ASSERT_EQ(raw->close_calls, 1);
        ASSERT_FALSE(ep.called);
        EXPECT_TRUE(start());
        ASSERT_TRUE(ep.called);
        EXPECT_EQ(raw->close_calls, 1) << "the hook's close() closed the backend of a generation already closed";
        EXPECT_EQ(client ? raw->start_client_calls : raw->start_server_calls, 2);
        EXPECT_TRUE(ep.is_open());
        ep.close();
        EXPECT_EQ(raw->close_calls, 2);
    }
    qb::io::async::listener::current.clear();
}

/**
 * @test A native listener whose replacement hook tried to start it still accepts and closes a real peer.
 */
TEST(QuicEndpointGeneration, ARefusedStartInTheHookLeavesAWorkingListener) {
    namespace g = quic_endpoint_loop_generation_test;
    ASSERT_TRUE(require_ssl_files());
    qb::io::async::init();
    g::StartInHook server;
    ASSERT_TRUE(server.start());
    server.close();
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(server.called);
    EXPECT_FALSE(server.threw);
    EXPECT_FALSE(server.accepted);
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    g::GenerationServer client;
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}, tls, {"h3"}));
    ASSERT_TRUE(pump_until([&] { return g::left_open(server.told) == 1 && g::left_open(client.told) == 1; }, std::chrono::seconds(5)));
    server.close();
    EXPECT_TRUE(pump_until([&] { return g::left_open(server.told) == 0; }, std::chrono::seconds(5)));
    EXPECT_EQ(std::count(server.told.begin(), server.told.end(), "+1"), 1);
    EXPECT_EQ(std::count(server.told.begin(), server.told.end(), "-1"), 1);
    client.close();
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_generation_test {

/// A GenerationServer that writes "replaced" where it is told its backend was replaced.
class ReplacedServer : public GenerationServer {
protected:
    using GenerationServer::dispatch;
    void
    dispatch(qb::io::async::quic::backend_replaced const &) noexcept override {
        told.push_back("replaced");
    }
};

} // namespace quic_endpoint_loop_generation_test

/**
 * @test A backend replaced on a live server ends its connections with no close told -- `backend_replaced` is their end,
 *       told once --; the endpoint still answers that it listens on its bound socket, `listen()` answers false and
 *       `close()` tells nothing; a `close()` then a `listen()` start it again, and the next generation's ids start at 1.
 *       The contract `set_backend()` and `event::connection_closed` document, pinned: a change of it is a decision.
 */
TEST(QuicEndpointGeneration, ABackendReplacedOnALiveServerTellsNoCloseItsHookIsTheirEnd) {
    namespace g = quic_endpoint_loop_generation_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    g::ReplacedServer        server;
    qb::io::quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;
    std::vector<std::unique_ptr<g::GenerationServer>> clients;
    const auto                                        two_peers = [&] {
        const auto to = qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())};
        for (int i = 0; i < 2; ++i) {
            clients.push_back(std::make_unique<g::GenerationServer>());
            ASSERT_TRUE(clients.back()->connect(to, client_tls, {"h3"}));
        }
        const auto connected = [&] {
            return std::count_if(server.told.begin(), server.told.end(), [](auto const &t) { return t[0] == '+'; });
        };
        const auto before = connected();
        ASSERT_TRUE(pump_until([&] { return connected() == before + 2; }, kHang)) << "two peers did not connect: " << g::spelled(server.told);
    };
    const auto listen = [&] {
        return server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"});
    };
    ASSERT_TRUE(listen());
    two_peers();
    const auto state_before = server.current_state();
    const auto port_before  = server.local_endpoint().port();
    server.set_backend(qb::io::quic::make_native_backend());
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100)));
    const auto in_any_order = [](std::vector<std::string> told, std::size_t from, std::size_t to) {
        std::sort(told.begin() + static_cast<std::ptrdiff_t>(from),
                  told.begin() + static_cast<std::ptrdiff_t>(to)); // which connects first is the loop's
        return told;
    };
    EXPECT_EQ(in_any_order(server.told, 0, 2), (std::vector<std::string>{"+1", "+2", "replaced"})) << "no close, the hook once";
    EXPECT_EQ(server.current_state(), state_before) << "the endpoint no longer answers as it did";
    EXPECT_EQ(server.local_endpoint().port(), port_before) << "its socket was let go";
    EXPECT_FALSE(listen()) << "a listen() on it, still live";
    server.close();
    static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(100)));
    EXPECT_EQ(in_any_order(server.told, 0, 2), (std::vector<std::string>{"+1", "+2", "replaced"})) << "close() told something";
    ASSERT_TRUE(listen()) << "a close() then a listen() start it again";
    two_peers();
    std::cout << "[  GENER   ] a backend replaced on a live server: " << g::spelled(server.told) << '\n';
    EXPECT_EQ(in_any_order(in_any_order(server.told, 0, 2), 4, 6), (std::vector<std::string>{"+1", "+2", "replaced", "replaced", "+1", "+2"}))
        << "the restart's own replacement told, then the next generation from 1";
    server.close();
    for (auto &c : clients)
        c->close();
    qb::io::async::listener::current.clear();
}

// =============================================================================
// HULY QB-1284: THE EVENT LOOP'S KILL OF A NATIVE ENDPOINT'S WATCHER
// =============================================================================

namespace quic_endpoint_loop_kill_test {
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
} // namespace quic_endpoint_loop_kill_test
template struct qb::io::test::private_member_door<quic_endpoint_loop_kill_test::endpoint_io_event, &qb::io::async::quic::endpoint::_io_event>;

namespace quic_endpoint_loop_kill_test {

/// What a close told, in order.
struct close_told {
    std::uint64_t                   id;
    qb::io::quic::disconnect_reason reason;
    std::uint64_t                   code;
    std::string                     phrase;
};

/// A native server that writes down every connection and close it is told.
class RecordingServer : public qb::io::async::quic::server<RecordingServer, qb::io::test::DummyQuicStreamSession> {
public:
    std::vector<std::uint64_t> connected;
    std::vector<close_told>    closes;
    void
    on(qb::io::async::quic::event::connected const &ev) {
        connected.push_back(ev.connection_id);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        closes.push_back({ev.connection_id, ev.reason, ev.error_code, ev.reason_phrase});
    }
};

/// A native client that writes down every close it is told.
class RecordingClient : public qb::io::async::quic::connector<RecordingClient> {
public:
    std::vector<close_told> closes;
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        closes.push_back({ev.connection_id, ev.reason, ev.error_code, ev.reason_phrase});
    }
};

inline bool
connect_to(RecordingClient &client, std::uint16_t port) {
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    return client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(port)}, tls, {"h3"});
}

/// The error a kill of a socket still valid is told: what asking it answers.
inline std::uint64_t
kill_of_a_valid_socket() {
#ifdef _WIN32
    return WSAENOBUFS;
#else
    return ENOMEM;
#endif
}

constexpr char const *refused_by_its_loop = "the QUIC endpoint's UDP socket was refused by its event loop";

} // namespace quic_endpoint_loop_kill_test

/**
 * @test A native server whose watcher the loop killed tells each live peer's close, then its own, and listens again
 * @brief Huly QB-1284: 3.3.0 read the loop's kill as readiness, its watcher never started again: the server heard nothing
 *        more and told nothing -- every connection silent until its idle timeout. Two live clients connected, the kill
 *        planted on the server's own watcher as `fd_kill()` makes it: each client's connection is told closed, then the
 *        server's own, each once, `transport_error`, ENOMEM. Its backend still holds the two connections until the next
 *        start, which replaces the backend the endpoint made itself; a third client then connects to the new listener. The
 *        peers' closes come in the order of their ids, whichever handshake completed first.
 */
TEST(QuicEndpointKill, ANativeServerKilledTellsEachLivePeersCloseThenItsOwnAndListensAgain) {
    namespace t = quic_endpoint_loop_kill_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    {
        t::RecordingServer server;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        t::RecordingClient first, second;
        ASSERT_TRUE(t::connect_to(first, server.local_endpoint().port()));
        ASSERT_TRUE(t::connect_to(second, server.local_endpoint().port()));
        ASSERT_TRUE(pump_until([&] { return server.connected.size() == 2; }, kHang)) << "two clients did not connect";
        auto *const held = server.backend();
        ASSERT_EQ(held->current_stats().active_connections, 2u);
        const auto  held_at = reinterpret_cast<std::uintptr_t>(held);
        auto *const watcher = t::door::watcher(server);
        ASSERT_NE(watcher, nullptr);
        qb::io::test::plant_the_loops_kill(*watcher);
        ASSERT_TRUE(pump_until([&] { return server.closes.size() >= 3; }, kHang)) << "the killed server told nothing";
        auto peers = server.connected; // the peers' closes come in the order of their ids, whichever connected first
        std::sort(peers.begin(), peers.end());
        const std::vector<std::uint64_t> order{peers[0], peers[1], 0};
        std::cout << "[  ORDER   ] connected " << server.connected[0] << " then " << server.connected[1] << "; closes told "
                  << server.closes[0].id << ", " << server.closes[1].id << ", " << server.closes[2].id << '\n';
        for (std::size_t i = 0; i < 3; ++i) {
            SCOPED_TRACE(i);
            EXPECT_EQ(server.closes[i].id, order[i]);
            EXPECT_EQ(server.closes[i].reason, qb::io::quic::disconnect_reason::transport_error);
            EXPECT_EQ(server.closes[i].code, t::kill_of_a_valid_socket());
            EXPECT_EQ(server.closes[i].phrase, t::refused_by_its_loop);
        }
        EXPECT_FALSE(server.is_open());
        EXPECT_EQ(server.backend(), held) << "the kill replaced the backend";
        EXPECT_EQ(held->current_stats().active_connections, 2u) << "the backend's connections are its own until the next start";
        static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(200))); // what a missed kill would let come after
        EXPECT_EQ(server.closes.size(), 3u) << "a close told twice";

        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        EXPECT_NE(reinterpret_cast<std::uintptr_t>(server.backend()), held_at) << "the start kept the killed transport's backend";
        t::RecordingClient third;
        ASSERT_TRUE(t::connect_to(third, server.local_endpoint().port()));
        EXPECT_TRUE(pump_until([&] { return server.connected.size() == 3; }, kHang)) << "the new listener accepted nothing";
        EXPECT_EQ(server.closes.size(), 3u);
        third.close();
        first.close();
        second.close();
        server.close();
    }
    qb::io::async::listener::current.clear();
}

/**
 * @test A native client whose watcher the loop killed is told its close once
 */
TEST(QuicEndpointKill, ANativeClientKilledIsToldItsCloseOnce) {
    namespace t = quic_endpoint_loop_kill_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs";
    qb::io::async::init();
    {
        t::RecordingServer server;
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        t::RecordingClient client;
        ASSERT_TRUE(t::connect_to(client, server.local_endpoint().port()));
        ASSERT_TRUE(pump_until([&] { return client.current_state() == State::connected && server.connected.size() == 1; }, kHang));
        auto *const watcher = t::door::watcher(client);
        ASSERT_NE(watcher, nullptr);
        qb::io::test::plant_the_loops_kill(*watcher);
        ASSERT_TRUE(pump_until([&] { return !client.closes.empty(); }, kHang)) << "the killed client told nothing";
        static_cast<void>(pump_until([] { return false; }, std::chrono::milliseconds(200))); // what a missed kill would let come after
        ASSERT_EQ(client.closes.size(), 1u);
        EXPECT_EQ(client.closes[0].id, 0u);
        EXPECT_EQ(client.closes[0].reason, qb::io::quic::disconnect_reason::transport_error);
        EXPECT_EQ(client.closes[0].code, t::kill_of_a_valid_socket());
        EXPECT_EQ(client.closes[0].phrase, t::refused_by_its_loop);
        EXPECT_FALSE(client.is_open());
        server.close();
    }
    qb::io::async::listener::current.clear();
}

// =============================================================================
// A FACADE DESTROYED WITH SESSIONS REGISTERED TELLS ITS CLASS NOTHING, OVER THE NATIVE BACKEND (Huly QB-1284)
// =============================================================================

namespace quic_endpoint_loop_facade_end_test {

/// What a case reads once the facade is destroyed.
struct seen {
    std::string told_after;                 ///< one letter a handler of the facade's class, once its destructor had run
    unsigned    read               = 0;     ///< what the handlers read of the class's own member
    bool        destroyed          = false; ///< the class's destructor ran
    int         sessions_made      = 0;
    int         sessions_destroyed = 0;
};

inline seen &
the() {
    static seen one;
    return one;
}

/// A stream session whose destructor resets its stream: the native backend reports that stream's close, and the reset,
/// made outside every dispatch, drains it at once.
template <typename Facade>
class ResettingSession : public qb::io::async::quic::client<ResettingSession<Facade>, Facade> {
public:
    using Base = qb::io::async::quic::client<ResettingSession<Facade>, Facade>;

    ResettingSession(Facade &facade, std::uint64_t stream_id)
        : Base(facade, stream_id) {
        ++the().sessions_made;
    }
    ~ResettingSession() {
        ++the().sessions_destroyed;
        this->server().reset_stream(this->connection_id(), this->id(), 1);
    }

    void
    on(qb::io::async::event::eos &&) {}
    void
    on(qb::io::async::event::disconnected &&) {}
};

/// What the facade's class has of its own, destroyed before the facade -- a base named after it: a member on the heap
/// that each of its handlers reads, and the moment its destructor ran.
struct own_state {
    std::string name = std::string(64, 'n');

    ~own_state() {
        the().destroyed = true;
    }
    void
    heard(char letter) {
        if (the().destroyed)
            the().told_after += letter;
        the().read += static_cast<unsigned char>(name[0]);
    }
};

/// A class on one of qb's two facades that hears every event kind the facade dispatches, the drain's end among them, and its hook of a drain.
template <template <typename, typename> class Of>
class Hearing
    : public Of<Hearing<Of>, ResettingSession<Hearing<Of>>>
    , public own_state {
public:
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
    on(qb::io::async::quic::event::drained const &) {
        heard('t');
    }

protected:
    void
    after_dispatch_events() override {
        heard('b');
    }
};

/// A stream session whose destructor disposes of itself.
template <typename Facade>
class DisposingSession : public qb::io::async::quic::client<DisposingSession<Facade>, Facade> {
public:
    using Base = qb::io::async::quic::client<DisposingSession<Facade>, Facade>;

    DisposingSession(Facade &facade, std::uint64_t stream_id)
        : Base(facade, stream_id) {
        ++the().sessions_made;
    }
    ~DisposingSession() {
        ++the().sessions_destroyed;
        this->dispose();
    }

    void
    on(qb::io::async::event::eos &&) {}
    void
    on(qb::io::async::event::disconnected &&) {}
};

/// A class on one of qb's two facades whose own form of a session's disposal, by the two ids, hides the registry's
/// forms: a session's dispose() calls it directly.
template <template <typename, typename> class Of>
class ToldOfDisposals
    : public Of<ToldOfDisposals<Of>, DisposingSession<ToldOfDisposals<Of>>>
    , public own_state {
public:
    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        heard('q');
        this->unregisterSession(connection_id, stream_id);
    }
};

} // namespace quic_endpoint_loop_facade_end_test

/**
 * @test A server destroyed with sessions registered tells its class nothing over the native backend, and its peer hears
 *       the connection's close
 * @brief Huly QB-1284 (in 3.3.0 too): the registry lets its sessions go as the facade is destroyed, after the destructor
 *        of the program's class. Each session's destructor resets its stream: ngtcp2 reports the stream's close, the
 *        reset drains it, and the facade told it to the program's class -- `on(stream_closed)`, then the class's hooks
 *        of a drain, run on an object whose members are destroyed. Nothing is told from the registry's end on; each
 *        session is destroyed once; the endpoint closes as it is destroyed, and the client hears that close.
 */
TEST(QuicEndpointFacadeEnd, ANativeServerDestroyedWithSessionsTellsItsClassNothingAndItsPeerHearsTheClose) {
    namespace t = quic_endpoint_loop_facade_end_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();
    t::the() = {};
    {
        CallbackQuicClient client;
        auto               server = std::make_unique<t::Hearing<qb::io::async::quic::server>>();
        establish_loopback(*server, client);
        for (int stream = 0; stream < 2; ++stream)
            client.send_stream_data(client.open_bidirectional_stream().id(), std::string_view{"data"});
        ASSERT_TRUE(pump_until([&] { return server->session_count() == 2; }, std::chrono::seconds(5)))
            << "the server holds no session for the client's two streams";
        server.reset(); // from outside every handler
        EXPECT_EQ(t::the().told_after, "") << "the server's class was told once its destructor had run";
        EXPECT_EQ(t::the().sessions_made, 2);
        EXPECT_EQ(t::the().sessions_destroyed, 2) << "a session was destroyed twice, or never";
        EXPECT_TRUE(pump_until([&] { return client.closed >= 1; }, std::chrono::seconds(5)))
            << "the client never heard the close of the connection its server was destroyed with";
        client.close();
    }
    qb::io::async::listener::current.clear();
}

/**
 * @test A connector destroyed with sessions registered tells its class nothing over the native backend, and its peer
 *       hears the connection's close
 * @brief Huly QB-1284 (in 3.3.0 too): the same through `quic::connector`, whose sessions are those of the streams it
 *        opened.
 */
TEST(QuicEndpointFacadeEnd, ANativeConnectorDestroyedWithSessionsTellsItsClassNothingAndItsPeerHearsTheClose) {
    namespace t = quic_endpoint_loop_facade_end_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();
    t::the() = {};
    {
        CallbackQuicServer server;
        auto               client = std::make_unique<t::Hearing<qb::io::async::quic::connector>>();
        establish_loopback(server, *client);
        for (int stream = 0; stream < 2; ++stream) {
            auto *const session = client->open_bidirectional_stream_session();
            ASSERT_NE(session, nullptr);
            client->send_stream_data(session->id(), std::string_view{"data"});
        }
        ASSERT_TRUE(pump_until([&] { return server.received.size() == 8; }, std::chrono::seconds(5)))
            << "the server never read the client's two streams";
        ASSERT_EQ(client->session_count(), 2u);
        client.reset(); // from outside every handler
        EXPECT_EQ(t::the().told_after, "") << "the connector's class was told once its destructor had run";
        EXPECT_EQ(t::the().sessions_made, 2);
        EXPECT_EQ(t::the().sessions_destroyed, 2) << "a session was destroyed twice, or never";
        EXPECT_TRUE(pump_until([&] { return server.closed >= 1; }, std::chrono::seconds(5)))
            << "the server never heard the close of the connection its client was destroyed with";
        server.close();
    }
    qb::io::async::listener::current.clear();
}

/**
 * @test A server or a connector destroyed with sessions registered tells no disposal to a class whose own form hides
 *       the registry's, over the native backend
 * @brief Huly QB-1284 (in 3.3.0 too): a class that declares `disconnected(connection, stream)` and hides the
 *        registry's forms is called by a session's `dispose()` directly. Each session's destructor disposes of itself:
 *        at the facade's end that member was called after the class's destructor. From its end on the registry forgets
 *        the session by its own form; each session is destroyed once, and the peer hears the connection's close.
 */
TEST(QuicEndpointFacadeEnd, ANativeFacadeDestroyedWithSessionsTellsNoDisposalToAClassWhoseOwnFormHidesTheRegistrys) {
    namespace t = quic_endpoint_loop_facade_end_test;
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    qb::io::async::init();
    t::the() = {};
    {
        CallbackQuicClient client;
        auto               server = std::make_unique<t::ToldOfDisposals<qb::io::async::quic::server>>();
        establish_loopback(*server, client);
        for (int stream = 0; stream < 2; ++stream)
            client.send_stream_data(client.open_bidirectional_stream().id(), std::string_view{"data"});
        ASSERT_TRUE(pump_until([&] { return server->session_count() == 2; }, std::chrono::seconds(5)))
            << "the server holds no session for the client's two streams";
        server.reset(); // from outside every handler
        EXPECT_EQ(t::the().told_after, "") << "the server's class was told once its destructor had run";
        EXPECT_EQ(t::the().sessions_made, 2);
        EXPECT_EQ(t::the().sessions_destroyed, 2) << "a session was destroyed twice, or never";
        EXPECT_TRUE(pump_until([&] { return client.closed >= 1; }, std::chrono::seconds(5)))
            << "the client never heard the close of the connection its server was destroyed with";
        client.close();
    }
    qb::io::async::listener::current.clear();
    t::the() = {};
    {
        CallbackQuicServer server;
        auto               client = std::make_unique<t::ToldOfDisposals<qb::io::async::quic::connector>>();
        establish_loopback(server, *client);
        for (int stream = 0; stream < 2; ++stream) {
            auto *const session = client->open_bidirectional_stream_session();
            ASSERT_NE(session, nullptr);
            client->send_stream_data(session->id(), std::string_view{"data"});
        }
        ASSERT_TRUE(pump_until([&] { return server.received.size() == 8; }, std::chrono::seconds(5)))
            << "the server never read the client's two streams";
        ASSERT_EQ(client->session_count(), 2u);
        client.reset(); // from outside every handler
        EXPECT_EQ(t::the().told_after, "") << "the connector's class was told once its destructor had run";
        EXPECT_EQ(t::the().sessions_made, 2);
        EXPECT_EQ(t::the().sessions_destroyed, 2) << "a session was destroyed twice, or never";
        EXPECT_TRUE(pump_until([&] { return server.closed >= 1; }, std::chrono::seconds(5)))
            << "the server never heard the close of the connection its client was destroyed with";
        server.close();
    }
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_mark_test {
/// A facade whose creation hook runs a test's step, over real sockets and qb's own backend.
template <template <typename, typename> class Facade>
class Hooked : public Facade<Hooked<Facade>, qb::io::test::DummyQuicStreamSession> {
public:
    std::function<void(qb::io::test::DummyQuicStreamSession &)> hook;
    std::vector<std::uint64_t>                                  opened; ///< the streams its hook ran for
    std::uint64_t                                               peer   = 0;
    bool                                                        closed = false;

    void
    on(qb::io::async::quic::event::connected const &ev) {
        peer = ev.connection_id;
    }
    void
    on(qb::io::async::quic::event::connection_closed const &) {
        closed = true;
    }
    void
    on(qb::io::test::DummyQuicStreamSession &session) {
        opened.push_back(session.id());
        if (hook)
            hook(session);
    }
};
} // namespace quic_endpoint_loop_mark_test

/**
 * @test A stream opened leaves no mark in the registry once it closed, whatever its creation hook did to it
 * @brief Huly QB-1284: natively, whether the backend tells a second reset of a stream another close or not. A mark left
 *        stays until the connection ends -- one made after that end, for good.
 */
TEST(QuicEndpointLoop, AStreamItsCreationHookResetLeavesNoMarkOnceItClosed) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_endpoint_loop_mark_test;
    qb::io::async::init();
    {
        t::Hooked<qb::io::async::quic::server>    server;
        t::Hooked<qb::io::async::quic::connector> client;
        establish_loopback(server, client);
        for (const bool resets : {false, true}) {
            for (const bool throws : {false, true}) {
                SCOPED_TRACE(std::string{resets ? "resets " : ""} + (throws ? "throws" : ""));
                client.opened.clear();
                client.hook = [&client, resets, throws](qb::io::test::DummyQuicStreamSession &session) {
                    if (resets)
                        client.reset_stream(0, session.id(), 5);
                    if (throws)
                        throw std::runtime_error("the creation hook");
                };
                for (int i = 0; i < 3; ++i)
                    EXPECT_EQ(client.open_unidirectional_stream_session() == nullptr, resets || throws);
                ASSERT_EQ(client.opened.size(), 3u);
                for (const auto id : client.opened)
                    EXPECT_FALSE(client.__is_ended_stream__(0, id)) << "the stream closed and its mark stayed";
            }
        }
        server.hook = [&server](qb::io::test::DummyQuicStreamSession &) {
            server.close_connection(server.peer);
        };
        server.opened.clear();
        EXPECT_EQ(server.open_unidirectional_stream_session(server.peer), nullptr);
        ASSERT_EQ(server.opened.size(), 1u);
        EXPECT_FALSE(server.__is_ended_stream__(server.peer, server.opened[0])) << "the connection ended and the mark stayed";
        client.close();
        server.close();
    }
    qb::io::async::listener::current.clear();
}

/**
 * @test A connection a creation hook closed on a stream's first data leaves no mark of that stream, natively
 * @brief Huly QB-1284: the stream is refused and marked under the dispatch of its data, and the connection's close, told
 *        once that dispatch returned, takes the mark away.
 */
TEST(QuicEndpointLoop, AStreamWhoseCreationHookClosedItsConnectionOnItsFirstDataLeavesNoMark) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_endpoint_loop_mark_test;
    qb::io::async::init();
    {
        t::Hooked<qb::io::async::quic::server>    server;
        t::Hooked<qb::io::async::quic::connector> client;
        establish_loopback(server, client);
        const auto peer = server.peer;
        server.hook     = [&server, peer](qb::io::test::DummyQuicStreamSession &) {
            if (server.opened.size() == 2) // the first one runs as the stream starts, whose refusal marks nothing
                server.close_connection(peer);
            throw std::runtime_error("the creation hook");
        };
        const auto stream = client.open_unidirectional_stream();
        client.send_stream_data(0, stream.id(), "data", false);
        EXPECT_TRUE(pump_until([&] { return server.closed; }, std::chrono::seconds(10))) << "the connection's close was not told";
        EXPECT_EQ(server.opened, (std::vector<std::uint64_t>{stream.id(), stream.id()}));
        EXPECT_FALSE(server.__is_ended_stream__(peer, stream.id())) << "the connection ended and the mark stayed";
        client.close();
        server.close();
    }
    qb::io::async::listener::current.clear();
}

namespace quic_endpoint_loop_held_test {
/// How a stream whose session its registry refuses ends, or is left to the refusal.
enum class ending { hook_resets, hook_finishes, hook_stops, peer_resets_under_the_hooks_send, refusal };

/// A facade whose creation hook runs a test's step, then throws: every session it makes is refused.
template <template <typename, typename> class Facade>
class Refusing : public Facade<Refusing<Facade>, qb::io::test::DummyQuicStreamSession> {
public:
    std::function<void(std::uint64_t stream_id)>         hook;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> refused; ///< the streams its hook ran for, with their connection
    std::uint64_t                                        peer = 0;
    std::set<std::uint64_t>                              closed; ///< the streams told closed, not by one half
    bool                                                 resets_what_comes = false;

    void
    on(qb::io::async::quic::event::connected const &ev) {
        peer = ev.connection_id;
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        if (resets_what_comes)
            this->reset_stream(ev.connection_id, ev.id, 7);
    }
    void
    on(qb::io::async::quic::event::stream_closed const &ev) {
        if (ev.reason != qb::io::quic::stream_close_reason::stop_sending)
            closed.insert(ev.id);
    }
    void
    on(qb::io::test::DummyQuicStreamSession &session) {
        refused.emplace_back(session.connection_id(), session.id());
        if (hook)
            hook(session.id());
        throw std::runtime_error("the creation hook");
    }
    /// What the registry holds: its sessions, the streams it remembers as ended, the sessions taken out it follows.
    [[nodiscard]] std::size_t
    held() const {
        std::size_t marks = 0;
        for (const auto &[connection, stream] : refused)
            marks += this->__is_ended_stream__(connection, stream) ? 1 : 0;
        return this->session_count() + marks + this->__taken_out_count__();
    }
};

/// What a client's registry holds after it opened `count` streams, each ended that way and refused.
std::size_t
held_after(ending how, std::size_t count) {
    std::size_t held = 0;
    {
        Refusing<qb::io::async::quic::server>    server;
        Refusing<qb::io::async::quic::connector> client;
        qb::io::quic::settings                   settings;
        settings.max_streams_bidi = count + 1;
        server.set_settings(settings);
        server.resets_what_comes = true;
        establish_loopback(server, client);
        client.hook = [&client, how](std::uint64_t stream) {
            if (how == ending::hook_resets)
                client.reset_stream(0, stream, 5);
            if (how == ending::hook_finishes)
                client.send_stream_data(0, stream, std::string_view{"data"}, true);
            if (how == ending::hook_stops)
                client.stop_stream(0, stream, 5);
            if (how == ending::peer_resets_under_the_hooks_send) {
                client.send_stream_data(0, stream, std::string_view{"data"}, false);
                EXPECT_TRUE(pump_until([&] { return client.closed.contains(stream); }, std::chrono::seconds(10)))
                    << "the peer's reset never came";
            }
        };
        for (std::size_t i = 0; i < count; ++i)
            EXPECT_EQ(client.open_bidirectional_stream_session(), nullptr);
        EXPECT_EQ(client.refused.size(), count);
        EXPECT_EQ(client.closed.size(), count) << "a stream was never told closed";
        held = client.held();
        client.close();
        server.close();
    }
    qb::io::async::listener::current.clear();
    return held;
}

/// What a server's registry holds after `count` clients came and it opened a stream to each, its hook closing the
/// connection of that stream: nothing more is told of one.
std::size_t
held_after_connections_closed(std::size_t count) {
    std::size_t held = 0;
    {
        Refusing<qb::io::async::quic::server> server;
        server.hook = [&server](std::uint64_t) {
            server.close_connection(server.peer);
        };
        EXPECT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
        qb::io::quic::tls_config tls;
        tls.server_name = "localhost";
        tls.verify_peer = false;
        const qb::io::uri here{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())};
        for (std::size_t i = 0; i < count; ++i) {
            Refusing<qb::io::async::quic::connector> client;
            server.peer = 0;
            EXPECT_TRUE(client.connect(here, tls, {"h3"}));
            EXPECT_TRUE(pump_until([&] { return server.peer != 0 && client.current_state() == State::connected; }, std::chrono::seconds(10)));
            EXPECT_EQ(server.open_unidirectional_stream_session(server.peer), nullptr);
            client.close();
        }
        EXPECT_EQ(server.refused.size(), count);
        held = server.held();
        server.close();
    }
    qb::io::async::listener::current.clear();
    return held;
}
} // namespace quic_endpoint_loop_held_test

/**
 * @test A registry holds nothing for the streams it refused, however each ended and however many there were
 * @brief Huly QB-1284: a stream whose session is refused is remembered as ended until its whole close, told once. Its
 *        creation hook resets it, finishes it, stops it, sends on it and hears its peer's reset, ends its connection, or
 *        leaves it to the refusal's own reset. One mark that no close took away stayed until its connection ended, and
 *        for good on a connection that was gone: one more for each stream.
 */
TEST(QuicEndpointLoop, ARegistryHoldsNothingForTheStreamsItRefusedHoweverTheyEnded) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_endpoint_loop_held_test;
    qb::io::async::init();
    for (const std::size_t count : {1u, 1000u})
        for (const auto how :
             {t::ending::hook_resets, t::ending::hook_finishes, t::ending::hook_stops, t::ending::peer_resets_under_the_hooks_send,
              t::ending::refusal})
            EXPECT_EQ(t::held_after(how, count), 0u) << count << " streams, ending " << static_cast<int>(how);
    for (const std::size_t count : {1u, 20u}) // each with a handshake of its own
        EXPECT_EQ(t::held_after_connections_closed(count), 0u) << count << " connections";
}

// =============================================================================
// HULY QB-1389: A NATIVE BACKEND THE PROGRAM STARTED ITSELF
// =============================================================================

namespace quic_endpoint_loop_started_test {
/// A client that keeps what its streams bring and the closes it is told.
class Client : public qb::io::async::quic::connector<Client, qb::io::test::DummyQuicStreamSession> {
public:
    using connector::connector;

    int                        connected = 0;
    std::string                received;
    std::vector<std::uint64_t> closes;

    void
    on(qb::io::async::quic::event::connected const &) {
        ++connected;
    }
    void
    on(qb::io::async::quic::event::stream_data const &ev) {
        received.append(ev.payload.data(), ev.payload.size());
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        closes.push_back(ev.connection_id);
    }
};
/// A server that echoes, and keeps the code of the close it is told of a peer.
class Server : public qb::io::async::quic::server<Server, qb::io::test::EchoQuicStreamSession> {
public:
    using server::server;

    std::optional<std::uint64_t> peer_closed_with;

    void
    on(qb::io::test::EchoQuicStreamSession &session) {
        session.switch_protocol<qb::io::test::EchoQuicProtocol>(session);
    }
    void
    on(qb::io::async::quic::event::connection_closed const &ev) {
        if (ev.connection_id != 0)
            peer_closed_with = ev.error_code;
    }
};
} // namespace quic_endpoint_loop_started_test

/**
 * @test A native backend the program started carries its sessions' streams through the endpoint it was given to, closed by it
 * @brief Huly QB-1389: the handshake went through, as reads, timeouts and drains serve whatever backend is in place, and
 *        every call the program then made was dropped: a stream opened threw, a flush left nothing.
 */
TEST(QuicEndpointLoop, ANativeBackendTheProgramStartedIsServedByTheEndpointItWasGivenTo) {
    ASSERT_TRUE(require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_endpoint_loop_started_test;
    qb::io::async::init();
    t::Server server;
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, ssl_resource_path("cert.pem"), ssl_resource_path("key.pem"), {"h3"}));
    // A live client, its socket bound: the backend it was started with sends nothing.
    t::Client client{std::make_unique<qb::io::test::FakeQuicBackend>()};
    ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(server.local_endpoint().port())}));

    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    auto native     = qb::io::quic::make_native_backend();
    native->configure(client.settings());
    native->start_client(client.local_endpoint(), qb::io::endpoint{"127.0.0.1", server.local_endpoint().port()}, {"h3"}, tls);
    client.set_backend(std::move(native));
    client.poll();
    ASSERT_TRUE(pump_until([&] { return client.connected == 1; }, kHang)) << "the backend given started did not connect";

    auto *const session = client.open_bidirectional_stream_session();
    ASSERT_NE(session, nullptr);
    session->publish(std::string_view{"ping"});
    EXPECT_TRUE(client.flush_stream_session(*session));
    ASSERT_TRUE(pump_until([&] { return client.received == "ack!"; }, kHang)) << "the session's output did not reach the peer";
    client.close(7, "done");
    EXPECT_EQ(client.closes, (std::vector<std::uint64_t>{0}));
    ASSERT_TRUE(pump_until([&] { return server.peer_closed_with.has_value(); }, kHang)) << "the peer did not hear the close";
    EXPECT_EQ(server.peer_closed_with, std::optional<std::uint64_t>{7});
    server.close();
    qb::io::async::listener::current.clear();
}

/**
 * @test A native backend nobody started tells nothing of what is asked of its endpoint
 * @brief Huly QB-1389: asked directly, it reports the close of the stream reset and of a connection that never was.
 */
TEST(QuicEndpointLoop, ANativeBackendNobodyStartedHearsNothingOfItsEndpointsCalls) {
    namespace t = quic_endpoint_loop_started_test;
    qb::io::async::init();
    t::Client client{qb::io::quic::make_native_backend()};
    client.send_stream_data(0, std::string_view{"data"}, true);
    client.reset_stream(0, 1);
    client.send_datagram(std::string_view{"x"});
    client.close_connection(0, 7, "bye");
    client.close(7, "bye");
    EXPECT_TRUE(client.closes.empty()) << "the close of a connection that never was, told";
    ASSERT_NE(client.backend(), nullptr);
    EXPECT_TRUE(client.backend()->drain_events().empty());
    EXPECT_FALSE(client.backend()->wants_write());
}
