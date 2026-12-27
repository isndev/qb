/**
 * @file qb/tests/io/system/session/refused-growth.cpp
 * @brief A buffer the system refuses to grow: the connection that asked ends with ENOMEM, or its call answers it, and the
 *        process goes on (Huly QB-1284).
 *
 * The reads of a stream, the transports' `publish(data, size)` and `file_to_pipe::read()` are `noexcept` and grow a pipe:
 * a refused allocation called std::terminate() there, in 3.3.0 too, and every connection of the process ended with the one
 * that asked. Each site is refused here with the global allocation functions replaced: the next requests of a pipe's size
 * fail on this thread, as many as the case asks, and the others are served.
 *
 * Alone in its binary for that replacement, not registered under the sanitizers whose runtime defines those functions
 * strong (close-after-peer-alloc's gate in CMakeLists.txt).
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (http://www.apache.org/licenses/LICENSE-2.0)
 * @ingroup IO
 */

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/stream.h>
#include <qb/io/system/file.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/tcp.h>
#include <qb/system/allocator/pipe.h>
#ifdef QB_HAS_SSL
#include <qb/io/tcp/ssl/context.h>
#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/transport/stcp.h>

#include "../../shared/ssl_fixtures.h"
#include "../../shared/tls_pump.h"
#endif

#include "../../shared/loopback_fixture.h"
#include "../../shared/quic_test_doubles.h"
#include "qb_test_global_allocation.h" // the twenty global allocation forms, replaced: admit() below refuses some

using namespace std::chrono_literals;

namespace refused_growth_test {

/// A request this large is a pipe's: its first capacity is 4 096 octets, and the loop, the tests and the sessions ask for
/// less in one allocation.
constexpr std::size_t PIPE_SIZED = 5000;

thread_local int  spared = 0;     ///< Requests of a pipe's size to serve before the first one refused on this thread.
thread_local int  left   = 0;     ///< Those still to refuse after them.
thread_local int  asked  = 0;     ///< Those seen while armed, refused and served.
thread_local bool armed  = false; ///< Whether a `refusing` lives.

/// While it lives, `count` requests of a pipe's size are refused on this thread, after the first `served` ones; the others are
/// served.
struct refusing {
    explicit refusing(int count, int served = 0) noexcept {
        spared = served;
        left   = count;
        asked  = 0;
        armed  = true;
    }
    ~refusing() {
        armed = false;
    }
};

} // namespace refused_growth_test

bool
qb::test::global_allocation::admit(std::size_t const size) noexcept {
    using namespace refused_growth_test;
    if (!armed || size < PIPE_SIZED)
        return true;
    ++asked;
    if (spared != 0) {
        --spared;
        return true;
    }
    if (left == 0)
        return true;
    --left;
    return false;
}

namespace refused_growth_test {

using char_pipe = qb::allocator::pipe<char>;

/// What a pipe holds.
std::string
held(char_pipe const &p) {
    return {p.begin(), p.size()};
}

const std::string LARGE(20000, 'p'); ///< More than a pipe's first capacity.

/// A transport's I/O of the test's own: what is read from it is a run of 'x'.
struct Memory {
    int reads = 0;
    int
    read(char *data, std::size_t const size) noexcept {
        ++reads;
        std::memset(data, 'x', size);
        return static_cast<int>(size);
    }
    int
    write(char const *, std::size_t const size) noexcept {
        return static_cast<int>(size);
    }
    void
    close() noexcept {}
};

/// A connection of each stream transport: the test's side, and the session's transport.
struct Tcp {
    using transport = qb::io::transport::tcp;
    using socket    = qb::io::tcp::socket;
    qb::io::tcp::listener listener;

    bool
    listens() {
        return listener.listen_v4(0, "127.0.0.1") == qb::io::SocketStatus::Done;
    }
    bool
    connects(socket &peer, socket &session) {
        return peer.connect_v4("127.0.0.1", listener.local_endpoint().port()) == qb::io::SocketStatus::Done
               && qb::io::test::accept_within(listener, session) && peer.set_nonblocking(true) == 0 && session.set_nonblocking(true) == 0;
    }
};

#ifdef QB_HAS_SSL
struct Tls {
    using transport = qb::io::transport::stcp;
    using socket    = qb::io::tcp::ssl::socket;
    qb::io::tcp::ssl::listener listener{qb::io::ssl::Context::server(qb::io::test::ssl_resource_path("cert.pem"),
                                                                     qb::io::test::ssl_resource_path("key.pem"))};

