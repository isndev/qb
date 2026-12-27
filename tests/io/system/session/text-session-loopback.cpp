/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file system/session/text-session-loopback.cpp
 * @brief Text / binary line protocols over real loopback transports — the qb-io session system suite.
 *
 * This is the genuine *network* half harvested out of the misnamed `system/test-session-text.cpp`: every
 * case here spins up a real `qb::io::async` event loop, binds a real loopback socket, forks a client
 * thread, and pumps the loop. The pure in-process protocol/io_handler state-machine cases that used to
 * share that file now live in `unit/protocol/quic-protocol-statemachine.cpp`; this file owns only the
 * tests that actually move bytes across a transport.
 *
 * Structure and the de-flake / de-dup work applied:
 *   - The four near-identical `COMMAND_OVER_{TCP,UTCP,SECURE_TCP,SECURE_UTCP}` bodies are collapsed into a
 *     single `TYPED_TEST` over four transport policies. Each policy binds an EPHEMERAL port (TCP/TLS) or a
 *     per-PID Unix path — NO fixed ports anywhere — and knows how to listen/connect; the test body is
 *     written once.
 *   - The shared mutable `msg_count_server_side` / `msg_count_client_side` file-scope atomics are GONE.
 *     Each transport policy carries its OWN pair of counters (template-distinct static atomics), reset in
 *     the fixture SetUp, so the suite is no longer order-coupled and each transport's counts are isolated.
 *   - `pump_until` is the shared deadline-bounded loop pump (`coroutine_test_support.h`); the wall-clock
 *     10s budgets shrink to a single bounded helper that fails LOUDLY on timeout instead of hanging.
 *   - `PROTOCOL_SWITCH_TEXT_TO_BINARY` now asserts EXACT switch counts and drains the binary reply in a
 *     bounded loop (no `if (n>2)` skip), and the 100 ms `sleep_for` race is replaced by a
 *     `pump_until(server switched)` handshake.
 *   - `DISABLED_COMMAND_OVER_UDP` is fixed and re-enabled as `CommandOverUdp` with a bounded pump and its
 *     destructor-time assertions moved into the test body.
 *   - `NB_ITERATION` is dropped to a small fixed count (the bulk throughput is a benchmark concern, not a
 *     correctness one); each frame's payload length is still verified in every `on()` handler so a dropped
 *     or corrupted frame still fails.
 *   - The live QUIC loopback cases stay here (they need a real UDP socket + local TLS) behind a hard
 *     cert-presence assertion in a QUIC build, not a silent skip.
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
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/quic.h>
#include <qb/io/protocol/json.h>
#include <qb/io/protocol/text.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/loopback_fixture.h"
#include "../../shared/ssl_fixtures.h"
#include "../../shared/unix_socket_path.h"

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <arpa/inet.h>
#endif

using namespace qb::io;
using namespace std::chrono_literals;
using qb::io::test::pump_until;

namespace {

constexpr std::size_t NB_ITERATION     = 64; // correctness count; throughput is owned by the benchmark
constexpr char        STRING_MESSAGE[] = "Here is my content test";
constexpr std::size_t MESSAGE_LEN      = sizeof(STRING_MESSAGE) - 1;

using qb::io::test::unix_socket_path;

} // namespace

// =============================================================================
// PARAMETRISED COMMAND-OVER-<TRANSPORT> (TCP / UTCP / SECURE_TCP / SECURE_UTCP)
//
// Each transport is a "policy" carrying:
//   - the server/client session types (CRTP over the right transport mixin),
//   - its OWN server/client message counters (no shared globals),
//   - a listen(server) that binds an EPHEMERAL endpoint and returns a connect token,
//   - a connect(client, token), and capability/precondition gates.
// The single TYPED_TEST body drives NB_ITERATION echoes and asserts exact counts.
// =============================================================================

namespace {

// Counter pair owned per transport policy — template-distinct so each transport has isolated state.
template <typename Tag>
struct transport_counters {
    static inline std::atomic<std::size_t> server{0};
    static inline std::atomic<std::size_t> client{0};
    static void
    reset() {
        server.store(0);
        client.store(0);
    }
};

// ---- plain TCP ------------------------------------------------------------
struct TcpPolicy {
    using Tag      = TcpPolicy;
    using Counters = transport_counters<Tag>;

    class Server;
    class ServerSession : public use<ServerSession>::tcp::client<Server> {
    public:
        using Protocol = qb::protocol::text::command<ServerSession>;
        explicit ServerSession(IOServer &server)
            : client(server) {}
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            *this << msg.text << Protocol::end;
            ++Counters::server;
        }
    };
    class Server : public use<Server>::tcp::server<ServerSession> {
    public:
        std::size_t connections = 0;
        void
        on(IOSession &) {
            ++connections;
        }
    };
    class Client : public use<Client>::tcp::client<> {
    public:
        using Protocol = qb::protocol::text::command<Client>;
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            ++Counters::client;
        }
    };

    static bool
    precondition() {
        return true;
    }
    // Returns the ephemeral port the kernel assigned.
    static unsigned short
    listen(Server &server) {
        EXPECT_EQ(server.transport().listen_v4(0, "127.0.0.1"), 0);
        return server.transport().local_endpoint().port();
    }
    static bool
    connect(Client &client, unsigned short port) {
        return client.transport().connect_v4("127.0.0.1", port) == SocketStatus::Done;
    }
};

// ---- Unix-domain TCP ------------------------------------------------------
struct UtcpPolicy {
    using Tag      = UtcpPolicy;
    using Counters = transport_counters<Tag>;

    class Server;
    class ServerSession : public use<ServerSession>::tcp::client<Server> {
    public:
        using Protocol = qb::protocol::text::command<ServerSession>;
        explicit ServerSession(IOServer &server)
            : client(server) {}
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            *this << msg.text << Protocol::end;
            ++Counters::server;
        }
    };
    class Server : public use<Server>::tcp::server<ServerSession> {
    public:
        std::size_t connections = 0;
        void
        on(IOSession &) {
            ++connections;
        }
    };
    class Client : public use<Client>::tcp::client<> {
    public:
        using Protocol = qb::protocol::text::command<Client>;
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            ++Counters::client;
        }
    };

    static inline unix_socket_path *socket_path = nullptr; // set by the fixture for the active test

    static bool
    precondition() {
        return socket_path != nullptr;
    }
    static unsigned short
    listen(Server &server) {
        EXPECT_EQ(server.transport().listen_un(socket_path->path), SocketStatus::Done);
        return 0; // unix path carried out-of-band
    }
    static bool
    connect(Client &client, unsigned short) {
        return client.transport().connect_un(socket_path->path) == SocketStatus::Done;
    }
};

#ifdef QB_HAS_SSL
// ---- TLS over TCP ---------------------------------------------------------
struct SecureTcpPolicy {
    using Tag      = SecureTcpPolicy;
    using Counters = transport_counters<Tag>;

    class Server;
    class ServerSession : public use<ServerSession>::tcp::ssl::client<Server> {
    public:
        using Protocol = qb::protocol::text::command_view<ServerSession>;
        explicit ServerSession(IOServer &server)
            : client(server) {}
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            *this << msg.text << Protocol::end;
            ++Counters::server;
        }
    };
    class Server : public use<Server>::tcp::ssl::server<ServerSession> {
    public:
        std::size_t connections = 0;
        void
        on(IOSession &) {
            ++connections;
        }
    };
    class Client : public use<Client>::tcp::ssl::client<> {
    public:
        using Protocol = qb::protocol::text::command<Client>;
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            ++Counters::client;
        }
    };

    static bool
    precondition() {
        return qb::io::test::require_ssl_files();
    }
    static unsigned short
    listen(Server &server) {
        server.transport().init(ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem")));
        EXPECT_EQ(server.transport().listen_v4(0, "127.0.0.1"), 0);
        return server.transport().local_endpoint().port();
    }
    static bool
    connect(Client &client, unsigned short port) {
        // Self-signed local certificate: opt out of secure-by-default peer verification.
        client.transport().set_insecure();
        return client.transport().connect_v4("127.0.0.1", port) == SocketStatus::Done;
    }
};

// ---- TLS over Unix-domain TCP --------------------------------------------
struct SecureUtcpPolicy {
    using Tag      = SecureUtcpPolicy;
    using Counters = transport_counters<Tag>;

    class Server;
    class ServerSession : public use<ServerSession>::tcp::ssl::client<Server> {
    public:
        using Protocol = qb::protocol::text::command_view<ServerSession>;
        explicit ServerSession(IOServer &server)
            : client(server) {}
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            *this << msg.text << Protocol::end;
            ++Counters::server;
        }
    };
    class Server : public use<Server>::tcp::ssl::server<ServerSession> {
    public:
        std::size_t connections = 0;
        void
        on(IOSession &) {
            ++connections;
        }
    };
    class Client : public use<Client>::tcp::ssl::client<> {
    public:
        using Protocol = qb::protocol::text::command<Client>;
        void
        on(Protocol::message &&msg) {
            EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
            ++Counters::client;
        }
    };

    static inline unix_socket_path *socket_path = nullptr;

    static bool
    precondition() {
        return socket_path != nullptr && qb::io::test::require_ssl_files();
    }
    static unsigned short
    listen(Server &server) {
        server.transport().init(ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"), qb::io::test::ssl_resource_path("key.pem")));
        EXPECT_EQ(server.transport().listen_un(socket_path->path), SocketStatus::Done);
        return 0;
    }
    static bool
    connect(Client &client, unsigned short) {
        client.transport().set_insecure();
        return client.transport().connect_un(socket_path->path) == SocketStatus::Done;
    }
};
#endif // QB_HAS_SSL

} // namespace

