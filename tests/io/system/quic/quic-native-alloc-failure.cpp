/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/quic/quic-native-alloc-failure.cpp
 * @brief A native QUIC send whose allocations fail says what it did: refused -- nothing taken, nothing counted -- or
 *        taken, its data delivered.
 *
 * The native backend's send queues the data and counts it, then drains its transport (Huly QB-1283).
 * This binary replaces the global allocation functions -- every form, tests/shared/qb_test_global_allocation.h -- with ones
 * that can be told to fail the N-th allocation of the thread that arms it, once; a send is armed for each N in turn,
 * until it makes no N-th allocation.
 * - Before any connection the backend only queues: a send that an allocation refused counted nothing, and the queue's
 *   one frame is still free for the next one (counted before it was queued, the next send overflowed the queue).
 * - On a connection, driven in memory with its peer: a send that threw delivered nothing; one that returned delivered
 *   its data -- also when its drain failed after the data was taken: that failure is logged and the attempt kept due,
 *   the next drain writes it, or the loss timer retransmits a packet that never left (thrown on, the send said
 *   "refused" of data it had taken) -- unless an allocation of one of the connection's own callbacks failed: ngtcp2 is
 *   told a callback failure, and the connection ends. Each send is followed by a sentinel on the same stream, given in
 * order. MSVC's debug STL allocates in operations the standard makes noexcept: a failure injected there terminates in
 * the library, so the sweeps skip there (qbm-http's alloc-failure binaries give the same reason).
 * OpenSSL's own allocations go through functions of this binary too (CRYPTO_set_mem_functions()), for the set-up of a
 * connection's TLS session: those run under every library.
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
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>
#include <qb/io/quic.h>

#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admits() below fails one
#include "qb_test_private_member.h"
#include "../../shared/loop_kill.h"
#include "../../shared/quic_test_doubles.h"
#include "../../shared/ssl_fixtures.h"

namespace quic_native_alloc_failure_test {

/// 0: every allocation of this thread succeeds. k > 0: its k-th allocation from now throws std::bad_alloc, and the next
/// ones succeed.
thread_local std::size_t t_fail_in = 0;
/// The armed allocation was reached, and failed.
thread_local bool t_fired = false;
/// Every allocation from the armed one on fails, until disarmed: a failure that lasts.
thread_local bool t_lasting = false;
/// How many allocations after the armed one fail too, one after another.
thread_local std::size_t t_more = 0;
/// 0: no size fails. s > 0: every allocation of exactly `s` bytes fails while set -- one string's buffer, whatever else
/// allocates around it.
thread_local std::size_t t_fail_size = 0;
/// While set, the size of the first allocation made is kept in `t_first_size` (0: none yet): what this standard library
/// asks for an object, read rather than written.
thread_local bool        t_record_size = false;
thread_local std::size_t t_first_size  = 0;

void
arm(std::size_t const nth) noexcept {
    t_fired   = false;
    t_lasting = false;
    t_more    = 0;
    t_fail_in = nth;
}

/// Arms `count` failures in a row: the `nth` allocation from now and the `count - 1` after it.
void
arm_row(std::size_t const nth, std::size_t const count) noexcept {
    arm(nth);
    t_more = count - 1;
}

/// Arms a failure that lasts: the `nth` allocation from now and every one after it fail, until `disarm()`.
void
arm_lasting(std::size_t const nth) noexcept {
    arm(nth);
    t_lasting = true;
}

/// Disarms, and tells whether the armed allocation failed.
bool
disarm() noexcept {
    t_fail_in = 0;
    t_lasting = false;
    return t_fired;
}

/// Stops the count, and returns what was left of it: what the test does between the calls it sweeps is not counted.
std::size_t
pause() noexcept {
    return std::exchange(t_fail_in, 0);
}

/// Counts again from where `pause()` stopped.
void
resume(std::size_t const left) noexcept {
    t_fail_in = left;
}

/// Whether the allocation of `size` bytes this thread is about to make is made: false fails it.
bool
admits(std::size_t const size) noexcept {
    if (t_record_size && t_first_size == 0)
        t_first_size = size;
    if (t_fail_size != 0 && size == t_fail_size) {
        t_fired = true;
        return false;
    }
    if (t_fail_in != 0 && --t_fail_in == 0) {
        t_fired = true;
        if (t_lasting || t_more > 0) {
            t_fail_in = 1; // the next one fails too
            if (t_more > 0)
                --t_more;
        }
        return false;
    }
    return true;
}

/// MSVC's debug STL allocates a container proxy in operations the standard makes noexcept: a failure injected there
/// terminates inside the library.
constexpr bool kStlAllocatesInNoexcept =
#if defined(_ITERATOR_DEBUG_LEVEL) && _ITERATOR_DEBUG_LEVEL > 0
    true;
#else
    false;
#endif

/// The size this standard library allocates for a `std::string` made from `text`, as the backend makes a close's event
/// text (`std::string(reason)`): libc++ and MSVC's library round a buffer up (80 bytes for 77 characters), libstdc++
/// asks for the characters and their terminator (78) -- read from the library, never a constant one of them decides.
/// The string is made by a call the compiler cannot see through: clang makes none that nobody reads, and takes an
/// allocation for one that reads and writes no variable of the program, the two below included.
inline std::size_t
string_buffer_size(std::string_view text) {
    std::string (*volatile make)(std::string_view) = [](std::string_view characters) {
        return std::string(characters);
    };
    t_first_size  = 0;
    t_record_size = true;
    {
        const std::string made = make(text);
        t_record_size          = false;
    }
    return t_first_size;
}

/// The sweep's bound: a send makes far fewer allocations; reaching it means the sweep never found the end.
constexpr std::size_t kBound = 4096;

std::span<const std::byte>
bytes_of(std::string const &text) noexcept {
    return std::span<const std::byte>{reinterpret_cast<const std::byte *>(text.data()), text.size()};
}

/// Ends a wait that has failed: only a hang reaches it. A loaded host stops a thread for seconds, and a wait that is met costs none of it.
constexpr std::chrono::seconds kHang{30};

/// A native client and server, connected in memory; the server's data and the client's close recorded.
struct Pair {
    std::unique_ptr<qb::io::quic::backend> client = qb::io::quic::make_native_backend();
    std::unique_ptr<qb::io::quic::backend> server = qb::io::quic::make_native_backend();
    std::string                            received;   ///< every byte the server was given
    std::vector<std::string>               datagrams;  ///< every DATAGRAM the server was given
    std::uint64_t                          id     = 0; ///< the server's connection, told connected
    bool                                   closed = false;
    qb::io::test::stop_witness             stops; ///< of this thread, from the making of the pair

    /// DATAGRAMs on: both sides, before their start.
    void
    with_datagrams() {
        qb::io::quic::settings settings;
        settings.enable_datagrams        = true;
        settings.max_datagram_frame_size = 1200;
        client->configure(settings);
        server->configure(settings);
    }

    const qb::io::endpoint server_at{"127.0.0.1", 4433};
    const qb::io::endpoint client_at{"127.0.0.1", 54321};

    /// The server's start.
    void
    serve() {
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
        server_tls.private_key_file = qb::io::test::ssl_resource_path("key.pem");
        server->start_server(server_at, {"h3"}, server_tls);
    }

    /// The client's start.
    void
    call() {
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        client->start_client(client_at, server_at, {"h3"}, client_tls);
    }

    /// Both sides started, nothing delivered yet.
    void
    start() {
        serve();
        call();
    }

    bool
    connect() {
        start();
        return meet();
    }

    /// The handshake of two sides that started: whether both were told connected, and neither its close.
    bool
    meet() {
        bool       client_connected = false;
        bool       server_connected = false;
        bool       ended            = false; // a side was told its close: the handshake never ends
        const auto deadline         = std::chrono::steady_clock::now() + kHang;
        while (!ended && (!client_connected || !server_connected) && std::chrono::steady_clock::now() < deadline) {
            exchange();
            stops.look();
            for (auto const &event : client->drain_events()) {
                client_connected |= event.type == qb::io::quic::backend_event::kind::connected;
                ended |= event.type == qb::io::quic::backend_event::kind::connection_closed;
            }
            for (auto const &event : server->drain_events()) {
                if (event.type == qb::io::quic::backend_event::kind::connected) {
                    server_connected = true;
                    id               = event.connection_id;
                }
                ended |= event.type == qb::io::quic::backend_event::kind::connection_closed;
            }
        }
        return client_connected && server_connected && !ended; // told connected and closed in one turn: there is no connection
    }

    void
    exchange() {
        for (auto *const side : {client.get(), server.get()}) {
            const auto now = std::chrono::steady_clock::now();
            if (side->next_timeout() <= now)
                side->on_timeout(now);
        }
        qb::io::test::deliver_quic_packets(*client, *server);
        qb::io::test::deliver_quic_packets(*server, *client);
    }

    /// Exchanges until the client's pacing holds nothing back: what it sends next is written at once, and makes there every allocation it
    /// makes. A handshake the host stalled reads as a long round trip, and the library then spaces the client's packets; its next deadline
    /// is within that round trip as long as a pacing instant is pending.
    bool
    unpaced() {
        for (const auto give_up = std::chrono::steady_clock::now() + kHang; std::chrono::steady_clock::now() < give_up;) {
            exchange();
            const std::chrono::microseconds round_trip{client->current_stats().smoothed_rtt_us};
            if (!client->wants_write() && client->next_timeout() > std::chrono::steady_clock::now() + round_trip)
                return true;
        }
        return false;
    }

    /// Exchanges, in real time, until the server was given `sentinel` -- sent after the data under test, on the same
    /// stream: a stream's data is given in order, so what was taken before it is there by then, retransmitted when its
    /// packet was lost (its loss timer runs) -- or the client's connection ended, or the deadline passed.
    void
    until(std::string const &sentinel) {
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (!given(sentinel) && !closed && std::chrono::steady_clock::now() < deadline) {
            exchange();
            for (auto const &event : server->drain_events()) {
                if (event.type == qb::io::quic::backend_event::kind::stream_data)
                    received.append(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
                else if (event.type == qb::io::quic::backend_event::kind::datagram)
                    datagrams.emplace_back(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
            }
            for (auto const &event : client->drain_events())
                closed |= event.type == qb::io::quic::backend_event::kind::connection_closed;
        }
    }

    /// Whether the server was given `text`: in a stream's data, or as a DATAGRAM.
    [[nodiscard]] bool
    given(std::string const &text) const {
        return received.find(text) != std::string::npos || std::find(datagrams.begin(), datagrams.end(), text) != datagrams.end();
    }
};

} // namespace quic_native_alloc_failure_test

// Every allocation of the whole program, whichever of the twenty forms makes it -- the aligned ones included -- is
// shown to admits() first (qb_test_global_allocation.h).
bool
qb::test::global_allocation::admit(std::size_t size) noexcept {
    return quic_native_alloc_failure_test::admits(size);
}

using quic_native_alloc_failure_test::arm;
using quic_native_alloc_failure_test::bytes_of;
using quic_native_alloc_failure_test::disarm;
using quic_native_alloc_failure_test::kBound;
using quic_native_alloc_failure_test::kHang;
using quic_native_alloc_failure_test::kStlAllocatesInNoexcept;

/**
 * @test An accept that an allocation refused leaves the client's next Initial accepted
 * @brief Huly QB-1284: a server's accept entered the new connection's ids in its index before it made the room its
 *        lists need and before its table held the connection: a failure between the two left ids naming a connection
 *        the table does not hold, and the client's next Initial, routed by them, was dropped. Retry off: the client's
 *        first flight makes the connection. Every allocation of the hand-over of that flight swept: whether it failed or
 *        not, the client's flight handed over once more (a retransmission carries the same ids), then the handshake
 *        run: both sides told connected, and the server holds one connection.
 */
TEST(QuicNativeAllocFailure, AnAcceptThatAnAllocationRefusedLeavesTheClientsNextInitialAccepted) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    for (const bool from_a_retry : {false, true}) {
        SCOPED_TRACE(from_a_retry ? "come back from a Retry" : "its first flight");
        std::size_t refused = 0;
        std::size_t n       = 1;
        for (; n < kBound; ++n) {
            quic_native_alloc_failure_test::Pair pair;
            qb::io::quic::settings               no_retry;
            no_retry.enable_stateless_retry = false;
            pair.server->configure(no_retry);
            const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
            const qb::io::endpoint   client_endpoint{"127.0.0.1", 54321};
            qb::io::quic::tls_config server_tls;
            server_tls.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
            server_tls.private_key_file = qb::io::test::ssl_resource_path("key.pem");
            pair.server->start_server(server_endpoint, {"h3"}, server_tls);
            qb::io::quic::tls_config client_tls;
            client_tls.server_name = "localhost";
            client_tls.verify_peer = false;
            std::vector<std::string> offer{"h3"};
            if (from_a_retry) // names enough for two datagrams, whatever key shares the library sends
                for (char const c : {'a', 'b', 'c', 'd', 'e'})
                    offer.emplace_back(240, c);
            pair.client->start_client(client_endpoint, server_endpoint, offer, client_tls);
            auto       flight    = pair.client->drain_packets();
            const auto hand_over = [&] {
                for (auto const &packet : flight)
                    pair.server->on_udp_datagram(
                        {packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}});
            };
            if (from_a_retry) { // the last datagram first: a Retry, though Retry is off; then the others make a connection the token's lets go
                ASSERT_GE(flight.size(), 2u) << "the first flight is one datagram: no Retry";
                std::rotate(flight.begin(), flight.end() - 1, flight.end());
                hand_over();
                ASSERT_EQ(pair.server->current_stats().active_connections, 1u);
                for (auto const &packet : pair.server->drain_packets())
                    pair.client->on_udp_datagram(
                        {packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}});
                flight = pair.client->drain_packets();
            }
            arm(n);
            bool threw = false;
            try {
                hand_over();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            const bool reached = disarm(); // false: the hand-over made no n-th allocation, the sweep's last iteration
            refused += threw ? 1 : 0;
            hand_over(); // the client's next Initial: the same ids
            bool       client_connected = false, server_connected = false;
            const auto deadline = std::chrono::steady_clock::now() + kHang;
            while ((!client_connected || !server_connected) && std::chrono::steady_clock::now() < deadline) {
                pair.exchange();
                for (auto const &event : pair.client->drain_events())
                    client_connected |= event.type == qb::io::quic::backend_event::kind::connected;
                for (auto const &event : pair.server->drain_events())
                    server_connected |= event.type == qb::io::quic::backend_event::kind::connected;
            }
            EXPECT_TRUE(client_connected && server_connected)
                << "allocation " << n << (threw ? ": after an accept that failed" : "") << ", the client's next Initial was not accepted";
            EXPECT_EQ(pair.server->current_stats().active_connections, 1u) << "allocation " << n;
            if (HasFailure() || !reached)
                break;
        }
        std::cout << "[  SWEEP   ] the hand-over's allocations swept: " << n << ", the hand-over refused " << refused << " times\n";
        ASSERT_LT(n, kBound) << "the sweep never reached the hand-over's last allocation";
        EXPECT_GE(refused, 1u) << "no allocation of the hand-over failed it: the sweep proves nothing";
    }
}

/// A server's start loads its files into a context of its own, to refuse them before it changes anything: each allocation of that start
/// fails in turn, and no context is left (3.3.0 left one where a path was made into a string). Each context is counted as OpenSSL makes
/// and frees it, so that every build sees one left, and not the leak checker alone.
TEST(QuicNativeAllocFailure, AStartThatAnAllocationRefusedLeavesNoContext) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    static int made = 0, freed = 0;
    const int  index = CRYPTO_get_ex_new_index(
        CRYPTO_EX_INDEX_SSL_CTX, 0, nullptr, [](void *, void *, CRYPTO_EX_DATA *, int, long, void *) { ++made; }, nullptr,
        [](void *, void *, CRYPTO_EX_DATA *, int, long, void *) { ++freed; });
    ASSERT_GE(index, 0);
    // paths longer than any string keeps in place, however short the name of the directory: `.` in them, sixteen times
    const auto longer = [](const char *file) {
        const auto at  = std::filesystem::absolute(qb::io::test::ssl_resource_path(file));
        auto       dir = at.parent_path();
        for (int i = 0; i < 16; ++i)
            dir /= ".";
        return dir / at.filename();
    };
    qb::io::quic::tls_config tls;
    tls.certificate_file = longer("cert.pem");
    tls.private_key_file = longer("key.pem");
    ASSERT_GT(tls.private_key_file.string().size(), 32u);
    std::size_t refused = 0, n = 1;
    for (bool reached = true; reached && n < kBound; ++n) {
        SCOPED_TRACE("allocation " + std::to_string(n));
        auto       backend     = qb::io::quic::make_native_backend();
        const auto made_before = made, freed_before = freed;
        bool       threw = false;
        arm(n);
        try {
            backend->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, tls);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        reached = disarm(); // false: the start made no n-th allocation, the sweep's last turn
        EXPECT_EQ(threw, reached) << "an allocation failed and the start returned";
        refused += threw;
        EXPECT_EQ(made - made_before, freed - freed_before) << "a context was left";
        EXPECT_TRUE(threw || made - made_before == 1) << "the start that succeeded made no context to load its files into: nothing was counted";
    }
    EXPECT_LT(n, kBound);
    EXPECT_GE(refused, 2u);
    EXPECT_EQ(CRYPTO_free_ex_index(CRYPTO_EX_INDEX_SSL_CTX, index), 1);
}

/**
 * @test A client's start that an allocation refused is made again on the same backend, and one that returned connects
 * @brief Huly QB-1284: a native backend starts once, and a start it refused does not count. The start's first write came
 *        after it counted, and an allocation refused there went on from it all the same: told that nothing had started,
 *        the program found every later start of that backend refused. Every allocation of the start refused in turn:
 *        a start that threw is made again, and the handshake that follows completes, whichever it was.
 */
TEST(QuicNativeAllocFailure, AClientsStartThatAnAllocationRefusedIsMadeAgainOnTheSameBackend) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0; // starts that threw
    std::size_t kept    = 0; // starts that returned, an allocation of their first write refused
    std::size_t n       = 1;
    for (bool reached = true; reached && n < kBound; ++n) {
        SCOPED_TRACE("allocation " + std::to_string(n));
        quic_native_alloc_failure_test::Pair pair;
        pair.serve();
        bool threw = false;
        arm(n);
        try {
            pair.call();
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        reached = disarm(); // false: the start made no n-th allocation, the sweep's last turn
        refused += threw ? 1 : 0;
        kept += reached && !threw ? 1 : 0;
        if (threw) {
            ASSERT_NO_THROW(pair.call()) << "a start that threw had started";
        }
        EXPECT_TRUE(pair.meet()) << (threw ? "the start made again" : "the start that returned") << " did not connect";
    }
    EXPECT_LT(n, kBound) << "the sweep never reached the start's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation refused the start: the sweep proves nothing";
    EXPECT_GE(kept, 1u) << "no allocation of the start's first write was refused: the sweep proves nothing";
}

/**
 * @test An endpoint's start that an allocation refused is made again on the backend its program attached
 * @brief Huly QB-1389: a native backend starts once. Refused the registration of its socket's watcher, or of its timer, once
 *        the backend had started, a `connect()` threw and left the endpoint open, and none could be made again. Every
 *        allocation of a thread's first `connect()` is refused in turn: the endpoint is open when it returned, closed when it
 *        threw, and the same start then returns.
 */
TEST(QuicNativeAllocFailure, AnEndpointsStartThatAnAllocationRefusedIsMadeAgainOnTheBackendAttached) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    qb::io::quic::tls_config tls;
    tls.verify_peer     = false;
    std::size_t refused = 0, n = 1;
    for (bool reached = true; reached && n < kBound; ++n)
        std::thread{[&] { // the first start of its thread: the loop's registrations are allocated, none is given again
            SCOPED_TRACE("allocation " + std::to_string(n));
            qb::io::async::init();
            static_cast<void>(qb::io::async::run(EVRUN_NOWAIT));
            qb::io::async::quic::endpoint ep{qb::io::quic::make_native_backend()};
            const qb::io::uri             remote{"quic://127.0.0.1:4433"};
            bool                          threw = false;
            arm(n);
            try {
                static_cast<void>(ep.connect(remote, tls));
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            reached = disarm();
            refused += threw ? 1 : 0;
            EXPECT_EQ(ep.is_open(), !threw);
            if (threw) {
                EXPECT_NO_THROW(EXPECT_TRUE(ep.connect(remote, tls))) << "the start that threw had started the backend";
                EXPECT_TRUE(ep.is_open());
            }
        }}
            .join();
    EXPECT_LT(n, kBound) << "the sweep never reached the start's last allocation";
    EXPECT_GE(refused, 3u) << "the two registrations, and one of the backend's";
}

/**
 * @test A queued send that an allocation refused counts nothing: the queue's frames stay free
 * @brief Huly QB-1283: the native send counted a chunk before it
 *        queued it, and an allocation that failed in between left a frame counted that was never queued -- the queue's
 *        cap reached one send early, that send refused as an overflow (`max_pending_stream_frames`). The queue is a
 *        deque: libstdc++'s allocates its first node when it is built, so the push that can fail is one that crosses a
 *        node -- the sends queued first are swept too (with none, the queue's push allocated nothing: the case saw no
 *        mutant).
 */
TEST(QuicNativeAllocFailure, AQueuedSendThatAnAllocationRefusedCountsNothing) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    constexpr std::size_t kFrames = 64; // the queue's cap: room for its push to cross a node more than once
    const std::string     payload = "four";
    std::size_t           refused = 0;
    for (std::size_t queued = 0; queued < kFrames; ++queued) {
        std::size_t n = 1;
        for (; n < kBound; ++n) {
            auto                   backend = qb::io::quic::make_native_backend();
            qb::io::quic::settings settings;
            settings.max_pending_stream_frames = kFrames;
            settings.max_pending_stream_bytes  = kFrames * payload.size();
            backend->configure(settings);
            for (std::size_t i = 0; i < queued; ++i)
                backend->send_stream_data(0, 1, bytes_of(payload), false);
            arm(n);
            bool threw = false;
            try {
                backend->send_stream_data(0, 1, bytes_of(payload), false);
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            if (!disarm())
                break; // the send made no n-th allocation: every one of them failed once
            if (!threw)
                continue; // the failure was not the send's own (a log line, say): taken
            ++refused;
            for (std::size_t i = queued; i < kFrames; ++i) // the queue filled to its cap: a frame counted and never queued overflows it
                backend->send_stream_data(0, 1, bytes_of(payload), false);
            EXPECT_TRUE(backend->drain_events().empty()) << queued << " sends queued first, allocation " << n
                                                         << ": the refused send was counted, and the queue overflowed one send early";
        }
        ASSERT_LT(n, kBound) << "the sweep never reached the send's last allocation";
    }
    EXPECT_GE(refused, kFrames) << "the sweep refused fewer sends than it queued: it proves nothing";
}

/**
 * @test Every allocation of a connected native send that fails leaves the send's word true
 * @brief Huly QB-1283: a send that threw delivered nothing; one that
 *        returned delivered its data -- also when its drain failed after the data was taken, a failure logged and
 *        retried at the next drain -- unless one of the connection's own callbacks failed, which ends the connection.
 */
TEST(QuicNativeAllocFailure, EveryAllocationOfAConnectedSendThatFailsLeavesTheSendsWordTrue) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0, taken_past_a_failure = 0, ended = 0;
    std::size_t n = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        ASSERT_TRUE(pair.unpaced()) << "the client's pacing never ended";
        const auto        stream  = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
        const std::string token   = "send-" + std::to_string(n) + "|";
        const auto        written = pair.client->current_stats().packets_sent;
        arm(n);
        bool threw = false;
        try {
            pair.client->send_stream_data(0, stream, bytes_of(token), false);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool fired = disarm();
        if (!fired) { // the send made no n-th allocation: the end, when it wrote its packet
            EXPECT_GT(pair.client->current_stats().packets_sent, written) << "the last send wrote nothing: allocations were left out";
            break;
        }
        const std::string sentinel = "after-" + std::to_string(n) + "|";
        try {
            pair.client->send_stream_data(0, stream, bytes_of(sentinel), false);
        } catch (std::exception const &) {
            // a connection a failed callback is ending refuses it: the wait ends at its close
        }
        pair.until(sentinel);
        const bool delivered = pair.received.find(token) != std::string::npos;
        if (threw) {
            ++refused;
            EXPECT_FALSE(delivered) << "allocation " << n << ": a send that threw delivered its data";
        } else if (pair.closed) {
            ++ended; // a callback of the connection failed: the connection ended, its data with it
        } else {
            ++taken_past_a_failure;
            ASSERT_NE(pair.received.find(sentinel), std::string::npos) << "allocation " << n << ": the sentinel never arrived";
            EXPECT_TRUE(delivered) << "allocation " << n << ": a send that returned never delivered its data";
            EXPECT_EQ(pair.received.find(token), pair.received.rfind(token)) << "allocation " << n << ": delivered twice";
        }
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the send's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation refused the send: the sweep proves nothing";
    EXPECT_GE(taken_past_a_failure, 1u) << "no allocation failed after the data was taken: the drain's failure was never reached";
    RecordProperty("refused", static_cast<int>(refused));
    RecordProperty("taken_past_a_failure", static_cast<int>(taken_past_a_failure));
    RecordProperty("ended", static_cast<int>(ended));
}

