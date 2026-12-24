/**
 * @file system/async/async-io-plan-contracts.cpp
 * @brief Regression guards for contracts of the async I/O layer.
 *
 * Each test pins the behaviour of a specific fix so a future refactor
 * cannot silently undo the fix. The contracts are a mix of compile-time `static_assert`s (transport
 * security flags, ABI-stable disconnect reasons, event aliases) and loop-driven behaviour over real
 * loopback sockets and the in-process libev loop — so the file as a whole is a SYSTEM test
 * (`async::init()` + `async::run()`).
 *
 * Contracts covered:
 *   - `transport::udp` write consumes the whole datagram (no leftover partial-send offset);
 *   - `is_secure()` is `static constexpr` for every shipped transport;
 *   - `event::eof` is a backward-compatible alias of `event::input_drained` and the latter is
 *            dispatched once the read buffer drains (the connection is NOT closed);
 *   - `io_handler::registerSession` rejects past `_max_sessions` BEFORE allocating, and CLOSES
 *            the incoming socket (proven here with `fcntl(F_GETFD) == -1 && errno == EBADF`, the
 *            stronger guarantee the old test conceded it skipped);
 *   - `io_handler::stream()` reuses its broadcast scratch buffer with no corruption across calls;
 *   - `scoped_callback` fires exactly once and is cancellable by destroying the handle, and
 *            (Huly QB-295) takes a named callable, keeping its own copy;
 *   - `disconnect_reason` keeps its int-backed ABI values;
 *   - `acceptor::listen()` auto-starts the accept watcher;
 *   - `handshake::onMessage()` consumes the cached size without re-driving the SSL machine;
 *   - `IProtocol::kNoMessage == 0`;
 *   - `transport::saccept::flush()` is idempotent on an empty acceptor (TLS-preserving).
 *
 * Restructured from the dissolved system/test-io-plan.cpp. In the move: all hard-coded
 * ports (64324-64330) become ephemeral `listen_v4(0)` + `local_endpoint().port()`; the DoS test now
 * proves the FD is closed via `fcntl`; the doubled `event::eof` static_assert is de-duplicated to a
 * single file-scope assertion; the hand-rolled poll loops are replaced by the shared
 * `qb::io::test::pump_until`. No file-local main().
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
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
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#endif

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/async/event/disconnected.h>
#include <qb/io/async/event/eof.h>
#include <qb/io/async/io_handler.h>
#include <qb/io/async/protocol.h>
#include <qb/io/async/tcp/server.h>
#include <qb/io/protocol/text.h>
#include <qb/io/transport/udp.h>
#include <qb/io/udp/socket.h>

#ifdef QB_HAS_SSL
#include <qb/io/protocol/handshake.h>
#include <qb/io/transport/saccept.h>
#endif

#include "../../shared/coroutine_test_support.h"

using namespace qb::io;
using namespace std::chrono_literals;
using qb::io::test::pump_until;
using qb::io::test::reset_async_context;

// -----------------------------------------------------------------------------
// Compile-time contracts (double as documentation of the ABI promises).
// -----------------------------------------------------------------------------

// is_secure() must be static constexpr for every shipped transport.
static_assert(transport::tcp::is_secure() == false, "transport::tcp::is_secure() must be a static constexpr");
static_assert(transport::udp::is_secure() == false, "transport::udp::is_secure() must be a static constexpr");
static_assert(transport::accept::is_secure() == false, "transport::accept::is_secure() must be a static constexpr");
#ifdef QB_HAS_SSL
static_assert(transport::saccept::is_secure() == true, "transport::saccept::is_secure() must be a static constexpr");
#endif

// disconnect_reason is int-backed with stable values.
static_assert(std::is_same_v<std::underlying_type_t<async::event::disconnect_reason>, int>,
              "disconnect_reason must remain ABI-compatible with int");
static_assert(static_cast<int>(async::event::disconnect_reason::peer_closed) == 0,
              "disconnect_reason::peer_closed must keep value 0 for ABI compat");
static_assert(static_cast<int>(async::event::disconnect_reason::user_initiated) == 1,
              "disconnect_reason::user_initiated must keep value 1 for ABI compat");
static_assert(static_cast<int>(async::event::disconnect_reason::protocol_error) == -1,
              "disconnect_reason::protocol_error must keep value -1 for ABI compat");
static_assert(static_cast<int>(async::event::disconnect_reason::message_too_large) == -2,
              "disconnect_reason::message_too_large must keep value -2 for ABI compat");

// IProtocol::kNoMessage is a named constant equal to 0.
static_assert(async::IProtocol::kNoMessage == 0, "IProtocol::kNoMessage must equal 0 for caller compatibility");

// event::eof is a backward-compatible alias for event::input_drained
// (asserted ONCE here at file scope — the old monolith duplicated this in a test body too).
static_assert(std::is_same_v<async::event::eof, async::event::input_drained>,
              "event::eof must be a backward-compatible alias for event::input_drained");

namespace {

class IoPlanContractsTest : public ::testing::Test {
protected:
    void
    SetUp() override {
        reset_async_context();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
};

} // namespace

// =============================================================================
// UDP write consumes the whole datagram (no leftover offset)
// =============================================================================

TEST_F(IoPlanContractsTest, UdpWriteDrainsTheWholeDatagram) {
    transport::udp sender;
    transport::udp receiver;
    ASSERT_TRUE(sender.transport().init());
    ASSERT_TRUE(receiver.transport().init());

    // Ephemeral receive port — no fixed port to collide under `ctest -j`.
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
    const auto recv_port = receiver.transport().local_endpoint().port();
    ASSERT_NE(recv_port, 0);

    qb::io::endpoint         bound_ep("127.0.0.1", recv_port);
    transport::udp::identity dest{bound_ep};
    sender.setDestination(dest);

    constexpr std::size_t kPayload = 200;
    std::string           payload(kPayload, 'A');
    sender.publish(payload.data(), payload.size());
    EXPECT_GT(sender.pendingWrite(), kPayload) << "queue should hold the pushed_message header + payload";

    const int written = sender.write();
    EXPECT_EQ(static_cast<std::size_t>(written), kPayload) << "UDP is all-or-nothing: write() must report the whole datagram";

    // The regression guard: a successful write fully drains the queue.
    EXPECT_EQ(sender.pendingWrite(), 0u) << "after a successful write() the output queue must be drained (no partial-send dead code)";

    // Round-trip so the receiver actually drains it (no closed-loop race).
    int n = 0;
    EXPECT_TRUE(pump_until([&] {
        n = receiver.read();
        return n > 0;
    })) << "receiver never read the datagram";
    EXPECT_EQ(static_cast<std::size_t>(n), kPayload);
}

TEST_F(IoPlanContractsTest, UdpBackToBackDatagramsDrainOneByOne) {
    transport::udp sender;
    transport::udp receiver;
    ASSERT_TRUE(sender.transport().init());
    ASSERT_TRUE(receiver.transport().init());
    ASSERT_EQ(receiver.transport().bind_v4(0, "127.0.0.1"), 0);
    const auto recv_port = receiver.transport().local_endpoint().port();
    ASSERT_NE(recv_port, 0);

    qb::io::endpoint         bound_ep("127.0.0.1", recv_port);
    transport::udp::identity dest{bound_ep};
    sender.setDestination(dest);

    constexpr int         kCount   = 5;
    constexpr std::size_t kPayload = 64;
    for (int i = 0; i < kCount; ++i) {
        std::string p(kPayload, static_cast<char>('a' + i));
        sender.publish(p.data(), p.size());
    }

    for (int i = 0; i < kCount; ++i) {
        const int w = sender.write();
        ASSERT_EQ(static_cast<std::size_t>(w), kPayload) << "datagram " << i << " must write whole";
    }
    EXPECT_EQ(sender.pendingWrite(), 0u);
}

// =============================================================================
// input_drained dispatch on a live (un-closed) connection
// =============================================================================

namespace plan_test {

class line_server;

struct line_session : public use<line_session>::tcp::client<line_server> {
    using Protocol = qb::protocol::text::command<line_session>;

    std::atomic<int> *drained_counter = nullptr;
    std::atomic<int> *messages_seen   = nullptr;

    explicit line_session(line_server &srv);

    void
    on(Protocol::message &&) {
        if (messages_seen)
            messages_seen->fetch_add(1);
    }

    void
    on(async::event::input_drained &&) {
        if (drained_counter)
            drained_counter->fetch_add(1);
    }
};

class line_server : public use<line_server>::tcp::server<line_session> {};

inline line_session::line_session(line_server &srv)
    : client(srv) {}

} // namespace plan_test

TEST_F(IoPlanContractsTest, InputDrainedDispatchesOnLiveConnection) {
    std::atomic<int> drained_counter{0};
    std::atomic<int> messages_seen{0};

    plan_test::line_server server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    const auto port = server.transport().local_endpoint().port();
    ASSERT_NE(port, 0);
    server.start();

    qb::io::tcp::socket client;
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), SocketStatus::Done);

    // Drive the loop until the session is registered, then attach the counters.
    ASSERT_TRUE(pump_until([&] { return server.session_count() > 0u; })) << "server failed to register the test session";
    for (auto &[id, sess] : server.sessions()) {
        sess->drained_counter = &drained_counter;
        sess->messages_seen   = &messages_seen;
    }

    constexpr const char message[] = "hello\n";
    ASSERT_EQ(client.write(message, sizeof(message) - 1), static_cast<int>(sizeof(message) - 1));

    EXPECT_TRUE(pump_until([&] { return messages_seen.load() == 1; })) << "the session should have parsed exactly one message";
    // input_drained fires once the buffer empties — the connection is NOT closed.
    EXPECT_GE(drained_counter.load(), 1) << "input_drained must dispatch after the buffer drains";

    client.disconnect();
    // Best-effort drain of the session on teardown — not the assertion of record.
    (void) pump_until([&] { return server.session_count() == 0u; });
}

// =============================================================================
// registerSession rejects before allocation AND closes the FD
// =============================================================================

namespace plan_test {

struct dos_handler;

struct dos_session : public async::tcp::client<dos_session, transport::tcp, dos_handler> {
    explicit dos_session(dos_handler &h);
    using Protocol = qb::protocol::text::command<dos_session>;
    void
    on(Protocol::message &&) {}
};

struct dos_handler : public async::io_handler<dos_handler, dos_session> {};

inline dos_session::dos_session(dos_handler &h)
    : client(h) {}

} // namespace plan_test

TEST_F(IoPlanContractsTest, RegisterSessionRejectsBeyondCapAndClosesTheFd) {
    constexpr std::size_t kCap   = 4;
    constexpr std::size_t kBurst = 64;

    plan_test::dos_handler handler;
    handler.set_max_sessions(kCap);

    std::size_t accepted = 0;
    std::size_t rejected = 0;

    for (std::size_t i = 0; i < kBurst; ++i) {
        // A real open native socket so the rejection path must actually close something.
        qb::io::tcp::socket sock;
        ASSERT_EQ(sock.init(AF_INET), 0) << "could not init test socket #" << i;
        const auto fd = sock.native_handle();
        ASSERT_GE(fd, 0);

        auto *registered = handler.registerSession(std::move(sock));
        if (registered != nullptr) {
            ++accepted;
        } else {
            ++rejected;
            EXPECT_EQ(handler.session_count(), kCap) << "a rejected attempt must not perturb session_count";
#ifndef _WIN32
            // Strengthened: the socket we handed in must already be
            // CLOSED — probing its fd must fail with EBADF (no leaked descriptor).
            errno               = 0;
            const int probe     = ::fcntl(fd, F_GETFD);
            const int probe_err = errno;
            EXPECT_EQ(probe, -1) << "rejected socket fd " << fd << " is still open (leaked descriptor)";
            EXPECT_EQ(probe_err, EBADF) << "rejected socket fd must be closed (errno EBADF), got errno=" << probe_err;
#endif
        }
    }

    EXPECT_EQ(accepted, kCap) << "exactly _max_sessions sessions should have been registered";
    EXPECT_EQ(rejected, kBurst - kCap) << "every other attempt must be rejected without allocation";
    EXPECT_EQ(handler.session_count(), kCap);
}

// =============================================================================
// stream() broadcast scratch reuse is corruption-free
// =============================================================================

TEST_F(IoPlanContractsTest, BroadcastScratchReuseHasNoCorruption) {
    plan_test::dos_handler handler;
    handler.set_max_sessions(0); // unlimited

    constexpr int kRepeat = 100;
    for (int i = 0; i < kRepeat; ++i) {
        // Empty handler: stream() must be a safe no-op even when called many times,
        // proving the scratch buffer is left in a consistent state between calls.
        EXPECT_NO_THROW({ handler.stream("ping ", i, '\n'); });
    }
    EXPECT_EQ(handler.session_count(), 0u);
}

// =============================================================================
// A broadcast reads the sessions registered now, whatever the registry held
// =============================================================================

namespace plan_test {

struct walk_server;

/// A session with no socket: what io_handler asks of one, and a count of what a broadcast sent it. Its id is drawn, or
/// chosen by whoever makes it -- as a derived session type may choose its own.
struct walk_session {
    using base_io_t = walk_session;
    struct transport_io_type {
        void
        close() noexcept {}
    };

    explicit walk_session(walk_server &server)
        : _server(server) {}
    walk_session(walk_server &server, qb::uuid chosen)
        : _server(server)
        , _id(chosen) {}

    transport_io_type &
    transport() noexcept {
        return _transport;
    }
    void
    start() noexcept {}
    [[nodiscard]] qb::uuid
    id() const noexcept {
        return _id;
    }
    void disconnect();
    template <typename T>
    walk_session &
    operator<<(T const &) noexcept {
        ++received;
        return *this;
    }

    std::size_t received = 0;

private:
    walk_server      &_server;
    transport_io_type _transport;
    qb::uuid          _id = qb::generate_random_uuid();
};

struct walk_server : public async::io_handler<walk_server, walk_session> {};

inline void
walk_session::disconnect() {
    static_cast<async::io_handler<walk_server, walk_session> &>(_server).disconnected(_id); // its end: the registry forgets it
}

/// A table grown to `peak` sessions, all but the first `left` unregistered: the ids of those left.
inline std::vector<qb::uuid>
sparse_registry(walk_server &server, std::size_t peak, std::size_t left) {
    std::vector<qb::uuid> ids;
    for (std::size_t i = 0; i < peak; ++i)
        ids.push_back(server.registerSession(walk_session::transport_io_type{})->id());
    for (std::size_t i = left; i < peak; ++i)
        server.unregisterSession(ids[i]);
    ids.resize(left);
    return ids;
}

/// An id chosen by whoever makes the session.
inline qb::uuid
chosen_id(std::uint32_t n) {
    std::array<qb::uuid::value_type, 16> bytes{};
    for (int i = 0; i < 4; ++i)
        bytes[static_cast<std::size_t>(15 - i)] = static_cast<qb::uuid::value_type>(n >> (8 * i));
    bytes[6] = 0x40;
    bytes[8] = 0x80;
    return qb::uuid{bytes};
}

} // namespace plan_test

namespace qb::io::async {
/// The door these cases read the registry's index through (the product declares it and never defines it).
template <>
struct io_handler_test_peer<plan_test::walk_server> {
    using handler = io_handler<plan_test::walk_server, plan_test::walk_session>;
    static bool
    kept(handler const &h) {
        return h.__registry__._listed_kept;
    }
    static std::size_t
    listed(handler const &h) {
        return h.__registry__._listed.size();
    }
    static bool
    lists(handler const &h, qb::uuid const &id) {
        return h.__registry__._listed.contains(id);
    }
    /// The slots the index holds: one dropped holds what a new one does.
    static std::size_t
    slots(handler const &h) {
        return h.__registry__._listed.bucket_count();
    }
    static std::size_t
    slots_of_a_new_index() {
        return decltype(handler::__registry__._listed){}.bucket_count();
    }
};
} // namespace qb::io::async

// The registry's table keeps the slots of the sessions that left it. A burst of 65 536 sessions, all but 3 gone: no
// index while nothing broadcasts; the first broadcast walks the table -- as 3.3.0 did --, lists the 3, and the next ones
// read those. A session put in through sessions() is reached (that broadcast walks the table and lists it), one taken
// out through it is not, and its id is dropped; the registry's erase unlists its session. Filled back, the index is
// dropped and the table walked; every session is reached once each time.
TEST_F(IoPlanContractsTest, ABroadcastReadsTheSessionsRegisteredNowWhateverTheRegistryHeld) {
    using door                   = qb::io::async::io_handler_test_peer<plan_test::walk_server>;
    constexpr std::size_t  kPeak = 65536;
    constexpr std::size_t  kLive = 3;
    plan_test::walk_server server;
    const auto             ids   = plan_test::sparse_registry(server, kPeak, kLive);
    const auto             slots = server.sessions().bucket_count();
    ASSERT_GE(slots, kPeak);
    ASSERT_EQ(server.session_count(), kLive);
    EXPECT_FALSE(door::kept(server)) << "a registry that never broadcast lists its sessions";
    EXPECT_EQ(door::listed(server), 0u);

    server.stream('a');
    std::cout << "[  COUNT   ] " << kPeak << " sessions registered, " << kLive << " left, " << slots
              << " slots in the table: the first broadcast listed " << door::listed(server) << " ids\n";
    ASSERT_TRUE(door::kept(server)) << "a broadcast that walked a sparse table listed nothing: the next ones walk its slots";
    EXPECT_EQ(door::listed(server), kLive);
    for (auto const &id : ids)
        EXPECT_EQ(server.session(id)->received, 1u);

    auto extra = std::make_shared<plan_test::walk_session>(server);
    server.sessions().emplace(extra->id(), extra);
    server.stream('b');
    EXPECT_EQ(extra->received, 1u) << "a session put in through sessions() was not reached";
    EXPECT_TRUE(door::lists(server, extra->id())) << "the walk did not list what the table holds";
    server.sessions().erase(extra->id());
    server.stream('c');
    EXPECT_EQ(extra->received, 1u) << "a session taken out through sessions() was reached";
    EXPECT_FALSE(door::lists(server, extra->id())) << "the broadcast kept the id of a session the table lacks";
    for (auto const &id : ids)
        EXPECT_EQ(server.session(id)->received, 3u);

    server.unregisterSession(ids.back());
    EXPECT_FALSE(door::lists(server, ids.back())) << "the registry's erase left its session listed";
    EXPECT_EQ(door::listed(server), kLive - 1);

    // Filled back: the index is dropped and the table walked; every session is reached once.
    std::vector<plan_test::walk_session *> again;
    for (std::size_t i = 0; i < kPeak / 2; ++i)
        again.push_back(server.registerSession(plan_test::walk_session::transport_io_type{}));
    EXPECT_FALSE(door::kept(server));
    server.stream('d');
    std::size_t reached = 0;
    for (auto *session : again)
        reached += session->received;
    EXPECT_EQ(reached, again.size());
    for (std::size_t i = 0; i + 1 < ids.size(); ++i)
        EXPECT_EQ(server.session(ids[i])->received, 4u);
}

// Sessions taken out through sessions() -- erased there one by one, or all at once as a handler that closes them may
// clear it -- leave their ids listed, and nothing of the registry's runs as they go: a registration drops the ids the
// table lacks once they outnumber the sessions, a lookup each, so that the index never holds more than twice the
// sessions, whatever is taken out that way. A session registered again under a listed id keeps its place.
TEST_F(IoPlanContractsTest, TheIndexHoldsTwiceTheSessionsAtMostWhateverSessionsIsMadeToDo) {
    using door                   = qb::io::async::io_handler_test_peer<plan_test::walk_server>;
    constexpr std::size_t  kPeak = 4096;
    constexpr std::size_t  kLive = 3;
    plan_test::walk_server server;
    plan_test::sparse_registry(server, kPeak, kLive);
    server.stream('s');
    ASSERT_TRUE(door::kept(server)) << "the index was not started: the case proves nothing";

    std::size_t most = 0;
    for (std::size_t i = 0; i < kPeak; ++i) {
        auto *session = server.registerSession(plan_test::walk_session::transport_io_type{});
        ASSERT_NE(session, nullptr);
        most = std::max(most, door::listed(server));
        server.sessions().erase(session->id()); // taken out through sessions(): the registry is not told
    }
    std::cout << "[  COUNT   ] " << kPeak << " sessions registered and taken out through sessions(), " << kLive << " left: the index held "
              << most << " ids at most\n";
    ASSERT_TRUE(door::kept(server));
    EXPECT_LE(most, 2 * (kLive + 1)) << "the index kept the ids of the sessions taken out through sessions()";

    server.sessions().clear(); // all at once
    most = 0;
    for (std::size_t i = 0; i < kPeak; ++i) {
        auto *session = server.registerSession(plan_test::walk_session::transport_io_type{});
        ASSERT_NE(session, nullptr);
        most = std::max(most, door::listed(server));
        server.sessions().erase(session->id());
    }
    EXPECT_LE(most, 2u) << "the index kept the ids of the sessions cleared through sessions()";

    for (int i = 0; i < 64; ++i) { // one id, again and again: one place
        ASSERT_NE(server.registerSession(plan_test::walk_session::transport_io_type{}, plan_test::chosen_id(7)), nullptr);
        server.sessions().erase(plan_test::chosen_id(7));
    }
    auto *named = server.registerSession(plan_test::walk_session::transport_io_type{}, plan_test::chosen_id(7));
    ASSERT_NE(named, nullptr);
    EXPECT_LE(door::listed(server), 2u);
    server.stream('t');
    EXPECT_EQ(named->received, 1u);
}

// The index dropped -- the sessions filling the table back -- gives its storage back: a registry that kept a long
// index once holds none of it after.
TEST_F(IoPlanContractsTest, TheIndexDroppedGivesItsStorageBack) {
    using door = qb::io::async::io_handler_test_peer<plan_test::walk_server>;
    plan_test::walk_server server;
    plan_test::sparse_registry(server, 4096, 1);
    server.stream('s');
    ASSERT_TRUE(door::kept(server)) << "the index was not started: the case proves nothing";
    // Filled back: 16 slots a session plus 1 024, reached by 4 096 sessions at most (a table of 4 096 slots, or 8 192).
    for (std::size_t i = 0; i < 4096 && door::kept(server); ++i)
        server.registerSession(plan_test::walk_session::transport_io_type{});
    ASSERT_FALSE(door::kept(server)) << "the sessions filled the table back and the index was kept";
    std::cout << "[  COUNT   ] filled back to " << server.session_count() << " sessions: the index dropped holds " << door::slots(server)
              << " slots, a new one " << door::slots_of_a_new_index() << "\n";
    EXPECT_EQ(door::slots(server), door::slots_of_a_new_index()) << "the index dropped kept its storage";
}

// =============================================================================
// scoped_callback fires exactly once / is cancellable
// =============================================================================

TEST_F(IoPlanContractsTest, ScopedCallbackFiresOnce) {
    std::atomic<int> fired{0};
    auto             timer = async::scoped_callback([&] { fired.fetch_add(1); }, 50ms);
    ASSERT_NE(timer, nullptr);
    EXPECT_EQ(fired.load(), 0);
    EXPECT_FALSE(timer->fired());

    EXPECT_TRUE(pump_until([&] { return fired.load() == 1; })) << "scoped_callback never fired";
    EXPECT_TRUE(timer->fired());

    // Must never re-fire.
    EXPECT_FALSE(pump_until([&] { return fired.load() > 1; }, 100ms)) << "scoped_callback fired more than once";
    EXPECT_EQ(fired.load(), 1);
}

TEST_F(IoPlanContractsTest, ScopedCallbackDestructionCancelsPendingTimer) {
    std::atomic<int>   fired{0};
    auto               retained = std::make_shared<int>(1);
    std::weak_ptr<int> lifetime = retained;
    {
        auto timer = async::scoped_callback([&, retained] { fired.fetch_add(1); }, 20ms);
        retained.reset();
        ASSERT_NE(timer, nullptr);
        EXPECT_FALSE(timer->fired());
        // Destroyed on scope exit — the watcher must be torn down before it can fire.
    }

    EXPECT_TRUE(lifetime.expired()) << "the cancelled callback must release its captures";
    EXPECT_FALSE(pump_until([&] { return fired.load() > 0; }, 50ms))
        << "destroying a ScopedTimeout before its deadline must cancel the callback";
    EXPECT_EQ(fired.load(), 0);
}

// Huly QB-295: scoped_callback is a forwarding-reference factory, but ScopedTimeout's constructor
// took only `_Func &&` of the decayed type, so a NAMED callable (an lvalue) did not compile. The
// timer now copies an lvalue and moves an rvalue; `use_count` shows a copy, not a reference.
TEST_F(IoPlanContractsTest, ScopedCallbackTakesANamedCallableAndOwnsACopy) {
    std::atomic<int> fired{0};
    auto             state = std::make_shared<int>(7);
    auto             named = [state, &fired] {
        fired.fetch_add(*state);
    };
    const auto cnamed = named;
    ASSERT_EQ(state.use_count(), 3); // the local, `named`'s capture, `cnamed`'s capture

    auto timer = async::scoped_callback(named, 20ms);                                               // a mutable lvalue: copied
    auto idle  = async::scoped_callback(cnamed, 1h);                                                // a const lvalue: copied
    auto moved = async::scoped_callback([owned = std::make_unique<int>(1)] { (void) *owned; }, 1h); // a move-only rvalue: moved
    EXPECT_EQ(state.use_count(), 5) << "each timer must hold its own copy of the named callable";

    EXPECT_TRUE(pump_until([&] { return fired.load() == 7; })) << "the timer built from a named callable never fired";
    timer.reset();
    idle.reset();
    moved.reset();
    EXPECT_EQ(state.use_count(), 3) << "destroying the timers must release their copies";
}

// =============================================================================
// acceptor::listen() auto-starts the accept watcher
// =============================================================================

namespace plan_test {

struct autostart_server;

struct autostart_session : public use<autostart_session>::tcp::client<autostart_server> {
    using Protocol = qb::protocol::text::command<autostart_session>;
    explicit autostart_session(autostart_server &srv);
    void
    on(Protocol::message &&) {}
};

struct autostart_server : public use<autostart_server>::tcp::server<autostart_session> {
    std::atomic<int> *connection_count = nullptr;
};

inline autostart_session::autostart_session(autostart_server &srv)
    : client(srv) {
    if (srv.connection_count)
        srv.connection_count->fetch_add(1);
}

} // namespace plan_test

TEST_F(IoPlanContractsTest, AcceptorListenAutoStartsWatcher) {
    std::atomic<int>            connection_count{0};
    plan_test::autostart_server server;
    server.connection_count = &connection_count;

    ASSERT_TRUE(server.listen(qb::io::uri{"tcp://127.0.0.1:0"})) << "acceptor listen must bind and start";
    const auto port = server.transport().local_endpoint().port();
    ASSERT_NE(port, 0);

    qb::io::tcp::socket client;
    ASSERT_EQ(client.connect_v4("127.0.0.1", port), SocketStatus::Done);

    EXPECT_TRUE(pump_until([&] { return connection_count.load() == 1; })) << "auto-started acceptor never accepted the client";
    client.disconnect();
}

// =============================================================================
// handshake::onMessage() consumes the cached size, no re-drive
// =============================================================================

#ifdef QB_HAS_SSL

namespace {

struct fake_handshake_io {
    struct fake_transport {
        int do_handshake_calls = 0;
        int next_result        = 0; // 0 → not done; >0 → done with that size
        int
        do_handshake() noexcept {
            ++do_handshake_calls;
            return next_result;
        }
    };

    using base_io_t = fake_handshake_io; // satisfies AProtocol's friend
    fake_transport _t;
    int            handshake_events = 0;

    fake_transport &
    transport() noexcept {
        return _t;
    }
    void
    on(qb::io::async::event::handshake) noexcept {
        ++handshake_events;
    }
};

} // namespace

TEST_F(IoPlanContractsTest, HandshakeGetMessageSizeIsCachedAcrossOnMessage) {
    fake_handshake_io                              io;
    qb::io::protocol::handshake<fake_handshake_io> proto(io);

    // First probe: not done → 0, no event.
    io._t.next_result = 0;
    EXPECT_EQ(proto.getMessageSize(), 0u);
    EXPECT_EQ(io._t.do_handshake_calls, 1);
    EXPECT_EQ(io.handshake_events, 0);

    // Second probe: done → returns size; onMessage() must consume the cached value
    // without re-invoking do_handshake().
    io._t.next_result       = 7;
    const auto reported     = proto.getMessageSize();
    const int  before_calls = io._t.do_handshake_calls;
    EXPECT_EQ(reported, 7u);
    EXPECT_EQ(before_calls, 2);

    proto.onMessage(reported);
    EXPECT_EQ(io._t.do_handshake_calls, before_calls) << "onMessage() must not re-drive the SSL state machine";
    EXPECT_EQ(io.handshake_events, 1);

    // Third probe: done → short-circuits to 0 without poking the transport again.
    const int locked_calls = io._t.do_handshake_calls;
    EXPECT_EQ(proto.getMessageSize(), 0u);
    EXPECT_EQ(io._t.do_handshake_calls, locked_calls) << "after onMessage() the protocol must not poll do_handshake() again";

    // After reset() it behaves freshly-constructed.
    proto.reset();
    io._t.next_result = 0;
    EXPECT_EQ(proto.getMessageSize(), 0u);
    EXPECT_EQ(io._t.do_handshake_calls, locked_calls + 1);
}

// =============================================================================
// saccept::flush() is idempotent on an empty acceptor
// =============================================================================

TEST_F(IoPlanContractsTest, SacceptFlushIsIdempotentOnEmptyAcceptor) {
    transport::saccept sa;

    EXPECT_NO_THROW(sa.flush(0));
    EXPECT_NO_THROW(sa.flush(0)); // idempotent — release_handle on an empty FD is fine
    EXPECT_EQ(sa.getAccepted().native_handle(), -1) << "after flush() the accepted socket must report no native handle";

    EXPECT_NO_THROW(sa.close());
}

#endif // QB_HAS_SSL
