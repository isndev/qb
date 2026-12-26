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
 *   - a protocol built on `byte_terminated`, whose search of the delimiter is members of that base: `resume()`, `blocks`,
 *     `size_at()`, `none_in()`, `find_past()`, `find_in_library()` -- the class's own, another base's or its namespace's;
 *   - a TCP session and its output (`io_handler::extractSession()`): `out()`;
 *   - a QUIC session and its registry (`quic::io_handler`): `connection_id()`, `id()`, `pendingRead()`,
 *     `pendingWrite()`, `out()`, `append()`, `process()`, `is_connected()`, `is_disposed()`, `dispose()`, the
 *     `base_io_t` its io base was reached by -- and, through it, `disconnect(int)` and `disconnection_reason()` --, and
 *     the `transport_epoch()` of the server's class. Data members named `connection_id` and `id` among them: such a
 *     session did not compile.
 *
 * The other way round, a TCP server, its session, a client, an acceptor and a stream session use, by their plain names,
 * types their program declares outside them, whichever name qb's own code has needed there since 3.3.0.
 *
 * A namespace `detail` of the program's own, beside `using namespace qb::io;`.
 *
 * And one class built on NONE of qb's bases: the names are its own contract there, `base_io_t` among them -- it is
 * asked as it was.
 */

#include <any>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/coroutine/channel.h>
#include <qb/io/async/coroutine/generator.h>
#include <qb/system/allocator/segmented_pipe.h>
#include <qb/system/container/ring_buffer.h>
#include <qb/system/event/router.h>
#include <qb/utility/compat.h>
#include <qb/io/async/quic.h>
#include <qb/io/async/quic/io_handler.h>
#include <qb/io/async/quic/stream.h>
#if defined(QB_HAS_COMPRESSION)
#include <qb/io/compression.h>
#endif
#include <qb/io/protocol/accept.h>
#include <qb/io/protocol/handshake.h>
#include <qb/io/transport/accept.h>
#include <qb/io/protocol/json.h>
#include <qb/io/protocol/text.h>
#include <qb/io/protocol/netstring.h>
#include <qb/io/protocol/varint.h>

#include "qb_test_private_member.h"
#include "../../shared/quic_test_doubles.h"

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
    std::uint64_t connection_id = 42;
};

/// `id`, the program's own: the player's.
struct identified : quic::client<identified, told_by_ids> {
    using client::client;
    std::uint64_t id = 777;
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

/// `detail::session_registry::take_transport_()`, what `extractSession()` runs on the session it lets go.
struct take_transport {
    using type = qb::io::tcp::socket (*)(chat_session &, bool);
};

// =============================================================================
// A protocol framed by a delimiter
// =============================================================================

/// A transcript printed line by line, in blocks between two pauses: words a program would use, and that a search of a
/// delimiter would too. They are functions and types of the program's namespace, members of another base, or the class's.
namespace transcript {
struct input : async::buffered_io<input> {
    qb::allocator::pipe<char> octets;
    [[nodiscard]] qb::allocator::pipe<char> &
    in() noexcept {
        return octets;
    }
};
struct blocks {
    int lines = 0;
};
inline int resumed = 0;
inline void
resume(int pauses) {
    resumed += pauses;
}
inline std::size_t
size_at(blocks const &printed) {
    return static_cast<std::size_t>(printed.lines);
}
inline bool
none_in(blocks const &printed) {
    return printed.lines == 0;
}
inline int
find_past(blocks const &printed) {
    return printed.lines;
}
inline int
find_in_library(blocks const &printed) {
    return printed.lines;
}

/// The names of the namespace, unqualified in a member: a name of the base's would hide them.
struct by_the_namespace : qb::protocol::base::byte_terminated<input, '\n'> {
    using byte_terminated::byte_terminated;
    std::size_t printed = 0;
    void
    onMessage(std::size_t) noexcept final {
        blocks one{1};
        resume(1);
        if (!none_in(one) && find_past(one) == find_in_library(one))
            printed += size_at(one);
    }
};

/// The names of another base: one of the delimiter's search would make them ambiguous.
struct printer {
    using blocks         = int;
    std::size_t resumes  = 0;
    blocks      finished = 0;
    void
    resume() noexcept {
        ++resumes;
    }
    [[nodiscard]] blocks
    size_at() const noexcept {
        return finished;
    }
    void
    none_in() noexcept {}
    void
    find_past() noexcept {}
    void
    find_in_library() noexcept {}
};
struct by_another_base
    : qb::protocol::base::byte_terminated<input, '\n'>
    , printer {
    using byte_terminated::byte_terminated;
    void
    onMessage(std::size_t) noexcept final {
        const blocks before = size_at();
        resume();
        none_in();
        find_past();
        find_in_library();
        finished = before + 1;
    }
};

/// The names of the class itself: `resume()` is the program's, and qb goes on with its own search.
struct by_itself : qb::protocol::base::byte_terminated<input, '\n'> {
    using byte_terminated::byte_terminated;
    std::size_t resumes = 0;
    std::size_t blocks  = 0;
    void
    resume() noexcept {
        ++resumes;
    }
    void
    onMessage(std::size_t) noexcept final {
        ++blocks;
        resume();
    }
};
} // namespace transcript

// =============================================================================
// A TCP session and its output
// =============================================================================

class outbox_registry;

/// A TCP session of the program's whose `out()` is its own, with the `write()` that sends it: nothing of the octets its
/// transport has queued.
class outbox_session : public async::tcp::client<outbox_session, qb::io::transport::tcp, outbox_registry> {
    qb::allocator::pipe<char> _outbox;

public:
    using client::client;
    [[nodiscard]] qb::allocator::pipe<char> &
    out() noexcept {
        return _outbox;
    }
    int
    write() noexcept {
        const int sent = transport().write(_outbox.begin(), _outbox.size());
        if (sent > 0)
            _outbox.free_front(static_cast<std::size_t>(sent));
        return sent;
    }
};

class outbox_registry : public async::io_handler<outbox_registry, outbox_session> {};

/// A session whose handler calls `publish()` itself: of the class's functions only `out()` has its type there.
class late_session : public async::tcp::client<late_session, qb::io::transport::tcp> {
    qb::allocator::pipe<char> _outbox;

public:
    mutable int counts = 0; ///< how often the class's own count was read
    auto &
    out() noexcept {
        return _outbox;
    }
    void
    say(std::string_view text) {
        publish(text, '\n');
    }
    [[nodiscard]] auto
    pendingWrite() const noexcept {
        ++counts;
        return _outbox.size();
    }
    [[nodiscard]] auto
    max_write_buffer_size() const noexcept {
        return std::size_t{4};
    }
    auto
    write() noexcept {
        return 0;
    }
};

/// `detail::session_registry::output_queued_()`, what `extractSession()` asks of the session it lets go.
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
    desk_session *operator&() = delete;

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

/// `detail::session_registry::take_transport_()`, for the session built on none of qb's bases.
struct take_desk_transport {
    using type = desk_io::transport_io_type (*)(desk_session &, bool);
};

} // namespace program_names_test
template struct qb::io::test::private_member_door<program_names_test::take_desk_transport,
                                                  &qb::io::async::detail::session_registry<program_names_test::desk_session>::take_transport_>;
template struct qb::io::test::private_member_door<program_names_test::output_queued,
                                                  &qb::io::async::detail::session_registry<program_names_test::outbox_session>::output_queued_>;
template struct qb::io::test::private_member_door<program_names_test::take_transport,
                                                  &qb::io::async::detail::session_registry<program_names_test::chat_session>::take_transport_>;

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
 * @test A QUIC session whose class declares a `connection_id` of its own is told to its server under the connection
 *       it has
 * @brief Huly QB-1284: a server told by ids was told of the session's end under what `connection_id()` answered in
 *        the program's class -- 42, its own numbering: the session of connection 5 stayed registered there.
 */
TEST(ProgramNames, AQuicSessionWithAConnectionIdOfItsOwnIsToldUnderItsConnection) {
    using told = std::vector<std::pair<std::uint64_t, std::uint64_t>>;
    EXPECT_EQ(program_names_test::told_at_the_end_of<program_names_test::numbered>(), (told{{5, 9}}));
}

/**
 * @test A QUIC session whose class declares an `id` of its own is told to its server under the stream it has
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
// A protocol framed by a delimiter
// =============================================================================

/**
 * @test A protocol built on `byte_terminated` names its members, and uses the names of its namespace and of its other bases,
 *       as if the search of the delimiter had none
 * @brief Huly QB-1284: a name of a base, private too, is found before a namespace's and is ambiguous with another base's.
 *        A member of the search called `resume()` would stop a protocol that calls the program's from compiling: the search
 *        has names no program may write. Each protocol here reads two lines, the second in two reads: qb's search resumes.
 */
TEST(ProgramNames, AProtocolFramedByADelimiterMeetsNoNameOfItsSearch) {
    namespace n       = program_names_test::transcript;
    const auto framed = [](auto &protocol, n::input &io) {
        io.octets << "first\nsec";
        std::size_t messages = program_names_test::drive(protocol, io);
        io.octets << "ond\n";
        messages += program_names_test::drive(protocol, io);
        return messages;
    };
    {
        n::input            io;
        n::by_the_namespace protocol{io};
        n::resumed = 0;
        EXPECT_EQ(framed(protocol, io), 2u);
        EXPECT_EQ(protocol.printed, 2u);
        EXPECT_EQ(n::resumed, 2);
    }
    {
        n::input           io;
        n::by_another_base protocol{io};
        EXPECT_EQ(framed(protocol, io), 2u);
        EXPECT_EQ(protocol.finished, 2);
        EXPECT_EQ(protocol.resumes, 2u);
    }
    {
        n::input     io;
        n::by_itself protocol{io};
        EXPECT_EQ(framed(protocol, io), 2u);
        EXPECT_EQ(protocol.blocks, 2u);
        EXPECT_EQ(protocol.resumes, 2u);
    }
}

// =============================================================================
// A TCP session and its output
// =============================================================================

/**
 * @test A function of the class's, its type deduced below the handler that publishes, is asked as any other
 * @brief Huly QB-1284: `publish()` is compiled where the class calls it. Asked there, a count or a cap that has no type
 *        yet was no answer, and the component's was read for the rest of the program.
 */
TEST(ProgramNames, WhatASessionDeclaresBelowItsHandlerIsAskedAllTheSame) {
    qb::io::async::init();
    program_names_test::late_session session;
    session.say("abc");
    EXPECT_EQ(session.out().size(), 4u);
    EXPECT_GT(session.counts, 0) << "the count of the transport's queue was read, which this session does not fill";
    EXPECT_EQ(session.disconnection_reason(), 0) << "the cap itself is allowed";
    session.say("d");
    EXPECT_EQ(session.out().size(), 4u) << "refused at the class's cap";
    EXPECT_EQ(session.disconnection_reason(), static_cast<int>(qb::io::async::event::disconnect_reason::buffer_overflow));
}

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

// Every name the registry of a TCP server, its acceptor, its session and `buffered_io` have needed since 3.3.0, as a type
// of the program's: declared outside its classes, and used in them as it is, or found there in another base of theirs.
// One of them declared in a base of qb's -- private, it is found all the same -- and the class no longer compiles.
// clang-format off
#define QB_NAMES_OF_A_REGISTRY(X) \
    X(owner_t) X(place) X(no_list) X(linked_t) X(broadcast_mark) X(broadcast_pass) X(nested_pass) X(frame) \
    X(registry_lifetime) X(registry_link) X(session_registry) X(_registry_lifetime) X(_registry_link) \
    X(_acceptor_lifetime) X(_scratch) X(_scratch_room) X(_broadcast) X(_listed) X(_first) X(_last) X(_listed_kept) \
    X(_ending) X(_registered) X(_frame) X(_no_frame) X(_named) X(_next) X(listing_) X(output_queued_) \
    X(take_transport_) X(stop_inactivity_) X(end_held_) X(end_with_its_server_) X(stop_timer_) X(scratch_for_) \
    X(grow_scratch_) X(table_sparse_) X(table_dense_) X(listed_) X(unlist_) X(unthread_) X(forget_listed_) \
    X(trim_listed_) X(emplace_session_) X(erase_session_) X(snapshot_into_) X(snapshot_listed_) X(end_) \
    X(list_held_) X(end_registered_) X(end_dispatch) X(no_frame) X(frame_of_its_server) X(registry_key) X(owns_) \
    X(key_at_its_end_) X(key_elsewhere_) X(tell_the_program_) X(tell_its_end) X(registrys_own) X(handler_of) X(holds)
// clang-format on
namespace program_names_test::outside {
#define X(NAME)        \
    struct NAME {      \
        int value = 1; \
    };
QB_NAMES_OF_A_REGISTRY(X)
struct shelf {
    QB_NAMES_OF_A_REGISTRY(X)
};
#undef X
#define X(NAME) +NAME{}.value
constexpr int names = 0 QB_NAMES_OF_A_REGISTRY(X);
class hall;
class guest : public qb::io::use<guest>::tcp::client<hall> {
public:
    using Protocol = qb::protocol::text::command<guest>;
    explicit guest(hall &server)
        : client(server) {}
    void
    on(Protocol::message &&) {}
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
class hall : public qb::io::use<hall>::tcp::server<guest> {
public:
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
class caller : public qb::io::use<caller>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<caller>;
    void
    on(Protocol::message &&) {}
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
class porter : public qb::io::use<porter>::tcp::acceptor {
public:
    void
    on(qb::io::tcp::socket &&) {}
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
class reel : public async::buffered_io<reel> {
public:
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
class library;
class reader_of
    : public qb::io::use<reader_of>::tcp::client<library>
    , public shelf {
public:
    using Protocol = qb::protocol::text::command<reader_of>;
    explicit reader_of(library &server)
        : client(server) {}
    void
    on(Protocol::message &&) {}
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
class library
    : public qb::io::use<library>::tcp::server<reader_of>
    , public shelf {
public:
    int
    used() {
        return 0 QB_NAMES_OF_A_REGISTRY(X);
    }
};
#undef X
} // namespace program_names_test::outside

TEST(ProgramNames, ATcpServerAndItsSessionUseTheNamesOfTheirProgram) {
    using namespace program_names_test::outside;
    qb::io::async::init();
    hall        server;
    auto *const session = server.registerSession(qb::io::tcp::socket{});
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(server.used(), names);
    EXPECT_EQ(session->used(), names);
    library     shelves;
    auto *const reading = shelves.registerSession(qb::io::tcp::socket{});
    ASSERT_NE(reading, nullptr);
    EXPECT_EQ(shelves.used(), names) << "found in a second base of the server's class";
    EXPECT_EQ(reading->used(), names) << "found in a second base of the session's class";
    EXPECT_EQ(caller{}.used(), names);
    EXPECT_EQ(porter{}.used(), names);
    EXPECT_EQ(reel{}.used(), names);
}
#undef QB_NAMES_OF_A_REGISTRY

// =============================================================================
// A QUIC session and its registry
// =============================================================================

namespace program_names_test::detail {
struct rig_open {
    using type = bool quic::endpoint::*;
};
struct rig_backend_started {
    using type = bool quic::endpoint::*;
};
struct rig_server_role {
    using type = bool quic::endpoint::*;
};
struct rig_state {
    using type = quic::endpoint::state quic::endpoint::*;
};
} // namespace program_names_test::detail
template struct qb::io::test::private_member_door<program_names_test::detail::rig_open, &qb::io::async::quic::endpoint::_open>;
template struct qb::io::test::private_member_door<program_names_test::detail::rig_backend_started,
                                                  &qb::io::async::quic::endpoint::_backend_started>;
template struct qb::io::test::private_member_door<program_names_test::detail::rig_server_role, &qb::io::async::quic::endpoint::_server_role>;
template struct qb::io::test::private_member_door<program_names_test::detail::rig_state, &qb::io::async::quic::endpoint::_state>;

namespace program_names_test {

/// The in-memory QUIC backend a server of the cases below listens over; its raw pointer kept for the assertions.
[[nodiscard]] inline std::unique_ptr<qb::io::quic::backend>
fake_backend(qb::io::test::FakeQuicBackend *&raw) {
    raw = new qb::io::test::FakeQuicBackend;
    return std::unique_ptr<qb::io::quic::backend>(raw);
}

/// qb's QUIC server, the registry of a session of each kind below.
template <typename Session>
class host_of : public quic::server<host_of<Session>, Session> {
    using base = quic::server<host_of<Session>, Session>;

public:
    using base::base;
};

/// A server whose creation hook throws: the session it is handed is refused, and ended there.
template <typename Session>
class refusing_host : public quic::server<refusing_host<Session>, Session> {
    using base = quic::server<refusing_host<Session>, Session>;

public:
    using base::base;
    void
    on(Session &) {
        throw std::runtime_error("the lobby is full");
    }
};

/// A server of the program's with a `transport_epoch()` of its own: the season of its league.
template <typename Session>
class league_host : public quic::server<league_host<Session>, Session> {
    using base = quic::server<league_host<Session>, Session>;

public:
    using base::base;
    [[nodiscard]] std::uint64_t
    transport_epoch() const noexcept {
        return 2026;
    }
};

/// A server of the kind `Host` on a started fake backend without a UDP socket or watchers, its connection 5 connected.
template <typename Session, template <typename> class Host = host_of>
struct quic_rig {
    bool                           loop = (qb::io::async::init(), true); ///< first: the server is built on this thread's loop
    qb::io::test::FakeQuicBackend *raw  = nullptr;
    Host<Session>                  host{fake_backend(raw)};

