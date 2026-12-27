/**
 * @file qb/tests/io/system/tcp/program-transport-names.cpp
 * @brief What qb asks of a TLS session is asked of its own TLS socket: a member of such a name in a transport's socket of
 *        the program's own is the program's, and is never called.
 * @details Each case is a connection over loopback on a socket that has one group of these names for a use of its own, as
 *          a program written for 3.3.0 may: the end of a stream (`close_notify()`, `quiet_shutdown()`), a handshake
 *          (`handshaking()`), what a call waits for (`read_wants_write()`, `write_wants_read()`, `rehandshaking()`), a
 *          mark (`mark_cut()`), its descriptor (`release_handle()`), a failure (`tls_failure()`,
 *          `tls_failure_message()`), a connect (`begin_connect_()`, `carry_failure_()`). It exchanges a line each way,
 *          ends with output queued or with none, and its peer reads the end of the stream. Then a session is taken out
 *          of its registry with output queued, a connect finds its second address, and one fails.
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
 */

#include <chrono>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/ssl/error.h>
#include "../../shared/loopback_fixture.h"

namespace program_transport_names_test {

using namespace std::chrono_literals;
namespace async = qb::io::async;

/// Every call of a member of the program's, whatever its class.
inline int asked = 0;

struct EndsItsStream : qb::io::tcp::socket {
    bool
    close_notify() {
        ++asked;
        return true;
    }
    void
    quiet_shutdown() {
        ++asked;
    }
};
struct ShakesHands : qb::io::tcp::socket {
    bool
    handshaking() const {
        ++asked;
        return true;
    }
};
struct Waits : qb::io::tcp::socket {
    bool
    read_wants_write() const {
        ++asked;
        return true;
    }
    bool
    write_wants_read() const {
        ++asked;
        return true;
    }
    bool
    rehandshaking() const {
        ++asked;
        return true;
    }
};
struct Marks : qb::io::tcp::socket {
    void
    mark_cut() {
        ++asked;
    }
};
struct LendsItsDescriptor : qb::io::tcp::socket {
    int
    release_handle() {
        ++asked;
        return -1;
    }
};
struct Fails : qb::io::tcp::socket {
    std::error_code
    tls_failure() const {
        ++asked;
        return std::make_error_code(std::errc::owner_dead);
    }
    std::string
    tls_failure_message() const {
        ++asked;
        return "the program's";
    }
};
struct Connects : qb::io::tcp::socket {
    void
    begin_connect_() {
        ++asked;
    }
    template <typename Socket>
    void
    carry_failure_(Socket const &) {
        ++asked;
    }
};
/// `is_secure()` answered at run time: of this socket, not a constant of its class.
struct AnswersWhetherItIsSecure : qb::io::tcp::socket {
    static bool
    is_secure() noexcept {
        ++asked;
        return true;
    }
};

/// A socket that holds qb's plain one as a member, and has every one of the names.
class Holder {
    qb::io::tcp::socket _socket;

public:
    int
    connect_v4(std::string const &host, unsigned short port) noexcept {
        return _socket.connect_v4(host, port);
    }
    int
    read(void *data, std::size_t size) noexcept {
        return _socket.read(data, size);
    }
    int
    write(void const *data, std::size_t size) noexcept {
        return _socket.write(data, size);
    }
    int
    disconnect() noexcept {
        return _socket.disconnect();
    }
    void
    close() noexcept {
        static_cast<void>(_socket.close());
    }
    bool
    is_open() const noexcept {
        return _socket.is_open();
    }
    auto
    native_handle() const noexcept {
        return _socket.native_handle();
    }
    int
    set_nonblocking(bool on) noexcept {
        return _socket.set_nonblocking(on);
    }

