/**
 * @file qb/tests/io/system/tcp/session-close-after-peer.cpp
 * @brief How a server session's connection ends when the session ends it, and what a disposed session that is still
 *        held does (Huly QB-1270).
 *
 * A session that ends its own connection -- `disconnect()` with everything it had queued written -- is released by
 * its server at once, as before, but its descriptor no longer closes with it: the session's destructor would close
 * a socket whose peer's bytes are unread, which TCP turns into a reset, and on Windows a reset destroys what the
 * peer has received and not read yet -- the session's last bytes. The descriptor goes to the thread's loop instead
 * (`detail::close_after_peer`): the peer reads everything, then EOF, and the loop closes the descriptor when the
 * peer closes, at the session's `linger()`, or after 16 MiB dropped.
 *
 * What still closes with the session, as before: a session that already waited for its peer through
 * `close_after_deliver()` (Huly QB-1089) -- no second wait --, one with output still queued, one its own size guard
 * ended (the peer is the one flooding), and one whose `linger()` is zero.
 *
 * `close_after_deliver()` itself is unchanged and bounded in TIME alone: it is the close that lets a peer that is
 * still sending -- an upload answered early -- read the reply. A peer that writes 64 MiB into a session lingering
 * there is read to its end and reads the whole reply, then EOF.
 *
 * And a disposed session that something still holds -- `server.session(id)` is a `shared_ptr` -- is no longer
 * dispatched: its watcher is stopped at dispose whoever ended the connection. Before, it stayed started on a
 * descriptor that was readable or writable, and the loop called the dead session on every pass until it was let go
 * -- a watcher that, after the hand-over above, would also have watched a number the loop closes and the system hands
 * out again. The same stop is in `input<>::dispose()` and `output<>::dispose()`.
 *
 * The standalone side (a client that ends its own connection) is in standalone-dispose-ends-transport.cpp; the
 * POSIX-only cases (a descriptor limit) in close-after-peer-posix.cpp.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/lingering_close.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/system/allocator/pipe.h>

#include "../../shared/close_after_peer_support.h"
#include "../../shared/coroutine_test_support.h"
#include "../../shared/loop_kill.h"
#include "qb_test_buried.h" // a destroyed server's block, overwritten and kept: a read of it stops the case

using namespace std::chrono_literals;

namespace session_close_after_peer_test {

using namespace qb::io::test::close_after_peer;

// What the session under test saw and left: one session per case; the loop, the server and the peer share the
// test's thread.
struct State {
    std::function<void()> on_disconnect;
    std::function<void()> on_registered;
    int                   destroyed      = 0;
    int                   disconnected   = 0;
    int                   reason         = 0;
    bool                  lingering_seen = false;
    int                   commands       = 0; ///< commands the session has read
    steady::time_point    command_at{};
    double                destroyed_ms           = -1; ///< since the last command
    std::size_t           closing_at_destruction = 99;
    ::socket_type         handle                 = qb::io::invalid_socket;
    qb::uuid              id{};
    qb::duration          linger           = 2s;
    std::size_t           max_message_size = 0;
    int                   eos              = 0;  ///< `event::eos` told to the session
    int                   error            = -1; ///< what its end told as its error
};
State *g_state = nullptr;

/// The reply of the "answer" command: a few hundred octets, then `LAST`.
std::string
reply() {
    return std::string(300, 'r') + std::string(LAST);
}

class Server;

class Session : public qb::io::use<Session>::tcp::client<Server> {
public:
    using Protocol = qb::protocol::text::command<Session>;

    explicit Session(IOServer &server)
        : client(server) {}

    ~Session() {
        ++g_state->destroyed;
        g_state->destroyed_ms           = ms_since(g_state->command_at);
        g_state->closing_at_destruction = closing();
    }

    void
    on(Protocol::message &&message) {
        g_state->command_at = steady::now();
        ++g_state->commands;
        if (message.text == "bye") { // says its last bytes and ends the connection, everything written
            *this << LAST;
            disconnect();
        } else if (message.text == "cad") { // the QB-1089 close: deliver, then wait for the peer
            *this << LAST;
            close_after_deliver();
        } else if (message.text == "answer") { // a reply that a peer still sending must read
            *this << reply();
            close_after_deliver();
        } else if (message.text == "fill") { // output the peer does not read: the socket's buffers fill
            publish(std::string(std::size_t{8} << 20, 'f'));
        } else if (message.text == "big") { // ends with output the peer has not taken
            publish(std::string(std::size_t{8} << 20, 'b'));
            disconnect();
        }
    }

    void
    on(qb::io::async::event::eos &&) {
        ++g_state->eos;
    }

    void
    on(qb::io::async::event::disconnected &&event) {
        ++g_state->disconnected;
        g_state->reason = event.reason;
        g_state->error  = event.error_code.value();
        if (g_state->on_disconnect)
            g_state->on_disconnect();
    }

    /// What libev's fd_kill() does to the watcher of a descriptor its backend refused.
    void
    killed_as_fd_kill_does() noexcept {
        qb::io::test::plant_the_loops_kill(this->_async_event);
    }
};

class Server
    : public qb::io::use<Server>::tcp::server<Session>
    , public qb::test::buried {
public:
    void
    on(IOSession &session) {
        session.set_linger(g_state->linger);
        if (g_state->max_message_size)
            session.set_max_message_size(g_state->max_message_size);
        g_state->handle = session.transport().native_handle();
        g_state->id     = session.id();
        if (g_state->on_registered)
            g_state->on_registered();
    }
};

/// Every case leaves nothing behind: no closing socket once the loop is cleared, no descriptor (counted on POSIX).
class LoopCensus : public ::testing::Test {
protected:
    DescriptorCensus census;

    void
    SetUp() override {
        // listener::current builds its loop on first use (Huly QB-1246): ask for it. The backend's own descriptors
        // (epoll's on Linux, the wake's on the first run) live as long as the process: the census starts after them.
        (void) qb::io::async::listener::current.loop();
        qb::io::async::run(EVRUN_NOWAIT);
        expect_the_backend_asked_for(); // QB_EV_BACKEND, when it pins one: a run on another backend proves nothing of it
        census.start();
    }

    void
    TearDown() override {
        qb::io::async::listener::current.clear();
        EXPECT_EQ(closing(), 0u) << "listener::clear() left a closing socket";
        expect_no_descriptor_left(census); // named, and another thread's told apart (DescriptorCensus)
    }
};

class SessionCloseAfterPeer : public LoopCensus {
protected:
    State                   state;
    std::unique_ptr<Server> server;
    qb::io::tcp::socket     peer;

    void
    SetUp() override {
        LoopCensus::SetUp();
        g_state = &state;
    }

    void
    TearDown() override {
        peer.close();
        server.reset();
        LoopCensus::TearDown();
        g_state = nullptr;
    }

    /// The server listens, the peer connects, the session is registered.
    void
    open() {
        server = std::make_unique<Server>();
        ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        const auto port = server->transport().local_endpoint().port();
        server->start();
        ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return server->session_count() == 1u; })) << "the session was never registered";
        state.command_at = steady::now();
    }

    /// The session lingers, then is asked for a write pass with nothing queued: `ready_to_write()`, or a `publish()`
    /// with no operand; 100 ms of passes of its loop follow, a millisecond apart.
    void
    lingering_session_asked_for_a_write_pass(bool empty_publish) {
        state.linger = 60s;
        ASSERT_NO_FATAL_FAILURE(open());
        ASSERT_EQ(peer.write("cad\n", 4), 4);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return session_lingering(); })) << "the session never lingered";
        ASSERT_EQ(state.eos, 1) << "the delivery's own eos was not told: the case proves nothing";
        for (auto &[id, session] : server->sessions()) {
            if (empty_publish)
                session->publish();
            else
                session->ready_to_write();
        }
        pump(100ms);
        EXPECT_EQ(state.eos, 1) << "a lingering session was told eos at every pass of its loop";
        EXPECT_TRUE(session_lingering()) << "the session stopped lingering";
        EXPECT_EQ(state.disconnected, 0);
    }

    /// The end a lingering session told, whole: compared with the control's -- a bound that elapsed with no ask.
    struct Told {
        int  destroyed, disconnected, reason, error, eos;
        bool operator==(Told const &) const = default;
    };
    [[nodiscard]] Told
    told() const {
        return {state.destroyed, state.disconnected, state.reason, state.error, state.eos};
    }

    /// The session lingers with a bound of `bound`; `ask` is made of it -- nothing, `ready_to_write()`, an empty
    /// `publish()`. With `away`, the test's thread then stays away from the loop past the bound -- a handler that takes
    /// long, a loaded host --: the bound's event and the writability asked for come as ONE dispatch.
    /// With `run_to_end`, the loop then runs until the session ends.
    /// A linger may elapse in the very step of the loop that began it, on a host that stops this thread there: the session
    /// is gone before it is seen lingering, and another is opened, five times at most.
    template <typename Ask>
    void
    lingering_session_asked(Ask &&ask, bool away, std::chrono::milliseconds bound = 100ms, bool run_to_end = true) {
        for (int time = 1;; ++time) {
            state        = State{};
            state.linger = bound;
            ASSERT_NO_FATAL_FAILURE(open());
            ASSERT_EQ(peer.write("cad\n", 4), 4);
            ASSERT_TRUE(qb::io::test::pump_until([&] { return session_lingering() || state.destroyed != 0; })) << "the session never lingered";
            if (state.destroyed == 0 || time == 5)
                break;
            next_shape();
        }
        ASSERT_TRUE(session_lingering()) << "the session never lingered";
        ASSERT_EQ(state.eos, 1) << "the delivery's own eos was not told: the case proves nothing";
        for (auto &[id, session] : server->sessions())
            ask(*session);
        if (away)
            std::this_thread::sleep_for(bound + 150ms); // past the bound, the loop not run
        if (run_to_end)
            static_cast<void>(pump_while_not([&] { return state.destroyed == 1; }));
    }

    /// The case's connection ended, the next shape of a case gets a server and a peer of its own.
    void
    next_shape() {
        peer.close();
        server.reset();
        qb::io::async::run(EVRUN_NOWAIT);
    }

    /// What the first pass of the loop that dispatches something dispatches, a millisecond between passes, 1000 at most.
    /// Bounded in passes: the backend reports what was asked for at a pass of its choosing -- the first one under epoll,
    /// the second on Windows --, and a host that stops this thread leaves one pass, or none, to any span of time.
    static std::size_t
    first_events() {
        std::size_t events = 0;
        for (int pass = 0; pass < 1000 && events == 0; ++pass) {
            if (pass)
                std::this_thread::sleep_for(1ms);
            events = events_in(1);
        }
        return events;
    }

    /// Whether the session under test is lingering through close_after_deliver().
    bool
    session_lingering() {
        for (auto &[id, session] : server->sessions())
            if (session->lingering())
                return true;
        return false;
    }
};

// A minimal owner for the session branch of input<>::dispose() and output<>::dispose(): `server().disconnected(id())`.
struct Registry {
    std::size_t released = 0;

    void
    disconnected(int) noexcept {
        ++released;
    }
};

/// A server-side session on `input<>` alone: it owns its socket and frames nothing. Its owner is `Owner`, told of its
/// end under an id of type `Id`: the minimal one above, or a registry of qb's (`RegistryOf` below).
template <typename Owner, typename Id>
class InputSessionOn : public qb::io::async::input<InputSessionOn<Owner, Id>> {
    qb::io::tcp::socket       _transport;
    qb::allocator::pipe<char> _in;
    Owner                    &_server;
    Id                        _id;

public:
    constexpr static const bool has_server = true;
    using transport_io_type                = qb::io::tcp::socket; ///< what a registry of qb's asks of a session class

    std::size_t           disconnected_events = 0;
    std::function<void()> on_disconnect; ///< run once, as the session is told it disconnected

    InputSessionOn(Owner &owner, qb::io::tcp::socket &&accepted, Id id = Id{1})
        : _transport(std::move(accepted))
        , _server(owner)
        , _id(id) {}

    Owner &
    server() noexcept {
        return _server;
    }
    [[nodiscard]] Id
    id() const noexcept {
        return _id;
    }
    qb::io::tcp::socket &
    transport() noexcept {
        return _transport;
    }
    qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }

    int
    read() noexcept {
        constexpr std::size_t chunk = 4096;
        auto *const           into  = _in.allocate_back(chunk);
        const int             ret   = _transport.read(into, chunk);
        _in.free_back(ret > 0 ? chunk - static_cast<std::size_t>(ret) : chunk);
        return ret;
    }
    void
    flush(std::size_t size) noexcept {
        _in.free_front(size);
    }
    void
    eof() noexcept {
        if (_in.empty())
            _in.reset();
        else
            _in.reorder();
    }

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
        if (auto act = std::exchange(on_disconnect, {}))
            act();
    }
};
using InputSession = InputSessionOn<Registry, int>;

/// A protocol that never finds a message: the input session reads, keeps, and waits.
template <typename Io>
class NoMessageOf : public qb::io::async::AProtocol<Io> {
public:
    explicit NoMessageOf(Io &io) noexcept
        : qb::io::async::AProtocol<Io>(io) {}

    std::size_t
    getMessageSize() noexcept final {
        return 0u;
    }
    void
    onMessage(std::size_t) noexcept final {}
    void
    reset() noexcept final {}
};
using NoMessage = NoMessageOf<InputSession>;

/// A server-side session on `output<>` alone: it owns its socket and writes what it is given. Its owner and its id
/// as the input session's.
template <typename Owner, typename Id>
class OutputSessionOn : public qb::io::async::output<OutputSessionOn<Owner, Id>> {
    qb::io::tcp::socket       _transport;
    qb::allocator::pipe<char> _out;
    Owner                    &_server;
    Id                        _id;

public:
    constexpr static const bool has_server = true;
    using transport_io_type                = qb::io::tcp::socket; ///< what a registry of qb's asks of a session class

    std::size_t           disconnected_events = 0;
    std::function<void()> on_disconnect; ///< run once, as the session is told it disconnected

    OutputSessionOn(Owner &owner, qb::io::tcp::socket &&accepted, Id id = Id{1})
        : _transport(std::move(accepted))
        , _server(owner)
        , _id(id) {}

    Owner &
    server() noexcept {
        return _server;
    }
    [[nodiscard]] Id
    id() const noexcept {
        return _id;
    }
    qb::io::tcp::socket &
    transport() noexcept {
        return _transport;
    }
    qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }

    int
    write() noexcept {
        const int ret = _transport.write(_out.begin(), _out.size());
        if (ret > 0)
            _out.free_front(static_cast<std::size_t>(ret));
        return ret;
    }

    void
    on(qb::io::async::event::disconnected &&) {
        ++disconnected_events;
        if (auto act = std::exchange(on_disconnect, {}))
            act();
    }
};
using OutputSession = OutputSessionOn<Registry, int>;

/// A registry of qb's that owns sessions of one of the two classes above, on no acceptor: what a program that builds
/// its session class on `input<>` or `output<>` alone registers it in.
template <template <typename, typename> class SessionOn>
struct RegistryOf
    : public qb::io::async::io_handler<RegistryOf<SessionOn>, SessionOn<RegistryOf<SessionOn>, qb::uuid>>
    , public qb::test::buried {
    using session_t = SessionOn<RegistryOf, qb::uuid>;
};

/// The same, whose own `disconnected()` throws before it calls the registry's (Huly QB-1352).
template <template <typename, typename> class SessionOn>
struct ThrowingRegistryOf
    : public qb::io::async::io_handler<ThrowingRegistryOf<SessionOn>, SessionOn<ThrowingRegistryOf<SessionOn>, qb::uuid>> {
    using session_t = SessionOn<ThrowingRegistryOf, qb::uuid>;
    int told        = 0;

    void
    disconnected(qb::uuid const &) {
        ++told;
        throw std::runtime_error("the registry's own disconnected() threw");
    }
};

/// A loopback pair: `accepted` for a session to own, `peer` for the test.
void
accept_pair(qb::io::tcp::socket &accepted, qb::io::tcp::socket &peer) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    ASSERT_EQ(listener.accept(accepted), qb::io::SocketStatus::Done);
}

class HeldBaseSession : public LoopCensus {};

// -----------------------------------------------------------------------------
// A server's class that has names of its own
// -----------------------------------------------------------------------------

/// What the sessions of the servers below saw and did.
struct NamedState {
    std::function<void()> on_disconnect; ///< run once, by the first session that is told it disconnected
    int                   disconnected = 0;
    int                   destroyed    = 0;
};
NamedState *g_named = nullptr;

struct as_itself;
struct as_player;
struct as_admin;

/// A session of the simplest kind for a server class that varies (`Kind` tells two session classes of one server
/// apart): it counts its ends, and the first one told that it disconnected runs what the case asks.
template <typename ServerOf, typename Kind = as_itself>
class SessionOf : public qb::io::async::tcp::client<SessionOf<ServerOf, Kind>, qb::io::transport::tcp, ServerOf> {
    using client_t = qb::io::async::tcp::client<SessionOf<ServerOf, Kind>, qb::io::transport::tcp, ServerOf>;

public:
    using Protocol = qb::protocol::text::command<SessionOf>;

    explicit SessionOf(ServerOf &server)
        : client_t(server) {}
    ~SessionOf() {
        ++g_named->destroyed;
    }

    void
    on(typename Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        ++g_named->disconnected;
        if (auto act = std::exchange(g_named->on_disconnect, {}))
            act();
    }
};

template <typename ServerOf>
using ServerBaseOf = qb::io::async::tcp::server<ServerOf, SessionOf<ServerOf>, qb::io::transport::accept>;

/// A server that keeps a count of its own under a name qb's registry had given a member function.
class ServerWithACountNamedAsTheRegistry
    : public ServerBaseOf<ServerWithACountNamedAsTheRegistry>
    , public qb::test::buried {
public:
    int session_registry = 0;
};

/// A server with a member function of its own under that name.
class ServerWithAFunctionNamedAsTheRegistry
    : public ServerBaseOf<ServerWithAFunctionNamedAsTheRegistry>
    , public qb::test::buried {
public:
    void
    session_registry() noexcept {}
};

/// A base of the program's own whose members bear the names the lifetime of qb's registry and acceptor bore.
struct GameLoop {
    int frame              = 0; ///< the frame the game is at
    int entities_destroyed = 0;
    int session_registry   = 0;

    void
    mark_destroyed() noexcept {
        ++entities_destroyed;
    }
};

/// A server on that base, which uses each of the three names: found in qb's bases too, each was ambiguous there.
class ServerOnAGameLoop
    : public GameLoop
    , public ServerBaseOf<ServerOnAGameLoop>
    , public qb::test::buried {
public:
    void
    on(IOSession &) {
        ++frame;
        mark_destroyed();
        ++session_registry;
    }
};

/// One server on two registries, each session class naming it. Where both registries declare a name the server says
/// which it means, as a program on 3.3.0 does: one disconnected() that tells both.
class ServerOnTwoRegistries
    : public qb::io::async::io_handler<ServerOnTwoRegistries, SessionOf<ServerOnTwoRegistries, as_player>>
    , public qb::io::async::io_handler<ServerOnTwoRegistries, SessionOf<ServerOnTwoRegistries, as_admin>>
    , public qb::test::buried {
public:
    using players = qb::io::async::io_handler<ServerOnTwoRegistries, SessionOf<ServerOnTwoRegistries, as_player>>;
    using admins  = qb::io::async::io_handler<ServerOnTwoRegistries, SessionOf<ServerOnTwoRegistries, as_admin>>;

    [[nodiscard]] std::shared_ptr<void>
    session(qb::uuid const &id) {
        if (auto found = players::session(id))
            return found;
        return admins::session(id);
    }
    void
    disconnected(qb::uuid const &id) {
        players::disconnected(id);
        admins::disconnected(id);
    }
};

class ServerOfSelfWritingSessions;

/// A session whose class declares an operator<< of its own -- it hides the one of qb's io base -- and counts what it
/// is given there.
class SelfWritingSession : public qb::io::use<SelfWritingSession>::tcp::client<ServerOfSelfWritingSessions> {
public:
    using Protocol = qb::protocol::text::command<SelfWritingSession>;

    explicit SelfWritingSession(IOServer &server)
        : client(server) {}

    void
    on(Protocol::message &&) {}

    template <typename T>
    SelfWritingSession &
    operator<<(T const &) noexcept {
        ++operands;
        return *this;
    }

    static inline int operands = 0; ///< operands the class's own operator<< was given
};

class ServerOfSelfWritingSessions : public qb::io::use<ServerOfSelfWritingSessions>::tcp::server<SelfWritingSession> {};

class ServerWithNamesOfItsOwn : public LoopCensus {
protected:
    NamedState          named;
    qb::io::tcp::socket peer, other_peer;

    void
    SetUp() override {
        LoopCensus::SetUp();
        g_named = &named;
    }

    void
    TearDown() override {
        peer.close();
        other_peer.close();
        LoopCensus::TearDown();
        g_named = nullptr;
    }

    /// A server of class `ServerOf` listens, the peer connects, its session is registered; the peer closes, and the
    /// session's disconnected handler releases the server: qb reads nothing of the server after that handler.
    template <typename ServerOf>
    void
    the_disconnect_handler_releases_a() {
        auto server = std::make_unique<ServerOf>();
        ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        const auto port = server->transport().local_endpoint().port();
        server->start();
        ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
        ASSERT_TRUE(qb::io::test::pump_until([&] { return server->session_count() == 1u; })) << "the session was never registered";
        named.on_disconnect = [&] {
            delete server.release();
        };
        peer.close();
        ASSERT_TRUE(qb::io::test::pump_until([&] { return named.destroyed == 1; }));
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(named.disconnected, 1);
    }
};

} // namespace session_close_after_peer_test

using namespace session_close_after_peer_test;

// The session's own `disconnect()`, everything written; the peer writes again after our EOF, and only then reads.
// Closing the descriptor with the session answers that write with a reset, and on Windows the reset drops our last
// bytes before the peer reads them.
TEST_F(SessionCloseAfterPeer, ASessionThatEndsItsOwnConnectionIsReleasedAtOnceAndItsDescriptorClosesAfterThePeer) {
    state.linger = 60s; // a session that waited for its peer could not be released within the pump below
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_EQ(peer.write("bye\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; })) << "the session was not released at once";
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(server->session_count(), 0u);
    EXPECT_EQ(state.closing_at_destruction, 1u) << "the descriptor closed with the session instead of after its peer";
    EXPECT_TRUE(descriptor_open(state.handle)) << "the descriptor closed with the session: a reset for a peer that writes again";

    pump(300ms); // a reset, had the close sent one, has reached the peer
    EXPECT_EQ(peer.write("again", 5), 5) << "the peer's write after our EOF failed";
    pump(300ms); // and the reset that write would draw from a closed socket
    const Read got = read_all(peer);
    EXPECT_EQ(got.received, LAST) << "our last bytes were lost";
    EXPECT_EQ(got.end, "EOF") << "then a clean EOF, not a reset (error " << got.error << ")";

    peer.close();
    EXPECT_TRUE(qb::io::test::pump_until([&] { return !descriptor_open(state.handle); })) << "the descriptor outlived its peer's close";
    EXPECT_EQ(closing(), 0u);
}

// A session that lingered through close_after_deliver() until its bound has had its wait for the peer: it closes with
// the session, it is not handed to the loop for a second one.
TEST_F(SessionCloseAfterPeer, ASessionThatLingeredToItsBoundIsNotHandedToTheLoop) {
    ASSERT_NO_FATAL_FAILURE(lingering_session_asked([](auto &) {}, false, 300ms)); // seen lingering, asked nothing, run to its end
    ASSERT_EQ(state.destroyed, 1) << "the lingering session was never released";
    SCOPED_TRACE("released " + std::to_string(state.destroyed_ms) + " ms after the command, linger 300 ms");
    EXPECT_GE(state.destroyed_ms, 250.) << "the linger ended before its bound";
    EXPECT_EQ(state.closing_at_destruction, 0u) << "a session that had lingered was handed to the loop: a second wait";
    EXPECT_FALSE(descriptor_open(state.handle)) << "the descriptor outlived the linger";
    const Read got = read_all(peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF");
}

// A lingering session whose watcher its loop kills is told ONE `event::eos` -- the drain's -- and the kill's error, and is
// released; the kill's writability ran the drain's end again, which told a second `eos` for nothing written (that
// second `eos` was told too before a killed watcher ended its object: the session was then never released).
TEST_F(SessionCloseAfterPeer, ALingeringSessionTheLoopKillsIsToldOneEosAndTheKillsError) {
    state.linger = 60s;
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_EQ(peer.write("cad\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return session_lingering(); })) << "the session never lingered";
    ASSERT_EQ(state.eos, 1) << "the drain's own eos was not told: the case proves nothing";
    for (auto &[id, session] : server->sessions())
        session->killed_as_fd_kill_does();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; })) << "the lingering session killed was never released";
    EXPECT_EQ(state.eos, 1) << "a second eos was told for nothing written";
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(state.reason, 0);
#ifdef _WIN32
    EXPECT_EQ(state.error, WSAENOBUFS);
#else
    EXPECT_EQ(state.error, ENOMEM);
#endif
}

// A lingering session asked for a write pass with nothing queued -- `ready_to_write()`, the documented call after a raw
// `out()` build, or a `publish()` with no operand -- writes nothing and is told no second `eos`: it was told one when it
// delivered. It was told one at EVERY pass of its loop, which it woke at every pass, until its linger ended: 84 in
// 100 ms, as 3.3.0 did. Not timed: the passes are counted -- a pass a millisecond.
TEST_F(SessionCloseAfterPeer, ALingeringSessionAskedForAWritePassWithNothingQueuedIsToldNoSecondEos) {
    ASSERT_NO_FATAL_FAILURE(lingering_session_asked_for_a_write_pass(false));
}

TEST_F(SessionCloseAfterPeer, ALingeringSessionPublishedNothingIsToldNoSecondEos) {
    ASSERT_NO_FATAL_FAILURE(lingering_session_asked_for_a_write_pass(true));
}

// The same linger ended by the peer's close: nothing is left to wait for.
// A lingering session whose bound elapses while its loop's thread is away ends there, asked for a write pass with
// nothing queued or not -- `ready_to_write()`, an empty `publish()` --, and tells what the control tells, its bound
// elapsed with no ask: the bound's one event served by a write pass that wrote nothing was lost, and the session never
// ended (3.3.0's never ended asked at all).
TEST_F(SessionCloseAfterPeer, ALingeringSessionWhoseBoundElapsesWhileItsLoopIsAwayEndsAskedOrNot) {
    Told control{};
    for (const int shape : {0, 1, 2}) {
        SCOPED_TRACE(shape == 0 ? "control: not asked" : shape == 1 ? "ready_to_write()" : "an empty publish()");
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(
            [shape](auto &session) {
                if (shape == 1)
                    session.ready_to_write();
                else if (shape == 2)
                    session.publish();
            },
            true));
        EXPECT_EQ(state.destroyed, 1) << "the lingering session outlived its bound";
        if (shape == 0)
            control = told();
        else
            EXPECT_TRUE(told() == control) << "not the control's end: disconnected " << state.disconnected << ", reason " << state.reason
                                           << ", error " << state.error << ", eos " << state.eos;
        next_shape();
    }
    EXPECT_EQ(control, (Told{1, 1, 0, 0, 1})) << "the control's end: its bound, reason 0, no error, the delivery's eos";
}

// An application that asks every lingering session for a write pass between two passes of its loop -- a tick -- has
// the window open whenever the bound falls: the session ends at its bound all the same (unfixed, 5 of 5
// never ended, asked at every pass).
TEST_F(SessionCloseAfterPeer, ALingeringSessionAskedAtEveryPassEndsAtItsBound) {
    for (const int period : {1, 10, 100}) {
        SCOPED_TRACE("asked every " + std::to_string(period) + " pass(es)");
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked([](auto &) {}, false, 100ms, false)); // lingers; asked below
        const auto until  = steady::now() + kHangBound;
        int        passes = 0;
        while (steady::now() < until && state.destroyed == 0) {
            if (passes % period == 0)
                for (auto &[id, session] : server->sessions())
                    session->ready_to_write();
            qb::io::async::run(EVRUN_NOWAIT);
            ++passes;
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(told(), (Told{1, 1, 0, 0, 1})) << "the lingering session outlived its bound, or ended otherwise: disconnected "
                                                 << state.disconnected << ", eos " << state.eos << ", after " << passes << " passes";
        next_shape();
    }
}

// A lingering session asked once for a write pass with nothing queued is dispatched NO more until its peer or its bound:
// readability alone again, its peer silent -- not a write pass at every pass of its loop (without this case, the
// branch without its `set(EV_READ)` passed every case). Then it ends at its peer's close, or at its bound, as it would
// have unasked. The asked write pass is waited for, then the passes that must dispatch nothing are counted, the bound a
// minute away; with a bound of 300 ms, which may fall between any two passes, all that is dispatched to the end is.
TEST_F(SessionCloseAfterPeer, ALingeringSessionAskedOnceIsDispatchedNoMoreUntilItsPeerOrItsBound) {
    const auto ask = [](auto &session) {
        session.ready_to_write();
    };
    {
        SCOPED_TRACE("ended by its peer");
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(ask, false, 60s, false));
        ASSERT_EQ(first_events(), 1u) << "the asked write pass, and nothing with it";
        ASSERT_EQ(state.destroyed, 0) << "the session's end came before its peer's";
        EXPECT_EQ(events_in(100), 0u) << "the lingering session was dispatched with nothing to read and nothing to write";
        peer.close();
        EXPECT_TRUE(pump_while_not([&] { return state.destroyed == 1; })) << "the lingering session outlived its peer's close";
        EXPECT_EQ(told(), (Told{1, 1, 0, 0, 1})) << "disconnected " << state.disconnected << ", eos " << state.eos;
        next_shape();
    }
    {
        SCOPED_TRACE("ended by its bound");
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked(ask, false, 300ms, false));
        std::size_t events = 0;
        int         passes = 0;
        for (; passes < 5000 && state.destroyed == 0; ++passes) {
            events += events_in(1);
            std::this_thread::sleep_for(1ms);
        }
        std::cout << "[ LINGER   ] bound 300 ms, asked once: ended after " << state.destroyed_ms << " ms, " << events << " events in " << passes
                  << " passes\n";
        EXPECT_EQ(state.destroyed, 1) << "the lingering session outlived its bound";
        EXPECT_LE(events, 3u) << "more than the asked write pass, the bound and the session's end";
        EXPECT_GE(state.destroyed_ms, 250.) << "the linger ended before its bound";
        EXPECT_EQ(told(), (Told{1, 1, 0, 0, 1})) << "disconnected " << state.disconnected << ", eos " << state.eos;
        next_shape();
    }
}

TEST_F(SessionCloseAfterPeer, ASessionWhoseLingerThePeerEndedIsNotHandedToTheLoop) {
    state.linger = 60s;
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_EQ(peer.write("cad\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return session_lingering(); })) << "the session never lingered";
    const Read got = read_all(peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF");
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; })) << "the peer's close did not end the linger";
    EXPECT_EQ(state.closing_at_destruction, 0u) << "a session whose linger the peer ended was handed to the loop";
    EXPECT_FALSE(descriptor_open(state.handle));
}

// A session that ends with output still queued: it and its descriptor go at once, as before -- a peer that does not
// read cannot hold anything. Two steps, so that it holds on every system: 8 MiB at a time that the peer does not read
// until the socket stops taking them (Linux keeps a part of the first, Windows took two sends whole), then 8 MiB more
// and the disconnect().
TEST_F(SessionCloseAfterPeer, ASessionWithOutputStillQueuedClosesWithTheSession) {
    ASSERT_NO_FATAL_FAILURE(open());
    std::size_t pending = 0;
    int         fills   = 0;
    for (; fills < 32 && pending == 0; ++fills) {
        const int handled = state.commands;
        ASSERT_EQ(peer.write("fill\n", 5), 5);
        // The session reads the command -- waited for --, then 30 ms for its socket to take what it takes of the
        // 8 MiB: what is queued after them, the socket did not take. The 30 ms stood for both, and a window in which
        // the host ran no loop pass read no command: nothing queued, one send more.
        ASSERT_TRUE(pump_while_not([&] { return state.commands > handled; })) << "send " << fills << " was never read";
        pump(30ms);
        for (auto &[id, session] : server->sessions())
            pending = session->out().size();
    }
    ASSERT_GT(pending, 0u) << "the system took " << fills << " sends of 8 MiB without the peer reading: no output was left queued";
    ASSERT_EQ(peer.write("big\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; })) << "the session was not released";
    SCOPED_TRACE(std::to_string(pending) + " octets were queued after " + std::to_string(fills) + " send(s) of 8 MiB");
    EXPECT_EQ(state.closing_at_destruction, 0u) << "a session with output queued was handed to the loop";
    EXPECT_FALSE(descriptor_open(state.handle));
}

// A session its own size guard ends: the peer is the one flooding, and reading it for the bound would serve the flood
// the guard just refused.
TEST_F(SessionCloseAfterPeer, ASessionItsSizeGuardEndsClosesAtOnce) {
    state.max_message_size = 8;
    ASSERT_NO_FATAL_FAILURE(open());
    const std::string flood = std::string(64, 'x') + "\n";
    ASSERT_EQ(peer.write(flood.data(), flood.size()), static_cast<int>(flood.size()));
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; })) << "the size guard never ended the session";
    EXPECT_EQ(state.reason, static_cast<int>(qb::io::async::event::disconnect_reason::message_too_large));
    EXPECT_EQ(state.closing_at_destruction, 0u) << "a flooder's session was handed to the loop";
    EXPECT_FALSE(descriptor_open(state.handle));
}

/**
 * @test A peer closes and the session's disconnected handler releases its server.
 * @brief The loop holds the active session through the callback. Its server is gone when the handler returns.
 */