    bool
    listens() {
        return qb::io::test::require_ssl_files() && listener.listen_v4(0, "127.0.0.1") == qb::io::SocketStatus::Done;
    }
    bool
    connects(socket &peer, socket &session) {
        qb::io::test::tls_pair pair;
        pair.client.set_insecure();
        const auto open = qb::io::test::open_tls_connection(listener, listener.local_endpoint().port(), pair);
        const auto done = open ? qb::io::test::complete_tls_handshake(pair) : open;
        EXPECT_TRUE(done);
        peer    = std::move(pair.client);
        session = std::move(pair.server);
        return static_cast<bool>(done);
    }
};
#endif

/// Whether every octet of `text` left on `peer`.
template <typename Socket>
bool
sends(Socket &peer, std::string_view text) {
    return peer.write(text.data(), text.size()) == static_cast<int>(text.size());
}

/// Whether octets of the peer's wait on `socket`, within a bound.
template <typename Socket>
bool
has_input(Socket &socket) {
    return qb::io::test::wait_acceptable_within(socket.native_handle()); // a select() for reading
}

/// A session of either kind, over an object that reads and writes, or that reads alone.
template <typename Kind, template <typename> class Base>
class Session
    : public Base<Session<Kind, Base>>
    , public Kind::transport {
public:
    using Protocol = qb::protocol::text::command<Session>;

    std::string     heard;         ///< The messages it was given, each with a ';'.
    std::string     answer;        ///< What it publishes for the message "answer", its memory refused.
    int             ends   = 0;    ///< Times it was told its end.
    int             reason = 1000; ///< The end's reason...
    std::error_code error;         ///< ...and error.

    Session() {
        this->template switch_protocol<Protocol>(*this);
    }
    void
    on(typename Protocol::message &&message) {
        heard += message.text;
        heard += ';';
        if constexpr (std::is_base_of_v<qb::io::async::io<Session>, Session>) {
            if (message.text == "answer") {
                refusing const once{1};
                *this << answer;
            }
        }
    }
    void
    on(qb::io::async::event::disconnected &&event) {
        ++ends;
        reason = event.reason;
        error  = event.error_code;
    }
};

/// Passes of the loop until `done`, within a bound.
template <typename Done>
bool
run_until(Done const &done) {
    for (const auto until = std::chrono::steady_clock::now() + 5s; std::chrono::steady_clock::now() < until;) {
        qb::io::async::run(EVRUN_NOWAIT);
        if (done())
            return true;
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

/// The end of `session`: once, with the system's refusal for its error, told as a connection's error is.
template <typename Ended>
void
ended_with_enomem(Ended const &session) {
    EXPECT_EQ(session.ends, 1);
    EXPECT_EQ(session.reason, static_cast<int>(qb::io::async::event::disconnect_reason::peer_closed));
    EXPECT_EQ(session.error.value(), qb::io::socket_error_no_memory) << session.error.message();
}

template <typename Kind>
class RefusedGrowth : public ::testing::Test {
protected:
    Kind kind;

    void
    SetUp() override {
        qb::io::async::init();
        ASSERT_TRUE(kind.listens());
    }

    /// The session's first read is refused the memory of its buffer.
    template <template <typename> class Base>
    void
    a_session_ends() {
        typename Kind::socket peer;
        Session<Kind, Base>   session;
        ASSERT_TRUE(kind.connects(peer, session.transport()));
        session.start();
        ASSERT_TRUE(sends(peer, "hello\n"));
        {
            refusing const once{1};
            EXPECT_TRUE(run_until([&] { return session.ends != 0; })) << "the session did not end";
            EXPECT_EQ(asked, 1);
        }
        ended_with_enomem(session);
        EXPECT_EQ(session.heard, "");
    }

    /// Two sessions grow in one pass of the loop, the first refused, whichever it is.
    template <template <typename> class Base>
    void
    a_second_session_is_served() {
        typename Kind::socket peers[2];
        Session<Kind, Base>   sessions[2];
        for (int i : {0, 1}) {
            ASSERT_TRUE(kind.connects(peers[i], sessions[i].transport()));
            sessions[i].start();
        }
        for (auto &peer : peers)
            ASSERT_TRUE(sends(peer, "hello\n"));
        for (auto &session : sessions)
            ASSERT_TRUE(has_input(session.transport())) << "nothing arrived";
        {
            refusing const first{1};
            qb::io::async::run(EVRUN_NOWAIT);
            ASSERT_EQ(asked, 2) << "the two sessions did not grow in this pass: the case proves nothing";
        }
        ASSERT_EQ(sessions[0].heard + sessions[1].heard, "hello;") << "one is served in the pass the other is refused in";
        const int served = sessions[0].heard.empty() ? 1 : 0, refused = 1 - served;
        EXPECT_TRUE(run_until([&] { return sessions[refused].ends != 0; })) << "the refused session did not end";
        ended_with_enomem(sessions[refused]);
        ASSERT_TRUE(sends(peers[served], "again\n"));
        EXPECT_TRUE(run_until([&] { return sessions[served].heard == "hello;again;"; })) << sessions[served].heard;
        EXPECT_EQ(sessions[served].ends, 0);
    }
};

struct kind_name {
    template <typename Kind>
    static std::string
    GetName(int) {
        return std::is_same_v<Kind, Tcp> ? "Tcp" : "Tls";
    }
};

#ifdef QB_HAS_SSL
using Kinds = ::testing::Types<Tcp, Tls>;
#else
using Kinds = ::testing::Types<Tcp>;
#endif
TYPED_TEST_SUITE(RefusedGrowth, Kinds, kind_name);

template <typename Stream>
void
a_publish_answers_null() {
    Stream stream;
    ASSERT_NE(stream.publish("kept", 4), nullptr);
    {
        refusing const once{1};
        qb::io::socket::set_last_errno(0);
        const char *const place = stream.publish(LARGE.data(), LARGE.size());
        const int         error = qb::io::socket::get_last_errno();
        EXPECT_EQ(place, nullptr);
        EXPECT_EQ(error, qb::io::socket_error_no_memory);
        EXPECT_EQ(asked, 1);
    }
    EXPECT_EQ(held(stream.out()), "kept");
    ASSERT_NE(stream.publish(LARGE.data(), LARGE.size()), nullptr);
    EXPECT_EQ(held(stream.out()), "kept" + LARGE);
}

} // namespace refused_growth_test

using namespace refused_growth_test;

// ---------------------------------------------------------------------------
// The pipe
// ---------------------------------------------------------------------------

TEST(RefusedPipeGrowth, TakeBackSaysSoAndThePipeIsAsItWas) {
    char_pipe p;
    p << std::string_view{"kept"};
    const auto  capacity = p.capacity();
    const auto *begin    = p.begin();
    char       *place    = p.begin();
    {
        refusing const once{1};
        EXPECT_FALSE(p.take_back(LARGE.size(), place));
        EXPECT_EQ(asked, 1);
    }
    EXPECT_EQ(place, nullptr);
    EXPECT_EQ(held(p), "kept");
    EXPECT_EQ(p.capacity(), capacity);
    EXPECT_EQ(p.begin(), begin);

    ASSERT_TRUE(p.take_back(LARGE.size(), place)); // the system has the memory again
    std::memcpy(place, LARGE.data(), LARGE.size());
    EXPECT_EQ(held(p), "kept" + LARGE);
}

TEST(RefusedPipeGrowth, TakeBackAsksForNothingWhereThePipeHasRoom) {
    char_pipe      p;
    const auto     capacity = p.capacity();
    char          *place    = nullptr;
    refusing const any{1000};
    ASSERT_TRUE(p.take_back(capacity - 4, place)); // the room after the last element
    EXPECT_EQ(place, p.begin());
    std::memcpy(p.end() - 4, "kept", 4);
    p.free_front(capacity - 8);
    ASSERT_TRUE(p.take_back(100, place)); // the room before the first: the elements are moved to the front
    EXPECT_EQ(place, p.begin() + 4);
    EXPECT_EQ(std::string_view(p.begin(), 4), "kept");
    EXPECT_EQ(p.capacity(), capacity);
    EXPECT_EQ(asked, 0);
}

// The pipe doubled its next growth before it asked for the memory: each refusal doubled what the next growth took.
TEST(RefusedPipeGrowth, ARefusalDoesNotMakeTheNextGrowthLarger) {
    char_pipe never_refused;
    never_refused << std::string_view{LARGE};
    char_pipe thrown, answered;
    for (int i = 0; i != 6; ++i) {
        refusing const both{2};
        EXPECT_THROW(thrown << std::string_view{LARGE}, std::bad_alloc);
        char *place = nullptr;
        EXPECT_FALSE(answered.take_back(LARGE.size(), place));
        EXPECT_EQ(asked, 2);
    }
    for (int growth : {1, 2}) {
        SCOPED_TRACE(growth);
        if (growth == 2)
            never_refused << std::string_view{LARGE};
        thrown << std::string_view{LARGE};
        answered << std::string_view{LARGE};
        EXPECT_EQ(thrown.capacity(), never_refused.capacity());
        EXPECT_EQ(answered.capacity(), never_refused.capacity());
    }
    EXPECT_EQ(held(thrown), LARGE + LARGE);
    EXPECT_EQ(held(answered), LARGE + LARGE);
}

// A size the pipe itself refuses asks for no memory. It left the pipe at the end of its growths: every later one threw.
TEST(RefusedPipeGrowth, ASizeNoMemoryHoldsLeavesThePipeAbleToGrow) {
    char_pipe p;
    p << std::string_view{"kept"};
    EXPECT_THROW(p.reserve(static_cast<std::size_t>(-1) / 2), std::bad_alloc);
    char *place = nullptr;
    EXPECT_FALSE(p.take_back(static_cast<std::size_t>(-1) / 2, place));
    ASSERT_NO_THROW(p << std::string_view{LARGE});
    EXPECT_EQ(held(p), "kept" + LARGE);
}

// ---------------------------------------------------------------------------
// The streams
// ---------------------------------------------------------------------------

TEST(RefusedStreamGrowth, AReadAnswersEnomemAndReadsNothing) {
    qb::io::istream<Memory> stream;
    stream.in() << std::string_view{"kept"};
    {
        refusing const once{1};
        qb::io::socket::set_last_errno(0);
        const int ret   = stream.read();
        const int error = qb::io::socket::get_last_errno();
        EXPECT_EQ(ret, -1);
        EXPECT_EQ(error, qb::io::socket_error_no_memory);
        EXPECT_EQ(asked, 1);
    }
    EXPECT_EQ(stream.transport().reads, 0) << "octets were taken off the transport with no room for them";
    EXPECT_EQ(held(stream.in()), "kept");
    const int ret = stream.read();
    ASSERT_GT(ret, 0);
    EXPECT_EQ(held(stream.in()), "kept" + std::string(static_cast<std::size_t>(ret), 'x'));
}

TEST(RefusedStreamGrowth, AnOutputStreamsPublishAnswersNullAndQueuesNothing) {
    a_publish_answers_null<qb::io::ostream<Memory>>();
}

TEST(RefusedStreamGrowth, AStreamsPublishAnswersNullAndQueuesNothing) {
    a_publish_answers_null<qb::io::stream<Memory>>();
}

class QuicSession : public qb::io::use<QuicSession>::quic::session {
public:
    explicit QuicSession(std::uint64_t const stream)
        : client(stream) {}
};

// Its queue is its own, its publish() that of the stream transports: refused, it answers as theirs and the session goes on.
TEST(RefusedStreamGrowth, AQuicSessionsPublishAnswersNullAndQueuesNothing) {
    QuicSession session{0};
    ASSERT_NE(session.publish("kept", std::size_t{4}), nullptr);
    {
        refusing const once{1};
        qb::io::socket::set_last_errno(0);
        const char *place = nullptr;
        ASSERT_NO_THROW(place = session.publish(LARGE.data(), LARGE.size()));
        const int error = qb::io::socket::get_last_errno();
        EXPECT_EQ(place, nullptr);
        EXPECT_EQ(error, qb::io::socket_error_no_memory);
        EXPECT_EQ(asked, 1);
    }
    EXPECT_EQ(held(session.out()), "kept");
    EXPECT_TRUE(session.is_connected()) << "a publish the system refuses ended the session";
    EXPECT_NE(session.publish(LARGE.data(), LARGE.size()), nullptr);
    EXPECT_EQ(held(session.out()), "kept" + LARGE);
}

namespace refused_growth_test {

/// What a QUIC stream's session heard, kept past the session.
struct StreamLog {
    std::string     heard;         ///< Its data, each piece with a ';': the text when it is short, its size otherwise.
    int             ends   = 0;    ///< Times it was told its end.
    int             reason = 1000; ///< The end's reason...
    std::error_code error;         ///< ...and error.
};

class QuicStreams;

/// A raw stream session: it takes what comes as it comes.
class QuicStream : public qb::io::use<QuicStream>::quic::client<QuicStreams> {
public:
    using Base = qb::io::use<QuicStream>::quic::client<QuicStreams>;
    using Base::Base;
    void on(qb::io::async::event::pending_read &&event);
    void on(qb::io::async::event::disconnected &&event);
};

class QuicStreams : public qb::io::async::quic::server<QuicStreams, QuicStream> {
public:
    using Base = qb::io::async::quic::server<QuicStreams, QuicStream>;
    using Base::Base;
    std::map<std::uint64_t, StreamLog> logs; ///< By stream id.
};

void
QuicStream::on(qb::io::async::event::pending_read &&) {
    auto &log = server().logs[id()];
    log.heard += in().size() < 100 ? held(in()) : std::to_string(in().size());
    log.heard += ';';
    flush(in().size());
}

void
QuicStream::on(qb::io::async::event::disconnected &&event) {
    auto &log = server().logs[id()];
    ++log.ends;
    log.reason = event.reason;
    log.error  = event.error_code;
}

/// `text` for stream `stream` of the connection 5, as the backend delivers it.
qb::io::quic::backend_event
stream_data(std::uint64_t const stream, std::string_view const text) {
    const auto *const at = reinterpret_cast<std::byte const *>(text.data());
    return {qb::io::quic::backend_event::kind::stream_data, 5, stream, 0, {}, {at, at + text.size()}};
}

} // namespace refused_growth_test

// The input of a QUIC session grows under what the backend delivered: the one the system refuses ends as a stream
// transport's, once; its stream is reset, and every octet that came for it is given back to its peer's window, what its
// batch still held included. One that grows in the same batch is served, whichever of the two grows first (Huly QB-1397).
TEST(RefusedStreamGrowth, AQuicSessionWhoseInputIsRefusedEndsAndItsStreamIsReset) {
    for (int const refused : {1, 2}) {
        SCOPED_TRACE("growth refused: " + std::to_string(refused) + " of 2");
        auto        backend = std::make_unique<qb::io::test::FakeQuicBackend>();
        auto       &wire    = *backend;
        QuicStreams server{std::move(backend)};
        ASSERT_TRUE(server.listen(qb::io::uri{"quic://127.0.0.1:0"}, "", ""));
        wire.queued_events.push_back({qb::io::quic::backend_event::kind::connected, 5, 0, 0, "h3", {}});
        for (std::uint64_t const stream : {0u, 4u})
            wire.queued_events.push_back(stream_data(stream, "one"));
        server.poll();
        ASSERT_EQ(server.logs[0].heard, "one;");
        ASSERT_EQ(server.logs[4].heard, "one;");

        // Stream 0 grows first.
        std::uint64_t const ends   = refused == 1 ? 0 : 4;
        std::uint64_t const served = 4 - ends;
        for (std::uint64_t const stream : {0u, 4u}) {
            wire.queued_events.push_back(stream_data(stream, LARGE));
            wire.queued_events.push_back(stream_data(stream, "three"));
        }
        {
            refusing const once{1, refused - 1};
            EXPECT_NO_THROW(server.poll()) << "one stream's refused growth went out of the endpoint's drain";
            EXPECT_EQ(asked, 2) << "the two sessions did not grow in this batch: the case proves nothing";
        }
        ended_with_enomem(server.logs[ends]);
        EXPECT_EQ(server.logs[ends].heard, "one;") << "it was given what follows a hole in its stream";
        EXPECT_EQ(server.stream_session(5, ends), nullptr);
        EXPECT_EQ(wire.reset_stream_calls, 1);
        EXPECT_EQ(wire.reset_stream_id, ends);
        EXPECT_EQ(server.logs[served].heard, "one;20000;three;");
        std::uint64_t const came = 2 * (3 + LARGE.size() + 5);
        EXPECT_EQ(wire.extended_bytes, came) << "octets of a session that ended never given back";

        server.poll(); // the close of the reset stream, and nothing more for its session
        wire.queued_events.push_back(stream_data(served, "more"));
        server.poll();
        EXPECT_EQ(server.logs[ends].ends, 1);
        EXPECT_EQ(wire.reset_stream_calls, 1);
        EXPECT_EQ(server.logs[served].heard, "one;20000;three;more;");
        EXPECT_EQ(server.logs[served].ends, 0);
        EXPECT_EQ(wire.extended_bytes, came + 4);
    }
}

// file_to_pipe asks for what is left of the file in one growth: a file is as large as whoever wrote it made it.
TEST(RefusedStreamGrowth, AFileToAPipeAnswersEnomemAndClosesTheFile) {
    const auto path = std::filesystem::temp_directory_path()
                      / ("qb-refused-growth-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    struct removed_at_the_end {
        std::filesystem::path const &path;
        ~removed_at_the_end() {
            std::error_code ignored;
            std::filesystem::remove(path, ignored);
        }
    } const guard{path};
    std::ofstream(path, std::ios::binary) << LARGE;

    char_pipe p;
    p << std::string_view{"kept"};
    qb::io::sys::file_to_pipe reader{p};
    ASSERT_TRUE(reader.open(path));
    {
        refusing const once{1};
        errno           = 0;
        const int ret   = reader.read();
        const int error = errno;
        EXPECT_EQ(ret, -1);
        EXPECT_EQ(error, ENOMEM);
        EXPECT_EQ(asked, 1);
    }
    EXPECT_FALSE(reader.is_open());
    EXPECT_EQ(held(p), "kept");
    ASSERT_TRUE(reader.open(path));
    EXPECT_EQ(reader.read_all(), static_cast<int>(LARGE.size()));
    EXPECT_EQ(held(p), "kept" + LARGE);
}

// ---------------------------------------------------------------------------
// The connections
// ---------------------------------------------------------------------------

// The octets wait where they are, in the socket or in the TLS session, and the next read takes them.
TYPED_TEST(RefusedGrowth, AReadOfTheTransportAnswersEnomemAndLosesNothing) {
    typename TypeParam::socket    peer;
    typename TypeParam::transport transport;
    ASSERT_TRUE(this->kind.connects(peer, transport.transport()));
    transport.in() << std::string_view{"kept "};
    ASSERT_TRUE(sends(peer, "hello"));
    ASSERT_TRUE(has_input(transport.transport())) << "nothing arrived";
    {
        refusing const once{1};
        qb::io::socket::set_last_errno(0);
        const int ret   = transport.read();
        const int error = qb::io::socket::get_last_errno();
        EXPECT_EQ(ret, -1);
        EXPECT_EQ(error, qb::io::socket_error_no_memory);
        EXPECT_EQ(asked, 1);
    }
    EXPECT_EQ(held(transport.in()), "kept ");
    EXPECT_TRUE(run_until([&] { return transport.read() != 0; })) << "the octets are gone";
    EXPECT_EQ(held(transport.in()), "kept hello");
}

TYPED_TEST(RefusedGrowth, ASessionWhoseInputIsRefusedEndsWithEnomem) {
    this->template a_session_ends<qb::io::async::io>();
}

TYPED_TEST(RefusedGrowth, AReadOnlySessionWhoseInputIsRefusedEndsWithEnomem) {
    this->template a_session_ends<qb::io::async::input>();
}

TYPED_TEST(RefusedGrowth, ASecondSessionThatGrowsInTheSamePassIsServed) {
    this->template a_second_session_is_served<qb::io::async::io>();
}

TYPED_TEST(RefusedGrowth, ASecondReadOnlySessionThatGrowsInTheSamePassIsServed) {
    this->template a_second_session_is_served<qb::io::async::input>();
}

// An answer with no memory for it: `*this << x` throws, and its session ends as for any throw of its handler. The other
// goes on.
TYPED_TEST(RefusedGrowth, AnAnswerWithNoMemoryForItEndsItsSessionAlone) {
    typename TypeParam::socket            peers[2];
    Session<TypeParam, qb::io::async::io> sessions[2];
    for (int i : {0, 1}) {
        ASSERT_TRUE(this->kind.connects(peers[i], sessions[i].transport()));
        sessions[i].answer = LARGE;
        sessions[i].start();
    }
    ASSERT_TRUE(sends(peers[0], "answer\n"));
    EXPECT_TRUE(run_until([&] { return sessions[0].ends != 0; })) << "the session did not end";
    EXPECT_EQ(asked, 1);
    EXPECT_EQ(sessions[0].ends, 1);
    EXPECT_EQ(sessions[0].reason, static_cast<int>(qb::io::async::event::disconnect_reason::handler_error));
    ASSERT_TRUE(sends(peers[1], "hello\n"));
    EXPECT_TRUE(run_until([&] { return sessions[1].heard == "hello;"; })) << sessions[1].heard;
    EXPECT_EQ(sessions[1].ends, 0);
}

// No in-file main(): links the framework's shared gtest-main.