template <typename Policy>
class TextCommandTransport : public ::testing::Test {
protected:
    unix_socket_path socket_path_{::testing::UnitTest::GetInstance()->current_test_info()->name()};

    void
    SetUp() override {
        Policy::Counters::reset();
        if constexpr (requires { Policy::socket_path; })
            Policy::socket_path = &socket_path_;
    }

    void
    TearDown() override {
        if constexpr (requires { Policy::socket_path; })
            Policy::socket_path = nullptr;
    }
};

using TextTransports = ::testing::Types<TcpPolicy, UtcpPolicy
#ifdef QB_HAS_SSL
                                        ,
                                        SecureTcpPolicy, SecureUtcpPolicy
#endif
                                        >;
TYPED_TEST_SUITE(TextCommandTransport, TextTransports);

/**
 * @test A command-protocol echo round-trips over the transport
 * @brief The single body for all four transports: bind an ephemeral endpoint, connect a client on a
 *        worker thread, send NB_ITERATION `STRING_MESSAGE\n` lines, echo each server-side; assert both
 *        sides see exactly NB_ITERATION messages (each length-checked in its handler) and the server
 *        accepted at least one connection.
 */
TYPED_TEST(TextCommandTransport, CommandEchoRoundTrip) {
    using Policy = TypeParam;
    ASSERT_TRUE(Policy::precondition()) << "transport precondition not met (e.g. missing TLS certs in a QB_HAS_SSL build)";

    async::init();

    typename Policy::Server server;
    const unsigned short    port = Policy::listen(server);
    server.start();

    std::atomic<bool> client_thread_ok{false};
    std::thread       worker([&] {
        async::init();
        typename Policy::Client client;
        ASSERT_TRUE(Policy::connect(client, port));
        client.start();

        for (std::size_t i = 0; i < NB_ITERATION; ++i)
            client << STRING_MESSAGE << '\n';

        const bool ok = pump_until([&] { return Policy::Counters::client.load() == NB_ITERATION; }, std::chrono::seconds(30));
        EXPECT_TRUE(ok) << "client never received all echoes";
        client_thread_ok.store(ok);
    });

    EXPECT_TRUE(pump_until([&] { return Policy::Counters::server.load() == NB_ITERATION && Policy::Counters::client.load() == NB_ITERATION; },
                           std::chrono::seconds(30)))
        << "server/client did not converge on NB_ITERATION";

    worker.join();

    EXPECT_TRUE(client_thread_ok.load());
    EXPECT_EQ(Policy::Counters::server.load(), NB_ITERATION);
    EXPECT_EQ(Policy::Counters::client.load(), NB_ITERATION);
    EXPECT_GE(server.connections, 1u);

    async::listener::current.clear();
}

// =============================================================================
// BINARY16 LENGTH-PREFIXED ECHO OVER TCP (the OOB-read regression guard)
// =============================================================================

namespace {

std::atomic<std::size_t> bin_server{0};
std::atomic<std::size_t> bin_client{0};
constexpr std::size_t    BIN_ITERATIONS = 64;

class BinaryServer;
class BinaryServerSession : public use<BinaryServerSession>::tcp::client<BinaryServer> {
public:
    using Protocol = qb::protocol::text::binary16<BinaryServerSession>;
    explicit BinaryServerSession(IOServer &server)
        : client(server) {}
    void
    on(Protocol::message &&msg) {
        EXPECT_EQ(msg.size, MESSAGE_LEN);
        EXPECT_EQ(std::string_view(msg.data, msg.size), STRING_MESSAGE);
        const std::uint16_t len = htons(static_cast<std::uint16_t>(msg.size));
        *this << std::string_view(reinterpret_cast<const char *>(&len), sizeof(len)) << std::string_view(msg.data, msg.size);
        ++bin_server;
    }
};
class BinaryServer : public use<BinaryServer>::tcp::server<BinaryServerSession> {
public:
    void
    on(IOSession &) {}
};
class BinaryClient : public use<BinaryClient>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::binary16<BinaryClient>;
    void
    on(Protocol::message &&msg) {
        EXPECT_EQ(msg.size, MESSAGE_LEN);
        EXPECT_EQ(std::string_view(msg.data, msg.size), STRING_MESSAGE);
        ++bin_client;
    }
};

} // namespace

/**
 * @test binary16 length-prefixed frames echo correctly over loopback TCP
 * @brief The client publishes a 16-bit length + payload BIN_ITERATIONS times; the server validates size
 *        and contents and echoes. Asserts both sides reach exactly BIN_ITERATIONS — the OOB-read fix guard.
 */
TEST(TextSessionBinary16, Binary16EchoOverTcp) {
    async::init();
    bin_server.store(0);
    bin_client.store(0);

    BinaryServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), 0);
    const auto port = server.transport().local_endpoint().port();
    ASSERT_NE(port, 0);
    server.start();

    std::thread worker([port] {
        async::init();
        BinaryClient client;
        ASSERT_EQ(client.transport().connect_v4("127.0.0.1", port), SocketStatus::Done);
        client.start();

        for (std::size_t i = 0; i < BIN_ITERATIONS; ++i) {
            const std::uint16_t len = htons(static_cast<std::uint16_t>(MESSAGE_LEN));
            client.publish(std::string_view(reinterpret_cast<const char *>(&len), sizeof(len)), std::string_view(STRING_MESSAGE, MESSAGE_LEN));
        }

        EXPECT_TRUE(
            pump_until([&] { return bin_server.load() >= BIN_ITERATIONS && bin_client.load() >= BIN_ITERATIONS; }, std::chrono::seconds(30)));
    });

    EXPECT_TRUE(
        pump_until([&] { return bin_server.load() >= BIN_ITERATIONS && bin_client.load() >= BIN_ITERATIONS; }, std::chrono::seconds(30)));
    worker.join();

    EXPECT_EQ(bin_server.load(), BIN_ITERATIONS);
    EXPECT_EQ(bin_client.load(), BIN_ITERATIONS);
    async::listener::current.clear();
}

// =============================================================================
// PROTOCOL SWITCH text -> binary16 mid-session (exact counts, no sleep race)
// =============================================================================

namespace {

std::atomic<std::size_t> switch_text{0};
std::atomic<std::size_t> switch_bin{0};
std::atomic<bool>        switch_done{false};

class ProtoSwitchServer;
class ProtoSwitchSession : public use<ProtoSwitchSession>::tcp::client<ProtoSwitchServer> {
public:
    using Protocol = qb::protocol::text::command<ProtoSwitchSession>;
    explicit ProtoSwitchSession(IOServer &server)
        : client(server) {}
    void
    on(Protocol::message &&msg) {
        ++switch_text;
        if (msg.text == "SWITCH") {
            switch_protocol<qb::protocol::text::binary16<ProtoSwitchSession>>(static_cast<ProtoSwitchSession &>(*this));
            switch_done.store(true);
        } else {
            *this << msg.text << Protocol::end;
        }
    }
    void
    on(qb::protocol::text::binary16<ProtoSwitchSession>::message &&msg) {
        ++switch_bin;
        const std::uint16_t len = htons(static_cast<std::uint16_t>(msg.size));
        *this << std::string_view(reinterpret_cast<const char *>(&len), sizeof(len)) << std::string_view(msg.data, msg.size);
    }
};
class ProtoSwitchServer : public use<ProtoSwitchServer>::tcp::server<ProtoSwitchSession> {
public:
    void
    on(IOSession &) {}
};

// Read exactly `want` bytes within a deadline; returns bytes read.
//
// The deadline is only a deadline because the read is non-blocking. This helper used
// to poll a socket the caller had flipped to BLOCKING, so `steady_clock::now() < deadline`
// was re-checked only between reads it could never return from: a server that stopped
// sending mid-frame parked the worker thread in the kernel for good, and the `worker.join()`
// at the end of the test then hung the binary — turning "the protocol switch did not echo
// the frame back" into a ctest timeout that reads as runner flake.
std::size_t
read_exact(qb::io::tcp::socket &sock, char *buf, std::size_t want) {
    return qb::io::test::read_exact_within(sock, buf, want, std::chrono::seconds(30));
}

} // namespace

/**
 * @test A session switches from the text command protocol to binary16 mid-stream
 * @brief A raw tcp::socket client sends `hello\n` (echoed), then `SWITCH\n`; the test pumps until the
 *        server has actually switched (no 100 ms sleep race), then sends one binary frame and reads the
 *        full echo back with a bounded read loop. Asserts EXACT switch counts (text==2: hello+SWITCH,
 *        bin==1) and the round-tripped binary payload.
 */
