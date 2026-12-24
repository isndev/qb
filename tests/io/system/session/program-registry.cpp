/**
 * @file system/session/program-registry.cpp
 * @brief What a server's registry asks of a session's class: its id(), its start(), its disconnect() (Huly QB-1284).
 *
 * 3.3.0 registered a session under `session->id()`, started it by `session->start()`, ended an unregistered one by
 * `session->disconnect()` and was told of its end by its id(): a class that names one of the three is called. And qb
 * finds a session by the key it was REGISTERED under, which the session's `tcp::client` part keeps as its own id: one
 * whose id() gives another since is held by its dispatch and leaves its server at its end, and takes no other out.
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

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <qb/io/async.h>
#include <qb/io/protocol/text.h>
#include <qb/io/tcp/socket.h>
#include <qb/uuid.h>
#include "../../shared/coroutine_test_support.h"

namespace program_registry_test {

using namespace std::chrono_literals;
using qb::io::SocketStatus;
using qb::io::test::pump_until;

qb::uuid
account(std::uint8_t const number) {
    std::array<std::uint8_t, 16> octets{};
    octets[15] = number;
    return qb::uuid(octets.begin(), octets.end());
}

/// A session the program knows by the account it serves. `Server` runs each line it is sent.
template <typename Server>
class AccountOf : public qb::io::use<AccountOf<Server>>::tcp::template client<Server> {
    using part = typename qb::io::use<AccountOf<Server>>::tcp::template client<Server>;

public:
    using Protocol = qb::protocol::text::command<AccountOf>;
    using part::part;
    static inline int ended  = 0;          ///< how many have died
    const qb::uuid    drawn  = part::id(); ///< the id qb gave it, as its constructor sees it
    qb::uuid          serves = qb::generate_random_uuid();
    const qb::uuid    key    = serves; ///< the id it is registered under
    int               starts = 0;
    int               stops  = 0;

    ~AccountOf() {
        ++ended;
    }
    void
    on(typename Protocol::message &&message) {
        this->server().run(*this, std::string(message.text));
    }
    void
    start() {
        ++starts;
        part::start();
    }
    void
    disconnect() {
        ++stops;
        part::disconnect();
    }
    [[nodiscard]] auto
    id() const noexcept {
        return serves;
    }
    /// The id of the part qb gives it.
    [[nodiscard]] qb::uuid
    given() const noexcept {
        return part::id();
    }
};

/// A connection of `Server`'s: the session, and its peer.
template <typename Server>
struct connection_of {
    qb::io::tcp::socket         peer;
    typename Server::IOSession *session = nullptr;

    explicit connection_of(Server &server) {
        qb::io::tcp::listener listener;
        qb::io::tcp::socket   accepted;
        EXPECT_EQ(listener.listen_v4(0, "127.0.0.1"), SocketStatus::Done);
        EXPECT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), SocketStatus::Done);
        EXPECT_EQ(listener.accept(accepted), SocketStatus::Done);
        session = server.registerSession(std::move(accepted));
    }
    void
    say(std::string const &line) {
        EXPECT_EQ(peer.write((line + '\n').data(), line.size() + 1), static_cast<int>(line.size() + 1));
    }
};

class AccountServer : public qb::io::use<AccountServer>::tcp::server<AccountOf<AccountServer>> {
public:
    using run_t = std::function<void(IOSession &, std::string const &)>;
    run_t run   = [](IOSession &, std::string const &) {
    };
    std::vector<qb::uuid> told = {}; ///< the ends it was told
    int                   lost = 0;  ///< ... under a key that finds no session

    void
    on(IOSession &) {}
    void
    disconnected(qb::uuid ident) {
        told.push_back(ident);
        lost += !session(ident);
        server::disconnected(ident);
    }
};
using Account    = AccountServer::IOSession;
using connection = connection_of<AccountServer>;

class ProgramRegistry : public ::testing::Test {
protected:
    AccountServer server;

    void
    SetUp() override {
        qb::io::async::init();
        Account::ended = 0;
    }
    void
    TearDown() override {
        qb::io::async::listener::current.clear();
    }
    [[nodiscard]] bool
    told() {
        return pump_until([&] { return !server.told.empty(); }, 5s);
    }
};

TEST_F(ProgramRegistry, ASessionIsRegisteredUnderTheIdItsClassNames) {
    connection one{server};
    ASSERT_NE(one.session, nullptr);
    const auto ident = one.session->id();
    EXPECT_EQ(server.session(ident).get(), one.session);
    EXPECT_EQ(server.sessions().count(ident), 1u);
    EXPECT_EQ(one.session->shared().get(), one.session);
    EXPECT_EQ(one.session->starts, 1) << "a registration starts the session by its class's start()";
    one.peer.disconnect();
    ASSERT_TRUE(told());
    EXPECT_EQ(server.told.front(), ident);
    EXPECT_EQ(server.session_count(), 0u) << "the session is still registered after its end";
}

TEST_F(ProgramRegistry, UnregisteringEndsASessionByItsClasssDisconnect) {
    connection one{server};
    const auto held = server.session(one.session->id());
    ASSERT_NE(held, nullptr);
    server.unregisterSession(held->id());
    EXPECT_EQ(held->stops, 1);
    EXPECT_TRUE(pump_until([&] { return server.session_count() == 0u; }, 5s));
}

/// A session that leaves its server inside its own handler lives to the end of that dispatch, whatever id it has by then.
TEST_F(ProgramRegistry, ADispatchHoldsASessionThatNamesItsId) {
    int alive  = 0;
    server.run = [&](Account &session, std::string const &line) {
        const auto key = session.key;
        if (line.starts_with("renamed"))
            session.serves = account(1);
        else if (line.ends_with("erased"))
            server.sessions().erase(key);
        else
            static_cast<void>(server.extractSession(key));
        alive += Account::ended == 0;
    };
    for (auto const *lines : {"erased\n", "extracted\n", "renamed\nto be erased\n", "renamed\nto be extracted\n"}) {
        SCOPED_TRACE(lines);
        const std::string all{lines};
        Account::ended = alive = 0;
        connection one{server};
        if (const auto first = all.find('\n') + 1; first != all.size()) { // two dispatches: the second finds the new id
            one.say("renamed");
            ASSERT_TRUE(pump_until([&] { return alive == 1; }, 5s));
            one.say(all.substr(first, all.size() - first - 1));
            ASSERT_TRUE(pump_until([&] { return Account::ended == 1; }, 5s));
            EXPECT_EQ(alive, 2) << "the session died under its handler";
        } else {
            one.say(all.substr(0, first - 1));
            ASSERT_TRUE(pump_until([&] { return Account::ended == 1; }, 5s));
            EXPECT_EQ(alive, 1) << "the session died under its handler";
        }
        EXPECT_EQ(server.session_count(), 0u);
    }
}

TEST_F(ProgramRegistry, ASessionWhoseIdChangesLeavesItsServerAtItsEnd) {
    server.run = [&](Account &session, std::string const &) {
        session.serves = account(1);
    };
    connection one{server};
    const auto key = one.session->id();
    one.say("rename");
    ASSERT_TRUE(pump_until([&] { return one.session->id() == account(1); }, 5s));
    one.peer.disconnect();
    ASSERT_TRUE(told());
    EXPECT_EQ(server.told.front(), key) << "a server is told the key it knows the session by";
    EXPECT_EQ(server.lost, 0) << "its disconnected() does not find the session";
    EXPECT_EQ(server.session_count(), 0u) << "the session is still registered after its end";
}

/// The program moves the session in sessions(): to the id it gives, or to another.
TEST_F(ProgramRegistry, ASessionTheProgramMovedLeavesItsServerAtItsEnd) {
    for (const bool says_so : {true, false}) {
        SCOPED_TRACE(says_so ? "its id() gives the new key" : "its id() gives the old key");
        server.told.clear();
        connection one{server};
        const auto held = server.session(one.session->id());
        server.sessions().erase(held->id());
        server.sessions().emplace(account(3), held);
        if (says_so)
            held->serves = account(3);
        one.peer.disconnect();
        ASSERT_TRUE(told());
        EXPECT_EQ(server.told.front(), account(3));
        EXPECT_EQ(server.lost, 0);
        EXPECT_EQ(server.session_count(), 0u);
    }
}

/// An id tells no session from another: the address does.
TEST_F(ProgramRegistry, SessionsThatExchangeTheirIdsAreEachItself) {
    connection one{server}, two{server};
    const auto first = one.session->key, second = two.session->key;
    std::swap(one.session->serves, two.session->serves);
    EXPECT_EQ(one.session->shared().get(), one.session);
    EXPECT_EQ(two.session->shared().get(), two.session);
    one.peer.disconnect();
    ASSERT_TRUE(told());
    EXPECT_EQ(server.told.front(), first);
    EXPECT_EQ(server.session(second).get(), two.session) << "the end of a session took another out";
    two.peer.disconnect();
    EXPECT_TRUE(pump_until([&] { return server.session_count() == 0u; }, 5s));
}

/// A session that has left the table ends later, and another is registered under its id since.
TEST_F(ProgramRegistry, TheEndOfASessionThatLeftTakesNoSuccessorOut) {
    connection one{server};
    const auto key  = one.session->id();
    const auto held = server.session(key);
    server.sessions().erase(key);
    one.peer.disconnect();
    connection two{server};
    const auto successor = server.session(two.session->id());
    server.sessions().erase(two.session->id());
    successor->serves = key;
    server.sessions().emplace(key, successor);
    EXPECT_EQ(held->shared(), nullptr) << "a session that has left was given its successor for itself";
    ASSERT_TRUE(told());
    EXPECT_NE(server.told.front(), key);
    EXPECT_EQ(server.session(key), successor) << "the end of a session that had left took its successor out";

    // Nobody is under its id: that id is what its server is told, as in 3.3.0.
    server.told.clear();
    server.sessions().erase(key);
    two.peer.disconnect();
    ASSERT_TRUE(told());
    EXPECT_EQ(server.told.front(), key);
}

TEST_F(ProgramRegistry, ServersKnowTheirSessionsApart) {
    AccountServer other;
    connection    one{server}, two{other};
    two.session->serves = one.session->id();
    two.peer.disconnect();
    ASSERT_TRUE(pump_until([&] { return !other.told.empty(); }, 5s));
    EXPECT_EQ(other.session_count(), 0u);
    EXPECT_EQ(server.session(one.session->id()).get(), one.session);
}

class TaggedServer;

/// A session whose id is made of the one qb gives it.
class TaggedSession : public qb::io::use<TaggedSession>::tcp::client<TaggedServer> {
public:
    using Protocol = qb::protocol::text::command<TaggedSession>;
    using client::client;
    const qb::uuid drawn = client::id();
    void
    on(Protocol::message &&) {}
    [[nodiscard]] qb::uuid
    given() const noexcept {
        return client::id();
    }
    [[nodiscard]] qb::uuid
    id() const noexcept {
        std::array<std::uint8_t, 16> octets{};
        const auto                   drawn = client::id().as_bytes();
        for (std::size_t i = 0; i != octets.size(); ++i)
            octets[i] = static_cast<std::uint8_t>(static_cast<std::uint8_t>(drawn[i]) ^ (i + 1));
        return qb::uuid(octets.begin(), octets.end());
    }
};
class TaggedServer : public qb::io::use<TaggedServer>::tcp::server<TaggedSession> {
public:
    void
    on(IOSession &) {}
};

TEST_F(ProgramRegistry, AnIdMadeOfTheOneQbGivesIsStillTheKey) {
    TaggedServer                server_of_tags;
    connection_of<TaggedServer> one{server_of_tags};
    ASSERT_NE(one.session, nullptr);
    EXPECT_EQ(server_of_tags.session(one.session->id()).get(), one.session);
    EXPECT_EQ(one.session->shared().get(), one.session);
    one.peer.disconnect();
    EXPECT_TRUE(pump_until([&] { return server_of_tags.session_count() == 0u; }, 5s));
}

/// qb's own id, under the class's, is the one drawn as the session was made: before its registration, after it, and once the
/// class gives another.
TEST_F(ProgramRegistry, TheIdQbDrewStaysTheSessionsOwn) {
    server.run = [](Account &session, std::string const &) {
        session.serves = account(1);
    };
    connection one{server};
    ASSERT_NE(one.session, nullptr);
    EXPECT_EQ(one.session->given(), one.session->drawn);
    EXPECT_NE(one.session->given(), one.session->key);
    one.say("rename");
    ASSERT_TRUE(pump_until([&] { return one.session->id() == account(1); }, 5s));
    EXPECT_EQ(one.session->given(), one.session->drawn);
    EXPECT_EQ(one.session->shared().get(), one.session) << "a session that gives another id is not found";

    TaggedServer                server_of_tags;
    connection_of<TaggedServer> tagged{server_of_tags};
    ASSERT_NE(tagged.session, nullptr);
    EXPECT_EQ(tagged.session->given(), tagged.session->drawn);
    EXPECT_NE(tagged.session->given(), tagged.session->id());
}

class LoneServer;

/// A session on the standalone client, which knows no server: it is registered, and leaves by its program alone.
class LoneSession : public qb::io::use<LoneSession>::tcp::client<> {
public:
    using Protocol = qb::protocol::text::command<LoneSession>;
    explicit LoneSession(LoneServer &) {}
    const qb::uuid account = qb::generate_random_uuid();
    void
    on(Protocol::message &&) {}
    [[nodiscard]] qb::uuid const &
    id() const noexcept {
        return account;
    }
};
class LoneServer : public qb::io::use<LoneServer>::tcp::server<LoneSession> {
public:
    void
    on(IOSession &) {}
};

TEST_F(ProgramRegistry, ASessionOnAStandaloneClientIsRegisteredUnderTheIdItNames) {
    LoneServer                lone;
    connection_of<LoneServer> one{lone};
    ASSERT_NE(one.session, nullptr);
    EXPECT_EQ(lone.session(one.session->account).get(), one.session);
}

/// A server that keeps its sessions elsewhere than in the registry's table, and answers `session(id)` from there.
class RoomServer : public qb::io::use<RoomServer>::tcp::server<AccountOf<RoomServer>> {
public:
    std::map<qb::uuid, std::shared_ptr<IOSession>> room;
    int                                            alive = -1;

    void
    on(IOSession &session) {
        room[session.id()] = server::session(session.id());
        sessions().clear();
    }
    [[nodiscard]] std::shared_ptr<IOSession>
    session(qb::uuid const &ident) const {
        const auto at = room.find(ident);
        return at != room.end() ? at->second : nullptr;
    }
    void
    run(IOSession &session, std::string const &) {
        room.erase(session.id());
        alive = IOSession::ended == 0;
    }
};

TEST_F(ProgramRegistry, AServersOwnSessionGivesTheOwnerADispatchHolds) {
    RoomServer rooms;
    RoomServer::IOSession::ended = 0;
    qb::io::tcp::listener listener;
    qb::io::tcp::socket   peer, accepted;
    ASSERT_EQ(listener.listen_v4(0, "127.0.0.1"), SocketStatus::Done);
    ASSERT_EQ(peer.connect_v4("127.0.0.1", listener.local_endpoint().port()), SocketStatus::Done);
    ASSERT_EQ(listener.accept(accepted), SocketStatus::Done);
    static_cast<void>(rooms.registerSession(std::move(accepted)));
    ASSERT_EQ(rooms.room.size(), 1u);
    ASSERT_EQ(peer.write("leave\n", 6), 6);
    ASSERT_TRUE(pump_until([&] { return RoomServer::IOSession::ended == 1; }, 5s));
    EXPECT_EQ(rooms.alive, 1) << "the session died under its handler";
}

} // namespace program_registry_test