TEST_F(SessionCloseAfterPeer, APeerCloseCanReleaseTheServerInTheDisconnectHandler) {
    ASSERT_NO_FATAL_FAILURE(open());
    state.on_disconnect = [&] {
        server.reset();
    };
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; }));
    EXPECT_FALSE(server);
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_FALSE(descriptor_open(state.handle));
}

/**
 * @test An owner can keep a session alive past the server its disconnect handler releases.
 */
TEST_F(SessionCloseAfterPeer, ALocalDisconnectCanReleaseTheServerInTheDisconnectHandler) {
    ASSERT_NO_FATAL_FAILURE(open());
    auto held = server->session(state.id);
    ASSERT_TRUE(held);
    state.on_disconnect = [&] {
        server.reset();
    };
    held->disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server; }));
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(state.destroyed, 0);
    EXPECT_EQ(events_in(200), 0u) << "a session that ended, its server released by its own handler, was dispatched again";
    peer.close(); // the loop closes the descriptor the session handed it: its own event, no dispatch of the session
    held.reset();
    EXPECT_EQ(state.destroyed, 1);
    EXPECT_TRUE(qb::io::test::pump_until([&] { return !descriptor_open(state.handle); }));
}

/**
 * @test A session its peer ended, whose disconnected handler releases its server, has ended whole when somebody holds it.
 * @brief The end of the session is its own -- its watcher stopped, its transport ended --, whatever became of the
 *        server it would have told: held past it, it is never dispatched again, and its descriptor closes with it.
 */