TEST(TextSessionProtocolSwitch, TextToBinary) {
    async::init();
    switch_text.store(0);
    switch_bin.store(0);
    switch_done.store(false);

    ProtoSwitchServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), 0);
    const auto port = server.transport().local_endpoint().port();
    ASSERT_NE(port, 0);
    server.start();

    std::atomic<bool>     worker_ok{false};
    constexpr char        payload[]   = "binary_data!";
    constexpr std::size_t payload_len = sizeof(payload) - 1;

    std::thread worker([&] {
        qb::io::tcp::socket sock;
        ASSERT_EQ(sock.connect_v4("127.0.0.1", port), SocketStatus::Done);

        // text round-trip. The server echoes `msg.text << Protocol::end`, i.e.
        // "hello" + '\n' (6 bytes) — read the FULL echoed line including the
        // terminator so no stray '\n' is left to corrupt the later binary frame.
        ASSERT_GT(sock.write("hello\n", 6), 0);
        char echo[6]{};
        ASSERT_EQ(read_exact(sock, echo, 6), 6u);
        EXPECT_EQ(std::string_view(echo, 6), "hello\n");

        // trigger the protocol switch and wait for it (no wall-clock guess)
        ASSERT_GT(sock.write("SWITCH\n", 7), 0);
        EXPECT_TRUE(pump_until([&] { return switch_done.load(); })) << "server never switched to binary16";

        // one binary frame: 16-bit length + payload
        const std::uint16_t len = htons(static_cast<std::uint16_t>(payload_len));
        ASSERT_GT(sock.write(reinterpret_cast<const char *>(&len), sizeof(len)), 0);
        ASSERT_GT(sock.write(payload, payload_len), 0);

        // read back the full echoed binary frame (length prefix + payload), unconditionally
        char       reply[2 + payload_len]{};
        const auto got = read_exact(sock, reply, sizeof(reply));
        ASSERT_EQ(got, sizeof(reply)) << "short read of the echoed binary frame";
        const std::uint16_t got_len = ntohs(*reinterpret_cast<std::uint16_t *>(reply));
        ASSERT_EQ(got_len, payload_len);
        EXPECT_EQ(std::string_view(reply + 2, got_len), payload);

        sock.disconnect();
        worker_ok.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return worker_ok.load(); }, std::chrono::seconds(60)))
        << "client thread did not complete the switch round-trip";
    worker.join();

    EXPECT_TRUE(worker_ok.load());
    EXPECT_EQ(switch_text.load(), 2u) << "expected exactly two text messages: hello + SWITCH";
    EXPECT_EQ(switch_bin.load(), 1u) << "expected exactly one binary message after the switch";
    async::listener::current.clear();
}

// =============================================================================
// COMMAND OVER UDP (re-enabled from DISABLED_, bounded pump, body assertions)
// =============================================================================

namespace {

std::atomic<std::size_t> udp_server{0};
std::atomic<std::size_t> udp_client{0};

class UdpServer : public use<UdpServer>::udp::server {
public:
    using Protocol = qb::protocol::text::command<UdpServer>;
    void
    on(Protocol::message &&msg) {
        EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
        *this << msg.text << Protocol::end;
        ++udp_server;
    }
};
class UdpClient : public use<UdpClient>::udp::client {
public:
    using Protocol = qb::protocol::text::command<UdpClient>;
    void
    on(Protocol::message &&msg) {
        EXPECT_EQ(msg.text.size(), MESSAGE_LEN);
        ++udp_client;
    }
};

} // namespace

/**
 * @test A command-protocol echo round-trips over UDP (datagram loopback)
 * @brief Re-enabled from the dead DISABLED_COMMAND_OVER_UDP: binds an ephemeral UDP server, sends
 *        NB_ITERATION lines from a single client to it, echoes each back. The client sends a line once the one
 *        before it is echoed: no datagram is ever queued behind another, so none is lost to a full socket buffer
 *        and every line has its echo. Each frame is length-checked in its handler.
 */
TEST(TextSessionUdp, CommandOverUdp) {
    async::init();
    udp_server.store(0);
    udp_client.store(0);

    UdpServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    const auto port = server.transport().local_endpoint().port();
    ASSERT_NE(port, 0);
    server.start();

    std::atomic<bool> client_done{false};
    std::thread       worker([port, &client_done] {
        async::init();
        UdpClient client;
        client.transport().init();
        EXPECT_TRUE(client.transport().is_open());
        client.start();

        for (std::size_t i = 0; i < NB_ITERATION; ++i) {
            client.setDestination(endpoint().as_in("127.0.0.1", port));
            client << STRING_MESSAGE << '\n';
            const bool echoed = pump_until([i] { return udp_client.load() > i; }, std::chrono::seconds(30), std::chrono::milliseconds(1));
            EXPECT_TRUE(echoed) << "line " << i << " was never echoed";
            if (!echoed)
                break;
        }
        client_done.store(true);
    });

    EXPECT_TRUE(pump_until([&] { return client_done.load(); }, std::chrono::seconds(60))) << "the client never ended";
    worker.join();

    EXPECT_EQ(udp_server.load(), NB_ITERATION);
    EXPECT_EQ(udp_client.load(), NB_ITERATION);
    async::listener::current.clear();
}

namespace {

// What the frame server below saw, in order: the frames, the port each one's reply would go to, and the bytes each
// `pending_read` reported (an incomplete trailing frame). Touched by the test thread only (it pumps the loop).
struct udp_framing_seen {
    std::vector<std::string>   texts;
    std::vector<std::uint16_t> reply_ports;
    std::vector<std::size_t>   pending;
};
udp_framing_seen udp_framing;

class UdpFrameServer : public use<UdpFrameServer>::udp::server {
public:
    using Protocol = qb::protocol::text::command<UdpFrameServer>;
    void
    on(Protocol::message &&msg) {
        udp_framing.texts.emplace_back(msg.text);
        udp_framing.reply_ports.push_back(getSource().port());
    }
    void
    on(async::event::pending_read &&evt) {
        udp_framing.pending.push_back(evt.bytes);
    }
};

} // namespace

/**
 * @test A datagram carries whole frames: an incomplete tail is reported, then dropped (Huly QB-303)
 * @brief The async UDP component framed successive datagrams as ONE byte stream: peer A's incomplete `abc` stayed
 *        in the input and became the head of peer B's `def\n` -- one frame `abcdef`, answered to B. Now each datagram
 *        is framed alone: what the protocol leaves is reported as `pending_read` and dropped with the protocol's
 *        partial state. Controls: several whole frames in one datagram, and a dropped tail that does not prefix the
 *        next datagram's frame.
 */
TEST(TextSessionUdp, ADatagramCarriesWholeFramesAndAnIncompleteTailIsDropped) {
    async::init();
    udp_framing = {};

    UdpFrameServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    const auto to = endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    server.start();

    qb::io::udp::socket peer_a;
    qb::io::udp::socket peer_b;
    ASSERT_TRUE(peer_a.init());
    ASSERT_TRUE(peer_b.init());
    ASSERT_EQ(peer_a.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer_b.bind_v4(0, "127.0.0.1"), 0);

    // Peer A: an incomplete frame, alone in its datagram. Reported, then dropped.
    ASSERT_EQ(peer_a.write("abc", 3, to), 3);
    ASSERT_TRUE(pump_until([] { return udp_framing.pending.size() == 1; })) << "A's datagram never read";
    EXPECT_EQ(udp_framing.pending[0], 3u);
    EXPECT_TRUE(udp_framing.texts.empty());

    // Peer B: a whole frame. It arrives alone -- not glued to A's tail -- and its reply goes to B.
    ASSERT_EQ(peer_b.write("def\n", 4, to), 4);
    ASSERT_TRUE(pump_until([] { return udp_framing.texts.size() == 1; })) << "B's frame never delivered";
    EXPECT_EQ(udp_framing.texts[0], "def") << "A's incomplete frame became the head of B's";
    EXPECT_EQ(udp_framing.reply_ports[0], peer_b.local_endpoint().port());

    // Several whole frames then a tail in ONE datagram: the frames are delivered, the tail reported and dropped,
    // and it does not prefix the next datagram's frame.
    ASSERT_EQ(peer_b.write("x\ny\nzz", 6, to), 6);
    ASSERT_TRUE(pump_until([] { return udp_framing.texts.size() == 3 && udp_framing.pending.size() == 2; }));
    EXPECT_EQ(udp_framing.texts[1], "x");
    EXPECT_EQ(udp_framing.texts[2], "y");
    EXPECT_EQ(udp_framing.pending[1], 2u);
    ASSERT_EQ(peer_a.write("w\n", 2, to), 2);
    ASSERT_TRUE(pump_until([] { return udp_framing.texts.size() == 4; }));
    EXPECT_EQ(udp_framing.texts[3], "w") << "the dropped tail 'zz' prefixed the next datagram's frame";
    EXPECT_EQ(udp_framing.reply_ports[3], peer_a.local_endpoint().port());
    async::listener::current.clear();
}

namespace {

// What the throwing server below saw: the frames handed to its handler, the reason of any end, the incomplete tails
// reported, and the resets of its protocol.
struct udp_throw_seen {
    std::vector<std::string> texts;
    std::vector<int>         reasons;
    std::size_t              pending               = 0;
    std::size_t              resets                = 0;
    std::size_t              eos                   = 0;
    std::size_t              eofs                  = 0;
    bool                     throw_in_eof          = false;
    bool                     throw_in_pending_read = false;
    bool                     throw_in_eos          = false;
};
udp_throw_seen udp_throw;

/// A line framer whose reset() is counted: what a datagram whose handler threw leaves of the protocol's state.
template <typename Io>
class CountedDatagramLines : public qb::io::async::AProtocol<Io> {
public:
    struct message {
        std::string text;
    };

    explicit CountedDatagramLines(Io &io) noexcept
        : qb::io::async::AProtocol<Io>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        auto      &in = this->_io.in();
        const auto at = std::find(in.cbegin(), in.cend(), '\n');
        return at == in.cend() ? 0u : static_cast<std::size_t>(at - in.cbegin()) + 1u;
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{std::string(this->_io.in().cbegin(), size - 1u)});
    }
    void
    reset() noexcept final {
        ++udp_throw.resets;
    }
};