    bool
    close_notify() {
        return ++asked != 0;
    }
    void
    quiet_shutdown() {
        ++asked;
    }
    void
    mark_cut() {
        ++asked;
    }
    bool
    handshaking() const {
        return ++asked != 0;
    }
    bool
    rehandshaking() const {
        return ++asked != 0;
    }
    bool
    read_wants_write() const {
        return ++asked == 0;
    }
    bool
    write_wants_read() const {
        return ++asked == 0;
    }
    int
    release_handle() {
        ++asked;
        return -1;
    }
};

template <typename Wire>
struct Carrier : qb::io::stream<Wire> {
    static constexpr bool
    is_secure() noexcept {
        return false;
    }
};

template <typename Wire>
class Client : public async::tcp::client<Client<Wire>, Carrier<Wire>, void> {
public:
    using Protocol = qb::protocol::text::command<Client>;
    int lines = 0, ends = 0;
    void
    on(typename Protocol::message &&) {
        ++lines;
    }
    void
    on(async::event::disconnected &&) {
        ++ends;
    }
};

template <typename Wire>
class Registry;
/// A server's session on such a socket.
template <typename Wire>
class Session : public async::tcp::client<Session<Wire>, Carrier<Wire>, Registry<Wire>> {
public:
    using Protocol = qb::protocol::text::command<Session>;
    explicit Session(Registry<Wire> &registry)
        : async::tcp::client<Session<Wire>, Carrier<Wire>, Registry<Wire>>(registry) {}
    void
    on(typename Protocol::message &&) {}
};
template <typename Wire>
class Registry : public async::io_handler<Registry<Wire>, Session<Wire>> {};

/// An AF_UNIX path nobody listens on, at the root of the file system: a connect to it fails at once.
inline qb::io::endpoint
refused_at_once() {
    std::string const path = "/qb-names-nowhere-" + std::to_string(::getpid()) + ".sock";
    return qb::io::endpoint().as_un(path.c_str());
}

class ProgramTransportNamesTest : public ::testing::Test {
protected:
    void
    SetUp() override {
        async::init();
        asked = 0;
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
    template <typename Until>
    static bool
    runs_until(Until &&until) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!until()) {
            if (std::chrono::steady_clock::now() > deadline)
                return false;
            async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
        return true;
    }