    quic_rig() {
        raw->configure({});
        raw->start_server({}, {"h3"}, {});
        host.*qb::io::test::private_member<detail::rig_open>::pointer            = true;
        host.*qb::io::test::private_member<detail::rig_backend_started>::pointer = true;
        host.*qb::io::test::private_member<detail::rig_server_role>::pointer     = true;
        host.*qb::io::test::private_member<detail::rig_state>::pointer           = quic::endpoint::state::listening;

        raw->queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        raw->stats.active_connections = 1;
        host.poll();
    }
    quic_rig(quic_rig const &)            = delete;
    quic_rig &operator=(quic_rig const &) = delete;

    /// Data for a stream of connection 5, read by the server.
    void
    data(std::uint64_t stream_id, std::string_view bytes) {
        qb::io::quic::backend_event event;
        event.type          = qb::io::quic::backend_event::kind::stream_data;
        event.connection_id = 5;
        event.stream_id     = stream_id;
        for (const char c : bytes)
            event.payload.push_back(static_cast<std::byte>(c));
        raw->queued_events.push_back(std::move(event));
        host.poll();
    }
    /// The whole close of a stream of connection 5, read by the server.
    void
    closed(std::uint64_t stream_id) {
        raw->queued_events.push_back(
            {qb::io::quic::backend_event::kind::stream_closed,
             5,
             stream_id,
             0,
             {},
             {},
             qb::io::quic::disconnect_reason::none,
             qb::io::quic::stream_close_reason::finished,
             false});
        host.poll();
    }
    /// The session the server holds for a stream of connection 5.
    [[nodiscard]] std::shared_ptr<Session>
    session(std::uint64_t stream_id) {
        return host.session_handle(5, stream_id);
    }
};

/// A protocol of four-octet messages, each answered with "ack!", read and written through qb's session base.
template <typename Session>
class replier : public qb::io::async::AProtocol<Session> {
public:
    explicit replier(Session &session) noexcept
        : qb::io::async::AProtocol<Session>(session) {}

    std::size_t
    getMessageSize() noexcept final {
        return this->_io.in().size() >= 4 ? 4 : 0;
    }
    void
    onMessage(std::size_t) noexcept override {
        this->_io.publish("ack!", std::size_t{4});
    }
    void
    reset() noexcept final {}
};

/// The same protocol, which ends its session after its answer: delivered, then the stream finished.
template <typename Session>
class closer : public replier<Session> {
public:
    using replier<Session>::replier;

    void
    onMessage(std::size_t size) noexcept final {
        replier<Session>::onMessage(size);
        this->_io.close_after_deliver();
    }
};

/// A QUIC stream session of the program's, built on qb's (`use<>::quic::session`), that counts the ends it is told.
/// Each class below derives from it and declares one name of qb's for a purpose of its own.
template <typename Self>
class player : public qb::io::use<Self>::quic::session {
    using base = typename qb::io::use<Self>::quic::session;

public:
    using base::base;
    int ended  = 0; ///< on(event::disconnected) told
    int reason = 0; ///< with this reason

    void
    on(qb::io::async::event::disconnected &&event) {
        ++ended;
        reason = event.reason;
    }
};

/// `connection_id`, the program's own: the room the player is in.
class roomed : public player<roomed> {
public:
    using player::player;
    std::uint64_t connection_id = 42;
};

/// `id`, the program's own: the player's number.
class numbered_player : public player<numbered_player> {
public:
    using Protocol = replier<numbered_player>;
    using player::player;
    std::uint64_t id = 777;
};

/// `is_connected()`, the program's own: whether the player is still in the lobby -- always, here.
class in_lobby : public player<in_lobby> {
public:
    using player::player;
    [[nodiscard]] bool
    is_connected() const noexcept {
        return true;
    }
};

/// `is_disposed()`, the program's own: whether the player's record was archived -- never, here.
class archived : public player<archived> {
public:
    using player::player;
    [[nodiscard]] bool
    is_disposed() const noexcept {
        return false;
    }
};

/// `is_disposed(item)`, the program's own: whether the player threw that item away. It hides qb's `is_disposed()`
/// from a lookup in the class.
class inventory : public player<inventory> {
public:
    using player::player;
    [[nodiscard]] bool
    is_disposed(std::string_view item) const noexcept {
        return item == "map";
    }
};

/// `dispose(kinds)`, the program's own: the player's resources released -- nothing of qb's ends with it.
class releasing : public player<releasing> {
public:
    using player::player;
    static inline int released    = 0;
    static inline int told        = 0;
    static inline int told_reason = 0;

    void
    dispose(int kinds) noexcept {
        released += kinds;
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++told;
        told_reason = event.reason;
    }
};

/// `dispose(item)`, the program's own: the player throws an item away. It hides qb's `dispose()` from a lookup in the
/// class.
class littering : public player<littering> {
public:
    using player::player;
    std::vector<std::string> thrown;

    void
    dispose(std::string item) {
        thrown.push_back(std::move(item));
    }
};

/// `out(line)`, the program's own: a line written to the player's console. It hides qb's `out()` from a lookup in the
/// class.
class console : public player<console> {
public:
    using Protocol = replier<console>;
    using player::player;
    std::vector<std::string> lines;

    void
    out(std::string_view line) {
        lines.emplace_back(line);
    }
};

/// `append(turn, line)`, the program's own: a line added to the player's chronicle. It hides qb's `append()`.
class chronicler : public player<chronicler> {
public:
    using Protocol = replier<chronicler>;
    using player::player;
    std::string chronicle;

    bool
    append(int turn, std::string_view line) {
        chronicle.append(std::to_string(turn)).append(line);
        return true;
    }
};

/// `process(turn)`, the program's own: the player's turn played. It hides qb's `process()` from a lookup in the class.
class planner : public player<planner> {
public:
    using Protocol = replier<planner>;
    using player::player;
    int turns = 0;

    void
    process(int) noexcept {
        ++turns;
    }
};

/// `pendingWrite`, the program's own: the moves the player has yet to make -- none.
class patient : public player<patient> {
public:
    using Protocol = replier<patient>;
    using player::player;
    std::size_t pendingWrite = 0;
};

/// `pendingRead`, the program's own: the messages the player has yet to read -- none. No protocol: what comes stays
/// in the session's input.
class reader : public player<reader> {
public:
    using player::player;
    std::size_t pendingRead = 0;
};

/// A class that names ITSELF by the member type `base_io_t` -- the type its handlers are written against -- and has a
/// `disconnect(int)` of its own: the player leaving the table, with a code.
class leaving : public player<leaving> {
public:
    using base_io_t = leaving;
    using player::player;
    static inline int left        = 0;
    static inline int told        = 0;
    static inline int told_reason = 0;

    void
    disconnect(int code) noexcept {
        left = code;
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++told;
        told_reason = event.reason;
    }
};

/// A class that names itself by the member type `base_io_t` and has a `disconnection_reason()` of its own: why the
/// player last left a table -- 7, always. Its protocol ends it after its answer.
class scored : public player<scored> {
public:
    using base_io_t = scored;
    using Protocol  = closer<scored>;
    using player::player;
    [[nodiscard]] int
    disconnection_reason() const noexcept {
        return 7;
    }
};

/// `connection_id` and `id`, data members of the program's: its numbering of the player's connection, and the player.
class id_fields : public player<id_fields> {
public:
    using Protocol = replier<id_fields>;
    using player::player;
    std::uint64_t connection_id = 42;
    std::uint64_t id            = 777;
};

/// The same two data members in a session its registry is told of (`dispose()`).
struct id_fields_told : quic::client<id_fields_told, registry_of<id_fields_told>> {
    using client::client;
    std::uint64_t connection_id = 42;
    std::uint64_t id            = 777;
};

/// `base_io_t`, the program's own: the type of the sink its handlers write the player's moves to.
class sink_named : public player<sink_named> {
public:
    using base_io_t = std::string;
    using player::player;
};

/// `connection_id` and `id`, the program's own, in a session its registry is told of (`dispose()`).
struct numbered_told : quic::client<numbered_told, registry_of<numbered_told>> {
    using client::client;
    std::uint64_t connection_id = 42;
};
struct identified_told : quic::client<identified_told, registry_of<identified_told>> {
    using client::client;
    std::uint64_t id = 777;
};

/// A session that declares none of those names.
class plain : public player<plain> {
public:
    using player::player;
};

} // namespace program_names_test

namespace qb::io::async::quic {
/// What the registry of a session answers, asked as its own code asks it.
template <typename Session>
struct io_handler_test_peer<program_names_test::host_of<Session>> {
    using registry = io_handler<program_names_test::host_of<Session>, Session>;
    [[nodiscard]] static bool
    nothing_to_hand_over(Session &session) noexcept {
        return registry::qb_registry_::nothing_to_hand_over(session);
    }
};
template <typename Session>
struct io_handler_test_peer<program_names_test::league_host<Session>> {
    using registry = io_handler<program_names_test::league_host<Session>, Session>;
    template <typename Endpoint>
    [[nodiscard]] static std::uint64_t
    epoch_of(Endpoint const &endpoint) noexcept {
        return registry::qb_registry_::epoch_of(endpoint);
    }
};
} // namespace qb::io::async::quic

/**
 * @test A QUIC session whose class declares a `connection_id` of its own is forgotten by its registry when it ends
 * @brief Huly QB-1284: the registry keyed the session its `dispose()` hands back (`disconnected(StreamSession &)`) by
 *        what `connection_id()` answered in the program's class -- 42, its own numbering: the session of connection 5
 *        stayed registered, its stream's place held for good.
 */
TEST(ProgramNames, AQuicSessionWithAConnectionIdOfItsOwnIsForgottenByItsRegistry) {
    program_names_test::expect_its_registry_forgets_it<program_names_test::numbered_told>();
}

/**
 * @test A QUIC session whose class declares an `id` of its own is forgotten by its registry when it ends
 * @brief Huly QB-1284: as `connection_id()` -- the registry looked for stream 777, the player's number.
 */
TEST(ProgramNames, AQuicSessionWithAnIdOfItsOwnIsForgottenByItsRegistry) {
    program_names_test::expect_its_registry_forgets_it<program_names_test::identified_told>();
}

/**
 * @test A QUIC session whose class has data members named `connection_id` and `id` compiles, is served on its stream
 *       and is forgotten by its registry when it ends
 * @brief Huly QB-1284: the registry called `connection_id()` and `id()` on the program's class -- to key the session,
 *        to send its output, to reset or finish its stream --, and a data member under either name is no function:
 *        such a session did not compile. Its ids are its QUIC base's, and so is the `dispose()` that ends it -- one
 *        the class declares too was asked where the ids were not calls.
 */
TEST(ProgramNames, AQuicSessionWithIdsAsDataMembersIsServedOnItsStream) {
    namespace n = program_names_test;
    n::expect_its_registry_forgets_it<n::id_fields_told>();

    n::quic_rig<n::id_fields> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(session->id, 777u) << "the class's own member is not the one its name finds: the case proves nothing";
    EXPECT_EQ(rig.raw->send_stream_data_calls, 1) << "its answer was not handed over";
    EXPECT_EQ(rig.raw->sent_connection_id, 5u);
    EXPECT_EQ(rig.raw->sent_stream_id, 0u);
    EXPECT_TRUE(rig.host.finish_stream_session(*session));
    EXPECT_EQ(rig.raw->fin_calls, 1);
    EXPECT_EQ(rig.raw->sent_stream_id, 0u);
    auto *const registered = rig.host.register_stream_session(5, 8);
    EXPECT_NE(registered, nullptr) << "a registration answered no session";
    EXPECT_EQ(registered, rig.session(8).get());

    rig.data(4, "pi");
    const auto ended = rig.session(4);
    ASSERT_NE(ended, nullptr);
    ended->disconnect();
    rig.raw->reset_reports_close = false; // the stream stays remembered as ended
    EXPECT_FALSE(rig.host.flush_stream_session(*ended));
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(rig.raw->reset_connection_id, 5u);
    EXPECT_EQ(rig.raw->reset_stream_id, 4u);
    EXPECT_TRUE(rig.host.__is_ended_stream__(5, 4));
    EXPECT_EQ(ended->ended, 1) << "the session that ended was not disposed of";
}

/**
 * @test A QUIC session whose class names a `base_io_t` of its own that is no base of it compiles, and ends
 * @brief Huly QB-1284: the registry reached a session's io base -- its `disconnect(int)`, its reason, its protocol --
 *        by the member type `base_io_t` of its class: one of the program's that names another type did not compile.
 */
TEST(ProgramNames, AQuicSessionWhoseClassNamesAnotherBaseIoTypeEndsThroughItsIoBase) {
    namespace n = program_names_test;
    n::quic_rig<n::sink_named> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    session->disconnect();
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(session->ended, 1);
}

/**
 * @test A QUIC session whose class declares an `is_connected()` of its own, which says yes, is ended at its hand-over
 *       once it ended itself
 * @brief Huly QB-1284: the hand-over read `is_connected()` in the program's class -- whether the player is in the
 *        lobby: the session that had ended was handed over as one that goes on, its stream never reset, and it was
 *        never told its end.
 */
TEST(ProgramNames, AQuicSessionWithAnIsConnectedOfItsOwnIsEndedAtItsHandOver) {
    namespace n = program_names_test;
    n::quic_rig<n::in_lobby> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    using peer = qb::io::async::quic::io_handler_test_peer<n::host_of<n::in_lobby>>;
    EXPECT_TRUE(peer::nothing_to_hand_over(*session));
    session->disconnect();
    ASSERT_TRUE(session->is_connected()) << "the class's own is_connected() is not the one its name finds: the case proves nothing";
    EXPECT_FALSE(peer::nothing_to_hand_over(*session)) << "a session that ended was taken for one with nothing to hand over";
    EXPECT_FALSE(rig.host.flush_stream_session(*session)) << "a session that ended went on";
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(session->ended, 1);
}

/**
 * @test A QUIC session whose class declares an `is_disposed()` of its own, which says no, is left alone once disposed
 *       of
 * @brief Huly QB-1284: the registry read `is_disposed()` in the program's class -- whether the player's record was
 *        archived: a session disposed of was taken for a live one, ended again at its hand-over -- kept registered,
 *        where the hand-over forgets one disposed of (QB-1283) --, and kept as taken out when the application let it go.
 */
TEST(ProgramNames, AQuicSessionWithAnIsDisposedOfItsOwnIsLeftAloneOnceDisposedOf) {
    namespace n = program_names_test;
    n::quic_rig<n::archived> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    session->dispose();
    ASSERT_FALSE(session->is_disposed()) << "the class's own is_disposed() is not the one its name finds: the case proves nothing";
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.host.stream_session(5, 0), nullptr) << "a session disposed of was ended again -- kept, its stream reset as an end's";

