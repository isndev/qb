/**
 * @file qb/tests/io/system/session/raw-output-drains.cpp
 * @brief Output a write pass leaves queued is WATCHED for, on a stream transport as on a datagram's
 *        (Huly QB-1284).
 *
 * The handler of a message may build its answer through the raw `out()` -- neither `publish()` nor `ready_to_write()`,
 * which watch writability at once. The write half of the read's dispatch writes it, in ONE `write()`: a stream's write
 * is one send. When the socket takes PART of it -- an answer past its send buffer -- the rest stays queued, and nothing
 * watched writability for it on a plain stream transport: it waited for the connection's next read, for ever from a
 * peer that reads its answer before it sends anything more (3.3 and before the same; a would-block watched, a partial
 * send did not). The write pass now watches writability for what it leaves, on every transport.
 *
 * Which of the shapes below are 3.3's and develop's as published, and which are this release's alone:
 * a raw build past the send buffer, through the library's write or a throttled one, and the close asked at
 * the read's end are 3.3's -- witnessed by a RUN on develop as published (4401d31df: the same handlers, 425,984 of
 * 4,194,304 octets read, then nothing) --; the SUSPENSION (`pause_reading()`) is 3.4's own, so its two cases are red
 * without the watch on 3.4's code alone: no published tree has the call.
 *
 * A case through the library's `write()` asserts the PARTIAL send only where a system gives one (a POSIX TCP socket).
 * Where the socket takes the answer whole -- Windows; a TLS session, whose records OpenSSL hands over as it can -- the
 * case still proves the answer arrives and says that it proved LESS: a line on stdout and a `partial_send` property
 * -- and which of the two it met: a write that took ALL of the
 * answer left nothing to watch for; one that took NONE of it left all of it queued, and the watch is asserted for it.
 *
 * What is held here, over TCP and over TLS, where `rearm_queued_output()` watches (3.4: 3.3.0 stalled there too):
 *  - a raw build past the socket's send buffer arrives whole, the peer only reading; the drain goes back to
 *    readability alone, one `eos`, and the session reads on;
 *  - the same with the session's reading SUSPENDED by the handler (`pause_reading()`): writability on, readability
 *    off, and nothing watched once it has drained;
 *  - the same when the END of the read (`on(event::eof)`) asks `close_after_deliver()`: the drain finishes, then the
 *    close -- and, a pin, when the handler asks it: the read pass asked writability there already;
 *  - a pin: a handler that `disconnect()`s after its raw build aborts, as before -- the session ends at once, what its
 *    one write did not take is dropped; and one that the end of the read disconnects ends the same;
 *  - the same shapes through a session whose `write()` hands its socket a bounded part of the queue a call: a partial
 *    send on every system (a Windows loopback socket takes a send of any size whole).
 *
 * Both ends live on the test thread: the server and its one session on this thread's loop, the client a raw socket
 * that sends ONE request line and then only reads. Everything TLS is under `QB_HAS_SSL`.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Tests
 */

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/system/sys__socket.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#ifdef QB_HAS_SSL
#include <openssl/ssl.h>

#include <qb/io/tcp/ssl/listener.h>
#include <qb/io/tcp/ssl/socket.h>
#endif

#include "../../shared/coroutine_test_support.h"
#ifdef QB_HAS_SSL
#include "../../shared/ssl_fixtures.h"
#endif

using namespace qb::io;
using namespace std::chrono_literals;
using qb::io::test::pump_until;
#ifdef QB_HAS_SSL
using qb::io::test::require_ssl_files;
using qb::io::test::ssl_resource_path;
#endif

namespace raw_output_drains_test {

using steady = std::chrono::steady_clock;

/// The answer to a request: far past what a loopback socket takes in one send once its buffers are set.
constexpr std::size_t kAnswer = std::size_t{4} << 20;
/// The answer of a throttled session, and the most its `write()` hands the socket a call: sixteen writes.
constexpr std::size_t kThrottledAnswer = std::size_t{256} << 10, kThrottle = std::size_t{16} << 10;
/// The send buffer asked for the session's socket, and the receive buffer asked for the client's: a sixteenth of the
/// answer each, so that one send takes PART of it wherever a system honours them -- and several of a loopback's
/// largest segments, so that the rest flows at once (a buffer under one segment's size leaves each small segment
/// waiting for the acknowledgement of the one before it: a 4 MiB answer took more than twenty seconds through 8 KiB).
constexpr int kSocketBuffer = 256 << 10;

/// `size` octets that tell a truncation and a shift apart.
std::string
pattern(std::size_t size) {
    std::string out(size, '\0');
    for (std::size_t i = 0; i < size; ++i)
        out[i] = static_cast<char>('a' + static_cast<int>((i * 7u + i / 251u) % 26u));
    return out;
}

/// What the session of a case is told to do, and what it saw. Everything runs on the test thread.
struct Probe {
    std::size_t answer = kAnswer; ///< the octets a handler queues
    std::size_t cap    = 0;       ///< a throttled session's `write()` hands its socket that many octets a call at most