    /// A line each way, a suspension, and the end of the connection, with output queued and with none.
    template <typename Wire>
    static void
    exchanges_and_ends() {
        for (const bool queued : {false, true}) {
            SCOPED_TRACE(queued ? "output queued at the end" : "nothing queued at the end");
            qb::io::tcp::listener listener;
            ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
            Client<Wire>        client;
            qb::io::tcp::socket peer;
            ASSERT_EQ(client.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
            ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
            peer.set_nonblocking(true);
            client.start();
            client << std::string_view("hello\n");
            std::string received;
            const auto  reads = [&] {
                char      octets[64];
                const int got = peer.read(octets, sizeof octets);
                if (got > 0)
                    received.append(octets, static_cast<std::size_t>(got));
                return got;
            };
            EXPECT_TRUE(runs_until([&] {
                static_cast<void>(reads());
                return received == "hello\n";
            }));
            ASSERT_EQ(peer.write("line\n", 5), 5);
            EXPECT_TRUE(runs_until([&] { return client.lines == 1; }));

            // Suspended: a line waits for the resume. A transport that has a handshake under way is read all the same.
            client.pause_reading();
            ASSERT_EQ(peer.write("more\n", 5), 5);
            for (int i = 0; i < 20; ++i) {
                async::run(EVRUN_NOWAIT);
                std::this_thread::sleep_for(1ms);
            }
            EXPECT_EQ(client.lines, 1);
            client.resume_reading();
            EXPECT_TRUE(runs_until([&] { return client.lines == 2; }));

            if (queued)
                client << std::string_view("lost\n");
            client.disconnect(1);
            EXPECT_TRUE(runs_until([&] { return client.ends == 1; }));
            int end = 1;
            EXPECT_TRUE(runs_until([&] {
                end = reads();
                return end == 0 || (end < 0 && !qb::io::socket::not_recv_error(qb::io::socket::get_last_errno()));
            })) << "the peer never read the end of the stream";
            EXPECT_EQ(asked, 0);
        }
    }
};
template <typename Wire>
class ProgramTransportNames : public ProgramTransportNamesTest {};

// Transports of the program's own, whose names qb asks of one that holds input below its descriptor. Each read is counted:
// this descriptor announces every octet, and a read that no readiness brought is one the program never saw.
struct CountsReads : qb::io::transport::tcp {
    static inline int reads = 0;
    int
    read() noexcept {
        ++reads;
        return qb::io::transport::tcp::read();
    }
};
struct HoldsText : CountsReads { // what its application kept of the last message
    std::string
    held_input() const {
        ++asked;
        return "text";
    }
    std::string
    last_read_filled() const {
        ++asked;
        return "a table";
    }
};
struct HoldsPlaces : CountsReads { // how many places it keeps for its readers
    std::size_t
    held_input() const noexcept {
        ++asked;
        return 3u;
    }
    bool
    last_read_filled() const noexcept {
        ++asked;
        return true;
    }
};
struct HoldsPlacesWhenOpen : HoldsPlaces {
    bool holds_input = true; // a switch of each object
};
struct AnswersWhetherItHolds : HoldsPlaces {
    static bool
    holds_input() noexcept {
        ++asked;
        return true;
    }
};

template <typename Transport>
class DuplexReader : public async::tcp::client<DuplexReader<Transport>, Transport, void> {
public:
    using Protocol = qb::protocol::text::command<DuplexReader>;
    int lines      = 0;
    void
    on(typename Protocol::message &&) {
        ++lines;
    }
};
template <typename Transport>
class InputReader
    : public async::input<InputReader<Transport>>
    , public Transport {
public:
    using Protocol = qb::protocol::text::command<InputReader>;
    int lines      = 0;
    InputReader() {
        static_cast<void>(this->template switch_protocol<Protocol>(*this));
    }
    ~InputReader() {
        this->_async_event.stop(); // before the transport, a base listed after the watcher's, closes the descriptor
    }
    void
    on(typename Protocol::message &&) {
        ++lines;
    }
};
template <typename Reader>
class ProgramTransportNamesOfHeldInput : public ProgramTransportNamesTest {};
using Readers = ::testing::Types<DuplexReader<HoldsText>, InputReader<HoldsText>, DuplexReader<HoldsPlaces>, InputReader<HoldsPlaces>,
                                 DuplexReader<HoldsPlacesWhenOpen>, InputReader<HoldsPlacesWhenOpen>, DuplexReader<AnswersWhetherItHolds>,
                                 InputReader<AnswersWhetherItHolds>>;

using Wires = ::testing::Types<EndsItsStream, ShakesHands, Waits, Marks, LendsItsDescriptor, Fails, Connects, AnswersWhetherItIsSecure>;

} // namespace program_transport_names_test

using namespace program_transport_names_test;
TYPED_TEST_SUITE(ProgramTransportNames, Wires);
TYPED_TEST_SUITE(ProgramTransportNamesOfHeldInput, Readers);

TYPED_TEST(ProgramTransportNames, AreNotCalledByAConnection) {
    this->template exchanges_and_ends<TypeParam>();
}

using ProgramTransportNamesOfAHolder = ProgramTransportNamesTest;
TEST_F(ProgramTransportNamesOfAHolder, AreNotCalledByAConnection) {
    exchanges_and_ends<Holder>();
}

// An output stream alone, closed with output queued.
TYPED_TEST(ProgramTransportNames, AreNotCalledByAnOutputStreamClosed) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::ostream<TypeParam> stream;
    ASSERT_EQ(stream.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    stream.out().put("lost\n", 5);
    ASSERT_EQ(stream.pendingWrite(), 5u);
    stream.close();
    EXPECT_FALSE(stream.transport().is_open());
    EXPECT_EQ(asked, 0);
}

TYPED_TEST(ProgramTransportNames, AreNotCalledByAnExtraction) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    qb::io::tcp::socket peer;
    TypeParam           accepted;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    ASSERT_EQ(listener.accept(accepted), 0);
    Registry<TypeParam> registry;
    auto *const         session = registry.registerSession(std::move(accepted));
    ASSERT_NE(session, nullptr);
    *session << std::string_view("lost\n"); // the loop does not run: it stays queued
    auto [socket, taken] = registry.extractSession(session->id());
    ASSERT_TRUE(taken);
    EXPECT_TRUE(socket.is_open());
    EXPECT_EQ(socket.write("kept\n", 5), 5);
    char octets[8];
    EXPECT_EQ(qb::io::test::read_some_within(peer, octets, sizeof octets), 5);
    EXPECT_EQ(asked, 0);
}