/**
 * @test Every allocation of a connected native DATAGRAM send that fails gives it once at most
 * @brief Huly QB-1283: the drain's reorder has a DATAGRAM half -- its ledger entry made before the
 *        write -- that the stream sweep never reached. A DATAGRAM is not sent again when its packet is lost: taken by
 *        the write, it is ngtcp2's, in flight until its loss is told, and ours agrees (before the reorder it stayed
 *        queued and was written again under the same id, two of it in flight). What a program sees either way: a
 *        DATAGRAM whose send threw is never given, and none is given twice.
 */
TEST(QuicNativeAllocFailure, EveryAllocationOfAConnectedDatagramThatFailsGivesItOnceAtMost) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0, taken_past_a_failure = 0;
    std::size_t n = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        pair.with_datagrams();
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        ASSERT_TRUE(pair.unpaced()) << "the client's pacing never ended";
        const std::string token   = "datagram-" + std::to_string(n);
        const auto        written = pair.client->current_stats().packets_sent;
        arm(n);
        bool threw = false;
        try {
            pair.client->send_datagram(0, bytes_of(token));
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        if (!disarm()) { // the send made no n-th allocation: the end, when it wrote its packet
            EXPECT_GT(pair.client->current_stats().packets_sent, written) << "the last send wrote nothing: allocations were left out";
            break;
        }
        const std::string sentinel = "after-" + std::to_string(n);
        try {
            pair.client->send_datagram(0, bytes_of(sentinel));
        } catch (std::exception const &) {
            // a connection a failed callback is ending refuses it: the wait ends at its close
        }
        pair.until(sentinel);
        const auto copies = std::count(pair.datagrams.begin(), pair.datagrams.end(), token);
        EXPECT_LE(copies, 1) << "allocation " << n << ": the DATAGRAM was given twice";
        if (threw) {
            ++refused;
            EXPECT_EQ(copies, 0) << "allocation " << n << ": a DATAGRAM whose send threw was given";
        } else if (!pair.closed) {
            ++taken_past_a_failure;
        }
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the send's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation refused the DATAGRAM: the sweep proves nothing";
    EXPECT_GE(taken_past_a_failure, 1u) << "no allocation failed after the DATAGRAM was taken: the drain's failure was never reached";
}

/**
 * @test A queued native DATAGRAM that an allocation refused counts nothing
 * @brief Huly QB-1283: a DATAGRAM was counted before it was queued -- its bytes and its frame -- and a
 *        queue that could not take it (an allocation) left them counted for ever: with the frame limit reached, every
 *        later DATAGRAM overflowed. The queue allocates when it needs a block -- MSVC's at every push, libstdc++'s at
 *        the 16th of a fresh queue (libc++'s at the first: there the sweep reaches only the payload's copy) -- so the
 *        sweep fails each allocation of the 16th send; after a refused one, the 17th is queued.
 */
TEST(QuicNativeAllocFailure, AQueuedDatagramThatAnAllocationRefusedCountsNothing) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    const std::string payload = "four";
    std::size_t       refused = 0;
    std::size_t       n       = 1;
    for (; n < kBound; ++n) {
        auto                   backend = qb::io::quic::make_native_backend();
        qb::io::quic::settings settings;
        settings.enable_datagrams            = true;
        settings.max_datagram_frame_size     = 1200;
        settings.max_pending_datagram_frames = 16; // the 15 queued, then one: a frame counted and never queued leaves none
        settings.max_pending_datagram_bytes  = 1024;
        backend->configure(settings);
        for (int queued = 0; queued < 15; ++queued)
            backend->send_datagram(0, bytes_of(payload));
        arm(n);
        bool threw = false;
        try {
            backend->send_datagram(0, bytes_of(payload));
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        if (!disarm())
            break; // the send made no n-th allocation: every one of them failed once
        if (!threw)
            continue; // the failure was not the send's own (a log line, say): taken
        ++refused;
        backend->send_datagram(0, bytes_of(payload));
        EXPECT_TRUE(backend->drain_events().empty()) << "allocation " << n << ": the refused DATAGRAM was counted, and the next one overflowed";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the send's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the send refused it: the sweep proves nothing";
}

/// Records the delivery order without allocating in a handler. A refusal by a handler
/// is different from one before dispatch. That delivery has already happened.
class BatchReceiver : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::array<int, 6> order{};
    std::size_t        count      = 0;
    bool               intact     = true;
    bool               throw_once = false;

    void
    record(int id, std::string const &text, std::size_t size, char value) {
        if (count < order.size())
            order[count] = id;
        ++count;
        if (text.size() != size || text.find_first_not_of(value) != std::string::npos)
            intact = false;
    }

    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        record(static_cast<int>(ev.connection_id), ev.negotiated_alpn, 40, 'a');
        if (std::exchange(throw_once, false))
            throw std::bad_alloc{};
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        record(-static_cast<int>(ev.connection_id), ev.reason_phrase, 200, 'r');
    }
};

/**
 * @test Every event in a batch reaches its handler once, with its text, across a refused allocation.
 * @brief A server registers three peers and gets their closes in the same drain. A client gets its own close.
 *        Retrying a failed registration must neither replay preceding events nor discard the tail.
 */
TEST(QuicNativeAllocFailure, ARefusedAllocationKeepsEveryEventOfTheBatch) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    using kind = qb::io::quic::backend_event::kind;
    for (bool server : {false, true}) {
        SCOPED_TRACE(server ? "server" : "client");
        const std::array<int, 6> expected = server ? std::array<int, 6>{5, 6, 7, -5, -6, -7} : std::array<int, 6>{};
        std::size_t              n        = 0;
        for (; n < kBound; ++n) {
            SCOPED_TRACE(n);
            auto          fake = std::make_unique<qb::io::test::FakeQuicBackend>();
            auto         *raw  = fake.get();
            BatchReceiver ep{std::move(fake)};
            if (server) {
                ASSERT_TRUE(ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, {}, {}));
            } else {
                ASSERT_TRUE(ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            }
            const auto peers = server ? 3u : 1u;
            for (unsigned i = 0; i < peers; ++i)
                raw->queued_events.push_back({kind::connected, server ? 5u + i : 0u, 0, 0, std::string(40, 'a'), {}});
            for (unsigned i = 0; i < peers; ++i)
                raw->queued_events.push_back({kind::connection_closed, server ? 5u + i : 0u, 0, 7, std::string(200, 'r'), {}});
            ep.throw_once = n == 0;
            if (n)
                arm(n);
            bool threw = false;
            try {
                ep.poll();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            const bool hit = n && disarm();
            if (!n) {
                EXPECT_TRUE(threw);
            }
            ep.poll();
            ep.poll();
            EXPECT_EQ(ep.count, 2u * peers);
            EXPECT_EQ(ep.order, expected);
            EXPECT_TRUE(ep.intact);
            EXPECT_EQ(ep.current_state(), server ? BatchReceiver::state::listening : BatchReceiver::state::closed);
            if (n && !hit)
                break;
        }
        EXPECT_LT(n, kBound);
        if (server) {
            EXPECT_GT(n, 1u) << "did not reach peer registration";
        }
    }
}

/**
 * @test Datagrams queued before a packet drain failed leave at the next writable event.
 * @brief With a budget of one packet, the first drain leaves one queued. Fail each allocation
 *        while the second batch joins it. The loop alone must deliver both batches, in order.
 *        Repeat on close, whose second drain and last write must leave nothing behind.
 */
TEST(QuicNativeAllocFailure, DatagramsQueuedBeforeAPacketDrainFailedLeaveAtTheNextWritableEvent) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init(AF_INET));
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer.set_nonblocking(true), 0);
    qb::io::endpoint to;
    to.as_in("127.0.0.1", peer.local_endpoint().port());
    for (bool closing : {false, true}) {
        SCOPED_TRACE(closing ? "close" : "poll");
        std::size_t refused = 0;
        std::size_t n       = 1;
        for (; n < kBound; ++n) {
            SCOPED_TRACE(n);
            auto                   fake = std::make_unique<qb::io::test::FakeQuicBackend>();
            auto *const            raw  = fake.get();
            qb::io::quic::settings settings;
            settings.udp_tx_batch_size = 1;
            qb::io::async::quic::endpoint endpoint{std::move(fake), settings};
            ASSERT_TRUE(endpoint.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
            const auto queue = [&](int i) {
                qb::io::quic::packet pkt;
                pkt.remote = to;
                pkt.payload.assign(16, static_cast<std::byte>(i));
                raw->queued_packets.push_back(std::move(pkt));
            };
            queue(0);
            queue(1);
            endpoint.poll();
            constexpr int packets = 42;
            for (int i = 2; i < packets; ++i)
                queue(i);
            arm(n);
            bool threw = false;
            try {
                if (closing)
                    endpoint.close();
                else
                    endpoint.poll();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            const bool hit = disarm();
            if (threw)
                ++refused;
            if (closing) {
                // Storage comes first. If that failed, only the retry reached the backend.
                EXPECT_EQ(raw->drain_packets_calls - raw->packet_drains_at_close, 1);
                EXPECT_TRUE(raw->queued_packets.empty());
            }
            int        received = 0;
            const auto collect  = [&] {
                std::array<char, 64> buffer{};
                qb::io::endpoint     from;
                while (peer.read(buffer.data(), buffer.size(), from) > 0) {
                    EXPECT_EQ(static_cast<unsigned char>(buffer[0]), received);
                    ++received;
                }
            };
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            // A pass writes one datagram: a least number of them whatever the clock says, a thread stopped here losing the time alone.
            for (int passes = 0; received < packets && (passes < 4 * packets || std::chrono::steady_clock::now() < deadline); ++passes) {
                qb::io::async::run(EVRUN_ONCE | EVRUN_NOWAIT);
                collect();
            }
            EXPECT_EQ(received, packets);
            if (!closing)
                endpoint.poll();
            collect();
            ASSERT_EQ(received, packets);
            if (!hit)
                break;
        }
        EXPECT_LT(n, kBound);
        EXPECT_GE(refused, 1u) << "no allocation refused the second batch";
    }
}

/**
 * @test A drain that failed leaves its attempt due
 * @brief Huly QB-1283: the native drain consumed its due attempt on entry and left it consumed when it
 *        threw -- a failure before its first packet left wants_write() false: no writable event was asked, and nothing
 *        but a datagram or ngtcp2's expiry -- the idle one on an idle connection -- tried again. A send whose own drain
 *        failed, then a drain that failed: the attempt is still due.
 */
TEST(QuicNativeAllocFailure, ADrainThatFailedLeavesItsAttemptDue) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    const std::string payload(4000, 'p'); // several packets
    std::size_t       failed_drains = 0;
    std::size_t       n             = 1;
    for (; n < kBound; ++n) { // the send's allocations
        bool        send_reached = true;
        std::size_t m            = 1;
        for (; m < kBound; ++m) { // the drain's
            quic_native_alloc_failure_test::Pair pair;
            ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
            const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
            arm(n);
            try {
                pair.client->send_stream_data(0, stream, bytes_of(payload), false);
            } catch (std::bad_alloc const &) {
            }
            if (!disarm()) {
                send_reached = false;
                break;
            }
            // Past its pacing: drained at once after the send, the next packet was paced out -- the drain built
            // nothing, made no allocation, and the sweep proved nothing one run in seven (Huly QB-1283). The
            // pacer's instant is the client's next timeout (ngtcp2's expiry holds it): waited for when it is near -- a
            // fixed 2 ms fell short of it after a handshake the scheduler slowed; a loss or
            // acknowledgement timer, farther, is not.
            if (const auto due = pair.client->next_timeout(); due < std::chrono::steady_clock::now() + std::chrono::milliseconds(20))
                std::this_thread::sleep_until(due);
            // That timeout is ngtcp2's EARLIEST timer, and the pacer's instant is only one of them: an earlier one
            // already due returns that wait at once with the pacer still holding, and an instant farther than 20 ms is
            // not waited for. A drain that then made no allocation at all built nothing, and ended this send's sweep in
            // silence -- measured on Linux: the first drain of 8 pairs of 3000, in 200 runs. Such a
            // drain is made again in the same pair at the client's next timeout -- or 100 us on, while that one stays
            // due: on_timeout() would take it and write the packets itself, unarmed --, for kHang at most; a pair in
            // which no drain built anything by then is said, by name.
            // A drain made AGAIN ends the sweep as a first attempt does: one that built less at that later timer would
            // read as "no m-th allocation", and end this send's sweep before the drain's last allocation,
            // in silence. It does not build less -- measured on Linux, with every pair whose drain made again said
            // the sweep's end made once more until a first attempt spoke: 7 such drains in 300 runs, 67 in 320 runs
            // made eight at once, 14 906 in 200 runs with the wait above taken out, and each had made the 2
            // allocations a first attempt makes there; the first attempt heard after it said the same end, but 3 of
            // 7 956 that reached a third allocation -- all at send allocation 4. What varies is the drain of a send
            // that was TAKEN (allocations 4 and 5), made again or not: 2 allocations, or 3 and 4 in a few pairs of a
            // hundred (3 and 4 sweeps of 300; 18 and 25 of 320 under load), a run then counting 11 or 12 failed drains.
            const auto  give_up = std::chrono::steady_clock::now() + kHang;
            bool        threw   = false;
            std::size_t left    = 0; // of the drain's armed count: m when the drain made no allocation at all
            for (;;) {
                arm(m);
                threw = false;
                try {
                    static_cast<void>(pair.client->drain_packets());
                } catch (std::bad_alloc const &) {
                    threw = true;
                }
                left = quic_native_alloc_failure_test::pause();
                if (left != m)
                    break; // it built something: its m-th allocation reached (none left), or fewer made
                const auto now = std::chrono::steady_clock::now();
                if (now >= give_up)
                    break;
                std::this_thread::sleep_until(std::min(give_up, std::max(pair.client->next_timeout(), now + std::chrono::microseconds(100))));
            }
            if (!disarm()) { // the drain made no m-th allocation: the sweep's end, when it made some
                EXPECT_NE(left, m) << "send allocation " << n << ", drain allocation " << m
                                   << ": no drain built anything in 30 s, made again at each of the client's timeouts -- the sweep "
                                      "could not drive this send";
                break;
            }
            if (!threw)
                continue;
            ++failed_drains;
            EXPECT_TRUE(pair.client->wants_write())
                << "send allocation " << n << ", drain allocation " << m << ": a drain that failed left its attempt not due";
        }
        ASSERT_LT(m, kBound) << "the sweep never reached the drain's last allocation";
        if (!send_reached)
            break;
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the send's last allocation";
    EXPECT_GE(failed_drains, 1u) << "no drain failed: the sweep proves nothing";
}

namespace quic_native_alloc_failure_test {

/// How many closes of connection 0 -- a client's connection, a server's listener -- the events tell.
inline std::size_t
own_closes(std::vector<qb::io::quic::backend_event> const &events) {
    return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [](qb::io::quic::backend_event const &event) {
        return event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id == 0;
    }));
}

} // namespace quic_native_alloc_failure_test

/**
 * @test A close that failed tells its close once, at once when it can
 * @brief Huly QB-1283: the close event was marked queued before its push -- a push that failed left it
 *        marked and never queued, told by no later close --; a client's close() that failed building its
 *        CONNECTION_CLOSE queued no close at all; a server's close() that failed at one of its connections left the
 *        rest open and its listener's close unqueued. Every allocation of the close swept: the close is told exactly
 *        once across it and one more close, and at once by every close whose failure was not its own queueing.
 */
TEST(QuicNativeAllocFailure, ACloseThatFailedTellsItsCloseOnceAtOnceWhenItCan) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    using quic_native_alloc_failure_test::own_closes;
    for (const bool server : {false, true}) {
        SCOPED_TRACE(server ? "a server's close" : "a client's close");
        std::size_t refused = 0, told_at_once = 0, written = 0;
        std::size_t n = 1;
        for (; n < kBound; ++n) {
            quic_native_alloc_failure_test::Pair pair;
            ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
            auto &side = server ? *pair.server : *pair.client;
            static_cast<void>(side.drain_events());
            arm(n);
            bool threw = false;
            try {
                side.close(0, {});
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            if (!disarm())
                break; // the close made no n-th allocation
            if (!threw)
                continue;
            ++refused;
            written += !side.drain_packets().empty(); // its CONNECTION_CLOSE
            const auto at_once = own_closes(side.drain_events());
            side.close(0, {}); // the program's next close
            const auto later = own_closes(side.drain_events());
            EXPECT_EQ(at_once + later, 1u) << "allocation " << n << ": the close was told " << at_once + later << " times";
            told_at_once += at_once;
        }
        ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
        EXPECT_GE(refused, 1u) << "no allocation of the close failed it: the sweep proves nothing";
        // At once every time: whatever failed -- its record, its CONNECTION_CLOSE, a connection's -- the close goes on
        // and is queued.
        EXPECT_EQ(told_at_once, refused) << "a close that failed was told only by the next close";
        // Written but for a failure of its own packet -- its payload, its push: one whose record failed closes all the
        // same (made first and thrown, nothing was written).
        if (!server) {
            EXPECT_GE(written + 2, refused) << "a close whose record could not be made wrote no CONNECTION_CLOSE";
        }
    }
}

// An application close whose code is past QUIC's varint goes as 0 on the wire, and is told 0 -- also when its event
// could not be made before the write and is made again after it (`queue_close_after()`'s own code): told == written,
// whichever path makes the event (Huly QB-1284, the seam).
TEST(QuicNativeAllocFailure, AnApplicationCloseWhoseEventIsMadeAfterItsWriteTellsTheCodeWritten) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    constexpr std::uint64_t past_the_varint = (std::uint64_t{1} << 62) + 5;
    for (const bool server : {false, true}) {
        SCOPED_TRACE(server ? "a server's close" : "a client's close");
        std::size_t told = 0;
        std::size_t n    = 1;
        for (; n < kBound; ++n) {
            quic_native_alloc_failure_test::Pair pair;
            ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
            auto &side = server ? *pair.server : *pair.client;
            static_cast<void>(side.drain_events());
            arm(n);
            try {
                side.close(past_the_varint, {});
            } catch (std::bad_alloc const &) {
            }
            if (!disarm())
                break; // the close made no n-th allocation
            const auto events = side.drain_events();
            // A client's frame left when its peer reads a close (Huly QB-1284): its space is the application's, else none
            // -- no frame, no code exchanged. A server's connection 0 tells the application's space (its peers' frames).
            bool frame_left = server;
            if (!server) {
                qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
                for (auto const &event : pair.server->drain_events())
                    frame_left = frame_left || event.type == qb::io::quic::backend_event::kind::connection_closed;
            }
            for (auto const &event : events) {
                if (event.type != qb::io::quic::backend_event::kind::connection_closed
                    || event.connection_id != (server ? 0u : event.connection_id))
                    continue;
                ++told;
                EXPECT_EQ(event.error_code, 0u) << "allocation " << n << ": a code past the varint told as passed";
                EXPECT_EQ(event.code_space,
                          frame_left ? qb::io::quic::close_code_space::local_application : qb::io::quic::close_code_space::none)
                    << "allocation " << n << ": this side's application close, its event made before, after or kept, "
                    << (frame_left ? "its frame left: the application's space" : "no frame left: no space");
            }
        }
        ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
        EXPECT_GE(told, 1u) << "no close was told: the sweep proves nothing";
    }
}

namespace quic_native_alloc_failure_test {

/// How many closes the events tell for `why`.
inline std::size_t
closes_for(std::vector<qb::io::quic::backend_event> const &events, qb::io::quic::disconnect_reason why) {
    return static_cast<std::size_t>(std::count_if(events.begin(), events.end(), [why](qb::io::quic::backend_event const &event) {
        return event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_reason == why;
    }));
}

/// A native server and two clients, connected in memory; what the server writes goes to the client it is for.
struct Trio {
    std::unique_ptr<qb::io::quic::backend>                server = qb::io::quic::make_native_backend();
    std::array<std::unique_ptr<qb::io::quic::backend>, 2> clients{qb::io::quic::make_native_backend(), qb::io::quic::make_native_backend()};
    std::array<qb::io::endpoint, 2>                       at{qb::io::endpoint{"127.0.0.1", 54321}, qb::io::endpoint{"127.0.0.1", 54322}};

    qb::io::test::stop_witness stops; ///< of this thread, from the making of the pair

    /// What the server wrote, given to the client it was written to.
    void
    from_server() {
        for (auto &packet : server->drain_packets()) {
            for (std::size_t i = 0; i < clients.size(); ++i) {
                if (packet.remote.port() != at[i].port())
                    continue;
                qb::io::quic::packet_view view{
                    packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}
                };
                clients[i]->on_udp_datagram(view);
            }
        }
    }

    bool
    connect() {
        const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
        server_tls.private_key_file = qb::io::test::ssl_resource_path("key.pem");
        server->start_server(server_endpoint, {"h3"}, server_tls);
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        for (std::size_t i = 0; i < clients.size(); ++i)
            clients[i]->start_client(at[i], server_endpoint, {"h3"}, client_tls);
        std::array<bool, 2> connected{};
        std::size_t         server_connected = 0;
        bool                ended            = false; // a side was told a close: one of the handshakes never ends
        const auto          deadline         = std::chrono::steady_clock::now() + kHang;
        while (!ended && (!connected[0] || !connected[1] || server_connected < 2) && std::chrono::steady_clock::now() < deadline) {
            stops.look();
            const auto now = std::chrono::steady_clock::now();
            for (auto *const side : {server.get(), clients[0].get(), clients[1].get()})
                if (side->next_timeout() <= now)
                    side->on_timeout(now);
            for (auto &client : clients)
                qb::io::test::deliver_quic_packets(*client, *server);
            from_server();
            for (std::size_t i = 0; i < clients.size(); ++i)
                for (auto const &event : clients[i]->drain_events()) {
                    connected[i] = connected[i] || event.type == qb::io::quic::backend_event::kind::connected;
                    ended |= event.type == qb::io::quic::backend_event::kind::connection_closed;
                }
            for (auto const &event : server->drain_events()) {
                server_connected += event.type == qb::io::quic::backend_event::kind::connected;
                ended |= event.type == qb::io::quic::backend_event::kind::connection_closed;
            }
        }
        return connected[0] && connected[1] && server_connected == 2;
    }
};

} // namespace quic_native_alloc_failure_test

/**
 * @test A queue limit's close that an allocation failed is told once, with its reason
 * @brief Huly QB-1283: a connection was once marked closing as soon as ngtcp2 wrote its CONNECTION_CLOSE
 *        -- and the send-limit closes, as write_connection_close(), queued their close after that write: an allocation
 *        that failed at its packet left the connection closing with no close queued, every later close returning at the
 *        mark. Told only by the peer's next datagram, as a close it received, or by the idle timeout. Every allocation
 *        of the limit's close swept: told once across it and the program's next send, with its own reason.
 */
TEST(QuicNativeAllocFailure, AQueueLimitsCloseThatAnAllocationFailedIsToldOnceWithItsReason) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    using quic_native_alloc_failure_test::closes_for;
    const std::string chunk(100, 'q');
    std::size_t       refused = 0, told_at_once = 0;
    std::size_t       n = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        qb::io::quic::settings               settings;
        settings.max_pending_stream_frames = 1; // the first chunk, not acknowledged, fills it
        pair.client->configure(settings);
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
        pair.client->send_stream_data(0, stream, bytes_of(chunk), false);
        static_cast<void>(pair.client->drain_events());
        arm(n);
        bool threw = false;
        try {
            pair.client->send_stream_data(0, stream, bytes_of(chunk), false);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        if (!disarm())
            break; // the limit's close made no n-th allocation
        if (!threw)
            continue;
        ++refused;
        const auto at_once = closes_for(pair.client->drain_events(), qb::io::quic::disconnect_reason::buffer_overflow);
        pair.client->send_stream_data(0, stream, bytes_of(chunk), false); // the program's next send
        const auto later = closes_for(pair.client->drain_events(), qb::io::quic::disconnect_reason::buffer_overflow);
        EXPECT_EQ(at_once + later, 1u) << "allocation " << n << ": the limit's close was told " << at_once + later << " times";
        told_at_once += at_once;
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the limit's close failed it: the sweep proves nothing";
    // At once every time: a record that could not be made is made again once the close is written.
    EXPECT_EQ(told_at_once, refused) << "a limit's close that failed was told only by the next send";
}

/**
 * @test A server's close that failed at one connection closes the other at once
 * @brief Huly QB-1283: the server close sweep had one connection -- a close that stopped at the
 *        connection whose close failed was not witnessed. Two connections, every allocation of the server's close
 *        swept: whenever the close told anything, a client got its CONNECTION_CLOSE at once.
 */
