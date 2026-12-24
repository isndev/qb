/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * See the License for the specific terms.
 */

/**
 * @file unit/core/part-not-public.cpp
 * @brief `qb::detail::part` (qb/utility/part.h, Huly QB-1284) finds a base of qb's that is private or protected, as it finds
 *        a public one.
 *
 * A class keeps its io base private to keep the base's operations from its own callers, and befriends it: 3.3.0 asked
 * such a class by name, and served it. What is found, for each of the bases qb asks through and each of the ways a class
 * may have it, is pinned at namespace scope: a wrong answer is a build failure of this unit. The cases run the
 * conversion: the object that comes back is that base of it. The unit is always built with warnings as errors, at the
 * suite's level: a program that has such a base builds without one.
 */

#include <string>
#include <type_traits>

#include <gtest/gtest.h>

#include <qb/io/async.h>
#include <qb/io/async/quic/stream.h>
#include <qb/utility/part.h>

namespace part_not_public_test {
namespace async = qb::io::async;
namespace bases = qb::io::async::detail;
namespace parts = qb::detail;

struct server_stub;

// A class built on `Of`, in each of the ways it may have a base; one that is not public is its friend, as it calls it back:
// what each base tells the class, `on()` takes.
template <template <typename> class Of>
struct open : Of<open<Of>> {
    template <typename Event>
    void
    on(Event &&) {}
};
template <template <typename> class Of>
struct shut : private Of<shut<Of>> {
    friend Of<shut<Of>>;
    template <typename Event>
    void
    on(Event &&) {}
};
template <template <typename> class Of>
struct kept : protected Of<kept<Of>> {
    friend Of<kept<Of>>;
    template <typename Event>
    void
    on(Event &&) {}
};
template <template <typename> class Of>
struct last final : private Of<last<Of>> {
    friend Of<last<Of>>;
    template <typename Event>
    void
    on(Event &&) {}
};
/// The base is that of its base, private there.
template <template <typename> class Of>
struct further : shut<Of> {};

/// What is found of `T`, whatever `Asked` it is asked with.
template <typename T, template <typename...> class... Asked>
using found = parts::found_part<T, Asked...>;

template <template <typename> class Of, template <typename...> class... Asked>
inline constexpr bool found_as_a_public_one =
    std::is_same_v<found<open<Of>, Asked...>, Of<open<Of>>> && std::is_same_v<found<shut<Of>, Asked...>, Of<shut<Of>>>
    && std::is_same_v<found<kept<Of>, Asked...>, Of<kept<Of>>> && std::is_same_v<found<last<Of>, Asked...>, Of<last<Of>>>
    && std::is_same_v<found<further<Of>, Asked...>, Of<shut<Of>>> && std::is_same_v<parts::part_t<const shut<Of>, Asked...>, const Of<shut<Of>>>
    && parts::has_part<shut<Of>, Asked...>;

template <template <typename> class Of>
inline constexpr bool found_as_its_io_base =
    found_as_a_public_one<Of, async::file_watcher, async::directory_watcher, async::input, async::output, async::io, async::buffered_io>
    && std::is_same_v<bases::io_base_t<shut<Of>>, Of<shut<Of>>> && std::is_same_v<bases::session_io_base_t<shut<Of>>, Of<shut<Of>>>
    && bases::has_io_base<shut<Of>> && !bases::on_two_io_bases<shut<Of>>;

template <template <typename> class Of>
inline constexpr bool found_as_its_component =
    found_as_a_public_one<Of, async::tcp::client, async::tcp::acceptor, async::udp::client, async::udp::server, async::file>
    && std::is_same_v<bases::component_t<shut<Of>>, Of<shut<Of>>> && bases::has_io_base<shut<Of>> && !bases::on_two_io_bases<shut<Of>>;

template <typename T>
using tcp_session = async::tcp::client<T, qb::io::transport::tcp, server_stub>;
template <typename T>
using tcp_client = async::tcp::client<T, qb::io::transport::tcp>;
template <typename T>
using tcp_acceptor = async::tcp::acceptor<T, qb::io::transport::accept>;
template <typename T>
using quic_session = async::quic::client<T, server_stub>;
template <typename T>
using quic_client = async::quic::client<T>;
template <typename>
using socket_reader = qb::io::istream<qb::io::tcp::socket>;
template <typename>
using socket_stream = qb::io::stream<qb::io::tcp::socket>;

static_assert(found_as_its_io_base<async::file_watcher> && found_as_its_io_base<async::directory_watcher>);
static_assert(found_as_its_io_base<async::input> && found_as_its_io_base<async::output>);
static_assert(found_as_its_io_base<async::io> && found_as_its_io_base<async::buffered_io>);
static_assert(found_as_its_component<tcp_session> && found_as_its_component<tcp_client> && found_as_its_component<tcp_acceptor>);
static_assert(found_as_its_component<async::udp::client> && found_as_its_component<async::udp::server> && found_as_its_component<async::file>);
static_assert(found_as_a_public_one<quic_session, async::quic::client> && found_as_a_public_one<quic_client, async::quic::client>);
static_assert(found_as_a_public_one<async::quic::detail::session_base, async::quic::detail::session_base>);
static_assert(found_as_a_public_one<socket_reader, qb::io::istream> && found_as_a_public_one<socket_stream, qb::io::stream>);
// Among several asked for of which one is built on another, the nearest, as an overload is chosen among public ones.
static_assert(found_as_a_public_one<quic_session, async::quic::client, async::quic::detail::session_base, async::buffered_io>);
static_assert(found_as_a_public_one<quic_session, async::buffered_io, async::quic::detail::session_base, async::quic::client>);
static_assert(found_as_a_public_one<socket_stream, qb::io::istream, qb::io::stream>);
static_assert(std::is_same_v<bases::stream_part_t<shut<tcp_session>>, tcp_session<shut<tcp_session>>>);
static_assert(std::is_same_v<bases::write_part_t<shut<quic_session>>, quic_session<shut<quic_session>>>);
static_assert(std::is_same_v<bases::io_base_t<shut<tcp_session>>, async::io<shut<tcp_session>>>);
static_assert(std::is_same_v<bases::io_base_t<shut<quic_session>>, async::buffered_io<shut<quic_session>>>);

// Two of the bases asked for, one of them public or none: two io bases, and what the loop asks it asks of the class.
struct on_two
    : private async::input<on_two>
    , protected async::output<on_two> {};
struct on_a_public_one_and_another
    : async::file<on_a_public_one_and_another>
    , private async::output<on_a_public_one_and_another> {};
static_assert(bases::on_two_io_bases<on_two> && std::is_same_v<bases::component_t<on_two>, on_two>);
static_assert(bases::on_two_io_bases<on_a_public_one_and_another>);
static_assert(bases::timeout_of_two_io_bases<on_two> && bases::timeout_of_two_io_bases<on_a_public_one_and_another>);
static_assert(std::is_same_v<found<on_a_public_one_and_another, async::output>, async::output<on_a_public_one_and_another>>);
// Two specializations of ONE template: none is found, as of two that are public (build-contracts/part/two-of-one-kind.cpp).
struct first_half {};
struct second_half {};
struct on_twice
    : private async::io<first_half>
    , private async::io<second_half> {};
struct on_twice_one_of_them_public
    : async::io<first_half>
    , private async::io<second_half> {};
static_assert(!bases::has_io_base<on_twice> && std::is_same_v<bases::io_base_t<on_twice>, on_twice>);
static_assert(!bases::has_io_base<on_twice_one_of_them_public>
              && std::is_same_v<bases::io_base_t<on_twice_one_of_them_public>, on_twice_one_of_them_public>);

// The arguments of the class's own template are not looked into: one that cannot be instantiated is never asked to be.
template <typename T>
struct never {
    static_assert(sizeof(T) == 0, "an argument of the class's template was instantiated");
};
template <typename T>
struct of_an_argument : private async::output<of_an_argument<T>> {};
template <typename T>
struct of_an_argument_and_last final : private async::output<of_an_argument_and_last<T>> {};
static_assert(std::is_same_v<bases::io_base_t<of_an_argument<never<int>>>, async::output<of_an_argument<never<int>>>>);
static_assert(std::is_same_v<bases::io_base_t<of_an_argument_and_last<int>>, async::output<of_an_argument_and_last<int>>>);
template <typename T, int N>
struct session_of_a_value : private tcp_client<session_of_a_value<T, N>> {};
static_assert(std::is_same_v<bases::component_t<session_of_a_value<never<int>, 1>>, tcp_client<session_of_a_value<never<int>, 1>>>);

// Classes nothing is well built on: a virtual base of their own that is not public, a destructor that is virtual, final or
// private. A class is below each, never made, but for a final one, and one whose destructor is virtual, which may be final.
struct own {
    int kept = 1;
};
struct own_destroyed_by_its_base {
    int kept                             = 1;
    virtual ~own_destroyed_by_its_base() = default;
};
struct on_a_virtual_base
    : private async::output<on_a_virtual_base>
    , private virtual own {};
struct destroyed_by_its_base
    : private async::output<destroyed_by_its_base>
    , private virtual own_destroyed_by_its_base {};
template <typename T>
struct of_types_on_a_virtual_base
    : private async::output<of_types_on_a_virtual_base<T>>
    , private virtual own {};
template <typename T>
struct of_types_destroyed_by_its_base
    : private async::output<of_types_destroyed_by_its_base<T>>
    , protected virtual own_destroyed_by_its_base {};
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wfinal-dtor-non-final-class" // it advises to mark the class: these are not, on purpose
#endif
struct destroyed_last
    : private async::output<destroyed_last>
    , own_destroyed_by_its_base {
    ~destroyed_last() final = default;
};
template <typename T>
struct of_types_destroyed_last
    : private async::output<of_types_destroyed_last<T>>
    , own_destroyed_by_its_base {
    ~of_types_destroyed_last() final = default;
};
struct session_destroyed_last
    : private tcp_client<session_destroyed_last>
    , own_destroyed_by_its_base {
    ~session_destroyed_last() final = default;
};
template <typename T>
struct session_of_types_destroyed_last
    : private tcp_client<session_of_types_destroyed_last<T>>
    , own_destroyed_by_its_base {
    ~session_of_types_destroyed_last() final = default;
};
#ifdef __clang__
#pragma clang diagnostic pop
#endif
class destroys_itself : private async::output<destroys_itself> {
    ~destroys_itself() = default;
};
template <typename T>
class of_types_destroys_itself : private async::output<of_types_destroys_itself<T>> {
    ~of_types_destroys_itself() = default;
};
/// Of a value too: it is found, given a class built on another base of qb's.
template <typename T, int N>
struct of_a_value : private async::output<of_a_value<T, N>> {};
struct enclosing {
    struct member : private async::output<member> {};
};
template <typename T>
inline constexpr bool found_on_its_output = std::is_same_v<bases::io_base_t<T>, async::output<T>>;
static_assert(found_on_its_output<on_a_virtual_base> && found_on_its_output<destroyed_by_its_base>);
static_assert(found_on_its_output<of_types_on_a_virtual_base<int>> && found_on_its_output<of_types_destroyed_by_its_base<int>>);
template <typename T>
inline constexpr bool found_on_its_client =
    std::is_same_v<bases::component_t<T>, tcp_client<T>> && std::is_same_v<bases::io_base_t<T>, async::io<T>>;
static_assert(found_on_its_output<destroyed_last> && found_on_its_output<of_types_destroyed_last<int>>);
static_assert(found_on_its_client<session_destroyed_last> && found_on_its_client<session_of_types_destroyed_last<int>>);
static_assert(found_on_its_output<destroys_itself> && found_on_its_output<of_types_destroys_itself<int>>);
static_assert(found_on_its_output<of_a_value<own, 1>> && found_on_its_output<enclosing::member>);
// One that nothing can be below, or may not, is asked what it is built on by its own name before it is looked into: a
// template's arguments are not, where it is a component of qb's that its own name is enough to name.
template <template <typename> class Of, typename T>
struct last_of_types final : private Of<last_of_types<Of, T>> {};
template <template <typename> class Of, typename T>
struct of_types_and_a_virtual_destructor
    : private Of<of_types_and_a_virtual_destructor<Of, T>>
    , own_destroyed_by_its_base {};
template <typename T, template <typename> class Of, template <typename> class Io>
inline constexpr bool found_by_its_own_name = std::is_same_v<bases::component_t<T>, Of<T>> && std::is_same_v<bases::io_base_t<T>, Io<T>>
                                              && std::is_same_v<bases::session_io_base_t<T>, Io<T>> && !bases::on_two_io_bases<T>;
template <template <typename> class Of, template <typename> class Io>
inline constexpr bool found_whatever_it_was_given = found_by_its_own_name<last_of_types<Of, never<int>>, Of, Io>
                                                    && found_by_its_own_name<of_types_and_a_virtual_destructor<Of, never<int>>, Of, Io>;
static_assert(found_whatever_it_was_given<async::udp::client, async::io> && found_whatever_it_was_given<async::udp::server, async::io>);
static_assert(found_whatever_it_was_given<async::file, async::file_watcher>);
static_assert(found_whatever_it_was_given<tcp_client, async::io>);
#ifdef QB_HAS_SSL
template <typename T>
using tls_client = async::tcp::client<T, qb::io::transport::stcp>;
static_assert(found_whatever_it_was_given<tls_client, async::io>);
#endif
template <typename T>
inline constexpr bool found_on_its_stream =
    std::is_same_v<bases::stream_part_t<T>, quic_client<T>> && std::is_same_v<bases::write_part_t<T>, quic_client<T>>
    && std::is_same_v<bases::io_base_t<T>, async::buffered_io<T>> && !bases::on_two_io_bases<T>;
static_assert(found_on_its_stream<last_of_types<quic_client, never<int>>>);
static_assert(found_on_its_stream<of_types_and_a_virtual_destructor<quic_client, never<int>>>);
using last_datagrams = last_of_types<async::udp::client, never<int>>;
using last_file      = last_of_types<async::file, never<int>>;
static_assert(std::is_same_v<bases::stream_part_t<last_datagrams>, bases::stream_part_t<open<async::udp::client>>>);
static_assert(std::is_same_v<bases::stream_part_t<last_file>, async::file<last_file>>);
// Built on another of qb's beside, by its own name too: two io bases, as any class's.
template <typename T>
struct last_on_two final
    : private async::udp::client<last_on_two<T>>
    , private async::output<last_on_two<T>> {};
template <typename T, template <typename...> class... Asked>
concept has_an_answer = requires { typename found<T, Asked...>; };
static_assert(bases::on_two_io_bases<last_on_two<int>> && std::is_same_v<bases::component_t<last_on_two<int>>, last_on_two<int>>);
static_assert(!has_an_answer<last_on_two<int>, async::output, async::io>
              && has_an_answer<last_of_types<async::udp::client, int>, async::output, async::io>);
// So on two components: neither is taken for the other, whether their io bases are two or one.
template <typename T, template <typename> class Other>
struct last_on_two_components final
    : private tcp_client<last_on_two_components<T, Other>>
    , private Other<last_on_two_components<T, Other>> {};
template <template <typename> class Other, template <typename...> class Asked>
inline constexpr bool neither_is_taken = !has_an_answer<last_on_two_components<int, Other>, async::tcp::client, Asked>
                                         && has_an_answer<last_of_types<Other, int>, async::tcp::client, Asked>;
static_assert(neither_is_taken<async::file, async::file> && neither_is_taken<async::udp::client, async::udp::client>);
static_assert(neither_is_taken<async::udp::server, async::udp::server>);
// Built on none of the components: asked by their names, none of which was made. A specialization written after says so.
struct on_an_input_alone final : private async::input<on_an_input_alone> {};
static_assert(std::is_same_v<bases::io_base_t<on_an_input_alone>, async::input<on_an_input_alone>>);
static_assert(std::is_same_v<bases::component_t<on_an_input_alone>, on_an_input_alone>);
// The bases of a class it is given, which are looked into with it, are none of its own.
struct on_a_public_output : async::output<on_a_public_output> {};
template <typename T, int N>
struct reads : private async::input<reads<T, N>> {};
static_assert(found_on_its_output<of_a_value<on_a_public_output, 1>> && found_on_its_output<of_an_argument_and_last<on_a_public_output>>);
static_assert(std::is_same_v<bases::io_base_t<reads<on_a_public_output, 1>>, async::input<reads<on_a_public_output, 1>>>);

struct before {
    std::string name = "the first of its bases";
};

/// Its io base is not its first, so that the conversion moves the pointer.
class Private
    : public before
    , private async::buffered_io<Private> {
public:
    [[nodiscard]] void const *
    its_base() const noexcept {
        return static_cast<async::buffered_io<Private> const *>(this);
    }
    using async::buffered_io<Private>::set_max_message_size;
};
class Protected
    : public before
    , protected async::buffered_io<Protected> {
public:
    [[nodiscard]] void const *
    its_base() const noexcept {
        return static_cast<async::buffered_io<Protected> const *>(this);
    }
    using async::buffered_io<Protected>::set_max_message_size;
};

template <typename T>
class PartNotPublic : public ::testing::Test {};
using Classes = ::testing::Types<Private, Protected>;
TYPED_TEST_SUITE(PartNotPublic, Classes);

} // namespace part_not_public_test

