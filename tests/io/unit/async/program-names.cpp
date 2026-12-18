/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/async/program-names.cpp
 * @brief Huly QB-1284: a class of the program's that declares, for something of its own, a name one of qb's bases
 *        declares. qb goes on asking its base.
 *
 * qb's io bases reach the class built on them to ask what another of qb's bases declares there. Asked by name of
 * the class, the answer was the program's as soon as its class had a member of that name: each class below has one,
 * with the meaning a program would give it, and each case runs the code of qb's that asks -- what it does is what it
 * does for a class that declares nothing. What `qb::detail::part` finds is pinned in unit/core/part.cpp; here are the sites.
 *
 *   - a QUIC session and its server (`buffered_io::dispose()`): `has_server`, `server()`, `connection_id()`, `id()`;
 *   - a class and its io base: `base_io_t` (`io_handler`, pipe.h's `operator<<`), `max_message_size()` (the varint
 *     and netstring framers);
 *   - a TCP session and its output (`io_handler::extractSession()`): `out()`.
 *
 * And one class built on NONE of qb's bases: the names are its own contract there, `base_io_t` among them -- it is
 * asked as it was.
 */

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/quic/io_handler.h>
#include <qb/io/async/quic/stream.h>
#include <qb/io/protocol/netstring.h>
#include <qb/io/protocol/varint.h>

#include "qb_test_private_member.h"

namespace program_names_test {
namespace async = qb::io::async;
namespace quic  = qb::io::async::quic;

// =============================================================================
// A QUIC session and its server
// =============================================================================

/// The registry a session of each kind below is registered in: qb's, the one its end is told to.
template <typename Session>
struct registry_of : quic::io_handler<registry_of<Session>, Session> {};

/// What the program calls a server: the game server a player is attached to.
struct game_server {
    int told = 0;
    template <typename Session>
    void
    disconnected(Session &) noexcept {
        ++told;
    }
};
inline game_server the_game_server;

/// `has_server`, the program's own flag: whether a game server is attached to the player.
struct flagged : quic::client<flagged, registry_of<flagged>> {
    using client::client;
    static constexpr bool has_server = false;
};

/// A server told by ids: the form a facade over qb's registry declares, and the one a session's ids are read for.
struct told_by_ids {
    std::vector<std::pair<std::uint64_t, std::uint64_t>> told;
    void
    disconnected(std::uint64_t connection_id, std::uint64_t stream_id) {
        told.emplace_back(connection_id, stream_id);
    }
};

/// `connection_id()`, the program's own numbering of its connections.
struct numbered : quic::client<numbered, told_by_ids> {
    using client::client;
    [[nodiscard]] std::uint64_t
    connection_id() const noexcept {
        return 42;
    }
};

/// `id()`, the program's own: the player's.
struct identified : quic::client<identified, told_by_ids> {
    using client::client;
    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return 777;
    }
};

/// `server()`, the program's own: the game server, which has a `disconnected()` of its own too.
struct attached : quic::client<attached, registry_of<attached>> {
    using client::client;
    [[nodiscard]] game_server &
    server() noexcept {
        return the_game_server;
    }
};

/// A session registered under {5, 9}, disposed of: its registry -- qb's -- has it no more.
template <typename Session>
void
expect_its_registry_forgets_it() {
    registry_of<Session> registry;
    Session *const       session = registry.registerSession(5, 9);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(registry.session_count(), 1u) << "the session is not registered: the case proves nothing";
    session->dispose();
    EXPECT_FALSE(registry.session(5, 9)) << "the session's end was not told to its server, or was told of another stream";
    EXPECT_EQ(registry.session_count(), 0u);
}

/// The session of stream 9 on connection 5, disposed of: what its server -- told by ids -- was told.
template <typename Session>
[[nodiscard]] std::vector<std::pair<std::uint64_t, std::uint64_t>>
told_at_the_end_of() {
    told_by_ids server;
    Session     session{server, 9};
    session.assign_connection_id(5);
    session.dispose();
    return server.told;
}

// =============================================================================
// A class and its io base
// =============================================================================

/// An io class built on qb's `buffered_io` whose `max_message_size()` is its own: the most it SENDS in one message,
/// nothing of the cap its base reads with.
template <std::size_t Own>
class sender : public async::buffered_io<sender<Own>> {
    qb::allocator::pipe<char> _in;

public:
    std::vector<std::string> delivered;