    rig.data(4, "ping");
    const auto other = rig.session(4);
    ASSERT_NE(other, nullptr);
    other->dispose();
    rig.host.unregisterSession(5, 4);
    EXPECT_EQ(rig.host.__taken_out_count__(), 0u) << "a session disposed of was kept as taken out";
}

/**
 * @test A QUIC session whose class hides qb's `is_disposed()` by one of its own with an argument is ended at its
 *       hand-over once it ended itself
 * @brief Huly QB-1284: the registry asked the program's class whether `is_disposed()` is a call: not there, the
 *        session was taken for one the registry cannot end -- its stream never reset, the session never disposed of.
 */
TEST(ProgramNames, AQuicSessionThatHidesIsDisposedIsEndedAtItsHandOver) {
    namespace n = program_names_test;
    n::quic_rig<n::inventory> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    using peer = qb::io::async::quic::io_handler_test_peer<n::host_of<n::inventory>>;
    EXPECT_TRUE(peer::nothing_to_hand_over(*session)) << "a connected session with nothing queued was handed over in full";
    session->disconnect();
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(session->ended, 1);
}

/**
 * @test A QUIC session whose class declares a `dispose(int)` of its own is disposed of by qb's when it ends, and when its
 *       creation hook throws
 * @brief Huly QB-1284: the registry called `dispose()` on the program's class -- which releases the player's resources:
 *        the session that ended, or that its server's hook refused, was never disposed of, never told its end.
 */
TEST(ProgramNames, AQuicSessionWithADisposeOfItsOwnIsDisposedOfByQbs) {
    namespace n            = program_names_test;
    n::releasing::released = 0;
    n::releasing::told     = 0;
    {
        n::quic_rig<n::releasing> rig;
        rig.data(0, "ping");
        const auto session = rig.session(0);
        ASSERT_NE(session, nullptr);
        session->disconnect();
        EXPECT_FALSE(rig.host.flush_stream_session(*session));
        EXPECT_EQ(rig.raw->reset_stream_calls, 1);
        EXPECT_EQ(n::releasing::told, 1) << "the session that ended was not disposed of";
        EXPECT_EQ(n::releasing::released, 0) << "the class's own dispose() was called in place of qb's";
    }
    n::releasing::released    = 0;
    n::releasing::told        = 0;
    n::releasing::told_reason = 0;
    {
        n::quic_rig<n::releasing, n::refusing_host> rig;
        rig.data(0, "ping");
        EXPECT_EQ(rig.session(0), nullptr);
        EXPECT_EQ(n::releasing::told, 1) << "the session the hook refused was not disposed of";
        EXPECT_EQ(n::releasing::told_reason, static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
        EXPECT_EQ(n::releasing::released, 0) << "the class's own dispose() was called in place of qb's";
    }
}

/**
 * @test A QUIC session whose class hides qb's `dispose()` by one of its own with an argument is ended at its hand-over
 * @brief Huly QB-1284: the registry asked the program's class whether `dispose()` is a call -- the player throwing an
 *        item away takes one: not there, the session was taken for one the registry cannot end, and handed over in
 *        full where it had nothing to hand over.
 */
TEST(ProgramNames, AQuicSessionThatHidesDisposeIsEndedAtItsHandOver) {
    namespace n = program_names_test;
    n::quic_rig<n::littering> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    using peer = qb::io::async::quic::io_handler_test_peer<n::host_of<n::littering>>;
    EXPECT_TRUE(peer::nothing_to_hand_over(*session)) << "a connected session with nothing queued was handed over in full";
    session->disconnect();
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(session->ended, 1);
    EXPECT_TRUE(session->thrown.empty());
}

/**
 * @test A QUIC session whose class hides qb's `out()` by one of its own with an argument has its answer sent
 * @brief Huly QB-1284: the hand-over asked the program's class whether `out()` is a call -- the player's console takes
 *        a line: not there, the output was never handed over, nor its end told.
 */
TEST(ProgramNames, AQuicSessionThatHidesOutHasItsAnswerSent) {
    namespace n = program_names_test;
    n::quic_rig<n::console> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(rig.raw->send_stream_data_calls, 1) << "its answer was not handed over";
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
    using peer = qb::io::async::quic::io_handler_test_peer<n::host_of<n::console>>;
    EXPECT_TRUE(peer::nothing_to_hand_over(*session)) << "a connected session with nothing queued was handed over in full";
    EXPECT_TRUE(session->lines.empty());
}

/**
 * @test A QUIC session whose class hides qb's `append()`, or hides qb's `process()`, is fed what its stream
 *       brings
 * @brief Huly QB-1284: the feed called `append()` and `process()` on the program's class: one of its own taking the same
 *        argument -- the player's chronicle -- took the data in place of the session's input, and one hiding qb's --
 *        the player's turn -- left the data unfed. Either way the protocol never read it, and never answered.
 */
TEST(ProgramNames, AQuicSessionWithAnAppendOrAProcessOfItsOwnIsFedWhatItsStreamBrings) {
    namespace n = program_names_test;
    {
        n::quic_rig<n::chronicler> rig;
        rig.data(0, "ping");
        const auto session = rig.session(0);
        ASSERT_NE(session, nullptr);
        EXPECT_EQ(rig.raw->send_stream_data_calls, 1) << "its protocol was not fed: no answer";
        EXPECT_TRUE(session->chronicle.empty()) << "the data went to the class's own append()";
    }
    {
        n::quic_rig<n::planner> rig;
        rig.data(0, "ping");
        const auto session = rig.session(0);
        ASSERT_NE(session, nullptr);
        EXPECT_EQ(rig.raw->send_stream_data_calls, 1) << "its protocol was not fed: no answer";
        EXPECT_EQ(session->turns, 0);
    }
}

/**
 * @test A QUIC session whose class declares a `pendingWrite` of its own, which says none, has its answer sent
 * @brief Huly QB-1284: the hand-over read the size of the output in the program's class -- the player's moves to make:
 *        an answer queued at its data event was taken for nothing to hand over, and never sent.
 */
TEST(ProgramNames, AQuicSessionWithAPendingWriteOfItsOwnHasItsAnswerSent) {
    namespace n = program_names_test;
    n::quic_rig<n::patient> rig;
    rig.data(0, "ping");
    ASSERT_NE(rig.session(0), nullptr);
    EXPECT_EQ(rig.raw->send_stream_data_calls, 1) << "its answer was not handed over";
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
}

/**
 * @test A QUIC session whose class declares an `id` of its own is served on its stream
 * @brief Huly QB-1284: the registry read `id()` in the program's class -- the player's number, 777 -- to send the
 *        session's output, to finish its stream, to reset it and to remember it ended: each went to stream 777.
 */
TEST(ProgramNames, AQuicSessionWithAnIdOfItsOwnIsServedOnItsStream) {
    namespace n = program_names_test;
    n::quic_rig<n::numbered_player> rig;
    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(session->id, 777u) << "the class's own id is not the one its name finds: the case proves nothing";
    EXPECT_EQ(rig.raw->send_stream_data_calls, 1);
    EXPECT_EQ(rig.raw->sent_stream_id, 0u) << "its answer was sent on another stream";
    EXPECT_TRUE(rig.host.finish_stream_session(*session));
    EXPECT_EQ(rig.raw->fin_calls, 1);
    EXPECT_EQ(rig.raw->sent_stream_id, 0u) << "its FIN was sent on another stream";

    rig.data(4, "pi");
    const auto ended = rig.session(4);
    ASSERT_NE(ended, nullptr);
    ended->disconnect();
    rig.raw->reset_reports_close = false; // the stream stays remembered as ended
    EXPECT_FALSE(rig.host.flush_stream_session(*ended));
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(rig.raw->reset_stream_id, 4u) << "another stream was reset";
    EXPECT_TRUE(rig.host.__is_ended_stream__(5, 4));
    EXPECT_FALSE(rig.host.__is_ended_stream__(5, 777)) << "another stream was remembered as ended";
}

/**
 * @test A QUIC session whose class declares a `connection_id` of its own is registered, served and ended on its
 *       connection
 * @brief Huly QB-1284: the registry read `connection_id()` in the program's class -- the player's room, 42 -- to look
 *        the session up (a registration answered no session), to reset its stream and remember it ended, to send its
 *        FIN, and to find it taken out: its stream, left whole after its FIN, was reset.
 */
TEST(ProgramNames, AQuicSessionWithAConnectionIdOfItsOwnIsServedOnItsConnection) {
    namespace n = program_names_test;
    n::quic_rig<n::roomed> rig;
    auto *const            registered = rig.host.register_stream_session(5, 8);
    EXPECT_NE(registered, nullptr) << "a registration answered no session";
    EXPECT_EQ(registered, rig.session(8).get());

    rig.data(0, "ping");
    const auto session = rig.session(0);
    ASSERT_NE(session, nullptr);
    ASSERT_EQ(session->connection_id, 42u) << "the class's own connection_id is not the one its name finds: the case proves nothing";
    session->disconnect();
    rig.raw->reset_reports_close = false; // the stream stays remembered as ended
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(rig.raw->reset_connection_id, 5u) << "a stream of another connection was reset";
    EXPECT_TRUE(rig.host.__is_ended_stream__(5, 0));
    EXPECT_FALSE(rig.host.__is_ended_stream__(42, 0)) << "a stream of another connection was remembered as ended";
    rig.raw->reset_reports_close = true;

    rig.data(4, "ping");
    auto taken = rig.session(4);
    ASSERT_NE(taken, nullptr);
    rig.host.unregisterSession(5, 4);
    ASSERT_EQ(rig.host.__taken_out_count__(), 1u);
    EXPECT_TRUE(rig.host.finish_stream_session(*taken));
    EXPECT_EQ(rig.raw->sent_connection_id, 5u) << "its FIN was sent on another connection";
    taken.reset(); // dropped by its holder after its FIN: the stream it leaves is finished
    rig.host.poll();
    EXPECT_EQ(rig.host.__taken_out_count__(), 0u);
    EXPECT_EQ(rig.raw->reset_stream_calls, 1) << "the stream a taken-out session finished was reset when it was let go";
}

/**
 * @test A QUIC session whose class declares a `pendingRead` of its own, which says none, has what its input holds
 *       given back when no one will read it
 * @brief Huly QB-1284: the registry read the size of the input in the program's class -- the player's messages to read:
 *        what a read left in the input was given back to the peer's credit as read at once, and given back by no one
 *        when its stream closed, its session ended, was let go after being taken out, or was disposed of outside its
 *        end.
 */
TEST(ProgramNames, AQuicSessionWithAPendingReadOfItsOwnHasItsInputGivenBack) {
    namespace n = program_names_test;
    n::quic_rig<n::reader> rig;
    auto                  &raw     = *rig.raw;
    const auto             credits = [&raw] {
        return raw.extended_bytes;
    };
    std::uint64_t before = credits();
    rig.data(0, "ping");
    ASSERT_NE(rig.session(0), nullptr);
    EXPECT_EQ(credits() - before, 0u) << "what the input holds unread was given back as read";
    before = credits();
    rig.closed(0); // forgotten with its input
    EXPECT_EQ(credits() - before, 4u) << "the input of a session its stream's close forgot was not given back";

    rig.data(4, "ping");
    const auto ended = rig.session(4);
    ASSERT_NE(ended, nullptr);
    ended->disconnect();
    before = credits();
    EXPECT_FALSE(rig.host.flush_stream_session(*ended)); // ended with its input
    EXPECT_EQ(credits() - before, 4u) << "the input of a session that ended was not given back";

    rig.data(8, "ping");
    auto dropped = rig.session(8);
    ASSERT_NE(dropped, nullptr);
    rig.host.unregisterSession(5, 8);
    before = credits();
    dropped.reset(); // let go with its input, its stream unended
    rig.host.poll();
    EXPECT_EQ(credits() - before, 4u) << "the input of a taken-out session let go was not given back";

    rig.data(12, "ping");
    const auto held = rig.session(12);
    ASSERT_NE(held, nullptr);
    rig.host.unregisterSession(5, 12);
    before = credits();
    rig.closed(12); // its stream closed whole while it is held taken out
    EXPECT_EQ(credits() - before, 4u) << "the input of a taken-out session whose stream closed was not given back";

    rig.data(16, "ping");
    const auto disposed = rig.session(16);
    ASSERT_NE(disposed, nullptr);
    disposed->dispose(); // outside its end: settled at its stream's next data
    before = credits();
    rig.data(16, "more");
    EXPECT_EQ(credits() - before, 8u) << "the input of a session disposed of outside its end was not given back";
}

/**
 * @test A QUIC session whose class names itself `base_io_t` and declares a `disconnect(int)` of its own is ended by its
 *       io base when its server's hook throws
 * @brief Huly QB-1284: the registry reached the session's io base by the member type `base_io_t` of its class -- the
 *        class itself, the type its handlers are written against: the end a throwing hook makes called the program's
 *        `disconnect(int)` -- the player leaving the table --, and the session was told its end with no reason.
 */
TEST(ProgramNames, AQuicSessionThatNamesItselfItsBaseIoTypeIsEndedByItsIoBase) {
    namespace n             = program_names_test;
    n::leaving::left        = 0;
    n::leaving::told        = 0;
    n::leaving::told_reason = 0;
    n::quic_rig<n::leaving, n::refusing_host> rig;
    rig.data(0, "ping");
    EXPECT_EQ(rig.session(0), nullptr);
    EXPECT_EQ(n::leaving::told, 1);
    EXPECT_EQ(n::leaving::told_reason, static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
    EXPECT_EQ(n::leaving::left, 0) << "the class's own disconnect(int) was called in place of its io base's";
}

/**
 * @test A QUIC session whose class names itself `base_io_t` and declares a `disconnection_reason()` of its own is
 *       delivered and finished when its protocol ends it
 * @brief Huly QB-1284: the registry read the session's reason through the member type `base_io_t` of its class -- the
 *        class itself, whose `disconnection_reason()` is why the player last left a table: a session its own protocol
 *        ended was taken for one ended by another reason, its stream never finished.
 */
TEST(ProgramNames, AQuicSessionThatNamesItselfItsBaseIoTypeIsFinishedWhenItsProtocolEndsIt) {
    namespace n = program_names_test;
    n::quic_rig<n::scored> rig;
    rig.data(0, "ping");
    EXPECT_EQ(rig.raw->send_stream_data_calls, 2) << "its answer, then its FIN";
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
    EXPECT_TRUE(rig.raw->sent_stream_fin);
    EXPECT_EQ(rig.raw->fin_calls, 1) << "the stream of a session its protocol ended was not finished";
    EXPECT_EQ(rig.raw->reset_stream_calls, 0);
}

/**
 * @test The transport epoch a QUIC registry reads is its endpoint's, whatever `transport_epoch()` the server's class
 *       declares
 * @brief Huly QB-1284: the registration read `transport_epoch()` in the program's server class -- the season of its
 *        league: an epoch that never moves, which tells nothing of the transport a creation hook ended.
 */
TEST(ProgramNames, TheTransportEpochAQuicRegistryReadsIsItsEndpoints) {
    namespace n = program_names_test;
    n::quic_rig<n::plain, n::league_host> rig;
    using peer = qb::io::async::quic::io_handler_test_peer<n::league_host<n::plain>>;
    ASSERT_EQ(rig.host.transport_epoch(), 2026u) << "the class's own transport_epoch() is not the one its name finds: the case proves nothing";
    EXPECT_EQ(peer::epoch_of(rig.host), static_cast<qb::io::async::quic::endpoint &>(rig.host).transport_epoch());
    rig.host.set_backend(n::fake_backend(rig.raw)); // the epoch moves
    EXPECT_EQ(peer::epoch_of(rig.host), static_cast<qb::io::async::quic::endpoint &>(rig.host).transport_epoch());
}

namespace program_names_test::detail {

struct inherited : quic::io_handler<inherited, plain> {};
struct hidden : quic::io_handler<hidden, plain> {
    void disconnected(std::uint64_t, std::uint64_t);
};
struct overloaded : quic::io_handler<overloaded, plain> {
    using io_handler::disconnected;
    void disconnected();
};
struct replaced : quic::io_handler<replaced, plain> {
    using io_handler::disconnected;
    void disconnected(std::uint64_t, std::uint64_t);
};
struct private_handler : quic::io_handler<private_handler, plain> {
private:
    void disconnected(std::uint64_t, std::uint64_t);
};
struct generic_handler : quic::io_handler<generic_handler, plain> {
    template <typename T>
    void disconnected(T, T);
};
struct data_handler : quic::io_handler<data_handler, plain> {
    int disconnected = 0;
};
struct virtual_handler : quic::io_handler<virtual_handler, plain> {
    using io_handler::disconnected;
    virtual void disconnected(std::uint64_t, std::uint64_t);
};
static_assert(quic::detail::forwards_disconnection<virtual_handler, virtual_handler::io_handler>);
static_assert(!quic::detail::forwards_disconnection<inherited, inherited::io_handler>);
static_assert(quic::detail::forwards_disconnection<hidden, hidden::io_handler>);
static_assert(!quic::detail::forwards_disconnection<overloaded, overloaded::io_handler>);
static_assert(quic::detail::forwards_disconnection<replaced, replaced::io_handler>);
static_assert(quic::detail::forwards_disconnection<private_handler, private_handler::io_handler>);
static_assert(quic::detail::forwards_disconnection<generic_handler, generic_handler::io_handler>);
static_assert(quic::detail::forwards_disconnection<data_handler, data_handler::io_handler>);

struct owner;
struct served : quic::client<served, owner> {
    served *operator&() = delete;
    using client::client;
};
struct owner : quic::io_handler<owner, served> {
    int                                calls   = 0;
    bool                               replace = false;
    std::function<void(std::uint64_t)> before_forward;
    void
    disconnected(std::uint64_t c, std::uint64_t s) {
        ++calls;
        if (std::exchange(replace, false)) {
            unregisterSession(c, s);
            EXPECT_NE(registerSession(c, s), nullptr);
        }
        if (before_forward)
            before_forward(s);
        io_handler::disconnected(c, s);
    }
};

TEST(ProgramNames, ForwardingTheTwoIdsForgetsOnlyTheSessionThatCalled) {
    owner registry;
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    const auto old = registry.session_handle(5, 4);
    registry.unregisterSession(5, 4);
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    const auto current = registry.session_handle(5, 4);
    old->dispose();
    EXPECT_EQ(registry.calls, 1);
    ASSERT_EQ(registry.session_handle(5, 4), current);
    registry.replace = true;
    current->dispose();
    const auto last = registry.session_handle(5, 4);
    ASSERT_TRUE(last);
    EXPECT_NE(last, current);
    last->dispose();
    EXPECT_EQ(registry.calls, 3);
    EXPECT_EQ(registry.session_count(), 0u);
}

/// A server of a 3.3.0 program: the id forms of its registry, and a one-argument `disconnected()` of its own, which its
/// handlers call to end a user's session.
struct own_disconnect_server;
struct own_disconnect_session : quic::client<own_disconnect_session, own_disconnect_server> {
    using client::client;
};
struct own_disconnect_server : quic::io_handler<own_disconnect_server, own_disconnect_session> {
    using io_handler::disconnected; // the two id forms
    int own = 0;
    void
    disconnected(own_disconnect_session &) {
        ++own;
    }
};

/**
 * @test A QUIC server whose class declares a one-argument `disconnected()` of its own still forgets a session disposed
 *       of, and its own function is not called
 * @brief Huly QB-1284: dispose() asked the program's server class for the registry's object form: the program's own
 *        one-argument function was called in its place, and the registry kept the session for good (3.3.0 called the id
 *        forms: the registry held none, the program's own was called none).
 */
TEST(ProgramNames, AQuicServerWithADisconnectedOfItsOwnStillForgetsASessionDisposedOf) {
    own_disconnect_server server;
    ASSERT_NE(server.registerSession(1, 4), nullptr);
    server.session_handle(1, 4)->dispose();
    EXPECT_EQ(server.session_count(), 0u) << "the registry kept a session disposed of";
    EXPECT_EQ(server.own, 0) << "the program's own disconnected() was called by qb";
}

TEST(ProgramNames, NestedDisposalRestoresTheOuterCaller) {
    owner registry;
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    ASSERT_NE(registry.registerSession(5, 8), nullptr);
    const auto outer        = registry.session_handle(5, 4);
    const auto inner        = registry.session_handle(5, 8);
    registry.replace        = true;
    registry.before_forward = [&](std::uint64_t id) {
        if (id == 4)
            inner->dispose();
    };
    outer->dispose();
    EXPECT_EQ(registry.calls, 2);
    EXPECT_EQ(registry.session_handle(5, 8), nullptr);
    ASSERT_NE(registry.session_handle(5, 4), nullptr);
    EXPECT_NE(registry.session_handle(5, 4), outer);
}

TEST(ProgramNames, ThrowingDisconnectionRestoresTheCaller) {
    owner registry;
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    const auto first        = registry.session_handle(5, 4);
    registry.replace        = true;
    registry.before_forward = [](std::uint64_t) {
        throw std::runtime_error("disconnected");
    };
    EXPECT_NO_THROW(first->dispose()); // contained: the registry forgets the session that ended (Huly QB-1352)
    const auto successor = registry.session_handle(5, 4);
    ASSERT_NE(successor, nullptr) << "the session registered in its place was let go for it";
    EXPECT_NE(successor, first);
    registry.unregisterSession(5, 4);
    EXPECT_EQ(registry.session_count(), 0u);
}

/// The registry's forms kept beside the class's own: a session's end goes through the object form, which calls it.
struct wide_owner;
struct wide_served : quic::client<wide_served, wide_owner> {
    using client::client;
};
struct wide_owner : quic::io_handler<wide_owner, wide_served> {
    using io_handler::disconnected;
    int                                calls = 0;
    std::function<void(std::uint64_t)> before_forward;
    void
    disconnected(std::uint64_t c, std::uint64_t s) {
        ++calls;
        if (auto const run = before_forward) // a copy: it may end this registry
            run(s);
        io_handler::disconnected(c, s);
    }
};

/**
 * @test A stream session leaves its registry when the server's own `disconnected()` throws
 * @brief Huly QB-1352: that code runs before the registry's form it calls. Its exception is contained, and the registry
 *        forgets the session that ended -- it alone --, whether the class hides the registry's forms or keeps them.
 */
template <typename Owner>
void
a_disconnected_that_throws_keeps_no_session() {
    Owner registry;
    registry.before_forward = [](std::uint64_t) {
        throw std::runtime_error("disconnected");
    };
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    ASSERT_NE(registry.registerSession(5, 8), nullptr);
    EXPECT_NO_THROW(registry.session_handle(5, 4)->dispose());
    EXPECT_EQ(registry.calls, 1);
    EXPECT_EQ(registry.session_handle(5, 4), nullptr) << "the session that ended is still registered";
    EXPECT_EQ(registry.session_count(), 1u);
    EXPECT_NO_THROW(registry.session_handle(5, 8)->dispose());
    EXPECT_EQ(registry.session_count(), 0u);
}
TEST(ProgramNames, AQuicSessionLeavesItsRegistryWhenTheServersOwnDisconnectedThrows) {
    a_disconnected_that_throws_keeps_no_session<owner>();
    a_disconnected_that_throws_keeps_no_session<wide_owner>();
}

/// The registry ended by that code, then the throw: nothing of it is read (AddressSanitizer sees a read of it).
TEST(ProgramNames, AQuicRegistryThatEndsInItsOwnDisconnectedThenThrowsIsReadNoMore) {
    auto *registry = new wide_owner;
    ASSERT_NE(registry->registerSession(5, 4), nullptr);
    ASSERT_NE(registry->registerSession(5, 8), nullptr);
    registry->before_forward = [&registry](std::uint64_t) {
        delete std::exchange(registry, nullptr);
        throw std::runtime_error("disconnected");
    };
    const auto held = registry->session_handle(5, 4);
    EXPECT_NO_THROW(held->dispose());
    EXPECT_EQ(registry, nullptr);
}

/// A server of the program's own, on no registry of qb's: its exception is contained too.
struct throws_when_told {
    int told = 0;
    void
    disconnected(std::uint64_t, std::uint64_t) {
        ++told;
        throw std::runtime_error("disconnected");
    }
    void
    disconnected(std::uint64_t) {
        ++told;
        throw std::runtime_error("disconnected");
    }
};
struct served_by_ids : quic::client<served_by_ids, throws_when_told> {
    using client::client;
};
TEST(ProgramNames, AServerToldByIdsThatThrowsIsContained) {
    throws_when_told server;
    served_by_ids    session{server, 9};
    session.assign_connection_id(5);
    EXPECT_NO_THROW(session.dispose());
    EXPECT_EQ(server.told, 1);
}

/// The same told by one id: its session is the program's too, on the buffered base alone, and knows no connection.
struct served_by_one_id : async::buffered_io<served_by_one_id> {
    static constexpr bool has_server = true;

    explicit served_by_one_id(throws_when_told &server)
        : _server(server) {}

    [[nodiscard]] throws_when_told &
    server() noexcept {
        return _server;
    }
    [[nodiscard]] std::uint64_t
    id() const noexcept {
        return 9;
    }

private:
    throws_when_told &_server;
};
TEST(ProgramNames, AServerToldByOneIdThatThrowsIsContained) {
    throws_when_told server;
    served_by_one_id session{server};
    EXPECT_NO_THROW(session.dispose());
    EXPECT_EQ(server.told, 1);
}

TEST(ProgramNames, DisposalChecksTheRegistryAsWellAsTheKey) {
    owner registry;
    owner other;
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    ASSERT_NE(other.registerSession(5, 4), nullptr);
    registry.before_forward = [&](std::uint64_t id) {
        other.unregisterSession(5, id);
    };
    registry.session_handle(5, 4)->dispose();
    EXPECT_EQ(other.session_count(), 0u);
    EXPECT_EQ(registry.session_count(), 0u);
}

TEST(ProgramNames, DisposalIsLocalToTheCallingThread) {
    owner registry;
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    bool empty_before       = false;
    bool own_caller         = false;
    bool empty_after        = false;
    registry.replace        = true;
    registry.before_forward = [&](std::uint64_t) {
        const auto replacement = registry.session_handle(5, 4);
        ASSERT_NE(replacement, nullptr);
        registry.unregisterSession(5, 4);
        EXPECT_EQ(registry.session_handle(5, 4), replacement);
        // The outer thread waits throughout the inner disposal, even with a shared record.
        std::thread worker([&] {
            owner other;
            if (!other.registerSession(5, 4))
                return;
            const auto inner = other.session_handle(5, 4);
            other.unregisterSession(5, 4);
            empty_before = other.session_count() == 0;
            if (!other.registerSession(5, 4))
                return;
            inner->dispose();
            own_caller = other.session_count() == 1;
            other.unregisterSession(5, 4);
            empty_after = other.session_count() == 0;
        });
        worker.join();
        registry.unregisterSession(5, 4);
        EXPECT_EQ(registry.session_handle(5, 4), replacement);
    };
    registry.session_handle(5, 4)->dispose();
    EXPECT_TRUE(empty_before);
    EXPECT_TRUE(own_caller);
    EXPECT_TRUE(empty_after);
}

struct direct : quic::detail::session_base<direct> {
    using session_base::session_base;
    using base_io_t        = std::string;
    unsigned id            = 777;
    unsigned connection_id = 42;
};
TEST(ProgramNames, ASessionOnTheStreamBaseAloneHasOneKey) {
    quic_rig<direct> rig;
    auto            *registered = rig.host.registerSession(5, 4);
    const auto       held       = rig.session(4);
    ASSERT_TRUE(held);
    EXPECT_EQ(registered, held.get());
    held->publish("ok", std::size_t{2});
    EXPECT_TRUE(rig.host.flush_stream_session(*held));
    EXPECT_EQ(rig.raw->sent_stream_id, 4u);
    EXPECT_EQ(rig.raw->sent_connection_id, 5u);
}

template <class Session>
struct credit_host : quic::server<credit_host<Session>, Session> {
    using quic::server<credit_host<Session>, Session>::server;
    std::uint64_t lost = 0;
    void
    extend_stream_credit(std::uint64_t, std::uint64_t, std::uint64_t n) {
        lost += n;
    }
};

TEST(ProgramNames, ReplacementReturnsTheOldInputThroughTheEndpointOnce) {
    quic_rig<plain, credit_host> rig;
    rig.data(4, "ping");
    const auto old = rig.session(4);
    ASSERT_TRUE(old);
    rig.host.unregisterSession(5, 4);
    ASSERT_NE(rig.host.registerSession(5, 4), nullptr);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    EXPECT_EQ(rig.host.lost, 0u);
    old->dispose();
    rig.closed(4);
    EXPECT_EQ(rig.raw->extend_stream_credit_calls, 1);
}

struct during_read : player<during_read> {
    void
    on(async::event::pending_read &&) {
        dispose();
    }
};

TEST(ProgramNames, AWholeCloseSettlesOnlyInputStillOwed) {
    quic_rig<plain> rig;
    rig.data(4, "ping");
    auto s = rig.session(4);
    ASSERT_TRUE(s);
    s->dispose();
    rig.closed(4);
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    rig.data(8, "ping");
    s = rig.session(8);
    ASSERT_TRUE(s);
    s->disconnect();
    EXPECT_FALSE(rig.host.flush_stream_session(*s));
    EXPECT_EQ(rig.raw->extended_bytes, 8u);
    rig.closed(8);
    EXPECT_EQ(rig.raw->extended_bytes, 8u);
    quic_rig<during_read> reading;
    reading.data(4, "ping");
    EXPECT_EQ(reading.raw->extended_bytes, 4u);
    reading.closed(4);
    EXPECT_EQ(reading.raw->extended_bytes, 4u);
    reading.data(8, "ping");
    reading.data(8, "more");
    reading.closed(8);
    EXPECT_EQ(reading.raw->extended_bytes, 12u);
}

TEST(ProgramNames, FinishingADisposedSessionReturnsItsUnreadInputOnce) {
    quic_rig<plain> rig;
    rig.data(4, "ping");
    const auto session = rig.session(4);
    ASSERT_TRUE(session);
    session->dispose();
    EXPECT_FALSE(rig.host.finish_stream_session(*session));
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->extend_stream_credit_calls, 1);
    rig.data(4, "more");
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 8u);
}

TEST(ProgramNames, FinishingADisposedSessionLeavesTakenOutCreditToTheRegistry) {
    quic_rig<plain> rig;
    rig.data(4, "ping");
    const auto session = rig.session(4);
    ASSERT_TRUE(session);
    rig.host.unregisterSession(5, 4);
    session->dispose();
    EXPECT_FALSE(rig.host.finish_stream_session(*session));
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
}

struct rearmed : player<rearmed> {
    void
    restart() {
        flush(pendingRead());
        reset_buffered_io_state();
    }
};

TEST(ProgramNames, RearmingTheInputAlsoRearmsItsCredit) {
    quic_rig<rearmed> rig;
    rig.data(4, "ping");
    const auto session = rig.session(4);
    ASSERT_TRUE(session);
    session->dispose();
    EXPECT_FALSE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    session->restart();
    rig.data(4, "ab");
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 6u);
}

struct finishing_client : quic::client<finishing_client, host_of<finishing_client>> {
    using client::client;
    void
    on(async::event::disconnected &&) {
        EXPECT_FALSE(server().finish_stream_session(*this));
    }
};

TEST(ProgramNames, ServerNotificationSkipsInputCreditedDuringDisposal) {
    quic_rig<finishing_client> rig;
    rig.data(4, "ping");
    const auto session = rig.session(4);
    ASSERT_TRUE(session);
    session->dispose();
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    rig.host.poll();
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
}

struct in_eos : player<in_eos> {
    void
    on(async::event::eos &&) {
        dispose();
    }
};

TEST(ProgramNames, DisposalInEosReturnsUnreadInputBeforeClose) {
    quic_rig<in_eos> rig;
    rig.data(4, "ping");
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
}

struct nested_read : player<nested_read> {
    std::function<void()> more;
    void
    on(async::event::pending_read &&) {
        dispose();
        more();
    }
};

template <typename Session>
struct feeding_host : quic::server<feeding_host<Session>, Session> {
    using quic::server<feeding_host<Session>, Session>::server;
    void
    more() {
        EXPECT_FALSE(this->__admit_stream_data__(*this, {5, 4, "more", false}, true));
    }
};

TEST(ProgramNames, DataDuringDisposalLeavesTheActiveReadItsCredit) {
    quic_rig<nested_read, feeding_host> rig;
    auto                               *session = rig.host.registerSession(5, 4);
    ASSERT_NE(session, nullptr);
    session->more = [&] {
        EXPECT_FALSE(rig.host.finish_stream_session(*session));
        EXPECT_EQ(rig.raw->extended_bytes, 0u);
        rig.host.more();
    };
    rig.data(4, "ping");
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 8u);
}
} // namespace program_names_test::detail

namespace program_names_test::detail {
int
key_of(int n) {
    return n;
}
int
session_part(int n) {
    return n;
}
struct enclosing : quic::io_handler<enclosing, plain> {
    int
    value() {
        return key_of(1) + session_part(2);
    }
};
struct other_base {
    int
    key_of(int n) {
        return n;
    }
    int
    session_part(int n) {
        return n;
    }
};
struct sibling
    : quic::io_handler<sibling, plain>
    , other_base {
    int
    value() {
        return key_of(1) + session_part(2);
    }
};
struct named : player<named> {
    int
    value() {
        return session_part(2);
    }
};
TEST(ProgramNames, RegistryAndSessionLeaveEnclosingAndInheritedNamesVisible) {
    EXPECT_EQ(enclosing{}.value(), 3);
    EXPECT_EQ(sibling{}.value(), 3);
    EXPECT_EQ(named{}.value(), 2);
}

template <class Session>
struct numbered_host : quic::server<numbered_host<Session>, Session> {
    using quic::server<numbered_host<Session>, Session>::server;
    int            extend_stream_credit = 0;
    numbered_host *operator&()          = delete;
};
struct numbered : quic::client<numbered, numbered_host<numbered>> {
    using client::client;
    numbered       *operator&()       = delete;
    numbered const *operator&() const = delete;
    void
    on(async::event::eos &&) {
        ++notifications;
    }
    int notifications = 0;
};
TEST(ProgramNames, TheRegistryUsesTheRealAddressesAndCreditWindow) {
    quic_rig<numbered, numbered_host> rig;
    numbered                          unregistered{rig.host};
    EXPECT_EQ(std::addressof(unregistered.server()), std::addressof(rig.host));
    rig.data(4, "ping");
    const auto old = rig.session(4);
    ASSERT_TRUE(old);
    rig.host.unregisterSession(5, 4);
    ASSERT_NE(rig.host.registerSession(5, 4), nullptr);
    EXPECT_EQ(rig.raw->extended_connection_id, 5u);
    EXPECT_EQ(rig.raw->extended_stream_id, 4u);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    old->dispose();
    auto current = rig.session(4);
    ASSERT_TRUE(current);
    current->publish("ok", std::size_t{2});
    const auto before = current->notifications;
    EXPECT_TRUE(rig.host.finish_stream_session(*current));
    EXPECT_EQ(current->notifications, before + 1);
    current->dispose();
    EXPECT_FALSE(rig.session(4));
    EXPECT_EQ(rig.raw->extend_stream_credit_calls, 1);
}

struct unrelated_owner : player<unrelated_owner> {
    using Protocol = replier<unrelated_owner>;
    unsigned
    shared() {
        return 1;
    }
    unsigned
    shared_from_this() {
        return 2;
    }
};
struct unrelated_share : player<unrelated_share> {
    using Protocol = replier<unrelated_share>;
    unsigned
    shared() {
        return 1;
    }
};
TEST(ProgramNames, OnlyAnOwnerCanKeepTheSessionAlive) {
    quic_rig<unrelated_owner> first;
    first.data(4, "ping");
    EXPECT_EQ(first.raw->sent_stream_bytes, 4u);
    quic_rig<unrelated_share> second;
    second.data(4, "ping");
    EXPECT_EQ(second.raw->sent_stream_bytes, 4u);
}
} // namespace program_names_test::detail

namespace program_names_test::detail {
struct item {
    int         value             = 7;
    item       *operator&()       = delete;
    item const *operator&() const = delete;
    using id_type                 = unsigned;
    using id_handler_type         = unsigned;
    unsigned
    getID() const {
        return 1;
    }
    unsigned
    id() const {
        return 2;
    }
    void
    on(item &) {}
    void
    operator()(async::detail::suspension_view const &) {}
};

async::generator<item>
items() {
    co_yield item{};
}

TEST(ProgramNames, StoredValuesUseTheirRealAddresses) {
    item                     data;
    qb::allocator::pipe<int> pipe;
    EXPECT_EQ(pipe.recycle(data).value, 7);
    EXPECT_EQ(pipe.recycle(data, 1).value, 7);
    EXPECT_EQ(pipe.recycle_back(data).value, 7);
    EXPECT_EQ(pipe.recycle_back(data, 1).value, 7);
    qb::allocator::segment_pool<int, 64>   pool;
    qb::allocator::segmented_pipe<int, 64> segments{pool};
    EXPECT_EQ(segments.recycle_back(data, 1).value, 7);
    qb::ring_buffer<item, 2> ring;
    ring.push_back(data);
    EXPECT_EQ(ring.begin()->value, 7);
    qb::growable_ring<item> growing;
    growing.push_back(data);
    EXPECT_EQ(growing.begin()->value, 7);
    qb::expected<item, int> result{data};
    EXPECT_EQ(result->value, 7);
    EXPECT_EQ(std::as_const(result)->value, 7);
    auto values = items();
    EXPECT_EQ(values.begin()->value, 7);
    struct engine : std::mt19937 {
        engine *operator&() = delete;
    };
    engine                                     random;
    uuids::basic_uuid_random_generator<engine> generate{std::addressof(random)};
    EXPECT_FALSE(generate().is_nil());
}

TEST(ProgramNames, RouterSubscriptionsUseTheHandlersRealAddress) {
    item                         data;
    qb::router::semh<item, item> typed;
    typed.subscribe(data);
    qb::router::semh<item> erased;
    erased.subscribe(data);
    qb::router::memh<item> router;
    router.dispose(data);
    qb::router::internal::key_table<unsigned short, item> table;
    table.insert_or_assign(1, data);
    ASSERT_EQ(table.find(1)->value, 7);
    qb::router::internal::key_table<unsigned, item> sparse;
    sparse.insert_or_assign(1, data);
    ASSERT_EQ(sparse.find(1)->value, 7);
}

async::task<void>
send_items(async::channel<item> &ch) {
    co_await ch.send(item{});
    (void) co_await ch.send_for(item{}, qb::duration{});
}

TEST(ProgramNames, TheChannelKeepsTheAddressOfItsValue) {
    async::channel<item> ch(1);
    auto                 sender = send_items(ch);
    async::detail::for_each_suspension(item{});
}
} // namespace program_names_test::detail

namespace program_names_test::detail {
/// The registry's probes see none of these calls in the player.
struct private_player : player<private_player> {
    using player::player;

private:
    friend class async::buffered_io<private_player>;
    using player::append;
    using player::id;
    using player::is_connected;
    using player::is_disposed;
    using player::pendingRead;
    using player::pendingWrite;
};
struct optimistic : player<optimistic> {
    int out = 0;
    bool
    is_connected() const noexcept {
        return true;
    }
    int notices = 0;
    void
    on(async::event::eos &&) {
        ++notices;
        disconnect();
    }
};
struct inflated : player<inflated> {
    using Protocol          = replier<inflated>;
    std::size_t pendingRead = 8;
};

TEST(ProgramNames, TheRegistryProbesTheSameBaseItCalls) {
    quic_rig<private_player> rig;
    rig.data(0, "ping");
    const auto first = rig.session(0);
    ASSERT_TRUE(first);
    using peer = quic::io_handler_test_peer<host_of<private_player>>;
    EXPECT_TRUE(peer::nothing_to_hand_over(*first));
    first->publish("ok", std::size_t{2});
    EXPECT_TRUE(rig.host.flush_stream_session(*first));
    EXPECT_EQ(rig.raw->sent_stream_bytes, 2u);
    rig.closed(0);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    rig.data(4, "ping");
    const auto second = rig.session(4);
    ASSERT_TRUE(second);
    second->disconnect();
    EXPECT_FALSE(rig.host.flush_stream_session(*second));
    EXPECT_EQ(rig.raw->extended_bytes, 8u);
    rig.data(8, "ping");
    auto third = rig.session(8);
    ASSERT_TRUE(third);
    rig.host.unregisterSession(5, 8);
    third.reset();
    rig.host.poll();
    EXPECT_EQ(rig.raw->extended_bytes, 12u);
    rig.data(12, "ping");
    const auto fourth = rig.session(12);
    ASSERT_TRUE(fourth);
    rig.host.unregisterSession(5, 12);
    rig.closed(12);
    EXPECT_EQ(rig.raw->extended_bytes, 16u);
    rig.data(16, "ping");
    const auto last = rig.session(16);
    ASSERT_TRUE(last);
    last->dispose();
    rig.data(16, "more");
    EXPECT_EQ(rig.raw->extended_bytes, 24u);
    EXPECT_FALSE(rig.session(16));
}

TEST(ProgramNames, ADisconnectBeforeAndDuringHandOverStopsTheStream) {
    quic_rig<optimistic> rig;
    ASSERT_NE(rig.host.registerSession(5, 0), nullptr);
    auto s = rig.session(0);
    ASSERT_NE(s, nullptr);
    EXPECT_FALSE(rig.host.flush_stream_session(*s));
    EXPECT_EQ(s->notices, 1);
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    ASSERT_NE(rig.host.registerSession(5, 4), nullptr);
    s = rig.session(4);
    ASSERT_NE(s, nullptr);
    s->publish("ok", std::size_t{2});
    s->disconnect();
    EXPECT_FALSE(rig.host.flush_stream_session(*s));
    EXPECT_EQ(rig.raw->send_stream_data_calls, 0);
    EXPECT_EQ(s->notices, 0);
    EXPECT_EQ(rig.raw->reset_stream_calls, 2);
}
TEST(ProgramNames, OnlyTheCompletedFrameIsCredited) {
    quic_rig<inflated> rig;
    rig.data(0, "xy");
    EXPECT_EQ(rig.raw->extended_bytes, 0u);
    rig.data(0, "yz");
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
}

struct declined : player<declined> {
    int               base_io_t  = 0;
    int               dispose    = 0;
    int               disconnect = 0;
    static inline int refused    = 0;
    void
    on(async::event::disconnected &&ev) {
        refused = ev.reason;
    }
};
struct own_protocol : player<own_protocol> {
    using Protocol  = closer<own_protocol>;
    using base_io_t = own_protocol;
    auto *
    protocol() {
        return async::no_protocol();
    }
};
TEST(ProgramNames, RefusalAndProtocolEndUseTheSessionsIoBase) {
    declined::refused = 0;
    quic_rig<declined, refusing_host> rejected;
    rejected.data(4, "ping");
    EXPECT_EQ(declined::refused, static_cast<int>(async::event::disconnect_reason::handler_error));
    quic_rig<own_protocol> rig;
    rig.data(4, "ping");
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
    EXPECT_EQ(rig.raw->fin_calls, 1);
}

template <class Session>
struct replacing : quic::server<replacing<Session>, Session> {
    using quic::server<replacing<Session>, Session>::server;
    int                            transport_epoch = 0;
    qb::io::test::FakeQuicBackend *next            = nullptr;
    bool                           replace         = false;
    void
    on(Session &) {
        if (std::exchange(replace, false)) {
            this->set_backend(fake_backend(next));
            next->configure({});
            next->start_server({}, {"h3"}, {});
            this->*qb::io::test::private_member<rig_backend_started>::pointer = true;
        }
    }
};
TEST(ProgramNames, ARegistrationSpanningABackendChangeCreditsNothingOnTheNewConnection) {
    quic_rig<plain, replacing> rig;
    rig.data(4, "ping");
    const auto old = rig.session(4);
    ASSERT_TRUE(old);
    rig.host.unregisterSession(5, 4);
    rig.host.replace = true;
    EXPECT_EQ(rig.host.registerSession(5, 4), nullptr);
    ASSERT_NE(rig.host.next, nullptr);
    rig.raw = rig.host.next;
    EXPECT_EQ(rig.raw->extend_stream_credit_calls, 0);
    EXPECT_NE(rig.host.registerSession(5, 4), nullptr);
    rig.data(4, "xy");
    rig.closed(4);
    EXPECT_EQ(rig.raw->extended_bytes, 2u);
}
} // namespace program_names_test::detail

namespace program_names_test::detail {
struct forwarding;
struct guest : quic::client<guest, forwarding> {
    guest *operator&() = delete;
    using client::client;
};
struct forwarding : quic::io_handler<forwarding, guest> {
    using io_handler::disconnected;
    void
    disconnected(std::uint64_t c, std::uint64_t s) {
        unregisterSession(c, s);
        EXPECT_NE(registerSession(c, s), nullptr);
        unregisterSession(c, s);
    }
};
TEST(ProgramNames, RemovingByKeyInTheCallbackAlsoChecksTheOwner) {
    forwarding registry;
    ASSERT_NE(registry.registerSession(5, 4), nullptr);
    const auto held = registry.session_handle(5, 4);
    held->dispose();
    ASSERT_NE(registry.session(5, 4), nullptr);
    EXPECT_NE(registry.session(5, 4), held.get());
    registry.unregisterSession(5, 4);
    EXPECT_EQ(registry.session_count(), 0u);
}
} // namespace program_names_test::detail

namespace program_names_test::detail {
struct independent {
    independent *operator&() = delete;
    std::uint64_t
    id() const {
        return 4;
    }
    std::uint64_t
    connection_id() const {
        return 5;
    }
    qb::allocator::pipe<char> queue;
    auto &
    out() {
        return queue;
    }
    auto
    pendingWrite() const {
        return queue.size();
    }
};

TEST(ProgramNames, AQuicSessionWithNoStreamBaseSuppliesItsOwnQueueAndIds) {
    quic_rig<independent> rig;
    auto                 *session = rig.host.registerSession(5, 4);
    ASSERT_NE(session, nullptr);
    session->queue << std::string_view{"ok"};
    EXPECT_TRUE(rig.host.finish_stream_session(*session));
    EXPECT_EQ(rig.raw->sent_stream_bytes, 2u);
    EXPECT_EQ(rig.raw->sent_stream_id, 4u);
    rig.host.disconnected(*session);
    EXPECT_EQ(rig.host.session_count(), 0u);
}
} // namespace program_names_test::detail

#if QB_CORO_PROMISE_VIA_BUILTIN
namespace program_names_test::detail {
struct promise {
    promise *operator&() = delete;
};
inline auto
handle(promise &p) noexcept {
    return async::detail::handle_from_promise(p);
}
} // namespace program_names_test::detail
#endif

namespace program_names_test::detail {

struct commands : quic::client<commands> {
    using Protocol          = qb::protocol::text::command<commands>;
    std::size_t pendingRead = 0;
    void
    on(Protocol::message &&m) {
        EXPECT_EQ(m.text, "a");
        publish("ok", std::size_t{2});
    }
};
struct command_registry : quic::io_handler<command_registry, commands> {
    using io_handler::feed_stream_data;
};
TEST(ProgramNames, ACompleteCommandIsValidatedAgainstTheInputThatReceivedIt) {
    command_registry registry;
    auto            *session = registry.registerSession(5, 4);
    ASSERT_NE(session, nullptr);
    EXPECT_TRUE(registry.feed_stream_data({5, 4, "a\n", false}));
    EXPECT_EQ(session->pendingWrite(), 2u);
    EXPECT_EQ(session->disconnection_reason(), 0);
}

template <class T>
struct framed : player<T> {
    using Protocol = qb::protocol::netstring<T>;
    int calls      = 0;
    template <typename Message>
    requires std::is_same_v<Message, typename Protocol::message>
    void
    on(Message &&m) {
        if (++calls == 2) {
            this->disconnect();
            return;
        }
        EXPECT_EQ(m.size, 1u);
        this->publish("ok", std::size_t{2});
    }
};
struct short_count : framed<short_count> {
    unsigned pendingRead = 0;
};
/// `flush(size)`, a wrapper of qb's: the octets the player's frames took.
struct measured : framed<measured> {
    std::size_t taken = 0;
    void
    flush(std::size_t size) {
        taken += size;
        client::flush(size);
    }
};
struct quiet : player<quiet> {
    std::size_t notified = 0;
    void
    on(async::event::pending_read &&ev) {
        notified += ev.bytes;
    }
    unsigned pendingRead = 0;
};

template <class Session>
void
receives_one_frame() {
    quic_rig<Session> rig;
    ASSERT_NE(rig.host.registerSession(5, 4), nullptr);
    const auto held = rig.session(4);
    rig.data(4, "1:a,");
    EXPECT_EQ(held->calls, 1);
    EXPECT_EQ(held->messages_processed(), 1u);
    EXPECT_EQ(static_cast<quic::client<Session> &>(*held).pendingRead(), 0u);
    EXPECT_EQ(rig.raw->extended_bytes, 4u);
    EXPECT_EQ(rig.raw->reset_stream_calls, 0);
    EXPECT_EQ(rig.raw->send_stream_data_calls, 1);
    EXPECT_EQ(rig.raw->sent_stream_bytes, 2u);
}

TEST(ProgramNames, AFrameIsReportedAndConsumedOnce) {
    receives_one_frame<short_count>();
    receives_one_frame<measured>();
    quic_rig<measured> counted;
    counted.data(4, "1:a,");
    ASSERT_TRUE(counted.session(4));
    EXPECT_EQ(counted.session(4)->taken, 4u) << "the class's flush() was not called, as in 3.3.0";
    quic_rig<quiet> rig;
    rig.data(4, "x");
    ASSERT_TRUE(rig.session(4));
    EXPECT_EQ(rig.session(4)->notified, 1u);
}

struct other_output : player<other_output> {
    qb::allocator::pipe<char> out;
};
/// Members of the program's beside qb's, which the class brings in: the ones without its arguments are qb's.
struct overloading : player<overloading> {
    using Protocol = replier<overloading>;
    using client::append;
    using client::id;
    using client::pendingWrite;
    void
    append(int) {}
    int
    id(int) const {
        return 777;
    }
    int
    pendingWrite(int) const {
        return 0;
    }
};
struct empty_count : player<empty_count> {
    unsigned pendingWrite = 0;
};
struct own_limit : player<own_limit> {
    std::size_t
    max_write_buffer_size() const {
        return 3;
    }
};
struct closing : player<closing> {
    using Protocol        = closer<closing>;
    unsigned pendingWrite = 0;
};
TEST(ProgramNames, InsertionAndPublicationWriteToTheQueueTheRegistryDrains) {
    quic_rig<other_output> rig;
    auto                  *s = rig.host.registerSession(5, 4);
    ASSERT_NE(s, nullptr);
    *s << std::string_view{"ok"};
    EXPECT_TRUE(s->out.empty());
    EXPECT_EQ(s->pendingWrite(), 2u);
    EXPECT_TRUE(rig.host.flush_stream_session(*s));
    EXPECT_EQ(rig.raw->sent_stream_bytes, 2u);
    auto &pipe = s->publish(std::string_view{"a"}, std::string_view{"b"});
    EXPECT_EQ(std::addressof(pipe), std::addressof(s->client::out()));
    EXPECT_TRUE(rig.host.flush_stream_session(*s));
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
    EXPECT_EQ(s->bytes_written(), 4u);
    quic_rig<overloading> beside;
    beside.data(4, "ping");
    EXPECT_EQ(beside.raw->sent_stream_bytes, 4u);
    EXPECT_EQ(beside.raw->sent_stream_id, 4u);
    quic_rig<closing> end;
    end.data(4, "ping");
    EXPECT_EQ(end.raw->sent_stream_bytes, 4u);
    EXPECT_EQ(end.raw->fin_calls, 1);
}

template <class Session>
void
respects_limit() {
    quic_rig<Session> rig;
    ASSERT_NE(rig.host.registerSession(5, 4), nullptr);
    const auto s = rig.session(4);
    s->set_max_write_buffer_size(1);
    *s << std::string_view{"ok"};
    EXPECT_EQ(s->disconnection_reason(), static_cast<int>(async::event::disconnect_reason::buffer_overflow));
    EXPECT_EQ(s->out().size(), 1u);
    EXPECT_TRUE(s->has_pending_write());
    EXPECT_FALSE(rig.host.flush_stream_session(*s));
    EXPECT_EQ(rig.raw->sent_stream_bytes, 0u);
}
TEST(ProgramNames, TheQueueLimitAppliesToInsertionAndRollback) {
    respects_limit<empty_count>();
}
TEST(ProgramNames, TheMostAQuicSessionsClassLetsItsOutputHoldIsTheOneApplied) {
    quic_rig<own_limit> rig;
    ASSERT_NE(rig.host.registerSession(5, 4), nullptr);
    const auto s = rig.session(4);
    s->set_max_write_buffer_size(1); // qb's own, which the class names in its place, as in 3.3.0
    *s << std::string_view{"ok"};
    EXPECT_EQ(s->disconnection_reason(), 0);
    *s << std::string_view{"no"};
    EXPECT_EQ(s->disconnection_reason(), static_cast<int>(async::event::disconnect_reason::buffer_overflow));
    EXPECT_EQ(s->out().size(), 3u);
}
} // namespace program_names_test::detail

namespace program_names_test::detail {

struct alias_field : quic::client<alias_field> {
    int base_io_t = 0;
};
static_assert(sizeof(async::AProtocol<alias_field>) > 0);
struct private_alias : quic::client<private_alias> {
private:
    using base_io_t = int;

public:
    using Protocol = qb::protocol::text::command<private_alias>;
    void
    on(Protocol::message &&) {}
};
static_assert(sizeof(async::AProtocol<private_alias>) > 0);

// A class of the program's reads what a protocol protects, when the protocol's component names it `base_io_t`.
struct reader {
    template <class Protocol>
    static auto
    component(Protocol &protocol) -> decltype((protocol._io)) {
        return protocol._io;
    }
};
template <class Component>
concept read_by_reader = requires(async::AProtocol<Component> &protocol) { reader::component(protocol); };

struct names_reader : quic::client<names_reader> {
    using base_io_t = reader;
    using Protocol  = qb::protocol::text::command<names_reader>;
    void
    on(Protocol::message &&) {}
};
static_assert(read_by_reader<names_reader>);
struct names_no_one : quic::client<names_no_one> {};
static_assert(!read_by_reader<names_no_one>);
struct names_reader_privately : quic::client<names_reader_privately> {
private:
    using base_io_t = reader;
};
#if !defined(__GNUC__) || defined(__clang__) || __GNUC__ >= 14 // g++ 13 lets the protocol name a private type
static_assert(!read_by_reader<names_reader_privately>);
#endif
struct names_reader_to_its_protocol : quic::client<names_reader_to_its_protocol> {
private:
    using base_io_t = reader;
    friend class async::AProtocol<names_reader_to_its_protocol>;
};
static_assert(read_by_reader<names_reader_to_its_protocol>);
// Its protocol was a class before it was one: the friend is the one seen there, none.
struct names_reader_late;
static_assert(sizeof(async::AProtocol<names_reader_late>) > 0);
struct names_reader_late : quic::client<names_reader_late> {
    using base_io_t = reader;
};
static_assert(!read_by_reader<names_reader_late>);

TEST(ProgramNames, AClassNamedByBaseIoTReadsWhatAProtocolProtects) {
    names_reader           session;
    names_reader::Protocol protocol(session);
    EXPECT_EQ(std::addressof(reader::component(static_cast<async::AProtocol<names_reader> &>(protocol))), std::addressof(session));
}

struct field_names : quic::client<field_names> {
    using client::client;
    int pendingRead           = 0;
    int pendingWrite          = 0;
    int flush                 = 0;
    int in                    = 0;
    int out                   = 0;
    int max_write_buffer_size = 0;
    int messages              = 0;
    int ends                  = 0;
    void
    on(async::event::eof &&) {
        ++ends;
    }
    std::size_t pending = 0;
    void
    on(async::event::pending_read &&ev) {
        pending = ev.bytes;
    }
    template <class Message>
    void
    on(Message &&) {
        ++messages;
    }
};

struct invalid_frame : async::AProtocol<field_names> {
    explicit invalid_frame(field_names &s)
        : AProtocol(s) {}
    int ok = 0;
    std::size_t
    getMessageSize() noexcept override {
        return 2;
    }
    void
    onMessage(std::size_t) override {
        ++this->_io.messages;
        this->_io.disconnect();
    }
    void
    reset() noexcept override {}
};

TEST(ProgramNames, TheFrameCannotExceedTheSessionInput) {
    field_names s{4};
    ASSERT_NE(s.switch_protocol<invalid_frame>(s), nullptr);
    ASSERT_TRUE(s.append("a"));
    EXPECT_FALSE(s.process());
    EXPECT_EQ(s.disconnection_reason(), static_cast<int>(async::event::disconnect_reason::message_too_large));
    EXPECT_EQ(s.messages, 0);
    EXPECT_EQ(s.client::pendingRead(), 1u);
}

struct delimiter {
    static constexpr char _EndBytes[] = "\r\n";
};
struct lines : qb::protocol::base::bytes_terminated<field_names, delimiter> {
    using bytes_terminated::bytes_terminated;
    void
    onMessage(std::size_t) override {
        ++this->_io.messages;
    }
};

template <class Protocol>
void
delivers(std::string_view bytes) {
    field_names s{4};
    s.switch_protocol<Protocol>(s);
    ASSERT_TRUE(s.append(bytes));
    EXPECT_TRUE(s.has_pending_read());
    EXPECT_TRUE(s.process());
    EXPECT_EQ(s.messages, 1);
    EXPECT_EQ(s.pending, 0u);
    EXPECT_EQ(s.ends, 1);
    EXPECT_FALSE(s.has_pending_read());
    EXPECT_EQ(s.client::pendingRead(), 0u);
}

TEST(ProgramNames, EveryFramerReadsThePipeItConsumes) {
    delivers<qb::protocol::text::command<field_names>>("x\n");
    delivers<lines>("x\r\n");
    delivers<qb::protocol::text::binary8<field_names>>("\1x");
    delivers<qb::protocol::netstring<field_names>>("1:x,");
    delivers<qb::protocol::varint_binary<field_names>>("\1x");
    delivers<qb::protocol::json<field_names>>({"{}\0", 3});
    delivers<qb::protocol::json_packed<field_names>>({"\x80\0", 2});
    field_names s{4};
    ASSERT_TRUE(s.append("a"));
    EXPECT_TRUE(s.process());
    EXPECT_EQ(s.pending, 1u);
    s.switch_protocol<qb::protocol::text::command<field_names>>(s);
    ASSERT_TRUE(s.append("\nbc"));
    EXPECT_TRUE(s.process());
    EXPECT_EQ(s.pending, 2u);
    EXPECT_EQ(s.messages, 1);
}

TEST(ProgramNames, EveryWriteUsesTheSameBoundAndReturnBuffer) {
    field_names s{4};
    auto       &queue = s.client::out();
    EXPECT_EQ(std::addressof(s.publish()), std::addressof(queue));
    s.set_max_write_buffer_size(4);
    ASSERT_NE(s.publish("a", std::size_t{1}), nullptr);
    s << std::string_view{"b"} << std::string_view{"c"};
    EXPECT_TRUE(s.has_pending_write());
    EXPECT_EQ(s.client::pendingWrite(), 3u);
    auto &after = s.publish(std::string_view{"d"}, std::string_view{"e"});
    EXPECT_EQ(std::addressof(after), std::addressof(queue));
    EXPECT_EQ(std::string_view(queue.cbegin(), queue.size()), "abcd");
    EXPECT_FALSE(s.is_connected());
    auto &refused = s.publish(std::string_view{"f"});
    EXPECT_EQ(std::addressof(refused), std::addressof(queue));
    EXPECT_EQ(queue.size(), 4u);
    field_names full{4};
    full.set_max_write_buffer_size(1);
    full << std::string_view{"a"} << std::string_view{"b"};
    EXPECT_EQ(full.client::pendingWrite(), 1u);
    EXPECT_FALSE(full.is_connected());
    EXPECT_EQ(full.publish("c", std::size_t{1}), nullptr);
}

struct accept_names : qb::io::transport::accept {
    using base_io_t = accept_names;
    int getAccepted = 0;
    void
    on(socket_type &&) {}
};
struct exchange {
    int
    do_handshake() {
        return 1;
    }
    void
    close() noexcept {}
};
struct negotiating
    : async::buffered_io<negotiating>
    , qb::io::stream<exchange> {
    int out                   = 0;
    int pendingWrite          = 0;
    int max_write_buffer_size = 0;
    using base_io_t           = negotiating;
    int transport             = 0;
    int in                    = 0;
    int completed             = 0;
    void
    on(async::event::handshake &&) {
        ++completed;
    }
    void
    on(qb::protocol::text::command<negotiating>::message &&) {
        ++completed;
    }
};
TEST(ProgramNames, TheTransportSuppliesTheListenerSocketAndHandshake) {
    accept_names                                                      listener;
    qb::io::protocol::accept<accept_names, accept_names::socket_type> accept{listener};
    EXPECT_EQ(accept.getMessageSize(), 0u);
    negotiating                              session;
    qb::io::protocol::handshake<negotiating> handshake{session};
    ASSERT_EQ(handshake.getMessageSize(), 1u);
    handshake.onMessage(1);
    qb::protocol::text::command<negotiating> text{session};
    session.istream::in() << std::string_view{"x\n"};
    ASSERT_EQ(text.getMessageSize(), 2u);
    text.onMessage(2);
    EXPECT_EQ(session.completed, 2);
    session << std::string_view{"ok"};
    EXPECT_EQ(session.stream::pendingWrite(), 2u);
    EXPECT_TRUE(session.has_pending_write());
}
} // namespace program_names_test::detail

namespace program_names_test::detail {

struct scorer : player<scorer> {
    std::size_t score = 0;
    void
    assign_stream_id(std::uint64_t) {
        ++score;
    }
    void
    assign_quic_ids(std::uint64_t, std::uint64_t) {}
    void
    account_written(std::size_t n) {
        score += n;
    }
};

struct score_fields : quic::detail::session_base<score_fields> {
    int assign_quic_ids      = 0;
    int assign_stream_id     = 0;
    int assign_connection_id = 0;
    int account_written      = 0;
};

template <typename Session>
void
counts_what_it_sends() {
    quic_rig<Session> rig;
    auto             *registered = rig.host.registerSession(5, 4);
    auto              session    = rig.session(4);
    ASSERT_TRUE(session);
    EXPECT_EQ(registered, session.get());
    EXPECT_EQ(session->connection_id(), 5u);
    EXPECT_EQ(session->id(), 4u);
    *session << std::string_view{"ok"};
    EXPECT_TRUE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->sent_connection_id, 5u);
    EXPECT_EQ(rig.raw->sent_stream_id, 4u);
    EXPECT_EQ(rig.raw->sent_stream_bytes, 2u);
    EXPECT_EQ(session->bytes_written(), 2u);
    if constexpr (std::is_same_v<Session, scorer>) {
        EXPECT_EQ(session->score, 0u);
    }
}

TEST(ProgramNames, TheSessionBaseHoldsTheAdmittedIdsAndCountsEachSend) {
    counts_what_it_sends<scorer>();
    counts_what_it_sends<score_fields>();
}

} // namespace program_names_test::detail

namespace program_names_test::detail {

struct octet {
    unsigned char value;
    octet() = default;
    octet(unsigned n)
        : value(static_cast<unsigned char>(n)) {}
    operator unsigned() const {
        return value;
    }
    octet *operator&() = delete;
};
static_assert(sizeof(octet) == 1 && std::is_trivially_copyable_v<octet>);

struct sized_octets : qb::protocol::base::size_as_header<field_names, octet> {
    using size_as_header::size_as_header;
    void
    onMessage(std::size_t) override {
        ++this->_io.messages;
    }
};

TEST(ProgramNames, TheHeaderAndCompressionBufferUseTheAddressOfEachOctet) {
    delivers<sized_octets>("\1x");
#if defined(QB_HAS_COMPRESSION)
    std::vector<octet> compressed, plain;
    ASSERT_GT(qb::compression::deflate::compress(compressed, "ab", 2), 0u);
    ASSERT_EQ(qb::compression::deflate::uncompress(plain, reinterpret_cast<char const *>(compressed.data()), compressed.size()), 2u);
    EXPECT_EQ(plain[0].value, 'a');
    EXPECT_EQ(plain[1].value, 'b');
#endif
}

// Instantiating these calls needs no open socket, active watcher or suspended coroutine.
struct watched : ev::timer {
    watched *operator&() = delete;
};
inline void
dispatch(async::listener &loop, watched &timer) {
    loop.on(timer, 0);
}
inline void
option(qb::io::socket &socket, item &value) {
    static_cast<void>(socket.set_optval(SOL_SOCKET, SO_RCVBUF, value));
    static_cast<void>(socket.get_optval(SOL_SOCKET, SO_RCVBUF, value));
}

struct borrowed {
    struct promise_type {
        promise_type           *operator&() = delete;
        void                  **borrower_   = nullptr;
        std::coroutine_handle<> continuation_;
    };
    std::coroutine_handle<promise_type>
    handle() const noexcept {
        return {};
    }
    std::coroutine_handle<>
    await_suspend(std::coroutine_handle<> caller) noexcept {
        return caller;
    }
};
inline void
suspend(async::detail::borrowed_task_awaiter<borrowed> &awaiter, std::coroutine_handle<> caller) {
    static_cast<void>(awaiter.await_suspend(caller));
}
} // namespace program_names_test::detail

namespace program_names_test::detail {

/// What a program dispatches for itself, beside the endpoint's events.
struct tick {
    int n = 0;
};

/// A class written against 3.3.0: a handler of the endpoint's it overrides, a `dispatch` of its own for a type of its
/// own, and `using endpoint::dispatch;` so that both are in reach of its calls.
class ticking : public quic::endpoint {
public:
    int connected = 0;
    int ticks     = 0;