    int         handled        = 0; ///< request lines handed to the session
    int         eos            = 0;
    int         pending_writes = 0; ///< `pending_write` events: a write pass that left output queued
    int         writes         = 0; ///< a throttled session's `write()` calls
    int         partial_writes = 0; ///< ... of which a positive count that left output queued
    int         disconnections = 0;
    int         reason         = 0;
    std::size_t queued_at_end  = 0; ///< what the session still had queued when it ended
};

Probe g_probe;

template <typename SessionT, typename Accept>
class Server;

/// What a session answers, whatever its `write()`: each request is a line.
///   "raw"             the answer through the raw `out()`: neither `publish()` nor `ready_to_write()`
///   "raw-pause"       the same, then `pause_reading()`
///   "raw-close"       the same, then `close_after_deliver()`
///   "raw-eof-close"   the same; the END of this read (`on(event::eof)`) calls `close_after_deliver()`
///   "raw-disconnect"  the same, then `disconnect()`
///   "raw-eof-disconnect"  the same; the end of this read calls `disconnect()`
///   "published"       the answer through `*this << x`, which watches writability itself
///   anything else     nothing: the session read a line
/// The session classes below declare `Protocol` and the handler of its message themselves, and hand the line to
/// `answer()`: the protocol's message type asks for the session's own bases (the protocol befriends
/// `Session::base_io_t`), which a class the session derives from cannot name in a declaration.
template <typename Self, typename Transport, typename Accept>
class Answers : public async::tcp::client<Self, Transport, Server<Self, Accept>> {
    using base_t = async::tcp::client<Self, Transport, Server<Self, Accept>>;

    bool _close_at_eof      = false;
    bool _disconnect_at_eof = false;

public:
    explicit Answers(Server<Self, Accept> &server)
        : base_t(server) {}

    /// What the session still has queued: its transport is a private base of a session, whose `out()` is public.
    [[nodiscard]] std::size_t
    queued() noexcept {
        return this->out().size();
    }

    /// A request line, as the session's handler hands it over.
    void
    answer(std::string_view asked) {
        ++g_probe.handled;
        if (asked == "published") {
            static_cast<Self &>(*this) << pattern(g_probe.answer);
            return;
        }
        if (asked.substr(0, 3) != "raw")
            return;
        this->out() << pattern(g_probe.answer); // a raw build: nothing is asked of the loop for it
        if (asked == "raw-pause")
            this->pause_reading();
        else if (asked == "raw-close")
            this->close_after_deliver();
        else if (asked == "raw-eof-close")
            _close_at_eof = true;
        else if (asked == "raw-disconnect")
            this->disconnect();
        else if (asked == "raw-eof-disconnect")
            _disconnect_at_eof = true;
    }

    /// The end of a read that left no octet: after the handler of the message, before the dispatch's write half.
    void
    on(async::event::eof &&) {
        if (std::exchange(_close_at_eof, false))
            this->close_after_deliver();
        if (std::exchange(_disconnect_at_eof, false))
            this->disconnect();
    }

    void
    on(async::event::eos &&) {
        ++g_probe.eos;
    }

    void
    on(async::event::pending_write &&) {
        ++g_probe.pending_writes;
    }

    void
    on(async::event::disconnected const &event) {
        ++g_probe.disconnections;
        g_probe.reason        = event.reason;
        g_probe.queued_at_end = queued();
    }
};

/// A session as the library writes it: its `write()` is its transport's own -- one send of everything queued.
template <typename Transport, typename Accept>
class Session final : public Answers<Session<Transport, Accept>, Transport, Accept> {
public:
    using Protocol = qb::protocol::text::command<Session>;
    using Answers<Session<Transport, Accept>, Transport, Accept>::Answers;
    using Answers<Session<Transport, Accept>, Transport, Accept>::on;