    [[nodiscard]] static constexpr std::size_t
    max_message_size() noexcept {
        return Own;
    }
    [[nodiscard]] qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    template <typename Message>
    void
    on(Message &&message) {
        delivered.emplace_back(message.data, message.size);
    }
};

/// The framework's framing loop, once over what the io holds: every complete frame delivered and flushed.
template <typename Protocol, typename Io>
std::size_t
drive(Protocol &protocol, Io &io) {
    std::size_t frames = 0;
    std::size_t size   = 0;
    while (protocol.ok() && (size = protocol.getMessageSize()) > 0) {
        protocol.onMessage(size);
        io.in().free_front(size);
        ++frames;
    }
    return frames;
}

/// A stream of the program's -- nothing of qb's -- whose class has a member type named `base_io_t`: the sink its
/// writers are written against.
struct own_stream {
    using base_io_t = std::string;
    std::string text;
    own_stream &
    operator<<(std::string_view piece) {
        text += piece;
        return *this;
    }
};

/// An io class built on qb's `buffered_io` that keeps a member type `base_io_t` of its own to itself.
class quiet_io : public async::buffered_io<quiet_io> {
    qb::allocator::pipe<char> _in;
    qb::allocator::pipe<char> _out;
    using base_io_t = int; ///< hides its base's, for whoever looks the name up in this class

public:
    [[nodiscard]] qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    [[nodiscard]] qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }
    [[nodiscard]] static constexpr std::size_t
    max_write_buffer_size() noexcept {
        return static_cast<std::size_t>(-1);
    }
};

/// `stream << pipe`, where that is an expression: whether it was one.
template <typename Stream, typename Pipe>
[[nodiscard]] bool
streamed(Stream &stream, Pipe &pipe) {
    if constexpr (requires { stream << pipe; }) {
        stream << pipe;
        return true;
    } else {
        return false;
    }
}

// pipe.h's `operator<<` takes a stream that is no async io object, and leaves an async io object to its own: which
// of the two a class is, its bases say.
static_assert(
    requires(own_stream &stream, const qb::allocator::pipe<char> &pipe) { stream << pipe; },
    "a program's stream with a member type named base_io_t is a stream: a pipe is written to it");
static_assert(
    requires(quiet_io &io, qb::allocator::pipe<char> &pipe) { io << pipe; },
    "an io object whose class hides base_io_t is an io object: its own operator<< is the only one");
static_assert(requires(quiet_io &io, const qb::allocator::pipe<char> &pipe) {
    { io << pipe } -> std::same_as<quiet_io &>;
});

class chat_registry;

/// The chat application stops its own work and disconnects a player independently of the transport.
class chat_session : public async::tcp::client<chat_session, qb::io::transport::tcp, chat_registry> {
public:
    using client::client;
    using base_io_t = chat_session;
    int own_stops   = 0;
    int own_reason  = 0;
    void
    stop() noexcept {
        ++own_stops;
    }
    void
    disconnect(int reason) noexcept {
        own_reason = reason;
    }
};

class chat_registry : public async::io_handler<chat_registry, chat_session> {
public:
    void
    on(chat_session &) {
        throw std::runtime_error("chat registration failed");
    }
};

/// `io_handler::take_transport_()`, what `extractSession()` runs on the session it lets go.
struct take_transport {
    using type = qb::io::tcp::socket (*)(chat_session &, bool);
};

// =============================================================================
// A TCP session and its output
// =============================================================================

class outbox_registry;

/// A TCP session of the program's whose `out()` is its own: the outbox of what it has yet to decide to send, nothing
/// of the octets its transport has queued.
class outbox_session : public async::tcp::client<outbox_session, qb::io::transport::tcp, outbox_registry> {
    qb::allocator::pipe<char> _outbox;

public:
    using client::client;
    [[nodiscard]] qb::allocator::pipe<char> &
    out() noexcept {
        return _outbox;
    }
};

class outbox_registry : public async::io_handler<outbox_registry, outbox_session> {};

/// `io_handler::output_queued_()`, what `extractSession()` asks of the session it lets go.
struct output_queued {
    using type = bool (*)(outbox_session &) noexcept;
};

// =============================================================================
// A session built on none of qb's bases
// =============================================================================

class desk_registry;
class desk_session;

/// The io class of a program that builds its sessions without qb's bases: it tells the registry of a session's end --
/// `disconnected()`, which a registry keeps for the io base of its sessions -- and has the `stop()` an extraction runs.
class desk_io {
public:
    struct transport_io_type {
        void
        close() noexcept {}
    };

