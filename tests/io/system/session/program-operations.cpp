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
#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/listener.h>
#include <qb/io/tcp/socket.h>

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
auto
session_served_one_line(Server &server) {
    EXPECT_EQ(server.transport().listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    server.start();
    tcp::socket peer;
    EXPECT_EQ(peer.connect_v4("127.0.0.1", server.transport().local_endpoint().port()), SocketStatus::Done);
    EXPECT_TRUE(pump_until([&] { return server.session_count() == 1u; }, 5s));
    auto session = server.sessions().begin()->second;
    EXPECT_EQ(peer.write("line\n", 5), 5);
    EXPECT_TRUE(pump_until([&] { return session->owners_in_handler != 0; }, 5s));
    return session;
}

// 3.3.0 held what the class returned, and the session itself only when that was the session. Both are held.
TEST_F(ProgramOperations, ASessionsOwnSharedIsHeldBesideTheSession) {
    SharingServer server;
    const auto    session = session_served_one_line(server);
    EXPECT_EQ(session->tables_in_handler, 2) << "the session's own reference, and one the dispatch holds";
    EXPECT_EQ(session->owners_in_handler, 3) << "the registry's, the test's, and one the dispatch holds";
    EXPECT_EQ(session->table.use_count(), 1);
}

} // namespace program_operations_test
