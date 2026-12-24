/**
 * @file system/session/program-operations.cpp
 * @brief A class of the program's that wraps one of qb's operations: whom qb asks (Huly QB-1284).
 *
 * A program gives its session, its client or its reader a member of the name of one of the component's operations: it
 * holds what the object writes, decodes what it reads, says what keeps it alive. Release 3.3.0 asked the class, and qb
 * asks it still wherever 3.3.0's use of that member compiles on it (`detail::class_operations`). Each case is a program
 * that ran on 3.3.0, and asserts what it did there. The members of these names that have another purpose, which 3.3.0
 * refused to compile, are the subject of text-protocol-roundtrip and program-transport-names.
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

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <deque>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>
#include <qb/io/udp/socket.h>

#include "../../shared/coroutine_test_support.h"

namespace program_operations_test {

using namespace qb::io;
using namespace std::chrono_literals;
using qb::io::test::pump_until;

class ProgramOperations : public ::testing::Test {
protected:
    void
    SetUp() override {
        qb::io::test::reset_async_context();
    }
    void
    TearDown() override {
        async::listener::current.clear();
    }
};

// =============================================================================
// shared(): what keeps an object for the length of a dispatch
// =============================================================================

struct Room;

/// A client whose life is its room's: the room contains it, and its `shared()` says so.
class Guest : public use<Guest>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<Guest>;

    Room *room            = nullptr;
    long  held_in_handler = 0;

    std::shared_ptr<Room> shared();
    void                  on(Protocol::message &&);
};

struct Room : std::enable_shared_from_this<Room> {
    Guest guest;
};

std::shared_ptr<Room>
Guest::shared() {
    return room->shared_from_this();
}

void
Guest::on(Protocol::message &&) {
    held_in_handler = room->weak_from_this().use_count();
}

/// The same, `shared()` kept for the io base alone.
struct Lodge;
class Tenant : public use<Tenant>::tcp::client<> {
    friend qb::io::async::io<Tenant>;
    std::shared_ptr<Lodge> shared();

public:
    using Protocol         = qb::protocol::text::command<Tenant>;
    Lodge *lodge           = nullptr;
    long   held_in_handler = 0;
    void   on(Protocol::message &&);
};

struct Lodge : std::enable_shared_from_this<Lodge> {
    Tenant guest;
};

std::shared_ptr<Lodge>
Tenant::shared() {
    return lodge->shared_from_this();
}

void
Tenant::on(Protocol::message &&) {
    held_in_handler = lodge->weak_from_this().use_count();
}

/// Connects `client`, sends it one line and runs the loop until its handler ran.
template <typename Client>
void
serve_one_line(Client &client, bool (*handled)(Client const &)) {
    tcp::listener listener;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    ASSERT_EQ(client.transport().connect_v4("127.0.0.1", listener.local_endpoint().port()), SocketStatus::Done);
    tcp::socket peer;
    ASSERT_EQ(listener.accept(peer), SocketStatus::Done);
    client.start();
    ASSERT_EQ(peer.write("line\n", 5), 5);
    ASSERT_TRUE(pump_until([&] { return handled(client); }, 5s));
}

// A client without a server has no `shared()` of qb's: nothing but the class can say who owns it. A handler that lets the
// last other reference go ran on in a destroyed object.
TEST_F(ProgramOperations, AStandaloneClientsOwnSharedHoldsWhatContainsIt) {
    const auto room  = std::make_shared<Room>();
    room->guest.room = room.get();
    serve_one_line<Guest>(room->guest, [](Guest const &guest) { return guest.held_in_handler != 0; });
    EXPECT_EQ(room->guest.held_in_handler, 2) << "the test's reference, and one the dispatch holds";
    EXPECT_EQ(room.use_count(), 1) << "the dispatch kept the room past its end";
}

TEST_F(ProgramOperations, AnOperationKeptForTheIoBaseAloneIsAskedToo) {
    const auto lodge   = std::make_shared<Lodge>();
    lodge->guest.lodge = lodge.get();
    serve_one_line<Tenant>(lodge->guest, [](Tenant const &guest) { return guest.held_in_handler != 0; });
    EXPECT_EQ(lodge->guest.held_in_handler, 2);
    EXPECT_EQ(lodge.use_count(), 1);
}

class SharingServer;

/// A session whose `shared()` returns what it shares with others, and not itself.
class SharingSession : public use<SharingSession>::tcp::client<SharingServer> {
public:
    using Protocol = qb::protocol::text::command<SharingSession>;
    using client::client;

    std::shared_ptr<int> table             = std::make_shared<int>(0);
    long                 tables_in_handler = 0;
    long                 owners_in_handler = 0;

    std::shared_ptr<int>
    shared() {
        return table;
    }
    void on(Protocol::message &&);
};

class SharingServer : public use<SharingServer>::tcp::server<SharingSession> {
public:
    void
    on(IOSession &) {}
};

void
SharingSession::on(Protocol::message &&) {
    tables_in_handler = table.use_count();
    owners_in_handler = server().sessions().begin()->second.use_count();
}

/// One session of `server`, and one line for it. The session, held by the caller past the dispatch.
template <typename Server>
void
session_served_one_line(Server &server, std::shared_ptr<typename Server::IOSession> &session) {
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    ASSERT_TRUE(pump_until([&] { return server.session_count() == 1u; }, 5s));
    session = server.sessions().begin()->second;
    EXPECT_EQ(peer.write("line\n", 5), 5);
    EXPECT_TRUE(pump_until([&] { return session->owners_in_handler != 0; }, 5s));
}

// 3.3.0 held what the class returned, and the session itself only when that was the session. Both are held.
TEST_F(ProgramOperations, ASessionsOwnSharedIsHeldBesideTheSession) {
    SharingServer                   server;
    std::shared_ptr<SharingSession> session;
    ASSERT_NO_FATAL_FAILURE(session_served_one_line(server, session));
    EXPECT_EQ(session->tables_in_handler, 2) << "the session's own reference, and one the dispatch holds";
    EXPECT_EQ(session->owners_in_handler, 3) << "the registry's, the test's, and one the dispatch holds";
    EXPECT_EQ(session->table.use_count(), 1);
}

// =============================================================================
// write(), read(), flush(), eof(), in(): a datagram server, whose class can forward them
// =============================================================================

/// One message a datagram, whatever it holds.
template <typename IO>
class WholeDatagram : public async::AProtocol<IO> {
public:
    struct message {
        std::string text;
    };
    explicit WholeDatagram(IO &io) noexcept
        : async::AProtocol<IO>(io) {}
    std::size_t
    getMessageSize() noexcept final {
        return this->_io.in().size();
    }
    void
    onMessage(std::size_t size) noexcept final {
        this->_io.on(message{std::string(this->_io.in().begin(), size)});
    }
    void
    reset() noexcept final {}
};

/// A peer of a datagram server: what it sent, and each datagram it was answered.
class Asker {
    udp::socket _socket;
    endpoint    _to;

public:
    std::vector<std::string> answers;

    explicit Asker(endpoint const &to)
        : _to(endpoint().as_in("127.0.0.1", to.port())) {
        EXPECT_TRUE(_socket.init(AF_INET));
        _socket.set_nonblocking(true);
    }
    void
    ask(std::string const &text) {
        EXPECT_EQ(_socket.write(text.data(), text.size(), _to), static_cast<int>(text.size()));
    }
    std::string
    received() {
        char     buffer[2048];
        endpoint from;
        for (int size; (size = _socket.read(buffer, sizeof buffer, from)) > 0;)
            answers.emplace_back(buffer, static_cast<std::size_t>(size));
        std::string all;
        for (auto const &answer : answers)
            all += answer;
        return all;
    }
};

class CountingServer : public use<CountingServer>::udp::server {
public:
    using Protocol = qb::protocol::text::command<CountingServer>;
    int writes = 0, reads = 0, flushes = 0, ends = 0, inputs = 0;

    int
    write() noexcept {
        ++writes;
        return server::write();
    }
    int
    read() noexcept {
        ++reads;
        return server::read();
    }
    void
    flush(std::size_t size) noexcept {
        ++flushes;
        server::flush(size);
    }
    void
    eof() noexcept {
        ++ends;
        server::eof();
    }
    auto &
    in() noexcept {
        ++inputs;
        return server::in();
    }
    void
    on(Protocol::message &&message) {
        *this << message.text;
    }
};

TEST_F(ProgramOperations, AServersForwardingOperationsAreCalled) {
    CountingServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    asker.ask("question\n");
    EXPECT_TRUE(pump_until([&] { return asker.received() == "question"; }, 5s));
    EXPECT_GE(server.writes, 1);
    EXPECT_GE(server.reads, 1);
    EXPECT_EQ(server.flushes, 1);
    EXPECT_GE(server.ends, 1);
    EXPECT_GE(server.inputs, 1) << "qb's framer reads the input of the class";
}

/// A server that decides when its answers leave.
class HoldingServer : public use<HoldingServer>::udp::server {
public:
    using Protocol = WholeDatagram<HoldingServer>;
    bool held      = true;
    int  attempts = 0, questions = 0;

    int
    write() noexcept {
        ++attempts;
        return held ? 0 : server::write();
    }
    void
    on(Protocol::message &&message) {
        ++questions;
        *this << message.text;
    }
};

TEST_F(ProgramOperations, AServersOwnWriteHoldsItsAnswers) {
    HoldingServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    for (auto const *question : {"a", "b", "c", "d"})
        asker.ask(question);
    ASSERT_TRUE(pump_until([&] { return server.questions == 4 && server.attempts > 4; }, 5s));
    EXPECT_EQ(asker.received(), "") << "an answer left while the class held its output";
    server.held = false;
    EXPECT_TRUE(pump_until([&] { return asker.received() == "abcd"; }, 5s));
}

class HoldingTcpServer;

/// The same on a TCP session, whose transport is out of its reach: it writes its queue itself.
class HoldingSession : public use<HoldingSession>::tcp::client<HoldingTcpServer> {
    friend qb::io::async::io<HoldingSession>;
    int
    write() noexcept {
        ++attempts;
        if (held)
            return 0;
        const int sent = transport().write(out().begin(), out().size());
        if (sent > 0)
            out().free_front(static_cast<std::size_t>(sent));
        return sent;
    }

public:
    using Protocol = qb::protocol::text::command<HoldingSession>;
    using client::client;
    bool held     = true;
    int  attempts = 0;
    void
    on(Protocol::message &&message) {
        *this << message.text << Protocol::end;
    }
};

class HoldingTcpServer : public use<HoldingTcpServer>::tcp::server<HoldingSession> {
public:
    void
    on(IOSession &) {}
};

/// What `peer` has read once it is `expected`, or after five seconds.
std::string
received_by(tcp::socket &peer, std::string const &expected) {
    std::string got;
    peer.set_nonblocking(true);
    (void) pump_until(
        [&] {
            char buffer[256];
            if (const int size = peer.read(buffer, sizeof buffer); size > 0)
                got.append(buffer, static_cast<std::size_t>(size));
            return got == expected;
        },
        5s);
    return got;
}

TEST_F(ProgramOperations, ASessionsOwnWriteHoldsItsAnswers) {
    HoldingTcpServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    ASSERT_TRUE(pump_until([&] { return server.session_count() == 1u; }, 5s));
    auto &session = *server.sessions().begin()->second;
    ASSERT_EQ(peer.write("line\n", 5), 5);
    ASSERT_TRUE(pump_until([&] { return session.attempts > 2; }, 5s));
    char octet = 0;
    peer.set_nonblocking(true);
    EXPECT_LT(peer.read(&octet, 1), 0) << "an answer left while the class held its output";
    session.held = false;
    EXPECT_EQ(received_by(peer, "line\n"), "line\n");
}

class CappedServer;

/// A session that names its own bound.
class CappedSession : public use<CappedSession>::tcp::client<CappedServer> {
public:
    using Protocol = qb::protocol::text::command<CappedSession>;
    using client::client;
    std::size_t
    max_write_buffer_size() const noexcept {
        return 8;
    }
    void
    on(Protocol::message &&message) {
        publish(message.text);
    }
    void on(async::event::disconnected &&event);
};

class CappedServer : public use<CappedServer>::tcp::server<CappedSession> {
public:
    int reason = 0;
    void
    on(IOSession &) {}
};

void
CappedSession::on(async::event::disconnected &&event) {
    server().reason = event.reason;
}

TEST_F(ProgramOperations, ASessionsOwnWriteCapEndsIt) {
    CappedServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    ASSERT_EQ(peer.write("eight--8\n", 9), 9);
    EXPECT_EQ(received_by(peer, "eight--8"), "eight--8") << "the cap itself is allowed";
    EXPECT_EQ(server.reason, 0);
    ASSERT_EQ(peer.write("nine----9\n", 10), 10);
    EXPECT_TRUE(pump_until([&] { return server.reason != 0; }, 5s));
    EXPECT_EQ(server.reason, static_cast<int>(async::event::disconnect_reason::buffer_overflow));
}

/// A server that bounds what it queues itself, and counts how often it is asked.
class CappedDatagramServer : public use<CappedDatagramServer>::udp::server {
public:
    using Protocol     = qb::protocol::text::command<CappedDatagramServer>;
    std::size_t cap    = static_cast<std::size_t>(-1);
    std::size_t held   = 0; ///< what its queue held once it had answered
    int         asked  = 0;
    int         reason = 0;

    std::size_t
    max_write_buffer_size() noexcept {
        ++asked;
        return cap;
    }
    void
    on(Protocol::message &&message) {
        *this << message.text;
        held = pendingWrite();
    }
    void
    on(async::event::disconnected &&event) {
        reason = event.reason;
    }
};

TEST_F(ProgramOperations, AServersOwnWriteCapEndsIt) {
    CappedDatagramServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    asker.ask("eight--8\n");
    EXPECT_TRUE(pump_until([&] { return asker.received() == "eight--8"; }, 5s));
    EXPECT_EQ(server.asked, 1) << "the cap is asked once an operand, as in 3.3.0";
    server.cap = server.held; // that datagram's: allowed, and one of more octets not
    asker.answers.clear();
    asker.ask("eight--8\n");
    EXPECT_TRUE(pump_until([&] { return asker.received() == "eight--8"; }, 5s)) << "the cap itself is allowed";
    EXPECT_EQ(server.reason, 0);
    asker.ask("seventeen------17\n");
    EXPECT_TRUE(pump_until([&] { return server.reason != 0; }, 5s));
    EXPECT_EQ(server.reason, static_cast<int>(async::event::disconnect_reason::buffer_overflow));
}

/// A server whose peer sends one line in several datagrams.
class ReassemblingServer : public use<ReassemblingServer>::udp::server {
    // For its io base alone, which reads it.
    friend class async::io<ReassemblingServer>;
    static constexpr bool has_reset_on_pending_read = false;

public:
    using Protocol = qb::protocol::text::command<ReassemblingServer>;
    std::vector<std::string> lines;
    void
    on(Protocol::message &&message) {
        lines.emplace_back(message.text);
        *this << message.text;
    }
};

TEST_F(ProgramOperations, AServerThatKeepsAnIncompleteFramePutsItsLineTogether) {
    ReassemblingServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    asker.ask("he");
    ASSERT_TRUE(pump_until([&] { return server.pendingRead() == 2; }, 5s));
    asker.ask("llo\n");
    ASSERT_TRUE(pump_until([&] { return !server.lines.empty(); }, 5s));
    EXPECT_EQ(server.lines.front(), "hello");
    EXPECT_TRUE(pump_until([&] { return asker.received() == "hello"; }, 5s)) << "it is a datagram server all the same";
}

// =============================================================================
// A file reader: read(), flush(), eof(), close(), do_read
// =============================================================================

/// A file of this test, removed at its end.
class ScratchFile {
public:
    std::string const path;
    explicit ScratchFile(std::string const &name)
        : path(::testing::TempDir() + "qb-program-operations-" + name + ".txt") {
        std::ofstream(path, std::ios::trunc | std::ios::binary) << "one\n";
    }
    ~ScratchFile() {
        remove();
    }
    void
    append(std::string const &text) const {
        std::ofstream(path, std::ios::app | std::ios::binary) << text;
    }
    void
    remove() const {
        std::remove(path.c_str());
    }
};

/// A reader that keeps count of what it reads, and closes the file its own way.
class CountingReader : public use<CountingReader>::file {
public:
    using Protocol    = qb::protocol::text::command<CountingReader>;
    int         reads = 0, flushes = 0, ends = 0, closes = 0;
    std::string lines;

    int
    read() noexcept {
        ++reads;
        const int size = transport().read(in().allocate_back(64), 64);
        in().free_back(static_cast<std::size_t>(64 - (size > 0 ? size : 0)));
        return size;
    }
    void
    flush(std::size_t size) noexcept {
        ++flushes;
        in().free_front(size);
    }
    void
    eof() noexcept {
        ++ends;
        if (in().empty())
            in().reset();
    }
    void
    close() noexcept {
        ++closes;
        transport().close();
    }
    void
    on(Protocol::message &&message) {
        lines += std::string(message.text) + ' ';
    }
};

TEST_F(ProgramOperations, AFileReadersOwnOperationsAreCalled) {
    const ScratchFile file{"counting"};
    CountingReader    reader;
    ASSERT_GE(reader.transport().open(file.path, O_RDWR), 0);
    reader.start(file.path, 20ms);
    file.append("two\nthree\n");
    ASSERT_TRUE(pump_until([&] { return reader.lines == "one two three "; }, 10s)) << reader.lines;
    EXPECT_GE(reader.reads, 1);
    EXPECT_EQ(reader.flushes, 3);
    EXPECT_GE(reader.ends, 1);
#ifndef _WIN32 // an open file is not removed there
    EXPECT_EQ(reader.closes, 0);
    file.remove();
    EXPECT_TRUE(pump_until([&] { return reader.closes == 1; }, 10s));
#endif
}

/// A reader that is told of each change and reads the file itself.
class ToldReader : public use<ToldReader>::file {
public:
    using Protocol                = qb::protocol::text::command<ToldReader>;
    static constexpr bool do_read = false;
    int                   told = 0, lines = 0;
    void
    on(async::event::file const &) {
        ++told;
    }
    void
    on(Protocol::message &&) {
        ++lines;
    }
};

TEST_F(ProgramOperations, AReaderThatReadsItsFileItselfIsOnlyTold) {
    const ScratchFile file{"told"};
    ToldReader        reader;
    ASSERT_GE(reader.transport().open(file.path, O_RDWR), 0);
    reader.start(file.path, 20ms);
    file.append("two\n");
    ASSERT_TRUE(pump_until([&] { return reader.told != 0; }, 10s));
    EXPECT_EQ(reader.lines, 0) << "qb read the file of a class that says it does not want it read";
    char first[4] = {};
    EXPECT_EQ(reader.transport().read(first, 4), 4) << "nothing of the file is taken";
}

// =============================================================================
// pendingWrite() and out() with write(), pendingRead() and in() with read(): a queue, or an input, of the class's own
// =============================================================================

/// What goes out of an outbox: a message at a time, each a write of its own.
class Outbox {
    std::deque<std::string> _messages;

public:
    void
    push(std::string message) {
        _messages.push_back(std::move(message));
    }
    [[nodiscard]] std::size_t
    size() const noexcept {
        std::size_t all = 0;
        for (auto const &message : _messages)
            all += message.size();
        return all;
    }
    template <typename Send>
    int
    send(Send const &send) noexcept {
        if (_messages.empty())
            return 0;
        const int sent = send(_messages.front());
        if (sent > 0) {
            _messages.front().erase(0, static_cast<std::size_t>(sent));
            if (_messages.front().empty())
                _messages.pop_front();
        }
        return sent;
    }
};

class OutboxTcpServer;

class OutboxSession : public use<OutboxSession>::tcp::client<OutboxTcpServer> {
    Outbox _outbox;

public:
    using Protocol = qb::protocol::text::command<OutboxSession>;
    using client::client;
    void
    on(Protocol::message &&message) {
        _outbox.push(std::string(message.text) + '\n');
        _outbox.push("done\n");
        ready_to_write();
    }
    int
    write() noexcept {
        return _outbox.send([this](std::string const &message) { return transport().write(message.data(), message.size()); });
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _outbox.size();
    }
};

class OutboxTcpServer : public use<OutboxTcpServer>::tcp::server<OutboxSession> {
public:
    void
    on(IOSession &) {}
};

TEST_F(ProgramOperations, ASessionsOwnOutboxLeavesMessageByMessage) {
    OutboxTcpServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    ASSERT_EQ(peer.write("one\ntwo\n", 8), 8);
    EXPECT_EQ(received_by(peer, "one\ndone\ntwo\ndone\n"), "one\ndone\ntwo\ndone\n");
}

class OutboxServer : public use<OutboxServer>::udp::server {
    Outbox _outbox;

public:
    using Protocol = WholeDatagram<OutboxServer>;
    void
    on(Protocol::message &&message) {
        _outbox.push(message.text);
        _outbox.push("+");
        ready_to_write();
    }
    int
    write() noexcept {
        return _outbox.send([this](std::string const &message) { return transport().write(message.data(), message.size(), getSource()); });
    }
    [[nodiscard]] std::size_t
    pendingWrite() const noexcept {
        return _outbox.size();
    }
};

TEST_F(ProgramOperations, AServersOwnOutboxLeavesMessageByMessage) {
    OutboxServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    asker.ask("one");
    asker.ask("two");
    EXPECT_TRUE(pump_until([&] { return asker.received() == "one+two+"; }, 5s));
    EXPECT_EQ(asker.answers.size(), 4u);
}

/// Each octet as this test's encoding has it, and back.
char
encoded(char const octet) noexcept {
    return octet == '\n' ? octet : static_cast<char>(octet ^ 0x20);
}

class EncodingServer;

/// What a `write()` of the program's answers: 3.3.0 asked it whether it is an error, and how many octets it counts.
class Written {
    int _octets;

public:
    explicit Written(int octets) noexcept
        : _octets(octets) {}
    [[nodiscard]] bool
    operator<(int other) const noexcept {
        return _octets < other;
    }
    explicit
    operator std::size_t() const noexcept {
        return static_cast<std::size_t>(_octets);
    }
};

/// A session that queues what it publishes in a pipe of its own and encodes it as it leaves; what comes, it decodes into
/// another, which its protocol frames. Its functions stand below the handler that publishes, and leave their type to be
/// deduced: where the handler is compiled, none has one yet.
class EncodingSession : public use<EncodingSession>::tcp::client<EncodingServer> {
    qb::allocator::pipe<char> _clear_out, _clear_in;

public:
    using Protocol = qb::protocol::text::command<EncodingSession>;
    using client::client;
    void
    on(Protocol::message &&message) {
        *this << message.text << Protocol::end;
    }
    auto &
    out() noexcept {
        return _clear_out;
    }
    [[nodiscard]] auto
    pendingWrite() const noexcept {
        return _clear_out.size();
    }
    auto
    write() noexcept {
        std::string wire(_clear_out.begin(), _clear_out.size());
        for (char &octet : wire)
            octet = encoded(octet);
        const int sent = transport().write(wire.data(), wire.size());
        if (sent > 0)
            _clear_out.free_front(static_cast<std::size_t>(sent));
        return Written{sent};
    }
    auto &
    in() noexcept {
        return _clear_in;
    }
    [[nodiscard]] auto
    pendingRead() const noexcept {
        return _clear_in.size();
    }
    auto
    read() noexcept {
        char      wire[256];
        const int size = transport().read(wire, sizeof wire);
        for (int i = 0; i < size; ++i)
            *_clear_in.allocate_back(1) = encoded(wire[i]);
        return size;
    }
    void
    flush(std::size_t size) noexcept {
        _clear_in.free_front(size);
    }
    void
    eof() noexcept {
        if (_clear_in.empty())
            _clear_in.reset();
    }
};

class EncodingServer : public use<EncodingServer>::tcp::server<EncodingSession> {
public:
    void
    on(IOSession &) {}
};

TEST_F(ProgramOperations, ASessionsOwnQueueAndInputCarryWhatItEncodes) {
    EncodingServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    ASSERT_EQ(peer.write("ONE\nTWO\n", 8), 8);
    EXPECT_EQ(received_by(peer, "ONE\nTWO\n"), "ONE\nTWO\n");
    ASSERT_EQ(server.session_count(), 1u);
    auto &session = *server.sessions().begin()->second;
    EXPECT_EQ(session.client::out().size(), 0u) << "publish() appended to the queue the class does not send";
    EXPECT_EQ(session.client::in().size(), 0u);
}

/// A datagram server that queues what it publishes in a pipe of its own, whose type is deduced below its handler.
class EncodingDatagramServer : public use<EncodingDatagramServer>::udp::server {
    qb::allocator::pipe<char> _clear_out;

public:
    using Protocol = WholeDatagram<EncodingDatagramServer>;
    void
    on(Protocol::message &&message) {
        *this << message.text << '+';
    }
    auto &
    out() noexcept {
        return _clear_out;
    }
    [[nodiscard]] auto
    pendingWrite() const noexcept {
        return _clear_out.size();
    }
    auto
    write() noexcept {
        std::string wire(_clear_out.begin(), _clear_out.size());
        for (char &octet : wire)
            octet = encoded(octet);
        const int sent = wire.empty() ? 0 : transport().write(wire.data(), wire.size(), getSource());
        if (sent > 0)
            _clear_out.free_front(static_cast<std::size_t>(sent));
        return sent;
    }
};

TEST_F(ProgramOperations, AServersOwnQueueIsTheOneItPublishesTo) {
    EncodingDatagramServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    asker.ask("one");
    const std::string answer{encoded('o'), encoded('n'), encoded('e'), encoded('+')};
    EXPECT_TRUE(pump_until([&] { return asker.received() == answer; }, 5s));
    EXPECT_EQ(asker.answers.size(), 1u);
    EXPECT_EQ(server.server::pendingWrite(), 0u) << "the handler's operands went to the queue the class does not send";
}

/// A datagram server that decodes what comes into a pipe of its own, which its protocol frames.
class DecodingDatagramServer : public use<DecodingDatagramServer>::udp::server {
    qb::allocator::pipe<char> _clear_in;

public:
    using Protocol = qb::protocol::text::command<DecodingDatagramServer>;
    void
    on(Protocol::message &&message) {
        *this << message.text;
    }
    auto &
    in() noexcept {
        return _clear_in;
    }
    [[nodiscard]] std::size_t
    pendingRead() const noexcept {
        return _clear_in.size();
    }
    int
    read() noexcept {
        const int size = server::read();
        for (std::size_t i = 0; i != server::in().size(); ++i)
            *_clear_in.allocate_back(1) = encoded(server::in().begin()[i]);
        server::in().reset();
        return size;
    }
    void
    flush(std::size_t size) noexcept {
        _clear_in.free_front(size);
    }
    void
    eof() noexcept {
        if (_clear_in.empty())
            _clear_in.reset();
    }
};

TEST_F(ProgramOperations, AnIncompleteDatagramIsDroppedFromTheInputTheClassFrames) {
    DecodingDatagramServer server;
    ASSERT_EQ(server.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    Asker asker{server.transport().local_endpoint()};
    asker.ask({encoded('o'), encoded('n'), encoded('e')});
    asker.ask({encoded('t'), encoded('w'), encoded('o'), '\n'});
    EXPECT_TRUE(pump_until([&] { return !asker.received().empty(); }, 5s));
    EXPECT_EQ(asker.received(), "two") << "a datagram's rest was framed with the next one";
}

class LineServer;

/// Overloads of the class's own beside qb's members, which it brings in: what a call without arguments finds is qb's.
class LineSession : public use<LineSession>::tcp::client<LineServer> {
public:
    using Protocol = qb::protocol::text::command<LineSession>;
    using client::client;
    using client::out;
    void
    out(std::string const &line) {
        out() << line << '\n';
        ready_to_write();
    }
    void
    on(Protocol::message &&message) {
        out(std::string(message.text));
    }
};

class LineServer : public use<LineServer>::tcp::server<LineSession> {
public:
    void
    on(IOSession &) {}
};

class BlockDatagramServer : public use<BlockDatagramServer>::udp::server {
public:
    using Protocol = WholeDatagram<BlockDatagramServer>;
    using server::out;
    using server::pendingRead;
    using server::pendingWrite;
    std::size_t blocks = 0;

    void
    out(std::string const &text) {
        *this << text << '+';
    }
    [[nodiscard]] std::size_t
    pendingRead(std::size_t block) const noexcept {
        return (pendingRead() + block - 1) / block;
    }
    [[nodiscard]] std::size_t
    pendingWrite(std::size_t block) const noexcept {
        return (pendingWrite() + block - 1) / block;
    }
    void
    on(Protocol::message &&message) {
        out(message.text);
        blocks = pendingWrite(4);
    }
};

TEST_F(ProgramOperations, OverloadsBesideQbsMembersLeaveThemQbs) {
    LineServer server;
    ASSERT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    ASSERT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    ASSERT_EQ(peer.write("three\n", 6), 6);
    EXPECT_EQ(received_by(peer, "three\n"), "three\n");

    BlockDatagramServer datagrams;
    ASSERT_EQ(datagrams.transport().bind_v4(0, "127.0.0.1"), SocketStatus::Done);
    datagrams.start();
    Asker asker{datagrams.transport().local_endpoint()};
    asker.ask("one");
    EXPECT_TRUE(pump_until([&] { return asker.received() == "one+"; }, 5s));
    EXPECT_EQ(asker.answers.size(), 1u);
    EXPECT_GE(datagrams.blocks, 1u);
}

} // namespace program_operations_test