    void
    dispatch(tick const &told) {
        ticks += told.n;
    }
    using quic::endpoint::dispatch;

    void
    run() {
        dispatch(tick{2});                  // a temporary of its own type: its own function
        dispatch(quic::event::connected{}); // an event of the endpoint's, built in place: its handler
    }

protected:
    void
    dispatch(quic::event::connected const &) override {
        ++connected;
    }
};

} // namespace program_names_test::detail

/**
 * @test A `dispatch` of the program's for a type of its own, beside the endpoint's, is the program's function
 * @brief Huly QB-1284: the endpoint gained a member template `dispatch(Event &&)` -- the frame a derived class's own
 *        dispatch of an event built in place runs under. It took every type: in a class that writes
 *        `using endpoint::dispatch;` beside a `dispatch` of its own for a type of its own, a temporary of that type bound
 *        to the template before the class's `const &` overload, and the class -- which compiled against 3.3.0 -- was
 *        refused inside qb's header. The template takes the endpoint's own events alone: this file does not compile
 *        without that.
 */
TEST(ProgramNames, ADispatchOfTheProgramsOwnTypeBesideTheEndpointsIsTheProgramsFunction) {
    program_names_test::detail::ticking peer;
    peer.run();
    EXPECT_EQ(peer.ticks, 2) << "the program's own dispatch was not the function called";
    EXPECT_EQ(peer.connected, 1) << "the endpoint's event did not reach its handler";
}

namespace program_names_test::detail {

struct reading_file : async::file<reading_file> {
    int in = 0, transport = 0;
};

TEST(ProgramNames, FileIdentityUsesTheFileTransport) {
    qb::io::async::init();
    reading_file reader;
    auto        &file = static_cast<async::file<reading_file> &>(reader);
    EXPECT_EQ(reader.ident(), static_cast<std::uint64_t>(file.transport().native_handle()));
}
static_assert(std::is_same_v<async::detail::stream_part_t<reading_file>, async::file<reading_file>>);
static_assert(
    std::is_same_v<async::detail::stream_part_t<chat_session>, async::tcp::client<chat_session, qb::io::transport::tcp, chat_registry>>);
static_assert(std::is_same_v<async::detail::stream_part_t<direct>, quic::detail::session_base<direct>>);
static_assert(std::is_same_v<async::detail::write_part_t<direct>, quic::detail::session_base<direct>>);
static_assert(std::is_same_v<async::detail::stream_part_t<served>, quic::client<served, owner>>);
static_assert(std::is_same_v<async::detail::write_part_t<served>, quic::client<served, owner>>);
#ifdef QB_HAS_SSL
struct accepting_tls : qb::io::transport::saccept {
    int getAccepted = 0;
};
static_assert(std::is_same_v<qb::detail::accept_listener_t<accepting_tls>, qb::io::transport::saccept>);
#endif
} // namespace program_names_test::detail

// =============================================================================
// QB-1284: WHAT QB'S REGISTRY AND SESSION BASE KEEP FOR THEMSELVES IS BEHIND ONE NAME EACH
// =============================================================================

namespace program_names_test::words_of_its_own {

/// Bases of the program's, whose members have the names qb's QUIC registry has for its own state, types and functions, and
/// those `buffered_io` has. A name declared in a class the program derives from is found by a lookup in the program's class
/// whatever its access: declared there, each of them made the program's own ambiguous.
struct registry_words {
    int ended_stream = 1, ended_map_t = 1, _ended_streams = 1, eos_frame = 1, _in_eos = 1, opened_stream = 1, feed_frame = 1, _feeding = 1,
        taken_out = 1, taken_out_map_t = 1, _taken_out = 1, _taken_out_deaths = 1, finish_frame = 1, _finishing = 1, stream_halves = 1,
        halves_of = 1, flush_kept = 1, finish_kept = 1, flush_found = 1, finish_found = 1, admit_in_call = 1, forget_in_call = 1,
        its_transport = 1, no_transport = 1, no_mark = 1, fed = 1, feed_session = 1, hand_over = 1, nothing_to_hand_over = 1, ids_said_by = 1,
        endpoints_send = 1, sends_itself = 1, hand_over_what_it_holds = 1, refused_send_ends = 1, fin_left = 1, fin_left_unsent = 1,
        send_fin = 1, end_on_refused_send = 1, fin_sent_for = 1, feeding_scope = 1, finishing_scope = 1, fin_already_sent = 1,
        remember_taken_out = 1, unread_of = 1, taken_out_read = 1, fin_went_for = 1, untrack_notice = 1, left_unended = 1, disposed_unended = 1,
        abandon_taken_out = 1, settle_taken_out = 1, log_unsettled_take_out = 1, give_back_through_facade = 1, log_untracked_take_out = 1,
        forget_taken_out = 1, take_out_ends = 1, taken_out_holding = 1, taken_out_replaced = 1, taken_out_stream_closed = 1,
        taken_out_half_closed = 1, taken_out_settled = 1, stream_goes_on = 1, end_then_give = 1, give_back = 1, dropped_at_finished = 1,
        drop_ended_stream_data = 1, epoch_of = 1, feeding = 1, held = 1, session_io = 1, reason_of = 1, disposed = 1, end_session = 1,
        ended_by_its_protocol = 1, in_its_eos = 1, tell_eos = 1, log_unremembered_end = 1, mark_ended = 1, tracks_stream = 1, tracked = 1,
        stream_gone = 1, set_stream_gone = 1, refuse_on_hook_exception = 1, admit_new_session = 1, refuse_ = 1, frame_of_the_endpoint = 1,
        call_on = 1, a_call_is_open = 1, under_a_frame = 1, framed_callable = 1, framed_call = 1, send_under_a_frame = 1,
        let_go_every_session = 1, release_under_a_frame = 1, tell_disconnected = 1, kept_session = 1, _keys_of = 1, _indexed = 1,
        _index_whole = 1, _ending = 1, _disposing = 1, index_if_new_ = 1, index_lost_ = 1, emplace_indexed_ = 1, erase_indexed_ = 1,
        clear_indexed_connection_ = 1, let_go_walked_sessions_ = 1, clear_unindexed_entries_ = 1, taken_out_left_unended_ = 1, end_ = 1,
        end_what_a_disposal_left = 1, hand_over_kept = 1, told_disposed = 1, closes_under_its_hook = 1, cleared_under_a_hook_ = 1,
        tell_the_hooks_cleared_ = 1, opened = 1, admit_opened = 1, credit_opened = 1, make_the_counts = 1, uncounted = 1, owner_of = 1,
        _handed_out = 1, hands_out = 1, owns_itself = 1, owned_elsewhere = 1, may_outlive = 1, ends_with_the_registry = 1,
        end_those_owned_elsewhere = 1, let_go_of_the_disposed = 1, outlived = 1, key_place = 1, key_index = 1, _index = 1, open_close = 1,
        _closing = 1, _closes = 1, _walks = 1, _more_walks = 1, no_owner = 1, nobody = 1, indexed_from_slots = 1, walked_ = 1, slots_an_id = 1,
        most_walks = 1, few_ = 1, place_ = 1, after_ = 1, no_place_left_ = 1, slot_t = 1, entry_t = 1, find_from_ = 1, let_go_in_place_ = 1,
        close_under_another_ = 1, list_for_the_close_ = 1, let_go_the_rest_ = 1, let_go_closed_ = 1, clear_walked_entries_ = 1,
        tell_taken_out_gone_ = 1, close_in_a_large_table_ = 1, taken_ids = 1, chain_places_ = 1, take_places_ = 1, make_index_ = 1,
        close_by_index_ = 1, list_later_ = 1, slots_a_key = 1, as_endpoint = 1, taken_out_count = 1, is_ended_stream = 1,
        settle_taken_out_streams = 1, open_stream_session = 1, flush_session = 1, finish_session = 1, admit_stream_data = 1, forget_stream = 1,
        stream_end = 1;
};
struct session_words {
    int _input_returned = 1, outlived_its_server = 1, no_frame = 1, frame_of_its_server = 1, hides_the_registrys_form = 1, end_dispatch = 1;
};
template <typename Program>
[[nodiscard]] int
registry_words_of(Program const &program) noexcept {
    return program.ended_stream + program.ended_map_t + program._ended_streams + program.eos_frame + program._in_eos + program.opened_stream
           + program.feed_frame + program._feeding + program.taken_out + program.taken_out_map_t + program._taken_out
           + program._taken_out_deaths + program.finish_frame + program._finishing + program.stream_halves + program.halves_of
           + program.flush_kept + program.finish_kept + program.flush_found + program.finish_found + program.admit_in_call
           + program.forget_in_call + program.its_transport + program.no_transport + program.no_mark + program.fed + program.feed_session
           + program.hand_over + program.nothing_to_hand_over + program.ids_said_by + program.endpoints_send + program.sends_itself
           + program.hand_over_what_it_holds + program.refused_send_ends + program.fin_left + program.fin_left_unsent + program.send_fin
           + program.end_on_refused_send + program.fin_sent_for + program.feeding_scope + program.finishing_scope + program.fin_already_sent
           + program.remember_taken_out + program.unread_of + program.taken_out_read + program.fin_went_for + program.untrack_notice
           + program.left_unended + program.disposed_unended + program.abandon_taken_out + program.settle_taken_out
           + program.log_unsettled_take_out + program.give_back_through_facade + program.log_untracked_take_out + program.forget_taken_out
           + program.take_out_ends + program.taken_out_holding + program.taken_out_replaced + program.taken_out_stream_closed
           + program.taken_out_half_closed + program.taken_out_settled + program.stream_goes_on + program.end_then_give + program.give_back
           + program.dropped_at_finished + program.drop_ended_stream_data + program.epoch_of + program.feeding + program.held
           + program.session_io + program.reason_of + program.disposed + program.end_session + program.ended_by_its_protocol
           + program.in_its_eos + program.tell_eos + program.log_unremembered_end + program.mark_ended + program.tracks_stream + program.tracked
           + program.stream_gone + program.set_stream_gone + program.refuse_on_hook_exception + program.admit_new_session + program.refuse_
           + program.frame_of_the_endpoint + program.call_on + program.a_call_is_open + program.under_a_frame + program.framed_callable
           + program.framed_call + program.send_under_a_frame + program.let_go_every_session + program.release_under_a_frame
           + program.tell_disconnected + program.kept_session + program._keys_of + program._indexed + program._index_whole + program._ending
           + program._disposing + program.index_if_new_ + program.index_lost_ + program.emplace_indexed_ + program.erase_indexed_
           + program.clear_indexed_connection_ + program.let_go_walked_sessions_ + program.clear_unindexed_entries_
           + program.taken_out_left_unended_ + program.end_ + program.end_what_a_disposal_left + program.hand_over_kept + program.told_disposed
           + program.closes_under_its_hook + program.cleared_under_a_hook_ + program.tell_the_hooks_cleared_ + program.opened
           + program.admit_opened + program.credit_opened + program.make_the_counts + program.uncounted + program.owner_of + program._handed_out
           + program.hands_out + program.owns_itself + program.owned_elsewhere + program.may_outlive + program.ends_with_the_registry
           + program.end_those_owned_elsewhere + program.let_go_of_the_disposed + program.outlived + program.key_place + program.key_index
           + program._index + program.open_close + program._closing + program._closes + program._walks + program._more_walks + program.no_owner
           + program.nobody + program.indexed_from_slots + program.walked_ + program.slots_an_id + program.most_walks + program.few_
           + program.place_ + program.after_ + program.no_place_left_ + program.slot_t + program.entry_t + program.find_from_
           + program.let_go_in_place_ + program.close_under_another_ + program.list_for_the_close_ + program.let_go_the_rest_
           + program.let_go_closed_ + program.clear_walked_entries_ + program.tell_taken_out_gone_ + program.close_in_a_large_table_
           + program.taken_ids + program.chain_places_ + program.take_places_ + program.make_index_ + program.close_by_index_
           + program.list_later_ + program.slots_a_key + program.as_endpoint + program.taken_out_count + program.is_ended_stream
           + program.settle_taken_out_streams + program.open_stream_session + program.flush_session + program.finish_session
           + program.admit_stream_data + program.forget_stream + program.stream_end;
}
template <typename Program>
[[nodiscard]] int
session_words_of(Program const &program) noexcept {
    return program._input_returned + program.outlived_its_server + program.no_frame + program.frame_of_its_server
           + program.hides_the_registrys_form + program.end_dispatch;
}

class league;
class member
    : public quic::client<member, league>
    , public session_words {
public:
    using quic::client<member, league>::client;
};
class league
    : public quic::server<league, member>
    , public registry_words {
public:
    using server::server;
};
class visitor;
class guest
    : public quic::client<guest, visitor>
    , public session_words {
public:
    using quic::client<guest, visitor>::client;
};
class visitor
    : public quic::connector<visitor, guest>
    , public registry_words {
public:
    using connector::connector;
};

/// A registry of the program's, on no endpoint of qb's, with a member type under each name the registry ever looked for
/// a frame, a call or an endpoint by, each made from it, and a member under each name of an endpoint's it asked: they
/// are the program's, and nothing is built from the registry nor called on it.
struct shelf;
struct volume : quic::client<volume, shelf> {
    using quic::client<volume, shelf>::client;
};
struct shelf : quic::io_handler<shelf, volume> {
    struct made {
        explicit made(shelf &) noexcept {
            ++built;
        }
    };
    struct call_scope : made {
        using made::made;
    };
    struct handler_frame : made {
        using made::made;
    };
    struct own_call : made {
        using made::made;
    };
    struct own_frame : made {
        using made::made;
    };
    struct qb_call_scope : made {
        using made::made;
    };
    struct qb_handler_frame : made {
        using made::made;
    };
    static inline int built  = 0;
    static inline int called = 0;
    void
    extend_stream_credit(std::uint64_t, std::uint64_t, std::uint64_t) noexcept {
        ++called;
    }
    std::uint64_t
    transport_epoch() const noexcept {
        return static_cast<std::uint64_t>(++called);
    }
};

} // namespace program_names_test::words_of_its_own

/**
 * @test A server, a connector and their sessions, each with a second base that declares and uses the names qb's registry
 *       and session base have for their own parts
 * @brief Huly QB-1284: a program that compiled with 3.3.0 compiles and means the same. Every name the two classes added for
 *        themselves is behind one reserved member; what a facade of one's own calls has a reserved name (`__so__`).
 */
TEST(ProgramNames, WhatTheRegistryAndTheSessionBaseKeepIsBehindOneName) {
    namespace n                        = program_names_test::words_of_its_own;
    qb::io::test::FakeQuicBackend *raw = nullptr;
    n::league                      league{program_names_test::fake_backend(raw)};
    n::visitor                     visitor{program_names_test::fake_backend(raw)};
    auto *const                    member = league.register_stream_session(5, 0);
    ASSERT_NE(member, nullptr);
    EXPECT_EQ(n::registry_words_of(league), 177);
    EXPECT_EQ(n::registry_words_of(visitor), 177);
    EXPECT_EQ(n::session_words_of(*member), 6);
    auto *const guest = visitor.register_stream_session(0, 0);
    ASSERT_NE(guest, nullptr);
    EXPECT_EQ(n::session_words_of(*guest), 6);
}

/**
 * @test A registry of the program's, on no endpoint of qb's, with member types named as an endpoint names its call and its
 *       frame
 * @brief Huly QB-1284: the registry built the program's types from itself, one for each registration, or did not compile
 *        with them: found by their names, `call_scope` and `handler_frame` first, two names it reserved after. An endpoint
 *        is one the registry's class derives from, qb's, or there is none.
 */
TEST(ProgramNames, ARegistryBuildsNoTypeOfTheProgramsNamedAsAnEndpointsFrame) {
    namespace n = program_names_test::words_of_its_own;
    n::shelf shelf;
    ASSERT_NE(shelf.registerSession(5, 0), nullptr);
    ASSERT_NE(shelf.session(5, 0), nullptr);
    shelf.unregisterSession(5, 0);
    shelf.clearSessions(5);
    shelf.clearSessions();
    EXPECT_EQ(n::shelf::built, 0);
    EXPECT_EQ(n::shelf::called, 0);
}

namespace program_names_test::words_of_its_namespace {

/// What the functions below answer: the program's.
struct mine {};
/// Functions and a type of the program's own namespace, with the names and the parameters members of qb's QUIC registry and
/// session base had. A name used unqualified in a class is looked for in its bases first: the member was called in the
/// function's place, in silence, wherever the call fitted it.
mine taken_out_count();
mine is_ended_stream(std::uint64_t, std::uint64_t);
mine settle_taken_out_streams(quic::endpoint &, bool);
mine open_stream_session(quic::endpoint &, std::uint64_t, std::uint64_t);
template <typename Session>
mine flush_session(quic::endpoint &, Session &, bool);
template <typename Session>
mine finish_session(quic::endpoint &, Session &, bool);
mine admit_stream_data(quic::endpoint &, quic::event::stream_data const &, bool);
mine forget_stream(quic::endpoint &, quic::event::stream_closed const &, bool);
mine end_dispatch();
struct stream_end {};

template <typename Answer>
inline constexpr bool the_programs = std::is_same_v<Answer, mine>;

struct singer : player<singer> {
    using player::player;
    void
    sings() {
        static_assert(the_programs<decltype(end_dispatch())>);
    }
};
struct party : quic::server<party, singer> {
    using server::server;
    void
    words(singer &session, quic::event::stream_data const &data, quic::event::stream_closed const &closed) {
        static_assert(the_programs<decltype(taken_out_count())>);
        static_assert(the_programs<decltype(is_ended_stream(std::uint64_t{5}, std::uint64_t{4}))>);
        static_assert(the_programs<decltype(settle_taken_out_streams(*this, true))>);
        static_assert(the_programs<decltype(open_stream_session(*this, std::uint64_t{5}, std::uint64_t{4}))>);
        static_assert(the_programs<decltype(flush_session(*this, session, true))>);
        static_assert(the_programs<decltype(finish_session(*this, session, true))>);
        static_assert(the_programs<decltype(admit_stream_data(*this, data, true))>);
        static_assert(the_programs<decltype(forget_stream(*this, closed, true))>);
        static_assert(std::is_same_v<stream_end, program_names_test::words_of_its_namespace::stream_end>);
    }
};

/// A server and a session of the program's with members of their own under those names, none of which takes a call of qb's:
/// one qb made by the name alone would not compile.
template <typename Session>
struct choir : quic::server<choir<Session>, Session> {
    using quic::server<choir<Session>, Session>::server;
    template <typename... Any>
    void taken_out_count(Any &&...) const = delete;
    template <typename... Any>
    void is_ended_stream(Any &&...) const = delete;
    template <typename... Any>
    void settle_taken_out_streams(Any &&...) = delete;
    template <typename... Any>
    void open_stream_session(Any &&...) = delete;
    template <typename... Any>
    void flush_session(Any &&...) = delete;
    template <typename... Any>
    void finish_session(Any &&...) = delete;
    template <typename... Any>
    void admit_stream_data(Any &&...) = delete;
    template <typename... Any>
    void forget_stream(Any &&...) = delete;
    struct stream_end {};
};
struct tenor : player<tenor> {
    using player::player;
    void end_dispatch() = delete;
};

} // namespace program_names_test::words_of_its_namespace

/**
 * @test A server and its session with members of their own under the names qb's registry and session base had for theirs
 * @brief Huly QB-1284: qb calls none of the program's, and the streams are opened, read, finished and closed as they were.
 */
TEST(ProgramNames, TheRegistryCallsNoMemberTheProgramNamesAsItsEntries) {
    namespace n = program_names_test::words_of_its_namespace;
    program_names_test::quic_rig<n::tenor, n::choir> rig;
    rig.data(4, "ping");
    const auto session = rig.session(4);
    ASSERT_NE(session, nullptr);
    EXPECT_EQ(rig.raw->extended_bytes, 0u) << "no protocol: what came waits in the session";
    *session << "pong";
    EXPECT_TRUE(rig.host.flush_stream_session(*session));
    EXPECT_EQ(rig.raw->send_stream_data_calls, 1);
    EXPECT_TRUE(rig.host.finish_stream_session(*session));
    EXPECT_EQ(rig.raw->fin_calls, 1);
    rig.closed(4);
    EXPECT_EQ(rig.host.session_count(), 0u);
}

// =============================================================================
// QB-1284: A CLASS OF THE PROGRAM'S ON NONE OF QB'S BASES IS ASKED WHAT 3.3.0 ASKED OF IT
// =============================================================================

namespace program_names_test::asked_by_name {

/// What a registry may keep that is no session: a record. Every member with the name of a session's is the record's own.
struct record {
    struct base_io_t {
        explicit base_io_t(int) {}
    };
    std::string       id = "record", connection_id = "none", pendingRead = "?";
    static inline int called = 0;
    void
    dispose(int) {
        ++called;
    }
    std::string
    is_connected() const {
        ++called;
        return "yes";
    }
    std::string
    is_disposed() const {
        ++called;
        return "no";
    }
    void
    disconnect() {
        ++called;
    }
    void *
    protocol() {
        ++called;
        return nullptr;
    }
    void
    weak_from_this() {
        ++called;
    }
};
struct table : quic::io_handler<table, record> {
    int seen = 0;
    void
    on(record &) {
        ++seen;
    }
};

/// A session that takes its stream's input and has no output, whose `id()` and `connection_id()` are a player's name and
/// a room's.
struct listener {
    std::string       heard;
    static inline int named = 0, disposed = 0;
    std::string
    id() const {
        ++named;
        return "ada";
    }
    std::string
    connection_id() const {
        ++named;
        return "lobby";
    }
    bool
    append(std::string_view bytes) {
        heard += bytes;
        return true;
    }
    bool
    process() {
        return heard != "end!";
    }
    std::size_t
    pendingRead() const {
        return 0;
    }
    std::size_t
    pendingWrite() const {
        return 0;
    }
    void
    dispose() {
        ++disposed;
    }
};

/// A session whose ids are `int`, which a send's arguments convert.
struct counted {
    int                       connection = 0, stream = 0;
    qb::allocator::pipe<char> queue;
    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) {
        connection = static_cast<int>(connection_id);
        stream     = static_cast<int>(stream_id);
    }
    int
    id() const {
        return stream;
    }
    int
    connection_id() const {
        return connection;
    }
    qb::allocator::pipe<char> &
    out() {
        return queue;
    }
    std::size_t
    pendingWrite() const {
        return queue.size();
    }
    std::size_t
    pendingRead() const {
        return 0;
    }
    bool
    append(std::string_view bytes) {
        queue << bytes;
        return true;
    }
    bool
    process() {
        return true;
    }
    void
    dispose() {}
};

/// A session on `buffered_io` alone: its ids and its pipes are its own, its state is its base's -- the `is_connected()` and
/// `is_disposed()` its class declares are a player's, away from the table. Its class writes its own `dispose()` round its
/// base's, which 3.3.0 called for a read that ends with nothing to write.
struct seat : async::buffered_io<seat> {
    using Protocol                       = qb::protocol::text::command<seat>;
    std::uint64_t             connection = 0, stream = 0;
    qb::allocator::pipe<char> input, output;
    int                       asked = 0, ended = 0, let_go = 0;
    seat() {
        this->template switch_protocol<Protocol>(*this);
    }
    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) {
        connection = connection_id;
        stream     = stream_id;
    }
    std::uint64_t
    id() const {
        return stream;
    }
    std::uint64_t
    connection_id() const {
        return connection;
    }
    qb::allocator::pipe<char> &
    in() {
        return input;
    }
    qb::allocator::pipe<char> &
    out() {
        return output;
    }
    std::size_t
    pendingRead() const {
        return input.size();
    }
    std::size_t
    pendingWrite() const {
        return output.size();
    }
    bool
    append(std::string_view bytes) {
        input << bytes;
        return true;
    }
    bool
    process() {
        return this->process_input();
    }
    void
    flush(std::size_t size) {
        input.free_front(size);
        if (input.empty())
            input.reset();
        else
            input.reorder();
    }
    void
    on(Protocol::message &&message) {
        if (std::string_view(message.text) == "bye")
            this->disconnect(7);
        else
            output << std::string_view{"ok"};
    }
    void
    on(async::event::disconnected &&event) {
        ended = event.reason;
    }
    void
    dispose() {
        ++let_go;
        async::buffered_io<seat>::dispose();
    }
    bool
    is_connected() {
        ++asked;
        return false;
    }
    bool
    is_disposed() {
        ++asked;
        return true;
    }
};