// An address refused at once leaves its place to the next.
TYPED_TEST(ProgramTransportNames, AreNotCalledByAConnectOfTwoAddresses) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    bool            called = false, open = false;
    std::error_code error;
    async::tcp::connect<TypeParam>(
        std::vector<qb::io::endpoint>{refused_at_once(), qb::io::endpoint{"127.0.0.1", listener.local_endpoint().port()}},
        std::string("localhost"),
        [&](TypeParam &&socket, std::error_code const &code) {
            called = true;
            open   = socket.is_open();
            error  = code;
        },
        3s);
    EXPECT_TRUE(this->runs_until([&] { return called; }));
    EXPECT_TRUE(open);
    EXPECT_FALSE(error) << error.message();
    EXPECT_EQ(asked, 0);
}

TYPED_TEST(ProgramTransportNames, AreNotCalledByAConnectThatFails) {
    qb::io::tcp::socket plain;
    ASSERT_NE(plain.connect(refused_at_once()), 0);
    std::error_code const refusal{qb::io::socket::get_last_errno(), std::system_category()};
    std::error_code       completed, awaited;
    bool                  called = false, resumed = false;
    async::tcp::connect<TypeParam>(
        std::vector<qb::io::endpoint>{refused_at_once()}, std::string("localhost"),
        [&](TypeParam &&, std::error_code const &code) {
            called    = true;
            completed = code;
        },
        3s);
    async::coro_scheduler().spawn([&]() -> async::task<void> {
        auto       connecting = async::tcp::connect<Carrier<TypeParam>>(std::vector<qb::io::endpoint>{refused_at_once()}, "localhost", 3s);
        auto const socket     = co_await connecting;
        EXPECT_FALSE(socket.has_value());
        awaited = connecting.error();
        resumed = true;
    });
    EXPECT_TRUE(this->runs_until([&] { return called && resumed; }));
    EXPECT_EQ(completed, refusal) << completed.message();
    EXPECT_EQ(awaited, refusal) << awaited.message();
    EXPECT_EQ(asked, 0);
}

// A start, a line, a suspension and its resume: the one read is the line's.
TYPED_TEST(ProgramTransportNamesOfHeldInput, BringNoReadOfTheirOwn) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    TypeParam           reader;
    qb::io::tcp::socket peer;
    ASSERT_EQ(reader.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    CountsReads::reads = 0;
    const auto passes  = [] {
        for (int i = 0; i < 20; ++i) {
            async::run(EVRUN_NOWAIT);
            std::this_thread::sleep_for(1ms);
        }
    };
    reader.start();
    passes();
    EXPECT_EQ(CountsReads::reads, 0) << "a start that nothing was sent to";
    ASSERT_EQ(peer.write("line\n", 5), 5);
    EXPECT_TRUE(this->runs_until([&] { return reader.lines == 1; }));
    passes();
    EXPECT_EQ(CountsReads::reads, 1) << "a line of one segment";
    reader.pause_reading();
    passes();
    reader.resume_reading();
    passes();
    EXPECT_EQ(CountsReads::reads, 1) << "a resume that nothing waited for";
    EXPECT_EQ(asked, 0);
}

// A transport that says it is a TLS one, on a socket of the program's own: its failure is told by name, and the members
// that have the record's names, which do not say that they are the record's, are not asked for it.
TEST(ProgramTransportNamesOfAFailure, AreNotAskedForARecord) {
    struct Secure : Fails {
        static constexpr bool
        is_secure() noexcept {
            return true;
        }
    } const wire{};
    asked           = 0;
    const auto told = async::detail::disconnected_of(wire, 0, qb::io::ssl::failure_marker);
    EXPECT_EQ(told.error_code, std::errc::protocol_error);
    EXPECT_TRUE(told.message.empty()) << told.message;
    EXPECT_EQ(asked, 0);
}