    explicit desk_io(desk_registry &registry) noexcept;

    [[nodiscard]] transport_io_type &
    transport() noexcept {
        return _transport;
    }
    void
    start() noexcept {}
    [[nodiscard]] qb::uuid
    id() const noexcept {
        return _id;
    }
    void
    stop() noexcept {
        ++io_stops;
    }
    /// The end of the session, told to its registry -- its last act: the registry lets it go.
    void end();

    int io_stops = 0;

private:
    async::io_handler<desk_registry, desk_session> &_registry;
    transport_io_type                               _transport;
    qb::uuid                                        _id = qb::generate_random_uuid();
};

/// Its session. It names its io base as a class built on none of qb's does: by the member type `base_io_t`.
class desk_session : public desk_io {
public:
    using base_io_t = desk_io;
    using desk_io::desk_io;

    int own_stops = 0;
    void
    stop() noexcept {
        ++own_stops;
    }
};

class desk_registry : public async::io_handler<desk_registry, desk_session> {};

inline desk_io::desk_io(desk_registry &registry) noexcept
    : _registry(registry) {}

inline void
desk_io::end() {
    _registry.disconnected(_id);
}

/// `io_handler::take_transport_()`, for the session built on none of qb's bases.
struct take_desk_transport {
    using type = desk_io::transport_io_type (*)(desk_session &, bool);
};

} // namespace program_names_test
template struct qb::io::test::private_member_door<
    program_names_test::take_desk_transport,
    &qb::io::async::io_handler<program_names_test::desk_registry, program_names_test::desk_session>::take_transport_>;
template struct qb::io::test::private_member_door<
    program_names_test::output_queued,
    &qb::io::async::io_handler<program_names_test::outbox_registry, program_names_test::outbox_session>::output_queued_>;
template struct qb::io::test::private_member_door<
    program_names_test::take_transport,
    &qb::io::async::io_handler<program_names_test::chat_registry, program_names_test::chat_session>::take_transport_>;

// =============================================================================
// A QUIC session and its server
// =============================================================================

/**
 * @test A QUIC session whose class declares a `has_server` of its own, false, is forgotten by its server when it ends
 * @brief Huly QB-1284: `buffered_io::dispose()` read `has_server` in the program's class. A flag of the program's
 *        own under that name, false, answered: the server was never told, and kept the session -- and its stream's
 *        place -- for good. qb's QUIC session says whether it has a server.
 */
TEST(ProgramNames, AQuicSessionWithAHasServerOfItsOwnIsForgottenByItsServer) {
    ASSERT_FALSE(program_names_test::flagged::has_server) << "the class's own flag is not the one its name finds: the case proves nothing";
    program_names_test::expect_its_registry_forgets_it<program_names_test::flagged>();
}

/**
 * @test A QUIC session whose class declares a `connection_id()` of its own is told to its server under the connection
 *       it has
 * @brief Huly QB-1284: a server told by ids was told of the session's end under what `connection_id()` answered in
 *        the program's class -- 42, its own numbering: the session of connection 5 stayed registered there.
 */
TEST(ProgramNames, AQuicSessionWithAConnectionIdOfItsOwnIsToldUnderItsConnection) {
    using told = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    EXPECT_EQ(program_names_test::told_at_the_end_of<program_names_test::numbered>(), (told{{5, 9}}));
}

/**
 * @test A QUIC session whose class declares an `id()` of its own is told to its server under the stream it has
 * @brief Huly QB-1284: a server told by ids was told of the session's end under what `id()` answered in the program's
 *        class -- 777, the player's: the session of stream 9 stayed registered there.
 */
TEST(ProgramNames, AQuicSessionWithAnIdOfItsOwnIsToldUnderItsStream) {
    using told = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    EXPECT_EQ(program_names_test::told_at_the_end_of<program_names_test::identified>(), (told{{5, 9}}));
}

/**
 * @test A QUIC session whose class declares a `server()` of its own tells its end to qb's server, not to that object
 * @brief Huly QB-1284: `buffered_io::dispose()` called `server()` in the program's class and told what it returned --
 *        the program's game server, which has a `disconnected()` too: qb's registry kept the session.
 */
TEST(ProgramNames, AQuicSessionWithAServerOfItsOwnTellsItsEndToQbsServer) {
    program_names_test::the_game_server.told = 0;
    program_names_test::expect_its_registry_forgets_it<program_names_test::attached>();
    EXPECT_EQ(program_names_test::the_game_server.told, 0) << "the session's end was told to the object its own server() returns";
}