/// A server of the program's on none of qb's registries, told of an end by the ids; beside that, its own function of the
/// same name that takes a session.
struct office;
struct clerk : quic::client<clerk, office> {
    using client::client;
};
struct office {
    int by_ids = 0, own = 0;
    void
    disconnected(std::uint64_t, std::uint64_t) {
        ++by_ids;
    }
    void
    disconnected(clerk &) {
        ++own;
    }
};

/// A session on `buffered_io` alone that has a server, on qb's registry: the four names 3.3.0 asked of such a class.
struct hall;
struct usher : async::buffered_io<usher> {
    static constexpr bool     has_server = true;
    hall                     *its        = nullptr;
    std::uint64_t             connection = 0, stream = 0;
    qb::allocator::pipe<char> input, output;
    explicit usher(hall &of)
        : its(std::addressof(of)) {}
    void
    assign_quic_ids(std::uint64_t connection_id, std::uint64_t stream_id) {
        connection = connection_id;
        stream     = stream_id;
    }
    hall &
    server() {
        return *its;
    }
    std::uint64_t
    id() const {
        return stream;
    }
    std::uint64_t
    connection_id() const {
        return connection;
    }
    qb::allocator::pipe<char> &
    in() {
        return input;
    }
    qb::allocator::pipe<char> &
    out() {
        return output;
    }
    std::size_t
    pendingRead() const {
        return input.size();
    }
    std::size_t
    pendingWrite() const {
        return output.size();
    }
};
struct hall : quic::io_handler<hall, usher> {
    using io_handler::disconnected;
    int own = 0;
    void
    disconnected(usher &) {
        ++own;
    }
};