    void
    on(typename Protocol::message &&msg) {
        this->answer(msg.text);
    }
};

/// A transport whose write hands its socket at most g_probe.cap octets. Count attempts and partial
/// writes at that boundary, where the component sends, even if the application has its own write.
template <typename Transport>
class ThrottledTransport : public Transport {
public:
    [[nodiscard]] int
    write() noexcept {
        auto &queue = this->out();
        ++g_probe.writes;
        if (!queue.size())
            return 0;
        const std::size_t part = g_probe.cap != 0 ? std::min<std::size_t>(queue.size(), g_probe.cap) : queue.size();
        const int         ret  = this->transport().write(queue.begin(), part);
        if (ret > 0) {
            if (static_cast<std::size_t>(ret) != queue.size())
                queue.free_front(static_cast<std::size_t>(ret));
            else
                queue.reset();
            if (queue.size() != 0)
                ++g_probe.partial_writes;
        }
        return ret;
    }
};

template <typename Transport, typename Accept>
class Throttled final : public Answers<Throttled<Transport, Accept>, ThrottledTransport<Transport>, Accept> {
public:
    using Protocol = qb::protocol::text::command<Throttled>;
    using Answers<Throttled<Transport, Accept>, ThrottledTransport<Transport>, Accept>::Answers;
    using Answers<Throttled<Transport, Accept>, ThrottledTransport<Transport>, Accept>::on;

    void
    on(typename Protocol::message &&msg) {
        this->answer(msg.text);
    }
};

template <typename SessionT, typename Accept>
class Server : public async::tcp::server<Server<SessionT, Accept>, SessionT, Accept> {
public:
    /// The session is started, its socket installed: a send buffer far shorter than the answer, which is taken in part
    /// (a system may round the size, and Windows takes a send of any size whole all the same). Its linger is a bound no
    /// wait of a case reaches: a close that waits for its peer ends on its peer's end alone, or fails the case.
    void
    on(SessionT &session) {
        session.set_linger(1h);
        const int size = kSocketBuffer;
        static_cast<void>(qb::io::socket::set_optval(session.transport().native_handle(), SOL_SOCKET, SO_SNDBUF, size));
    }
};

/// Whether @p Transport is TLS, asked outside the session (MSVC: read-suspension.cpp says why).
template <typename Transport>
inline constexpr bool is_tls_transport = Transport::is_secure();

/// A listening server, its one session, and the raw client end the case writes its one request to and reads from.
template <template <typename, typename> class SessionOf, typename Transport, typename Accept>
class Link {
    using session_t = SessionOf<Transport, Accept>;
    using Peer      = typename Transport::transport_io_type;

    Server<session_t, Accept> _server;
    Peer                      _peer;

public:
    [[nodiscard]] ::testing::AssertionResult
    open(std::size_t answer = kAnswer, std::size_t cap = 0) {
        g_probe        = Probe{};
        g_probe.answer = answer;
        g_probe.cap    = cap;
        async::init();
#ifdef QB_HAS_SSL
        if constexpr (Accept::is_secure()) {
            if (!require_ssl_files())
                return ::testing::AssertionFailure() << "shipped SSL cert/key not found at " << ssl_resource_path("cert.pem");
            _server.transport().init(ssl::Context::server(ssl_resource_path("cert.pem"), ssl_resource_path("key.pem")));
        }
#endif
        if (_server.transport().listen_v4(0, "127.0.0.1") != 0)
            return ::testing::AssertionFailure() << "listen_v4 failed";
        const auto port = _server.transport().local_endpoint().port();
        _server.start();

        if constexpr (Transport::is_secure()) {
            _peer.set_insecure(); // self-signed local cert
            const int ret = _peer.n_connect(qb::io::endpoint{"127.0.0.1", port}, "localhost");
            if (ret != 0 && !qb::io::socket_no_error(qb::io::socket::get_last_errno()))
                return ::testing::AssertionFailure() << "n_connect failed: " << ret;
        } else {
            if (_peer.connect_v4("127.0.0.1", port) != 0)
                return ::testing::AssertionFailure() << "connect_v4 failed";
            _peer.set_nonblocking(true);
        }
        // What the client has not read is all its socket holds of the answer: far less than the answer.
        const int size = kSocketBuffer;
        static_cast<void>(qb::io::socket::set_optval(_peer.native_handle(), SOL_SOCKET, SO_RCVBUF, size));
        // The session's side of the handshake runs on this thread's loop, the client's here.
        const auto deadline = steady::now() + 30s;
        for (;;) {
            async::run_for(1ms);
            bool up = _server.session_count() == 1u;
            if constexpr (Transport::is_secure()) {
                if (!_peer.handshake_complete() && _peer.handshake_status() < 0)
                    return ::testing::AssertionFailure() << "client handshake failed: " << _peer.get_last_ssl_error_string();
                up = up && _peer.handshake_complete() && !session()->transport().handshaking();
            }
            if (up)
                return ::testing::AssertionSuccess();
            if (steady::now() >= deadline)
                return ::testing::AssertionFailure() << "no session within the deadline";
        }
    }

