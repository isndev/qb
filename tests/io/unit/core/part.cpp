/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/part.cpp
 * @brief `qb::detail::part` (qb/utility/part.h, Huly QB-1284): the part of a class that is one of qb's bases, found among
 *        its bases and never by a name of the class.
 *
 * What it finds, for a class built on each base qb asks through it and for a class built on none, is pinned at
 * namespace scope: a wrong answer is a build failure of this unit. The cases run what the types cannot show -- the
 * object that comes back is the same object, and a name asked through it is the base's where the class has one of
 * its own. What it refuses is held by the build contracts beside this entry (build-contracts/part/).
 */

#include <cstddef>
#include <string>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/quic/endpoint.h>
#include <qb/io/async/quic/stream.h>
#include <qb/utility/part.h>

namespace part_test {
namespace async = qb::io::async;
namespace bases = qb::io::async::detail;
namespace parts = qb::detail;

struct server_stub;
struct declared_only;

// A class built on each of the bases qb asks through.
struct on_file_watcher : async::file_watcher<on_file_watcher> {};
struct on_directory_watcher : async::directory_watcher<on_directory_watcher> {};
struct on_input : async::input<on_input> {};
struct on_output : async::output<on_output> {};
struct on_io : async::io<on_io> {};
struct on_buffered_io : async::buffered_io<on_buffered_io> {};
struct on_tcp_client : async::tcp::client<on_tcp_client, qb::io::transport::tcp, server_stub> {};
struct on_quic_client : async::quic::client<on_quic_client, server_stub> {};
struct on_quic_client_alone : async::quic::client<on_quic_client_alone> {};
struct on_endpoint : async::quic::endpoint {};
/// A class derived from a session class: the base is its base's.
struct further : on_tcp_client {};
/// A class of the program's own making, with members named as qb's bases name theirs.
struct on_none {
    using base_io_t                  = std::string;
    static constexpr bool has_server = true;
    [[nodiscard]] int
    id() const noexcept {
        return 7;
    }
};
/// Two of the bases asked for; and two specializations of ONE of them.
struct on_two
    : async::input<on_two>
    , async::output<on_two> {};
/// A file it tails and an output it writes through: `file<>` is one of the components that supply a transport.
struct on_file_and_output
    : async::file<on_file_and_output>
    , async::output<on_file_and_output> {};
struct on_hidden_file_and_output
    : private async::file<on_hidden_file_and_output>
    , async::output<on_hidden_file_and_output> {};
struct on_buffered_io_and_input
    : async::buffered_io<on_buffered_io_and_input>
    , async::input<on_buffered_io_and_input>
    , qb::io::stream<qb::io::tcp::socket> {};
struct on_file : async::file<on_file> {};
struct on_udp_server : async::udp::server<on_udp_server> {};
struct first_half {};
struct second_half {};
struct on_twice
    : async::io<first_half>
    , async::io<second_half> {};

using tcp_client_of  = async::tcp::client<on_tcp_client, qb::io::transport::tcp, server_stub>;
using quic_client_of = async::quic::client<on_quic_client, server_stub>;

// -- a template as a base: the specialization the class is built on, its arguments deduced
static_assert(std::is_same_v<parts::part_t<on_tcp_client, async::tcp::client>, tcp_client_of>);
static_assert(std::is_same_v<parts::part_t<further, async::tcp::client>, tcp_client_of>);
static_assert(std::is_same_v<parts::part_t<on_quic_client, async::quic::client>, quic_client_of>);
static_assert(std::is_same_v<parts::part_t<on_quic_client_alone, async::quic::client>, async::quic::client<on_quic_client_alone, void>>);
static_assert(std::is_same_v<parts::part_t<const on_tcp_client, async::tcp::client>, const tcp_client_of>);
static_assert(std::is_same_v<parts::part_t<tcp_client_of, async::tcp::client>, tcp_client_of>, "the base itself is its own part");
// -- a class built on none: itself, whatever it names
static_assert(std::is_same_v<parts::part_t<on_none, async::tcp::client>, on_none>);
static_assert(std::is_same_v<parts::part_t<on_none, async::quic::client>, on_none>);
static_assert(std::is_same_v<parts::part_t<on_io, async::tcp::client>, on_io>, "an io class is no TCP client");
static_assert(parts::has_part<on_tcp_client, async::tcp::client> && !parts::has_part<on_none, async::tcp::client>);
// -- what the part declares is the base's: a session with a server says so, one without says so
static_assert(parts::part_t<on_quic_client, async::quic::client>::has_server);
static_assert(!parts::part_t<on_quic_client_alone, async::quic::client>::has_server);

// -- the io base: the one of the six the class is built on
static_assert(std::is_same_v<bases::io_base_t<on_file_watcher>, async::file_watcher<on_file_watcher>>);
static_assert(std::is_same_v<bases::io_base_t<on_directory_watcher>, async::directory_watcher<on_directory_watcher>>);
static_assert(std::is_same_v<bases::io_base_t<on_input>, async::input<on_input>>);
static_assert(std::is_same_v<bases::io_base_t<on_output>, async::output<on_output>>);
static_assert(std::is_same_v<bases::io_base_t<on_io>, async::io<on_io>>);
static_assert(std::is_same_v<bases::io_base_t<on_buffered_io>, async::buffered_io<on_buffered_io>>);
static_assert(std::is_same_v<bases::io_base_t<on_tcp_client>, async::io<on_tcp_client>>);
static_assert(std::is_same_v<bases::io_base_t<further>, async::io<on_tcp_client>>);
static_assert(std::is_same_v<bases::io_base_t<on_quic_client>, async::buffered_io<on_quic_client>>);
static_assert(std::is_same_v<bases::io_base_t<const on_io>, const async::io<on_io>>);
static_assert(std::is_same_v<bases::io_base_t<on_none>, on_none>, "its member type base_io_t is its own business");
// For a class that declares nothing of its own, the base found is the one the member type `base_io_t` named -- the
// answer qb read before it asked the bases: nothing moves for such a class.
static_assert(std::is_same_v<bases::io_base_t<on_file_watcher>, on_file_watcher::base_io_t>);
static_assert(std::is_same_v<bases::io_base_t<on_directory_watcher>, on_directory_watcher::base_io_t>);
static_assert(std::is_same_v<bases::io_base_t<on_input>, on_input::base_io_t>);
static_assert(std::is_same_v<bases::io_base_t<on_output>, on_output::base_io_t>);
static_assert(std::is_same_v<bases::io_base_t<on_io>, on_io::base_io_t>);
static_assert(std::is_same_v<bases::io_base_t<on_buffered_io>, on_buffered_io::base_io_t>);
static_assert(std::is_same_v<bases::io_base_t<on_tcp_client>, on_tcp_client::base_io_t>);
// A QUIC session's member type names the session's own base, which is built on the io base found: the nearer base
// of the two, for what only it declares.
static_assert(std::is_base_of_v<bases::io_base_t<on_quic_client>, on_quic_client::base_io_t>);

// -- an async io object: a class built on one of the six, whatever it names and however it is qualified
static_assert(bases::has_io_base<on_file_watcher> && bases::has_io_base<on_directory_watcher> && bases::has_io_base<on_input>);
static_assert(bases::has_io_base<on_output> && bases::has_io_base<on_io> && bases::has_io_base<on_buffered_io>);
static_assert(bases::has_io_base<on_tcp_client> && bases::has_io_base<on_quic_client> && bases::has_io_base<further>);
static_assert(bases::has_io_base<const on_io> && bases::has_io_base<async::io<on_io>>);
static_assert(!bases::has_io_base<on_none>, "a member type named base_io_t makes no io object");
static_assert(!bases::has_io_base<int> && !bases::has_io_base<std::string> && !bases::has_io_base<int *> && !bases::has_io_base<void()>);
static_assert(!bases::has_io_base<declared_only>, "an incomplete class has no base to read: for a constraint, none");
// Two of the six: an io object all the same -- `io_base_t` refuses it (build-contracts/part/two-bases.cpp).
static_assert(bases::has_io_base<on_two>);
// What the loop asks of a component it asks of that base on one io base, and of the class itself on two.
static_assert(!bases::on_two_io_bases<on_file> && std::is_same_v<bases::component_t<on_file>, async::file<on_file>>);
static_assert(!bases::on_two_io_bases<on_tcp_client> && std::is_same_v<bases::component_t<on_tcp_client>, tcp_client_of>);
static_assert(!bases::on_two_io_bases<on_udp_server> && std::is_same_v<bases::component_t<on_udp_server>, async::udp::server<on_udp_server>>);
static_assert(std::is_same_v<bases::component_t<const on_file>, const async::file<on_file>>);
static_assert(!bases::on_two_io_bases<on_input> && std::is_same_v<bases::component_t<on_input>, on_input>, "no component: its own contract");
static_assert(!bases::on_two_io_bases<on_none> && std::is_same_v<bases::component_t<on_none>, on_none>);
static_assert(std::is_same_v<bases::stream_part_t<on_file>, async::file<on_file>>
              && std::is_same_v<bases::stream_part_t<on_tcp_client>, tcp_client_of>);
static_assert(bases::on_two_io_bases<on_two> && std::is_same_v<bases::component_t<on_two>, on_two>);
static_assert(bases::on_two_io_bases<on_file_and_output> && std::is_same_v<bases::component_t<on_file_and_output>, on_file_and_output>);
static_assert(std::is_same_v<bases::stream_part_t<on_file_and_output>, on_file_and_output>);
static_assert(std::is_same_v<bases::write_part_t<on_buffered_io_and_input>, on_buffered_io_and_input>);
static_assert(std::is_same_v<bases::component_t<const on_file_and_output>, const on_file_and_output>);
static_assert(std::is_same_v<bases::component_t<on_hidden_file_and_output>, on_hidden_file_and_output>, "two, one of them hidden");
static_assert(std::is_same_v<decltype(bases::io_base(std::declval<on_two &>())), on_two &>);
static_assert(bases::timeout_of_io_object<on_two> && bases::timeout_of_two_io_bases<on_two>, "its timer ends it on both");
static_assert(bases::timeout_of_two_io_bases<on_file_and_output>, "a watcher does not end; its output<> does");
static_assert(bases::timeout_of_io_object<on_io> && !bases::timeout_of_two_io_bases<on_io>);
static_assert(!bases::timeout_of_io_object<on_file>);
// Two specializations of ONE template: the deduction fails as it does for a class with none, and the language gives
// nothing else to tell them apart. Held here as what it is: the class is asked itself, where each name the two bases
// declare is ambiguous -- an error at its use, the compiler's.
static_assert(!bases::has_io_base<on_twice>);
static_assert(std::is_same_v<bases::io_base_t<on_twice>, on_twice>);

// -- a class as a base: the base, a class not derived from it itself
static_assert(std::is_same_v<decltype(parts::class_part<async::quic::endpoint>(std::declval<on_endpoint &>())), async::quic::endpoint &>);
static_assert(
    std::is_same_v<decltype(parts::class_part<async::quic::endpoint>(std::declval<const on_endpoint &>())), const async::quic::endpoint &>);
static_assert(std::is_same_v<decltype(parts::class_part<async::quic::endpoint>(std::declval<on_none &>())), on_none &>);
static_assert(
    std::is_same_v<decltype(parts::class_part<async::quic::endpoint>(std::declval<async::quic::endpoint &>())), async::quic::endpoint &>);

// -- the calls: one name, a template or a class as its argument, an object or a const one
static_assert(std::is_same_v<decltype(parts::part<async::tcp::client>(std::declval<on_tcp_client &>())), tcp_client_of &>);
static_assert(std::is_same_v<decltype(parts::part<async::tcp::client>(std::declval<const on_tcp_client &>())), const tcp_client_of &>);
static_assert(std::is_same_v<decltype(bases::io_base(std::declval<on_tcp_client &>())), async::io<on_tcp_client> &>);
static_assert(std::is_same_v<decltype(bases::io_base(std::declval<on_none &>())), on_none &>);
static_assert(noexcept(bases::io_base(std::declval<on_io &>()))
              && noexcept(parts::class_part<async::quic::endpoint>(std::declval<on_none &>())));

/// An io class of the program's that has, under names of its base, members of its own.
class Hiding : public async::buffered_io<Hiding> {
public:
    /// The most it sends in one message: nothing of the cap its base reads with.
    [[nodiscard]] static constexpr std::size_t
    max_message_size() noexcept {
        return 3;
    }

private:
    using base_io_t = int; ///< hides its base's, for whoever looks the name up in this class
};

static_assert(std::is_same_v<bases::io_base_t<Hiding>, async::buffered_io<Hiding>>);
static_assert(bases::has_io_base<Hiding>);

// -- the io base a registry reaches a session through
/// The io class of a program that builds its sessions on none of qb's bases, and two such sessions: one names its io
/// base, as qb's own bases do; one names none.
struct own_io {};
struct names_its_io : own_io {
    using base_io_t = own_io;
};
struct names_none : own_io {};

// Built on one of qb's: that base, found among the bases -- whatever the class names, or hides, as `base_io_t`.
static_assert(std::is_same_v<bases::session_io_base_t<on_io>, async::io<on_io>>);
static_assert(std::is_same_v<bases::session_io_base_t<on_tcp_client>, async::io<on_tcp_client>>);
static_assert(std::is_same_v<bases::session_io_base_t<further>, async::io<on_tcp_client>>);
static_assert(std::is_same_v<bases::session_io_base_t<Hiding>, async::buffered_io<Hiding>>);
// Built on none: the one it names -- that member type is the contract of such a class, as it was --, itself when it
// names none.
static_assert(std::is_same_v<bases::session_io_base_t<names_its_io>, own_io>);
static_assert(std::is_same_v<bases::session_io_base_t<names_none>, names_none>);
static_assert(std::is_same_v<bases::session_io_base_t<on_none>, std::string>, "what it names, whatever that is");

} // namespace part_test

