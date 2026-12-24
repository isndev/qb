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
 * its io base is asked), or has the one as a base that is not public, is refused with a message -- which of the two
 * answers, or how to reach it, is not qb's to guess. What the async loop and the framers ask of a class on two io
 * bases, they ask of the class itself (`async::detail::asked_part`). Two specializations of ONE template is the case
 * it cannot tell from none -- the deduction fails for both: the class is then asked itself, where a name the two
 * declare is ambiguous, an error of the compiler's at its use -- unless the class declares that name itself, which
 * then answers.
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

namespace qb::detail {

/// One template as a base: its specialization, deduced from a pointer to the class. Declared, never defined.
template <template <typename...> class Base>
struct part_of {
    template <typename... Args>
    Base<Args...> *operator()(const volatile Base<Args...> *) const;
};

/// One of several: the one that applies is chosen as an overload is. None: the ellipsis, `void`. Two, or one the
/// class does not have as a public base: no call.
template <template <typename...> class... Bases>
struct part_among : part_of<Bases>... {
    using part_of<Bases>::operator()...;
    void *operator()(...) const;
};

template <typename T, template <typename...> class... Bases>
using found_part = std::remove_pointer_t<decltype(part_among<Bases...>()(static_cast<std::remove_reference_t<T> *>(nullptr)))>;

/// Whether a class is complete where it is asked: the condition of the refusals below, named so that every compiler
/// reports qb's message. Written in place in the constrained specialization, the requires-expression was evaluated
/// by MSVC 19.51 as `sizeof` of the incomplete class itself, which stopped there (C2027) before the message.
/// Only a selection that rejects an incomplete class may evaluate this constraint. A successful overload
/// probe on a forward declaration must never cache false here. The same constraint must have the same
/// answer everywhere.
template <typename T>
concept complete_class = requires { sizeof(T); };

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
    static_assert(sizeof(T) == 0, "qb::detail::part: the class has more than one of the bases qb asks one of, or one that is not public");
    using type = T; // Keep dependent expressions well-formed where possible after the diagnostic.
};

template <typename T, template <typename...> class... Bases>
requires requires { typename found_part<T, Bases...>; }
struct its_part<T, Bases...> {
    static_assert(complete_class<T>, "qb::detail::part: a class is asked for its bases where it is complete");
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
        return static_cast<typename its_part<T, Bases...>::type &>(object);
    }
};

/// What `qb::detail::class_part<Base>` is: an object, called.
template <typename Base>
struct class_part_fn {
    template <typename T>
    [[nodiscard]] constexpr auto &
    operator()(T &object) const noexcept {
        if constexpr (derives_from<Base, T>)
            return static_cast<std::conditional_t<std::is_const_v<T>, const Base, Base> &>(object);
        else
            return object;
    }
};

/// Whether a class has one of these templates as a base, including inaccessible or ambiguous bases that
/// `part_t` rejects. Query only after the class is complete. A variable template specialization is instantiated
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
        return static_cast<typename asked_part<T, Bases...>::type &>(object);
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

} // namespace qb::io::async::detail

#endif // QB_UTILITY_PART_H