// =============================================================================
// A class and its io base
// =============================================================================

/**
 * @test The varint framer refuses a frame against the cap the io's BASE runs with, not against a `max_message_size()`
 *       of the class's own
 * @brief Huly QB-1284: the framer read `max_message_size()` in the io's class. One of the program's own there -- the
 *        most it sends, eight -- refused every frame over eight octets the peer sent; a larger one of its own let a
 *        frame over the cap be waited for, the cap `set_max_message_size()` had set unread.
 */
TEST(ProgramNames, TheVarintFramerReadsTheCapOfTheIosBase) {
    namespace n = program_names_test;
    {
        n::sender<8>                              io;
        qb::protocol::varint_binary<n::sender<8>> protocol{io};
        const std::string                         payload(20, 'k');
        io.in() << '\x14' << payload; // 20 announced: a 21-octet frame, far under the base's cap
        EXPECT_EQ(n::drive(protocol, io), 1u) << "the frame was refused against the class's own max_message_size()";
        EXPECT_TRUE(protocol.ok());
        ASSERT_EQ(io.delivered.size(), 1u);
        EXPECT_EQ(io.delivered[0], payload);
    }
    {
        n::sender<1 << 20>                              io;
        qb::protocol::varint_binary<n::sender<1 << 20>> protocol{io};
        io.set_max_message_size(16);
        io.in() << '\x64'; // 100 announced: a 101-octet frame against a cap of 16, none of it here yet
        EXPECT_EQ(protocol.getMessageSize(), 0u);
        EXPECT_FALSE(protocol.ok()) << "the cap the base runs with must refuse the frame at its prefix";
    }
}

/**
 * @test The netstring framer refuses a frame against the cap the io's BASE runs with, not against a
 *       `max_message_size()` of the class's own
 * @brief Huly QB-1284: as the varint framer -- at the colon.
 */
TEST(ProgramNames, TheNetstringFramerReadsTheCapOfTheIosBase) {
    namespace n = program_names_test;
    {
        n::sender<8>                          io;
        qb::protocol::netstring<n::sender<8>> protocol{io};
        const std::string                     payload(20, 'k');
        io.in() << "20:" << payload << ',';
        EXPECT_EQ(n::drive(protocol, io), 1u) << "the frame was refused against the class's own max_message_size()";
        EXPECT_TRUE(protocol.ok());
        ASSERT_EQ(io.delivered.size(), 1u);
        EXPECT_EQ(io.delivered[0], payload);
    }
    {
        n::sender<1 << 20>                          io;
        qb::protocol::netstring<n::sender<1 << 20>> protocol{io};
        io.set_max_message_size(16);
        io.in() << "100:"; // a 105-octet frame against a cap of 16, none of its payload here yet
        EXPECT_EQ(protocol.getMessageSize(), 0u);
        EXPECT_FALSE(protocol.ok()) << "the cap the base runs with must refuse the frame at its colon";
    }
}

/**
 * @test A pipe is written to a stream of the program's whose class has a member type named `base_io_t`
 * @brief Huly QB-1284: pipe.h's `operator<<` took a class with a member type of that name for an async io object and
 *        stepped aside: `stream << pipe` was no expression for such a stream.
 */
TEST(ProgramNames, APipeIsWrittenToAProgramsStreamThatNamesABaseIoType) {
    namespace n = program_names_test;
    qb::allocator::pipe<char> pipe;
    pipe << "octets";
    n::own_stream stream;
    ASSERT_TRUE(n::streamed(stream, std::as_const(pipe))) << "stream << pipe is no expression for the program's stream";
    EXPECT_EQ(stream.text, "octets");
}

/**
 * @test An io object whose class hides its base's `base_io_t` publishes a pipe through its own `operator<<`
 * @brief Huly QB-1284: with the member type out of reach, pipe.h's `operator<<` took the io object for a stream: a
 *        pipe that is not const was ambiguous between the two operators -- no expression --, a const one went to
 *        pipe.h's.
 */
TEST(ProgramNames, AnIoObjectThatHidesItsBaseIoTypePublishesAPipeThroughItsOwnOperator) {
    namespace n = program_names_test;
    qb::allocator::pipe<char> pipe;
    pipe << "octets";
    n::quiet_io io;
    ASSERT_TRUE(n::streamed(io, pipe)) << "io << pipe is no expression: two operators take it";
    EXPECT_EQ(std::string_view(io.out().cbegin(), io.out().size()), "octets");
}

