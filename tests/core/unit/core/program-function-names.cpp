/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/program-function-names.cpp
 * @brief Huly QB-1284: a function of the program's named `part` or `io_base`, called without a qualifier on one of its
 *        classes, is the program's.
 *
 * `qb::part` and `qb::io::async::io_base` (qb/utility/part.h) are objects that are called, not function templates. A
 * function template under either name is one argument-dependent lookup finds from every class built on one of qb's --
 * `qb` is a namespace of every actor's class, `qb::io::async` of every session's --, and each took any object: a
 * program with a function template of its own under that name, called without a qualifier on its actor or on its
 * session, was ambiguous between the two and no longer compiled. A lookup by argument finds functions, never an
 * object: the program's call names the program's function.
 *
 * The program below has both functions, with the meaning a program would give them, and calls each on an actor, on
 * a TCP session and on a QUIC session. What each call returns is the program's type -- or the unit does not compile.
 */

#include <cstdint>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include <qb/actor.h>
#include <qb/io/async.h>
#include <qb/io/async/quic/stream.h>

namespace program_function_names_test {

/// What the program's own `part` answers: an order's part, by number.
struct order_part {
    int number;
};
/// What the program's own `io_base` answers: the base its numbers are printed in.
struct number_base {
    int radix;
};

template <class T>
order_part
part(T &) {
    return {3};
}
template <class T>
number_base
io_base(T &) {
    return {16};
}

/// An actor of the program's.
struct Worker : qb::Actor {};

/// A TCP session of the program's and its registry.
class Room;
class Player : public qb::io::async::tcp::client<Player, qb::io::transport::tcp, Room> {
public:
    using client::client;
};
class Room : public qb::io::async::io_handler<Room, Player> {};

/// A QUIC session of the program's and the server its end is told to.
struct Lobby {
    void
    disconnected(std::uint64_t, std::uint64_t) noexcept {}
};
struct Stream : qb::io::async::quic::client<Stream, Lobby> {
    using client::client;
};

// The program's calls, as it writes them: no qualifier. An actor is built by its core: its two calls are held here.
static_assert(std::is_same_v<decltype(part(std::declval<Worker &>())), order_part>, "part(actor) is the program's");
static_assert(std::is_same_v<decltype(io_base(std::declval<Worker &>())), number_base>, "io_base(actor) is the program's");
static_assert(std::is_same_v<decltype(part(std::declval<Player &>())), order_part>, "part(TCP session) is the program's");
static_assert(std::is_same_v<decltype(io_base(std::declval<Player &>())), number_base>, "io_base(TCP session) is the program's");
static_assert(std::is_same_v<decltype(part(std::declval<Stream &>())), order_part>, "part(QUIC session) is the program's");
static_assert(std::is_same_v<decltype(io_base(std::declval<Stream &>())), number_base>, "io_base(QUIC session) is the program's");

/// The same calls on the program's two sessions, run: the part's number and the base's radix, added.
[[nodiscard]] inline int
asked_of(Player &player, Stream &stream) {
    return part(player).number + io_base(player).radix + part(stream).number + io_base(stream).radix;
}

// And qb's own, by their qualified names, go on answering for the same objects: the base of qb's each is built on.
static_assert(std::is_same_v<decltype(qb::io::async::io_base(std::declval<Player &>())), qb::io::async::io<Player> &>);
static_assert(
    std::is_same_v<decltype(qb::part<qb::io::async::quic::client>(std::declval<Stream &>())), qb::io::async::quic::client<Stream, Lobby> &>);
static_assert(std::is_same_v<decltype(qb::part<qb::io::async::tcp::client>(std::declval<Worker &>())), Worker &>);

} // namespace program_function_names_test

/**
 * @test A program's own `part` and `io_base`, called without a qualifier on its sessions, are the ones that run
 * @brief Huly QB-1284: with `qb::part` and `qb::io::async::io_base` as function templates each of these calls was
 *        ambiguous -- the program's function against qb's, found by the namespaces of the session's bases.
 */
TEST(ProgramFunctionNames, AProgramsOwnPartAndIoBaseAreTheOnesItsUnqualifiedCallsRun) {
    namespace n = program_function_names_test;
    qb::io::async::init();
    n::Room   room;
    n::Player player{room};
    n::Lobby  lobby;
    n::Stream stream{lobby, 9};
    EXPECT_EQ(n::asked_of(player, stream), 3 + 16 + 3 + 16);
    EXPECT_EQ(static_cast<void *>(&qb::io::async::io_base(player)), static_cast<void *>(&static_cast<qb::io::async::io<n::Player> &>(player)));
}