TEST_F(SessionCloseAfterPeer, APeerEndedSessionWhoseHandlerReleasedItsServerIsNotDispatchedAgain) {
    ASSERT_NO_FATAL_FAILURE(open());
    auto held = server->session(state.id);
    ASSERT_TRUE(held);
    state.on_disconnect = [&] {
        server.reset();
    };
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server; }));
    EXPECT_EQ(state.disconnected, 1);
    EXPECT_EQ(state.destroyed, 0);
    EXPECT_EQ(events_in(200), 0u) << "a session its peer ended, its server released by its own handler, was dispatched again";
    held.reset();
    EXPECT_EQ(state.destroyed, 1);
    EXPECT_FALSE(descriptor_open(state.handle));
}

TEST_F(SessionCloseAfterPeer, ARegistrationHookCanReleaseItsServer) {
    server = std::make_unique<Server>();
    ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = server->transport().local_endpoint().port();
    server->start();
    state.on_registered = [&] {
        server.reset();
    };
    ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return !server; }));
    EXPECT_EQ(state.destroyed, 1);
    peer.close();
    EXPECT_TRUE(qb::io::test::pump_until([&] { return !descriptor_open(state.handle); }));
}

// qb finds the registry a session belongs to among the BASES of its server's class, and keeps the registry's lifetime in
// a member no name of the program's reaches. Asked `server.session_registry()` of the class itself, a server that
// kept a count under that name answered in the registry's place: no guard was held, and the server its session's
// handler released was read afterwards.
TEST_F(ServerWithNamesOfItsOwn, AServerWithACountNamedAsTheRegistryMayBeReleasedInTheDisconnectHandler) {
    ASSERT_NO_FATAL_FAILURE(the_disconnect_handler_releases_a<ServerWithACountNamedAsTheRegistry>());
}

// A member function of that name did not compile: qb took the address of what it returned.
TEST_F(ServerWithNamesOfItsOwn, AServerWithAFunctionNamedAsTheRegistryMayBeReleasedInTheDisconnectHandler) {
    ASSERT_NO_FATAL_FAILURE(the_disconnect_handler_releases_a<ServerWithAFunctionNamedAsTheRegistry>());
}

// The lifetime was a base of the registry and of the acceptor: its `frame` and `mark_destroyed`, and the registry's
// `session_registry`, were names of every server's class, and a server whose own base declares one no longer compiled
// where it used it. The hook of this one uses the three.
TEST_F(ServerWithNamesOfItsOwn, AServerWhoseOwnBaseDeclaresTheLifetimesNamesMayBeReleasedInTheDisconnectHandler) {
    ASSERT_NO_FATAL_FAILURE(the_disconnect_handler_releases_a<ServerOnAGameLoop>());
}

