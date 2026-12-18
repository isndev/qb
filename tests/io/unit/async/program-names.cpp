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
 * does for a class that declares nothing. What `qb::part` finds is pinned in unit/core/part.cpp; here are the sites.
 *
 *   - a QUIC session and its server (`buffered_io::dispose()`): `has_server`, `server()`, `connection_id()`, `id()`.
 */

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/quic/io_handler.h>
#include <qb/io/async/quic/stream.h>

namespace program_names_test {
namespace quic = qb::io::async::quic;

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

} // namespace program_names_test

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
