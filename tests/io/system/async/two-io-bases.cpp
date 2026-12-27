/**
 * @file qb/tests/io/system/async/two-io-bases.cpp
 * @brief One object on two of qb's async io bases: each base asks the class, which says what serves which (Huly QB-1284).
 *
 * A class may tail a file (`use<T>::file`) and write what it reads through an `output<T>` of its own, be told that a file
 * changed and read a socket through an `input<T>`, or put an `input<T>` and an `output<T>` over one socket. The two bases
 * ask the same names -- `transport()`, `in()`, `read()`, `write()` --, and only the class knows which of its parts answers
 * each: it brings one of them into its scope. The async loop asks a class on ONE io base through the component that
 * supplies its transport; asked so here, the file answered for the socket the output writes to, and the class did not
 * compile. The framers read the same rule: the octets of a message are where the class says its input is. And what the
 * handler of its timer throws ends it on both, as it ends an object on one.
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

#include <fcntl.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/protocol/netstring.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/transport/udp.h>

#include "../../shared/coroutine_test_support.h"
#include "../../shared/own_log.h"

using namespace std::chrono_literals;
namespace async = qb::io::async;
using qb::io::test::pump_until;

namespace two_io_bases_test {

/// A file of this case, removed with it.
class ScratchFile {
    std::filesystem::path _path;

public:
    explicit ScratchFile(std::string_view first)
        : _path(std::filesystem::temp_directory_path()
                / ("qb-two-io-bases-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()))) {
        std::ofstream(_path, std::ios::binary) << first;
    }
    ~ScratchFile() {
        std::error_code ignored;
        std::filesystem::remove(_path, ignored);
    }
    ScratchFile(ScratchFile const &)            = delete;
    ScratchFile &operator=(ScratchFile const &) = delete;

    [[nodiscard]] std::string
    path() const {
        return _path.string();
    }
    void
    append(std::string_view text) const {
        std::ofstream(_path, std::ios::binary | std::ios::app) << text;
    }
};

/// A datagram socket of the case, and all it was sent.
class Peer {
    qb::io::transport::udp _udp;

public:
    std::string received;

    Peer() {
        EXPECT_TRUE(_udp.transport().init());
        EXPECT_EQ(_udp.transport().bind_v4(0, "127.0.0.1"), 0);
    }
    [[nodiscard]] qb::io::endpoint
    at() {
        return qb::io::endpoint().as_in("127.0.0.1", _udp.transport().local_endpoint().port());
    }
    void
    drain() {
        while (qb::io::socket::handle_read_ready(_udp.transport().native_handle(), 0ms) > 0) {
            if (_udp.read() > 0)
                received.append(_udp.in().begin(), _udp.pendingRead());
            _udp.in().reset();
        }
    }
    void
    send(std::string_view text, qb::io::endpoint const &to) {
        EXPECT_EQ(_udp.transport().write(text.data(), text.size(), to), static_cast<int>(text.size()));
    }
};

/// Tails a file, and sends each of its lines as a datagram. What it reads is the file's, what it writes is the socket's.
class Shipper final
    : public qb::io::use<Shipper>::file
    , public async::output<Shipper>
    , public async::with_timeout<Shipper>
    , public qb::io::transport::udp {
    using log_t = qb::io::use<Shipper>::file;
    using net_t = qb::io::transport::udp;

public:
    using Protocol = qb::protocol::text::command<Shipper>;
    using wire_t   = async::output<Shipper>;
    using log_t::in;
    using net_t::close;
    using net_t::max_write_buffer_size;
    using net_t::out;
    using net_t::pendingWrite;
    using net_t::transport;
    using net_t::write;
    static constexpr bool has_server                = false;
    static constexpr bool has_reset_on_pending_read = net_t::has_reset_on_pending_read; // a file's transport has the name too

    int  lines  = 0;
    int  fires  = 0;
    bool throws = false; ///< its timer's handler, each time

    Shipper()
        : async::with_timeout<Shipper>(10ms) {}
    ~Shipper() {
        this->wire_t::_async_event.stop(); // before transport::udp, a later base, closes the socket
    }

    int
    read() {
        constexpr std::size_t chunk = 4096;
        char *const           into  = log_t::in().allocate_back(chunk);
        const int             got   = log_t::transport().read(into, chunk);
        log_t::in().free_back(got > 0 ? chunk - static_cast<std::size_t>(got) : chunk);
        return got;
    }
    void
    flush(std::size_t size) {
        log_t::in().free_front(size);
    }
    void
    eof() {
        if (log_t::in().empty())
            log_t::in().reset();
    }
    [[nodiscard]] std::size_t
    pendingRead() const {
        return const_cast<Shipper &>(*this).log_t::in().size();
    }

    void
    ship(std::string const &path, qb::io::endpoint const &to) {
        ASSERT_TRUE(net_t::transport().init());
        wire_t::start();
        net_t::setDestination(to);
        ASSERT_GE(log_t::transport().open(path, O_RDONLY), 0);
        log_t::start(path, 10ms);
    }
    void
    on(Protocol::message &&line) {
        ++lines;
        static_cast<wire_t &>(*this) << line.text;
    }
    void
    on(async::event::timer &) {
        ++fires;
        if (throws)
            throw std::runtime_error("the timer's handler stopped part-way");
    }
};

/// Told that a file changed, whose octets it does not want, and fed lines by datagrams.
class Watching
    : public qb::io::use<Watching>::file
    , public async::input<Watching>
    , public qb::io::transport::udp {
    using file_t = qb::io::use<Watching>::file;
    using net_t  = qb::io::transport::udp;

public:
    using Protocol = qb::protocol::text::command<Watching>;
    using wire_t   = async::input<Watching>;
    using net_t::eof;
    using net_t::flush;
    using net_t::in;
    using net_t::pendingRead;
    using net_t::read;
    using net_t::transport;
    static constexpr bool do_read                   = false;
    static constexpr bool has_server                = false;
    static constexpr bool has_reset_on_pending_read = net_t::has_reset_on_pending_read;

    std::string received;
    int         changes = 0;

    ~Watching() {
        this->wire_t::_async_event.stop();
    }
    void
    close() {} // a file that goes away ends nothing here

    [[nodiscard]] qb::io::endpoint
    watch(std::string const &path) {
        EXPECT_EQ(net_t::transport().bind_v4(0, "127.0.0.1"), 0);
        EXPECT_NE(wire_t::template switch_protocol<Protocol>(*this), nullptr);
        wire_t::start();
        file_t::start(path, 10ms);
        return qb::io::endpoint().as_in("127.0.0.1", net_t::transport().local_endpoint().port());
    }
    void
    on(Protocol::message &&line) {
        received += line.text;
    }
    void
    on(async::event::file const &) {
        ++changes;
    }
    void
    on(async::event::disconnected &&) {}
};

/// Reads and writes one TCP socket through a base each, framed by `Framer`.
template <template <typename> class Framer>
class Duplex
    : public async::input<Duplex<Framer>>
    , public async::output<Duplex<Framer>>
    , public async::with_timeout<Duplex<Framer>> {
    qb::io::tcp::socket       _transport;
    qb::allocator::pipe<char> _in, _out;

public:
    using Protocol                   = Framer<Duplex>;
    using in_t                       = async::input<Duplex>;
    using out_t                      = async::output<Duplex>;
    static constexpr bool has_server = false;

    std::string           received;
    int                   ended = 0;
    std::function<void()> on_timer;   ///< what its timer's handler does, once
    std::function<void()> on_message; ///< what the handler of its messages does once it has answered, once
    std::vector<int>      reasons;    ///< of each disconnection it was told

    Duplex()
        : async::with_timeout<Duplex>(qb::duration::zero()) {}
    ~Duplex() {
        this->in_t::_async_event.stop();
        this->out_t::_async_event.stop();
    }
    [[nodiscard]] qb::io::tcp::socket &
    transport() noexcept {
        return _transport;
    }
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
    [[nodiscard]] std::size_t
    max_write_buffer_size() const noexcept {
        return static_cast<std::size_t>(-1);
    }
    int
    read() noexcept {
        constexpr std::size_t chunk = 4096;
        char *const           into  = _in.allocate_back(chunk);
        const int             got   = _transport.read(into, chunk);
        _in.free_back(got > 0 ? chunk - static_cast<std::size_t>(got) : chunk);
        return got;
    }
    int
    write() noexcept {
        if (_out.empty())
            return 0;
        const int sent = _transport.write(_out.begin(), _out.size());
        if (sent > 0)
            _out.free_front(static_cast<std::size_t>(sent));
        return sent;
    }
    void
    flush(std::size_t size) noexcept {
        _in.free_front(size);
    }
    void
    eof() noexcept {
        if (_in.empty())
            _in.reset();
    }

    void
    serve() {
        ASSERT_NE(in_t::template switch_protocol<Protocol>(*this), nullptr);
        in_t::start();
        out_t::start();
    }
    void
    on(typename Protocol::message &&message) {
        received += message.text;
        static_cast<out_t &>(*this) << message.text << '\n';
        if (const auto act = std::exchange(on_message, nullptr))
            act();
    }
    void
    on(async::event::timer &) {
        if (const auto act = std::exchange(on_timer, nullptr))
            act();
    }
    void
    on(async::event::disconnected &&event) {
        ++ended;
        reasons.push_back(event.reason);
    }
};

template <typename IO>
using Lines = qb::protocol::text::command<IO>;
template <typename IO>
using Netstrings = qb::protocol::netstring<IO>;

/// `object`, accepted from the peer returned.
template <typename Object>
[[nodiscard]] qb::io::tcp::socket
connected_to(Object &object) {
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   peer;
    EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    EXPECT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
    EXPECT_EQ(listener.accept(object.transport()), qb::io::SocketStatus::Done);
    peer.set_nonblocking(true);
    return peer;
}

/// The loop run until `peer` has read `size` octets, or five seconds.
[[nodiscard]] inline std::string
read_from(qb::io::tcp::socket &peer, std::size_t size) {
    std::string text;
    static_cast<void>(pump_until(
        [&] {
            char      octets[64];
            const int got = peer.read(octets, sizeof octets);
            if (got > 0)
                text.append(octets, static_cast<std::size_t>(got));
            return text.size() >= size;
        },
        5s));
    return text;
}

class TwoIoBases : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
};

} // namespace two_io_bases_test

using namespace two_io_bases_test;

TEST_F(TwoIoBases, AFileIsTailedAndShippedByOneObject) {
    const ScratchFile log("one\n");
    Peer              peer;
    Shipper           shipper;
    ASSERT_NO_FATAL_FAILURE(shipper.ship(log.path(), peer.at()));
    log.append("two\nthree\n");
    EXPECT_TRUE(pump_until(
        [&] {
            peer.drain();
            return peer.received.size() >= 11u && shipper.fires != 0;
        },
        5s));
    EXPECT_EQ(shipper.lines, 3);
    EXPECT_EQ(peer.received, "onetwothree");
    EXPECT_EQ(shipper.fires, 1) << "its timer is its own";
}

TEST_F(TwoIoBases, AFileIsWatchedAndASocketReadByOneObject) {
    const ScratchFile config("one\n");
    Peer              peer;
    Watching          object;
    const auto        at = object.watch(config.path());
    peer.send("ab\n", at);
    EXPECT_TRUE(pump_until([&] { return object.received.size() >= 2u; }, 5s));
    config.append("two\n");
    EXPECT_TRUE(pump_until([&] { return object.changes != 0; }, 5s));
    peer.send("cd\n", at);
    EXPECT_TRUE(pump_until([&] { return object.received.size() >= 4u; }, 5s));
    EXPECT_EQ(object.received, "abcd") << "the file answered for the socket";
}

TEST_F(TwoIoBases, OneSocketIsReadAndWrittenThroughABaseEach) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    ASSERT_EQ(peer.write("ab\ncd\n", 6), 6);
    EXPECT_EQ(read_from(peer, 6), "ab\ncd\n");
    EXPECT_EQ(object.received, "abcd");
}

// The framer refuses a frame past the object's cap at its header: the cap is asked of the class, which has one input<>.
TEST_F(TwoIoBases, AFramerReadsTheCapOfAnObjectOnTwoBases) {
    Duplex<Netstrings> object;
    auto               peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    object.set_max_message_size(16u);
    ASSERT_EQ(peer.write("2:ab,", 5), 5);
    EXPECT_EQ(read_from(peer, 3), "ab\n");
    ASSERT_EQ(peer.write("99:", 3), 3); // no octet of its payload yet
    EXPECT_TRUE(pump_until([&] { return object.ended != 0; }, 5s)) << "the header of a frame past the cap was waited behind";
    EXPECT_EQ(object.received, "ab");
}

namespace two_io_bases_test {

constexpr int kHandlerError = static_cast<int>(async::event::disconnect_reason::handler_error);
constexpr int kByItself     = static_cast<int>(async::event::disconnect_reason::user_initiated);
constexpr int kItsOwn       = 7; ///< a reason of the application's

/// `object`, its timer's handler told `act` ten milliseconds after it is served, and the loop run until both its halves
/// have told their end -- or five seconds.
inline void
serve_until_its_timer_ends_it(Duplex<Lines> &object, std::function<void()> act) {
    ASSERT_NO_FATAL_FAILURE(object.serve());
    object.on_timer = std::move(act);
    object.setTimeout(10ms);
    EXPECT_TRUE(pump_until([&] { return object.reasons.size() >= 2u; }, 5s)) << "told " << object.reasons.size() << " ends";
}

/// `object`, a half of which at least has ended, its timer's handler told `act`: run until it has thrown and
/// both halves have told their end, and twenty passes more -- a second end of either would be told there. What was logged
/// meanwhile.
[[nodiscard]] inline std::string
its_timer_once_more(Duplex<Lines> &object, std::function<void()> act) {
#ifdef QB_WITH_LOGGING
    qb::io::test::own_log log;
#endif
    bool fired      = false;
    object.on_timer = [&fired, act = std::move(act)] {
        fired = true;
        act();
    };
    object.setTimeout(10ms);
    EXPECT_TRUE(pump_until([&] { return fired && object.reasons.size() >= 2u; }, 5s)) << "told " << object.reasons.size() << " ends";
    for (int pass = 0; pass < 20; ++pass)
        async::run(EVRUN_NOWAIT);
#ifdef QB_WITH_LOGGING
    return log.drained();
#else
    return {};
#endif
}

/// Whether `logged` says `text`; a build without logging has no line to read.
[[nodiscard]] inline bool
says([[maybe_unused]] std::string const &logged, [[maybe_unused]] std::string_view text) {
#ifdef QB_WITH_LOGGING
    return logged.find(text) != std::string::npos;
#else
    return true;
#endif
}

constexpr std::string_view kEnds     = "contained, the object ends (handler_error)";
constexpr std::string_view kHadEnded = "contained, the object ends: it had ended before its handler threw";

} // namespace two_io_bases_test

// The handler stopped part-way, and the object's timer with it: served on, it had no bound on its inactivity at all.
TEST_F(TwoIoBases, ATimerHandlerThatThrowsEndsTheObjectOnBothItsBases) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    serve_until_its_timer_ends_it(object, [] { throw std::runtime_error("the timer's handler stopped part-way"); });
    EXPECT_EQ(object.reasons, (std::vector<int>{kHandlerError, kHandlerError}));
    EXPECT_FALSE(static_cast<Duplex<Lines>::in_t &>(object).is_connected());
    EXPECT_FALSE(static_cast<Duplex<Lines>::out_t &>(object).is_connected());
    EXPECT_FALSE(object.transport().is_open());
}

// A half its handler had ended before it threw keeps that end; the other ends for the throw.
TEST_F(TwoIoBases, ATimerHandlerThatEndedOneHalfAndThrowsEndsTheOther) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    serve_until_its_timer_ends_it(object, [&object] {
        static_cast<Duplex<Lines>::in_t &>(object).disconnect(kItsOwn);
        throw std::runtime_error("the timer's handler stopped part-way");
    });
    ASSERT_EQ(object.reasons.size(), 2u);
    EXPECT_EQ(object.reasons[0] + object.reasons[1], kItsOwn + kHandlerError);
}

// A peer's clean end leaves the reason 0 (`peer_closed`): the half it ended HAD ended, and what the handler throws gives it
// neither another reason nor another end. The half that writes ends for the throw.
TEST_F(TwoIoBases, ATimerHandlerThatThrowsLeavesTheReadingHalfItsPeerEnded) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    auto &in  = static_cast<Duplex<Lines>::in_t &>(object);
    auto &out = static_cast<Duplex<Lines>::out_t &>(object);
    peer.close();
    ASSERT_TRUE(pump_until([&] { return !in.is_connected(); }, 5s)) << "the peer's end was not read";
    ASSERT_TRUE(out.is_connected()) << "the writing half ended with it";
    const auto logged = its_timer_once_more(object, [] { throw std::runtime_error("the timer's handler stopped part-way"); });
    EXPECT_EQ(object.reasons, (std::vector<int>{0, kHandlerError}));
    EXPECT_EQ(in.disconnection_reason(), 0) << "the end its peer made was rewritten";
    EXPECT_EQ(out.disconnection_reason(), kHandlerError);
    EXPECT_TRUE(says(logged, kEnds)) << logged;
}

// The other way round: the writing half ended by a peer that is gone, the reading one suspended meanwhile.
TEST_F(TwoIoBases, ATimerHandlerThatThrowsLeavesTheWritingHalfItsPeerEnded) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    auto &in  = static_cast<Duplex<Lines>::in_t &>(object);
    auto &out = static_cast<Duplex<Lines>::out_t &>(object);
    in.pause_reading();
    peer.close();
    ASSERT_TRUE(pump_until(
        [&] {
            if (out.is_connected() && !out.has_pending_data())
                out << "x";
            return !out.is_connected();
        },
        5s))
        << "no write failed";
    ASSERT_TRUE(in.is_connected()) << "the reading half ended with it";
    const auto logged = its_timer_once_more(object, [] { throw std::runtime_error("the timer's handler stopped part-way"); });
    EXPECT_EQ(object.reasons, (std::vector<int>{0, kHandlerError}));
    EXPECT_EQ(out.disconnection_reason(), 0) << "the end its peer made was rewritten";
    EXPECT_EQ(in.disconnection_reason(), kHandlerError);
    EXPECT_TRUE(says(logged, kEnds)) << logged;
}

// Both had ended before the throw, one for its peer and one for its handler: nothing is ended, and the line says so.
TEST_F(TwoIoBases, ATimerHandlerThatThrowsAfterBothHalvesEndedEndsNothing) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    auto &in  = static_cast<Duplex<Lines>::in_t &>(object);
    auto &out = static_cast<Duplex<Lines>::out_t &>(object);
    peer.close();
    ASSERT_TRUE(pump_until([&] { return !in.is_connected(); }, 5s)) << "the peer's end was not read";
    const auto logged = its_timer_once_more(object, [&out] {
        out.disconnect(kItsOwn);
        throw std::runtime_error("the timer's handler stopped part-way");
    });
    EXPECT_EQ(object.reasons, (std::vector<int>{0, kItsOwn}));
    EXPECT_EQ(in.disconnection_reason(), 0) << "the end its peer made was rewritten";
    EXPECT_EQ(out.disconnection_reason(), kItsOwn);
    EXPECT_TRUE(says(logged, kHadEnded)) << logged;
}

// The handler threw before, and that ended both: thrown again, it ends nothing more.
TEST_F(TwoIoBases, ATimerHandlerThatThrowsAgainEndsNothingMore) {
    Duplex<Lines> object;
    auto          peer       = connected_to(object);
    const auto    stops_part = [] {
        throw std::runtime_error("the timer's handler stopped part-way");
    };
    serve_until_its_timer_ends_it(object, stops_part);
    const auto logged = its_timer_once_more(object, stops_part);
    EXPECT_EQ(object.reasons, (std::vector<int>{kHandlerError, kHandlerError}));
    EXPECT_TRUE(says(logged, kHadEnded)) << logged;
}

// An object that serves every peer goes on when its timer's handler throws, and its timer with it, on two bases as on one.
TEST_F(TwoIoBases, ATimerHandlerThatThrowsLeavesADatagramObjectOnTwoBasesItsTimer) {
    const ScratchFile log("one\n");
    Peer              peer;
    Shipper           shipper;
    shipper.throws = true;
    ASSERT_NO_FATAL_FAILURE(shipper.ship(log.path(), peer.at()));
    EXPECT_TRUE(pump_until([&] { return shipper.fires >= 3; }, 5s)) << "its timer was not armed again: " << shipper.fires << " fires";
    EXPECT_TRUE(static_cast<Shipper::wire_t &>(shipper).is_connected());
}

// Its socket closed by its timer's handler, the object ends, each of its halves told as it is told any other end: once, with
// `user_initiated` (Huly QB-1424).
TEST_F(TwoIoBases, ATimerHandlerThatClosesTheSocketEndsTheObjectOnBothItsBases) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    serve_until_its_timer_ends_it(object, [&object] { object.transport().close(); });
    EXPECT_EQ(object.reasons, (std::vector<int>{kByItself, kByItself}));
    EXPECT_FALSE(static_cast<Duplex<Lines>::in_t &>(object).is_connected());
    EXPECT_FALSE(static_cast<Duplex<Lines>::out_t &>(object).is_connected());
    static_cast<void>(its_timer_once_more(object, [] {}));
    EXPECT_EQ(object.reasons.size(), 2u) << "a half was told a second end";
}

// The same of the handler of a message, called by the half that reads: the half that writes ends with it, and the answer it
// had taken is written to nobody -- another connection has the descriptor's number by then.
TEST_F(TwoIoBases, AMessageHandlerThatClosesTheSocketEndsTheObjectOnBothItsBases) {
    Duplex<Lines>         object;
    auto                  peer = connected_to(object);
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), qb::io::SocketStatus::Done);
    qb::io::tcp::socket next, other;
    ASSERT_NO_FATAL_FAILURE(object.serve());
    object.on_message = [&] {
        object.transport().close();
        EXPECT_EQ(next.connect_v4("127.0.0.1", listener.local_endpoint().port()), qb::io::SocketStatus::Done);
        EXPECT_EQ(listener.accept(other), qb::io::SocketStatus::Done);
    };
    ASSERT_EQ(peer.write("one\ntwo\n", 8), 8);
    EXPECT_TRUE(pump_until([&] { return object.reasons.size() >= 2u; }, 5s)) << "told " << object.reasons.size() << " ends";
    for (int pass = 0; pass < 20; ++pass)
        async::run(EVRUN_NOWAIT);
    EXPECT_EQ(object.reasons, (std::vector<int>{kByItself, kByItself}));
    EXPECT_EQ(object.received, "one") << "a message was given to an object whose handler closed its socket";
    EXPECT_FALSE(static_cast<Duplex<Lines>::in_t &>(object).is_connected());
    EXPECT_FALSE(static_cast<Duplex<Lines>::out_t &>(object).is_connected());
    other.set_nonblocking(true);
    char octets[8];
    EXPECT_LE(other.read(octets, sizeof octets), 0) << "another connection was written the answer";
}

// What its framer refuses behind that message changes nothing of the end told: no handler gave that reason.
TEST_F(TwoIoBases, AMessageHandlerThatClosesTheSocketIsNotToldOfWhatFollowedTheMessage) {
    Duplex<Netstrings> object;
    auto               peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    object.on_message = [&object] {
        object.transport().close();
    };
    ASSERT_EQ(peer.write("3:one,refused", 13), 13);
    EXPECT_TRUE(pump_until([&] { return object.reasons.size() >= 2u; }, 5s)) << "told " << object.reasons.size() << " ends";
    EXPECT_EQ(object.reasons, (std::vector<int>{kByItself, kByItself}));
    EXPECT_EQ(object.received, "one");
}

// An object whose peer ended one half, its socket closed with it: the next return of its timer's handler ends the other.
TEST_F(TwoIoBases, ATimerHandlerEndsTheHalfLeftOfAnObjectWhosePeerEndedTheOther) {
    Duplex<Lines> object;
    auto          peer = connected_to(object);
    ASSERT_NO_FATAL_FAILURE(object.serve());
    peer.close();
    ASSERT_TRUE(pump_until([&] { return !object.reasons.empty(); }, 5s)) << "the peer's end was not read";
    ASSERT_FALSE(object.transport().is_open());
    static_cast<void>(its_timer_once_more(object, [] {}));
    EXPECT_EQ(object.reasons, (std::vector<int>{0, kByItself}));
}

// Destroyed by the handler of its timer, which then throws: nothing of the object is read, on either base.
TEST_F(TwoIoBases, ATimerHandlerThatDestroysTheObjectAndThrowsEndsNothing) {
    auto object = std::make_unique<Duplex<Lines>>();
    auto peer   = connected_to(*object);
#ifdef QB_WITH_LOGGING
    qb::io::test::own_log log;
#endif
    ASSERT_NO_FATAL_FAILURE(object->serve());
    object->on_timer = [&object] {
        object.reset();
        throw std::runtime_error("the timer's handler stopped part-way");
    };
    object->setTimeout(10ms);
    ASSERT_TRUE(pump_until([&] { return !object; }, 5s)) << "its timer did not fire";
    for (int pass = 0; pass < 20; ++pass)
        async::run(EVRUN_NOWAIT);
#ifdef QB_WITH_LOGGING
    const auto logged = log.drained();
    EXPECT_TRUE(says(logged, "nothing of the object is read")) << logged;
    EXPECT_EQ(logged.find("the object ends"), std::string::npos) << "an object that is gone was ended: " << logged;
#endif
}
