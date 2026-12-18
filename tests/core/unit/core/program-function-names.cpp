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
 * Function templates in `qb` or `qb::io::async` would participate in argument-dependent lookup for actors
 * and sessions. The helpers in the two detail namespaces are function objects, which that lookup ignores.
 *
 * The program below has both functions, with the meaning a program would give them, and calls each on an actor, on
 * a TCP session and on a QUIC session. What each call returns is the program's type -- or the unit does not compile.
 */

#include <cstdint>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include <qb/actor.h>
#include <qb/core/detail/ordered_table.h>
#include <qb/core/patterns/idempotency.h>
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

// Keep the helpers callable objects even when ordinary lookup cannot see them.
static_assert(std::is_object_v<decltype(qb::detail::part<qb::io::async::tcp::client>)>);
static_assert(std::is_object_v<decltype(qb::detail::class_part<Worker>)>);
static_assert(std::is_object_v<decltype(qb::io::async::detail::io_base)>);

// And qb's own, by their qualified names, go on answering for the same objects: the base of qb's each is built on.
static_assert(std::is_same_v<decltype(qb::io::async::detail::io_base(std::declval<Player &>())), qb::io::async::io<Player> &>);
static_assert(std::is_same_v<decltype(qb::detail::part<qb::io::async::quic::client>(std::declval<Stream &>())),
                             qb::io::async::quic::client<Stream, Lobby> &>);
static_assert(std::is_same_v<decltype(qb::detail::part<qb::io::async::tcp::client>(std::declval<Worker &>())), Worker &>);

} // namespace program_function_names_test

/**
 * @test A program's own `part` and `io_base`, called without a qualifier on its sessions, are the ones that run
 * @brief Huly QB-1284. These calls were ambiguous when qb declared function templates in the namespaces
 *        associated with the sessions' bases.
 */
TEST(ProgramFunctionNames, AProgramsOwnPartAndIoBaseAreTheOnesItsUnqualifiedCallsRun) {
    namespace n = program_function_names_test;
    qb::io::async::init();
    n::Room   room;
    n::Player player{room};
    n::Lobby  lobby;
    n::Stream stream{lobby, 9};
    EXPECT_EQ(n::asked_of(player, stream), 3 + 16 + 3 + 16);
    EXPECT_EQ(static_cast<void *>(&qb::io::async::detail::io_base(player)),
              static_cast<void *>(&static_cast<qb::io::async::io<n::Player> &>(player)));
}

namespace program_function_names_test::detail {
struct callback
    : qb::Actor
    , qb::ICallback {
    callback *operator&() = delete;
    void
    on(qb::LoopEvent const &) override {}
    void
    subscribe() {
        registerCallback(*this);
    }
};

TEST(ProgramFunctionNames, AValueCanDeleteItsAddressOperator) {
    struct response {
        int       count;
        response *operator&() = delete;
    };
    qb::dedup_map<int, response> cache;
    cache.put(1, {2});
    EXPECT_EQ(cache.find(1)->count, 2);
    qb::detail::ordered_table<int, response> table;
    EXPECT_TRUE(table.insert(1, {3}));
    EXPECT_EQ(table.find(1)->count, 3);
    qb::router::internal::key_table<qb::ActorId, response> entries;
    const auto                                             ordinary = qb::ActorId::ordinary(7, 2, 9);
    const auto                                             service  = qb::ActorId::service_instance(7, 2, 9);
    entries.insert_or_assign(ordinary, {4});
    entries.insert_or_assign(service, {5});
    EXPECT_EQ(entries.find(ordinary)->count, 4);
    EXPECT_EQ(entries.find(service)->count, 5);
}
} // namespace program_function_names_test::detail