/**
 * @test The object that comes back is the same object: its base where its class has the base asked for, itself where
 *       it has none
 * @brief Huly QB-1284: `qb::detail::part` is a conversion to a base, nothing is built and nothing is copied.
 */
TEST(Part, TheObjectComesBackAsItsBaseOrAsItself) {
    namespace n = part_test;
    n::Hiding object;
    EXPECT_EQ(static_cast<void *>(&n::bases::io_base(object)),
              static_cast<void *>(static_cast<qb::io::async::buffered_io<n::Hiding> *>(&object)));
    EXPECT_EQ(&n::parts::part<qb::io::async::buffered_io>(object), &n::bases::io_base(object));
    n::on_none none;
    EXPECT_EQ(&n::bases::io_base(none), &none);
    EXPECT_EQ(&n::parts::part<qb::io::async::quic::client>(none), &none);
    EXPECT_EQ(&n::parts::class_part<qb::io::async::quic::endpoint>(none), &none);
    const n::on_none &same = none;
    EXPECT_EQ(&n::parts::part<qb::io::async::quic::client>(same), &none);
}

/**
 * @test A name asked through the part is the base's, where the class declares one of its own under it
 * @brief Huly QB-1284: the class's `max_message_size()` -- its own, three -- is what the name finds in the class; the
 *        cap its base runs with is what the base answers, read and set through the base.
 */