TEST(QuicNativeAllocFailure, AServersCloseThatFailedAtOneConnectionClosesTheOtherAtOnce) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0;
    std::size_t n       = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Trio trio;
        ASSERT_TRUE(trio.connect()) << "the in-memory handshakes did not complete";
        static_cast<void>(trio.server->drain_events());
        for (auto &client : trio.clients)
            static_cast<void>(client->drain_events());
        arm(n);
        bool threw = false;
        try {
            trio.server->close(0, {});
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        if (!disarm())
            break; // the close made no n-th allocation
        if (!threw)
            continue;
        ++refused;
        static_cast<void>(trio.server->drain_events());
        trio.from_server();
        std::size_t clients_closed = 0;
        for (auto &client : trio.clients)
            for (auto const &event : client->drain_events())
                clients_closed += event.type == qb::io::quic::backend_event::kind::connection_closed;
        // At most the connection whose own CONNECTION_CLOSE failed is left unclosed -- the listener's record failing
        // included: made first and thrown, it left every connection open.
        EXPECT_GE(clients_closed, trio.clients.size() - 1) << "allocation " << n << ": the close stopped where its failure was";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the server's close failed it: the sweep proves nothing";
}

/**
 * @test A server's events that an allocation refused are given again, whole
 * @brief Huly QB-1283: the server pushed a connection's events one by one -- a push that failed lost the
 *        rest of them: received bytes, a close. Room is made for all of them first, and a failure gives them back.
 */
TEST(QuicNativeAllocFailure, AServersEventsThatAnAllocationRefusedAreGivenAgainWhole) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    const std::string payload(500, 'e'); // one packet -- a drain writes about one, paced --: its stream's start and its data
    std::size_t       refused = 0;
    std::size_t       n       = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        static_cast<void>(pair.server->drain_events());
        const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
        pair.client->send_stream_data(0, stream, bytes_of(payload), false);
        // Its data leaves before its close: a write the pacer holds waits for the client's timer, and a close discards
        // what was not written -- the server received the close alone then (red on macOS once: this case's own
        // precondition, never the drain's). The server opens the stream as its one STREAM frame arrives, read without
        // draining an event. That says a first frame arrived, not that the 500 octets did -- and here
        // the first frame is the whole payload: ngtcp2 writes a stream's data up to the room its packet has, a packet
        // of 1200 octets, and the 500 leave in one write beside what else that packet carries. Nothing in the backend's
        // public surface says more exactly that they left: it counts packets and their octets, never a stream's, and a
        // count of the client's octets cannot tell 500 of data from a packet of anything else. Were the payload ever
        // split, `received` would be short below: the assertion made in every iteration red, by name -- a false red,
        // never a green that proved less.
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (pair.server->current_stats().active_streams == 0 && std::chrono::steady_clock::now() < deadline) {
            const auto now = std::chrono::steady_clock::now();
            if (pair.client->next_timeout() <= now)
                pair.client->on_timeout(now);
            qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
        }
        ASSERT_EQ(pair.server->current_stats().active_streams, 1u) << "allocation " << n << ": the client's data never reached the server";
        pair.client->close(0, {}); // its close too: the room for the closes recorded is made
        qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
        arm(n);
        bool                                     threw = false;
        std::vector<qb::io::quic::backend_event> given; // what the drain gave, when it did not fail
        try {
            given = pair.server->drain_events();
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool reached = disarm(); // false: the drain made no n-th allocation, the sweep's last iteration
        if (threw) {
            ++refused;
            given = pair.server->drain_events(); // given again, whole
        }
        // The data and the close in every iteration: a drain that did not fail gave them too.
        std::string received;
        std::size_t closes = 0;
        for (auto const &event : given) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data)
                received.append(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
            closes += event.type == qb::io::quic::backend_event::kind::connection_closed && event.connection_id != 0;
        }
        EXPECT_EQ(received, payload) << "allocation " << n
                                     << (threw ? ": a drain that failed lost what its connection had queued"
                                               : ": a drain gave less than its connection had queued");
        EXPECT_EQ(closes, 1u) << "allocation " << n << ": the connection's close was told " << closes << " times";
        static_cast<void>(pair.server->drain_events()); // the closed connection retired
        EXPECT_EQ(pair.server->current_stats().active_connections, 0u)
            << "allocation " << n << ": a closed connection stayed among the server's";
        if (!reached)
            break;
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the drain's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the server's drain failed it: the sweep proves nothing";
}

/**
 * @test The connections a refused drain listed closed are there while the next one's closes are told
 * @brief Huly QB-1284: a server's connection is let go by the drain of events after the one that told its close, and
 *        takes a stream until then, inert. A drain refused memory at a later connection had listed the first one closed
 *        and told nothing: the next drain let it go, then told its close, and a handler that opened a stream on it got
 *        an exception. Two clients closed at once, every allocation of the server's drain refused in turn: at each close
 *        told, as at one no allocation was refused before, the connection opens a stream; after the next drain it is gone.
 */
TEST(QuicNativeAllocFailure, TheConnectionsARefusedDrainListedClosedAreThereWhileTheirClosesAreTold) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0;
    std::size_t n       = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Trio trio;
        ASSERT_TRUE(trio.connect()) << "the in-memory handshakes did not complete";
        static_cast<void>(trio.server->drain_events());
        for (auto &client : trio.clients) {
            client->close(0, {});
            qb::io::test::deliver_quic_packets(*client, *trio.server);
        }
        std::vector<qb::io::quic::backend_event> given;
        bool                                     threw = false;
        arm(n);
        try {
            given = trio.server->drain_events();
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool reached = disarm();
        if (threw) {
            ++refused;
            given = trio.server->drain_events();
        }
        std::vector<std::uint64_t> closed;
        for (auto const &event : given) {
            if (event.type != qb::io::quic::backend_event::kind::connection_closed || event.connection_id == 0)
                continue;
            closed.push_back(event.connection_id);
            EXPECT_NO_THROW(static_cast<void>(trio.server->open_stream(event.connection_id, qb::io::quic::stream_direction::bidirectional)))
                << "allocation " << n << (threw ? " refused" : " not reached") << ": connection " << event.connection_id
                << " was let go before its close was told";
        }
        EXPECT_EQ(closed.size(), trio.clients.size()) << "allocation " << n << ": a close was not told once";
        EXPECT_EQ(trio.server->current_stats().active_connections, 0u) << "allocation " << n;
        EXPECT_TRUE(trio.server->drain_events().empty()) << "allocation " << n << ": something was told after the closes";
        for (auto const id : closed)
            EXPECT_THROW(static_cast<void>(trio.server->open_stream(id, qb::io::quic::stream_direction::bidirectional)), std::runtime_error)
                << "allocation " << n << ": connection " << id << " was kept after its close was told";
        if (!reached)
            break;
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the drain's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the server's drain failed it: the sweep proves nothing";
}

/**
 * @test Every connection id a server has given its client routes to its connection, whichever allocation was refused
 * @brief Huly QB-1284: the drain that writes a server's announcement of an id -- its client may use it at once, RFC 9000
 *        section 5.1.1, and OpenSSL's does -- enters that id in the listener's index. Refused memory there, once the
 *        connection's packets were taken, the next drain sent the announcement and indexed nothing: a client that took
 *        the new id was dropped in silence until its connection was next served. Every allocation of the server's drains
 *        of a handshake refused in turn, the drain made again: a datagram to each id the connection has is read by it --
 *        the new ones first, a datagram to a known one being a service --, and the handshake completes. And the same
 *        with the connection closed there: it leaves no id behind it in the index (the server's oracle reads it). A
 *        client that takes eight ids is given seven in one drain: refused in the middle of them, none or all are in.
 */
TEST(QuicNativeAllocFailure, EveryConnectionIdAServerGaveRoutesWhicheverAllocationIsRefused) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    constexpr std::uint64_t connection = 1; // the first a server accepts
    struct eight_ids {
        eight_ids() {
            qb::io::quic::test::take_connection_ids(8);
        }
        ~eight_ids() {
            qb::io::quic::test::take_connection_ids(0);
        }
    } const taken;
    for (const bool closed_there : {false, true}) {
        SCOPED_TRACE(closed_there ? "the connection closed after the refused drain" : "the refused drain made again");
        std::size_t refused = 0; // drains refused as they indexed ids they had not indexed before
        std::size_t n       = 1;
        for (int unreached = 0; unreached < 3 && n < kBound; ++n) { // a paced handshake drains once more or less than the one before
            SCOPED_TRACE("allocation " + std::to_string(n));
            quic_native_alloc_failure_test::Pair pair;
            pair.start();
            std::set<std::string> known;
            bool                  client_connected = false, server_connected = false, closed = false;
            arm(n);
            auto       left    = quic_native_alloc_failure_test::pause(); // the server's drains of packets alone are counted
            const auto give_up = std::chrono::steady_clock::now() + kHang;
            while (!closed && (!client_connected || !server_connected) && std::chrono::steady_clock::now() < give_up) {
                if (const auto now = std::chrono::steady_clock::now(); pair.client->next_timeout() <= now)
                    pair.client->on_timeout(now);
                qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
                for (auto const &event : pair.server->drain_events())
                    server_connected |= event.type == qb::io::quic::backend_event::kind::connected;
                // The server's timer after what it read, right before the drain: it may write the announcement itself, and a read in between
                // would index the ids, its allocations uncounted.
                if (const auto now = std::chrono::steady_clock::now(); pair.server->next_timeout() <= now)
                    pair.server->on_timeout(now);
                std::vector<qb::io::quic::packet> flight;
                bool                              threw = false;
                quic_native_alloc_failure_test::resume(left);
                try {
                    flight = pair.server->drain_packets();
                } catch (std::bad_alloc const &) {
                    threw = true;
                }
                left = quic_native_alloc_failure_test::pause();
                refused += threw && qb::io::quic::test::connection_ids(*pair.server, connection).size() > known.size() ? 1 : 0;
                if (threw && closed_there) {
                    pair.server->close_connection(connection, 0, {});
                    static_cast<void>(pair.server->drain_events()); // told
                    static_cast<void>(pair.server->drain_events()); // let go, its ids with it
                    EXPECT_EQ(pair.server->current_stats().active_connections, 0u);
                    closed = true;
                    continue;
                }
                if (threw) {
                    // What the refused drain left to announce is among them. The next one is given a time at which no connection is
                    // due: its pacing instant, microseconds away, made it one to serve on a fast host, and hid what is held here.
                    auto ids = qb::io::quic::test::connection_ids(*pair.server, connection);
                    qb::io::quic::test::give_drain_time(std::chrono::steady_clock::time_point{});
                    flight = pair.server->drain_packets();
                    qb::io::quic::test::give_drain_time(std::nullopt);
                    std::stable_partition(ids.begin(), ids.end(), [&](std::string const &id) { return !known.contains(id); });
                    for (auto const &id : ids) {
                        // A short header to that id, its payload no packet of the connection's: read there, and dropped by it.
                        std::vector<std::byte> datagram(1 + id.size() + 40, std::byte{0x5a});
                        std::transform(id.begin(), id.end(), datagram.begin() + 1, [](char const c) { return static_cast<std::byte>(c); });
                        const auto read = pair.server->current_stats().packets_received;
                        pair.server->on_udp_datagram({pair.client_at, pair.server_at, std::span<const std::byte>{datagram}});
                        EXPECT_EQ(pair.server->current_stats().packets_received, read + 1)
                            << "the drain made again gave " << flight.size() << " packets, and a " << (known.contains(id) ? "known" : "new")
                            << " id of the connection routes to nothing";
                    }
                }
                for (auto const &id : qb::io::quic::test::connection_ids(*pair.server, connection))
                    known.insert(id);
                for (auto const &packet : flight)
                    pair.client->on_udp_datagram({packet.local, packet.remote, std::span<const std::byte>{packet.payload}});
                for (auto const &event : pair.client->drain_events())
                    client_connected |= event.type == qb::io::quic::backend_event::kind::connected;
            }
            unreached = disarm() ? 0 : unreached + 1; // the handshake's drains made no n-th allocation
            if (!closed) {
                EXPECT_TRUE(client_connected && server_connected) << "the handshake did not complete";
                EXPECT_GE(known.size(), 3u) << "the server did not give its client several ids at once: the case proves nothing";
            }
        }
        EXPECT_LT(n, kBound) << "the sweep never reached the drains' last allocation";
        EXPECT_GE(refused, 2u) << "no drain was refused as it indexed the ids: the sweep proves nothing";
    }
}

/**
 * @test A stream parked for credit that an allocation refused keeps its bytes, in order
 * @brief Huly QB-1283: the chunks of a stream its peer's credit stopped were moved one by one into their
 *        parked list -- a push that failed left moved-from chunks in the writer's queue (the first one half sent: a
 *        length below zero, written from no data), and the first push failing (libc++, MSVC) left an empty list that
 *        later sends joined ahead of the stream's older chunks. The congestion window filled first with DATAGRAMs not
 *        yet acknowledged, the chunks wait in the writer's queue -- a small send leaves at once, and only the
 *        twenty-first was parked, alone --; every allocation of the client's drains and timeouts swept while the
 *        acknowledgements open the window, until the stream is stopped by the credit -- the drain that parks twenty
 *        chunks, the first one half sent --, then a later send: the peer gets every byte, in order.
 */
TEST(QuicNativeAllocFailure, AStreamParkedForCreditThatAnAllocationRefusedKeepsItsBytesInOrder) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    using quic_native_alloc_failure_test::pause;
    using quic_native_alloc_failure_test::resume;
    constexpr std::size_t    window = 2050; // twenty chunks and a half
    std::vector<std::string> chunks;
    std::string              sent;
    for (int i = 0; i < 40; ++i) {
        std::string chunk = "chunk-" + std::to_string(100 + i) + "-";
        chunk.resize(100, static_cast<char>('a' + i % 26));
        sent += chunk;
        chunks.push_back(std::move(chunk));
    }
    const std::string sentinel = "the-end";
    const std::string later    = "sent-right-after-a-failure";
    std::size_t       failed   = 0;
    std::size_t       n        = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        qb::io::quic::settings               settings;
        settings.enable_datagrams        = true;
        settings.max_datagram_frame_size = 1200;
        pair.client->configure(settings);
        settings.max_stream_data_bidi_remote = window;
        pair.server->configure(settings);
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        // The congestion window filled with DATAGRAMs the server is not given yet: nothing more leaves until it
        // acknowledges.
        std::vector<qb::io::quic::packet> held;
        const std::string                 filler(1000, 'd');
        const auto                        fill = std::chrono::steady_clock::now() + kHang;
        while (pair.client->current_stats().bytes_in_flight < pair.client->current_stats().congestion_window
               && std::chrono::steady_clock::now() < fill) {
            pair.client->send_datagram(0, bytes_of(filler));
            for (auto &packet : pair.client->drain_packets())
                held.push_back(std::move(packet));
            std::this_thread::sleep_for(std::chrono::microseconds(200)); // past its pacing
        }
        ASSERT_GE(pair.client->current_stats().bytes_in_flight, pair.client->current_stats().congestion_window)
            << "the congestion window never filled";
        const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
        for (auto const &chunk : chunks) // the window full: every one waits in the writer's queue
            pair.client->send_stream_data(0, stream, bytes_of(chunk), false);
        for (auto &packet : held) { // given now: the server acknowledges them in the phase below
            qb::io::quic::packet_view view{
                packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}
            };
            pair.server->on_udp_datagram(view);
        }
        std::string   received;
        std::uint64_t connection = 0;
        bool          followed   = false; // a chunk sent right after the failure: behind every older one
        arm(n);
        std::size_t left   = pause(); // counted only inside the client's calls below
        const auto  phase  = std::chrono::steady_clock::now() + kHang;
        bool        parked = false; // the window's bytes given, and the drain that parks the rest made: the client has no write to make
        while (!parked && std::chrono::steady_clock::now() < phase) {
            std::vector<qb::io::quic::packet> out;
            resume(left);
            try {
                const auto now = std::chrono::steady_clock::now();
                if (pair.client->next_timeout() <= now)
                    pair.client->on_timeout(now);
                out = pair.client->drain_packets();
            } catch (std::bad_alloc const &) {
                ++failed;
                // the armed allocation spent: this send is not swept
                pair.client->send_stream_data(0, stream, bytes_of(later), false);
                followed = true;
            }
            left = pause();
            for (auto &packet : out) {
                qb::io::quic::packet_view view{
                    packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}
                };
                pair.server->on_udp_datagram(view);
            }
            const auto now = std::chrono::steady_clock::now();
            if (pair.server->next_timeout() <= now)
                pair.server->on_timeout(now);
            qb::io::test::deliver_quic_packets(*pair.server, *pair.client);
            for (auto const &event : pair.server->drain_events()) {
                if (event.type != qb::io::quic::backend_event::kind::stream_data)
                    continue;
                received.append(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
                connection = event.connection_id;
            }
            // The drain that parks comes once paced: a pacing instant pending is a deadline within the round trip.
            const std::chrono::microseconds round_trip{pair.client->current_stats().smoothed_rtt_us};
            parked = received.size() >= window && !pair.client->wants_write()
                     && pair.client->next_timeout() > std::chrono::steady_clock::now() + round_trip;
        }
        if (!disarm()) { // the client's calls made no n-th allocation: the end, when they reached the drain that parks
            EXPECT_TRUE(parked) << "the last phase ended before the stream was parked: allocations were left out";
            break;
        }
        // Then the program goes on: the server grants credit as it reads, and a later send comes behind every chunk.
        pair.server->extend_stream_credit(connection, stream, received.size());
        pair.client->send_stream_data(0, stream, bytes_of(sentinel), true);
        bool       closed   = false;
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (received.find(sentinel) == std::string::npos && !closed && std::chrono::steady_clock::now() < deadline) {
            pair.exchange();
            for (auto const &event : pair.server->drain_events()) {
                if (event.type != qb::io::quic::backend_event::kind::stream_data || event.payload.empty())
                    continue;
                received.append(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
                pair.server->extend_stream_credit(event.connection_id, stream, event.payload.size());
            }
            for (auto const &event : pair.client->drain_events())
                closed |= event.type == qb::io::quic::backend_event::kind::connection_closed;
        }
        EXPECT_FALSE(closed) << "allocation " << n << ": the connection closed";
        EXPECT_EQ(received, sent + (followed ? later : std::string{}) + sentinel)
            << "allocation " << n << ": the stream's bytes were lost or reordered";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the client's last allocation";
    EXPECT_GE(failed, 1u) << "no allocation of the client's calls failed: the sweep proves nothing";
}

/**
 * @test A close whose event could not be made is told by the next drain, with its own reason
 * @brief Huly QB-1283: a close whose event cannot be made closes all the same --
 *        its CONNECTION_CLOSE written, the connection closing -- and makes it again; a failure that lasts through both
 *        left the connection closing with no close queued: told only at a handshake timeout's next failure, else by the
 *        peer's next datagram as a close it received, or by the idle expiry. It is kept without allocating, due at
 *        once, and told by the next drain of events with its own reason. A handshake that times out under such a
 *        failure: nothing more written, due at once, told by the drain, then no deadline.
 */
TEST(QuicNativeAllocFailure, ACloseWhoseEventCouldNotBeMadeIsToldByTheNextDrainWithItsOwnReason) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    using quic_native_alloc_failure_test::arm_lasting;
    qb::io::quic::settings settings;
    settings.handshake_timeout = std::chrono::milliseconds(50);
    auto client                = qb::io::quic::make_native_backend();
    client->configure(settings);
    qb::io::quic::tls_config tls;
    tls.server_name = "localhost";
    tls.verify_peer = false;
    client->start_client(qb::io::endpoint{"127.0.0.1", 54335}, qb::io::endpoint{"127.0.0.1", 9}, {"h3"}, tls);
    static_cast<void>(client->drain_packets()); // its Initial, to no one
    const auto due = std::chrono::steady_clock::now() + kHang;
    while (client->next_timeout() > std::chrono::steady_clock::now() && std::chrono::steady_clock::now() < due)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    std::this_thread::sleep_for(std::chrono::milliseconds(60)); // past the handshake timeout, whatever came due first
    arm_lasting(1);                                             // every allocation of this timeout fails
    bool threw = false;
    try {
        client->on_timeout(std::chrono::steady_clock::now());
    } catch (std::bad_alloc const &) {
        threw = true;
    }
    ASSERT_TRUE(disarm()) << "the timeout made no allocation: the case proves nothing";
    ASSERT_TRUE(threw) << "the timeout did not fail";
    EXPECT_TRUE(client->drain_packets().empty()) << "its CONNECTION_CLOSE's packet could not be built: nothing is left";
    EXPECT_LE(client->next_timeout(), std::chrono::steady_clock::now()) << "a close kept without its event waited";
    const auto events = client->drain_events();
    const auto closes = std::count_if(events.begin(), events.end(), [](qb::io::quic::backend_event const &event) {
        return event.type == qb::io::quic::backend_event::kind::connection_closed;
    });
    ASSERT_EQ(closes, 1) << "a close whose event could not be made was not told by the next drain";
    auto const &close = *std::find_if(events.begin(), events.end(), [](qb::io::quic::backend_event const &event) {
        return event.type == qb::io::quic::backend_event::kind::connection_closed;
    });
    EXPECT_EQ(close.text.rfind("QUIC timeout handling failed: ", 0), 0u)
        << "told with another reason than its own: " << close.text; // then ngtcp2's words (QB-1284)
    EXPECT_EQ(close.connection_reason, qb::io::quic::disconnect_reason::transport_error);
    std::cout << "[  SPACE   ] the kept close of a timeout's failure: code " << close.error_code << ", space "
              << static_cast<int>(close.code_space) << '\n';
    EXPECT_EQ(close.error_code, 0u) << "its CONNECTION_CLOSE's packet was not kept: no code left this side";
    EXPECT_EQ(close.code_space, qb::io::quic::close_code_space::none) << "a code no frame carried is in no space";
    EXPECT_EQ(client->next_timeout(), std::chrono::steady_clock::time_point::max()) << "once told, a closed connection kept a deadline";
}

/**
 * @test A read's fatal error closes the connection whatever its close's allocations meet
 * @brief Huly QB-1283: the read path built its reason -- "QUIC packet read failed: " and the error's
 *        number -- before the close: that allocation failing, nothing was written, and ngtcp2 was driven on after it
 *        reported a fatal error. The client of a server that answers its ALPN offer with nothing (the NOACK hook) fails
 *        its read of the server's flight; every allocation of that read swept: its CONNECTION_CLOSE reaches the server
 *        but when its own packet's allocations fail.
 */
TEST(QuicNativeAllocFailure, AReadsFatalErrorClosesTheConnectionWhateverItsClosesAllocationsMeet) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    struct restore_alpn_answer {
        ~restore_alpn_answer() {
            qb::io::quic::test::answer_alpn_with_noack_for_server(false);
        }
    } const restore;
    std::size_t fired = 0, refused_at_the_peer = 0, told_count = 0;
    std::size_t n = 1;
    for (; n < kBound; ++n) {
        std::optional<qb::io::quic::backend_event> told;
        qb::io::quic::test::answer_alpn_with_noack_for_server(true);
        auto                     server = qb::io::quic::make_native_backend();
        auto                     client = qb::io::quic::make_native_backend();
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
        server_tls.private_key_file = qb::io::test::ssl_resource_path("key.pem");
        server->start_server(qb::io::endpoint{"127.0.0.1", 4433}, {"custom-quic"}, server_tls);
        qb::io::quic::tls_config client_tls;
        client_tls.server_name = "localhost";
        client_tls.verify_peer = false;
        client->start_client(qb::io::endpoint{"127.0.0.1", 54337}, qb::io::endpoint{"127.0.0.1", 4433}, {"h3"}, client_tls);
        qb::io::test::deliver_quic_packets(*client, *server); // its Initial: the server answers with its flight
        // The client's reads swept -- the count paused around everything else -- until it fails the handshake: the
        // server's flight comes paced, its EncryptedExtensions (no ALPN) in a later packet than the first.
        arm(n);
        std::size_t left   = quic_native_alloc_failure_test::pause();
        bool        failed = false;
        const auto  until  = std::chrono::steady_clock::now() + kHang;
        while (!failed && std::chrono::steady_clock::now() < until) {
            const auto now = std::chrono::steady_clock::now();
            if (server->next_timeout() <= now)
                server->on_timeout(now);
            for (auto &packet : server->drain_packets()) {
                qb::io::quic::packet_view view{
                    packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}
                };
                quic_native_alloc_failure_test::resume(left);
                try {
                    client->on_udp_datagram(view);
                } catch (std::bad_alloc const &) {
                }
                left = quic_native_alloc_failure_test::pause();
            }
            for (auto const &event : client->drain_events())
                if (event.type == qb::io::quic::backend_event::kind::connection_closed) {
                    failed = true;
                    told   = event;
                }
            if (!failed)
                qb::io::test::deliver_quic_packets(*client, *server);
        }
        if (!disarm()) { // the reads made no n-th allocation: the end, when they met the fatal error
            EXPECT_TRUE(failed) << "the last client never failed its read: allocations were left out";
            break;
        }
        ++fired;
        qb::io::test::deliver_quic_packets(*client, *server); // its CONNECTION_CLOSE
        // a CONNECTION_CLOSE received -- CRYPTO_ERROR + no_application_protocol (0x178), or INTERNAL_ERROR where the
        // sweep failed an earlier read's callback --; nothing received reads {0, 0}
        const auto received = qb::io::quic::test::received_close(*server);
        refused_at_the_peer += received != std::pair<int, std::uint64_t>{0, 0};
        if (told) { // what the client tells is what the server read: 0 in no space where nothing reached it (Huly QB-1284)
            ++told_count;
            EXPECT_EQ(told->error_code, received.second) << "allocation " << n << ": told one code, the peer read another";
            EXPECT_EQ(told->code_space,
                      received.second == 0 ? qb::io::quic::close_code_space::none : qb::io::quic::close_code_space::local_transport)
                << "allocation " << n;
        }
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the read's last allocation";
    EXPECT_GE(fired, 1u) << "the read made no allocation: the sweep proves nothing";
    // At most its own packet's two allocations -- its payload, its push -- leave the peer untold (the
    // reason's own allocations, before the close, left it untold too).
    EXPECT_GE(refused_at_the_peer + 2, fired) << "a read's fatal error closed nothing on the wire";
    EXPECT_GE(told_count, 1u) << "no allocation told the client's close: its code was never compared";
}