/// 3.3.0's seven events of a facade, and a journal that keeps each it is told by one template: an event it does not know does
/// not compile there.
using known_event = std::variant<quic::event::connected, quic::event::connection_closed, quic::event::stream_started, quic::event::stream_data,
                                 quic::event::stream_data_acked, quic::event::stream_closed, quic::event::datagram>;
struct journal {
    std::vector<known_event> kept;
};
struct walker : quic::stream_session<walker> {
    using quic::stream_session<walker>::stream_session;
};
template <typename Session>
struct journal_host
    : quic::server<journal_host<Session>, Session>
    , journal {
    using quic::server<journal_host<Session>, Session>::server;
    template <typename Event>
    requires(!std::is_same_v<Event, Session>)
    void
    on(Event const &event) {
        kept.emplace_back(event);
    }
};
template <typename Session>
struct journal_client
    : quic::connector<journal_client<Session>, Session>
    , journal {
    using quic::connector<journal_client<Session>, Session>::connector;
    template <typename Event>
    requires(!std::is_same_v<Event, Session>)
    void
    on(Event const &event) {
        kept.emplace_back(event);
    }
};
/// One that takes anything, by a type that does.
template <typename Session>
struct box_host : quic::server<box_host<Session>, Session> {
    using quic::server<box_host<Session>, Session>::server;
    int boxed = 0;
    void
    on(std::any const &) {
        ++boxed;
    }
};
/// The same, with a handler for one of the two events that came after 3.3.0 beside it.
template <typename Session>
struct sorting_host : quic::server<sorting_host<Session>, Session> {
    using quic::server<sorting_host<Session>, Session>::server;
    int boxed = 0, raised = 0;
    void
    on(std::any const &) {
        ++boxed;
    }
    void
    on(quic::event::stream_limit_raised const &) {
        ++raised;
    }
};
/// One with a template for what it does not name, and a handler for each of the three events that came after 3.3.0.
template <typename Session>
struct reader_host : quic::server<reader_host<Session>, Session> {
    using quic::server<reader_host<Session>, Session>::server;
    int any = 0, raised = 0, stopped = 0, drains = 0;
    template <typename Event>
    void
    on(Event const &) {
        ++any;
    }
    void
    on(quic::event::stream_limit_raised const &) {
        ++raised;
    }
    void
    on(quic::event::peer_stop_sending event) { // by value
        stopped += event.id == 4 ? 1 : 100;
    }
    void
    on(quic::event::drained const &) {
        ++drains;
    }
};
/// One whose own functions bear the names of what a facade does at a drain and at a backend's replacement.
template <typename Session>
struct namesake_host : quic::server<namesake_host<Session>, Session> {
    using quic::server<namesake_host<Session>, Session>::server;
    int called = 0;
    void
    drained() {
        ++called;
    }
    void
    settled() {
        ++called;
    }
    void
    backend_replaced() {
        ++called;
    }
};