template <>
class qb::io::async::tcp::client<part_not_public_test::on_an_input_alone, qb::io::transport::tcp, void>;
template <>
class qb::io::async::tcp::client<part_not_public_test::on_an_input_alone, qb::io::transport::stcp, void>;
template <>
class qb::io::async::udp::client<part_not_public_test::on_an_input_alone>;
template <>
class qb::io::async::udp::server<part_not_public_test::on_an_input_alone>;
template <>
class qb::io::async::file<part_not_public_test::on_an_input_alone>;
template <>
class qb::io::async::quic::client<part_not_public_test::on_an_input_alone, void>;

using namespace part_not_public_test;

TYPED_TEST(PartNotPublic, TheObjectComesBackAsThatBaseOfIt) {
    TypeParam        object;
    TypeParam const &same = object;
    ASSERT_NE(object.its_base(), static_cast<void const *>(&object)) << "the base is where the object is: the case proves nothing";
    EXPECT_EQ(static_cast<void const *>(&bases::io_base(object)), object.its_base());
    EXPECT_EQ(static_cast<void const *>(&bases::io_base(same)), object.its_base());
    EXPECT_EQ(static_cast<void const *>(&parts::part<async::buffered_io>(object)), object.its_base());
    static_assert(std::is_same_v<decltype(bases::io_base(same)), async::buffered_io<TypeParam> const &>);
    object.set_max_message_size(64);
    EXPECT_EQ(bases::io_base(same).max_message_size(), 64u);
}

// And back: the class from its base, as a base of qb's reaches the class built on it.
TYPED_TEST(PartNotPublic, TheClassComesBackFromThatBase) {
    TypeParam        object;
    TypeParam const &same = object;
    EXPECT_EQ(&parts::reach<TypeParam>(bases::io_base(object)), &object);
    EXPECT_EQ(&parts::reach<TypeParam const>(bases::io_base(same)), &same);
}