// The registry's broadcast gives each operand to a session through the session class's operator<<, as 3.3.0 does: a
// class that declares one of its own is given the broadcast there, and nothing is written for it. The writes qb makes
// for a session itself go to its io base whatever the class declares; this one is the program's to redefine.
TEST_F(ServerWithNamesOfItsOwn, ABroadcastGoesThroughTheSessionClassesOwnInsertionOperator) {
    auto server = std::make_unique<ServerOfSelfWritingSessions>();
    ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = server->transport().local_endpoint().port();
    server->start();
    ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return server->session_count() == 1u; })) << "the session was never registered";
    SelfWritingSession::operands = 0;
    server->stream("hello", '\n');
    EXPECT_EQ(SelfWritingSession::operands, 2) << "the broadcast did not go through the session class's own operator<<";
    EXPECT_TRUE(read_all(peer, 100ms).received.empty()) << "the broadcast was written for a session that redefines it";
    // The control: an operand through the io base is written, and the peer reads it.
    for (auto &[id, session] : server->sessions())
        static_cast<qb::io::async::io<SelfWritingSession> &>(*session) << "hello\n";
    EXPECT_EQ(read_all(peer, 200ms).received, "hello\n");
    EXPECT_EQ(SelfWritingSession::operands, 2);
}

// The three other ways a broadcast is sent: stream_if(), and stream() or stream_if() made under another broadcast --
// here from the predicate that it asks. Each gives its operands to the session class's own operator<<.
TEST_F(ServerWithNamesOfItsOwn, EveryWayABroadcastIsSentGoesThroughTheSessionClassesOwnInsertionOperator) {
    auto server = std::make_unique<ServerOfSelfWritingSessions>();
    ASSERT_EQ(server->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    const auto port = server->transport().local_endpoint().port();
    server->start();
    ASSERT_EQ(peer.connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return server->session_count() == 1u; })) << "the session was never registered";
    const auto each = [](SelfWritingSession const &) {
        return true;
    };
    const auto under_another = [&](auto const &broadcast) {
        server->stream_if(
            [&](SelfWritingSession const &) {
                broadcast();
                return false; // nothing of the outer one: what is counted is the inner one's
            },
            "outer\n");
    };
    const std::pair<char const *, std::function<void()>> ways[] = {
        {"stream_if()", [&] { server->stream_if(each, "hello", '\n'); }},
        {"stream() under a broadcast", [&] { under_another([&] { server->stream("hello", '\n'); }); }},
        {"stream_if() under a broadcast", [&] { under_another([&] { server->stream_if(each, "hello", '\n'); }); }},
    };
    for (auto const &[way, send] : ways) {
        SCOPED_TRACE(way);
        SelfWritingSession::operands = 0;
        send();
        EXPECT_EQ(SelfWritingSession::operands, 2) << "the broadcast did not go through the session class's own operator<<";
        EXPECT_TRUE(read_all(peer, 100ms).received.empty()) << "the broadcast was written for a session that redefines it";
    }
}

// A server on two registries: the session's own class says which of them it belongs to, and that one's lifetime is
// the guard -- for a session of either. The other registry's session dies with the server.
TEST_F(ServerWithNamesOfItsOwn, AServerOnTwoRegistriesMayBeReleasedInTheDisconnectHandlerOfASessionOfEither) {
    for (const bool the_admin_leaves : {false, true}) {
        named       = NamedState{};
        auto server = std::make_unique<ServerOnTwoRegistries>();
        {
            qb::io::tcp::listener listener;
            ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
            const auto accepted_from = [&](qb::io::tcp::socket &from) {
                qb::io::tcp::socket accepted;
                EXPECT_EQ(from.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
                EXPECT_EQ(listener.accept(accepted), qb::io::SocketStatus::Done);
                return accepted;
            };
            ASSERT_NE(static_cast<ServerOnTwoRegistries::players &>(*server).registerSession(accepted_from(peer)), nullptr);
            ASSERT_NE(static_cast<ServerOnTwoRegistries::admins &>(*server).registerSession(accepted_from(other_peer)), nullptr);
        }
        named.on_disconnect = [&] {
            delete server.release();
        };
        (the_admin_leaves ? other_peer : peer).close();
        ASSERT_TRUE(qb::io::test::pump_until([&] { return named.destroyed == 2; })) << "the admin leaves: " << the_admin_leaves;
        EXPECT_EQ(server, nullptr);
        EXPECT_EQ(named.disconnected, 1) << "the session that died with its server was told it disconnected";
        peer.close();
        other_peer.close();
        qb::io::async::run(EVRUN_NOWAIT);
    }
}

// The same guard for a session class a program builds on `input<>` alone, or on `output<>` alone, and registers in a
// registry of qb's: each base has its own dispose(), which told the registry of the session's end after a handler that
// had released it. The case holds the session, as a dispatch of qb's client does: those bases keep no owner of their
// own across a handler.
TEST_F(HeldBaseSession, AnInputSessionsDisconnectHandlerMayReleaseItsRegistry) {
    using registry_t             = RegistryOf<InputSessionOn>;
    auto                registry = std::make_unique<registry_t>();
    qb::io::tcp::socket accepted;
    qb::io::tcp::socket peer;
    ASSERT_NO_FATAL_FAILURE(accept_pair(accepted, peer));
    const auto id      = qb::generate_random_uuid();
    const auto session = std::make_shared<registry_t::session_t>(*registry, std::move(accepted), id);
    ASSERT_TRUE(registry->sessions().emplace(id, session).second);
    ASSERT_NE(session->switch_protocol<NoMessageOf<registry_t::session_t>>(*session), nullptr);
    session->start();
    session->on_disconnect = [&] {
        delete registry.release();
    };
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return session->disconnected_events == 1u; })) << "the session never read its peer's EOF";
    EXPECT_EQ(registry, nullptr);
    EXPECT_EQ(events_in(200), 0u) << "a disposed input session was dispatched again";
}

TEST_F(HeldBaseSession, AnOutputSessionsDisconnectHandlerMayReleaseItsRegistry) {
    using registry_t             = RegistryOf<OutputSessionOn>;
    auto                registry = std::make_unique<registry_t>();
    qb::io::tcp::socket accepted;
    qb::io::tcp::socket peer;
    ASSERT_NO_FATAL_FAILURE(accept_pair(accepted, peer));
    const auto id      = qb::generate_random_uuid();
    const auto session = std::make_shared<registry_t::session_t>(*registry, std::move(accepted), id);
    ASSERT_TRUE(registry->sessions().emplace(id, session).second);
    session->start(); // armed for writing
    session->on_disconnect = [&] {
        delete registry.release();
    };
    session->disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return session->disconnected_events == 1u; })) << "the session never ended";
    EXPECT_EQ(registry, nullptr);
    EXPECT_EQ(events_in(200), 0u) << "a disposed output session was dispatched again";
}

// A `disconnected()` of the program's that throws, told the end of a session built on `input<>` alone, or on `output<>`
// alone: the session leaves its registry as one on qb's client does (Huly QB-1352).
TEST_F(HeldBaseSession, AnInputSessionLeavesARegistryWhoseDisconnectedThrows) {
    using registry_t = ThrowingRegistryOf<InputSessionOn>;
    registry_t          registry;
    qb::io::tcp::socket accepted;
    qb::io::tcp::socket peer;
    ASSERT_NO_FATAL_FAILURE(accept_pair(accepted, peer));
    const auto id      = qb::generate_random_uuid();
    const auto session = std::make_shared<registry_t::session_t>(registry, std::move(accepted), id);
    ASSERT_TRUE(registry.sessions().emplace(id, session).second);
    ASSERT_NE(session->switch_protocol<NoMessageOf<registry_t::session_t>>(*session), nullptr);
    session->start();
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return registry.told == 1; })) << "the session never read its peer's EOF";
    EXPECT_EQ(registry.session_count(), 0u) << "the session that ended is still registered";
    EXPECT_EQ(events_in(200), 0u) << "a disposed input session was dispatched again";
}

TEST_F(HeldBaseSession, AnOutputSessionLeavesARegistryWhoseDisconnectedThrows) {
    using registry_t = ThrowingRegistryOf<OutputSessionOn>;
    registry_t          registry;
    qb::io::tcp::socket accepted;
    qb::io::tcp::socket peer;
    ASSERT_NO_FATAL_FAILURE(accept_pair(accepted, peer));
    const auto id      = qb::generate_random_uuid();
    const auto session = std::make_shared<registry_t::session_t>(registry, std::move(accepted), id);
    ASSERT_TRUE(registry.sessions().emplace(id, session).second);
    session->start(); // armed for writing
    session->disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return registry.told == 1; })) << "the session never ended";
    EXPECT_EQ(registry.session_count(), 0u) << "the session that ended is still registered";
    EXPECT_EQ(events_in(200), 0u) << "a disposed output session was dispatched again";
}

// Somebody holds the session past its own-ended dispose. Its watcher was armed when it ended; a disposed session whose
// watcher is still started is dispatched on every pass the descriptor is ready -- and, its descriptor given to the
// loop, it would watch a number the loop closes and the system hands out again.
TEST_F(SessionCloseAfterPeer, ASessionStillHeldAfterItsDisposeIsNotDispatched) {
    ASSERT_NO_FATAL_FAILURE(open());
    auto held = server->session(state.id);
    ASSERT_TRUE(held);
    ASSERT_EQ(peer.write("bye\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.disconnected == 1; })) << "the session never ended";
    pump(20ms);
    EXPECT_EQ(server->session_count(), 0u);
    EXPECT_EQ(state.destroyed, 0) << "the case holds the session: it must still be alive";
    const std::size_t events = events_in(200);
    EXPECT_EQ(events, 0u) << "a disposed session that is still held was dispatched " << events << " time(s) in 200 idle loop passes";
    EXPECT_FALSE(held->transport().is_open()) << "the held session still owns the descriptor it gave to the loop";

    const Read got = read_all(peer);
    EXPECT_EQ(got.received, LAST);
    EXPECT_EQ(got.end, "EOF");
    peer.close();
    EXPECT_TRUE(qb::io::test::pump_until([&] { return !descriptor_open(state.handle); }))
        << "the descriptor waits for the session that is still held";
    held.reset();
    EXPECT_EQ(state.destroyed, 1);
}

// The same after a PEER-ended dispose: the peer's EOF stays readable, and a watcher left started dispatches the dead
// session on every pass until it is let go.
TEST_F(SessionCloseAfterPeer, ASessionStillHeldAfterAPeerEndedDisposeIsNotDispatched) {
    ASSERT_NO_FATAL_FAILURE(open());
    auto held = server->session(state.id);
    ASSERT_TRUE(held);
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.disconnected == 1; })) << "the session never read its peer's EOF";
    pump(20ms);
    EXPECT_EQ(server->session_count(), 0u);
    const std::size_t events = events_in(200);
    EXPECT_EQ(events, 0u) << "a disposed session that is still held was dispatched " << events << " time(s) in 200 idle loop passes";
    held.reset();
    EXPECT_EQ(state.destroyed, 1);
    EXPECT_FALSE(descriptor_open(state.handle));
}

// Set_linger(zero): the documented "close at once", for a session too -- no node, the descriptor closed with the
// session.
TEST_F(SessionCloseAfterPeer, ASessionWithALingerOfZeroClosesWithTheSession) {
    state.linger = qb::duration::zero();
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_EQ(peer.write("bye\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; })) << "the session was not released";
    EXPECT_EQ(state.closing_at_destruction, 0u) << "a zero linger went through the loop";
    EXPECT_FALSE(descriptor_open(state.handle));
}

// close_after_deliver() lingers in TIME alone (Huly QB-1089): it is the close that lets a peer that is still sending
// -- an upload answered early -- read the reply. The session answers and lingers while its peer has not stopped
// writing; the peer then writes 64 MiB, the loop run between its writes so that the linger reads and drops them, and
// only then reads. A byte budget on that linger would end it after its budget, and the session's close with the
// peer's bytes unread would reset the peer: on Linux its next write fails, on Windows the reply it has not read is
// lost. The bound is 20 s, so that only the peer's close can end the linger here, on any host.
TEST_F(SessionCloseAfterPeer, CloseAfterDeliverLetsAPeerThatIsStillSendingReadTheReply) {
    constexpr std::size_t upload = std::size_t{64} << 20;
    state.linger                 = 20s;
    ASSERT_NO_FATAL_FAILURE(open());
    ASSERT_EQ(peer.write("answer\n", 7), 7);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return session_lingering(); })) << "the session never lingered";

    peer.set_nonblocking(true);
    const std::vector<char> chunk(64 * 1024, 'u');
    std::size_t             accepted    = 0;
    int                     write_error = 0;
    const auto              deadline    = steady::now() + 60s;
    while (accepted < upload && steady::now() < deadline) {
        const std::size_t left = upload - accepted;
        const int         n    = peer.write(chunk.data(), left < chunk.size() ? left : chunk.size());
        if (n > 0) {
            accepted += static_cast<std::size_t>(n);
        } else {
            const int error = qb::io::socket::get_last_errno();
            if (n < 0 && !qb::io::socket::not_send_error(error)) {
                write_error = error;
                break;
            }
        }
        qb::io::async::run(EVRUN_NOWAIT); // the linger reads and drops what the peer sent
    }
    EXPECT_EQ(accepted, upload) << "the peer could not finish its upload (error " << write_error << ")";
    EXPECT_EQ(write_error, 0) << "a write of the peer failed: the session reset it";

    const Read got = read_all(peer);
    EXPECT_EQ(got.received, reply()) << "the peer did not read the whole reply";
    EXPECT_EQ(got.end, "EOF") << "the reply did not end with a clean EOF (error " << got.error << ")";
    EXPECT_EQ(state.disconnected, 0) << "the session ended while its peer was still open, before its bound";
    EXPECT_EQ(server->session_count(), 1u) << "the session was released while its peer was still open, before its bound";

    peer.close();
    EXPECT_TRUE(qb::io::test::pump_until([&] { return state.destroyed == 1; }, 10000ms))
        << "the peer's close did not end the linger: the session waits for its bound (20 s)";
}