/// One whose only handler takes a variant that names one of the two.
template <typename Session>
struct ledger_host : quic::server<ledger_host<Session>, Session> {
    using quic::server<ledger_host<Session>, Session>::server;
    int written = 0;
    void
    on(std::variant<quic::event::stream_closed, quic::event::stream_limit_raised> const &) {
        ++written;
    }
};

/// The two events that came after 3.3.0, told by the backend.
template <typename Facade>
void
tells_the_new_events(qb::io::test::FakeQuicBackend &raw, Facade &facade, std::uint64_t connection_id) {
    using kind = qb::io::quic::backend_event::kind;
    raw.queued_events.push_back({kind::stream_limit_raised, connection_id, 0, 0, {}, {}});
    raw.queued_events.push_back({kind::peer_stop_sending, connection_id, 4, 9, {}, {}});
    facade.poll();
    ASSERT_TRUE(raw.queued_events.empty()) << "the events were not told: the case proves nothing";
}

} // namespace program_names_test::asked_by_name

/**
 * @test A registry of the program's records, which are no sessions, compiles and calls nothing of them
 * @brief Huly QB-1284: every name the registry asks of a session is asked of qb's bases, or, of a class on none, where
 *        3.3.0 asked it: no record is fed, handed over or disposed of.
 */