    /// The session, while the server holds it.
    [[nodiscard]] auto
    session() {
        return _server.session_count() ? _server.sessions().begin()->second : nullptr;
    }

    /// The client writes `octets` in one write.
    [[nodiscard]] ::testing::AssertionResult
    send(std::string_view octets) {
        const int ret = _peer.write(octets.data(), octets.size());
        if (ret != static_cast<int>(octets.size()))
            return ::testing::AssertionFailure() << "the client's write took " << ret << " of " << octets.size() << " octets";
        return ::testing::AssertionSuccess();
    }

    /// ONE pass of the loop at a time until the session has handled `count` requests: the pass that reads a request
    /// runs its handler and the write half of that dispatch, and nothing after it.
    [[nodiscard]] bool
    pass_until_handled(int count, std::chrono::milliseconds budget = 30s) {
        const auto deadline = steady::now() + budget;
        while (g_probe.handled < count) {
            if (steady::now() >= deadline)
                return false;
            async::run(EVRUN_NOWAIT);
            if (g_probe.handled < count)
                std::this_thread::sleep_for(1ms);
        }
        return true;
    }

    /// The client reads, the loop pumped between two reads, until it holds `wanted` octets, `done()`, the end of a TCP
    /// stream, or `budget` has passed: a wait on a state -- the octets arrived --, never on a clock.
    template <typename Done>
    void
    read_until(std::string &into, std::size_t wanted, Done &&done, std::chrono::milliseconds budget = 30s) {
        static char chunk[65536];
        const auto  deadline = steady::now() + budget;
        while (into.size() < wanted && !done() && steady::now() < deadline) {
            const int ret = _peer.read(chunk, sizeof chunk);
            if (ret > 0) {
                into.append(chunk, static_cast<std::size_t>(ret));
                async::run(EVRUN_NOWAIT);
                continue;
            }
            if constexpr (!Transport::is_secure()) {
                // `tcp::socket::read()` answers -1 at the stream's end too, with no error left: what is not "nothing
                // yet" is the end -- the peer's FIN, or its reset.
                if (!qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()))
                    return;
            }
            async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
    }

    /// The same until the stream's end or `budget`, whatever the session does meanwhile.
    void
    read_to_the_end(std::string &into, std::size_t wanted, std::chrono::milliseconds budget) {
        read_until(into, wanted, [] { return false; }, budget);
    }

    /// The client ends its stream and closes: a `close_notify` and a FIN over TLS, a FIN over TCP.
    void
    end_of_stream() {
        static_cast<void>(_peer.disconnect());
        _peer.close();
    }