namespace quic_native_alloc_failure_test {

/// The connection closes among `events`: how many, and the last one.
struct closes_seen {
    std::size_t                 count = 0;
    qb::io::quic::backend_event last;
};

inline closes_seen
closes_in(std::vector<qb::io::quic::backend_event> const &events) {
    closes_seen out;
    for (auto const &event : events) {
        if (event.type != qb::io::quic::backend_event::kind::connection_closed)
            continue;
        ++out.count;
        out.last = event;
    }
    return out;
}

/// A connected pair whose client's stream queue holds one frame: the next send meets the limit and closes the
/// connection.
inline bool
at_the_queue_limit(Pair &pair, std::uint64_t &stream) {
    qb::io::quic::settings settings;
    settings.max_pending_stream_frames = 1; // the first chunk, not acknowledged, fills it
    pair.client->configure(settings);
    if (!pair.connect())
        return false;
    stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.client->send_stream_data(0, stream, bytes_of(std::string(100, 'q')), false);
    static_cast<void>(pair.client->drain_events());
    return true;
}

/// The limit's close under a failure that lasts through it: its event cannot be made, not even again -- kept.
inline bool
limit_close_kept(Pair &pair, std::uint64_t stream) {
    const std::string chunk(100, 'q'); // made before the failure is armed: the limit's close alone meets it
    arm_lasting(1);
    bool threw = false;
    try {
        pair.client->send_stream_data(0, stream, bytes_of(chunk), false);
    } catch (std::bad_alloc const &) {
        threw = true;
    }
    return disarm() && threw;
}

/// `packets`, given to `to` as the in-memory delivery gives them.
inline void
give(std::vector<qb::io::quic::packet> &packets, qb::io::quic::backend &to) {
    for (auto &packet : packets) {
        qb::io::quic::packet_view view{packet.local, packet.remote, std::span<const std::byte>{packet.payload.data(), packet.payload.size()}};
        to.on_udp_datagram(view);
    }
}

/// ngtcp2's own next deadline ahead of now by `margin`: what a "due at once" assertion needs to tell anything. Every
/// write sets ngtcp2's pacing instant microseconds ahead (`ngtcp2_conn_update_pkt_tx_time()`), its expiry includes it,
/// and only a write attempt once it passed, or the expiry's handling, clears it -- so after any drain the connection's
/// own deadline is in the past by the next assertion, a close kept or not (Huly QB-1283). Each pass
/// serves what is due -- a stall past a probe timeout leaves the loss timer in the past, which no drain moves --,
/// then drains.
inline bool
deadline_ahead(qb::io::quic::backend &side, std::chrono::milliseconds margin = std::chrono::milliseconds(5)) {
    const auto budget = std::chrono::steady_clock::now() + kHang;
    while (std::chrono::steady_clock::now() < budget) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (const auto now = std::chrono::steady_clock::now(); side.next_timeout() <= now)
            side.on_timeout(now);                // as Pair::exchange() does
        static_cast<void>(side.drain_packets()); // what it writes is lost, as a network loses a packet
        if (side.next_timeout() > std::chrono::steady_clock::now() + margin)
            return true;
    }
    return false;
}

} // namespace quic_native_alloc_failure_test

/**
 * @test A close tells the code its frame carried, and 0 in no space when no frame left this side -- by every door
 * @brief Huly QB-1284: a close whose CONNECTION_CLOSE was not written (no connection, a state that writes none), or
 *        whose built packet was not kept (its push threw), exchanged no code. Every allocation swept, at each door: a
 *        queue limit's close before any connection (nothing written); a connected queue limit's close and the program's
 *        close() (a packet built, its allocations failed): what the client tells is what the server reads -- the same
 *        code where the frame left, 0 and `none` where nothing reached it. The ALPN check's close, told ahead of its
 *        frame, is held by the read's sweep below (test builds).
 */
TEST(QuicNativeAllocFailure, ACloseNoFrameCarriedTellsNoCodeInNoSpaceWhereverItsEventIsMade) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    using quic_native_alloc_failure_test::closes_in;
    const std::string payload(16, 'p');
    {
        SCOPED_TRACE("a queue limit's close before any connection");
        std::size_t told = 0, refused = 0;
        std::size_t n = 1;
        for (; n < kBound; ++n) {
            auto                   backend = qb::io::quic::make_native_backend();
            qb::io::quic::settings settings;
            settings.max_pending_stream_frames = 0;
            settings.max_pending_stream_bytes  = 3; // the payload is past it: the limit's close, no connection to write it
            backend->configure(settings);
            arm(n);
            try {
                backend->send_stream_data(0, 1, bytes_of(payload), false);
            } catch (std::bad_alloc const &) {
                ++refused;
            }
            if (!disarm())
                break; // the close made no n-th allocation
            for (auto const &event : backend->drain_events()) {
                if (event.type != qb::io::quic::backend_event::kind::connection_closed)
                    continue;
                ++told;
                EXPECT_EQ(event.error_code, 0u) << "allocation " << n << ": a code told that no frame carried";
                EXPECT_EQ(event.code_space, qb::io::quic::close_code_space::none) << "allocation " << n << ": a space told for no code";
            }
        }
        ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
        EXPECT_GE(refused, 1u) << "no allocation of the close failed: the sweep proves nothing";
        EXPECT_GE(told, 1u) << "no close was told: the sweep proves nothing";
    }
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    for (const bool limit : {true, false}) {
        SCOPED_TRACE(limit ? "a connected queue limit's close" : "the program's close()");
        std::size_t checked = 0, unkept = 0;
        std::size_t n = 1;
        for (; n < kBound; ++n) {
            quic_native_alloc_failure_test::Pair pair;
            qb::io::quic::settings               settings;
            settings.max_pending_stream_frames = 1; // the first chunk, not acknowledged, fills it
            pair.client->configure(settings);
            ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
            const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
            if (limit)
                pair.client->send_stream_data(0, stream, bytes_of(payload), false);
            static_cast<void>(pair.client->drain_events());
            static_cast<void>(pair.server->drain_events());
            arm(n);
            try {
                if (limit)
                    pair.client->send_stream_data(0, stream, bytes_of(payload), false);
                else
                    pair.client->close(7, "the program's close");
            } catch (std::bad_alloc const &) {
            }
            if (!disarm())
                break; // the close made no n-th allocation
            const auto told = closes_in(pair.client->drain_events());
            if (told.count == 0)
                continue; // kept without its event, told later: the kept closes' cases
            qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
            const auto read = closes_in(pair.server->drain_events());
            ++checked;
            if (read.count == 0) {
                ++unkept;
                EXPECT_EQ(told.last.error_code, 0u) << "allocation " << n << ": a code told that no frame carried";
                EXPECT_EQ(told.last.code_space, qb::io::quic::close_code_space::none) << "allocation " << n << ": a space told for no code";
            } else {
                EXPECT_EQ(told.last.error_code, read.last.error_code) << "allocation " << n << ": told one code, the peer read another";
                EXPECT_EQ(told.last.code_space,
                          limit ? qb::io::quic::close_code_space::local_transport : qb::io::quic::close_code_space::local_application)
                    << "allocation " << n;
            }
        }
        std::cout << "[  SPACE   ] " << (limit ? "a connected queue limit's close" : "the program's close()") << ": " << checked
                  << " allocations told a close, " << unkept << " of them with no frame at the peer\n";
        ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
        EXPECT_GE(unkept, 1u) << "no allocation left the close's packet unkept: the door was not reached";
        EXPECT_GT(checked, unkept) << "no allocation let the frame leave: the other half was not reached";
    }
}

/**
 * @test A close that failed at one allocation is told at once with its whole reason
 * @brief Huly QB-1283: a close's event has its room made before what it
 *        closes is written, so that queueing it allocates nothing. Without that room the queueing could fail, and the
 *        close was kept without its event, its text cut to 96 bytes -- told at once all the same, by the next drain:
 *        the sweep that counts closes could not tell the two apart. A reason past 96 bytes does: a failure that passes
 *        tells it whole.
 */
TEST(QuicNativeAllocFailure, ACloseThatFailedAtOneAllocationIsToldAtOnceWithItsWholeReason) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    const std::string reason(160, 'r'); // past the 96 bytes a close kept without its event keeps
    std::size_t       refused = 0;
    std::size_t       n       = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        static_cast<void>(pair.client->drain_events());
        arm(n);
        bool threw = false;
        try {
            pair.client->close(0, reason);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        if (!disarm())
            break; // the close made no n-th allocation
        if (!threw)
            continue;
        ++refused;
        const auto told = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
        ASSERT_EQ(told.count, 1u) << "allocation " << n << ": the close was not told at once";
        EXPECT_EQ(told.last.text, reason) << "allocation " << n << ": a close that failed at one allocation was told cut";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the close's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the close failed it: the sweep proves nothing";
}

/**
 * @test A close kept without its event is told with its own reason, whatever closes after it
 * @brief Huly QB-1283: a close whose event could not be made even once closed is kept
 *        -- but the next close's event was made without a look at it: the program's close() after the failure passed
 *        queued its own, and the drain found the connection's close told and dropped the kept one. The close that
 *        closed the connection is told, once, with its reason.
 */
TEST(QuicNativeAllocFailure, ACloseKeptWithoutItsEventIsToldWithItsOwnReasonWhateverClosesAfterIt) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    quic_native_alloc_failure_test::Pair pair;
    std::uint64_t                        stream = 0;
    ASSERT_TRUE(quic_native_alloc_failure_test::at_the_queue_limit(pair, stream)) << "the in-memory handshake did not complete";
    ASSERT_TRUE(quic_native_alloc_failure_test::limit_close_kept(pair, stream)) << "the limit's close did not fail";
    pair.client->close(7, "the program's close"); // once the failure passed
    const auto told = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
    ASSERT_EQ(told.count, 1u) << "the connection's close was not told once";
    EXPECT_EQ(told.last.text, "QUIC stream TX frame queue limit exceeded") << "the close made after it took the kept close's place";
    EXPECT_EQ(told.last.connection_reason, qb::io::quic::disconnect_reason::buffer_overflow);
    // No CONNECTION_CLOSE of this side left: the limit's close kept no packet, and the program's close after it writes
    // none (the connection is closing). A close tells the code a frame carried: 0, in no space -- the one outcome, and
    // the peer read no close of this side (Huly QB-1284).
    EXPECT_EQ(told.last.error_code, 0u) << "the kept close was told a code no frame carried";
    EXPECT_EQ(told.last.code_space, qb::io::quic::close_code_space::none) << "the kept close was told a space";
    auto written = pair.client->drain_packets();
    quic_native_alloc_failure_test::give(written, *pair.server);
    EXPECT_EQ(quic_native_alloc_failure_test::closes_in(pair.server->drain_events()).count, 0u)
        << "a CONNECTION_CLOSE of this side reached the peer: its code left";
}

/**
 * @test A kept close is told with its own code and space when the close made after it gives the same code
 * @brief Huly QB-1284: a close that left nothing -- its packet not kept -- tells 0 in no space, and the event zeroed was
 *        found by its CODE: a kept close whose code equals the later close's was taken for that close's own event and
 *        told 0 in no space, although its frame left and the peer read the code (A), or although it was the peer's (B).
 *        An event is zeroed only when it is the event of the close whose packet was not kept, by identity. A: the
 *        client's close(7) whose event's text cannot be allocated (every allocation of the size this standard library
 *        gives the 77-character reason's buffer fails -- 80 bytes on libc++ and MSVC's, 78 on libstdc++, read from the
 *        library) -- its packet built and kept --, then close(7) or close(9). B: the server's close(7) that the client's
 *        read cannot tell (the same allocation), then the client's close(7) or close(9). Each tells the kept close.
 */
TEST(QuicNativeAllocFailure, AKeptCloseIsToldWithItsOwnCodeWhateverCodeTheCloseAfterItGives) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_native_alloc_failure_test;
    const std::string reason(77, 'r');
    const std::size_t reason_buffer = t::string_buffer_size(reason); // the allocation this side's close fails
    ASSERT_GT(reason_buffer, reason.size()) << "a 77-character string was made without a buffer of its own";
    for (const bool peers : {false, true})
        for (const std::uint64_t later : {std::uint64_t{7}, std::uint64_t{9}}) {
            SCOPED_TRACE(std::string(peers ? "the peer's close(7) untold" : "this side's close(7) kept") + ", then close("
                         + std::to_string(later) + ")");
            t::Pair pair;
            ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
            static_cast<void>(pair.client->drain_events());
            static_cast<void>(pair.server->drain_events());
            if (!peers) {
                t::t_fail_size = reason_buffer;
                try {
                    pair.client->close(7, reason);
                } catch (std::bad_alloc const &) {
                }
                t::t_fail_size = 0;
                ASSERT_TRUE(t::disarm()) << "no allocation of " << reason_buffer << " bytes failed: the case proves nothing";
                ASSERT_FALSE(pair.client->drain_packets().empty()) << "the first close kept no packet: its frame never left";
            } else { // the first allocation whose failure makes the client's read of the peer's close throw: kept
                pair.server->close(7, reason);
                const auto packets = pair.server->drain_packets();
                ASSERT_FALSE(packets.empty()) << "the server wrote no CONNECTION_CLOSE";
                bool kept = false;
                for (std::size_t n = 1; n < t::kBound && !kept; ++n) {
                    t::Pair probe;
                    ASSERT_TRUE(probe.connect());
                    static_cast<void>(probe.client->drain_events());
                    static_cast<void>(probe.server->drain_events());
                    probe.server->close(7, reason);
                    auto probe_packets = probe.server->drain_packets();
                    t::arm(n);
                    bool threw = false;
                    try {
                        t::give(probe_packets, *probe.client);
                    } catch (std::bad_alloc const &) {
                        threw = true;
                    }
                    if (!t::disarm())
                        break; // the read made no n-th allocation
                    if (!threw)
                        continue;
                    kept = true;
                    pair.client.swap(probe.client); // the client whose read could not tell the peer's close
                    pair.server.swap(probe.server);
                }
                ASSERT_TRUE(kept) << "no allocation of the read failed it: the case proves nothing";
            }
            try {
                pair.client->close(later, "again");
            } catch (...) {
                ADD_FAILURE() << "the later close threw";
            }
            const auto told = t::closes_in(pair.client->drain_events());
            std::cout << "[  KEPT    ] " << (peers ? "peer's" : "own") << " close(7), then close(" << later << "): told " << told.count
                      << ", last {reason " << static_cast<int>(told.last.connection_reason) << ", code " << told.last.error_code << ", space "
                      << static_cast<int>(told.last.code_space) << ", text \"" << told.last.text.substr(0, 12) << "\"}\n";
            ASSERT_EQ(told.count, 1u) << "the connection's close was not told once";
            EXPECT_EQ(told.last.connection_reason, qb::io::quic::disconnect_reason::application_close);
            EXPECT_EQ(told.last.error_code, 7u) << "the kept close was told another code";
            EXPECT_EQ(told.last.code_space,
                      peers ? qb::io::quic::close_code_space::peer_application : qb::io::quic::close_code_space::local_application)
                << "the kept close was told another space";
        }
}

/**
 * @test A close kept without its event on an established connection is due at once
 * @brief Huly QB-1283: the kept close's case ran on a handshake that never completed, whose expiry
 *        stays in the past -- `next_timeout() <= now` held whether the kept close was reported due or not, so a
 *        mutant that did not report it survived. On an established connection ngtcp2's next deadline is ahead once
 *        its pacing instant passed (every write sets it microseconds ahead): only the kept close makes it
 *        due at once.
 */
TEST(QuicNativeAllocFailure, ACloseKeptWithoutItsEventOnAnEstablishedConnectionIsDueAtOnce) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    quic_native_alloc_failure_test::Pair pair;
    std::uint64_t                        stream = 0;
    ASSERT_TRUE(quic_native_alloc_failure_test::at_the_queue_limit(pair, stream)) << "the in-memory handshake did not complete";
    ASSERT_TRUE(quic_native_alloc_failure_test::deadline_ahead(*pair.client))
        << "ngtcp2's own deadline never left the past: the case proves nothing";
    const auto library_s = pair.client->next_timeout(); // which a stop of this thread can put in the past: told apart by its value
    ASSERT_TRUE(quic_native_alloc_failure_test::limit_close_kept(pair, stream)) << "the limit's close did not fail";
    EXPECT_LE(pair.client->next_timeout(), std::chrono::steady_clock::now()) << "a close kept without its event waited for ngtcp2's deadline";
    EXPECT_LT(pair.client->next_timeout(), library_s) << "the deadline given is still ngtcp2's";
    const auto told = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
    ASSERT_EQ(told.count, 1u) << "the kept close was not told by the next drain";
    EXPECT_EQ(told.last.text, "QUIC stream TX frame queue limit exceeded");
    EXPECT_EQ(pair.client->next_timeout(), std::chrono::steady_clock::time_point::max()) << "once told, the closed connection kept a deadline";
}

/**
 * @test A peer's close the read could not tell is kept, due at once, and told by the next drain
 * @brief Huly QB-1283: a close queued straight from the read -- the peer's CONNECTION_CLOSE, which puts
 *        the connection in DRAINING -- kept nothing when its event could not be made: the peer sends nothing more, and
 *        the close was told by the idle expiry, its reason lost. Every allocation of that read swept, the client's own
 *        deadline ahead first: "due at once" is the kept close's alone.
 */
TEST(QuicNativeAllocFailure, APeersCloseTheReadCouldNotTellIsKeptAndToldByTheNextDrain) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0;
    std::size_t n       = 1;
    for (; n < kBound; ++n) {
        quic_native_alloc_failure_test::Pair pair;
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        static_cast<void>(pair.client->drain_events());
        static_cast<void>(pair.server->drain_events());
        pair.server->close(9, "the server's close");
        auto packets = pair.server->drain_packets();
        ASSERT_FALSE(packets.empty()) << "the server wrote no CONNECTION_CLOSE";
        ASSERT_TRUE(quic_native_alloc_failure_test::deadline_ahead(*pair.client)) << "ngtcp2's own deadline never left the past";
        const auto library_s = pair.client->next_timeout(); // which a stop of this thread can put in the past: told apart by its value
        arm(n);
        bool threw = false;
        try {
            quic_native_alloc_failure_test::give(packets, *pair.client);
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        if (!disarm())
            break; // the read made no n-th allocation
        if (!threw)
            continue;
        ++refused;
        EXPECT_LE(pair.client->next_timeout(), std::chrono::steady_clock::now())
            << "allocation " << n << ": the peer's close the read could not tell waited";
        EXPECT_LT(pair.client->next_timeout(), library_s) << "allocation " << n << ": the deadline given is still ngtcp2's";
        const auto told = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
        EXPECT_EQ(told.count, 1u) << "allocation " << n << ": the peer's close was not told by the next drain";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the read's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the read failed it: the sweep proves nothing";
}

/**
 * @test A listener's close kept without its event is due at once
 * @brief Huly QB-1283: a server's next_timeout() answered with its connections' deadlines before it
 *        looked at a close it kept: a listener with no connection whose close could not be made reported no deadline,
 *        and the close waited for whatever drained the server next.
 */
TEST(QuicNativeAllocFailure, AListenersCloseKeptWithoutItsEventIsDueAtOnce) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    auto                     server = qb::io::quic::make_native_backend();
    qb::io::quic::tls_config tls;
    tls.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
    tls.private_key_file = qb::io::test::ssl_resource_path("key.pem");
    server->start_server(qb::io::endpoint{"127.0.0.1", 4434}, {"h3"}, tls);
    static_cast<void>(server->drain_events());
    quic_native_alloc_failure_test::arm_lasting(1);
    bool threw = false;
    try {
        server->close(0, "the listener's close");
    } catch (std::bad_alloc const &) {
        threw = true;
    }
    ASSERT_TRUE(disarm()) << "the listener's close made no allocation: the case proves nothing";
    ASSERT_TRUE(threw) << "the listener's close did not fail";
    EXPECT_LE(server->next_timeout(), std::chrono::steady_clock::now()) << "a listener's close kept without its event was not due";
    const auto told = quic_native_alloc_failure_test::closes_in(server->drain_events());
    ASSERT_EQ(told.count, 1u) << "the listener's kept close was not told by the next drain";
    EXPECT_EQ(told.last.text, "the listener's close");
    EXPECT_EQ(server->next_timeout(), std::chrono::steady_clock::time_point::max());
}

/**
 * @test A close kept without its event keeps its reason cut at a UTF-8 sequence's start
 * @brief Huly QB-1283: the kept reason was cut at 96 bytes wherever they fell -- inside a UTF-8
 *        sequence, the text told was no longer UTF-8. Cut before the sequence the 97th byte would have split.
 */
TEST(QuicNativeAllocFailure, ACloseKeptWithoutItsEventKeepsItsReasonCutAtAUtf8SequencesStart) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    quic_native_alloc_failure_test::Pair pair;
    ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
    static_cast<void>(pair.client->drain_events());
    const std::string kept(95, 'a');
    const std::string reason = kept + "\xC3\xA9" + "bc"; // U+00E9 on bytes 96 and 97: a cut at 96 splits it
    quic_native_alloc_failure_test::arm_lasting(1);
    bool threw = false;
    try {
        pair.client->close(0, reason);
    } catch (std::bad_alloc const &) {
        threw = true;
    }
    ASSERT_TRUE(disarm()) << "the close made no allocation: the case proves nothing";
    ASSERT_TRUE(threw) << "the close did not fail";
    const auto told = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
    ASSERT_EQ(told.count, 1u) << "the kept close was not told by the next drain";
    EXPECT_EQ(told.last.text, kept) << "the kept reason was cut inside a UTF-8 sequence";
}

/**
 * @test A server's timeout that fails at one connection serves the others
 * @brief Huly QB-1283: the listener's on_timeout() served its connections one by one and stopped at the
 *        first that threw -- the connections after it waited for the next pass. Two connections idle out in one pass;
 *        every allocation of that pass swept: both closes are told by the next drain.
 */