// The same stop in input<>::dispose(): a session on input<> alone, held after its peer's EOF ended it, stays
// readable at that EOF -- a watcher left started dispatches it on every pass.
TEST_F(HeldBaseSession, AHeldInputSessionIsNotDispatchedAfterItsDispose) {
    Registry            registry;
    qb::io::tcp::socket accepted;
    qb::io::tcp::socket peer;
    ASSERT_NO_FATAL_FAILURE(accept_pair(accepted, peer));
    InputSession session(registry, std::move(accepted));
    ASSERT_NE(session.switch_protocol<NoMessage>(session), nullptr);
    session.start();
    peer.close();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return registry.released == 1u; })) << "the session never read its peer's EOF";
    EXPECT_EQ(session.disconnected_events, 1u);
    const std::size_t events = events_in(200);
    EXPECT_EQ(events, 0u) << "a disposed input session was dispatched " << events << " time(s) in 200 idle loop passes";
    EXPECT_EQ(registry.released, 1u);
}

// The same stop in output<>::dispose(): a session on output<> alone, held after its own disconnect() ended it with
// its watcher armed for writing, on a socket that stays writable.
TEST_F(HeldBaseSession, AHeldOutputSessionIsNotDispatchedAfterItsDispose) {
    Registry            registry;
    qb::io::tcp::socket accepted;
    qb::io::tcp::socket peer;
    ASSERT_NO_FATAL_FAILURE(accept_pair(accepted, peer));
    OutputSession session(registry, std::move(accepted));
    session.start(); // armed for writing
    session.disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return registry.released == 1u; })) << "the session never ended";
    EXPECT_EQ(session.disconnected_events, 1u);
    const std::size_t events = events_in(200);
    EXPECT_EQ(events, 0u) << "a disposed output session was dispatched " << events << " time(s) in 200 idle loop passes";
    EXPECT_EQ(registry.released, 1u);
}

// Huly QB-1284, on plain TCP: a lingering session asked for a write pass at every
// pass of its loop reads its peer as one not asked does -- its peer's close ends it as it ends the control, with a
// bound of a minute still to come, and a peer still sending is read. What the two take is compared in passes of the
// loop, which a host that stops this thread adds nothing to.
TEST_F(SessionCloseAfterPeer, ALingeringSessionAskedAtEveryPassEndsAtItsPeersCloseAsTheUnaskedOneDoes) {
    int took[2] = {-1, -1};
    for (const bool asked : {false, true}) {
        SCOPED_TRACE(asked ? "asked at every pass" : "control: not asked");
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked([](auto &) {}, false, 60s, false));
        ASSERT_EQ(peer.disconnect(), 0);                // its FIN
        const auto until  = steady::now() + kHangBound; // half its bound: only the peer's close ends it before
        int        passes = 0;
        while (steady::now() < until && state.destroyed == 0) {
            if (asked)
                for (auto &[id, session] : server->sessions())
                    session->ready_to_write();
            qb::io::async::run(EVRUN_NOWAIT);
            ++passes;
            std::this_thread::sleep_for(1ms);
        }
        took[asked] = passes;
        std::cout << "[ LINGER   ] bound 60 s, the peer's FIN, " << (asked ? "asked at every pass" : "not asked") << ": "
                  << (state.destroyed == 1 ? "ended" : "NOT ended") << " after " << passes << " passes\n";
        EXPECT_EQ(state.destroyed, 1) << "the session was deaf to its peer's close";
        next_shape();
    }
    EXPECT_LE(took[1], std::max(10 * took[0], 100)) << "asked, it ended long after the control (" << took[0] << " passes)";
}