    ~Link() {
        static_cast<void>(_peer.disconnect());
        for (int i = 0; i < 10; ++i)
            async::run_for(1ms);
        async::listener::current.clear();
    }
};

/// How much of `got` is the answer's beginning: the first octet that differs, or the shorter length.
std::size_t
matches(std::string const &got, std::string const &answer) {
    const auto at = std::mismatch(got.begin(), got.end(), answer.begin(), answer.end());
    return static_cast<std::size_t>(at.first - got.begin());
}

/// Of octets that are not the answer's: how many, from where to where, the first ones beside the answer's, and where in the
/// answer those that arrived there stand -- an octet that changed, a piece that moved and a piece told twice read apart.
std::string
how_it_differs(std::string const &got, std::string const &answer) {
    const std::size_t first = matches(got, answer);
    const std::size_t both  = std::min(got.size(), answer.size());
    if (first >= both)
        return "one is the beginning of the other";
    std::size_t last = first, count = 0;
    for (std::size_t i = first; i < both; ++i)
        if (got[i] != answer[i]) {
            last = i;
            ++count;
        }
    const std::size_t from  = answer.find(got.substr(first, 64));
    const std::size_t start = first < 16 ? 0 : first - 16;
    return std::to_string(count) + " octets differ, from " + std::to_string(first) + " to " + std::to_string(last) + "; from "
           + std::to_string(start) + " arrived \"" + got.substr(start, 64) + "\" where the answer has \"" + answer.substr(start, 64)
           + "\"; the 64 octets from the first one stand "
           + (from == std::string::npos ? "nowhere in the answer" : "at " + std::to_string(from) + " in the answer");
}

/// The handler of `request` builds its answer through the raw `out()` and the client only reads: the pass that handed
/// the request over has written PART of the answer -- or the case says it proves less, where the socket took it whole
/// --, writability is watched for the rest, and every octet arrives. Returns once the answer was read, or the budget
/// passed (a failure recorded). `io` is open.
template <template <typename, typename> class SessionOf, typename Transport, typename Accept>
void
expect_the_answer_arrives_whole(Link<SessionOf, Transport, Accept> &io, std::string_view request, std::string &got) {
    const std::string answer = pattern(g_probe.answer);
    ASSERT_TRUE(io.send(std::string(request) + "\n"));
    ASSERT_TRUE(io.pass_until_handled(1)) << "the session never handled \"" << request << "\"";
    ASSERT_NE(io.session(), nullptr) << "the session ended in the dispatch of \"" << request << "\"; reason " << g_probe.reason;
    const bool partial = io.session()->queued() != 0u && io.session()->bytes_written() != 0u;
#ifndef _WIN32
    if constexpr (!is_tls_transport<Transport>) {
        // A POSIX socket whose send buffer is a sixteenth of the answer takes part of the answer; so does a throttled
        // session's write on every system.
        ASSERT_TRUE(partial) << "the write half of the dispatch left nothing queued, or wrote nothing (" << io.session()->bytes_written()
                             << " octets written, " << io.session()->queued() << " queued): no partial send, the case proves nothing";
    }
#endif
    if (g_probe.cap != 0) {
        ASSERT_TRUE(partial) << "a throttled write left nothing queued: the case proves nothing";
    }
    // What the case proved, said where a log is read. With no partial send the write took ALL
    // of the answer or NONE of it, and the two prove different things: taken whole, nothing
    // was left for a writability to be watched for, and the case shows only that the answer arrives; with none taken
    // -- a would-block at the first octet -- all of it is queued, and the watch IS asserted just below: what the case
    // does not show is the watch for the rest of a send taken in PART.
    ::testing::Test::RecordProperty("partial_send", partial ? "yes" : "no");
    if (!partial) {
        const bool none_taken = io.session()->queued() != 0u;
        std::printf("[ PROVED LESS ] no partial send on this system for \"%.*s\": %zu octets written, %zu queued after the dispatch -- %s\n",
                    static_cast<int>(request.size()), request.data(), static_cast<std::size_t>(io.session()->bytes_written()),
                    static_cast<std::size_t>(io.session()->queued()),
                    none_taken ? "the write took NONE of the answer: writability is watched for all of it (asserted), not for the rest of a "
                                 "send taken in part"
                               : "the write took ALL of the answer: the case shows that it arrives, not that writability is watched for a "
                                 "rest");
        std::fflush(stdout);
    }
    if (io.session()->queued() != 0u) {
        EXPECT_TRUE(io.session()->is_writing()) << "the write half of the dispatch left " << io.session()->queued()
                                                << " octets queued, and nothing watches writability for them";
    }
    io.read_until(got, answer.size(), [] { return g_probe.disconnections > 0; });
    EXPECT_EQ(got.size(), answer.size()) << "the answer a handler built through the raw out() never arrived whole: " << got.size() << " of "
                                         << answer.size() << " octets, " << (io.session() ? io.session()->queued() : 0u)
                                         << " still queued -- the rest waits for the connection's next read";
    EXPECT_EQ(matches(got, answer), got.size()) << "what arrived is not the answer's beginning: " << how_it_differs(got, answer);
}

// ---- a raw build past the send buffer arrives whole; the drain goes back to readability alone ---------------------

template <template <typename, typename> class SessionOf, typename Transport, typename Accept>
void
expect_a_raw_build_past_the_send_buffer_arrives_whole(std::size_t answer, std::size_t cap) {
    Link<SessionOf, Transport, Accept> io;
    ASSERT_TRUE(io.open(answer, cap));
    std::string got;
    ASSERT_NO_FATAL_FAILURE(expect_the_answer_arrives_whole(io, "raw", got));
    ASSERT_EQ(got.size(), answer);
    // The drain: one eos, readability alone again, and the session reads on.
    EXPECT_TRUE(pump_until([&] { return g_probe.eos > 0; })) << "the drain of the answer handed no eos";
    ASSERT_NE(io.session(), nullptr) << "the session ended; reason " << g_probe.reason;
    EXPECT_EQ(io.session()->queued(), 0u);
    EXPECT_FALSE(io.session()->is_writing()) << "the drain did not go back to readability alone";
    EXPECT_TRUE(io.session()->is_reading());
    EXPECT_EQ(g_probe.eos, 1) << "the drain of one answer is one eos";
    if (cap != 0) {
        EXPECT_GT(g_probe.partial_writes, 0);
        EXPECT_EQ(g_probe.pending_writes, g_probe.partial_writes) << "one pending_write a pass that left output queued";
    }
    ASSERT_TRUE(io.send("next\n"));
    EXPECT_TRUE(pump_until([] { return g_probe.handled >= 2; })) << "the session no longer reads";
    EXPECT_EQ(g_probe.disconnections, 0);
}

// A handler's raw build past the socket's send buffer -- neither publish() nor ready_to_write() -- arrives whole,
// the client only reading (red without the watch, on develop as published too, at the octets that never arrive, and
// with the watch for a datagram transport alone).
TEST(RawOutputDrains, ARawBuildPastTheSendBufferArrivesWholeOverTcp) {
    expect_a_raw_build_past_the_send_buffer_arrives_whole<Session, transport::tcp, transport::accept>(kAnswer, 0);
}

// The same through a session whose write() takes a bounded part of the queue a call: a partial send on every system
// (red without the watch, on Windows too; on develop as published the same shape is red by a run on Linux).
TEST(RawOutputDrains, ARawBuildATransportTakesInPartsArrivesWholeOverTcp) {
    expect_a_raw_build_past_the_send_buffer_arrives_whole<Throttled, transport::tcp, transport::accept>(kThrottledAnswer, kThrottle);
}

#ifdef QB_HAS_SSL
// Over TLS: a write pass that leaves output queued watches both directions (`rearm_queued_output()`), and one OpenSSL
// takes none of for a full socket watches writability by itself. On 3.3.0 the answer stopped at its first record.
TEST(RawOutputDrains, ARawBuildPastTheSendBufferArrivesWholeOverTls) {
    expect_a_raw_build_past_the_send_buffer_arrives_whole<Session, transport::stcp, transport::saccept>(kAnswer, 0);
}

TEST(RawOutputDrains, ARawBuildATransportTakesInPartsArrivesWholeOverTls) {
    expect_a_raw_build_past_the_send_buffer_arrives_whole<Throttled, transport::stcp, transport::saccept>(kThrottledAnswer, kThrottle);
}
#endif // QB_HAS_SSL

// ---- the same under a suspension of the reading: writability on, readability off ----------------------------------

template <template <typename, typename> class SessionOf, typename Transport, typename Accept>
void
expect_a_raw_build_under_a_suspension_arrives_whole(std::size_t answer, std::size_t cap) {
    Link<SessionOf, Transport, Accept> io;
    ASSERT_TRUE(io.open(answer, cap));
    std::string got;
    ASSERT_NO_FATAL_FAILURE(expect_the_answer_arrives_whole(io, "raw-pause", got));
    ASSERT_EQ(got.size(), answer);
    EXPECT_TRUE(pump_until([&] { return g_probe.eos > 0; })) << "the drain of the answer handed no eos";
    ASSERT_NE(io.session(), nullptr) << "the session ended; reason " << g_probe.reason;
    EXPECT_TRUE(io.session()->reading_paused());
    EXPECT_FALSE(io.session()->is_writing()) << "writability is still watched once the answer has drained";
    EXPECT_FALSE(io.session()->is_reading()) << "the drain watched readability under a suspension";
    EXPECT_EQ(g_probe.eos, 1);
    // What the client sends meanwhile waits for the resume, and is read then.
    ASSERT_TRUE(io.send("next\n"));
    async::run_for(60ms);
    EXPECT_EQ(g_probe.handled, 1) << "a suspended session read a request";
    io.session()->resume_reading();
    EXPECT_TRUE(pump_until([] { return g_probe.handled >= 2; })) << "the session did not read after its resume";
    EXPECT_EQ(g_probe.disconnections, 0);
}

// The reading suspended by the handler that built the answer: nothing reads, so nothing ever wrote the rest -- the
// connection's next read could not come (red without the watch: `pause_reading()` is this release's own, 3.3 and
// develop as published have no such call -- the shape is no defect of theirs).
TEST(RawOutputDrains, ARawBuildOfAHandlerThatSuspendsItsReadingArrivesWholeOverTcp) {
    expect_a_raw_build_under_a_suspension_arrives_whole<Session, transport::tcp, transport::accept>(kAnswer, 0);
}

TEST(RawOutputDrains, ARawBuildATransportTakesInPartsUnderASuspensionArrivesWholeOverTcp) {
    expect_a_raw_build_under_a_suspension_arrives_whole<Throttled, transport::tcp, transport::accept>(kThrottledAnswer, kThrottle);
}

#ifdef QB_HAS_SSL
// Over TLS: `rearm_queued_output()` watches.
TEST(RawOutputDrains, ARawBuildOfAHandlerThatSuspendsItsReadingArrivesWholeOverTls) {
    expect_a_raw_build_under_a_suspension_arrives_whole<Session, transport::stcp, transport::saccept>(kAnswer, 0);
}
#endif // QB_HAS_SSL

// ---- close_after_deliver(): the drain finishes, then the close ----------------------------------------------------

template <template <typename, typename> class SessionOf, typename Transport, typename Accept>
void
expect_a_raw_build_is_delivered_before_the_close(std::string_view request, std::size_t answer, std::size_t cap) {
    Link<SessionOf, Transport, Accept> io;
    ASSERT_TRUE(io.open(answer, cap));
    std::string got;
    ASSERT_NO_FATAL_FAILURE(expect_the_answer_arrives_whole(io, request, got));
    ASSERT_EQ(got.size(), answer);
    // Delivered: one eos, then the session lingers for its peer's end and closes at it.
    EXPECT_TRUE(pump_until([&] { return g_probe.eos > 0; })) << "the delivery handed no eos";
    EXPECT_EQ(g_probe.eos, 1);
    ASSERT_TRUE(pump_until([&] { return io.session() != nullptr && io.session()->lingering(); }))
        << "the session does not linger once its answer is delivered";
    EXPECT_EQ(g_probe.disconnections, 0) << "the session ended before its peer; reason " << g_probe.reason;
    io.end_of_stream();
    EXPECT_TRUE(pump_until([] { return g_probe.disconnections > 0; })) << "the lingering close never ended";
    EXPECT_EQ(g_probe.disconnections, 1);
    EXPECT_EQ(g_probe.queued_at_end, 0u);
}

// close_after_deliver() asked at the END of the read that handed the request over -- after the handler, before
// the write half: the drain must finish, and with nothing watching writability it waited for the peer's next octets
// or its end (red that way, and on develop as published by a run of the same handlers: the client reads its
// answer before it closes).
TEST(RawOutputDrains, ARawBuildIsDeliveredBeforeACloseAskedAtTheReadsEndOverTcp) {
    expect_a_raw_build_is_delivered_before_the_close<Session, transport::tcp, transport::accept>("raw-eof-close", kAnswer, 0);
}

TEST(RawOutputDrains, ARawBuildATransportTakesInPartsIsDeliveredBeforeACloseAskedAtTheReadsEndOverTcp) {
    expect_a_raw_build_is_delivered_before_the_close<Throttled, transport::tcp, transport::accept>("raw-eof-close", kThrottledAnswer,
                                                                                                   kThrottle);
}

// A pin: close_after_deliver() asked by the HANDLER -- the read pass asks writability itself for a protocol that is
// no longer ok with output queued, as before.
TEST(RawOutputDrains, ARawBuildIsDeliveredBeforeACloseItsHandlerAskedOverTcp) {
    expect_a_raw_build_is_delivered_before_the_close<Session, transport::tcp, transport::accept>("raw-close", kAnswer, 0);
}

#ifdef QB_HAS_SSL
// Over TLS: `rearm_queued_output()` watches.
TEST(RawOutputDrains, ARawBuildIsDeliveredBeforeACloseAskedAtTheReadsEndOverTls) {
    expect_a_raw_build_is_delivered_before_the_close<Session, transport::stcp, transport::saccept>("raw-eof-close", kAnswer, 0);
}

TEST(RawOutputDrains, ARawBuildIsDeliveredBeforeACloseItsHandlerAskedOverTls) {
    expect_a_raw_build_is_delivered_before_the_close<Session, transport::stcp, transport::saccept>("raw-close", kAnswer, 0);
}
#endif // QB_HAS_SSL

// ---- disconnect() stays an abort: what one write did not take is dropped, and nothing is asked of the session ------

template <template <typename, typename> class SessionOf, typename Transport, typename Accept>
void
expect_a_disconnect_after_a_raw_build_aborts(std::string_view request, std::size_t answer, std::size_t cap) {
    Link<SessionOf, Transport, Accept> io;
    ASSERT_TRUE(io.open(answer, cap));
    ASSERT_TRUE(io.send(std::string(request) + "\n"));
    // The session ends in the pass that handed the request over, or the one after: at the event its disconnect() fed.
    EXPECT_TRUE(pump_until([] { return g_probe.disconnections > 0; })) << "a session that disconnected never ended";
    EXPECT_EQ(g_probe.handled, 1);
    EXPECT_EQ(g_probe.disconnections, 1);
    EXPECT_EQ(g_probe.eos, 0) << "an aborted answer was reported delivered";
    if (cap != 0) {
        EXPECT_EQ(g_probe.writes, 1) << "the write half made one write; nothing was written for a session that was ending";
        EXPECT_GT(g_probe.queued_at_end, 0u) << "a throttled write took the whole answer: the case proves nothing";
    }
    // What the one write took is all the client reads, then the connection's end.
    std::string got;
    io.read_to_the_end(got, answer, 5s);
    EXPECT_EQ(got.size(), answer - g_probe.queued_at_end) << "the client read something other than what the session's one write took";
    EXPECT_EQ(matches(got, pattern(answer)), got.size()) << how_it_differs(got, pattern(answer));
}

// A pin: a handler that disconnect()s after its raw build aborts -- the read pass asks writability for what it queued,
// the event its disconnect() fed ends the session first, and what the one write did not take is dropped (as before).
TEST(RawOutputDrains, ADisconnectByTheHandlerAfterARawBuildAbortsOverTcp) {
    expect_a_disconnect_after_a_raw_build_aborts<Throttled, transport::tcp, transport::accept>("raw-disconnect", kThrottledAnswer, kThrottle);
}

// A pin: the same when the END of the read disconnects -- between the handler and the write half. That half writes
// once, and watches nothing for an object that is ending: the event its disconnect() fed ends it in the same pass.
TEST(RawOutputDrains, ADisconnectAtTheReadsEndAfterARawBuildAbortsOverTcp) {
    expect_a_disconnect_after_a_raw_build_aborts<Throttled, transport::tcp, transport::accept>("raw-eof-disconnect", kThrottledAnswer,
                                                                                               kThrottle);
}

// ---- a publish watched writability already: a pin of the path every answer of qb takes ----------------------------

// A pin: the answer through `*this << x` -- publish() watches writability before it queues -- arrives whole as it did.
TEST(RawOutputDrains, APublishedAnswerPastTheSendBufferArrivesWholeOverTcp) {
    Link<Session, transport::tcp, transport::accept> io;
    ASSERT_TRUE(io.open());
    std::string got;
    ASSERT_NO_FATAL_FAILURE(expect_the_answer_arrives_whole(io, "published", got));
    EXPECT_TRUE(pump_until([&] { return g_probe.eos > 0; }));
    EXPECT_EQ(g_probe.eos, 1);
    ASSERT_NE(io.session(), nullptr);
    EXPECT_FALSE(io.session()->is_writing());
    EXPECT_EQ(g_probe.disconnections, 0);
}

} // namespace raw_output_drains_test