TEST(QuicNativeAllocFailure, AServersTimeoutThatFailsAtOneConnectionServesTheOthers) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    std::size_t refused = 0;
    std::size_t n       = 1;
    for (; n < kBound; ++n) {
        constexpr std::chrono::milliseconds                   idle{60};
        std::unique_ptr<quic_native_alloc_failure_test::Trio> made;
        for (const auto give_up = std::chrono::steady_clock::now() + quic_native_alloc_failure_test::kHang; !made;) {
            made = std::make_unique<quic_native_alloc_failure_test::Trio>();
            qb::io::quic::settings settings;
            settings.idle_timeout = idle;
            made->server->configure(settings);
            for (auto &client : made->clients) // a client whose server let its handshake go says so at once too
                client->configure(settings);
            if (made->connect() && made->server->current_stats().active_connections == 2)
                break;
            // The idle timeout ended a handshake, or the connection made first: made again, after a stop of the thread alone.
            ASSERT_GE(made->stops.held(), idle / 2)
                << "allocation " << n << ": the two connections were not made, and the thread was not stopped";
            ASSERT_LT(std::chrono::steady_clock::now(), give_up) << "the two connections never outlived their handshakes";
            made.reset();
        }
        auto &trio = *made;
        static_cast<void>(trio.server->drain_events());
        for (auto &client : trio.clients)
            static_cast<void>(client->drain_events());
        // Past both connections' idle timeout, as the library counts it: never less than three probe timeouts (RFC 9000,
        // section 10.1), each the round trip, four times its variance and 25 ms -- a second for a handshake that a loaded host
        // stalled 40 ms. The variance is twice the smoothed round trip at most: one late sample gives it a quarter of its excess,
        // and the round trip an eighth.
        const std::chrono::microseconds round_trip(trio.server->current_stats().smoothed_rtt_us);
        std::this_thread::sleep_for(
            std::max<std::chrono::microseconds>(std::chrono::milliseconds(300), 3 * (9 * round_trip + std::chrono::milliseconds(25))));
        arm(n);
        bool threw = false;
        try {
            trio.server->on_timeout(std::chrono::steady_clock::now());
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        const bool reached = disarm(); // false: the pass made no n-th allocation, the sweep's last iteration
        if (reached && !threw)
            continue;
        const auto told = quic_native_alloc_failure_test::closes_in(trio.server->drain_events());
        if (!reached) {
            EXPECT_EQ(told.count, 2u) << "the last pass found no connection due: allocations were left out";
            break;
        }
        ++refused;
        EXPECT_EQ(told.count, 2u) << "allocation " << n << ": the timeout stopped at the connection that failed";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the pass's last allocation";
    EXPECT_GE(refused, 1u) << "no allocation of the pass failed it: the sweep proves nothing";
}

namespace quic_native_alloc_failure_test {

/// Every event each side of a pair was told, from the start of a case.
struct told_events {
    std::vector<qb::io::quic::backend_event> client, server;
};

/// Both sides exchange, their events kept in `told`, until `done` -- or kHang: false.
template <typename Done>
bool
exchange_until(Pair &pair, told_events &told, Done const &done) {
    const auto give_up = std::chrono::steady_clock::now() + kHang;
    for (;;) {
        for (auto &event : pair.client->drain_events())
            told.client.push_back(std::move(event));
        for (auto &event : pair.server->drain_events())
            told.server.push_back(std::move(event));
        if (done())
            return true;
        if (std::chrono::steady_clock::now() >= give_up)
            return false;
        pair.exchange();
    }
}

inline std::vector<qb::io::quic::backend_event>
of_stream(std::vector<qb::io::quic::backend_event> const &events, std::uint64_t stream, qb::io::quic::backend_event::kind kind) {
    std::vector<qb::io::quic::backend_event> out;
    std::copy_if(events.begin(), events.end(), std::back_inserter(out),
                 [&](auto const &event) { return event.type == kind && event.stream_id == stream; });
    return out;
}

inline std::string
data_of(std::vector<qb::io::quic::backend_event> const &events, std::uint64_t stream) {
    std::string out;
    for (auto const &event : of_stream(events, stream, qb::io::quic::backend_event::kind::stream_data))
        out.append(reinterpret_cast<char const *>(event.payload.data()), event.payload.size());
    return out;
}

} // namespace quic_native_alloc_failure_test

/**
 * @test A reset or a stop that an allocation refused leaves the stream as it was, and can be made again
 * @brief Huly QB-1284: both calls told the stream's close after their act. A reset whose event could not be made threw with
 *        its RESET_STREAM on the way and the stream marked as told: its close was told by nobody, where 3.3.0's came with
 *        the library's own. A stop threw with the reading half stopped, its close untold. Every allocation of the call
 *        swept, on the server and on the client, over a stream the client opened: a call that threw told nothing, and the
 *        stream still carries bytes both ways; made again, it tells one close, with its code, and the peer hears it. A
 *        stream reset ends on both sides, and the side that reset it is told no other close of it.
 */
TEST(QuicNativeAllocFailure, AResetOrAStopThatAnAllocationRefusedLeavesTheStreamAsItWas) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_native_alloc_failure_test;
    using kind  = qb::io::quic::backend_event::kind;
    for (const bool reset : {true, false})
        for (const bool by_server : {true, false}) {
            std::size_t refused = 0, n = 1;
            for (bool reached = true; reached && n < kBound; ++n) {
                SCOPED_TRACE(std::string(reset ? "reset" : "stop") + (by_server ? " by the server" : " by the client") + ", allocation "
                             + std::to_string(n));
                t::Pair pair;
                ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
                const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
                pair.client->send_stream_data(0, stream, bytes_of("hello"), false);
                t::told_events told;
                ASSERT_TRUE(t::exchange_until(pair, told, [&] { return t::data_of(told.server, stream) == "hello"; }));
                auto      &side  = by_server ? *pair.server : *pair.client;
                auto      &peer  = by_server ? *pair.client : *pair.server;
                auto      &here  = by_server ? told.server : told.client;
                auto      &there = by_server ? told.client : told.server;
                const auto on = by_server ? pair.id : 0, back = by_server ? 0 : pair.id;
                const auto act = [&] {
                    reset ? side.reset_stream(on, stream, 9) : side.stop_stream(on, stream, 9);
                };
                arm(n);
                bool threw = false;
                try {
                    act();
                } catch (std::bad_alloc const &) {
                    threw = true;
                }
                reached = disarm(); // false: the call made no n-th allocation, the sweep's last turn
                EXPECT_EQ(threw, reached) << "an allocation failed and the call returned";
                if (threw) {
                    ++refused;
                    side.send_stream_data(on, stream, bytes_of(" on"), false);
                    peer.send_stream_data(back, stream, bytes_of(" back"), false);
                    EXPECT_TRUE(t::exchange_until(
                        pair, told, [&] { return t::data_of(there, stream).ends_with(" on") && t::data_of(here, stream).ends_with(" back"); }))
                        << "after a call that threw, the peer was given \"" << t::data_of(there, stream) << "\", this side \""
                        << t::data_of(here, stream) << '"';
                    EXPECT_TRUE(t::of_stream(here, stream, kind::stream_closed).empty()) << "a call that threw told a close";
                    EXPECT_TRUE(t::of_stream(there, stream, kind::stream_closed).empty()
                                && t::of_stream(there, stream, kind::peer_stop_sending).empty())
                        << "the peer heard a call that threw";
                    act();
                }
                // The peer hears a reset in full: its own library closes the stream. A stop, where the library tells it.
                EXPECT_TRUE(t::exchange_until(pair, told, [&] {
                    const auto closes = t::of_stream(there, stream, kind::stream_closed);
                    return reset ? !closes.empty() && !closes.back().one_half
                                 : !peer.tells_received_stop_sending() || !t::of_stream(there, stream, kind::peer_stop_sending).empty();
                })) << "the peer never heard the call";
                // A stream after it, there and back: what the library still had to tell of the first is told by then.
                const auto after = side.open_stream(on, qb::io::quic::stream_direction::unidirectional);
                side.send_stream_data(on, after, bytes_of("after"), true);
                EXPECT_TRUE(t::exchange_until(pair, told, [&] {
                    return t::data_of(there, after) == "after" && !t::of_stream(here, after, kind::stream_closed).empty();
                })) << "a stream opened after did not end";
                auto closes = t::of_stream(here, stream, kind::stream_closed);
                if (!reset) // the peer's library answers a stop with a reset of its half, told as the peer's
                    std::erase_if(closes, [](auto const &event) {
                        return event.stream_reason == qb::io::quic::stream_close_reason::reset && event.one_half;
                    });
                ASSERT_EQ(closes.size(), 1u) << "the call's close is told once";
                EXPECT_EQ(closes[0].one_half, !reset);
                EXPECT_EQ(closes[0].error_code, 9u);
                EXPECT_EQ(closes[0].stream_reason,
                          reset ? qb::io::quic::stream_close_reason::reset : qb::io::quic::stream_close_reason::stop_sending);
                if (HasFailure())
                    return;
            }
            ASSERT_LT(n, kBound) << "the sweep never reached the call's last allocation";
            EXPECT_GE(refused, 1u) << "no allocation refused the call: the sweep proves nothing";
        }
}

namespace quic_native_alloc_failure_test {

/// `text`, sent by `client` on a stream it opens, read by `server`, whose events alone are drained: it writes nothing, so
/// its acknowledgement stays owed. A send the library holds back for its pacing leaves at the client's own next deadline,
/// where its timer is served. Returns the connection and the stream as the server told them, or none: past kHang, or when either
/// side told a close first -- a client's close not drained stays due at once, and the loop would turn without a sleep. `stops` sees
/// this thread's.
inline std::optional<std::pair<std::uint64_t, std::uint64_t>>
read_and_not_answered(qb::io::quic::backend &client, qb::io::quic::backend &server, std::string const &text,
                      qb::io::test::stop_witness &stops) {
    const auto stream  = client.open_stream(0, qb::io::quic::stream_direction::bidirectional);
    const auto give_up = std::chrono::steady_clock::now() + kHang;
    client.send_stream_data(0, stream, bytes_of(text), false);
    for (;;) {
        qb::io::test::deliver_quic_packets(client, server);
        stops.look();
        for (auto const &event : server.drain_events()) {
            if (event.type == qb::io::quic::backend_event::kind::stream_data && event.payload.size() == text.size())
                return std::pair{event.connection_id, event.stream_id};
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                return std::nullopt;
        }
        for (auto const &event : client.drain_events())
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                return std::nullopt;
        if (std::chrono::steady_clock::now() >= give_up)
            return std::nullopt;
        const auto due = std::min(client.next_timeout(), give_up);
        std::this_thread::sleep_until(due);
        stops.slept_until(due);
        client.on_timeout(std::chrono::steady_clock::now());
    }
}

/// The packets `client` writes for `text` on `stream`, made now and given to nobody. Held back for the pacing, they leave at
/// the client's own next deadline.
inline std::vector<qb::io::quic::packet>
written_by(qb::io::quic::backend &client, std::uint64_t stream, std::string const &text) {
    client.send_stream_data(0, stream, bytes_of(text), false);
    auto packets = client.drain_packets();
    for (int passes = 0; packets.empty() && passes < 100; ++passes) {
        std::this_thread::sleep_until(client.next_timeout());
        client.on_timeout(std::chrono::steady_clock::now());
        packets = client.drain_packets();
    }
    return packets;
}

} // namespace quic_native_alloc_failure_test

/**
 * @test A read or a credit on a connection whose close is kept without its event leaves that close due at once
 * @brief Huly QB-1284: a read and a credit make a write due and leave the connection's deadline to that write. Not on a
 *        connection whose close is kept: its deadline is the close's own, at once. A server's connection is left alone until
 *        its idle timeout, every allocation of its timer passes failing: its close has no event and is kept, no
 *        CONNECTION_CLOSE is written. Then the server reads a packet the client made before, or gives the stream a credit:
 *        the listener stays due at once, the library's expiry is not asked, and the next drain of events tells the close
 *        once, as the idle timeout.
 */
TEST(QuicNativeAllocFailure, AReadOrACreditOnAConnectionWhoseCloseIsKeptLeavesThatCloseDueAtOnce) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_native_alloc_failure_test;
    namespace h = qb::io::quic::test;
    for (const bool read : {true, false}) {
        SCOPED_TRACE(read ? "a read" : "a credit");
        std::unique_ptr<t::Pair>                               pair;
        std::optional<std::pair<std::uint64_t, std::uint64_t>> told; // the connection and the stream, at the server
        constexpr std::chrono::milliseconds                    idle{300};
        for (const auto give_up = std::chrono::steady_clock::now() + t::kHang; !told;) {
            pair = std::make_unique<t::Pair>();
            qb::io::quic::settings settings;
            settings.idle_timeout = idle;
            pair->server->configure(settings);
            pair->client->configure(settings); // a client whose server let its handshake go says so at once too
            if (pair->connect())
                told = t::read_and_not_answered(*pair->client, *pair->server, "hello", pair->stops);
            if (told)
                break;
            // The idle timeout ended the handshake, or the connection: made again, after a stop of the thread alone.
            ASSERT_GE(pair->stops.held(), idle / 2) << "the connection was not made, and the thread was not stopped";
            ASSERT_LT(std::chrono::steady_clock::now(), give_up) << "the connection never outlived its handshake";
        }
        auto &server                 = *pair->server;
        const auto [id, stream]      = *told;
        auto       late              = t::written_by(*pair->client, stream, "read once the close is kept");
        const auto the_close_is_kept = [&] { // a live connection has credit to open streams, one whose close is kept none
            return server.local_streams_left(id, qb::io::quic::stream_direction::bidirectional) == std::optional<std::uint64_t>{0};
        };
        ASSERT_FALSE(the_close_is_kept()) << "no credit on a live connection: the case cannot tell";
        ASSERT_FALSE(late.empty()) << "the client's send left no packet";
        for (int passes = 0; !the_close_is_kept(); ++passes) {
            ASSERT_LT(passes, 1000) << "the connection never reached its idle timeout";
            static_cast<void>(server.drain_packets()); // what another timer than the idle one left to write, lost
            std::this_thread::sleep_until(server.next_timeout());
            t::arm_lasting(1);
            try {
                server.on_timeout(std::chrono::steady_clock::now());
            } catch (std::bad_alloc const &) {
                // the close's event, or another timer's write
            }
            static_cast<void>(disarm());
        }
        const auto samples = h::expiry_reads(server, id);
        if (read)
            t::give(late, server);
        else
            server.extend_stream_credit(id, stream, 1);
        EXPECT_LE(server.next_timeout(), std::chrono::steady_clock::now()) << "the kept close is no longer due at once";
        EXPECT_EQ(h::expiry_reads(server, id), samples) << "the library's expiry was asked for a connection told closed";
        const auto closes = t::closes_in(server.drain_events());
        EXPECT_EQ(closes.count, 1u) << "the kept close is told once, by the next drain";
        EXPECT_EQ(closes.last.connection_reason, qb::io::quic::disconnect_reason::idle_timeout);
        EXPECT_EQ(closes.last.text, "QUIC idle timeout");
        EXPECT_EQ(server.next_timeout(), std::chrono::steady_clock::time_point::max()) << "once told, the closed connection kept a deadline";
    }
}

/**
 * @test A timer pass whose write an allocation refused before the library was called still knows the library's new deadline
 * @brief Huly QB-1284: a timer pass has the library handle its expiry, which moves its deadline, then writes. The record of
 *        what a write takes is made before the write (Huly QB-1283), and that allocation can fail. A read owes its
 *        acknowledgement; the server's DATAGRAM is taken, but an allocation of its own write fails, each in turn: where
 *        that one is the DATAGRAM's record, the DATAGRAM is still queued. Then the acknowledgement's deadline is reached
 *        and the pass's first allocation fails, the same record's: nothing was written, the deadline has moved all the
 *        same, and the listener has to know it. The oracle checks the kept deadline as the call unwinds, the case asks it.
 *        Then the DATAGRAM arrives, once.
 */
TEST(QuicNativeAllocFailure, ATimerPassWhoseWriteAnAllocationRefusedKnowsTheDeadlineTheLibraryMovedTo) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t        = quic_native_alloc_failure_test;
    std::size_t staged = 0;
    std::size_t n      = 1;
    for (; n < kBound; ++n) {
        t::Pair pair;
        pair.with_datagrams();
        ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
        ASSERT_TRUE(t::read_and_not_answered(*pair.client, *pair.server, "hello", pair.stops)) << "the server did not read the client's bytes";
        const std::string token = "datagram-" + std::to_string(n);
        arm(n);
        bool refused = false;
        try {
            pair.server->send_datagram(pair.id, bytes_of(token));
        } catch (std::bad_alloc const &) {
            refused = true;
        }
        if (!disarm())
            break; // the send made no n-th allocation
        if (refused || pair.server->current_stats().datagrams_sent != 0)
            continue; // not taken, or the library has it: no record to make at the next write
        const auto due = pair.server->next_timeout();
        std::this_thread::sleep_until(due);
        arm(1);
        bool threw = false;
        try {
            pair.server->on_timeout(std::chrono::steady_clock::now());
        } catch (std::bad_alloc const &) {
            threw = true;
        }
        ASSERT_TRUE(disarm() && threw) << "send allocation " << n << ": the timer pass did not fail at its first allocation";
        ++staged;
        EXPECT_EQ(pair.server->current_stats().datagrams_sent, 0u) << "send allocation " << n << ": the pass wrote the DATAGRAM";
        EXPECT_GT(pair.server->next_timeout(), due) << "send allocation " << n << ": the listener still gives the deadline handled";
        EXPECT_TRUE(pair.server->wants_write()) << "send allocation " << n << ": the refused write is no longer due";
        std::size_t given   = 0;
        const auto  give_up = std::chrono::steady_clock::now() + kHang;
        while (given == 0 && std::chrono::steady_clock::now() < give_up) {
            pair.exchange();
            static_cast<void>(pair.server->drain_events());
            for (auto const &event : pair.client->drain_events())
                given += event.type == qb::io::quic::backend_event::kind::datagram ? 1 : 0;
        }
        EXPECT_EQ(given, 1u) << "send allocation " << n << ": the DATAGRAM";
    }
    ASSERT_LT(n, kBound) << "the sweep never reached the send's last allocation";
    EXPECT_GE(staged, 1u) << "no failure left the DATAGRAM queued with its record to make: the sweep proves nothing";
}

/**
 * @test A DATAGRAM the configuration refuses closes the connection on the wire
 * @brief Huly QB-1283: the DATAGRAM limits, and a DATAGRAM with DATAGRAMs off, queued the connection's close
 *        and nothing else -- no CONNECTION_CLOSE: the peer learnt of the end by its idle timeout. They close as a
 *        stream's queue limit does, with a transport INTERNAL_ERROR the peer receives -- each of the four refusals
 *        (a row each of the table below).
 */
TEST(QuicNativeAllocFailure, ADatagramTheConfigurationRefusesClosesTheConnectionOnTheWire) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    struct refusal {
        char const                     *text;
        bool                            enabled; ///< DATAGRAMs on, both sides
        std::uint64_t                   frames;  ///< the client's max_pending_datagram_frames, 0: the default
        std::uint64_t                   bytes;   ///< the client's max_pending_datagram_bytes, 0: the default
        std::size_t                     size;    ///< each DATAGRAM's
        int                             sends;
        qb::io::quic::disconnect_reason reason;
    };
    const refusal refusals[] = {
        {"QUIC DATAGRAM is not enabled", false, 0, 0, 16, 1, qb::io::quic::disconnect_reason::protocol_error},
        {"QUIC DATAGRAM payload exceeds configured maximum", true, 0, 0, 1300, 1, qb::io::quic::disconnect_reason::buffer_overflow},
        {"QUIC DATAGRAM frame queue limit exceeded", true, 1, 0, 16, 2, qb::io::quic::disconnect_reason::buffer_overflow},
        {"QUIC DATAGRAM byte queue limit exceeded", true, 0, 8, 16, 1, qb::io::quic::disconnect_reason::buffer_overflow},
    };
    for (auto const &r : refusals) {
        SCOPED_TRACE(r.text);
        quic_native_alloc_failure_test::Pair pair;
        if (r.enabled) {
            qb::io::quic::settings settings;
            settings.enable_datagrams        = true;
            settings.max_datagram_frame_size = 1200; // the payload's refusal: past it
            pair.server->configure(settings);
            if (r.frames)
                settings.max_pending_datagram_frames = r.frames; // the first DATAGRAM, queued or in flight, fills it
            if (r.bytes)
                settings.max_pending_datagram_bytes = r.bytes;
            pair.client->configure(settings);
        }
        if (!pair.connect()) {
            ADD_FAILURE() << "the in-memory handshake did not complete";
            continue;
        }
        static_cast<void>(pair.client->drain_events());
        static_cast<void>(pair.server->drain_events());
        for (int send = 0; send < r.sends; ++send)
            pair.client->send_datagram(0, bytes_of(std::string(r.size, 'd')));
        const auto own = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
        EXPECT_EQ(own.count, 1u) << "the refused DATAGRAM did not close the connection";
        EXPECT_EQ(own.last.text, r.text);
        EXPECT_EQ(own.last.connection_reason, r.reason);
        EXPECT_EQ(own.last.error_code, 0x1u) << "the closing side's code is not the one it wrote: INTERNAL_ERROR (Huly QB-1284)";
        EXPECT_EQ(own.last.code_space, qb::io::quic::close_code_space::local_transport) << "the code it wrote is a transport code";
        qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
        EXPECT_EQ(qb::io::quic::test::received_close(*pair.server), (std::pair<int, std::uint64_t>{0, 0x1}))
            << "the peer did not read a transport INTERNAL_ERROR";
        const auto peer = quic_native_alloc_failure_test::closes_in(pair.server->drain_events());
        EXPECT_EQ(peer.count, 1u) << "the peer received no CONNECTION_CLOSE";
        // The peer tells the close it received as it was sent (Huly QB-1284): a transport close, INTERNAL_ERROR, and the
        // closing side's own text as its phrase -- before, the constant "QUIC connection close received".
        EXPECT_EQ(peer.last.connection_reason, qb::io::quic::disconnect_reason::transport_error);
        EXPECT_EQ(peer.last.error_code, 0x1u);
        EXPECT_EQ(peer.last.code_space, qb::io::quic::close_code_space::peer_transport);
        EXPECT_EQ(peer.last.text, r.text) << "the peer's close was not the one it received";
    }
}

/**
 * @test A credit of a stream opened one-way here closes nothing
 * @brief Huly QB-1283: ngtcp2 refuses to credit a locally opened unidirectional stream (INVALID_ARGUMENT: it
 *        receives nothing), and the native backend answered that refusal by closing the whole connection. It credits
 *        nothing -- the stream's nor the connection's -- and owes no write.
 */
TEST(QuicNativeAllocFailure, ACreditOfAStreamOpenedOneWayHereClosesNothing) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    quic_native_alloc_failure_test::Pair pair;
    ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
    static_cast<void>(pair.client->drain_events());
    const auto one_way = pair.client->open_stream(0, qb::io::quic::stream_direction::unidirectional);
    static_cast<void>(pair.client->drain_packets());
    ASSERT_FALSE(pair.client->wants_write()) << "a write was due before the credit: the case proves nothing";
    pair.client->extend_stream_credit(0, one_way, 4096);
    EXPECT_FALSE(pair.client->wants_write()) << "a credit of a stream that receives nothing made a write due";
    EXPECT_EQ(quic_native_alloc_failure_test::closes_in(pair.client->drain_events()).count, 0u)
        << "crediting a stream that receives nothing closed the connection";
    const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    pair.client->send_stream_data(0, stream, bytes_of(std::string("still open")), false);
    pair.until("still open");
    EXPECT_TRUE(pair.given("still open")) << "the connection no longer carried data";
    EXPECT_FALSE(pair.closed);
}

/**
 * @test A fatal write of a connection's packet closes it on the wire
 * @brief Huly QB-1283: a writev that failed fatally -- ngtcp2's NOMEM -- queued the connection's close
 *        and wrote nothing: ngtcp2 asks for a CONNECTION_CLOSE then, as the read path writes one. The peer receives it.
 */
TEST(QuicNativeAllocFailure, AFatalWriteOfAConnectionsPacketClosesItOnTheWire) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    quic_native_alloc_failure_test::Pair pair;
    ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
    static_cast<void>(pair.client->drain_events());
    static_cast<void>(pair.server->drain_events());
    const auto stream = pair.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    qb::io::quic::test::fail_next_connection_writes(1);
    pair.client->send_stream_data(0, stream, bytes_of(std::string("never sent")), false);
    qb::io::quic::test::fail_next_connection_writes(0);
    const auto own = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
    ASSERT_EQ(own.count, 1u) << "the fatal write did not close the connection";
    EXPECT_EQ(own.last.text.rfind("QUIC packet write failed: ", 0), 0u) << own.last.text; // then ngtcp2's words (QB-1284)
    qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
    EXPECT_EQ(quic_native_alloc_failure_test::closes_in(pair.server->drain_events()).count, 1u) << "the peer received no CONNECTION_CLOSE";
}

/**
 * @test A fatal write of a connection's DATAGRAM packet closes it on the wire
 * @brief Huly QB-1283, the DATAGRAM path's own write (the stream path's is the case
 *        above): a writev of a DATAGRAM that failed fatally queued the connection's close and wrote nothing. The peer
 *        receives it.
 */
TEST(QuicNativeAllocFailure, AFatalWriteOfAConnectionsDatagramPacketClosesItOnTheWire) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    quic_native_alloc_failure_test::Pair pair;
    pair.with_datagrams();
    ASSERT_TRUE(pair.connect()) << "the in-memory handshake did not complete";
    static_cast<void>(pair.client->drain_events());
    static_cast<void>(pair.server->drain_events());
    qb::io::quic::test::fail_next_connection_writes(1);
    pair.client->send_datagram(0, bytes_of(std::string("never sent")));
    qb::io::quic::test::fail_next_connection_writes(0);
    const auto own = quic_native_alloc_failure_test::closes_in(pair.client->drain_events());
    ASSERT_EQ(own.count, 1u) << "the fatal write did not close the connection";
    EXPECT_EQ(own.last.text.rfind("QUIC DATAGRAM packet write failed: ", 0), 0u) << own.last.text; // then ngtcp2's words (QB-1284)
    qb::io::test::deliver_quic_packets(*pair.client, *pair.server);
    EXPECT_EQ(quic_native_alloc_failure_test::closes_in(pair.server->drain_events()).count, 1u) << "the peer received no CONNECTION_CLOSE";
}

namespace quic_native_alloc_failure_kill_test {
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
} // namespace quic_native_alloc_failure_kill_test
template struct qb::io::test::private_member_door<quic_native_alloc_failure_kill_test::endpoint_io_event,
                                                  &qb::io::async::quic::endpoint::_io_event>;