/// Echoes each frame to its sender; a frame "boom" makes its handler throw before it answers, a frame "quit" makes it
/// disconnect() the server and then throw; its notifications throw when asked.
class UdpThrowingServer : public use<UdpThrowingServer>::udp::server {
public:
    using Protocol = CountedDatagramLines<UdpThrowingServer>;
    void
    on(Protocol::message &&msg) {
        udp_throw.texts.emplace_back(msg.text);
        if (msg.text == "boom")
            throw std::runtime_error("udp server: on(message) threw");
        if (msg.text == "quit") {
            disconnect();
            throw std::runtime_error("udp server: on(message) threw after it disconnected the server");
        }
        *this << msg.text << '\n';
    }
    void
    on(async::event::pending_read &&) {
        ++udp_throw.pending;
        if (udp_throw.throw_in_pending_read)
            throw std::runtime_error("udp server: on(pending_read) threw");
    }
    void
    on(async::event::eof &&) {
        ++udp_throw.eofs;
        if (udp_throw.throw_in_eof)
            throw std::runtime_error("udp server: on(eof) threw");
    }
    void
    on(async::event::eos &&) {
        ++udp_throw.eos;
        if (udp_throw.throw_in_eos)
            throw std::runtime_error("udp server: on(eos) threw");
    }
    void
    on(async::event::disconnected &&evt) {
        udp_throw.reasons.push_back(evt.reason);
    }
};

/// The loop pumped while `peer` reads a datagram back.
std::string
udp_reply_of(qb::io::udp::socket &peer) {
    std::string      got;
    char             buffer[64];
    qb::io::endpoint from;
    static_cast<void>(pump_until(
        [&] {
            const int n = peer.read(buffer, sizeof(buffer), from);
            if (n > 0)
                got.assign(buffer, static_cast<std::size_t>(n));
            return !got.empty();
        },
        std::chrono::seconds(30)));
    return got;
}

} // namespace

/**
 * @test A datagram whose handler throws is dropped, and the datagram server goes on serving every peer (Huly QB-1283)
 * @brief A `udp::server` is ONE socket for every peer. Its handler's exception terminated the process under the
 *        protocol's noexcept `onMessage()`; ended like a connection, the server would have been deaf to every peer
 *        after one bad datagram. Now the throw is logged, the rest of THAT datagram -- its sender's -- is dropped
 *        with the protocol's state, the server is not ended, and the next datagrams, from either peer, are served.
 */
TEST(TextSessionUdp, ADatagramWhoseHandlerThrowsIsDroppedAndTheServerGoesOn) {
    async::init();
    udp_throw = {};

    UdpThrowingServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    const auto to = endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());
    server.start();
    udp_throw.resets = 0; // the start's

    qb::io::udp::socket peer_a;
    qb::io::udp::socket peer_b;
    ASSERT_TRUE(peer_a.init());
    ASSERT_TRUE(peer_b.init());
    ASSERT_EQ(peer_a.bind_v4(0, "127.0.0.1"), 0);
    ASSERT_EQ(peer_b.bind_v4(0, "127.0.0.1"), 0);
    peer_a.set_nonblocking(true);
    peer_b.set_nonblocking(true);

    // Peer A: a frame whose handler throws, then one more frame in the SAME datagram -- dropped with it, not reported
    // as an incomplete frame, the protocol the handler left part-way reset.
    ASSERT_EQ(peer_a.write("boom\nlost\n", 10, to), 10);
    ASSERT_TRUE(pump_until([] { return udp_throw.texts.size() == 1; })) << "A's datagram never read";
    EXPECT_EQ(udp_throw.resets, 2u) << "the protocol the handler left part-way was not reset, then again at the datagram's end";
    EXPECT_EQ(udp_throw.pending, 0u) << "the dropped rest of the datagram was reported as an incomplete frame";

    // Peer B: served, and answered.
    ASSERT_EQ(peer_b.write("ping\n", 5, to), 5);
    EXPECT_EQ(udp_reply_of(peer_b), "ping\n") << "the datagram server stopped serving after a handler threw";

    // Peer A again: served, framed from the start of its datagram.
    ASSERT_EQ(peer_a.write("next\n", 5, to), 5);
    EXPECT_EQ(udp_reply_of(peer_a), "next\n");
    EXPECT_EQ(udp_throw.texts, (std::vector<std::string>{"boom", "ping", "next"})) << "the rest of the datagram that threw was served";

    // A notification that throws -- on(eof) after each datagram, on(eos) after each reply written, on(pending_read) for
    // an incomplete tail -- does not end it either.
    const auto eos_before  = udp_throw.eos;
    udp_throw.throw_in_eof = true;
    udp_throw.throw_in_eos = true;
    ASSERT_EQ(peer_b.write("more\n", 5, to), 5);
    EXPECT_EQ(udp_reply_of(peer_b), "more\n");
    ASSERT_TRUE(pump_until([&] { return udp_throw.eos > eos_before; })) << "on(eos) never came";
    udp_throw.throw_in_eof          = false;
    udp_throw.throw_in_eos          = false;
    udp_throw.throw_in_pending_read = true;
    ASSERT_EQ(peer_b.write("tail", 4, to), 4);
    ASSERT_TRUE(pump_until([] { return udp_throw.pending == 1u; })) << "the incomplete tail never reported";
    udp_throw.throw_in_pending_read = false;
    ASSERT_EQ(peer_a.write("last\n", 5, to), 5);
    EXPECT_EQ(udp_reply_of(peer_a), "last\n") << "the datagram server stopped serving after a notification threw";
    EXPECT_EQ(udp_throw.texts.back(), "last") << "the dropped tail prefixed the next datagram's frame";
    EXPECT_TRUE(udp_throw.reasons.empty()) << "the datagram server was ended";

    // A handler that disconnect()s the server and then throws: that end stands, with its own reason -- the throw does
    // not turn it into one that goes on, and nothing of one that goes on runs: neither the drop of the rest of the
    // datagram with its protocol's state, nor the on(eof) that follows a datagram served (either way the reason ends
    // it, so the reason alone could not tell the two apart).
    const auto resets_before = udp_throw.resets;
    const auto eofs_before   = udp_throw.eofs;
    ASSERT_EQ(peer_a.write("quit\n", 5, to), 5);
    EXPECT_TRUE(pump_until([] { return !udp_throw.reasons.empty(); })) << "the server its handler disconnected went on";
    EXPECT_EQ(udp_throw.reasons, (std::vector<int>{static_cast<int>(async::event::disconnect_reason::user_initiated)}));
    EXPECT_EQ(udp_throw.resets, resets_before) << "the datagram was dropped as if the server its handler ended went on";
    EXPECT_EQ(udp_throw.eofs, eofs_before) << "the server its handler ended was told on(eof), as one that goes on";
    async::listener::current.clear();
}

namespace text_session_udp_throw_test {

/// A datagram object on `input<>` alone: the other base that reads, with a read pass of its own.
template <typename Derived>
class DatagramInput
    : public async::input<Derived>
    , public qb::io::transport::udp {
public:
    DatagramInput() {
        static_cast<void>(this->template switch_protocol<typename Derived::Protocol>(static_cast<Derived &>(*this)));
    }
    ~DatagramInput() {
        this->_async_event.stop(); // before transport::udp, a later base, closes the socket
    }
};

/// Takes lines on `Base`; a frame "boom" makes its handler throw, a frame "quit" makes it disconnect() the object first.
template <template <typename> class Base>
class ThrowingLines : public Base<ThrowingLines<Base>> {
public:
    using Protocol = CountedDatagramLines<ThrowingLines>;

    void
    on(typename Protocol::message &&msg) {
        udp_throw.texts.emplace_back(msg.text);
        if (msg.text == "quit")
            this->disconnect();
        if (msg.text == "quit" || msg.text == "boom")
            throw std::runtime_error("datagram object: on(message) threw");
    }
    void
    on(async::event::pending_read &&) {
        ++udp_throw.pending;
    }
    void
    on(async::event::eof &&) {
        ++udp_throw.eofs;
    }
    void
    on(async::event::disconnected &&evt) {
        udp_throw.reasons.push_back(evt.reason);
    }
};

template <typename Object>
class ADatagramWhoseHandlerThrows : public ::testing::Test {
protected:
    std::unique_ptr<Object> object;
    qb::io::udp::socket     peer;
    qb::io::endpoint        to;