// =============================================================================
// The write and read caps of a transport of the program's
// =============================================================================
//
// `tcp::client` gives its session the four names of the two caps where its transport has them, as qb's have. A transport of
// the program's may have none, or the one `publish()` reads: the session then names its own cap, or none, as in 3.3.0.

namespace program_transport_names_test {

/// A transport built on nothing of qb's, with no cap.
class OwnWire {
    qb::io::tcp::socket       _socket;
    qb::allocator::pipe<char> _in, _out;

public:
    using transport_io_type = qb::io::tcp::socket;
    transport_io_type &
    transport() noexcept {
        return _socket;
    }
    transport_io_type const &
    transport() const noexcept {
        return _socket;
    }
    qb::allocator::pipe<char> &
    in() noexcept {
        return _in;
    }
    qb::allocator::pipe<char> &
    out() noexcept {
        return _out;
    }
    std::size_t
    pendingRead() const noexcept {
        return _in.size();
    }
    std::size_t
    pendingWrite() const noexcept {
        return _out.size();
    }
    int
    read() noexcept {
        constexpr std::size_t room = 4096;
        auto *const           into = _in.allocate_back(room);
        const int             ret  = _socket.read(into, room);
        _in.free_back(ret > 0 ? room - static_cast<std::size_t>(ret) : room);
        return ret;
    }
    int
    write() noexcept {
        const int ret = _socket.write(_out.begin(), _out.size());
        if (ret > 0)
            _out.free_front(static_cast<std::size_t>(ret));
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
    }
    void
    close() noexcept {
        static_cast<void>(_socket.close());
    }
};
struct Caps {
    std::size_t
    max_write_buffer_size() const noexcept {
        return 8u;
    }
};
struct WireWithAWriteCap
    : OwnWire
    , Caps {};
struct WireWithTheFour : OwnWire {
    std::size_t read_cap = 64u, write_cap = 64u;
    std::size_t
    max_read_buffer_size() const noexcept {
        return read_cap;
    }
    void
    set_max_read_buffer_size(std::size_t size) noexcept {
        read_cap = size;
    }
    std::size_t
    max_write_buffer_size() const noexcept {
        return write_cap;
    }
    void
    set_max_write_buffer_size(std::size_t size) noexcept {
        write_cap = size;
    }
};

struct WireWithTheWriteTwo : OwnWire {
    std::size_t write_cap = 64u;
    std::size_t
    max_write_buffer_size() const noexcept {
        return write_cap;
    }
    void
    set_max_write_buffer_size(std::size_t size) noexcept {
        write_cap = size;
    }
};
/// Made to be inherited: every name of it is protected.
class KeptWire : protected WireWithAWriteCap {};
/// Its buffers and its socket are private, and the client is its friend.
class BefriendingWire : WireWithAWriteCap {
    template <typename, typename, typename>
    friend class async::tcp::client;

public:
    using Caps::max_write_buffer_size;
    using OwnWire::close;
    using OwnWire::eof;
    using OwnWire::flush;
    using OwnWire::pendingRead;
    using OwnWire::pendingWrite;
    using OwnWire::read;
    using OwnWire::write;
};

/// It never publishes, and so names no cap.
template <typename Transport>
class Listens : public async::tcp::client<Listens<Transport>, Transport, void> {
public:
    using Protocol = qb::protocol::text::command<Listens>;
    int lines      = 0;
    void
    on(typename Protocol::message &&) {
        ++lines;
    }
};

/// What a session of the program's answers with, whoever its cap is.
template <typename Derived, typename Transport, typename Server = void>
class Answers : public async::tcp::client<Derived, Transport, Server> {
public:
    using async::tcp::client<Derived, Transport, Server>::client;
    using Protocol = qb::protocol::text::command<Derived>;
    int lines      = 0;
    int reason     = 0;
    void
    on(typename Protocol::message &&message) {
        ++lines;
        this->publish(message.text, '\n');
    }
    void
    on(async::event::disconnected &&event) {
        reason = event.reason;
    }
};
struct TransportCap : Answers<TransportCap, WireWithAWriteCap> {};
struct OwnCap : Answers<OwnCap, OwnWire> {
    std::size_t
    max_write_buffer_size() const noexcept {
        return 8u;
    }
};
struct InheritedCap
    : Answers<InheritedCap, OwnWire>
    , Caps {};
class PrivateCap : public Answers<PrivateCap, OwnWire> {
    friend class async::io<PrivateCap>;
    std::size_t
    max_write_buffer_size() const noexcept {
        return 8u;
    }
};
struct QbsCap : Answers<QbsCap, qb::io::transport::tcp> {
    QbsCap() {
        set_max_write_buffer_size(8u);
    }
};
struct FourCap : Answers<FourCap, WireWithTheFour> {
    FourCap() {
        set_max_write_buffer_size(8u);
    }
};
/// The transport of a session, out of its reach but for a cast in the C style.
template <typename Transport, typename Session>
Transport &
transport_of(Session &session) noexcept {
    return (Transport &) session;
}
template <typename Session>
void
holds_eight(Session &session) noexcept {
    transport_of<WireWithTheWriteTwo>(session).set_max_write_buffer_size(8u);
}
struct TwoCap : Answers<TwoCap, WireWithTheWriteTwo> {
    TwoCap() {
        holds_eight(*this);
    }
};
struct KeptCap : Answers<KeptCap, KeptWire> {};
struct BefriendedCap : Answers<BefriendedCap, BefriendingWire> {};

/// A session's scope finds the program's names, and none of the class its transport lies in.
struct client_transport {
    std::size_t cap = 8u;
};
struct NamesItsOwn : Answers<NamesItsOwn, OwnWire> {
    client_transport its;
    std::size_t
    max_write_buffer_size() const noexcept {
        return its.cap;
    }
};
struct OfAnotherBase {
    std::size_t client_transport = 8u;
};
struct NamesAnotherBases
    : Answers<NamesAnotherBases, OwnWire>
    , OfAnotherBase {
    std::size_t
    max_write_buffer_size() const noexcept {
        return client_transport;
    }
};
struct Owner {
    int told = 0;
    std::shared_ptr<void>
    session(qb::uuid const &) const noexcept {
        return {};
    }
    void
    disconnected(qb::uuid const &) noexcept {
        ++told;
    }
};
struct ServedOwnCap : Answers<ServedOwnCap, OwnWire, Owner> {
    using Answers::Answers;
    std::size_t
    max_write_buffer_size() const noexcept {
        return 8u;
    }
};
struct ServedTransportCap : Answers<ServedTransportCap, WireWithAWriteCap, Owner> {
    using Answers::Answers;
};
struct ServedBefriendedCap : Answers<ServedBefriendedCap, BefriendingWire, Owner> {
    using Answers::Answers;
};

/// A session of either kind.
template <typename Session>
Session
made([[maybe_unused]] Owner &owner) {
    if constexpr (std::is_constructible_v<Session, Owner &>)
        return Session(owner);
    else
        return Session();
}
template <typename Session>
struct Held {
    Owner   owner;
    Session session = made<Session>(owner);
};

template <typename Session>
class ProgramTransportNamesOfAWriteCap : public ProgramTransportNamesTest {};
using Capped = ::testing::Types<TransportCap, OwnCap, InheritedCap, PrivateCap, QbsCap, FourCap, TwoCap, KeptCap, BefriendedCap, NamesItsOwn,
                                NamesAnotherBases, ServedOwnCap, ServedTransportCap, ServedBefriendedCap>;
template <typename Session>
class ProgramTransportNamesOfNoWriteCap : public ProgramTransportNamesTest {};
using Uncapped = ::testing::Types<Listens<OwnWire>, Listens<WireWithAWriteCap>, Listens<qb::io::transport::tcp>>;

/// A session has the four names, or none.
template <typename Session>
concept sets_a_cap = requires(Session &session) { session.set_max_read_buffer_size(std::size_t{}); }
                     || requires(Session &session) { session.set_max_write_buffer_size(std::size_t{}); };
template <typename Session>
concept reads_a_cap =
    requires(Session &session) { session.max_read_buffer_size(); } || requires(Session &session) { session.max_write_buffer_size(); };
template <typename Session>
concept has_the_four = requires(Session &session, Session const &read) {
    session.set_max_read_buffer_size(std::size_t{});
    session.set_max_write_buffer_size(std::size_t{});
    { read.max_read_buffer_size() } noexcept -> std::same_as<std::size_t>;
    { read.max_write_buffer_size() } noexcept -> std::same_as<std::size_t>;
};
static_assert(!sets_a_cap<Listens<OwnWire>> && !reads_a_cap<Listens<OwnWire>>);
static_assert(!sets_a_cap<TransportCap> && !reads_a_cap<TransportCap>);
static_assert(!sets_a_cap<TwoCap> && !reads_a_cap<TwoCap> && !reads_a_cap<KeptCap> && !reads_a_cap<BefriendedCap>);
static_assert(has_the_four<FourCap> && has_the_four<QbsCap>);

/// The names cost a session's objects nothing: what the client inherits is its transport, no octet more.
template <typename Transport>
using inherited_t = async::detail::qb_client_transport<Transport, async::io<Listens<Transport>>>;
static_assert(sizeof(inherited_t<OwnWire>) == sizeof(OwnWire));
static_assert(sizeof(inherited_t<WireWithTheFour>) == sizeof(WireWithTheFour));
static_assert(sizeof(inherited_t<qb::io::transport::tcp>) == sizeof(qb::io::transport::tcp));
#ifdef QB_HAS_SSL
static_assert(sizeof(inherited_t<qb::io::transport::stcp>) == sizeof(qb::io::transport::stcp));
#endif

} // namespace program_transport_names_test