TEST(ProgramNames, ARegistryOfRecordsCallsNothingOfThem) {
    namespace n = program_names_test::asked_by_name;
    n::table table;
    table.set_max_sessions(2);
    EXPECT_NE(table.registerSession(1, 4), nullptr);
    EXPECT_NE(table.registerSession(2, 4), nullptr);
    EXPECT_EQ(table.registerSession(3, 4), nullptr);
    table.unregisterSession(1, 4);
    table.disconnected(2, 8);
    const auto held = table.session_handle(2, 4);
    ASSERT_NE(held, nullptr);
    table.clearSessions(2);
    EXPECT_NE(table.registerSession(5), nullptr);
    table.clearSessions();
    EXPECT_EQ(table.session_count(), 0u);
    EXPECT_EQ(table.seen, 3);
    EXPECT_EQ(n::record::called, 0);
}

/**
 * @test A session that has no output is asked for no ids, whatever its `id()` and `connection_id()` answer
 * @brief Huly QB-1284: the registry read them to end the session's stream, found by their names: a session whose `id()`
 *        is a player's name did not compile.
 */
TEST(ProgramNames, AQuicSessionWithNoOutputIsAskedForNoIds) {
    namespace n           = program_names_test::asked_by_name;
    n::listener::named    = 0;
    n::listener::disposed = 0;
    program_names_test::quic_rig<n::listener> rig;
    rig.raw->reset_reports_close = false;
    rig.data(4, "end?");
    ASSERT_NE(rig.session(4), nullptr);
    EXPECT_EQ(rig.raw->reset_stream_calls, 0);
    rig.session(4)->heard.clear();
    rig.data(4, "end!");
    EXPECT_EQ(n::listener::disposed, 1);
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(rig.raw->reset_stream_id, 4u);
    EXPECT_EQ(rig.raw->extended_bytes, 8u);
    rig.closed(4);
    EXPECT_EQ(rig.host.session_count(), 0u);
    EXPECT_EQ(n::listener::named, 0) << "its id() and its connection_id() were asked";
    // One its server's creation hook refuses, by a throw, is let go: 3.3.0 called nothing of it.
    program_names_test::quic_rig<n::listener, program_names_test::refusing_host> refusing;
    refusing.data(4, "end?");
    EXPECT_EQ(refusing.host.session_count(), 0u);
    EXPECT_EQ(n::listener::disposed, 1) << "the dispose() of a session refused was called";
}

/**
 * @test A session of the program's whose ids are `int` compiles, and its output is sent on its stream
 * @brief Huly QB-1284: 3.3.0 handed the two ids to a send, which converts them; the registry made a key of them, which
 *        refused the conversion.
 */
TEST(ProgramNames, AQuicSessionsOwnIdsAreConvertedAsASendsArgumentsAre) {
    program_names_test::quic_rig<program_names_test::asked_by_name::counted> rig;
    rig.data(4, "ping");
    EXPECT_EQ(rig.raw->sent_stream_bytes, 4u);
    EXPECT_EQ(rig.raw->sent_connection_id, 5u);
    EXPECT_EQ(rig.raw->sent_stream_id, 4u);
    ASSERT_NE(rig.session(4), nullptr);
    EXPECT_TRUE(rig.host.finish_stream_session(*rig.session(4)));
    EXPECT_EQ(rig.raw->fin_calls, 1);
}

/**
 * @test A session on `buffered_io` alone is connected, and disposed of, as its base says, not as its class does
 * @brief Huly QB-1284: the registry asked the class `is_connected()` and `is_disposed()`, which 3.3.0 never did: a player
 *        away from the table lost its answer. The `dispose()` its class writes round its base's is called for a read
 *        that ends with nothing to write, as 3.3.0 called it.
 */
TEST(ProgramNames, AQuicSessionOnTheBufferedBaseAloneIsInTheStateItsBaseSays) {
    program_names_test::quic_rig<program_names_test::asked_by_name::seat> rig;
    rig.raw->reset_reports_close = false;
    rig.data(4, "deal\n");
    EXPECT_EQ(rig.raw->sent_stream_bytes, 2u) << "its answer was not handed over";
    EXPECT_EQ(rig.raw->reset_stream_calls, 0);
    const auto seat = rig.session(4);
    ASSERT_NE(seat, nullptr);
    rig.data(4, "bye\n");
    EXPECT_EQ(seat->ended, 7);
    EXPECT_EQ(seat->let_go, 1) << "the dispose() of its class was not called once";
    EXPECT_EQ(rig.raw->reset_stream_calls, 1);
    EXPECT_EQ(seat->asked, 0) << "its class was asked for the state of its stream";
}

/**
 * @test A session is told to its server's class by the ids, never by a function of the program's that takes a session
 * @brief Huly QB-1284: `dispose()` called `server().disconnected(session)` wherever the class had one: a server on none
 *        of qb's registries heard its own function in place of the one 3.3.0 told, and the registry of one that is kept
 *        the session.
 */
TEST(ProgramNames, AServersOwnFunctionThatTakesASessionIsToldNoEnd) {
    namespace n = program_names_test::asked_by_name;
    qb::io::async::init();
    n::office office;
    n::clerk  clerk{office, 4};
    clerk.dispose();
    EXPECT_EQ(office.by_ids, 1);
    EXPECT_EQ(office.own, 0);
    n::hall hall;
    ASSERT_NE(hall.registerSession(1, 4), nullptr);
    hall.session_handle(1, 4)->dispose();
    EXPECT_EQ(hall.session_count(), 0u);
    EXPECT_EQ(hall.own, 0);
}

/**
 * @test A handler of the program's that takes any type is not told the three events that came after 3.3.0; one written
 *       for them is, by a class that has such a template too; a function that bears an event's name is no handler of it
 * @brief Huly QB-1284: a journal of 3.3.0's seven events in one template did not compile, the new events told to it.
 */
TEST(ProgramNames, AQuicHandlerOfAnyTypeIsNotToldTheEventsThatCameAfterIt) {
    namespace n = program_names_test::asked_by_name;
    namespace t = program_names_test;
    {
        t::quic_rig<n::walker, n::journal_host> rig;
        const auto                              kept = rig.host.kept.size();
        EXPECT_GE(kept, 1u) << "the journal was not told the connection: the case proves nothing";
        n::tells_the_new_events(*rig.raw, rig.host, 5);
        EXPECT_EQ(rig.host.kept.size(), kept);
    }
    {
        qb::io::test::FakeQuicBackend *raw = nullptr;
        n::journal_client<n::walker>   client{t::fake_backend(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        n::tells_the_new_events(*raw, client, 0);
        EXPECT_EQ(client.kept.size(), 0u);
    }
    {
        qb::io::test::FakeQuicBackend *raw = nullptr;
        n::journal_client<void>        client{t::fake_backend(raw)};
        ASSERT_TRUE(client.connect(qb::io::uri{"quic://127.0.0.1:4433"}));
        n::tells_the_new_events(*raw, client, 0);
        EXPECT_EQ(client.kept.size(), 0u);
    }
    {
        t::quic_rig<n::walker, n::box_host> rig;
        const auto                          boxed = rig.host.boxed;
        EXPECT_GE(boxed, 1);
        n::tells_the_new_events(*rig.raw, rig.host, 5);
        EXPECT_EQ(rig.host.boxed, boxed);
    }
    {
        t::quic_rig<n::walker, n::sorting_host> rig;
        const auto                              boxed = rig.host.boxed;
        n::tells_the_new_events(*rig.raw, rig.host, 5);
        EXPECT_EQ(rig.host.raised, 1);
        EXPECT_EQ(rig.host.boxed, boxed) << "the one it has no handler for was told to the handler of any type";
    }
    {
        t::quic_rig<n::walker, n::reader_host> rig;
        const auto                             any = rig.host.any;
        n::tells_the_new_events(*rig.raw, rig.host, 5);
        EXPECT_EQ(rig.host.any, any);
        EXPECT_EQ(rig.host.raised, 1);
        EXPECT_EQ(rig.host.stopped, 1);
        EXPECT_GE(rig.host.drains, 1);
    }
    {
        t::quic_rig<n::walker, n::namesake_host> rig;
        n::tells_the_new_events(*rig.raw, rig.host, 5);
        qb::io::test::FakeQuicBackend *next = nullptr;
        rig.host.set_backend(t::fake_backend(next));
        EXPECT_EQ(rig.host.called, 0);
    }
    {
        t::quic_rig<n::walker, n::ledger_host> rig;
        const auto                             written = rig.host.written;
        n::tells_the_new_events(*rig.raw, rig.host, 5);
        EXPECT_EQ(rig.host.written, written + 1);
    }
}

// A namespace `detail` of the program's own, at file scope beside `using namespace qb::io;`: 3.3.0's `qb::io` declares none
// of that name, and none of the headers above gives it one -- the program's would be ambiguous.
namespace detail {
constexpr int level = 3;
}
using namespace qb::io;
static_assert(detail::level == 3);