TEST_F(SessionCloseAfterPeer, ALingeringSessionAskedAtEveryPassReadsAPeerStillSending) {
    // More than the two sockets' buffers hold: a session that does not read its peer never takes it.
    constexpr std::size_t enough = std::size_t{64} << 20;
    for (const bool asked : {false, true}) {
        SCOPED_TRACE(asked ? "asked at every pass" : "control: not asked");
        ASSERT_NO_FATAL_FAILURE(lingering_session_asked([](auto &) {}, false, 60s, false));
        ASSERT_EQ(peer.set_nonblocking(true), 0);
        const std::string chunk(std::size_t{16} << 10, 'u');
        const auto        until = steady::now() + kHangBound;
        std::size_t       sent  = 0;
        while (sent < enough && steady::now() < until && state.destroyed == 0) {
            if (asked)
                for (auto &[id, session] : server->sessions())
                    session->ready_to_write();
            qb::io::async::run(EVRUN_NOWAIT);
            for (int i = 0; i < 8; ++i) {
                const auto n = peer.write(chunk.data(), chunk.size());
                if (n <= 0)
                    break;
                sent += static_cast<std::size_t>(n);
            }
        }
        std::cout << "[ LINGER   ] bound 60 s, the peer still sending, " << (asked ? "asked at every pass" : "not asked") << ": the peer sent "
                  << sent << " octets\n";
        EXPECT_EQ(state.destroyed, 0) << "the session ended before its bound with its peer still sending";
        EXPECT_GE(sent, enough) << "the session does not read its peer: the peer's sends stopped";
        next_shape();
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// A session ends with its server (Huly QB-1284). Once a registry has ended, no function of qb run for a session its
// table held reads anything of the server, whatever ended it and whoever still holds the session: the registry told
// each session somebody else owned -- the dispatch it was under, the program, a destructor run at that very end --
// that its server ended. Such a session is over: its watcher serves nothing, its inactivity timer is stopped, its
// transport is closed, no handler of it is called again -- on(event::disconnected&&) no more than for the sessions
// that died with the server --, and what the program still asks of it is answered from the session alone.
// Each server of these cases gives its block to qb::test::bury(): a read of it after its end is a sanitizer's report,
// or a pattern no table survives; a write is what buried_intact() answers.
// ---------------------------------------------------------------------------------------------------------------------
namespace session_close_after_peer_test {

struct EndBook {
    std::function<void()> act;  ///< what the door's handler runs, once
    std::string           door; ///< the handler that runs it: "message", "disconnected", "destructor", "timer", "end"
                                ///< -- or, as a session is made, "constructor" and "protocol"
    void *under    = nullptr;   ///< the session whose handler of a message is running
    int   messages = 0, disconnected = 0, eof = 0, pending_read = 0, eos = 0, timeouts = 0, destroyed = 0, told = 0;
    int   made = 0, registered = 0;

    void
    at(std::string_view here) {
        if (door == here)
            if (auto run = std::exchange(act, {}))
                run();
    }
};
EndBook *g_end = nullptr;

/// A session of `ServerT` whose every handler counts itself, and runs the case's act when it is the door.
template <typename ServerT>
class EndingSession : public qb::io::async::tcp::client<EndingSession<ServerT>, qb::io::transport::tcp, ServerT> {
    using client_t = qb::io::async::tcp::client<EndingSession<ServerT>, qb::io::transport::tcp, ServerT>;

public:
    using Protocol = qb::protocol::text::command<EndingSession>;
    explicit EndingSession(ServerT &server)
        : client_t(server) {}
    ~EndingSession() {
        ++g_end->destroyed;
        g_end->at("destructor");
    }
    void
    on(typename Protocol::message &&) {
        ++g_end->messages;
        g_end->under = this;
        g_end->at("message");
    }
    void
    on(qb::io::async::event::eof &&) {
        ++g_end->eof;
    }
    void
    on(qb::io::async::event::pending_read &&) {
        ++g_end->pending_read;
    }
    void
    on(qb::io::async::event::eos &&) {
        ++g_end->eos;
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++g_end->disconnected;
        g_end->at("disconnected");
    }
    /// What a session class that reuses its object calls before its next connection.
    void
    reset() noexcept {
        this->reset_io_state();
    }
};

class EndingServer
    : public qb::io::async::tcp::server<EndingServer, EndingSession<EndingServer>, qb::io::transport::accept>
    , public qb::test::buried {
public:
    void
    on(qb::io::async::event::disconnected &&) { // its listening socket ended
        ++g_end->told;
        g_end->at("end");
    }
};

/// A session with an inactivity timer.
class TimedEndingServer;
class TimedEndingSession
    : public qb::io::use<TimedEndingSession>::tcp::client<TimedEndingServer>
    , public qb::io::use<TimedEndingSession>::timeout {
public:
    using Protocol = qb::protocol::text::command<TimedEndingSession>;
    explicit TimedEndingSession(TimedEndingServer &server)
        : client(server) {
        setTimeout(60s); // the case shortens it once its sessions are there
    }
    ~TimedEndingSession() {
        ++g_end->destroyed;
    }
    void
    on(Protocol::message &&) {
        ++g_end->messages;
        updateTimeout();
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++g_end->disconnected;
    }
    void
    on(qb::io::async::event::timer const &) {
        ++g_end->timeouts;
        disconnect();
    }
};
class TimedEndingServer
    : public qb::io::use<TimedEndingServer>::tcp::server<TimedEndingSession>
    , public qb::test::buried {};

/// A session that does in its constructor what one may do there -- an inactivity timer, a greeting queued before it has
/// a socket --, then runs the case's act, or its protocol's constructor does before it. The destructor of the second
/// one made ends its connection itself.
template <typename Session>
class BeginningProtocol : public qb::protocol::text::command<Session> {
public:
    explicit BeginningProtocol(Session &session)
        : qb::protocol::text::command<Session>(session) {
        g_end->at("protocol");
    }
};
template <typename ServerT>
class BeginningSession
    : public qb::io::async::tcp::client<BeginningSession<ServerT>, qb::io::transport::tcp, ServerT>
    , public qb::io::async::with_timeout<BeginningSession<ServerT>> {
    using client_t = qb::io::async::tcp::client<BeginningSession<ServerT>, qb::io::transport::tcp, ServerT>;
    const bool _ends_itself;

public:
    using Protocol = BeginningProtocol<BeginningSession>;
    explicit BeginningSession(ServerT &server)
        : client_t(server)
        , _ends_itself(++g_end->made == 2) {
        this->setTimeout(1ms);
        this->publish("hello\n", 6);
        g_end->at("constructor");
    }
    ~BeginningSession() {
        ++g_end->destroyed;
        if (_ends_itself)
            this->dispose();
    }
    void
    on(typename Protocol::message &&) {}
    void
    on(qb::io::async::event::disconnected &&) {
        ++g_end->disconnected;
    }
    void
    on(qb::io::async::event::timer const &) {
        ++g_end->timeouts;
    }
};
class BeginningServer
    : public qb::io::async::tcp::server<BeginningServer, BeginningSession<BeginningServer>, qb::io::transport::accept>
    , public qb::test::buried {};
/// The same with the registration hook.
class HookedBeginningServer
    : public qb::io::async::tcp::server<HookedBeginningServer, BeginningSession<HookedBeginningServer>, qb::io::transport::accept>
    , public qb::test::buried {
public:
    void
    on(BeginningSession<HookedBeginningServer> &) {
        ++g_end->registered;
    }
};

/// A server on two registries whose session classes are both built on ONE class named to qb's client template: the
/// class of a session does not say which registry holds it, and no lookup among the server's bases can.
class ServerOfTwoLeaves;
using LeafBase = EndingSession<ServerOfTwoLeaves>;
class PlayerLeaf : public LeafBase {
public:
    using LeafBase::LeafBase;
};
class AdminLeaf : public LeafBase {
public:
    using LeafBase::LeafBase;
};
class ServerOfTwoLeaves
    : public qb::io::async::io_handler<ServerOfTwoLeaves, PlayerLeaf>
    , public qb::io::async::io_handler<ServerOfTwoLeaves, AdminLeaf>
    , public qb::test::buried {
public:
    using players = qb::io::async::io_handler<ServerOfTwoLeaves, PlayerLeaf>;
    using admins  = qb::io::async::io_handler<ServerOfTwoLeaves, AdminLeaf>;
    [[nodiscard]] std::shared_ptr<void>
    session(qb::uuid const &id) {
        if (auto found = players::session(id))
            return found;
        return admins::session(id);
    }
    void
    disconnected(qb::uuid const &id) {
        ++g_end->told;
        players::disconnected(id);
        admins::disconnected(id);
    }
};

/// A bare registry, which a program may copy: the copy holds the sessions of its source.
class CopiedRegistry;
using CopiedSession = EndingSession<CopiedRegistry>;
class CopiedRegistry
    : public qb::io::async::io_handler<CopiedRegistry, CopiedSession>
    , public qb::test::buried {};

class ASessionEndsWithItsServer : public LoopCensus {
protected:
    EndBook                          book;
    std::vector<qb::io::tcp::socket> peers;

    void
    SetUp() override {
        LoopCensus::SetUp();
        g_end = &book;
    }
    void
    TearDown() override {
        for (auto &peer : peers)
            peer.close();
        qb::io::async::run(EVRUN_NOWAIT);
        EXPECT_TRUE(qb::test::buried_intact()) << "a server that had ended was written";
        LoopCensus::TearDown();
        g_end = nullptr;
    }

    /// A server of qb's that listens, `count` peers connected and their sessions registered.
    template <typename ServerT>
    ServerT *
    serving(std::size_t count) {
        auto *server = new ServerT;
        EXPECT_EQ(server->transport().listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        const auto port = server->transport().local_endpoint().port();
        server->start();
        for (std::size_t n = 0; n < count; ++n)
            EXPECT_EQ(peers.emplace_back().connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
        EXPECT_TRUE(qb::io::test::pump_until([&] { return server->session_count() == count; })) << "the sessions were never registered";
        return server;
    }

    /// A connected pair: the accepted side for a registry to take, its peer kept by the case.
    qb::io::tcp::socket
    accepted() {
        qb::io::tcp::listener listener;
        qb::io::tcp::socket   taken;
        EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
        EXPECT_EQ(peers.emplace_back().connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
        EXPECT_EQ(listener.accept(taken), qb::io::SocketStatus::Done);
        return taken;
    }

    /// A server that holds one session makes a second -- of a connection it accepts, or of a socket the program hands
    /// it --, and the constructor of that one, or its protocol's, ends the server.
    template <typename ServerT>
    void
    the_second_session_ends_the_server_as_it_is_made(std::string door, bool handed_over, bool throws) {
        book              = EndBook{};
        ServerT   *server = serving<ServerT>(1);
        const auto port   = server->transport().local_endpoint().port();
        const int  held   = book.registered;
        book.door         = std::move(door);
        book.act          = [&] {
            delete std::exchange(server, nullptr);
            if (throws)
                throw std::runtime_error("the constructor throws after it ended its server");
        };
        book.timeouts = 0;
        if (handed_over) {
            auto  socket = accepted();
            void *made   = &socket;
            bool  thrown = false;
            try {
                made = server->registerSession(std::move(socket));
            } catch (std::runtime_error const &) {
                thrown = true;
            }
            EXPECT_EQ(thrown, throws);
            if (!throws) {
                EXPECT_EQ(made, nullptr) << "a session reported registered in a server that had ended";
            }
            EXPECT_TRUE(socket.is_open()) << "the caller's socket was touched after the server's end";
        } else {
            EXPECT_EQ(peers.emplace_back().connect_v4("127.0.0.1", port), qb::io::SocketStatus::Done);
        }
        ASSERT_TRUE(qb::io::test::pump_until([&] { return !server; })) << "the second session was never made";
        EXPECT_EQ(book.destroyed, throws ? 1 : 2) << "a constructor that throws makes no session to destroy";
        EXPECT_EQ(book.registered, held) << "the hook was given a session of a server that had ended";
        EXPECT_EQ(book.disconnected, 0);
        const int timeouts = book.timeouts;
        for (int pass = 0; pass < 10; ++pass) {
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(book.timeouts, timeouts) << "the timer of a session that was gone was served";
        for (auto &peer : peers)
            EXPECT_TRUE(reads_its_end(peer)) << "a peer of a server that ended did not read its end";
    }

    /// Whether `peer` reads the end of its connection: an end of stream, or a reset.
    static bool
    reads_its_end(qb::io::tcp::socket &peer) {
        peer.set_nonblocking(true);
        char byte = 0;
        return qb::io::test::pump_until([&] {
            const int got = peer.read(&byte, 1);
            return got == 0 || (got < 0 && !qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()));
        });
    }
};

/// A socket of the program's whose close() then runs what the case gives it: code of the program's that the end of a
/// session runs -- inside its server's end, when the session ends with it --, last, as a close that lets its own
/// session go must be: nothing of the socket is read after.
struct HookedSocket : public qb::io::tcp::socket {
    std::function<void()> on_close;

    HookedSocket() = default;
    explicit HookedSocket(qb::io::tcp::socket &&taken)
        : qb::io::tcp::socket(std::move(taken)) {}
    void
    close(int how = QB_SD_BOTH) {
        qb::io::tcp::socket::close(how);
        if (auto run = std::exchange(on_close, {}))
            run();
    }
};
class HookedTransport : public qb::io::stream<HookedSocket> {
public:
    static constexpr bool
    is_secure() noexcept {
        return false;
    }
};
class HookedRegistry;
class HookedSession : public qb::io::async::tcp::client<HookedSession, HookedTransport, HookedRegistry> {
    /// Its registry, reached through its base: a destructor that runs in the registry's end finds the class of the
    /// program's destroyed already.
    qb::io::async::io_handler<HookedRegistry, HookedSession> &_registry;

public:
    using Protocol             = qb::protocol::text::command<HookedSession>;
    bool broadcasts_as_it_dies = false; ///< its destructor broadcasts, and counts the sessions its registry holds
    explicit HookedSession(HookedRegistry &registry);
    ~HookedSession();
    void
    on(Protocol::message &&) {
        ++g_end->messages;
        g_end->at("message");
    }
    void
    on(qb::io::async::event::disconnected &&) {
        ++g_end->disconnected;
    }
};
class HookedRegistry
    : public qb::io::async::io_handler<HookedRegistry, HookedSession>
    , public qb::test::buried {};
inline std::size_t g_found_by_the_late = 0;
inline HookedSession::HookedSession(HookedRegistry &registry)
    : client(registry)
    , _registry(registry) {}
inline HookedSession::~HookedSession() {
    ++g_end->destroyed;
    g_end->at("destructor");
    if (broadcasts_as_it_dies) {
        g_found_by_the_late += _registry.session_count();
        _registry.stream('L');
    }
}

/// A server whose sessions' destructors read what their registry holds: a destructor run at its end finds no session.
class CountingServer;
inline std::size_t g_found_at_end = 0;
class CountingSession : public qb::io::use<CountingSession>::tcp::client<CountingServer> {
    qb::io::async::io_handler<CountingServer, CountingSession> &_registry;

public:
    using Protocol = qb::protocol::text::command<CountingSession>;
    explicit CountingSession(CountingServer &server);
    ~CountingSession() {
        ++g_end->destroyed;
        g_found_at_end += _registry.session_count();
    }
    void
    on(Protocol::message &&) {}
};
class CountingServer
    : public qb::io::use<CountingServer>::tcp::server<CountingSession>
    , public qb::test::buried {};
inline CountingSession::CountingSession(CountingServer &server)
    : client(server)
    , _registry(server) {}

} // namespace session_close_after_peer_test

// The program holds a session, the server ends from outside every handler: the session ends with it -- its connection
// closed at once, not when the program lets go --, and everything the program then asks of it is answered from the
// session alone. Red before: the next dispatch asked the freed registry for the session's owner (tcp/client.h).
TEST_F(ASessionEndsWithItsServer, ASessionTheProgramHoldsEndsWithItsServerAndReadsNothingOfItAfter) {
    auto *server = serving<EndingServer>(2);
    ASSERT_EQ(server->session_count(), 2u);
    auto held = server->sessions().begin()->second;
    delete server;
    EXPECT_EQ(book.destroyed, 1) << "the session nobody held died with its server";
    EXPECT_FALSE(held->is_connected());
    EXPECT_FALSE(held->transport().is_open()) << "the session's connection outlived its server";
    for (auto &peer : peers)
        EXPECT_TRUE(reads_its_end(peer)) << "a peer of a server that ended did not read its end";

    // What the program asks of it: each call returns, none reads the server, no handler follows.
    held->disconnect();
    *held << "late" << EndingSession<EndingServer>::Protocol::end;
    held->publish("late", 4);
    EXPECT_EQ(held->out().size(), 0u) << "a session that is over took output";
    held->close_after_deliver();
    held->pause_reading();
    held->resume_reading();
    held->ready_to_read();
    held->ready_to_write();
    held->start();
    for (int pass = 0; pass < 50; ++pass)
        qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_FALSE(held->is_connected());
    EXPECT_EQ(book.disconnected, 0) << "a session that ended with its server was told it disconnected";
    EXPECT_EQ(book.messages + book.eof + book.pending_read + book.eos, 0);

    // Given another transport and started again, it is not served: its server is gone for good.
    held->reset();
    EXPECT_FALSE(held->is_connected()) << "a reset brought back a session whose server had ended";
    held->transport() = accepted();
    held->start();
    EXPECT_FALSE(held->is_connected()) << "a start brought back a session whose server had ended";
    ASSERT_EQ(peers.back().write("again\n", 6), 6);
    for (int pass = 0; pass < 50; ++pass) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(book.messages, 0) << "a session whose server had ended was dispatched";
    held->disconnect();
    for (int pass = 0; pass < 20; ++pass)
        qb::io::async::run(EVRUN_NOWAIT);
    EXPECT_EQ(book.disconnected, 0);
    held.reset();
    EXPECT_EQ(book.destroyed, 2);
}

// The constructor of a session is given its server, and so, through the session, is its protocol's: either may end it.
// The registration put the session in the freed table next (3.3.0 too), at each of its doors -- a connection the server
// accepts, a socket the program hands it, a server with the registration hook or without. The session ends with that
// server: it is registered nowhere, its hook is not called, and its destructor, which ends its connection itself, asks
// nothing of the server.
TEST_F(ASessionEndsWithItsServer, ASessionsConstructorMayEndTheServerItIsGiven) {
    for (const char *door : {"constructor", "protocol"})
        for (const bool handed_over : {false, true})
            for (const bool throws : {false, true}) {
                SCOPED_TRACE(std::string(door) + (handed_over ? ", handed over" : ", accepted") + (throws ? ", and throws" : ""));
                ASSERT_NO_FATAL_FAILURE(the_second_session_ends_the_server_as_it_is_made<BeginningServer>(door, handed_over, throws));
                ASSERT_NO_FATAL_FAILURE(the_second_session_ends_the_server_as_it_is_made<HookedBeginningServer>(door, handed_over, throws));
            }
}

// The handler of a message ends the server: it is the last handler of its session, whatever follows the message in
// the same read and whatever the handler did after -- a second line, its own disconnect(), output left in the raw
// queue, a protocol it invalidated, a message past the size guard. Red before: dispose() built its frame in the freed
// registry (four of five), and the second line's handler ran after the server's end (the first).
TEST_F(ASessionEndsWithItsServer, AMessageHandlerThatEndsItsServerIsTheLastHandlerOfItsSession) {
    for (const std::string_view then : {"two lines", "disconnects", "queues output", "invalidates its protocol", "an oversize message"}) {
        book         = EndBook{};
        auto *server = serving<EndingServer>(2);
        for (auto &[id, session] : server->sessions())
            session->set_max_message_size(64);
        book.door = "message";
        book.act  = [&] {
            auto *const session = static_cast<EndingSession<EndingServer> *>(book.under); // the dispatch it is under owns it
            delete server;
            if (then == "disconnects")
                session->disconnect();
            else if (then == "queues output")
                session->out() << "bye\n";
            else if (then == "invalidates its protocol")
                session->protocol()->not_ok();
        };
        const std::string wire = then == "an oversize message" ? "one\n" + std::string(200, 'x') + "\n" : std::string("one\ntwo\n");
        for (auto &peer : peers) // whichever peer the session is of: both write, one session is left
            ASSERT_EQ(peer.write(wire.data(), wire.size()), static_cast<int>(wire.size()));
        ASSERT_TRUE(qb::io::test::pump_until([&] { return book.destroyed == 2; })) << then;
        pump(20ms);
        EXPECT_EQ(book.messages, 1) << then << ": a handler ran after its server's end";
        EXPECT_EQ(book.disconnected + book.eof + book.pending_read + book.eos, 0) << then;
        for (auto &peer : peers)
            peer.close();
        peers.clear();
        qb::io::async::run(EVRUN_NOWAIT);
    }
}

// The inactivity timer of a session the program holds stops with its server: its handler would run for a session that
// is over, and its disconnect() asked the freed registry for the session's owner.
TEST_F(ASessionEndsWithItsServer, TheInactivityTimerOfASessionTheProgramHoldsStopsWithItsServer) {
    auto *server = serving<TimedEndingServer>(2);
    ASSERT_EQ(server->session_count(), 2u);
    auto held = server->sessions().begin()->second;
    held->setTimeout(60ms); // here, and not as it is made: a host that stops this thread would let it end the session first
    delete server;
    EXPECT_EQ(held->getTimeout(), qb::duration::zero());
    pump(150ms); // more than twice its timeout
    EXPECT_EQ(book.timeouts, 0) << "the timer of a session whose server had ended ran its handler";
    EXPECT_EQ(book.disconnected, 0);
    held.reset();
    EXPECT_EQ(book.destroyed, 2);
}

// A server on two registries whose session classes are built on one class: the class of a session says nothing of the
// registry that holds it. Each registry tells its own sessions, so the handler of a session of either may release the
// server. Red before: no frame was found, and the registry's erase read the freed table.
TEST_F(ASessionEndsWithItsServer, AServerOnTwoRegistriesOfClassesBuiltOnOneMayBeReleasedInTheDisconnectHandler) {
    for (const bool the_admin_leaves : {false, true}) {
        book         = EndBook{};
        auto *server = new ServerOfTwoLeaves;
        ASSERT_NE(static_cast<ServerOfTwoLeaves::players &>(*server).registerSession(accepted()), nullptr);
        ASSERT_NE(static_cast<ServerOfTwoLeaves::admins &>(*server).registerSession(accepted()), nullptr);
        book.door = "disconnected";
        book.act  = [&] {
            delete server;
        };
        peers[the_admin_leaves ? 1 : 0].close();
        ASSERT_TRUE(qb::io::test::pump_until([&] { return book.destroyed == 2; })) << "the admin leaves: " << the_admin_leaves;
        EXPECT_EQ(book.disconnected, 1);
        EXPECT_EQ(book.told, 0) << "a server its session's handler had released was told of that session's end";
        for (auto &peer : peers)
            peer.close();
        peers.clear();
        qb::io::async::run(EVRUN_NOWAIT);
    }
}

// A registry that was copied holds the sessions of its source: its end tells them nothing -- they go on being served
// --, and the source's end ends those the copy still holds.
TEST_F(ASessionEndsWithItsServer, ARegistryThatWasCopiedTellsNothingOfItsSourcesSessions) {
    auto *source = new CopiedRegistry;
    ASSERT_NE(source->registerSession(accepted()), nullptr);
    ASSERT_NE(source->registerSession(accepted()), nullptr);
    auto *copy = new CopiedRegistry(*source);
    ASSERT_EQ(copy->session_count(), 2u);
    delete copy;
    EXPECT_EQ(book.destroyed, 0);
    ASSERT_EQ(peers[0].write("one\n", 4), 4);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return book.messages == 1; })) << "the end of a copy ended a session of its source";

    copy = new CopiedRegistry(*source);
    delete source;
    EXPECT_EQ(book.destroyed, 0) << "the copy holds them";
    for (auto &peer : peers)
        EXPECT_TRUE(reads_its_end(peer)) << "a session a copy held outlived its server";
    for (auto &[id, session] : copy->sessions())
        EXPECT_FALSE(session->is_connected());
    delete copy;
    EXPECT_EQ(book.destroyed, 2);
    EXPECT_EQ(book.disconnected, 0);
}

// The server's own on(event::disconnected&&) -- its listening socket ended -- may release it. Red before:
// input<acceptor>::dispose() wrote the acceptor after the handler.
TEST_F(ASessionEndsWithItsServer, AServersOwnDisconnectHandlerMayReleaseIt) {
    auto *server = serving<EndingServer>(2);
    book.door    = "end";
    book.act     = [&] {
        delete server;
    };
    server->disconnect();
    ASSERT_TRUE(qb::io::test::pump_until([&] { return book.destroyed == 2; }));
    pump(20ms);
    EXPECT_EQ(book.told, 1);
    EXPECT_EQ(book.disconnected, 0);
}

// A destructor run at the server's end takes an owner of a session still to come: that session is counted as its turn
// comes, never before, and ends with the server like one the program held from the start.
TEST_F(ASessionEndsWithItsServer, ASessionADestructorTakesAnOwnerOfAtItsServersEndEndsWithIt) {
    auto                                                   *server = serving<EndingServer>(3);
    std::vector<std::weak_ptr<EndingSession<EndingServer>>> all;
    for (auto &[id, session] : server->sessions())
        all.push_back(session);
    std::vector<std::shared_ptr<EndingSession<EndingServer>>> taken;
    book.door = "destructor";
    book.act  = [&] { // the first session to die takes an owner of each one still alive
        for (auto &other : all)
            if (auto owner = other.lock())
                taken.push_back(std::move(owner));
    };
    delete server;
    EXPECT_EQ(book.destroyed, 1);
    ASSERT_EQ(taken.size(), 2u);
    for (auto &session : taken) {
        EXPECT_FALSE(session->is_connected());
        EXPECT_FALSE(session->transport().is_open());
    }
    for (auto &peer : peers)
        peer.close();
    pump(20ms);
    EXPECT_EQ(book.disconnected, 0);
    taken.clear();
    EXPECT_EQ(book.destroyed, 3);
}

// A session in a lingering close that the program holds: its linger ends with its server -- its bound released, its
// connection closed at once --, never at the bound, on a session that is over.
TEST_F(ASessionEndsWithItsServer, ALingeringSessionTheProgramHoldsEndsWithItsServer) {
    auto *server = serving<EndingServer>(1);
    ASSERT_EQ(server->session_count(), 1u);
    auto held = server->sessions().begin()->second;
    held->set_linger(5s);
    book.door = "message";
    book.act  = [&] {
        *held << "bye" << EndingSession<EndingServer>::Protocol::end;
        held->close_after_deliver();
    };
    ASSERT_EQ(peers[0].write("quit\n", 5), 5);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return held->lingering(); })) << "the session never lingered";
    delete server;
    EXPECT_FALSE(held->lingering()) << "the linger of a session whose server had ended went on";
    EXPECT_FALSE(held->transport().is_open());
    EXPECT_TRUE(reads_its_end(peers[0]));
    EXPECT_EQ(book.disconnected, 0);
    held.reset();
    EXPECT_EQ(book.destroyed, 1);
}