    void
    SetUp() override {
        async::init();
        udp_throw = {};
        object    = std::make_unique<Object>();
        ASSERT_EQ(object->transport().bind_v4(0, "127.0.0.1"), 0);
        to = endpoint().as_in("127.0.0.1", object->transport().local_endpoint().port());
        object->start();
        udp_throw.resets = 0; // the start's
        ASSERT_TRUE(peer.init());
        ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    }
    void
    TearDown() override {
        object.reset();
        async::listener::current.clear();
    }
    void
    send(std::string const &datagram) {
        ASSERT_EQ(peer.write(datagram.data(), datagram.size(), to), static_cast<int>(datagram.size()));
    }
};

struct BaseName {
    template <typename Object>
    static std::string
    GetName(int) {
        return std::is_same_v<Object, ThrowingLines<DatagramInput>> ? "input" : "io";
    }
};
using Objects = ::testing::Types<ThrowingLines<async::udp::server>, ThrowingLines<DatagramInput>>;
TYPED_TEST_SUITE(ADatagramWhoseHandlerThrows, Objects, BaseName);

// The first, the middle or the last message of a datagram: those before it were served, nothing of the datagram is left
// in the input, and the next datagram is read from its own start.
TYPED_TEST(ADatagramWhoseHandlerThrows, IsDroppedFromTheMessageThatThrewWhereverItStands) {
    for (std::size_t place = 0; place < 3; ++place) {
        SCOPED_TRACE("message " + std::to_string(place) + " of 3 throws");
        std::vector<std::string> frames{"one", "two", "end"};
        frames[place]     = "boom";
        udp_throw         = {};
        const auto served = this->object->messages_processed();

        ASSERT_NO_FATAL_FAILURE(this->send(frames[0] + '\n' + frames[1] + '\n' + frames[2] + '\n'));
        ASSERT_TRUE(pump_until([] { return udp_throw.eofs == 1; }, std::chrono::seconds(2))) << "the read never came to its end";
        frames.resize(place + 1);
        EXPECT_EQ(udp_throw.texts, frames);
        EXPECT_EQ(this->object->messages_processed() - served, place) << "the message that threw was counted as processed";
        EXPECT_EQ(this->object->pendingRead(), 0u) << "the rest of the datagram was left in the input";
        EXPECT_EQ(udp_throw.resets, 2u) << "the protocol the handler left part-way was not reset, then again at the datagram's end";
        EXPECT_EQ(udp_throw.pending, 0u) << "the rest that was dropped was reported as an incomplete frame";

        ASSERT_NO_FATAL_FAILURE(this->send("next\nlast\n"));
        ASSERT_TRUE(pump_until([] { return udp_throw.eofs == 2; }, std::chrono::seconds(2))) << "the next datagram was not read";
        frames.insert(frames.end(), {"next", "last"});
        EXPECT_EQ(udp_throw.texts, frames);
        EXPECT_EQ(this->object->messages_processed() - served, place + 2);
        EXPECT_EQ(udp_throw.resets, 3u) << "the protocol was not reset at the end of a datagram that left nothing";
        EXPECT_TRUE(udp_throw.reasons.empty()) << "the datagram object was ended";
    }
}

// A handler that ended its object before it threw: that end stands, with its own reason.
TYPED_TEST(ADatagramWhoseHandlerThrows, EndsTheObjectItsHandlerDisconnected) {
    ASSERT_NO_FATAL_FAILURE(this->send("one\nquit\nlost\n"));
    ASSERT_TRUE(pump_until([] { return !udp_throw.reasons.empty(); }, std::chrono::seconds(2))) << "the object went on";
    EXPECT_EQ(udp_throw.reasons, (std::vector<int>{static_cast<int>(async::event::disconnect_reason::user_initiated)}));
    EXPECT_EQ(udp_throw.texts, (std::vector<std::string>{"one", "quit"}));
    EXPECT_EQ(udp_throw.resets, 0u) << "the datagram was dropped as if the object went on";
    EXPECT_EQ(udp_throw.eofs, 0u);
}

} // namespace text_session_udp_throw_test

// =============================================================================
// A DATAGRAM HAS AN EFFECT ON ITSELF ONLY (Huly QB-1381)
//
// One socket serves every peer, and a datagram is its sender's. What the protocol keeps of one -- the size a header
// announced, the octets of an incomplete frame -- never frames the next, at the end of a read or once the object is
// started again; one the framer refuses is dropped and counted, and the next is served. A handler still ends its object.
// =============================================================================

namespace text_session_own_effect_test {

/// What the object of a case saw.
struct seen {
    std::vector<std::string> texts;      ///< the messages handed to its handler
    std::vector<int>         reasons;    ///< of its ends
    std::size_t              ends   = 0; ///< reads that came to their end: `pending_read` and `eof`
    std::size_t              resets = 0; ///< of `Refusals`
};
seen own;

/// Messages ended by ';', one datagram's. An octet in a message's place makes the framer refuse the datagram, each its way.
template <typename Io>
class Refusals : public async::AProtocol<Io> {
public:
    struct message {
        const char *data;
        std::size_t size;
    };

    explicit Refusals(Io &io) noexcept
        : async::AProtocol<Io>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        const auto            &in = this->_io.in();
        const std::string_view held{in.begin(), in.size()};
        if (held.empty())
            return 0u;
        switch (held.front()) {
            case '0': // no message there
                this->not_ok();
                return 0u;
            case '+': // refused, with a size all the same
                this->not_ok();
                return held.size();
            case '>': // a message longer than what is held
                return held.size() + 1u;
            case '^': // a message past every limit
                return static_cast<std::size_t>(-1);
            default: {
                const auto at = held.find(';');
                return at == std::string_view::npos ? 0u : at + 1u;
            }
        }
    }
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{this->_io.in().begin(), size - 1u});
    }
    void
    reset() noexcept final {
        ++own.resets;
    }
};

/// Messages ended by ';', which the protocol decodes as it is handed them: '-' is refused, '!' ends the protocol.
template <typename Io>
class Decoding : public async::AProtocol<Io> {
public:
    struct message {
        const char *data;
        std::size_t size;
    };

    explicit Decoding(Io &io) noexcept
        : async::AProtocol<Io>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        const auto &in = this->_io.in();
        const auto  at = std::string_view{in.begin(), in.size()}.find(';');
        return at == std::string_view::npos ? 0u : at + 1u;
    }
    void
    onMessage(std::size_t size) final {
        const std::string_view text{this->_io.in().begin(), size - 1u};
        if (text.starts_with("-after "))
            this->_io.on(message{text.data() + 7, text.size() - 7u});
        if (text.starts_with('-'))
            this->refuse_message();
        else if (text.starts_with('!'))
            this->not_ok();
        else
            this->_io.on(message{text.data(), text.size()});
        if (text == "-throw")
            throw std::runtime_error("a protocol that refuses, then throws");
    }
    void
    reset() noexcept final {}
};

template <typename>
struct NoOptIn {};

/// Keeps its messages, and answers each where its base writes. Some end the object, by each means a handler has. With
/// `OptIn`, `destructible_in_handlers`, the end of a read is the dispatch's own.
template <template <typename> class Base, template <typename> class Framer, template <typename> class OptIn = NoOptIn>
class Taking
    : public Base<Taking<Base, Framer, OptIn>>
    , public OptIn<Taking<Base, Framer, OptIn>> {
public:
    using Protocol = Framer<Taking>;

    void
    forget_its_end() {
        this->reset_io_state();
    }

    void
    on(typename Protocol::message &&message) {
        std::string text;
        if constexpr (requires { message.json; })
            text = message.json.dump();
        else
            text.assign(message.data, message.size);
        own.texts.push_back(text);
        if (text == "quit")
            this->disconnect(7);
        else if (text == "refuse")
            this->protocol()->not_ok();
        else if (text == "clear")
            this->clear_protocols();
        else if (text == "start")
            this->start();
        else if constexpr (!std::is_base_of_v<async::input<Taking>, Taking>)
            *this << text;
    }
    void
    on(async::event::pending_read &&) {
        ++own.ends;
    }
    void
    on(async::event::eof &&) {
        ++own.ends;
    }
    void
    on(async::event::disconnected &&event) {
        own.reasons.push_back(event.reason);
    }
};

struct OnIo {
    static constexpr const char *name = "io";
    template <template <typename> class Framer>
    using object = Taking<async::udp::server, Framer>;
};
struct OnDestructibleIo {
    static constexpr const char *name = "destructible_io";
    template <template <typename> class Framer>
    using object = Taking<async::udp::server, Framer, async::destructible_in_handlers>;
};
struct OnInput {
    static constexpr const char *name = "input";
    template <template <typename> class Framer>
    using object = Taking<text_session_udp_throw_test::DatagramInput, Framer>;
};
struct OwnerName {
    template <typename On>
    static std::string
    GetName(int) {
        return On::name;
    }
};

/// The header of a binary16 message of `size` octets, and the message whole.
std::string
header_of(std::size_t size) {
    return {static_cast<char>(size >> 8), static_cast<char>(size & 0xff)};
}
std::string
framed(std::string const &payload) {
    return header_of(payload.size()) + payload;
}

template <typename On>
class ADatagram : public ::testing::Test {
protected:
    qb::io::udp::socket peer_a, peer_b;
    qb::io::endpoint    to;

    void
    SetUp() override {
        async::init();
        own = {};
        for (auto *peer : {&peer_a, &peer_b}) {
            ASSERT_TRUE(peer->init());
            ASSERT_EQ(peer->bind_v4(0, "127.0.0.1"), 0);
            peer->set_nonblocking(true);
        }
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }

    template <typename Object>
    void
    open(Object &object) {
        ASSERT_EQ(object.transport().bind_v4(0, "127.0.0.1"), 0);
        to = endpoint().as_in("127.0.0.1", object.transport().local_endpoint().port());
        object.start();
    }
    /// Sends `datagram`, and runs the loop until its read came to its end or ended the object.
    void
    deliver(qb::io::udp::socket &from, std::string const &datagram) {
        const auto ends    = own.ends;
        const auto reasons = own.reasons.size();
        ASSERT_EQ(from.write(datagram.data(), datagram.size(), to), static_cast<int>(datagram.size()));
        ASSERT_TRUE(pump_until([&] { return own.ends > ends || own.reasons.size() > reasons; }, 10s)) << "the datagram was not read";
    }
    /// An `Object` handed `one` then each of `refused` in one datagram, and `two` in another peer's.
    template <typename Object>
    void
    refuses_what_does_not_decode(std::string const &one, std::string const &two, std::vector<std::string> const &refused) {
        own = {};
        Object object;
        ASSERT_NO_FATAL_FAILURE(open(object));
        std::size_t dropped = 0, processed = 0;
        for (const auto &bad : refused)
            for (const bool behind_a_message : {false, true}) {
                SCOPED_TRACE(::testing::PrintToString(bad.substr(0, 16)) + (behind_a_message ? ", behind a message" : ""));
                own.texts.clear();
                ASSERT_NO_FATAL_FAILURE(deliver(peer_a, (behind_a_message ? one : "") + bad + one));
                ASSERT_EQ(own.reasons, std::vector<int>{}) << "one datagram ended the object of every peer";
                EXPECT_EQ(object.dropped_reads(), ++dropped);
                EXPECT_EQ(object.pendingRead(), 0u);
                EXPECT_TRUE(object.protocol()->ok());
                ASSERT_NO_FATAL_FAILURE(deliver(peer_b, two));
                EXPECT_EQ(own.texts, behind_a_message ? (std::vector<std::string>{"1", "2"}) : (std::vector<std::string>{"2"}));
                EXPECT_EQ(object.dropped_reads(), dropped);
                EXPECT_EQ(object.messages_processed(), processed += behind_a_message ? 2u : 1u);
                if constexpr (!std::is_base_of_v<async::input<Object>, Object>) {
                    if (behind_a_message) {
                        EXPECT_EQ(udp_reply_of(peer_a), "1") << "the answer to a message before the refusal did not leave";
                    }
                    EXPECT_EQ(udp_reply_of(peer_b), "2");
                }
            }
    }
};
using Owners = ::testing::Types<OnIo, OnDestructibleIo, OnInput>;
TYPED_TEST_SUITE(ADatagram, Owners, OwnerName);

using texts   = std::vector<std::string>;
using reasons = std::vector<int>;

/**
 * @test A header with nothing behind it announces nothing of the next datagram.
 * @brief `size_as_header` takes the header off the buffer and keeps the size: nothing is left in the input, and the size
 *        goes with the datagram all the same.
 */
TYPED_TEST(ADatagram, OfAHeaderAloneFramesNothingOfTheNextOne) {
    typename TypeParam::template object<qb::protocol::text::binary16> object;
    ASSERT_NO_FATAL_FAILURE(this->open(object));

    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, header_of(4)));
    EXPECT_EQ(object.pendingRead(), 0u);
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, framed("ping")));
    EXPECT_EQ(own.texts, (texts{"ping"})) << "the header of one datagram framed the next";

    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, framed("one") + header_of(300)));
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, framed("two") + framed("three")));
    EXPECT_EQ(own.texts, (texts{"ping", "one", "two", "three"}));
    EXPECT_EQ(own.reasons, reasons{});
    EXPECT_EQ(object.dropped_reads(), 0u) << "an incomplete frame is not a datagram the framer refused";
}

/**
 * @test An object that ended inside a datagram and is started again frames the next datagram from its first octet.
 * @brief What followed the message that ended it -- a whole one, a part of a header, a header, a part of a message -- is
 *        dropped by `start()`, after `reset_io_state()` too.
 */
TYPED_TEST(ADatagram, ThatEndedTheObjectLeavesNothingToTheObjectStartedAgain) {
    for (const auto &rest : {framed("lost"), header_of(4).substr(0, 1), header_of(4), header_of(4) + "lo"})
        for (const bool state_reset : {false, true}) {
            SCOPED_TRACE(std::to_string(rest.size()) + " octets behind the message that ended the object"
                         + (state_reset ? ", its state reset" : ""));
            own = {};
            typename TypeParam::template object<qb::protocol::text::binary16> object;
            ASSERT_NO_FATAL_FAILURE(this->open(object));
            ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, framed("quit") + rest));
            ASSERT_EQ(own.reasons, reasons{7});

            if (state_reset)
                object.forget_its_end();
            object.start();
            EXPECT_EQ(object.pendingRead(), 0u) << "the rest of the datagram outlived the start";
            ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, framed("ping")));
            EXPECT_EQ(own.texts, (texts{"quit", "ping"})) << "one sender's rest was given to the next";
            EXPECT_EQ(own.reasons, reasons{7});
        }
}

/// @test A `start()` made by the handler of a message leaves the rest of its datagram to the pass under way.
TYPED_TEST(ADatagram, UnderDispatchGoesOnPastAStartOfItsHandler) {
    typename TypeParam::template object<qb::protocol::text::binary16> object;
    ASSERT_NO_FATAL_FAILURE(this->open(object));
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, framed("start") + framed("next")));
    EXPECT_EQ(own.texts, (texts{"start", "next"}));
    EXPECT_EQ(own.reasons, reasons{});
}

/**
 * @test A datagram the framer refuses is dropped and counted, and the object serves the next one.
 * @brief Refused with no size, with one, for a message longer than what is held and for one past the limit: the messages
 *        before the refusal are handed over and answered, what is left is dropped, the protocol starts afresh.
 */
TYPED_TEST(ADatagram, ItsFramerRefusesIsDroppedAndCountedAndTheNextIsServed) {
    using object_t = typename TypeParam::template object<Refusals>;
    object_t object;
    ASSERT_NO_FATAL_FAILURE(this->open(object));
    std::size_t dropped = 0;
    for (const char *const refused : {"0lost;", "+lost;", ">lost;", "^lost;"})
        for (const std::string before : {"", "one;"}) {
            SCOPED_TRACE(before + refused);
            own.texts.clear();
            const auto resets = own.resets;
            ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, before + refused));
            ASSERT_EQ(own.reasons, reasons{}) << "one datagram ended the object of every peer";
            EXPECT_EQ(object.dropped_reads(), ++dropped);
            EXPECT_EQ(object.pendingRead(), 0u);
            EXPECT_TRUE(object.protocol()->ok());
            EXPECT_GT(own.resets, resets) << "the protocol kept its partial state";
            ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, "two;"));
            EXPECT_EQ(own.texts, before.empty() ? (texts{"two"}) : (texts{"one", "two"}));
            EXPECT_EQ(object.dropped_reads(), dropped);
            if constexpr (!std::is_base_of_v<async::input<object_t>, object_t>) {
                if (!before.empty()) {
                    EXPECT_EQ(udp_reply_of(this->peer_a), "one") << "the answer to a message before the refusal did not leave";
                }
                EXPECT_EQ(udp_reply_of(this->peer_b), "two");
            }
        }
}

/// @test The same with qb's own framer: a header that announces nothing, and a message past `max_message_size()`.
TYPED_TEST(ADatagram, OfAnEmptyOrTooLongMessageIsDroppedAndCountedAndTheNextIsServed) {
    typename TypeParam::template object<qb::protocol::text::binary16> object;
    ASSERT_NO_FATAL_FAILURE(this->open(object));
    object.set_max_message_size(8);

    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, framed("one") + header_of(0) + framed("lost")));
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, framed("two")));
    ASSERT_EQ(own.reasons, reasons{});
    EXPECT_EQ(object.dropped_reads(), 1u);
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, framed("nine octs") + framed("lost")));
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, framed("8 octets")));
    EXPECT_EQ(own.reasons, reasons{});
    EXPECT_EQ(object.dropped_reads(), 2u);
    EXPECT_EQ(own.texts, (texts{"one", "two", "8 octets"}));
}

/**
 * @test A handler that ends the object ends it: by `disconnect()`, by its protocol's `not_ok()`, by `clear_protocols()`.
 * @brief Each with its reason, nothing counted as dropped, and what the shared `NoProtocol` says unchanged.
 */
TYPED_TEST(ADatagram, WhoseHandlerEndsTheObjectEndsIt) {
    for (const auto &[text, reason] : {std::pair{"quit", 7}, std::pair{"refuse", -1}, std::pair{"clear", -1}}) {
        SCOPED_TRACE(text);
        own = {};
        typename TypeParam::template object<Refusals> object;
        ASSERT_NO_FATAL_FAILURE(this->open(object));
        ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, std::string(text) + ";lost;"));
        EXPECT_EQ(own.reasons, reasons{reason});
        EXPECT_EQ(own.texts, texts{text});
        EXPECT_EQ(object.dropped_reads(), 0u);
        EXPECT_EQ(object.protocol()->ok(), reason == 7) << "the protocol its handler ended was made usable again";
        EXPECT_FALSE(async::no_protocol()->ok());
    }
}

/**
 * @test A datagram that qb's own protocol frames and cannot decode is dropped and counted, and the next one is served.
 * @brief `json` and `json_packed` find that in `onMessage()`: no text of JSON, one nested too deep, a MessagePack value
 *        whose key is no string. As for a datagram the framer refuses, the messages before it are handed over and
 *        answered, what is left is dropped, and what was refused is no message processed.
 */
TYPED_TEST(ADatagram, ItsJsonProtocolCannotDecodeIsDroppedAndCountedAndTheNextIsServed) {
    using namespace std::string_literals;
    const auto depth = qb::protocol::detail::kJsonMaxNestingDepth + 1u;
    ASSERT_NO_FATAL_FAILURE((this->template refuses_what_does_not_decode<typename TypeParam::template object<qb::protocol::json>>(
        "1\0"s, "2\0"s, {"{oops\0"s, "\0"s, std::string(depth, '[') + std::string(depth, ']') + '\0'})));
    ASSERT_NO_FATAL_FAILURE((this->template refuses_what_does_not_decode<typename TypeParam::template object<qb::protocol::json_packed>>(
        "\x01\0"s, "\x02\0"s, {"\x81\x01\x02\0"s, "\xc1"s})));
}

