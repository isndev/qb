/**
 * @file qb/utility/part.h
 * @brief The part of a program's class that is one of qb's bases.
 *
 * A base of qb reaches the class built on it -- a session, a server, an io class -- to ask what another of qb's
 * bases declares there: whether a session has a server, its stream id, its output. Asked BY NAME of the class
 * itself, the answer is whatever that name finds first, and the class is the program's: a member it declares for a
 * purpose of its own -- an `id()`, a `server()`, a constant named `has_server` -- answered in qb's place, or hid
 * qb's and left the question without an answer, silently either way (Huly QB-1284). `qb::detail::part` asks the base
 * instead. It is found among the BASES of the class, which no member can hide, and the object comes back as that
 * base: a name looked up through it is the base's own.
 *
 * A class that has no such base is one of the program's own making -- a session written on `buffered_io` directly,
 * an io type of its own handed to a protocol: it comes back as itself, the names qb asks being its contract.
 *
 * What the language can tell, it tells: a class that has TWO of the bases asked for (`input<>` and `output<>` where
 * its io base is asked) is refused with a message -- which of the two answers is not qb's to guess. What the async loop
 * and the framers ask of a class on two io bases, they ask of the class itself (`async::detail::asked_part`). Two
 * specializations of ONE template is the case it cannot tell from none -- the deduction fails for both: the class is
 * then asked itself, where a name the two declare is ambiguous, an error of the compiler's at its use -- unless the
 * class declares that name itself, which then answers.
 *
 * A base that is private or protected answers as a public one does. A class keeps one so to keep its operations from its
 * own callers, and befriends it, since that base calls the class back; it is qb, and not a caller, that asks here. No
 * conversion of the language's finds such a base: each of qb's says itself that it is one, by a friend
 * (`qb_part_found()`), and the object is reached as that base by the one cast that needs no access (`reach()`).
 *
 * The helpers live in `qb::detail` and `qb::io::async::detail` so a using-directive for either enclosing
 * namespace leaves the program's names alone. `part`, `class_part` and `io_base` are function objects.
 * Argument-dependent lookup only finds functions, so it cannot add these objects to a program's calls.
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
 * @ingroup Utility
 */

#ifndef QB_UTILITY_PART_H
#define QB_UTILITY_PART_H
#include <qb/utility/branch_hints.h>
#include <type_traits>

// The bases asked for, declared for the headers that ask and stand below the ones that define them.
namespace qb::io::async {
template <typename _Derived>
class file_watcher;
template <typename _Derived>
class directory_watcher;
template <typename _Derived>
class input;
template <typename _Derived>
class output;
template <typename _Derived>
class io;
template <typename _Derived>
class buffered_io;
template <typename _Derived>
class file;
namespace udp {
template <typename _Derived>
class client;
template <typename _Derived>
class server;
} // namespace udp
namespace tcp {
template <typename _Derived, typename _Prot>
class acceptor;
template <typename _Derived, typename _Transport, typename _Server>
class client;
} // namespace tcp
namespace quic {
namespace detail {
template <typename Derived>
class session_base;
} // namespace detail
class endpoint;
template <typename Derived, typename Server>
class client;
} // namespace quic
} // namespace qb::io::async
namespace qb::io::transport {
class tcp;
class stcp;
} // namespace qb::io::transport
namespace qb::io::tcp {
class socket;
namespace ssl {
class socket;
}
} // namespace qb::io::tcp