namespace quic_native_alloc_failure_kill_test {

/// A server that writes the closes it is told into a buffer of its own: its handler allocates nothing.
class KilledServer final : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::array<char, 128> told{};
    std::size_t           length = 0;

protected:
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        const int wrote =
            std::snprintf(told.data() + length, told.size() - length, " -%llu", static_cast<unsigned long long>(ev.connection_id));
        if (wrote > 0)
            length = std::min(told.size() - 1, length + static_cast<std::size_t>(wrote));
    }
};

} // namespace quic_native_alloc_failure_kill_test

/**
 * @test Each allocation of a killed server's closes that fails leaves one of the two documented orders: each peer's close
 *       then connection 0's, or connection 0's alone -- never connection 0's first and the peers' after it
 * @brief Huly QB-1284: the kill of a server with peers 5 and 6, every allocation of the loop pass that tells it failed in
 *        turn. The peers' closes were queued, then the endpoint's own close's text failing told connection 0's close at
 *        once, ahead of the peers' queued: "-0 -5 -6", an order no text states. Now a failure there drops the peers' this
 *        failure queued: connection 0's close alone.
 */
TEST(QuicNativeAllocFailure, EveryAllocationOfAKilledServersClosesThatFailsLeavesADocumentedOrder) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    namespace t = quic_native_alloc_failure_kill_test;
    using door  = quic_native_alloc_failure_kill_test::door;
    qb::io::async::init();
    std::size_t fired = 0, alone = 0, all = 0;
    for (std::size_t n = 1; n < 64; ++n) {
        qb::io::test::FakeQuicBackend *raw  = nullptr;
        auto                           fake = std::make_unique<qb::io::test::FakeQuicBackend>();
        raw                                 = fake.get();
        t::KilledServer server{std::unique_ptr<qb::io::quic::backend>(std::move(fake))};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 6, 0, 0, "h3", {}});
        raw->stats.active_connections = 2;
        server.poll();
        auto *const watcher = door::watcher(server);
        ASSERT_NE(watcher, nullptr);
        qb::io::test::plant_the_loops_kill(*watcher);
        arm(n);
        static_cast<void>(qb::io::async::run(EVRUN_NOWAIT));
        const bool failed = disarm();
        for (int i = 0; i < 5; ++i)
            static_cast<void>(qb::io::async::run(EVRUN_NOWAIT));
        const std::string told(server.told.data(), server.length);
        if (!failed) {
            EXPECT_EQ(told, " -5 -6 -0") << "the kill with no allocation failing";
            break;
        }
        ++fired;
        if (told == " -0")
            ++alone;
        else if (told == " -5 -6 -0")
            ++all;
        else
            ADD_FAILURE() << "allocation " << n << " failing: told \"" << told
                          << "\", neither each peer then connection 0, nor connection 0 alone";
        server.close();
        qb::io::async::listener::current.clear();
    }
    std::cout << "[  ALLOC   ] a killed server's pass: " << fired << " allocation(s) failed in turn; connection 0's close alone " << alone
              << ", each peer then connection 0 " << all << '\n';
    EXPECT_GE(fired, 1u) << "the kill's pass made no allocation: the sweep proves nothing";
    EXPECT_GE(alone, 1u) << "no failure reached the arm that leaves connection 0's close alone";
}

namespace quic_native_alloc_failure_test {

/// A native server and seven native clients, each from its own port, handshaken one after the other in memory: what the
/// server writes is for the client being handshaken, the others idle.
struct Seven {
    std::unique_ptr<qb::io::quic::backend>              server = qb::io::quic::make_native_backend();
    std::vector<std::unique_ptr<qb::io::quic::backend>> clients;

    bool
    connect() {
        const qb::io::endpoint   server_endpoint{"127.0.0.1", 4433};
        qb::io::quic::tls_config server_tls;
        server_tls.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
        server_tls.private_key_file = qb::io::test::ssl_resource_path("key.pem");
        server->start_server(server_endpoint, {"h3"}, server_tls);
        std::size_t connected = 0;
        for (std::size_t i = 0; i < 7; ++i) {
            clients.push_back(qb::io::quic::make_native_backend());
            qb::io::quic::tls_config client_tls;
            client_tls.server_name = "localhost";
            client_tls.verify_peer = false;
            const qb::io::endpoint client_endpoint{"127.0.0.1", static_cast<std::uint16_t>(54321 + i)};
            auto                  &client = *clients.back();
            client.start_client(client_endpoint, server_endpoint, {"h3"}, client_tls);
            bool       client_connected = false, server_connected = false;
            const auto deadline = std::chrono::steady_clock::now() + kHang;
            while ((!client_connected || !server_connected) && std::chrono::steady_clock::now() < deadline) {
                for (auto *const side : {&client, server.get()}) {
                    const auto now = std::chrono::steady_clock::now();
                    if (side->next_timeout() <= now)
                        side->on_timeout(now);
                }
                // The others are idle: every packet the server writes is this client's.
                qb::io::test::deliver_quic_packets(client, *server);
                qb::io::test::deliver_quic_packets(*server, client);
                for (auto const &event : client.drain_events())
                    client_connected = client_connected || event.type == qb::io::quic::backend_event::kind::connected;
                for (auto const &event : server->drain_events())
                    server_connected = server_connected || event.type == qb::io::quic::backend_event::kind::connected;
            }
            connected += client_connected && server_connected ? 1 : 0;
        }
        return connected == 7;
    }
};

/// The ids of the closes a drain told, in their order.
inline std::string
spelled(std::vector<std::uint64_t> const &ids) {
    std::string out;
    for (const auto id : ids)
        out += " " + std::to_string(id);
    return out;
}

/// The events a drain told, in their order: each close by its connection, any other event a dot.
inline std::string
spelled_events(std::vector<qb::io::quic::backend_event> const &events) {
    std::string out;
    for (auto const &event : events) {
        const bool closed = event.type == qb::io::quic::backend_event::kind::connection_closed;
        out += closed ? " -" + std::to_string(event.connection_id) : std::string(" .");
    }
    return out;
}

} // namespace quic_native_alloc_failure_test

/**
 * @test The peers a server's close ends are told in the order of their ids, connection 0's close first, across a drain
 *       an allocation refused -- the close made before that drain, or after it
 * @brief Huly QB-1284: a server's drain moves its connections' events into its list one connection after the other,
 *        then puts the closes in the order of their ids. A gather an allocation refused at a later connection left the
 *        earlier connections' events in the list, and the next drain ordered only what it gathered itself. With the
 *        close() made before the refused drain, the closes it had moved came in the table's order: ` 0 3 1 2 4 5 6 7`
 *        with libstdc++'s table, ` 0 7 1 2 3 4 5 6` with MSVC's. With the close() made after it, connection 0's close
 *        came behind the peers' data the refused drain had moved, ` . . -0 ...`: data a closed server is told. The
 *        whole list is ordered now, connection 0's close moved to its front. Seven native peers; the server's close(),
 *        or each peer's data; each allocation of the drain that follows refused in turn; in the second shape, the
 *        server's close() made after it; the drain made again: connection 0's close the first event told, then the
 *        peers' closes in the order of their ids, each close told once.
 */
TEST(QuicNativeAllocFailure, ThePeersAServersCloseEndsAreToldInTheOrderOfTheirIdsAcrossADrainAnAllocationRefused) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there "
                        "terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "the QUIC build ships its TLS certificates";
    using quic_native_alloc_failure_test::spelled;
    using kind = qb::io::quic::backend_event::kind;
    const std::string                payload(1000, 'q');
    const std::span<const std::byte> bytes{reinterpret_cast<const std::byte *>(payload.data()), payload.size()};
    for (const bool close_first : {true, false}) {
        SCOPED_TRACE(close_first ? "close() before the refused drain" : "close() after the refused drain");
        std::size_t refused = 0;
        std::size_t n       = 1;
        for (; n < kBound; ++n) {
            quic_native_alloc_failure_test::Seven seven;
            ASSERT_TRUE(seven.connect()) << "the in-memory handshakes did not complete";
            static_cast<void>(seven.server->drain_events());
            if (close_first) {
                seven.server->close(5, "the server's close");
            } else {
                for (auto &client : seven.clients) { // what a refused drain can leave in the list: each peer's data
                    const auto stream = client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
                    client->send_stream_data(0, stream, bytes, false);
                    qb::io::test::deliver_quic_packets(*client, *seven.server);
                }
            }
            arm(n);
            bool                                     threw = false;
            std::vector<qb::io::quic::backend_event> given; // what the drain gave, else what the next one gives
            try {
                given = seven.server->drain_events();
            } catch (std::bad_alloc const &) {
                threw = true;
            }
            const bool reached = disarm(); // false: the drain made no n-th allocation, the sweep's last iteration
            refused += threw ? 1 : 0;
            if (!close_first) {
                seven.server->close(5, "the server's close"); // behind what the refused drain left, if it left any
                given = seven.server->drain_events();
            } else if (threw) {
                given = seven.server->drain_events();
            }
            std::vector<std::uint64_t> closes; // every close told, in its order, connection 0's included
            for (auto const &event : given)
                if (event.type == kind::connection_closed)
                    closes.push_back(event.connection_id);
            char const *const when = close_first ? "close() first, allocation " : "close() after, allocation ";
            char const *const how  = threw ? " refused the drain: told" : " refused nothing: told";
            const auto        told = quic_native_alloc_failure_test::spelled_events(given);
            std::cout << "[  ORDER   ] " << when << n << how << told << '\n';
            ASSERT_FALSE(given.empty()) << "allocation " << n << ": nothing told";
            const bool zero_first = given.front().type == kind::connection_closed && given.front().connection_id == 0;
            EXPECT_TRUE(zero_first) << "allocation " << n << ": connection 0's close is not the first event told";
            EXPECT_EQ(closes.size(), 8u) << "allocation " << n << ": not every close was told once:" << spelled(closes);
            const bool each_once = std::adjacent_find(closes.begin(), closes.end()) == closes.end();
            EXPECT_TRUE(std::is_sorted(closes.begin(), closes.end()) && each_once)
                << "allocation " << n << ": the closes were not told once each, by id:" << spelled(closes);
            if (!reached)
                break;
        }
        ASSERT_LT(n, kBound) << "the sweep never reached the drain's last allocation";
        // The first allocation refuses before any connection's events moved: a second refusal leaves some behind.
        EXPECT_GE(refused, close_first ? 1u : 2u) << "too few refusals of the drain: the sweep proves nothing";
    }
}

namespace quic_native_alloc_failure_credit_test {

using quic_native_alloc_failure_test::arm;
using quic_native_alloc_failure_test::disarm;

/// The one line the refusal writes (`detail::refuse_endpoint_destroyed_under_its_frames()`), the part a death test matches.
constexpr char const *refused = "a QUIC endpoint was destroyed from inside one of its own handlers or calls";

/// The child's stderr holds the refusal's line and no sanitizer report: the frame the endpoint was destroyed under stopped
/// the process when control returned to it, before it read anything freed.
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

/// A client whose `connected` handler gives a credit its backend refuses, the `nth` allocation from the credit on made to
/// fail: under the dispatch, the refusal's drain runs at once (`act_on_backend()`), and a datagram the system refuses
/// waits for its flush, which fails the transport. The closes told while the credit is on the stack are counted -- the
/// failed transport's own close is told there, in place, when the allocation that queues it fails -- and their handler
/// runs what the case armed.
class CreditsAtItsConnected final : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    qb::io::test::FakeQuicBackend *raw            = nullptr;
    std::size_t                    nth            = 0;     ///< the allocation from the credit on that fails
    bool                           fired          = false; ///< it was reached, and failed
    std::size_t                    told_in_credit = 0;     ///< closes told while the credit is on the stack
    std::function<void()>          at_close_in_credit;     ///< run by such a close's handler

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &) override {
        qb::io::quic::packet oversized; // a datagram the UDP socket refuses at once (EMSGSIZE): its flush fails the transport
        oversized.remote = raw->last_remote;
        oversized.local  = raw->last_local;
        oversized.payload.assign(qb::io::udp::socket::MaxDatagramSize + 8192, std::byte{'z'});
        raw->queued_packets.push_back(std::move(oversized));
        raw->throw_on_next_credit = true;
        _in_credit                = true;
        arm(nth);
        try {
            extend_stream_credit(0, 0, 1);
        } catch (...) {
            // the backend's refusal, or an allocation's: the credit's own word, not the case's
        }
        fired      = disarm();
        _in_credit = false;
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &) override {
        if (!_in_credit)
            return;
        ++told_in_credit;
        if (auto act = std::exchange(at_close_in_credit, nullptr)) // out of the endpoint first: it may destroy the endpoint
            act();
    }

private:
    bool _in_credit = false;
};

/// One pass: a client connected, its `connected` handler's credit made with the `nth` allocation failing. Returns the
/// client, for the case to read; `at_close` runs in the handler of a close told under the credit.
inline std::unique_ptr<CreditsAtItsConnected>
a_pass(std::size_t nth, std::function<void(std::unique_ptr<CreditsAtItsConnected> &)> const &at_close) {
    auto  fake = std::make_unique<qb::io::test::FakeQuicBackend>();
    auto *raw  = fake.get();
    auto  ep   = std::make_unique<CreditsAtItsConnected>(std::unique_ptr<qb::io::quic::backend>(std::move(fake)));
    ep->raw    = raw;
    ep->nth    = nth;
    if (!ep->connect(qb::io::uri{"quic://127.0.0.1:4433"}))
        return nullptr;
    if (at_close)
        ep->at_close_in_credit = [&ep, &at_close] {
            at_close(ep);
        };
    raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 0, 0, 0, "h3", {}});
    try {
        ep->poll();
    } catch (std::bad_alloc const &) {
        // an allocation the drains held, let go at the poll's end: the pass's own outcome
    }
    if (ep)
        ep->at_close_in_credit = nullptr;
    return ep;
}

} // namespace quic_native_alloc_failure_credit_test

/**
 * @test An endpoint destroyed by the handler of the close its failed transport tells in place, under a credit given under
 *       a dispatch, is refused
 * @brief Huly QB-1284: a credit a handler gives under a dispatch runs under no frame of its own and no call's scope --
 *        no code of the program runs under its backend's own method; what the backend's refusal drains at once
 *        (`act_on_backend()`) runs under frames of its own, which share the mark of the dispatch's drain. One code of the
 *        program runs there: a failed transport's own close, told in place when the allocation that queues it fails
 *        (every other close a failure under a dispatch makes waits for the drain on the stack). Every allocation from the
 *        credit on failed in turn: the one that tells that close under the credit is found, and the endpoint destroyed by
 *        its handler -- refused as the handler returns, before anything of the endpoint is read.
 */
TEST(QuicNativeAllocFailureDeathTest, AnEndpointDestroyedByTheCloseItsFailedTransportTellsInPlaceUnderACreditIsRefused) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_native_alloc_failure_credit_test;
    qb::io::async::init();
    std::size_t in_place = 0, fired = 0;
    for (std::size_t n = 1; n < kBound; ++n) {
        const auto ep = t::a_pass(n, nullptr);
        ASSERT_NE(ep, nullptr) << "the client did not connect";
        if (!ep->fired)
            break; // the credit made fewer allocations: every one was failed in turn
        ++fired;
        if (ep->told_in_credit == 1 && in_place == 0)
            in_place = n;
        EXPECT_LE(ep->told_in_credit, 1u) << "allocation " << n << ": the failed transport's close was told twice under the credit";
    }
    std::cout << "[  ALLOC   ] a credit under a dispatch: " << fired << " allocation(s) failed in turn; the close told in place at " << in_place
              << '\n';
    ASSERT_GE(fired, 1u) << "the credit made no allocation: the sweep proves nothing";
    ASSERT_NE(in_place, 0u) << "no failure told the failed transport's close under the credit: the case proves nothing";
    const auto destroyed = [in_place] {
        static_cast<void>(t::a_pass(in_place, [](std::unique_ptr<t::CreditsAtItsConnected> &ep) { ep.reset(); }));
        std::fprintf(stderr, "PRECONDITION NOT HELD: the close's handler destroyed nothing, or the process went on\n");
        std::_Exit(3);
    };
    EXPECT_DEATH(destroyed(), ::testing::MakeMatcher(new t::refused_before_any_report)) << "allocation " << in_place;
}

namespace quic_session_set_up_test {

/// The TLS session made last, and what OpenSSL allocated while qb set it up: from its creation until qb gave it its
/// connection (its application data), the set-up's last call. Or its context's own set-up: from its creation until its
/// session's.
struct set_up {
    bool                     on         = false; ///< a case below runs: the sessions of the others are not watched
    bool                     of_context = false; ///< the context's set-up is the one watched
    bool                     of_start   = false; ///< all of the next start is, from its first allocation to its set-up's last call
    SSL_CTX                 *context    = nullptr;
    SSL                     *session    = nullptr;
    std::vector<std::size_t> sizes;       ///< of each allocation, in order
    std::size_t              refuse  = 0; ///< refuses the allocation of this rank, from 1; 0: none
    bool                     refused = false;
    bool                     early   = false; ///< refused before the session was made: in what its context is given, the key among it
    bool                     made    = false; ///< the start watched whole ended: its session has its connection
} watched;

/// Every allocation OpenSSL makes on `counting`, wherever it is made: set by a case that measures one call.
std::size_t *counting = nullptr;

bool
refuses(std::size_t const size) {
    if (counting)
        ++*counting;
    if (watched.of_start) {
        if (watched.made || (watched.session && SSL_get_app_data(watched.session))) {
            watched.made = true;
            return false;
        }
        watched.sizes.push_back(size);
        if (watched.sizes.size() != watched.refuse)
            return false;
        watched.early          = !watched.session;
        return watched.refused = true;
    }
    if (watched.of_context ? !watched.context || watched.session : !watched.session || SSL_get_app_data(watched.session))
        return false;
    watched.sizes.push_back(size);
    if (watched.sizes.size() != watched.refuse)
        return false;
    return watched.refused = true;
}

void *
allocate(std::size_t size, char const *, int) {
    return refuses(size) ? nullptr : std::malloc(size);
}

void *
reallocate(void *at, std::size_t size, char const *, int) {
    return refuses(size) ? nullptr : std::realloc(at, size);
}

void
release(void *at, char const *, int) {
    std::free(at);
}

/// Before OpenSSL's first allocation, or OpenSSL refuses them.
const bool allocations_are_ours = CRYPTO_set_mem_functions(allocate, reallocate, release) == 1;

void
made(void *session, void *, CRYPTO_EX_DATA *, int, long, void *) {
    if (!watched.on)
        return;
    watched.session = static_cast<SSL *>(session);
    if (!watched.of_context && !watched.of_start)
        watched.sizes.clear();
}

void
context_made(void *context, void *, CRYPTO_EX_DATA *, int, long, void *) {
    if (!watched.on)
        return;
    watched.context = static_cast<SSL_CTX *>(context);
    if (watched.of_context)
        watched.sizes.clear();
}

void
gone(void *session, void *, CRYPTO_EX_DATA *, int, long, void *) {
    if (watched.session == session)
        watched.session = nullptr;
}

void
context_gone(void *context, void *, CRYPTO_EX_DATA *, int, long, void *) {
    if (watched.context == context)
        watched.context = nullptr;
}

/// The allocation of rank `rank` in the next session's set-up, or in its context's, is refused; 0: none is.
void
refuse(std::size_t const rank, bool const of_context = false) {
    static const int session = SSL_get_ex_new_index(0, nullptr, made, nullptr, gone);
    static const int context = SSL_CTX_get_ex_new_index(0, nullptr, context_made, nullptr, context_gone);
    ASSERT_TRUE(session >= 0 && context >= 0);
    watched            = {};
    watched.on         = true;
    watched.of_context = of_context;
    watched.refuse     = rank;
}

enum class call { server_name, host_check, address_check, alpn, client_role, client_connection, server_role, server_connection };

/// The call as OpenSSL names it: what the refused start says.
inline char const *
spelled(call c) {
    switch (c) {
        case call::server_name:
            return "SSL_set_tlsext_host_name";
        case call::host_check:
        case call::address_check:
            return "X509_VERIFY_PARAM set-up";
        case call::alpn:
            return "SSL_set_alpn_protos";
        case call::client_role:
            return "SSL_set_connect_state";
        case call::server_role:
            return "SSL_set_accept_state";
        case call::client_connection:
        case call::server_connection:
            return "SSL_set_app_data";
    }
    return "?";
}

const qb::io::endpoint server_endpoint{"127.0.0.1", 4433};
const qb::io::endpoint client_endpoint{"127.0.0.1", 54321};
/// Of odd lengths with their terminator or prefix, which no object OpenSSL allocates has.
const std::string name     = std::string(61, 'a') + "." + std::string(60, 'b') + ".example";
const std::string protocol = std::string(212, 'q');

/// Whether the call is made for a client that verifies its peer alone.
inline bool
verifies(call c) {
    return c == call::host_check || c == call::address_check;
}

qb::io::quic::tls_config
client_tls(call c, bool const verify) {
    qb::io::quic::tls_config tls;
    tls.server_name = c == call::address_check ? "127.0.0.1" : name;
    tls.verify_peer = verify;
    return tls;
}

std::unique_ptr<qb::io::quic::backend>
listener(std::string const &certificate = qb::io::test::ssl_resource_path("cert.pem"),
         std::string const &key         = qb::io::test::ssl_resource_path("key.pem")) {
    auto                     server = qb::io::quic::make_native_backend();
    qb::io::quic::settings   no_retry; // the client's first flight makes the connection
    qb::io::quic::tls_config tls;
    no_retry.enable_stateless_retry = false;
    tls.certificate_file            = certificate;
    tls.private_key_file            = key;
    server->configure(no_retry);
    server->start_server(server_endpoint, {protocol}, tls);
    return server;
}

/// The ranks, in its session's set-up, of the allocations of each call.
struct ranks {
    std::size_t first = 0, last = 0; ///< [first, last)
};

/// What OpenSSL allocated as `of` started: in its session's set-up, or in its context's.
inline std::vector<std::size_t>
sizes_of(qb::io::quic::backend &of, qb::io::quic::tls_config const &tls, bool const of_context = false) {
    refuse(0, of_context);
    of.start_client(client_endpoint, server_endpoint, {protocol}, tls);
    return watched.sizes;
}

/// The ranks, in its context's set-up, of the allocations of the trust store of a client that verifies: what it allocates
/// more than one that does not, before the session.
inline ranks
ranks_of_the_trust_store(qb::io::quic::tls_config tls) {
    static_cast<void>(sizes_of(*qb::io::quic::make_native_backend(), tls, true)); // what OpenSSL allocates once and keeps
    const auto verified   = sizes_of(*qb::io::quic::make_native_backend(), tls, true);
    tls.verify_peer       = false;
    const auto unverified = sizes_of(*qb::io::quic::make_native_backend(), tls, true);
    if (verified.size() <= unverified.size())
        return {};
    const auto at    = std::mismatch(unverified.begin(), unverified.end(), verified.begin());
    const auto after = static_cast<std::size_t>(unverified.end() - at.first); // the session's own creation
    if (!std::equal(at.first, unverified.end(), verified.end() - static_cast<std::ptrdiff_t>(after)))
        return {};
    return {static_cast<std::size_t>(at.second - verified.begin()) + 1, verified.size() - after + 1};
}

inline ranks
ranks_of(call c) {
    const auto rank_of = [](std::vector<std::size_t> const &sizes, std::size_t size, std::size_t from) {
        return static_cast<std::size_t>(std::find(sizes.begin() + static_cast<std::ptrdiff_t>(from), sizes.end(), size) - sizes.begin()) + 1;
    };
    // The last call's, counted on a session of the case's own.
    std::size_t connection = 0;
    {
        const std::unique_ptr<SSL_CTX, void (*)(SSL_CTX *)> context(SSL_CTX_new(TLS_method()), SSL_CTX_free);
        const std::unique_ptr<SSL, void (*)(SSL *)>         session(SSL_new(context.get()), SSL_free);
        int                                                 anything = 0;
        counting                                                     = &connection;
        SSL_set_app_data(session.get(), &anything);
        counting = nullptr;
    }
    auto       client     = qb::io::quic::make_native_backend();
    const auto sizes      = sizes_of(*client, client_tls(call::server_name, false));
    const auto after      = sizes.size() + 1;
    const auto named      = rank_of(sizes, name.size() + 1, 0);
    const auto negotiated = rank_of(sizes, protocol.size() + 1, named);
    if (named >= after || negotiated >= after || negotiated + connection >= after)
        return {}; // not the set-up this case knows
    switch (c) {
        case call::server_name:
            return {named, named + 1};
        case call::host_check:
        case call::address_check: { // right after the name: what a client that verifies allocates more
            const auto unverified = sizes_of(*qb::io::quic::make_native_backend(), client_tls(c, false)).size();
            const auto verified   = sizes_of(*qb::io::quic::make_native_backend(), client_tls(c, true)).size();
            return {named + 1, named + 1 + verified - unverified};
        }
        case call::alpn:
            return {negotiated, negotiated + 1};
        case call::client_role:
            return {negotiated + 1, after - connection};
        case call::client_connection:
            return {after - connection, after};
        case call::server_role:
        case call::server_connection:
            break;
    }
    // A server's role allocates what a client's does, just before the last call too.
    const auto role   = after - connection - (negotiated + 1);
    auto       server = listener();
    const auto flight = client->drain_packets();
    refuse(0);
    for (auto const &packet : flight)
        server->on_udp_datagram({packet.local, packet.remote, packet.payload});
    const auto end = watched.sizes.size() + 1;
    if (end <= connection + role
        || !std::equal(sizes.begin() + static_cast<std::ptrdiff_t>(negotiated), sizes.end(),
                       watched.sizes.end() - static_cast<std::ptrdiff_t>(role + connection)))
        return {};
    return c == call::server_role ? ranks{end - connection - role, end - connection} : ranks{end - connection, end};
}

/// What a program left in the thread's OpenSSL queue: an entry, under a mark, another above it.
void
leave_two_entries() {
    ERR_clear_error();
    ERR_raise(ERR_LIB_USER, 41);
    ERR_set_mark();
    ERR_raise(ERR_LIB_USER, 42);
}

/// The queue's reasons, oldest first, its mark's place given by "|"; the queue is empty after.
std::string
taken_queue() {
    std::string all;
    const auto  last = ERR_peek_last_error();
    const bool  kept = ERR_pop_to_mark() == 1;
    while (const auto entry = ERR_get_error())
        all += (ERR_GET_LIB(entry) == ERR_LIB_USER ? "" : "not the program's ") + std::to_string(ERR_GET_REASON(entry)) + " ";
    if (kept)
        all += "| " + std::string(ERR_GET_LIB(last) == ERR_LIB_USER ? "" : "not the program's ") + std::to_string(ERR_GET_REASON(last));
    return all;
}

/// Both sides driven until both were told connected, or one a close, or kHang went; `before` runs ahead of each side's reads.
std::string
connect(qb::io::quic::backend &client, qb::io::quic::backend &server, std::uint64_t &id, void (*before)() = [] {}) {
    using kind           = qb::io::quic::backend_event::kind;
    bool       client_up = false, server_up = false;
    const auto deadline = std::chrono::steady_clock::now() + kHang;
    while (!(client_up && server_up) && std::chrono::steady_clock::now() < deadline) {
        for (auto *const side : {&client, &server})
            if (const auto now = std::chrono::steady_clock::now(); side->next_timeout() <= now)
                side->on_timeout(now);
        before();
        qb::io::test::deliver_quic_packets(client, server);
        before();
        qb::io::test::deliver_quic_packets(server, client);
        for (auto const &event : client.drain_events()) {
            client_up |= event.type == kind::connected;
            if (event.type == kind::connection_closed)
                return "the client was told a close: " + event.text;
        }
        for (auto const &event : server.drain_events()) {
            if (event.type == kind::connected) {
                server_up = true;
                id        = event.connection_id;
            }
            if (event.type == kind::connection_closed)
                return "the server was told a close: " + event.text;
        }
    }
    return client_up && server_up ? "connected" : "neither connected nor told";
}

class QuicSessionSetUp : public ::testing::TestWithParam<call> {
protected:
    void
    SetUp() override {
        ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
        ASSERT_TRUE(allocations_are_ours) << "OpenSSL allocated before this binary's functions were given to it";
    }
    void
    TearDown() override {
        watched = {};
        ERR_clear_error();
    }
};

} // namespace quic_session_set_up_test