/**
 * @test A session extracted from its server is stopped through its io base, whatever its class names `base_io_t` and
 *       `stop()`
 * @brief Huly QB-1284: `io_handler` reached the session's io base by the member type `base_io_t` of the session's
 *        class. With one of the program's own there -- the session's type itself, the type its handlers are written
 *        against -- the `stop()` an extraction ran was the program's: its own work stopped, and qb's watcher went on
 *        watching a descriptor that was its next owner's.
 */
TEST(ProgramNames, ASessionExtractedIsStoppedThroughItsIoBaseWhateverItsClassNames) {
    namespace n = program_names_test;
    qb::io::async::init();
    n::chat_registry registry;
    n::chat_session  session{registry};
    const auto       taken = qb::io::test::private_member<n::take_transport>::pointer(session, false);
    EXPECT_FALSE(taken.is_open());
    EXPECT_EQ(session.own_stops, 0) << "the extraction ran the stop() of the program's class in place of its io base's";
}

/// A throwing registration hook ends the transport even when the session names itself as base_io_t.
TEST(ProgramNames, AThrowingRegistrationHookEndsTheIoBaseWithHandlerError) {
    namespace n = program_names_test;
    qb::io::async::init();
    n::chat_registry registry;
    ASSERT_EQ(registry.registerSession(qb::io::tcp::socket{}), nullptr);
    // The registry holds the session until the next dispatch. Inspect both reasons before disposal.
    ASSERT_EQ(registry.sessions().size(), 1u);
    const auto &session = *registry.sessions().begin()->second;
    EXPECT_EQ(session.disconnection_reason(), static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
    EXPECT_EQ(session.own_reason, 0);
}

// =============================================================================
// A TCP session and its output
// =============================================================================

/**
 * @test A session's queued output is read in the queue its TCP client base has, not in an `out()` of its class's own
 * @brief Huly QB-1284: `io_handler::extractSession()` asked the session's class for `out()`. One of the program's own
 *        there -- its outbox, empty -- answered that nothing was queued while the transport's queue held octets: a
 *        TLS stream extracted so was not marked cut, and its next owner's close told the peer a stream with octets
 *        missing was whole.
 */
TEST(ProgramNames, ASessionsQueuedOutputIsReadInItsTcpClientBasesQueue) {
    namespace n = program_names_test;
    qb::io::async::init();
    n::outbox_registry registry;
    n::outbox_session  session{registry};
    const auto         queued = qb::io::test::private_member<n::output_queued>::pointer;
    auto &queue = static_cast<qb::io::async::tcp::client<n::outbox_session, qb::io::transport::tcp, n::outbox_registry> &>(session).out();
    EXPECT_FALSE(queued(session));
    queue << "octets";
    ASSERT_EQ(session.out().size(), 0u) << "the class's own out() is not the one its name finds: the case proves nothing";
    EXPECT_TRUE(queued(session)) << "the transport's queue holds octets, and the session's own out() -- empty -- was read";
    queue.reset();
    session.out() << "a line the program keeps";
    EXPECT_FALSE(queued(session)) << "the transport's queue is empty, and the session's own out() was read";
}

// =============================================================================
// A session built on none of qb's bases
// =============================================================================

/**
 * @test A session class built on none of qb's bases names its io base itself, and its registry reaches it through that
 * @brief Huly QB-1284: what is asked of qb's bases is asked of them where the class has one. A session class a
 *        program builds without them has none: the member type `base_io_t` is how it names its io base -- the class
 *        its registry befriends, whose `disconnected()` call compiles for that reason alone, and the one an
 *        extraction stops. It is asked as it was.
 */
TEST(ProgramNames, ASessionBuiltOnNoneOfQbsBasesNamesItsIoBaseItself) {
    namespace n = program_names_test;
    n::desk_registry registry;
    auto *const      session = registry.registerSession(n::desk_io::transport_io_type{});
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(registry.sessions().size(), 1u);
    (void) qb::io::test::private_member<n::take_desk_transport>::pointer(*session, false);
    EXPECT_EQ(session->io_stops, 1) << "the extraction did not stop the session through the io base it names";
    EXPECT_EQ(session->own_stops, 0);
    session->end(); // through the registry's disconnected(): the io base the session names is the registry's friend
    EXPECT_TRUE(registry.sessions().empty());
}