// A session the program took out of its server's table -- erased with an owner kept, its owner moved out of its entry,
// the whole table swapped out and kept, extracted through the registry --, one that ended while its server lived and is
// started again after, and one the program made itself and put in the table: each is still a session of that server,
// and ends with it. Red before, all but the last: the next dispatch asked the freed registry for the session's owner
// (tcp/client.h).
TEST_F(ASessionEndsWithItsServer, ASessionOutOfItsServersTableEndsWithItsServerWhicheverWayItLeft) {
    using session_t = EndingSession<EndingServer>;
    for (const std::string_view door : {"erased", "moved", "swapped", "extracted", "ended", "made"}) {
        SCOPED_TRACE(door);
        book         = EndBook{};
        auto *server = serving<EndingServer>(2);
        ASSERT_EQ(server->session_count(), 2u);
        auto                       &table = server->sessions();
        EndingServer::session_map_t kept;
        std::shared_ptr<session_t>  held;
        if (door == "erased") {
            held = table.begin()->second;
            table.erase(held->id());
        } else if (door == "moved") {
            const auto at = table.begin();
            held          = std::move(at->second);
            table.erase(at);
        } else if (door == "swapped") {
            table.swap(kept);
            held = kept.begin()->second;
        } else if (door == "extracted") {
            held          = table.begin()->second;
            auto [io, ok] = server->extractSession(held->id());
            EXPECT_TRUE(ok);
            io.close();
        } else if (door == "ended") {
            held = table.begin()->second;
            table.erase(held->id());
            held->disconnect();
            ASSERT_TRUE(qb::io::test::pump_until([&] { return book.disconnected == 1; })) << "the session never ended";
        } else {
            held              = std::make_shared<session_t>(*server);
            held->transport() = accepted();
            held->start();
            table.emplace(held->id(), held);
        }
        const int heard = book.disconnected;
        delete server;
        EXPECT_FALSE(held->is_connected());
        if (door == "ended") {
            held->reset();
            held->transport() = accepted();
            held->start();
            EXPECT_FALSE(held->is_connected()) << "a start brought back a session whose server had ended";
            ASSERT_EQ(peers.back().write("again\n", 6), 6);
        }
        held->disconnect();
        for (auto &peer : peers)
            peer.close();
        for (int pass = 0; pass < 50; ++pass) {
            qb::io::async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        EXPECT_EQ(book.disconnected, heard) << "a session whose server had ended was told it disconnected";
        EXPECT_EQ(book.messages, 0) << "a session whose server had ended was dispatched";
        held.reset();
        kept.clear();
        EXPECT_EQ(book.destroyed, door == "made" ? 3 : 2);
        peers.clear();
        qb::io::async::run(EVRUN_NOWAIT);
    }
}

// Two servers whose sessions changed tables, each by hand: a session ends with the server it names, never with the one
// whose table holds it -- that one lets it go and tells it nothing. Red before: A's session, in B's table, was
// dispatched after A's end and asked the freed A for its owner.
TEST_F(ASessionEndsWithItsServer, ASessionInAnotherServersTableEndsWithTheServerItNames) {
    auto *a = serving<EndingServer>(2);
    auto *b = serving<EndingServer>(2);
    ASSERT_EQ(a->session_count(), 2u);
    ASSERT_EQ(b->session_count(), 2u);
    auto sa = a->sessions().begin()->second;
    auto sb = b->sessions().begin()->second;
    a->sessions().erase(sa->id());
    b->sessions().erase(sb->id());
    b->sessions().emplace(sa->id(), sa);
    a->sessions().emplace(sb->id(), sb);
    const auto of_a = sa->id();
    sa.reset();
    sb.reset();
    delete a; // its own session and B's die with A's table; A's session in B's table ends with A
    EXPECT_EQ(book.destroyed, 2);
    ASSERT_NE(b->session(of_a), nullptr);
    EXPECT_FALSE(b->session(of_a)->is_connected()) << "a session of A held by B's table outlived A";
    for (std::size_t i = 0; i < 2; ++i)
        peers[i].close(); // A's peers
    for (int pass = 0; pass < 50; ++pass) {
        qb::io::async::run(EVRUN_NOWAIT);
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(book.disconnected, 0);
    EXPECT_EQ(b->session_count(), 2u);
    delete b;
    EXPECT_EQ(book.destroyed, 4);
}

// Telling a session that ends with its server may run code of the program's -- here its transport's close() -- that
// destroys another, moves it to another table, or registers one: the end takes the first session of its list each time,
// never one it read before. Red with a walk that keeps the next session: it reads the one the close() destroyed.
TEST_F(ASessionEndsWithItsServer, WhatTellingOneSessionDoesToAnotherLeavesTheServersEndRight) {
    using registry_t = qb::io::async::io_handler<HookedRegistry, HookedSession>;
    for (const std::string_view act : {"destroys", "moves", "registers"}) {
        SCOPED_TRACE(act);
        book                 = EndBook{};
        auto       *registry = new HookedRegistry;
        auto       *other    = new HookedRegistry;
        registry_t &ending   = *registry;
        auto *const second   = registry->registerSession(HookedSocket{});
        auto *const first    = registry->registerSession(HookedSocket{}); // the last registered: the first told
        ASSERT_NE(second, nullptr);
        ASSERT_NE(first, nullptr);
        auto held_first  = registry->session(first->id());
        auto held_second = registry->session(second->id());
        registry->sessions().clear(); // both taken out by the program, which holds them
        first->transport().on_close = [&] {
            if (act == "destroys")
                held_second.reset();
            else if (act == "moves") {
                other->sessions().emplace(held_second->id(), held_second);
                held_second.reset();
            } else {
                EXPECT_EQ(ending.registerSession(HookedSocket{}), nullptr) << "a registry that ends registered a session";
                EXPECT_NE(other->registerSession(HookedSocket{}), nullptr);
            }
        };
        delete registry;
        EXPECT_FALSE(held_first->is_connected());
        EXPECT_EQ(book.destroyed, act == "destroys" ? 1 : 0);
        if (held_second) {
            EXPECT_FALSE(held_second->is_connected()) << "the second session outlived its server";
        }
        held_first.reset();
        held_second.reset();
        delete other;
        EXPECT_EQ(book.destroyed, act == "registers" ? 3 : 2);
        EXPECT_EQ(book.disconnected, 0);
    }
}

// A server that ends with one, TWO or three sessions: no destructor run at its end finds a session -- two is the
// boundary of the way a lone session is let go.
TEST_F(ASessionEndsWithItsServer, NoDestructorFindsASessionAtTheEndOfAServerOfOneTwoOrThree) {
    for (const std::size_t count : {1u, 2u, 3u}) {
        book           = EndBook{};
        g_found_at_end = 0;
        auto *server   = serving<CountingServer>(count);
        delete server;
        EXPECT_EQ(book.destroyed, static_cast<int>(count));
        EXPECT_EQ(g_found_at_end, 0u) << count << " sessions: a destructor at the server's end found a session";
        for (auto &peer : peers)
            peer.close();
        peers.clear();
        qb::io::async::run(EVRUN_NOWAIT);
    }
}

// Telling a session may run code of the program's that lets that very session go -- its transport's close() drops its
// last owner --: it dies inside its own telling, from outside every handler and under another session's dispatch, and
// nothing of it is read after.
TEST_F(ASessionEndsWithItsServer, ASessionThatLetsItselfGoWhileItIsToldIsReadNoMore) {
    for (const bool under_a_dispatch : {false, true}) {
        SCOPED_TRACE(under_a_dispatch ? "under another session's dispatch" : "from outside every handler");
        book                 = EndBook{};
        auto       *registry = new HookedRegistry;
        auto *const speaker  = registry->registerSession(HookedSocket{accepted()});
        auto *const leaving  = registry->registerSession(HookedSocket{}); // the last registered: the first told
        ASSERT_NE(speaker, nullptr);
        ASSERT_NE(leaving, nullptr);
        auto held = registry->session(leaving->id());
        registry->sessions().erase(leaving->id()); // the program holds it, alone
        leaving->transport().on_close = [&] {
            held.reset(); // its telling lets it go: the last owner
        };
        if (under_a_dispatch) {
            book.door = "message";
            book.act  = [&] {
                delete registry;
            };
            ASSERT_EQ(peers.back().write("end\n", 4), 4);
            ASSERT_TRUE(qb::io::test::pump_until([&] { return book.destroyed == 2; })) << "the sessions never died";
        } else
            delete registry;
        EXPECT_EQ(held, nullptr);
        EXPECT_EQ(book.destroyed, 2);
        EXPECT_EQ(book.disconnected, 0);
        for (auto &peer : peers)
            peer.close();
        peers.clear();
        qb::io::async::run(EVRUN_NOWAIT);
    }
}

// A session put into the server's table while the server ends -- by the destructor of a session its table lets go, by
// what telling a session somebody holds runs (its transport's close()), or by the destructor of one that was itself put
// in there --: let go as the others, while all of the registry lives, and its destructor finds no session. Red before: it
// died with the table, after the broadcast's block was freed, and its broadcast wrote the freed block.
TEST_F(ASessionEndsWithItsServer, ASessionPutInWhileItsServerEndsIsLetGoWithTheOthers) {
    using registry_t = qb::io::async::io_handler<HookedRegistry, HookedSession>;
    for (const std::string_view door : {"a destructor", "a telling", "the destructor of one put in"}) {
        SCOPED_TRACE(door);
        book                 = EndBook{};
        g_found_by_the_late  = 0;
        auto       *registry = new HookedRegistry;
        registry_t &ending   = *registry;
        auto *const first    = registry->registerSession(HookedSocket{});
        ASSERT_NE(first, nullptr);
        std::vector<std::shared_ptr<HookedSession>> late; // made before the end, put in the table during it
        for (int i = 0; i < 2; ++i) {
            late.push_back(std::make_shared<HookedSession>(*registry));
            late.back()->broadcasts_as_it_dies = true;
        }
        const auto put_in = [&] {
            for (auto &session : late) {
                const auto id = session->id();
                ending.sessions().emplace(id, std::move(session));
            }
            late.clear();
        };
        std::shared_ptr<HookedSession> held, between;
        if (door == "a destructor") {
            book.door = "destructor";
            book.act  = put_in;
        } else if (door == "the destructor of one put in") {
            between   = std::make_shared<HookedSession>(*registry);
            book.door = "destructor";
            book.act  = [&] {
                const auto id = between->id();
                ending.sessions().emplace(id, std::move(between));
                book.act = put_in;
            };
        } else {
            held = registry->session(first->id());
            registry->sessions().erase(first->id());
            first->transport().on_close = put_in;
        }
        const int made = between ? 4 : 3;
        delete registry;
        EXPECT_TRUE(late.empty()) << "nothing was put in";
        EXPECT_EQ(book.destroyed, held ? made - 1 : made);
        EXPECT_EQ(g_found_by_the_late, 0u) << "a session put in while its server ended found a session as it died";
        held.reset();
        EXPECT_EQ(book.destroyed, made);
    }
}

namespace session_close_after_peer_test {
/// A server of 3.3.0 that keeps some of its sessions in a table of its own, and answers for them: its `session(id)`.
class KeepingServer;
class KeptSession : public qb::io::use<KeptSession>::tcp::client<KeepingServer> {
public:
    using Protocol = qb::protocol::text::command<KeptSession>;
    explicit KeptSession(KeepingServer &server)
        : client(server) {}
    ~KeptSession() {
        ++g_end->destroyed;
    }
    void
    on(Protocol::message &&) {
        ++g_end->messages;
        g_end->at("message");
    }
};
class KeepingServer : public qb::io::async::io_handler<KeepingServer, KeptSession> {
public:
    std::map<qb::uuid, std::shared_ptr<KeptSession>> kept;
    std::shared_ptr<KeptSession>
    session(qb::uuid id) {
        const auto at = kept.find(id);
        return at != kept.end() ? at->second : says_no_more ? nullptr : io_handler::session(id);
    }
    bool says_no_more = false; ///< it answers for the sessions it keeps alone: null for one its registry holds
};
/// A server whose `session` is not that function: a count it keeps, one that takes something else, one it keeps private.
/// Asked as the registry it is.
template <typename ServerT>
class PlainSession : public qb::io::use<PlainSession<ServerT>>::tcp::template client<ServerT> {
    using client_t = typename qb::io::use<PlainSession<ServerT>>::tcp::template client<ServerT>;

public:
    using Protocol = qb::protocol::text::command<PlainSession>;
    explicit PlainSession(ServerT &server)
        : client_t(server) {}
    void
    on(typename Protocol::message &&) {}
};
class CountServer : public qb::io::async::io_handler<CountServer, PlainSession<CountServer>> {
public:
    int session = 0;
};
class NumberServer : public qb::io::async::io_handler<NumberServer, PlainSession<NumberServer>> {
public:
    [[nodiscard]] int
    session(std::string const &) const {
        return 0;
    }
};
class PrivateServer : public qb::io::async::io_handler<PrivateServer, PlainSession<PrivateServer>> {
    [[nodiscard]] std::shared_ptr<PlainSession<PrivateServer>>
    session(qb::uuid) {
        return nullptr;
    }
};
template <typename ServerT>
class ServerWithASessionOfItsOwn : public ASessionEndsWithItsServer {};
using ServersWithASessionOfTheirOwn = ::testing::Types<CountServer, NumberServer, PrivateServer>;
TYPED_TEST_SUITE(ServerWithASessionOfItsOwn, ServersWithASessionOfTheirOwn);
} // namespace session_close_after_peer_test

// The owner the dispatch of a message holds is the one the server's own session(id) gives, as in 3.3.0: a session the
// registry's table no longer has, let go by its server under its handler, lives until the dispatch is done. Red before:
// the registry was asked, had none, and the dispatch read the session its handler had destroyed.
TEST_F(ASessionEndsWithItsServer, ADispatchHoldsTheOwnerItsServersOwnSessionFunctionGives) {
    KeepingServer server;
    auto *const   session = server.registerSession(accepted());
    ASSERT_NE(session, nullptr);
    const auto id   = session->id();
    server.kept[id] = server.session(id);
    server.sessions().erase(id);
    int destroyed_under_its_handler = -1;
    book.door                       = "message";
    book.act                        = [&] {
        EXPECT_NE(session->shared(), nullptr);
        server.kept.erase(id);
        destroyed_under_its_handler = book.destroyed;
    };
    ASSERT_EQ(peers.back().write("ping\n", 5), 5);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return book.messages == 1; }));
    EXPECT_EQ(destroyed_under_its_handler, 0) << "destroyed under its own handler";
    EXPECT_TRUE(qb::io::test::pump_until([&] { return book.destroyed == 1; }));

    // A server that answers null for a session its registry holds: null, as in 3.3.0, and the registry's owner keeps it.
    server.says_no_more = true;
    auto *const held    = server.registerSession(accepted());
    ASSERT_NE(held, nullptr);
    EXPECT_EQ(held->shared(), nullptr) << "the registry was asked in the server's place";
    ASSERT_EQ(peers.back().write("ping\n", 5), 5);
    ASSERT_TRUE(qb::io::test::pump_until([&] { return book.messages == 2; }));
    EXPECT_EQ(server.session_count(), 1u);
    EXPECT_EQ(book.destroyed, 1);
}