using quic_session_set_up_test::QuicSessionSetUp;

/**
 * @test A start whose TLS session an OpenSSL call refused is refused, and leaves nothing: a client's throws and can be made
 *       again; a server holds no connection, and the client's next Initial is accepted
 * @brief Huly QB-1284: the set-up read what some of its calls answered. An allocation refused in another -- one case each --
 *        left a session set up in part, and the start went on: a client connected without its server name; one was told
 *        that the peer agreed no protocol, when it had offered none; one lost its role, and was told a close at its
 *        first write; a server held a connection its callbacks could not find until its handshake timed out. Every
 *        allocation of the call is refused in turn. The start's error names the call, and the program's own entries in the
 *        thread's OpenSSL queue stay, in order, their mark too -- OpenSSL empties the queue itself as it loads a server's
 *        certificate chain, or the trust store of a client that verifies its peer: there, none of the set-up's is left.
 */
TEST_P(QuicSessionSetUp, ACallOpensslRefusesRefusesTheStartAndLeavesNothing) {
    namespace t      = quic_session_set_up_test;
    const auto  each = t::ranks_of(GetParam());
    std::string refusal;
    const bool  accepted = GetParam() == t::call::server_role || GetParam() == t::call::server_connection;
    ASSERT_LT(each.first, each.last) << "the set-up makes no such call, or not where it did";
    for (auto rank = each.first; rank < each.last; ++rank) {
        SCOPED_TRACE("allocation " + std::to_string(rank - each.first + 1) + " of " + std::to_string(each.last - each.first));
        auto          client = qb::io::quic::make_native_backend(), server = t::listener();
        std::uint64_t id = 0;
        refusal.clear();
        if (!accepted) {
            t::leave_two_entries();
            t::refuse(rank);
            try {
                client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, t::client_tls(GetParam(), t::verifies(GetParam())));
            } catch (std::runtime_error const &e) {
                refusal = e.what();
            }
            ASSERT_TRUE(t::watched.refused) << "the case refused nothing";
            ASSERT_NE(refusal, "") << "the start went on with a session set up in part";
            EXPECT_TRUE(!t::watched.session && !t::watched.context) << "the session set up in part is kept";
            const auto left = t::taken_queue();
            EXPECT_EQ(left.find("not the program's"), std::string::npos) << left;
            EXPECT_TRUE(t::verifies(GetParam()) || left == "41 | 42") << left;
            EXPECT_EQ(client->next_timeout(), std::chrono::steady_clock::time_point::max());
            EXPECT_TRUE(client->drain_packets().empty() && client->drain_events().empty());
            t::refuse(0);
            client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, t::client_tls(GetParam(), false)); // the same object
        } else {
            client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, t::client_tls(GetParam(), false));
            const auto flight    = client->drain_packets();
            const auto hand_over = [&] {
                for (auto const &packet : flight)
                    server->on_udp_datagram({packet.local, packet.remote, packet.payload});
            };
            const auto before = server->current_stats();
            t::leave_two_entries();
            t::refuse(rank);
            try {
                hand_over();
            } catch (std::runtime_error const &e) {
                refusal = e.what();
            }
            ASSERT_TRUE(t::watched.refused) << "the case refused nothing";
            ASSERT_NE(refusal, "") << "the server went on with a session set up in part";
            EXPECT_TRUE(!t::watched.session && !t::watched.context) << "the session set up in part is kept";
            const auto left = t::taken_queue();
            EXPECT_EQ(left.find("not the program's"), std::string::npos) << left;
            const auto after = server->current_stats();
            EXPECT_EQ(after.active_connections, 0u) << "a connection is held";
            EXPECT_EQ(std::memcmp(&before, &after, sizeof before), 0) << "a counter moved";
            EXPECT_EQ(server->next_timeout(), std::chrono::steady_clock::time_point::max());
            EXPECT_TRUE(server->drain_packets().empty() && server->drain_events().empty());
            t::refuse(0);
            hand_over(); // the client's next Initial carries the same ids
        }
        EXPECT_NE(refusal.find(t::spelled(GetParam())), std::string::npos) << refusal;
        ASSERT_EQ(t::connect(*client, *server, id), "connected");
        EXPECT_EQ(id, 1u) << "the refused connection took an id";
        // The session made last is the server's: the name it was sent.
        const char *const sent = t::watched.session ? SSL_get_servername(t::watched.session, TLSEXT_NAMETYPE_host_name) : nullptr;
        EXPECT_EQ(std::string(sent ? sent : ""), t::client_tls(GetParam(), false).server_name) << "the server was not sent the client's name";
        EXPECT_EQ(server->current_stats().active_connections, 1u);
    }
    std::cout << "[  SET-UP  ] " << each.last - each.first << " allocation(s) refused in turn; the last start said: " << refusal << '\n';
}

INSTANTIATE_TEST_SUITE_P(OpenSSL, QuicSessionSetUp,
                         ::testing::Values(quic_session_set_up_test::call::server_name, quic_session_set_up_test::call::host_check,
                                           quic_session_set_up_test::call::address_check, quic_session_set_up_test::call::alpn,
                                           quic_session_set_up_test::call::client_role, quic_session_set_up_test::call::client_connection,
                                           quic_session_set_up_test::call::server_role, quic_session_set_up_test::call::server_connection),
                         [](auto const &info) -> std::string {
                             switch (info.param) {
                                 case quic_session_set_up_test::call::server_name:
                                     return "ServerName";
                                 case quic_session_set_up_test::call::host_check:
                                     return "HostCheck";
                                 case quic_session_set_up_test::call::address_check:
                                     return "AddressCheck";
                                 case quic_session_set_up_test::call::alpn:
                                     return "Alpn";
                                 case quic_session_set_up_test::call::client_role:
                                     return "ClientRole";
                                 case quic_session_set_up_test::call::client_connection:
                                     return "ClientConnection";
                                 case quic_session_set_up_test::call::server_role:
                                     return "ServerRole";
                                 default:
                                     return "ServerConnection";
                             }
                         });

namespace quic_session_set_up_test {

/// A server on the loop, and what it was told.
class Listening final : public qb::io::async::quic::endpoint {
public:
    std::vector<std::uint64_t> up, closed;
    std::string                read; ///< of every stream, in the order told

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        up.push_back(ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        closed.push_back(ev.connection_id);
    }
    void
    dispatch(qb::io::async::quic::event::stream_data const &ev) override {
        read += ev.payload;
    }
};

/// A client the case drives by hand behind a socket of its own: the server reads what the case sent, when it runs its loop.
struct Remote {
    std::unique_ptr<qb::io::quic::backend> client = qb::io::quic::make_native_backend();
    qb::io::udp::socket                    socket;
    qb::io::endpoint                       here, server;
    std::vector<qb::io::quic::packet>      flight; ///< its first, kept to be sent again
    bool                                   up = false;
    std::string                            closed; ///< the text of the close it was told

    bool
    start(qb::io::endpoint const &to) {
        if (!socket.init(AF_INET) || socket.bind_v4(0, "127.0.0.1") != 0 || socket.set_nonblocking(true) != 0)
            return false;
        here.as_in("127.0.0.1", socket.local_endpoint().port());
        server = to;
        client->start_client(here, server, {protocol}, client_tls(call::server_role, false));
        flight = client->drain_packets();
        return !flight.empty();
    }
    void
    send(std::span<const qb::io::quic::packet> packets) const {
        for (auto const &packet : packets)
            socket.write(packet.payload.data(), packet.payload.size(), server);
    }
    /// What the server sent, read; what is due, done; what this side has to send, sent.
    void
    turn() {
        std::array<std::byte, 65536> buffer;
        qb::io::endpoint             from;
        for (int size; (size = socket.read(buffer.data(), buffer.size(), from)) > 0;)
            client->on_udp_datagram({server, here, std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(size))});
        if (const auto now = std::chrono::steady_clock::now(); client->next_timeout() <= now)
            client->on_timeout(now);
        for (auto const &event : client->drain_events()) {
            up |= event.type == qb::io::quic::backend_event::kind::connected;
            if (event.type == qb::io::quic::backend_event::kind::connection_closed)
                closed = event.text;
        }
        send(client->drain_packets());
    }
};

} // namespace quic_session_set_up_test

/**
 * @test A server's start that an OpenSSL allocation refuses, whichever it is, ends in the event loop: nothing of it is kept, the
 *       connections it serves go on, and the client's next datagram makes the connection
 * @brief Huly QB-1284: the refused start leaves the endpoint's read by an exception, as a refused SSL_new()'s did in 3.3.0; the
 *        loop contains it. An endpoint listens on the loop, a connection up; another client's first flight comes, that
 *        connection's data behind it. Every allocation OpenSSL makes for the server's start, its certificate and key read,
 *        is refused in turn. OpenSSL does without some of them, and answers that it read a key it holds in part: such a
 *        start goes on, and its client connects, or is told that the handshake failed. Once the session is made, no start
 *        goes on that its client cannot connect to.
 */
TEST(QuicNativeAllocFailure, AServersStartRefusedByOpensslEndsInTheLoopAndTheClientsNextDatagramIsServed) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_session_set_up_test;
    ASSERT_TRUE(t::allocations_are_ours) << "OpenSSL allocated before this binary's functions were given to it";
    struct stop_watching {
        ~stop_watching() {
            t::watched = {};
            ERR_clear_error();
        }
    } const at_end;
    qb::io::async::init();
    t::Listening           server;
    qb::io::quic::settings no_retry; // the client's first flight makes the connection
    no_retry.enable_stateless_retry = false;
    server.set_settings(no_retry);
    ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, qb::io::test::ssl_resource_path("cert.pem"),
                              qb::io::test::ssl_resource_path("key.pem"), {t::protocol}));
    qb::io::endpoint at;
    at.as_in("127.0.0.1", server.local_endpoint().port());
    std::vector<t::Remote *> remotes;
    const auto               until = [&](auto const &done) {
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (!done() && std::chrono::steady_clock::now() < deadline) {
            EXPECT_NO_THROW(static_cast<void>(qb::io::async::run(EVRUN_NOWAIT))) << "an exception left the loop";
            for (auto *const remote : remotes)
                remote->turn();
        }
        return done();
    };
    t::Remote other;
    ASSERT_TRUE(other.start(at));
    other.send(other.flight);
    remotes = {&other};
    ASSERT_TRUE(until([&] { return other.up && server.up.size() == 1; })) << "the first client did not connect";
    const auto    stream  = other.client->open_stream(0, qb::io::quic::stream_direction::bidirectional);
    std::uint64_t id      = server.up.back();
    std::size_t   refused = 0, went_on = 0, failed = 0;
    for (std::size_t rank = 1; rank < 100'000; ++rank) {
        SCOPED_TRACE("allocation " + std::to_string(rank));
        t::Remote next;
        ASSERT_TRUE(next.start(at));
        const auto before = server.stats();
        const auto told   = server.up.size() + server.closed.size();
        server.read.clear();
        next.send(std::span(next.flight).first(1)); // a flight of two datagrams: the second alone would make a connection ngtcp2 ends
        other.client->send_stream_data(0, stream, bytes_of("behind"), false);
        other.send(other.client->drain_packets());
        t::refuse(0);
        t::watched.of_start = true;
        t::watched.refuse   = rank;
        const auto deadline = std::chrono::steady_clock::now() + kHang;
        while (!t::watched.refused && !t::watched.made && std::chrono::steady_clock::now() < deadline) // the server alone moves
            ASSERT_NO_THROW(static_cast<void>(qb::io::async::run(EVRUN_NOWAIT))) << "an exception left the loop";
        const bool fired = t::watched.refused, early = t::watched.early;
        ASSERT_TRUE(fired || t::watched.made) << "the client's flight started nothing";
        const bool started = server.stats().active_connections != before.active_connections;
        if (!started) {
            ++refused;
            EXPECT_TRUE(!t::watched.session && !t::watched.context) << "a session set up in part is kept";
            EXPECT_EQ(server.up.size() + server.closed.size(), told) << "something was told of the refused connection";
        } else
            went_on += fired;
        t::watched = {};
        next.send(next.flight); // the rest of it, and what the client sends again when no answer comes
        remotes = {&other, &next};
        ++id; // one connection a client, whatever was refused
        ASSERT_TRUE(until([&] { return ((next.up && server.up.back() == id) || !next.closed.empty()) && server.read == "behind"; }))
            << (next.up || !next.closed.empty() ? "the connection served before got nothing more" : "the client was answered nothing");
        if (next.closed.empty()) {
            EXPECT_EQ(server.stats().active_connections, 2u);
            next.client->close(0, "done");
        } else {
            EXPECT_TRUE(fired && started && early) << "the client did not connect: " << next.closed;
            ++failed;
        }
        ASSERT_TRUE(until([&] { return server.closed.size() == rank; })) << "the server was not told the client's close";
        EXPECT_EQ(server.closed.back(), id) << "the refused connection took an id";
        EXPECT_EQ(server.stats().active_connections, 1u);
        if (!fired)
            break; // the start made fewer allocations: every one was refused once
    }
    std::cout << "[  ALLOC   ] a server's start: " << refused << " allocation(s) refused it, " << went_on << " it did without, " << failed
              << " of them to a handshake that failed\n";
    EXPECT_TRUE(other.closed.empty()) << "the connection served before ended: " << other.closed;
    EXPECT_GT(refused, 0u) << "no allocation refused the start: the case proves nothing";
}

/**
 * @test Entries a program left in the thread's OpenSSL queue refuse no start and end no connection: a client's, a server's,
 *       or one during the handshake; nothing of a start's own stays in the queue
 * @brief Huly QB-1284: the call that sets a session's role answers by the queue alone, and what the program left there is not
 *        its answer. Two entries, one under a mark, are laid before the listen, before the connect, before the first datagram
 *        is accepted and before each datagram after it. They do not outlive a start that is served, in 3.3.0 as now: OpenSSL
 *        empties the queue itself as it loads a server's certificate chain, and at a handshake's first step.
 */
TEST(QuicNativeAllocFailure, EntriesTheProgramLeftInTheQueueRefuseNoStartAndEndNoConnection) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t = quic_session_set_up_test;
    struct clean_queue {
        ~clean_queue() {
            ERR_clear_error();
        }
    } const at_end;
    const auto nothing_added = [](char const *when) {
        const auto left = t::taken_queue();
        EXPECT_EQ(left.find("not the program's"), std::string::npos) << when << ": " << left;
    };
    t::leave_two_entries();
    auto server = t::listener();
    nothing_added("the listen");

    auto client = qb::io::quic::make_native_backend();
    t::leave_two_entries();
    client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, t::client_tls(t::call::server_name, false));
    nothing_added("the connect");

    const auto flight = client->drain_packets();
    ASSERT_FALSE(flight.empty());
    for (auto const &packet : flight) {
        t::leave_two_entries();
        server->on_udp_datagram({packet.local, packet.remote, packet.payload});
        nothing_added("the accept");
    }
    EXPECT_EQ(server->current_stats().active_connections, 1u) << "the client's Initial made no connection";

    std::uint64_t id = 0;
    EXPECT_EQ(t::connect(*client, *server, id, [] { t::leave_two_entries(); }), "connected");
    nothing_added("the handshake");
}

/**
 * @test A server's name TLS cannot carry refuses the start; a certificate that is not one refuses the listen; neither leaves an
 *       entry of its own in the thread's OpenSSL queue
 * @brief Huly QB-1284: a name longer than 255 octets was dropped, and the client connected without one. A name OpenSSL will
 *        not check a certificate against (4.0 validates it) starts all the same: no certificate is accepted for it.
 */
TEST(QuicNativeAllocFailure, WhatTheProgramGaveWrongIsRefusedAndLeavesNoOpensslEntryOfItsOwn) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";
    namespace t     = quic_session_set_up_test;
    auto client     = qb::io::quic::make_native_backend();
    auto tls        = t::client_tls(t::call::server_name, false);
    tls.server_name = std::string(256, 'n');
    t::leave_two_entries();
    EXPECT_THROW(client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, tls), std::runtime_error);
    EXPECT_EQ(t::taken_queue(), "41 | 42");
    tls.server_name = "not a host's name";
    tls.verify_peer = true;
    EXPECT_NO_THROW(client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, tls));
    EXPECT_EQ(ERR_peek_error(), 0ul);

    auto                     server = qb::io::quic::make_native_backend();
    qb::io::quic::tls_config wrong;
    wrong.certificate_file = qb::io::test::ssl_resource_path("key.pem"); // no certificate in it
    wrong.private_key_file = qb::io::test::ssl_resource_path("key.pem");
    EXPECT_THROW(server->start_server(t::server_endpoint, {t::protocol}, wrong), std::runtime_error);
    EXPECT_EQ(ERR_peek_error(), 0ul) << "the refused certificate's entries stay in the thread's queue";
    ERR_clear_error();
}

/**
 * @test A trust store that an allocation refused, in part or whole, refuses no start, and no peer is accepted whose
 *       certificate the store does not hold
 * @brief Huly QB-1284: SSL_CTX_set_default_verify_paths()'s answer is not read, as in 3.3.0: it says 1 for a file it could
 *        not load too, and the handshake decides. Each allocation of the call is refused in turn, the environment naming
 *        the certificate the server presents; none refused, the client connects. The store is read once the client started,
 *        and no entry of the call's stays in the thread's OpenSSL queue. A certificate the store holds may be refused all
 *        the same: what the refused allocation was to hold of it is missing.
 */
TEST(QuicNativeAllocFailure, ATrustStoreAnAllocationRefusedRefusesNoStartAndEveryPeerItCannotVerify) {
    namespace t            = quic_session_set_up_test;
    const auto committed   = std::filesystem::path(__FILE__).lexically_normal().parent_path().parent_path() / "resources" / "ssl";
    const auto certificate = (committed / "cert.pem").string(), key = (committed / "key.pem").string(); // they name localhost
    struct stop_watching {
        ~stop_watching() {
            t::watched = {};
            ERR_clear_error();
        }
    } const at_end;
    ASSERT_TRUE(t::allocations_are_ours && std::filesystem::exists(certificate) && std::filesystem::exists(key));
    const qb::io::test::scoped_ssl_cert_file trusted{certificate};
    qb::io::quic::tls_config                 tls;
    tls.server_name = "localhost";
    const auto each = t::ranks_of_the_trust_store(tls);
    ASSERT_LT(each.first, each.last) << "the set-up loads no store, or not where it did";
    std::size_t up = 0, refused = 0;
    const auto  start = [&](std::size_t const rank) {
        SCOPED_TRACE("allocation " + std::to_string(rank));
        auto          client = qb::io::quic::make_native_backend(), server = t::listener(certificate, key);
        std::uint64_t id = 0;
        t::leave_two_entries();
        t::refuse(rank, true);
        ASSERT_NO_THROW(client->start_client(t::client_endpoint, t::server_endpoint, {t::protocol}, tls));
        ASSERT_EQ(t::watched.refused, rank != 0) << "the case refused nothing";
        const auto left = t::taken_queue();
        EXPECT_EQ(left.find("not the program's"), std::string::npos) << left;
        auto *const held = X509_STORE_get1_all_certs(SSL_CTX_get_cert_store(t::watched.context));
        const bool  has  = sk_X509_num(held) > 0;
        sk_X509_pop_free(held, X509_free);
        t::refuse(0);
        const auto told = t::connect(*client, *server, id);
        EXPECT_NE(told, "neither connected nor told");
        EXPECT_TRUE(has || told != "connected") << "a peer was accepted that the client's store does not know";
        ++(told == "connected" ? up : refused);
    };
    ASSERT_NO_FATAL_FAILURE(start(0));
    ASSERT_EQ(up, 1u) << "the store that nothing refused does not hold the server's certificate: the case proves nothing";
    for (auto rank = each.first; rank < each.last; ++rank)
        ASSERT_NO_FATAL_FAILURE(start(rank));
    EXPECT_GT(refused, 0u) << "every refused allocation left the certificate loaded";
    std::cout << "[  STORE   ] " << each.last - each.first << " allocations refused in turn: " << refused << " peers refused, " << up - 1
              << " accepted, their certificate loaded all the same\n";
}

namespace quic_native_alloc_failure_handler_close_test {

using quic_native_alloc_failure_test::arm_row;
using quic_native_alloc_failure_test::disarm;
using kind  = qb::io::quic::backend_event::kind;
using State = qb::io::async::quic::endpoint::state;

/// The tests' door to an endpoint's timer, as the one to its watcher above.
struct endpoint_timer_event {
    using type = qb::io::async::event::timer *qb::io::async::quic::endpoint::*;
};
inline qb::io::async::event::timer *
timer_of(qb::io::async::quic::endpoint &ep) noexcept {
    return ep.*qb::io::test::private_member<endpoint_timer_event>::pointer;
}

/// The instant of an armed timer, come at once: what the loop does with an expired one -- stopped, its callback run --
/// with no wait for its delay, and once: a whole pass of the loop then read the clock, and on a thread stopped there for
/// longer than the delay that callback had armed, ran it a second time.
inline void
expire(qb::io::async::event::timer &timer) {
    timer.stop();
    timer.feed_event(EV_TIMER);
    ev_invoke_pending(timer.loop);
}

/// An endpoint that writes what it is told into a buffer of its own -- " +5" a peer connected, " -5" its close, " -0" its
/// own -- and runs `at_connected` in the handler of the `act_at`-th `connected`, `at_close` in the first close's: its
/// handlers allocate nothing.
class Told : public qb::io::async::quic::endpoint {
public:
    using endpoint::endpoint;
    std::array<char, 256> told{};
    std::size_t           length = 0;
    std::size_t           closes = 0;
    std::size_t           act_at = 1;
    std::function<void()> at_connected;
    std::function<void()> at_close;