/**
 * @test A protocol of the program's that refuses the message it was handed drops its datagram: `refuse_message()`.
 * @brief One that calls `not_ok()` there ends the object, as it did; so does a refusal of a protocol its handler had ended.
 */
TYPED_TEST(ADatagram, ItsProtocolRefusesInOnMessageIsDroppedAndANotOkThereEndsTheObject) {
    typename TypeParam::template object<Decoding> object;
    ASSERT_NO_FATAL_FAILURE(this->open(object));
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, "one;-;lost;"));
    ASSERT_EQ(own.reasons, reasons{}) << "one datagram ended the object of every peer";
    EXPECT_EQ(object.dropped_reads(), 1u);
    EXPECT_EQ(object.pendingRead(), 0u);
    EXPECT_TRUE(object.protocol()->ok());
    EXPECT_EQ(object.messages_processed(), 1u) << "a message that was refused counts as processed";
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, "-throw;lost;"));
    ASSERT_EQ(own.reasons, reasons{}) << "one datagram ended the object of every peer";
    EXPECT_EQ(object.dropped_reads(), 2u) << "a datagram refused by a protocol that threw then is dropped, and not counted";
    EXPECT_EQ(object.pendingRead(), 0u);
    EXPECT_EQ(object.messages_processed(), 1u) << "a message that was refused counts as processed";
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_b, "two;"));
    EXPECT_EQ(own.texts, (texts{"one", "two"}));

    for (const char *const ending : {"!;lost;", "-after refuse;lost;"}) {
        SCOPED_TRACE(ending);
        own = {};
        typename TypeParam::template object<Decoding> ended;
        ASSERT_NO_FATAL_FAILURE(this->open(ended));
        ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, ending));
        EXPECT_EQ(own.reasons, reasons{-1});
        EXPECT_EQ(ended.dropped_reads(), 0u);
        EXPECT_FALSE(ended.protocol()->ok());
    }
}

/// @test A protocol ended outside of its handlers stays ended: the next datagram ends the object, and is not counted.
TYPED_TEST(ADatagram, ReadWithAProtocolEndedBeforeItEndsTheObject) {
    typename TypeParam::template object<Refusals> object;
    ASSERT_NO_FATAL_FAILURE(this->open(object));
    object.protocol()->not_ok();
    ASSERT_NO_FATAL_FAILURE(this->deliver(this->peer_a, "one;"));
    EXPECT_EQ(own.reasons.size(), 1u);
    EXPECT_EQ(own.texts, texts{});
    EXPECT_EQ(object.dropped_reads(), 0u);
    EXPECT_FALSE(object.protocol()->ok());
}

} // namespace text_session_own_effect_test

// =============================================================================
// A HANDLER THAT CLOSES ITS TRANSPORT (Huly QB-1381)
//
// `close()` empties the input the message is in. Nothing is taken off an empty input when the handler returns, and nothing
// behind it is framed: the messages that followed went with the input.
// =============================================================================

namespace text_session_closed_in_handler_test {

struct crlf {
    static constexpr char _EndBytes[] = "\r\n";
};
template <typename Io>
class CrlfLines : public qb::protocol::base::bytes_terminated<Io, crlf> {
public:
    struct message {
        std::size_t size;
        const char *data;
    };
    explicit CrlfLines(Io &io) noexcept
        : qb::protocol::base::bytes_terminated<Io, crlf>(io) {}
    void
    onMessage(std::size_t size) final {
        this->_io.on(message{this->shiftSize(size), this->_io.in().begin()});
    }
};

std::vector<std::string> taken;

/// Closes its transport in the handler of its first message; ends itself past sixteen, which no case sends.
template <template <typename> class Base, template <typename> class Framer>
class Closing : public Base<Closing<Base, Framer>> {
public:
    using Protocol = Framer<Closing>;

    void
    on(typename Protocol::message &&message) {
        taken.emplace_back(message.data, std::min<std::size_t>(message.size, 32u));
        if (taken.size() == 1u)
            this->close();
        else if (taken.size() > 16u)
            this->disconnect();
    }
};

/// A TCP object whose transport is its own to close.
template <typename Derived>
class TcpClient
    : public async::io<Derived>
    , public qb::io::transport::tcp {
public:
    TcpClient() {
        static_cast<void>(this->template switch_protocol<typename Derived::Protocol>(static_cast<Derived &>(*this)));
    }
    ~TcpClient() {
        this->_async_event.stop(); // before transport::tcp, a later base, closes the socket
    }
};

/// Runs the loop until the first message was handed over, then some turns more: nothing else is.
template <typename Object>
void
expect_the_first_alone(Object &object) {
    ASSERT_TRUE(pump_until([] { return !taken.empty(); }, 10s)) << "the first message never came";
    async::run_for(20ms);
    EXPECT_EQ(taken, std::vector<std::string>{"one"}) << "a message was framed in an input its handler emptied";
    EXPECT_EQ(object.pendingRead(), 0u) << "the message was taken off an input that no longer held it";
}

template <template <typename> class Framer>
void
of_a_tcp_client(std::string const &received) {
    async::init();
    taken.clear();
    {
        qb::io::tcp::listener listener;
        ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
        Closing<TcpClient, Framer> object;
        ASSERT_EQ(object.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), SocketStatus::Done);
        qb::io::tcp::socket peer;
        ASSERT_EQ(listener.accept(peer), 0);
        ASSERT_EQ(peer.write(received.data(), received.size()), static_cast<int>(received.size()));
        object.start();
        expect_the_first_alone(object);
    }
    async::listener::current.clear();
}

template <template <typename> class Base, template <typename> class Framer>
void
of_a_datagram_object(std::string const &received) {
    async::init();
    taken.clear();
    {
        Closing<Base, Framer> object;
        ASSERT_EQ(object.transport().bind_v4(0, "127.0.0.1"), 0);
        const auto to = endpoint().as_in("127.0.0.1", object.transport().local_endpoint().port());
        object.start();
        qb::io::udp::socket peer;
        ASSERT_TRUE(peer.init());
        ASSERT_EQ(peer.write(received.data(), received.size(), to), static_cast<int>(received.size()));
        expect_the_first_alone(object);
    }
    async::listener::current.clear();
}

const std::string long_text(200, 'y');
const std::string lines = "one\n" + long_text + "\nthree\n";
const std::string pairs = "one\r\n" + long_text + "\r\nthree\r\n";
const std::string sized = std::string("\0\3one\0\xc8", 7) + long_text + std::string("\0\5three", 7);

TEST(TextSessionClosedInItsHandler, ATcpClientFramesNothingMore) {
    using namespace qb::protocol::text;
    ASSERT_NO_FATAL_FAILURE(of_a_tcp_client<command>(lines));
    ASSERT_NO_FATAL_FAILURE(of_a_tcp_client<CrlfLines>(pairs));
    ASSERT_NO_FATAL_FAILURE(of_a_tcp_client<binary16>(sized));
}

TEST(TextSessionClosedInItsHandler, ADatagramObjectFramesNothingMore) {
    using namespace qb::protocol::text;
    using text_session_udp_throw_test::DatagramInput;
    ASSERT_NO_FATAL_FAILURE((of_a_datagram_object<async::udp::server, command>(lines)));
    ASSERT_NO_FATAL_FAILURE((of_a_datagram_object<async::udp::server, CrlfLines>(pairs)));
    ASSERT_NO_FATAL_FAILURE((of_a_datagram_object<async::udp::server, binary16>(sized)));
    ASSERT_NO_FATAL_FAILURE((of_a_datagram_object<DatagramInput, command>(lines)));
    ASSERT_NO_FATAL_FAILURE((of_a_datagram_object<DatagramInput, CrlfLines>(pairs)));
    ASSERT_NO_FATAL_FAILURE((of_a_datagram_object<DatagramInput, binary16>(sized)));
}

} // namespace text_session_closed_in_handler_test

namespace text_session_udp_timer_test {

/// A datagram server with a housekeeping timer of its own that throws -- after ending the server, disarming its timer,
/// or arming its watcher for 10 s itself, when asked.
class TickingUdpServer
    : public use<TickingUdpServer>::udp::server
    , public use<TickingUdpServer>::timeout {
public:
    using Protocol = qb::protocol::text::command<TickingUdpServer>;

    enum class first { throws, disconnects, disarms, arms_for_long };

    first            before_it_throws = first::throws;
    std::size_t      ticks            = 0;
    std::vector<int> reasons;

    TickingUdpServer()
        : with_timeout(std::chrono::milliseconds(20)) {}

    void
    on(Protocol::message &&msg) {
        *this << msg.text << Protocol::end;
    }
    void
    on(async::event::timer &) {
        ++ticks;
        if (before_it_throws == first::disconnects)
            disconnect(); // its own end, with its own reason
        else if (before_it_throws == first::disarms)
            setTimeout(qb::duration::zero());
        else if (before_it_throws == first::arms_for_long) // its watcher, armed by the handler: not by its timeout
            this->async::base<async::with_timeout<TickingUdpServer>, async::event::timer>::_async_event.start(10.);
        throw std::runtime_error("udp server: its timer threw");
    }
    void
    on(async::event::disconnected &&evt) {
        reasons.push_back(evt.reason);
    }
};

/// A bound, started server with its timer as `before_it_throws` says: its first tick waited for (a server whose timer
/// goes on may have ticked again by the time this thread looks).
void
start_ticking(TickingUdpServer &server, TickingUdpServer::first before_it_throws) {
    server.before_it_throws = before_it_throws;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), 0);
    server.start();
    ASSERT_TRUE(pump_until([&] { return server.ticks >= 1u; })) << "the server's timer never fired";
}

} // namespace text_session_udp_timer_test