// A server whose `session` is not a function qb can ask for the owner -- 3.3.0 did not compile it --: its registry is.
TYPED_TEST(ServerWithASessionOfItsOwn, IsAskedAsTheRegistryItIs) {
    TypeParam   server;
    auto *const session = server.registerSession(this->accepted());
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(session->shared().get(), session);
}

namespace session_close_after_peer_test {
/// Sessions of 3.3.0 programs with a member NAMED `inactivity_timer_t` that is no timer of qb's: a type of the
/// program's own, a data member, a private name, a name for a base that is no `with_timeout`. Each is extracted as in
/// 3.3.0; the program's member is left alone, and a `use<T>::timeout` base the session has is still stopped by its type.
template <typename Session>
struct NamedRegistry : qb::io::async::io_handler<NamedRegistry<Session>, Session> {};
struct OwnType : qb::io::async::tcp::client<OwnType, qb::io::transport::tcp, NamedRegistry<OwnType>> {
    struct inactivity_timer_t { // the program's: a round it counts down itself
        int seconds = 30;
    };
    inactivity_timer_t round;
    using Protocol = qb::protocol::text::command<OwnType>;
    explicit OwnType(NamedRegistry<OwnType> &registry)
        : client(registry) {}
    void
    on(Protocol::message &&) {}
};
struct OwnMember : qb::io::async::tcp::client<OwnMember, qb::io::transport::tcp, NamedRegistry<OwnMember>> {
    int inactivity_timer_t = 7; // the program's count
    using Protocol         = qb::protocol::text::command<OwnMember>;
    explicit OwnMember(NamedRegistry<OwnMember> &registry)
        : client(registry) {}
    void
    on(Protocol::message &&) {}
};
struct Forwarder {
    int forwarded = 0;
    void
    setTimeout(qb::duration) noexcept {
        ++forwarded;
    }
};
template <typename Self>
struct TimedNamed
    : qb::io::async::tcp::client<Self, qb::io::transport::tcp, NamedRegistry<Self>>
    , qb::io::use<Self>::timeout
    , Forwarder {
    using Protocol = qb::protocol::text::command<Self>;
    explicit TimedNamed(NamedRegistry<Self> &registry)
        : qb::io::async::tcp::client<Self, qb::io::transport::tcp, NamedRegistry<Self>>(registry) {
        qb::io::async::with_timeout<Self>::setTimeout(std::chrono::seconds(60));
    }
    void
    on(Protocol::message &&) {}
    void
    on(qb::io::async::event::timer const &) {}
};
// Their base names the protocol's message, so the protocol is made while they are incomplete, and befriends no one
// (async/protocol.h, AProtocol): g++ 16 warns of it here.
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 16
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsfinae-incomplete="
#endif
struct PrivateName : TimedNamed<PrivateName> {
    using TimedNamed::TimedNamed;

private:
    using inactivity_timer_t = qb::io::async::with_timeout<PrivateName>; // private: the program's, out of qb's reach
};
struct NoTimerName : TimedNamed<NoTimerName> {
    using TimedNamed::TimedNamed;
    using inactivity_timer_t = Forwarder; // a base that is no with_timeout: the program's
};
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 16
#pragma GCC diagnostic pop
#endif

template <typename Session>
void
extract_one(std::function<void(Session &)> const &check) {
    NamedRegistry<Session> registry;
    auto *const            session = registry.registerSession(qb::io::tcp::socket{});
    ASSERT_NE(session, nullptr);
    auto held     = registry.session(session->id());
    auto [io, ok] = registry.extractSession(session->id());
    EXPECT_TRUE(ok);
    check(*held);
}
} // namespace session_close_after_peer_test

// A 3.3.0 session with a member named `inactivity_timer_t` of its own is extracted as in 3.3.0: the name is qb's mark only
// when it is public and names a `with_timeout`. Red before: none of these four compiled where they were extracted.
TEST(InactivityTimerName, AMemberOfThatNameThatIsNoTimerOfQbsIsTheProgramsAndLeftAlone) {
    extract_one<OwnType>([](OwnType &session) { EXPECT_EQ(session.round.seconds, 30); });
    extract_one<OwnMember>([](OwnMember &session) { EXPECT_EQ(session.inactivity_timer_t, 7); });
    extract_one<PrivateName>([](PrivateName &session) {
        EXPECT_EQ(session.getTimeout(), qb::duration::zero()) << "its use<T>::timeout base was not stopped";
        EXPECT_EQ(session.forwarded, 0);
    });
    extract_one<NoTimerName>([](NoTimerName &session) {
        EXPECT_EQ(session.getTimeout(), qb::duration::zero()) << "its use<T>::timeout base was not stopped";
        EXPECT_EQ(session.forwarded, 0) << "the program's own setTimeout() was taken for qb's timer";
    });
}