    [[nodiscard]] std::string
    text() const {
        return {told.data(), length};
    }

protected:
    void
    dispatch(qb::io::async::quic::event::connected const &ev) override {
        write('+', ev.connection_id);
        if (at_connected && --act_at == 0)
            run(at_connected);
    }
    void
    dispatch(qb::io::async::quic::event::connection_closed const &ev) override {
        write('-', ev.connection_id);
        ++closes;
        if (at_close)
            run(at_close);
    }

private:
    static void
    run(std::function<void()> &step) {
        std::function<void()> once;
        once.swap(step); // out of the endpoint first: it may destroy the endpoint
        once();
    }
    void
    write(char sign, std::uint64_t id) noexcept {
        const int wrote = std::snprintf(told.data() + length, told.size() - length, " %c%llu", sign, static_cast<unsigned long long>(id));
        if (wrote > 0)
            length = std::min(told.size() - 1, length + static_cast<std::size_t>(wrote));
    }
};

/// The other side of a native endpoint: a native backend on a UDP socket of its own, run by the case between two passes
/// of the loop, never under one.
struct Peer {
    std::unique_ptr<qb::io::quic::backend> side = qb::io::quic::make_native_backend();
    qb::io::udp::socket                    socket;
    qb::io::endpoint                       local;

    Peer() {
        socket.init(AF_INET);
        socket.bind_v4(0, "127.0.0.1");
        socket.set_nonblocking(true);
        local = socket.local_endpoint();
    }

    void
    turn() {
        std::array<char, 4096> read{};
        for (;;) {
            qb::io::endpoint from;
            const auto       got = socket.read(read.data(), read.size(), from);
            if (got <= 0)
                break;
            side->on_udp_datagram({from, local, {reinterpret_cast<std::byte const *>(read.data()), static_cast<std::size_t>(got)}});
        }
        if (const auto now = std::chrono::steady_clock::now(); side->next_timeout() <= now)
            side->on_timeout(now);
        for (auto const &packet : side->drain_packets())
            socket.write(reinterpret_cast<char const *>(packet.payload.data()), packet.payload.size(), packet.remote);
        static_cast<void>(side->drain_events());
    }
};

/// Who closes the endpoint of a case.
enum class closer { its_handler, the_program };

/// What a closed native endpoint told, and what its timer did for it.
struct Outcome {
    bool        handled = false; ///< its last peer was told connected
    bool        refused = false; ///< the allocation armed was reached
    std::string told;            ///< the closes, in order
    std::size_t retries = 0;     ///< the timer passes the closes took
    bool        at_rest = false; ///< the timer is not armed once they are told
};

/// A native endpoint -- a server of `peers` clients, or a client -- closed by the handler of its last `connected`, or by
/// the program once that one returned, the `nth` allocation from the close on and the `refusals - 1` after it refused
/// (`refusals` 0: none). The program calls nothing more: the loop alone runs, each instant of the endpoint's timer come at
/// once.
inline Outcome
closed_with(closer who, bool server, std::size_t peers, std::size_t nth, std::size_t refusals) {
    Outcome                out;
    qb::io::quic::settings settings;
    settings.enable_stateless_retry = false;
    qb::io::quic::tls_config of_server;
    of_server.certificate_file = qb::io::test::ssl_resource_path("cert.pem");
    of_server.private_key_file = qb::io::test::ssl_resource_path("key.pem");
    qb::io::quic::tls_config of_client;
    of_client.server_name = "localhost";
    of_client.verify_peer = false;

    std::vector<std::unique_ptr<Peer>> others;
    for (std::size_t i = 0; i < peers; ++i)
        others.push_back(std::make_unique<Peer>());
    Told       ep{settings};
    const auto close = [&] {
        if (refusals != 0)
            arm_row(nth, refusals);
        ep.close(9, "done");
    };
    ep.act_at       = peers;
    ep.at_connected = [&] {
        out.handled = true;
        if (who == closer::its_handler)
            close();
    };
    if (server) {
        if (!ep.listen(qb::io::uri{"quic://127.0.0.1:0"}, of_server.certificate_file, of_server.private_key_file, {"h3"}))
            return out;
        for (auto &other : others) {
            other->side->configure(settings);
            other->side->start_client(other->local, ep.local_endpoint(), {"h3"}, of_client);
        }
    } else {
        others.front()->side->configure(settings);
        others.front()->side->start_server(others.front()->local, {"h3"}, of_server);
        if (!ep.connect(qb::io::uri{"quic://127.0.0.1:" + std::to_string(others.front()->local.port())}, of_client, {"h3"}))
            return out;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!out.handled && std::chrono::steady_clock::now() < deadline) {
        for (auto &other : others)
            other->turn();
        static_cast<void>(qb::io::async::run(EVRUN_NOWAIT));
    }
    if (out.handled && who == closer::the_program) {
        try {
            close();
        } catch (std::bad_alloc const &) {
            // held by the close to its end: the endpoint is closed
        }
    }
    auto *const       timer = timer_of(ep);
    const std::size_t all   = server ? peers + 1 : 1;
    while (ep.closes < all && timer && timer->is_active() && out.retries < refusals + 8) {
        ++out.retries;
        expire(*timer);
    }
    out.refused = disarm();
    out.told    = ep.text();
    out.told.erase(0, std::min(out.told.find(" -"), out.told.size())); // the peers connect in any order, before every close
    out.at_rest = timer && !timer->is_active() && !timer->is_pending();
    return out;
}

/// A server over the backend double, closed by the handler of its second peer's `connected`, or by the program after it:
/// the backend then holds both peers' closes and the listener's, and its drains of events that would tell them fail as
/// often as the case asks.
struct ClosedServer {
    qb::io::test::FakeQuicBackend *raw = nullptr;
    std::unique_ptr<Told>          ep;
    std::function<void()>          before_the_close; ///< run by the handler, before its close()

    ClosedServer() {
        auto fake = std::make_unique<qb::io::test::FakeQuicBackend>();
        raw       = fake.get();
        ep        = std::make_unique<Told>(std::unique_ptr<qb::io::quic::backend>(std::move(fake)));
    }

    /// Listens, and is told peers 5 and 6 by a poll: the second one's handler closes it, and the drain of events that
    /// follows on the stack fails, or tells the closes. False when it did not listen.
    [[nodiscard]] bool
    is_closed_by_its_handler(bool refused) {
        if (!ep->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""))
            return false;
        ep->act_at       = 2;
        ep->at_connected = [this, refused] {
            raw->close_like_native = true; // close() queues the listener's own close, after its peers'
            raw->queued_events.push_back({kind::connection_closed, 5, 0, 0, "closed", {}});
            raw->queued_events.push_back({kind::connection_closed, 6, 0, 0, "closed", {}});
            if (before_the_close)
                before_the_close();
            ep->close(9, "from a handler");
            raw->throw_on_next_event_drain = refused;
        };
        raw->queued_events.push_back({kind::connected, 5, 0, 0, "h3", {}});
        raw->queued_events.push_back({kind::connected, 6, 0, 0, "h3", {}});
        poll();
        return true;
    }

    /// Listens, is told peers 5 and 6, and is closed by the program: both drains of the close fail. False when it did not
    /// listen, or when the close said nothing of the failure.
    [[nodiscard]] bool
    is_closed_by_the_program() {
        if (!ep->listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""))
            return false;
        raw->queued_events.push_back({kind::connected, 5, 0, 0, "h3", {}});
        raw->queued_events.push_back({kind::connected, 6, 0, 0, "h3", {}});
        poll();
        raw->close_like_native = true;
        raw->queued_events.push_back({kind::connection_closed, 5, 0, 0, "closed", {}});
        raw->queued_events.push_back({kind::connection_closed, 6, 0, 0, "closed", {}});
        raw->event_drain_throws = 2;
        try {
            ep->close(9, "done");
        } catch (std::runtime_error const &) {
            return raw->event_drain_throws == 0;
        }
        return false;
    }

    /// Closed by either, its closes left to the timer.
    [[nodiscard]] bool
    is_closed_by(closer who) {
        return who == closer::its_handler ? is_closed_by_its_handler(true) : is_closed_by_the_program();
    }

    /// The timer's retries after the first failure: `refusals - 1` that fail too, then the one that completes.
    void
    retried(int refusals) const {
        for (int failures = 1; failures <= refusals; ++failures) {
            raw->throw_on_next_event_drain = failures < refusals;
            expire(*timer_of(*ep));
        }
    }

    /// The program's poll(): the backend's failure, held by the drain, goes on to it.
    void
    poll() const {
        try {
            ep->poll();
        } catch (std::runtime_error const &) {
            // the backend's own, as the case asked
        }
    }
};

} // namespace quic_native_alloc_failure_handler_close_test
template struct qb::io::test::private_member_door<quic_native_alloc_failure_handler_close_test::endpoint_timer_event,
                                                  &qb::io::async::quic::endpoint::_timer_event>;

/**
 * @test The closes of a closed endpoint are told whichever allocations are refused from its close() on
 * @brief Huly QB-1284: a close() from a handler closes the socket and leaves its closes to the drain on the stack. An
 *        allocation refused in that drain counted the failure and armed the endpoint's timer to make it again -- and the
 *        timer's pass returned at once, the socket closed: each peer's close and the endpoint's own waited for a call of
 *        the program. A close() the program makes drains twice itself, its timer aside: three allocations refused in a
 *        row left the closes there, and armed nothing. A native server of one and of three clients, and a native client,
 *        closed by their handler, then by the program: every allocation from the close on refused in turn, alone, then 6
 *        and 60 in a row. Nothing but the loop runs, and what is told is what an endpoint with no refusal tells, once and
 *        in the same order; the timer is then at rest.
 */
TEST(QuicNativeAllocFailure, TheClosesOfAClosedEndpointAreToldWhicheverAllocationsAreRefused) {
    if (kStlAllocatesInNoexcept)
        GTEST_SKIP() << "MSVC's debug STL allocates a container proxy in noexcept moves: an injected failure there terminates in the library";
    ASSERT_TRUE(qb::io::test::require_ssl_files());
    namespace t = quic_native_alloc_failure_handler_close_test;
    qb::io::async::init();
    struct shape {
        char const *name;
        t::closer   who;
        bool        server;
        std::size_t peers;
        char const *told;
    };
    constexpr auto its_handler = t::closer::its_handler;
    constexpr auto the_program = t::closer::the_program;
    for (shape const &of :
         {shape{"a server of one client closed by its handler", its_handler, true, 1, " -0 -1"},
          shape{"a server of three closed by its handler", its_handler, true, 3, " -0 -1 -2 -3"},
          shape{"a client closed by its handler", its_handler, false, 1, " -0"},
          shape{"a server of one client closed by the program", the_program, true, 1, " -0 -1"},
          shape{"a server of three closed by the program", the_program, true, 3, " -0 -1 -2 -3"},
          shape{"a client closed by the program", the_program, false, 1, " -0"}}) {
        SCOPED_TRACE(of.name);
        const auto whole = t::closed_with(of.who, of.server, of.peers, 0, 0);
        ASSERT_TRUE(whole.handled) << "no handshake: the case proves nothing";
        EXPECT_EQ(whole.told, of.told) << "with no allocation refused";
        EXPECT_TRUE(whole.at_rest) << "the timer of a closed endpoint is armed, nothing refused";
        std::size_t left_to_the_timer = 0;
        for (const std::size_t refusals : {std::size_t{1}, std::size_t{6}, std::size_t{60}}) {
            std::size_t swept = 0, by_the_timer = 0, longest = 0;
            for (std::size_t n = 1; n < kBound; ++n) {
                const auto out = t::closed_with(of.who, of.server, of.peers, n, refusals);
                ASSERT_TRUE(out.handled) << "no handshake: the case proves nothing";
                if (!out.refused)
                    break; // the close and its drains made fewer allocations: every one was refused in turn
                ++swept;
                by_the_timer += out.retries != 0;
                longest = std::max(longest, out.retries);
                EXPECT_EQ(out.told, whole.told) << "allocation " << n << " from the close on refused, " << refusals << " in a row";
                EXPECT_TRUE(out.at_rest) << "allocation " << n << ", " << refusals << " in a row: the timer still runs once all is told";
                EXPECT_LE(out.retries, refusals) << "allocation " << n << ": more timer passes than refusals";
            }
            std::cout << "[  ALLOC   ] " << of.name << ", " << refusals << " refused in a row: " << swept << " allocation(s) in turn, "
                      << by_the_timer << " told by the timer, after " << longest << " pass(es) at most\n";
            left_to_the_timer += by_the_timer;
        }
        EXPECT_GE(left_to_the_timer, 1u) << "no refusal left the closes to the timer: the sweep proves nothing";
    }
}

/**
 * @test The retries of a closed endpoint's events wait their backoff, whatever its backend's deadline, and end with the
 *       first that completes
 * @brief Huly QB-1284: the timer that makes a closed endpoint's failed drain again is armed at that retry's backoff --
 *        1 ms, doubled at each failure, 1024 ms at most -- and at no deadline of the backend's: nothing serves one there,
 *        and one in the past, or one the backend cannot tell, ran the drain at every pass of the loop while it failed.
 *        60 failures in a row, each delay read off the timer and its instant come at once; then the drain completes: every
 *        close is told, the timer is at rest, and one more of its passes asks the backend for nothing. Then 6 failures
 *        with the loop alone, in real time.
 */
TEST(QuicNativeAllocFailure, TheRetriesOfAClosedEndpointsEventsWaitTheirBackoffAndEnd) {
    namespace t = quic_native_alloc_failure_handler_close_test;
    qb::io::async::init();
    for (const bool unreadable : {false, true}) {
        SCOPED_TRACE(unreadable ? "a deadline the backend cannot tell" : "a deadline in the past");
        t::ClosedServer closed;
        closed.before_the_close = [&closed, unreadable] {
            closed.raw->next_timeout_at     = std::chrono::steady_clock::now() - std::chrono::hours(1);
            closed.raw->next_timeout_throws = unreadable;
        };
        auto armed_after = std::chrono::steady_clock::now(); // an instant before the retry was armed
        ASSERT_TRUE(closed.is_closed_by_its_handler(true));
        auto *const timer = t::timer_of(*closed.ep);
        ASSERT_NE(timer, nullptr);
        for (int failures = 1; failures <= 60; ++failures) {
            ASSERT_EQ(closed.ep->text(), " +5 +6") << failures << " failures: something of the failed drain was told";
            ASSERT_TRUE(timer->is_active()) << failures << " failures: no retry is armed";
            const double backoff = 0.001 * static_cast<double>(1 << std::min(failures - 1, 10));
            const double left    = static_cast<double>(timer->remaining());
            EXPECT_LE(left, backoff + 1e-6) << failures << " failures: the retry waits longer than its backoff";
            // The loop's time went on since it was armed, by no more than the clock's: a stopped thread counts on both sides.
            const std::chrono::duration<double> since = std::chrono::steady_clock::now() - armed_after;
            EXPECT_GE(left + since.count(), backoff - 1e-3) << failures << " failures: the retry is armed sooner than its backoff";
            armed_after                           = std::chrono::steady_clock::now();
            closed.raw->throw_on_next_event_drain = true;
            t::expire(*timer);
            ASSERT_FALSE(closed.raw->throw_on_next_event_drain) << failures << " failures: the timer's pass asked the backend for nothing";
        }
        t::expire(*timer);
        EXPECT_EQ(closed.ep->text(), " +5 +6 -5 -6 -0") << "the retry that completed did not tell every close";
        EXPECT_FALSE(timer->is_active() || timer->is_pending()) << "the timer still runs once all is told";
        closed.raw->throw_on_next_event_drain = true;
        t::expire(*timer);
        EXPECT_TRUE(closed.raw->throw_on_next_event_drain) << "a timer pass of a closed endpoint with nothing failed drained its backend";
    }
    t::ClosedServer closed;
    ASSERT_TRUE(closed.is_closed_by_its_handler(true));
    int        refusals = 1;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (closed.ep->closes < 3 && std::chrono::steady_clock::now() < deadline) {
        if (!closed.raw->throw_on_next_event_drain && refusals < 6) {
            closed.raw->throw_on_next_event_drain = true;
            ++refusals;
        }
        static_cast<void>(qb::io::async::run(EVRUN_NOWAIT));
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    EXPECT_EQ(refusals, 6);
    EXPECT_EQ(closed.ep->text(), " +5 +6 -5 -6 -0") << "the loop alone did not tell the closes";
}

/**
 * @test What the handler of a close told by the timer's retry does -- a listen(), a connect(), a close(), a set_backend()
 *       -- has the effect it has under the drain on the stack
 * @brief Huly QB-1284: the first close of an endpoint its handler closed is told by the drain on the stack, or by the
 *        timer's after 1 or 6 failures. That close's handler acts on the endpoint, and the rest is told. What is told, the
 *        state left, and the generation after -- a peer connected, then the endpoint closed -- are the same three times.
 */
TEST(QuicNativeAllocFailure, TheHandlersOfAClosedEndpointsRetriedDrainActAsUnderTheDrainOnTheStack) {
    namespace t = quic_native_alloc_failure_handler_close_test;
    qb::io::async::init();
    enum class act { listens, connects, closes, replaces_the_backend };
    struct shape {
        act         what;
        char const *name;
        t::State    left;
        char const *told; ///< to the end of the generation after
    };
    const qb::io::uri here{"quic://127.0.0.1:0"}, there{"quic://127.0.0.1:4433"};
    for (shape const &of :
         {shape{act::listens, "listen()", t::State::listening, " +5 +6 -5 -6 +7 -7 -0"},
          shape{act::connects, "connect()", t::State::connecting, " +5 +6 -5 -6 +0 -0"},
          shape{act::closes, "close()", t::State::closed, " +5 +6 -5 -6 -0 +7 -7 -0"},
          shape{act::replaces_the_backend, "set_backend()", t::State::closed, " +5 +6 -5 -6 +7 -7 -0"}}) {
        for (const int refusals : {0, 1, 6}) {
            SCOPED_TRACE(std::string(of.name) + " from the first close's handler, after " + std::to_string(refusals) + " failure(s)");
            t::ClosedServer closed;
            auto           &ep    = *closed.ep;
            bool            acted = false;
            ep.at_close           = [&] {
                acted = true;
                switch (of.what) {
                    case act::listens:
                        acted = ep.listen(here, "", "");
                        break;
                    case act::connects:
                        acted = ep.connect(there);
                        break;
                    case act::closes:
                        closed.raw->close_like_native = false; // as the native backend's second close: it queues nothing
                        ep.close();
                        break;
                    case act::replaces_the_backend: {
                        auto fake  = std::make_unique<qb::io::test::FakeQuicBackend>();
                        closed.raw = fake.get();
                        ep.set_backend(std::move(fake));
                        break;
                    }
                }
            };
            ASSERT_TRUE(closed.is_closed_by_its_handler(refusals != 0));
            ASSERT_EQ(acted, refusals == 0) << "the closes were not left to the timer, or not told on the stack";
            closed.retried(refusals);
            ASSERT_TRUE(acted) << "the retried drain told no close, or its handler's call was refused";
            EXPECT_EQ(ep.current_state(), of.left);

            if (of.left == t::State::closed) {
                EXPECT_FALSE(t::timer_of(ep)->is_active()) << "the timer still runs once all is told";
                ASSERT_TRUE(ep.listen(here, "", ""));
            }
            const std::uint64_t peer      = of.what == act::connects ? 0 : 7;
            closed.raw->close_like_native = true;
            closed.raw->queued_events.push_back({t::kind::connected, peer, 0, 0, "h3", {}});
            closed.poll();
            if (peer != 0)
                closed.raw->queued_events.push_back({t::kind::connection_closed, peer, 0, 0, "closed", {}});
            ep.close();
            EXPECT_EQ(ep.text(), of.told);
        }
    }
}

/**
 * @test The closes left to the timer of a closed endpoint are told by it after a set_backend() too
 * @brief Huly QB-1284: set_backend() on a closed endpoint takes out of the backend it replaces the closes that one still
 *        holds, and ends the streak of its failures. Called by the program between the drain that failed and the timer's
 *        retry -- the endpoint closed by its handler or by the program, one retry failed or three, with another backend
 *        or none --, it left the timer's pass nothing that said closes were waiting. The peers' closes are told by that
 *        pass, once; the endpoint's own goes with the backend replaced, as `set_backend()` states; the timer is then at
 *        rest.
 */
TEST(QuicNativeAllocFailure, TheClosesLeftToAClosedEndpointsTimerAreToldAfterItsBackendIsReplaced) {
    namespace t = quic_native_alloc_failure_handler_close_test;
    qb::io::async::init();
    for (const auto who : {t::closer::its_handler, t::closer::the_program}) {
        for (auto const &[another, failures] : {std::pair{true, 1}, std::pair{true, 3}, std::pair{false, 1}, std::pair{false, 3}}) {
            SCOPED_TRACE(who == t::closer::its_handler ? "closed by its handler" : "closed by the program");
            SCOPED_TRACE(std::string(another ? "another backend" : "no backend") + " in place after " + std::to_string(failures)
                         + " failure(s)");
            t::ClosedServer closed;
            ASSERT_TRUE(closed.is_closed_by(who));
            auto *const timer = t::timer_of(*closed.ep);
            for (int more = 1; more < failures; ++more) {
                closed.raw->throw_on_next_event_drain = true;
                t::expire(*timer);
            }
            ASSERT_EQ(closed.ep->text(), " +5 +6") << "the closes were not left to the timer: the case proves nothing";
            closed.ep->set_backend(another ? std::make_unique<qb::io::test::FakeQuicBackend>() : nullptr);
            ASSERT_TRUE(timer->is_active()) << "no retry is armed";
            t::expire(*timer);
            EXPECT_EQ(closed.ep->text(), " +5 +6 -5 -6");
            EXPECT_FALSE(timer->is_active() || timer->is_pending()) << "the timer still runs once all is told";
        }
    }
}

/**
 * @test An endpoint closed once its thread ended starts no timer, its drains of events failing
 * @brief Huly QB-1284: a close whose drains fail leaves its closes to the endpoint's timer, on the loop of the calling
 *        thread alone. The endpoint connected on a thread that ended -- its loop freed --, then closed and destroyed on
 *        this one, whose loop is live: a timer started there wrote into the freed loop.
 */
TEST(QuicNativeAllocFailure, AnEndpointClosedOnceItsThreadEndedStartsNoTimer) {
    namespace t = quic_native_alloc_failure_handler_close_test;
    qb::io::async::init();
    static_cast<void>(qb::io::async::run(EVRUN_NOWAIT)); // this thread's loop is built
    auto        fake = std::make_unique<qb::io::test::FakeQuicBackend>();
    auto *const raw  = fake.get();
    t::Told     ep{std::unique_ptr<qb::io::quic::backend>(std::move(fake))};
    bool        connected = false;
    std::thread{[&] { connected = ep.connect(qb::io::uri{"quic://127.0.0.1:4433"}); }}.join();
    ASSERT_TRUE(connected);
    raw->close_like_native  = true;
    raw->event_drain_throws = 2;
    EXPECT_THROW(ep.close(), std::runtime_error);
    ASSERT_EQ(raw->event_drain_throws, 0) << "the close's drains did not both fail: the case proves nothing";
    EXPECT_FALSE(t::timer_of(ep)->is_active()) << "a timer was started on the loop of a thread that ended";
    ep.poll(); // the program's own call tells what is left
    EXPECT_EQ(ep.text(), " -0");
}

/**
 * @test An endpoint destroyed while its timer waits to tell its closes leaves nothing on the loop; one destroyed by the
 *       handler of a close that timer tells is refused
 * @brief Huly QB-1284: the retry a closed endpoint waits for is its own timer, released with it: the loop's next passes
 *        run past the retry's instant and find nothing. Under the retried drain the endpoint is under frames of its own, as
 *        under any other: destroyed by a handler there, the process ends on the refusal's line, before anything freed is
 *        read.
 */
TEST(QuicNativeAllocFailureDeathTest, AnEndpointDestroyedUnderItsRetriedDrainIsRefusedAndOneBeforeItLeavesNoTimer) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    namespace t = quic_native_alloc_failure_handler_close_test;
    qb::io::async::init();
    const auto registered = qb::io::async::listener::current.size();
    for (const auto who : {t::closer::its_handler, t::closer::the_program}) {
        t::ClosedServer closed;
        ASSERT_TRUE(closed.is_closed_by(who));
        ASSERT_TRUE(t::timer_of(*closed.ep)->is_active()) << "no retry is armed: the case proves nothing";
    }
    EXPECT_EQ(qb::io::async::listener::current.size(), registered) << "a destroyed endpoint left a registration behind";
    for (int pass = 0; pass < 10; ++pass) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        static_cast<void>(qb::io::async::run(EVRUN_NOWAIT));
    }
    const auto destroyed = [] {
        t::ClosedServer closed;
        closed.ep->at_close = [&closed] {
            closed.ep.reset();
        };
        if (closed.is_closed_by_its_handler(true) && closed.ep)
            closed.retried(1);
        std::fprintf(stderr, "PRECONDITION NOT HELD: the close's handler destroyed nothing, or the process went on\n");
        std::_Exit(3);
    };
    EXPECT_DEATH(destroyed(), ::testing::MakeMatcher(new quic_native_alloc_failure_credit_test::refused_before_any_report));
}