TYPED_TEST_SUITE(ProgramTransportNamesOfAWriteCap, Capped);
TYPED_TEST_SUITE(ProgramTransportNamesOfNoWriteCap, Uncapped);

// A line is answered under the cap; what passes it ends the session.
TYPED_TEST(ProgramTransportNamesOfAWriteCap, IsTheTransportsOrTheSessions) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    Held<TypeParam>     held;
    auto               &session = held.session;
    qb::io::tcp::socket peer;
    ASSERT_EQ(session.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    session.start();
    ASSERT_EQ(peer.write("line\n", 5), 5);
    ASSERT_TRUE(this->runs_until([&] { return session.lines == 1 && session.out().empty(); }));
    char octets[8];
    EXPECT_EQ(qb::io::test::read_some_within(peer, octets, sizeof octets), 5);
    session.publish("12345678");
    EXPECT_EQ(session.disconnection_reason(), 0) << "the cap's own octets";
    session.publish("9");
    EXPECT_TRUE(this->runs_until([&] { return session.reason != 0; }));
    EXPECT_EQ(session.reason, static_cast<int>(async::event::disconnect_reason::buffer_overflow));
    EXPECT_EQ(held.owner.told, (std::is_constructible_v<TypeParam, Owner &> ? 1 : 0));
}

TYPED_TEST(ProgramTransportNamesOfNoWriteCap, IsNotAskedOfASessionThatPublishesNothing) {
    qb::io::tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), 0);
    TypeParam           session;
    qb::io::tcp::socket peer;
    ASSERT_EQ(session.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), 0);
    ASSERT_EQ(listener.accept(peer), qb::io::SocketStatus::Done);
    session.start();
    ASSERT_EQ(peer.write("line\n", 5), 5);
    EXPECT_TRUE(this->runs_until([&] { return session.lines == 1; }));
}

TEST(ProgramTransportNamesOfTheFour, AreSetThroughTheSession) {
    FourCap session;
    EXPECT_EQ(session.max_write_buffer_size(), 8u);
    EXPECT_EQ(session.max_read_buffer_size(), 64u);
    session.set_max_read_buffer_size(32u);
    EXPECT_EQ(session.max_read_buffer_size(), 32u);
}

TEST(ProgramTransportNamesOfTwo, AreTheTransportsThroughACast) {
    TwoCap session;
    EXPECT_EQ(transport_of<WireWithTheWriteTwo>(session).max_write_buffer_size(), 8u);
}