TEST(Part, ANameAskedThroughThePartIsTheBasesOwn) {
    namespace n = part_test;
    n::Hiding object;
    ASSERT_EQ(object.max_message_size(), 3u) << "the class's own member is not found by its name: the case proves nothing";
    EXPECT_EQ(n::bases::io_base(object).max_message_size(), std::size_t{QB_MAX_MESSAGE_SIZE});
    object.set_max_message_size(64);
    EXPECT_EQ(n::bases::io_base(object).max_message_size(), 64u);
    EXPECT_EQ(object.max_message_size(), 3u);
    // A class built on none answers itself: the name is its contract.
    n::on_none none;
    EXPECT_EQ(n::parts::part<qb::io::async::quic::client>(none).id(), 7);
}

namespace part_test::detail {
struct early;
using pipe_type = qb::allocator::pipe<char>;
using insertion = decltype(std::declval<early &>() << std::declval<pipe_type const &>());
struct early : async::buffered_io<early> {
    using base_io_t = int;
};
static_assert(std::is_same_v<insertion, early &>);
static_assert(std::is_same_v<bases::session_io_base_t<early>, async::buffered_io<early>>);

// Insertion may probe a forward declaration before the timer sees the completed class.
// The timer must find the real io base even if the program hides the type name too.
struct late_timer;
static_assert(!bases::has_io_base<late_timer>);
struct late_timer : async::buffered_io<late_timer> {
    int base_io_t = 0;
};
static_assert(bases::timeout_of_io_object<late_timer>);

struct cached;
static_assert(!parts::has_part<cached, async::buffered_io>);
static_assert(!bases::has_io_base<cached>);
struct cached : async::buffered_io<cached> {
    using base_io_t = int;
};
static_assert(std::is_same_v<parts::part_t<cached, async::buffered_io>, async::buffered_io<cached>>);
static_assert(std::is_same_v<bases::session_io_base_t<cached>, async::buffered_io<cached>>);
static_assert(std::is_same_v<decltype(bases::io_base(std::declval<cached &>())), async::buffered_io<cached> &>);
static_assert(std::is_same_v<decltype(parts::class_part<async::buffered_io<cached>>(std::declval<cached &>())), async::buffered_io<cached> &>);
} // namespace part_test::detail