/**
 * @test A datagram server whose own timer throws goes on serving, and its timer goes on (Huly QB-1283)
 * @brief The timer of an io object is one of its handlers, and a datagram server serves every peer: the throw is
 *        logged and the server is not ended. Its timer is armed again: the handler that threw had not -- a periodic
 *        sweep stopped for good after one throw.
 */
TEST(TextSessionUdp, ADatagramServerWhoseTimerThrowsGoesOn) {
    using text_session_udp_timer_test::TickingUdpServer;
    async::init();
    TickingUdpServer server;
    text_session_udp_timer_test::start_ticking(server, TickingUdpServer::first::throws);
    const auto to = endpoint().as_in("127.0.0.1", server.transport().local_endpoint().port());

    qb::io::udp::socket peer;
    ASSERT_TRUE(peer.init());
    ASSERT_EQ(peer.bind_v4(0, "127.0.0.1"), 0);
    peer.set_nonblocking(true);
    ASSERT_EQ(peer.write("ping\n", 5, to), 5);
    EXPECT_EQ(udp_reply_of(peer), "ping\n") << "the datagram server whose timer threw stopped serving";
    EXPECT_TRUE(server.reasons.empty()) << "the datagram server whose timer threw was ended";
    const auto ticks = server.ticks;
    EXPECT_TRUE(pump_until([&] { return server.ticks > ticks; })) << "the timer of the server that goes on stopped";
    async::listener::current.clear();
}

/**
 * @test A datagram server whose timer handler ended it, then threw, is not armed again
 * @brief The server "goes on" only when its handler did not end it. One that disconnect()ed it ends with
 *        that reason, disposed of at its next dispatch, and its timer is not armed again -- it fired on the ended
 *        server, and its handler ran again, every 20 ms.
 */
TEST(TextSessionUdp, ADatagramServerWhoseTimerEndedItThenThrewIsNotArmedAgain) {
    using text_session_udp_timer_test::TickingUdpServer;
    async::init();
    TickingUdpServer server;
    text_session_udp_timer_test::start_ticking(server, TickingUdpServer::first::disconnects);
    EXPECT_TRUE(pump_until([&] { return !server.reasons.empty(); })) << "the server its handler ended went on";
    EXPECT_EQ(server.reasons, (std::vector<int>{static_cast<int>(async::event::disconnect_reason::user_initiated)}));
    EXPECT_FALSE(pump_until([&] { return server.ticks >= 2u; }, std::chrono::milliseconds(200)))
        << "the timer of the ended server was armed again";
    async::listener::current.clear();
}

/**
 * @test A datagram server whose timer handler disarmed it, then threw, is not armed again
 * @brief The witness of the re-arm's `_timeout > 0`. A timeout of zero is "no timer" (setTimeout()):
 *        armed with it, the timer fired at once, every pass.
 */
TEST(TextSessionUdp, ADatagramServerWhoseTimerHandlerDisarmedItIsNotArmedAgain) {
    using text_session_udp_timer_test::TickingUdpServer;
    async::init();
    TickingUdpServer server;
    text_session_udp_timer_test::start_ticking(server, TickingUdpServer::first::disarms);
    EXPECT_FALSE(pump_until([&] { return server.ticks >= 2u; }, std::chrono::milliseconds(200))) << "a disarmed timer was armed again";
    EXPECT_TRUE(server.reasons.empty());
    async::listener::current.clear();
}

/**
 * @test A datagram server whose timer handler armed its watcher itself, then threw, keeps what the handler armed
 * @brief The witness of the re-arm's "the handler did not re-arm it": armed again with its timeout over
 *        the handler's own arming, the timer fired after 20 ms instead of 10 s.
 */
TEST(TextSessionUdp, ADatagramServerWhoseTimerHandlerArmedItKeepsThatArming) {
    using text_session_udp_timer_test::TickingUdpServer;
    async::init();
    TickingUdpServer server;
    text_session_udp_timer_test::start_ticking(server, TickingUdpServer::first::arms_for_long);
    EXPECT_FALSE(pump_until([&] { return server.ticks >= 2u; }, std::chrono::milliseconds(200)))
        << "the timer the handler armed for 10 s was armed again with its timeout";
    async::listener::current.clear();
}

// =============================================================================
// LIVE QUIC LOOPBACK (real UDP + local TLS; QB_HAS_QUIC only, certs REQUIRED)
// =============================================================================

#ifdef QB_HAS_QUIC

namespace {

class EchoTextQuicSession : public use<EchoTextQuicSession>::quic::session {
public:
    using Protocol       = qb::protocol::text::command<EchoTextQuicSession>;
    std::size_t messages = 0;
    explicit EchoTextQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}
    void
    on(Protocol::message &&message) {
        *this << message.text << Protocol::end;
        ++messages;
    }
};

class TextClientQuicSession : public use<TextClientQuicSession>::quic::session {
public:
    using Protocol = qb::protocol::text::command<TextClientQuicSession>;
    std::string last_message;
    explicit TextClientQuicSession(std::uint64_t stream_id)
        : client(stream_id) {}
    void
    on(Protocol::message &&message) {
        last_message.assign(message.text);
    }
};

template <typename StreamSession>
class ProtocolQuicServer : public async::quic::server<ProtocolQuicServer<StreamSession>, StreamSession> {
public:
    int connected = 0;
    void
    on(async::quic::event::connected const &) {
        ++connected;
    }
};

class TextProtocolQuicClient : public use<TextProtocolQuicClient>::quic::connector<TextClientQuicSession> {};

template <typename Server, typename Client>
void
connect_local_quic_pair(Server &server, Client &client) {
    ASSERT_TRUE(server.listen(uri{"quic://127.0.0.1:0"}, qb::io::test::ssl_resource_path("cert.pem"),
                              qb::io::test::ssl_resource_path("key.pem"), {"qb-test"}));
    ASSERT_GT(server.local_endpoint().port(), 0);

    quic::tls_config client_tls;
    client_tls.server_name = "localhost";
    client_tls.verify_peer = false;

    const auto endpoint_uri = std::string{"quic://127.0.0.1:"} + std::to_string(server.local_endpoint().port());
    ASSERT_TRUE(client.connect(uri{endpoint_uri}, client_tls, {"qb-test"}));

    ASSERT_TRUE(pump_until(
        [&] {
            return server.current_state() == async::quic::endpoint::state::connected
                   && client.current_state() == async::quic::endpoint::state::connected;
        },
        std::chrono::seconds(30)))
        << "QUIC handshake did not complete";
}

} // namespace

/**
 * @test A command-protocol message round-trips over a single QUIC stream
 * @brief Establishes a local QUIC pair, opens a bidirectional stream, sends "hello quic\n" in two
 *        chunks, and asserts the echoed text reassembles to "hello quic" on the client and the server
 *        delivered exactly one message. Certs are REQUIRED in a QUIC build (hard fail, not silent skip).
 */
TEST(TextSessionQuic, CommandOverQuic) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    async::init();

    ProtocolQuicServer<EchoTextQuicSession> server;
    TextProtocolQuicClient                  client;
    connect_local_quic_pair(server, client);

    auto stream = client.open_bidirectional_stream();
    client.send_stream_data(stream.id(), "hello ", false);
    client.send_stream_data(stream.id(), "quic\n", true);

    EXPECT_TRUE(pump_until(
        [&] {
            auto *response = client.stream_session(stream.id());
            return response && response->last_message == "hello quic";
        },
        std::chrono::seconds(30)));

    auto *server_session = server.stream_session(stream.id());
    auto *client_session = client.stream_session(stream.id());
    ASSERT_NE(server_session, nullptr);
    ASSERT_NE(client_session, nullptr);
    EXPECT_EQ(server_session->messages, 1u);
    EXPECT_EQ(client_session->last_message, "hello quic");

    client.close();
    server.close();
    async::listener::current.clear();
}

/**
 * @test Many command streams multiplex over one QUIC connection
 * @brief Opens 16 bidirectional streams on one connection, each sending `stream-i\n`; pumps until every
 *        client session echoes back `stream-i`, then asserts both endpoints registered exactly 16 sessions.
 */
TEST(TextSessionQuic, ManyCommandStreamsOverOneConnection) {
    ASSERT_TRUE(qb::io::test::require_ssl_files()) << "QUIC build ships its TLS certs; their absence is a packaging regression";

    async::init();

    ProtocolQuicServer<EchoTextQuicSession> server;
    TextProtocolQuicClient                  client;
    connect_local_quic_pair(server, client);

    constexpr std::size_t      stream_count = 16;
    std::vector<std::uint64_t> stream_ids;
    stream_ids.reserve(stream_count);
    for (std::size_t i = 0; i < stream_count; ++i) {
        auto stream = client.open_bidirectional_stream();
        stream_ids.push_back(stream.id());
        client.send_stream_data(stream.id(), std::string{"stream-"} + std::to_string(i) + "\n", true);
    }

    EXPECT_TRUE(pump_until(
        [&] {
            for (std::size_t i = 0; i < stream_ids.size(); ++i) {
                auto *session = client.stream_session(stream_ids[i]);
                if (!session || session->last_message != std::string{"stream-"} + std::to_string(i))
                    return false;
            }
            return true;
        },
        std::chrono::seconds(30)));

    EXPECT_EQ(server.session_count(), stream_count);
    EXPECT_EQ(client.session_count(), stream_count);

    client.close();
    server.close();
    async::listener::current.clear();
}

#endif // QB_HAS_QUIC