namespace qb::detail {

/// One template as a base: its specialization, deduced from a pointer to the class. Declared, never defined.
template <template <typename...> class Base>
struct part_of {
    template <typename... Args>
    Base<Args...> *operator()(const volatile Base<Args...> *) const;
};

/// One of several: the one that applies is chosen as an overload is. None: the ellipsis, `void`. Two, or one that is not
/// public: no call.
template <template <typename...> class... Bases>
struct part_among : part_of<Bases>... {
    using part_of<Bases>::operator()...;
    void *operator()(...) const;
};

template <typename T, template <typename...> class... Bases>
using deduced_part = std::remove_pointer_t<decltype(part_among<Bases...>()(static_cast<std::remove_reference_t<T> *>(nullptr)))>;

/// Whether a class is complete where it is asked: the condition of the refusals below, named so that every compiler
/// reports qb's message. Written in place in the constrained specialization, the requires-expression was evaluated
/// by MSVC 19.51 as `sizeof` of the incomplete class itself, which stopped there (C2027) before the message.
/// Only a selection that rejects an incomplete class may evaluate this constraint. A successful overload
/// probe on a forward declaration must never cache false here. The same constraint must have the same
/// answer everywhere.
template <typename T>
concept complete_class = requires { sizeof(T); };

/// One of qb's bases, as the parameter of the hidden friend by which each says that it is one: `qb_part_found()`.
template <typename Base>
struct part_tag {};

/// What finds the specialization of `Base` a class is built on where the class does not let qb convert to it: only the
/// base's own friend takes its tag, and argument-dependent lookup reaches the friends of a base that is not public. The
/// constraint keeps out the bases of the other classes that lookup reaches. A member of a template, and none itself: a
/// template's arguments would be classes that lookup reaches.
template <typename T, template <typename...> class Base>
struct hidden_part {
    struct tag {
        template <typename... Args>
        requires std::is_base_of_v<Base<Args...>, T>
        operator part_tag<Base<Args...>>() const;
    };
};

/// The class whose bases are looked into: one below the class asked, so that the types a template's was given are not
/// looked into -- one of them may be an error to instantiate. The class asked where nothing can be below it: it is final,
/// or its destructor is virtual, and may be final. The destructor is declared: the implicit one is deleted below a virtual
/// base that is not public.
template <typename T>
struct hidden_place : std::type_identity<T> {};
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4594) // no object of it is made
#endif
template <typename T>
requires(!std::is_final_v<T> && !std::has_virtual_destructor_v<T>)
struct hidden_place<T> {
    struct type : T {
        ~type();
    };
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

template <typename T, template <typename...> class Base>
struct found_hidden : std::type_identity<void> {};
template <typename T, template <typename...> class Base>
requires requires {
    typename decltype(qb_part_found(typename hidden_part<T, Base>::tag{}, static_cast<typename hidden_place<T>::type *>(nullptr)))::type;
}
struct found_hidden<T, Base>
    : decltype(qb_part_found(typename hidden_part<T, Base>::tag{}, static_cast<typename hidden_place<T>::type *>(nullptr))){};

template <typename...>
struct part_list {};
/// The one of several that is built on every other, as an overload is chosen; none when no one is.
template <typename All, typename... Found>
struct most_derived {};
template <typename... All, typename Found, typename... Rest>
struct most_derived<part_list<All...>, Found, Rest...>
    : std::conditional_t<(!std::is_void_v<Found> && ((std::is_void_v<All> || std::is_base_of_v<All, Found>) && ...)), std::type_identity<Found>,
                         most_derived<part_list<All...>, Rest...>> {};

/// The deduction asked ONCE, its answer or its refusal: clang 19 says that a protected base satisfies a constraint, and
/// refuses the same conversion where it is written again.
struct refused_part {};
template <typename T, template <typename...> class... Bases>
std::type_identity<deduced_part<T, Bases...>> ask_deduction(int);
template <typename T, template <typename...> class... Bases>
refused_part ask_deduction(...);

/// The one of qb's components that `T` is built on by its own name, and on no other base of qb's so named: a datagram
/// component, a file, or a client of its own on one of qb's transports; that of a server cannot be named here.
/// `std::is_base_of_v` says it of a base that is not public, and looks into nothing `T`'s template was given: for a class
/// that is looked into itself (`hidden_place`). A component that `T` is not built on is named, never instantiated.
template <typename T, typename Component, typename... Others>
inline constexpr bool on_no_other = ((!std::is_base_of_v<Others, T> || std::is_base_of_v<Others, Component>) && ...);
template <typename...>
struct component_list {};
template <typename T>
using own_components =
    component_list<io::async::tcp::client<T, io::transport::tcp, void>, io::async::tcp::client<T, io::transport::stcp, void>,
                   io::async::udp::client<T>, io::async::udp::server<T>, io::async::file<T>, io::async::quic::client<T, void>>;
template <typename T, typename Component, typename All>
inline constexpr bool alone_in = false;
template <typename T, typename Component, typename... All>
inline constexpr bool alone_in<T, Component, component_list<All...>> =
    on_no_other<T, Component, All..., io::async::input<T>, io::async::output<T>, io::async::io<T>, io::async::buffered_io<T>,
                io::async::file_watcher<T>, io::async::directory_watcher<T>>;
template <typename T, typename Component>
concept its_component =
    std::is_same_v<typename hidden_place<T>::type, T> && std::is_base_of_v<Component, T> && alone_in<T, Component, own_components<T>>;
template <typename T, typename Components>
struct own_component {};
template <typename T, typename Component, typename... Rest>
struct own_component<T, component_list<Component, Rest...>> : own_component<T, component_list<Rest...>> {};
template <typename T, typename Component, typename... Rest>
requires its_component<T, Component>
struct own_component<T, component_list<Component, Rest...>> : std::type_identity<Component> {};
template <typename T>
using own_component_t = typename own_component<T, own_components<T>>::type;

/// The deduction's answer; where it is refused, what is found of the component the class is built on by its own name; of
/// another class the hidden friends' answer, and no `type` when they do not give one.
template <typename Answer, typename T, template <typename...> class... Bases>
struct answered_part : Answer {};
template <typename T, template <typename...> class... Bases>
struct find_part;
template <typename T, template <typename...> class... Bases>
struct answered_part<refused_part, T, Bases...>
    : most_derived<part_list<typename found_hidden<T, Bases>::type...>, typename found_hidden<T, Bases>::type...> {};
template <typename T, template <typename...> class... Bases>
requires requires { requires !std::is_void_v<typename find_part<own_component_t<T>, Bases...>::type>; }
struct answered_part<refused_part, T, Bases...> : find_part<own_component_t<T>, Bases...> {};
template <typename T, template <typename...> class... Bases>
struct find_part {
    static_assert(complete_class<T>, "qb::detail::part: a class is asked for its bases where it is complete");
    using type = T;
};
template <typename T, template <typename...> class... Bases>
requires complete_class<T>
struct find_part<T, Bases...> : answered_part<decltype(ask_deduction<T, Bases...>(0)), T, Bases...> {};

template <typename T, template <typename...> class... Bases>
using found_part = typename find_part<std::remove_cvref_t<T>, Bases...>::type;

/// Whether one of two classes is built on the other, and the conversion between them keeps `const`.
template <typename To, typename From>
concept on_one_line =
    (std::is_same_v<std::remove_cv_t<To>, std::remove_cv_t<From>> || std::is_base_of_v<To, From> || std::is_base_of_v<From, To>)
    && (std::is_const_v<To> || !std::is_const_v<From>);

/// An object as a base of its class, or as the class built on that base, whether the class lets qb convert or not: the
/// conversion an explicit cast makes and `static_cast` refuses ([expr.cast]/4). An ambiguous base is an error. Between
/// two other classes it is `static_cast`, and no call where that is none.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4243) // the base is qb's own, reached through the class the program gave it
#endif
template <typename To, typename From>
requires on_one_line<To, From>
[[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr To &
reach(From &object) noexcept {
    using reference = To &;
    return reference(object);
}
#ifdef _MSC_VER
#pragma warning(pop)
#endif
template <typename To, typename From>
requires(!on_one_line<To, From>) && requires(From &object) { static_cast<To &>(object); }
[[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr To &
reach(From &object) noexcept(noexcept(static_cast<To &>(object))) {
    return static_cast<To &>(object);
}

/// Guard the trait itself. Its derived class must be complete before is_base_of can inspect it.
template <typename Base, typename T>
inline constexpr bool derives_from = [] {
    if constexpr (complete_class<T>)
        return std::is_base_of_v<Base, T>;
    else {
        static_assert(complete_class<T>, "qb::detail::part: a class is asked for its bases where it is complete");
        return false;
    }
}();

template <typename T, template <typename...> class... Bases>
struct its_part {
    static_assert(sizeof(T) == 0, "qb::detail::part: the class has more than one of the bases qb asks one of");
    using type = T; // Keep dependent expressions well-formed where possible after the diagnostic.
};

template <typename T, template <typename...> class... Bases>
requires(!complete_class<T>)
struct its_part<T, Bases...> {
    static_assert(complete_class<T>, "qb::detail::part: a class is asked for its bases where it is complete");
    using type = T;
};

template <typename T, template <typename...> class... Bases>
requires complete_class<T> && requires { typename found_part<T, Bases...>; }
struct its_part<T, Bases...> {
    using type = std::conditional_t<std::is_void_v<found_part<T, Bases...>>, T,
                                    std::conditional_t<std::is_const_v<T>, const found_part<T, Bases...>, found_part<T, Bases...>>>;
};

/// What `qb::detail::part<Bases...>` is: an object, called.
template <template <typename...> class... Bases>
struct part_fn {
    template <typename T>
    // The selector is only a cast; keep it in the caller even in unoptimized GNU/Clang builds.
    [[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr typename its_part<T, Bases...>::type &
    operator()(T &object) const noexcept {
        return qb::detail::reach<typename its_part<T, Bases...>::type>(object);
    }
};

/// What `qb::detail::class_part<Base>` is: an object, called.
template <typename Base>
struct class_part_fn {
    template <typename T>
    [[nodiscard]] constexpr auto &
    operator()(T &object) const noexcept {
        if constexpr (derives_from<Base, T>)
            return qb::detail::reach<std::conditional_t<std::is_const_v<T>, const Base, Base>>(object);
        else
            return object;
    }
};

/// Whether a class has one of these templates as a base, public or not, or several, which `part_t` rejects.
/// Query only after the class is complete. A variable template specialization is instantiated
/// once, so a first query on an incomplete class keeps its answer even after the definition becomes visible.
template <typename T, template <typename...> class... Bases>
inline constexpr bool has_part =
    !requires { requires std::is_same_v<decltype(part_among<Bases...>()(static_cast<std::remove_reference_t<T> *>(nullptr))), void *>; };

/// The base of `T` that is a specialization of one of these templates; `T` itself when it has none.
template <typename T, template <typename...> class... Bases>
using part_t = typename its_part<T, Bases...>::type;

/// An object as the base of its class that is a specialization of one of these templates -- `part<quic::client>(s)`,
/// a `part_t<S, quic::client> &` --, the object itself when its class has none. No part of this is a member's name:
/// what is asked through the result is asked of qb's base.
template <template <typename...> class... Bases>
inline constexpr part_fn<Bases...> part{};

/// An object as the base `Base` of its class, where the base asked for is a class and no template --
/// `class_part<quic::endpoint>(server)`, a class incomplete here or not --, the object itself when its class does not
/// derive from it.
template <typename Base>
inline constexpr class_part_fn<Base> class_part{};

/// Whether a transport is qb's TLS socket, or a class of the program's built on it: what the io layer asks of a TLS
/// session -- what a call that could not go on waits for, the end of its stream, its record -- is asked of that socket
/// (`tls_part()`). A member of such a name in a class of the program's own is the program's (Huly QB-1284).
template <typename T>
concept on_tls_socket = derives_from<qb::io::tcp::ssl::socket, std::remove_cvref_t<T>>;

/// A transport as qb's TLS socket, whatever members its class declares; itself when it is not built on it.
inline constexpr class_part_fn<qb::io::tcp::ssl::socket> tls_part{};

} // namespace qb::detail

namespace qb::io::async::detail {

/// Whether a class is built on two of qb's async io bases or more, public or not: a file it tails and an `output<>` it
/// writes through, an `input<>` and an `output<>` over one socket. Asked where the class is complete, as `has_part` is.
template <typename T>
concept on_two_io_bases =
    (int{qb::detail::has_part<T, file_watcher>} + int{qb::detail::has_part<T, directory_watcher>} + int{qb::detail::has_part<T, input>}
     + int{qb::detail::has_part<T, output>} + int{qb::detail::has_part<T, io>} + int{qb::detail::has_part<T, buffered_io>})
    > 1;

/// What the async loop and the framers ask of one of these bases of a class: the base -- the class itself when it is on
/// two io bases. Each of the two asks the same names there, and only the class knows which transport answers which: a
/// base of one of them, `file<>`, answered for the socket the other writes to, or was out of its reach.
template <typename T, template <typename...> class... Bases>
struct asked_part : std::type_identity<qb::detail::part_t<T, Bases...>> {};
template <typename T, template <typename...> class... Bases>
requires on_two_io_bases<T>
struct asked_part<T, Bases...> : std::type_identity<T> {};

/// An object as its `asked_part`: an object, called, as `qb::detail::part_fn` is.
template <template <typename...> class... Bases>
struct asked_part_fn {
    template <typename T>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr typename asked_part<T, Bases...>::type &
    operator()(T &object) const noexcept {
        return qb::detail::reach<typename asked_part<T, Bases...>::type>(object);
    }
};

/// The component that supplies the transport. A program may use its names for its own members.
/// A class built directly on input, output or io supplies the component contract itself.
template <typename T>
using component_t = typename asked_part<T, tcp::client, tcp::acceptor, udp::client, udp::server, file>::type;

inline constexpr asked_part_fn<tcp::client, tcp::acceptor, udp::client, udp::server, file> component_of{};

/// Whether a class is built on one of qb's async io bases. Like `qb::detail::has_part`, this variable template
/// keeps the result of its first instantiation. Completing the class after an early query cannot change it.
template <typename T>
inline constexpr bool has_io_base = qb::detail::has_part<T, file_watcher, directory_watcher, input, output, io, buffered_io>;

/// A class whose own `operator<<` takes every operand, a pipe too: one on an async io base, and a datagram's builder.
template <typename Builder>
struct takes_operands;
template <typename T>
inline constexpr bool puts_pipes_itself = has_io_base<T> || qb::detail::has_part<T, takes_operands>;

/// Probe for a unique io base without instantiating the diagnostic in its_part. An ambiguous
/// conversion fails substitution. No base gives void. Ask afresh at the point that needs a complete class.
template <typename T>
using found_io_base_t = qb::detail::found_part<T, file_watcher, directory_watcher, input, output, io, buffered_io>;

/// The async io base of a class -- `input<>`, `output<>`, `io<>`, a watcher, `buffered_io<>` --, the class itself
/// when it is built on none.
template <typename T>
using io_base_t = qb::detail::part_t<T, file_watcher, directory_watcher, input, output, io, buffered_io>;

/// An object as its async io base: what `max_message_size()` is asked through, the base's own whatever the class
/// declares under that name.
inline constexpr asked_part_fn<file_watcher, directory_watcher, input, output, io, buffered_io> io_base{};

template <typename T>
struct session_io_base {
    static_assert(qb::detail::complete_class<T>, "qb::detail::part: a session's class is asked for its io base where it is complete");
    using type = T; // built on none of qb's and names none: its own
};
// Use a fresh deduction here. The pipe insertion overload may already have instantiated has_io_base
// for a forward declaration. Even when T is the base itself its own alias must not redirect the choice.
template <typename T>
requires qb::detail::complete_class<T>
struct session_io_base<T> {
    using type = io_base_t<T>;
};
template <typename T>
requires qb::detail::complete_class<T> && std::is_void_v<found_io_base_t<T>> && requires { typename T::base_io_t; }
struct session_io_base<T> {
    using type = typename T::base_io_t; // built on none of qb's: the one it names, its contract
};

/// The io base a registry (`io_handler`) befriends and reaches a session through: `io_base_t` for a session class built
/// on one of qb's async bases -- found among its bases, whatever member type `base_io_t` the class declares. A session
/// class a program builds on none of them names its io base itself, by that member type -- the contract of such a
/// class, as it was --, and is its own io base when it names none.
template <typename T>
using session_io_base_t = typename session_io_base<T>::type;

/// An operation of qb's component that a class of the program's may declare for itself, under the same name.
enum class operation : unsigned char {
    shared,
    write,
    pending_write,
    out,
    max_write_buffer_size,
    read,
    pending_read,
    flush,
    eof,
    reset_input,
    close,
    do_read
};

/// Whether a member, `&T::write`, is one that the component gives its class: declared by it or by one of its bases.
template <typename Member, typename Component>
inline constexpr bool given_by = false;
template <typename Type, typename Class, typename Component>
inline constexpr bool given_by<Type Class::*, Component> = std::is_base_of_v<Class, Component>;

/**
 * @brief Of whom qb asks an operation that the class on a component declares too (Huly QB-1284).
 * @details A class wraps one of qb's operations by a member of its name, and 3.3.0 called the class's. It is called
 *          still, wherever 3.3.0's use of the member compiles on that class; the component's own is called where it does
 *          not -- a member of that name with another purpose, `int write = 0;`, which 3.3.0 refused to compile.
 *
 *          The io base puts the question, with its own access: a class may let that base alone call the member (`friend
 *          qb::io::async::io<session>;`). Asked in a function's body, where the class is complete. A constant: no
 *          instruction is paid for it.
 */
struct class_operations {
    /// Whether 3.3.0's use of the operation compiles on the class. A class that declares no such member answers with its
    /// component's; one that is its own component is the only one there is to ask.
    template <operation Asked, typename T>
    [[nodiscard]] static constexpr bool
    answered() noexcept {
        if constexpr (std::is_same_v<component_t<T>, T>)
            return true;
        else
            return io_base_t<T>::template qb_class_answers<Asked, T>();
    }

    /// Whether the class answers with a member of its own.
    template <operation Asked, typename T>
    [[nodiscard]] static constexpr bool
    declared() noexcept {
        if constexpr (std::is_same_v<component_t<T>, T>)
            return false;
        else
            return answered<Asked, T>() && !io_base_t<T>::template qb_component_answers<Asked, T>();
    }

    /// Whether the class declares an `out()` that can be asked for where a constraint is -- `operator<<`'s, in the body of a
    /// handler. `auto &out()` written below that handler has no type there, and is not seen: asked by `answered()`, the
    /// answer would stand for the rest of the unit. Who publishes asks again where every function has its type.
    template <typename T>
    [[nodiscard]] static constexpr bool
    shows_its_out() noexcept {
        if constexpr (std::is_same_v<component_t<T>, T>)
            return false;
        else
            return io_base_t<T>::template qb_shows_its_out<T>();
    }

    /// Whether a class that declares what the queue holds also declares the operation that empties it, or fills it. A
    /// count of its own beside qb's `write()` says when qb's queue is empty: 3.3.0 withheld answers on its word.
    template <operation Asked, operation Consumer, typename T>
    [[nodiscard]] static constexpr bool
    supplied() noexcept {
        return !declared<Asked, T>() || declared<Consumer, T>();
    }

    /// `write()`, and what empties the input, for a function that is no member of the io base: the base makes the call.
    template <typename Base, typename T>
    QB_GNU_ALWAYS_INLINE static auto
    write(T &object) noexcept(noexcept(Base::qb_write(object))) {
        return Base::qb_write(object);
    }
    template <typename T>
    QB_GNU_ALWAYS_INLINE static void
    reset_input(T &object) noexcept {
        if constexpr (std::is_same_v<component_t<T>, T>)
            object.in().reset();
        else
            io_base_t<T>::qb_reset_input(object);
    }
};

/// The object an operation is asked of, the class or its component: an object, called, as `component_of` is.
template <operation Asked>
struct asked_fn {
    template <typename T>
    [[nodiscard]] QB_GNU_ALWAYS_INLINE constexpr auto &
    operator()(T &object) const noexcept {
        if constexpr (class_operations::answered<Asked, std::remove_const_t<T>>())
            return object;
        else
            return component_of(object);
    }
};
template <operation Asked>
inline constexpr asked_fn<Asked> asked{};

/// The type an operation that is a constant is read of.
template <operation Asked, typename T>
using asked_t = std::remove_reference_t<decltype(asked<Asked>(std::declval<T &>()))>;

} // namespace qb::io::async::detail

#endif // QB_UTILITY_PART_H
